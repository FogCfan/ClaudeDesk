// Tâches planifiées : dates d'échéance, rattrapage, enregistrement.
#include <doctest/doctest.h>

#include <ctime>
#include <filesystem>

#include "app/Schedule.h"
#include "util/Paths.h"
#include "util/Strings.h"

using namespace app;

namespace {
int64_t local(int y, int m, int d, int h, int min) {
    std::tm tm{};
    tm.tm_year = y - 1900, tm.tm_mon = m - 1, tm.tm_mday = d, tm.tm_hour = h, tm.tm_min = min, tm.tm_isdst = -1;
    return (int64_t)std::mktime(&tm);
}
ScheduledTask task(Repeat r, int minute) {
    ScheduledTask t;
    t.title = "Revue", t.prompt = "Résume.", t.repeat = r, t.minute = minute;
    return t;
}
}  // namespace

TEST_CASE("tâche planifiée : prochaine échéance") {
    ScheduledTask t = task(Repeat::Daily, 9 * 60);
    CHECK(nextOccurrence(t, local(2026, 12, 25, 8, 0)) == local(2026, 12, 25, 9, 0));
    CHECK(nextOccurrence(t, local(2026, 12, 25, 9, 0)) == local(2026, 12, 26, 9, 0));  // strictement après
    CHECK(nextOccurrence(t, local(2026, 12, 31, 10, 0)) == local(2027, 1, 1, 9, 0));
    t.repeat = Repeat::Weekdays;  // vendredi 25 → lundi 28
    CHECK(nextOccurrence(t, local(2026, 12, 25, 10, 0)) == local(2026, 12, 28, 9, 0));
    t.repeat = Repeat::Weekly, t.weekday = 5;
    CHECK(nextOccurrence(t, local(2026, 12, 25, 10, 0)) == local(2027, 1, 1, 9, 0));
    // Passage à l'heure d'été (France, 28 mars 2027) : toujours 9 h à la montre, quel que soit le fuseau du test.
    t.repeat = Repeat::Daily;
    CHECK(util::localMinuteOfDay(nextOccurrence(t, local(2027, 3, 27, 10, 0))) == 9 * 60);
}

TEST_CASE("tâche planifiée : heure saisie") {
    int m = -1;
    CHECK((parseClock("9:05", &m) && m == 545));
    CHECK((parseClock(" 09h30 ", &m) && m == 570));
    CHECK((parseClock("7h", &m) && m == 420));
    for (const char* bad : {"", "9", "9:", "25:00", "12:60", "9:05x", "midi", "-1:00"}) CHECK_FALSE(parseClock(bad, &m));
    CHECK(clockText(545) == "09:05");
    CHECK(repeatText(task(Repeat::Weekdays, 545)) == "en semaine à 09:05");
}

TEST_CASE("tâche planifiée : départ, retenue et échéances manquées") {
    Schedule s;
    const int64_t morning = local(2026, 12, 25, 8, 0), nine = local(2026, 12, 25, 9, 0), evening = local(2026, 12, 27, 20, 0);
    s.put(task(Repeat::Daily, 540), morning);
    const std::string id = s.tasks[0].id;
    CHECK(s.due(nine - 1).empty());
    REQUIRE(s.due(nine) == std::vector<std::string>{id});
    s.ran(id, "conv-1", nine);
    CHECK(s.due(nine + 5).empty());
    CHECK(s.tasks[0].next == local(2026, 12, 26, 9, 0));
    // Trois échéances passées ordinateur éteint : un seul départ.
    CHECK(s.due(evening).size() == 1);
    s.ran(id, "conv-2", evening);
    CHECK(s.due(evening + 5).empty());

    SUBCASE("sans rattrapage : reportée et signalée") {
        s.tasks[0].catchUp = false;
        const int64_t late = local(2026, 12, 28, 15, 0);
        CHECK(s.due(late).empty());
        CHECK(s.tasks[0].note.find("manquée") != std::string::npos);
        CHECK(s.tasks[0].next == local(2026, 12, 29, 9, 0));
        CHECK(s.due(local(2026, 12, 29, 9, 1)).size() == 1);  // la note ne bloque pas la suivante
    }
    SUBCASE("retenue à l'heure dite : elle part encore des heures plus tard") {
        s.tasks[0].catchUp = false;
        REQUIRE(s.due(local(2026, 12, 28, 9, 0)).size() == 1);
        s.hold(id, "attend");
        CHECK(s.due(local(2026, 12, 28, 13, 0)).size() == 1);
        s.ran(id, "c", local(2026, 12, 28, 13, 0));
        CHECK(s.tasks[0].note.empty());
    }
    SUBCASE("une fois, puis en pause") {
        s.put(task(Repeat::Once, 540), morning);
        const std::string once = s.tasks[1].id;
        s.ran(once, "c", nine);
        CHECK_FALSE(s.find(once)->enabled);
        CHECK(s.find(once)->next == 0);
    }
}

TEST_CASE("tâche planifiée : relecture du fichier") {
    const auto file = std::filesystem::temp_directory_path() / ("cd_planif_" + util::newUuid().substr(0, 8) + ".json");
    const std::string path = util::pathToUtf8(file);
    Schedule s;
    ScheduledTask t = task(Repeat::Weekly, 545);
    t.weekday = 3, t.model = "haiku", t.permissionMode = "plan", t.folder = "C:/Projets/Été", t.catchUp = false;
    s.put(t, local(2026, 12, 25, 8, 0));
    REQUIRE(s.save(path));
    Schedule r;
    r.load(path);
    REQUIRE(r.tasks.size() == 1);
    CHECK(r.tasks[0].repeat == Repeat::Weekly);
    CHECK(r.tasks[0].weekday == 3);
    CHECK(r.tasks[0].folder == "C:/Projets/Été");
    CHECK(r.tasks[0].permissionMode == "plan");
    CHECK_FALSE(r.tasks[0].catchUp);
    CHECK(r.tasks[0].next == s.tasks[0].next);
    // Retouché à la main : l'entrée illisible est ignorée, pas les autres.
    util::writeFileAtomic(file, R"({"tasks":[{"id":5},{"id":"a","prompt":"x","minute":99999}]})");
    r.load(path);
    REQUIRE(r.tasks.size() == 1);
    CHECK(r.tasks[0].minute == 1439);
    std::filesystem::remove(file);
}
