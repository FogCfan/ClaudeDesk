#include "app/Schedule.h"

#include <algorithm>
#include <cstdio>
#include <ctime>

#include "util/Paths.h"
#include "util/Strings.h"

namespace app {

using json = nlohmann::json;

namespace {
constexpr int64_t kLate = 10 * 60;
const char* kRepeatIds[] = {"once", "daily", "weekdays", "weekly"};

std::tm localTime(int64_t t) {
    std::time_t tt = (std::time_t)t;
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &tt);
#else
    localtime_r(&tt, &tm);
#endif
    return tm;
}
}  // namespace

int64_t nextOccurrence(const ScheduledTask& t, int64_t after) {
    const std::tm base = localTime(after);
    for (int day = 0; day <= 8; ++day) {
        std::tm tm = base;
        tm.tm_mday += day;
        tm.tm_hour = t.minute / 60;
        tm.tm_min = t.minute % 60;
        tm.tm_sec = 0;
        tm.tm_isdst = -1;
        const int64_t at = (int64_t)std::mktime(&tm);  // normalise la date, donc le jour de la semaine
        if (at <= after) continue;
        if (t.repeat == Repeat::Weekdays && (tm.tm_wday == 0 || tm.tm_wday == 6)) continue;
        if (t.repeat == Repeat::Weekly && tm.tm_wday != t.weekday) continue;
        return at;
    }
    return 0;
}

std::string clockText(int minute) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%02d:%02d", std::clamp(minute, 0, 1439) / 60, std::clamp(minute, 0, 1439) % 60);
    return buf;
}

bool parseClock(const std::string& text, int* minute) {
    int h = -1, m = 0;
    char sep = 0, more = 0;
    const std::string s = util::trim(text);
    const int n = std::sscanf(s.c_str(), "%2d%c%2d%c", &h, &sep, &m, &more);
    if (n < 2 || n > 3 || (sep != ':' && sep != 'h' && sep != 'H') || (n == 2 && sep == ':')) return false;
    if (h < 0 || h > 23 || m < 0 || m > 59) return false;
    *minute = h * 60 + m;
    return true;
}

std::string repeatText(const ScheduledTask& t) {
    static const char* days[] = {"dimanche", "lundi", "mardi", "mercredi", "jeudi", "vendredi", "samedi"};
    const std::string at = " à " + clockText(t.minute);
    switch (t.repeat) {
        case Repeat::Once: return "une fois" + at;
        case Repeat::Daily: return "chaque jour" + at;
        case Repeat::Weekdays: return "en semaine" + at;
        case Repeat::Weekly: return std::string("chaque ") + days[std::clamp(t.weekday, 0, 6)] + at;
    }
    return at;
}

void Schedule::load(const std::string& path) {
    tasks.clear();
    dirty = false;
    std::string text;
    if (!util::readFile(util::pathFromUtf8(path), text)) return;
    const json j = json::parse(text, nullptr, false);
    if (!j.is_object() || !j.contains("tasks") || !j["tasks"].is_array()) return;
    for (const json& e : j["tasks"]) {
        if (!e.is_object()) continue;
        try {
            ScheduledTask t;
            t.id = e.value("id", "");
            t.title = e.value("title", "");
            t.prompt = e.value("prompt", "");
            t.folder = e.value("folder", "");
            t.model = e.value("model", "");
            t.permissionMode = e.value("permissionMode", "");
            const std::string repeat = e.value("repeat", "daily");
            for (int i = 0; i < 4; ++i)
                if (repeat == kRepeatIds[i]) t.repeat = (Repeat)i;
            t.minute = std::clamp(e.value("minute", t.minute), 0, 1439);
            t.weekday = std::clamp(e.value("weekday", t.weekday), 0, 6);
            t.enabled = e.value("enabled", true);
            t.catchUp = e.value("catchUp", true);
            t.next = e.value("next", (int64_t)0);
            t.lastRun = e.value("lastRun", (int64_t)0);
            t.lastConv = e.value("lastConv", "");
            t.note = e.value("note", "");
            if (!t.id.empty() && !t.prompt.empty()) tasks.push_back(std::move(t));
        } catch (const json::exception&) {
            // champ d'un autre type (fichier retouché à la main) : cette tâche seule est ignorée
        }
    }
}

bool Schedule::save(const std::string& path) const {
    json list = json::array();
    for (const ScheduledTask& t : tasks)
        list.push_back({{"id", t.id}, {"title", t.title}, {"prompt", t.prompt}, {"folder", t.folder}, {"model", t.model},
                        {"permissionMode", t.permissionMode}, {"repeat", kRepeatIds[(int)t.repeat]}, {"minute", t.minute},
                        {"weekday", t.weekday}, {"enabled", t.enabled}, {"catchUp", t.catchUp}, {"next", t.next},
                        {"lastRun", t.lastRun}, {"lastConv", t.lastConv}, {"note", t.note}});
    return util::writeFileAtomic(util::pathFromUtf8(path),
                                 json{{"tasks", list}}.dump(2, ' ', false, json::error_handler_t::replace) + "\n");
}

std::vector<std::string> Schedule::due(int64_t now) {
    std::vector<std::string> out;
    for (ScheduledTask& t : tasks) {
        if (!t.enabled || t.next <= 0 || t.next > now) continue;
        if (!t.catchUp && !t.waiting && now - t.next > kLate) {
            t.note = "manquée " + util::humanWhen(t.next) + " (ClaudeDesk était fermé)";
            if (t.repeat == Repeat::Once) t.enabled = false, t.next = 0;
            else t.next = nextOccurrence(t, now);
            dirty = true;
            continue;
        }
        out.push_back(t.id);
    }
    return out;
}

ScheduledTask* Schedule::find(const std::string& id) {
    for (ScheduledTask& t : tasks)
        if (t.id == id) return &t;
    return nullptr;
}

void Schedule::put(ScheduledTask t, int64_t now) {
    if (t.id.empty()) t.id = util::newUuid();
    t.note.clear();
    t.next = t.enabled ? nextOccurrence(t, now) : 0;
    dirty = true;
    if (ScheduledTask* old = find(t.id)) *old = std::move(t);
    else tasks.push_back(std::move(t));
}

void Schedule::ran(const std::string& id, const std::string& conv, int64_t now) {
    ScheduledTask* t = find(id);
    if (!t) return;
    t->lastRun = now;
    t->lastConv = conv;
    t->waiting = false;
    t->note.clear();
    if (t->repeat == Repeat::Once) t->enabled = false, t->next = 0;
    else if (t->enabled) t->next = nextOccurrence(*t, now);
    dirty = true;
}

void Schedule::hold(const std::string& id, const std::string& why) {
    ScheduledTask* t = find(id);
    if (t) t->waiting = true;
    if (!t || t->note == why) return;
    t->note = why;
    dirty = true;
}

void Schedule::remove(const std::string& id) {
    std::erase_if(tasks, [&](const ScheduledTask& t) { return t.id == id; });
    dirty = true;
}

}  // namespace app
