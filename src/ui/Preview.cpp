#include "ui/Preview.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>

#include <SDL3/SDL.h>

#include "claude/Verifier.h"
#include "util/Paths.h"
#include "util/Strings.h"

#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#include "../../third_party/stb/stb_image.h"

namespace ui {

using claude::ArtifactKind;

namespace {

constexpr int kThumbDim = 900, kLargeDim = 4096;
constexpr size_t kMaxFile = 200u << 20;         // fichier image lu en entier
constexpr double kMaxPixels = 120e6;            // au-delà : pas d'aperçu
constexpr size_t kMaxAnimBytes = 160u << 20;    // GIF décodé ; au-delà, première image seule
constexpr size_t kBudget = 384u << 20;          // textures et images d'animation gardées
constexpr size_t kTextBytes = 256 * 1024;

struct Raw {
    int w = 0, h = 0, srcW = 0, srcH = 0;
    std::vector<std::vector<uint8_t>> frames;  // RGBA
    std::vector<int> delays;                   // ms
    bool alpha = false;
};

// Réduction par moyenne des pixels couverts (couleurs pondérées par l'alpha : pas de liseré sombre).
std::vector<uint8_t> shrink(const uint8_t* s, int w, int h, int nw, int nh) {
    std::vector<uint8_t> out((size_t)nw * (size_t)nh * 4);
    for (int y = 0; y < nh; ++y) {
        const int y0 = (int)((int64_t)y * h / nh), y1 = std::max(y0 + 1, (int)((int64_t)(y + 1) * h / nh));
        for (int x = 0; x < nw; ++x) {
            const int x0 = (int)((int64_t)x * w / nw), x1 = std::max(x0 + 1, (int)((int64_t)(x + 1) * w / nw));
            uint64_t r = 0, g = 0, b = 0, a = 0;
            for (int j = y0; j < y1; ++j)
                for (const uint8_t *p = s + ((size_t)j * w + x0) * 4, *e = p + (size_t)(x1 - x0) * 4; p < e; p += 4) {
                    r += (uint64_t)p[0] * p[3], g += (uint64_t)p[1] * p[3], b += (uint64_t)p[2] * p[3], a += p[3];
                }
            uint8_t* d = &out[((size_t)y * nw + x) * 4];
            if (a) d[0] = (uint8_t)(r / a), d[1] = (uint8_t)(g / a), d[2] = (uint8_t)(b / a);
            d[3] = (uint8_t)(a / ((uint64_t)(x1 - x0) * (uint64_t)(y1 - y0)));
        }
    }
    return out;
}

void addFrame(Raw& r, const uint8_t* px, int w, int h, int maxDim, int delay) {
    r.srcW = w, r.srcH = h;
    const double k = std::min(1.0, (double)maxDim / std::max(w, h));
    r.w = std::max(1, (int)(w * k)), r.h = std::max(1, (int)(h * k));
    if (r.w == w && r.h == h) r.frames.emplace_back(px, px + (size_t)w * h * 4);
    else r.frames.push_back(shrink(px, w, h, r.w, r.h));
    r.delays.push_back(delay < 20 ? 100 : delay);  // convention des navigateurs pour les délais nuls
    if (!r.alpha) {
        const auto& f = r.frames.back();
        for (size_t i = 3; i < f.size() && !r.alpha; i += 4) r.alpha = f[i] < 250;
    }
}

bool decode(const std::vector<unsigned char>& data, int maxDim, Raw& r) {
    if (data.empty() || data.size() > kMaxFile) return false;
    int w = 0, h = 0, n = 0;
    const int len = (int)data.size();
    if (!stbi_info_from_memory(data.data(), len, &w, &h, &n) || (double)w * h > kMaxPixels) return false;
    int gw = 0, gh = 0;
    const int count = util::gifFrameCount(data.data(), data.size(), &gw, &gh);
    if (count > 1 && (double)gw * gh * 4 * count <= (double)kMaxAnimBytes) {
        int* delays = nullptr;
        int frames = 0;
        if (stbi_uc* px = stbi_load_gif_from_memory(data.data(), len, &delays, &w, &h, &frames, &n, 4)) {
            for (int i = 0; i < frames; ++i)
                addFrame(r, px + (size_t)i * w * h * 4, w, h, maxDim, delays ? delays[i] : 100);
            stbi_image_free(px);
            stbi_image_free(delays);
            return !r.frames.empty();
        }
    }
    stbi_uc* px = stbi_load_from_memory(data.data(), len, &w, &h, &n, 4);
    if (!px) return false;
    addFrame(r, px, w, h, maxDim, 100);
    stbi_image_free(px);
    return true;
}

std::string fileUrl(const std::string& path) {
    std::string p = path, out = "file://";
    std::replace(p.begin(), p.end(), '\\', '/');
    if (!p.empty() && p[0] != '/') out += '/';
    for (unsigned char c : p) {
        if (std::isalnum(c) || std::strchr("/-_.~:", c)) {
            out += (char)c;
        } else {
            char b[4];
            std::snprintf(b, sizeof b, "%%%02X", c);
            out += b;
        }
    }
    return out;
}

std::string hashName(const std::string& s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    char b[24];
    std::snprintf(b, sizeof b, "%016llx", (unsigned long long)h);
    return b;
}

struct Stamp {
    int64_t mtime = 0;
    uint64_t size = 0;
    bool operator==(const Stamp& o) const { return size == o.size && std::llabs(mtime - o.mtime) <= 1; }
};

struct Item {
    PreviewImage img;
    PreviewText txt;
    bool isText = false, queued = false;
    Stamp stamp;
    double checked = -10, used = 0;
    // Animation
    std::vector<std::vector<uint8_t>> frames;
    std::vector<int> delays;
    int frame = 0;
    double frameAt = 0;
    size_t bytes = 0;
};

struct Job {
    std::string key, path;
    ArtifactKind kind = ArtifactKind::Other;
    bool large = false, isText = false;
    Stamp stamp;
};

struct Result {
    std::string key;
    Stamp stamp;
    bool ok = false;
    Raw raw;
    PreviewText txt;
};

}  // namespace

struct PreviewStore::Impl {
    SDL_Renderer* renderer = nullptr;
    std::string cacheDir, browser;
    std::map<std::string, Item> items;

    // File 0 : lecture et décodage ; file 1 : conversions par un programme (jusqu'à quelques secondes).
    std::mutex m;
    std::condition_variable cv;
    std::deque<Job> jobs[2];
    std::vector<Result> results;
    std::atomic<bool> stop{false};
    std::thread threads[2];

    // --- Fils d'arrière-plan ---
    bool run(const std::string& exe, const std::vector<std::string>& args, int seconds) {
        claude::ProcessRunner r;
        // Ces programmes n'ont pas à connaître la clé API.
        r.env.push_back({"ANTHROPIC_API_KEY", std::nullopt});
        int id = r.start(exe, args, cacheDir, seconds);
        claude::CommandResult res;
        while (!r.poll(id, res)) {
            if (stop) r.cancel(id);
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        return res.ok();
    }

    bool screenshot(const std::string& path, int w, int h, const char* scale, const std::string& out) {
        if (browser.empty()) return false;
        // Profil à part, aucun nom d'hôte résolu : la page s'exécute sans pouvoir joindre le réseau.
        run(browser,
            {"--headless=new", "--disable-gpu", "--hide-scrollbars", "--mute-audio", "--no-first-run", "--no-default-browser-check",
             "--disable-extensions", "--disable-background-networking", "--disable-sync", "--host-resolver-rules=MAP * ~NOTFOUND",
             "--proxy-server=127.0.0.1:9", "--proxy-bypass-list=<-loopback>", "--virtual-time-budget=2500",
             "--force-device-scale-factor=" + std::string(scale), "--window-size=" + std::to_string(w) + "," + std::to_string(h),
             "--user-data-dir=" + util::pathToUtf8(util::pathFromUtf8(cacheDir) / "navigateur"), "--screenshot=" + out, fileUrl(path)},
            25);
        std::error_code ec;
        return fs::file_size(util::pathFromUtf8(out), ec) > 0 && !ec;
    }

    // Convertit en PNG ; `rgba` rempli à la place quand le système rend directement des pixels.
    bool convert(const Job& j, const fs::path& png, Raw& raw) {
        std::error_code ec;
        const std::string out = util::pathToUtf8(png);
        auto exists = [&] { return fs::file_size(png, ec) > 0 && !ec; };
        std::string src = j.path;
        if (j.kind == ArtifactKind::Vector) {
            std::string svg;
            int w = 0, h = 0;
            if (!util::readFile(util::pathFromUtf8(j.path), svg)) return false;
            std::string scaled = util::svgScaledTo(svg, 1600, &w, &h);
            if (scaled.empty()) return false;
            fs::path tmp = png;
            tmp.replace_extension(".svg");
            util::writeFileAtomic(tmp, scaled);
            src = util::pathToUtf8(tmp);
#ifdef __APPLE__
            bool ok = run("/usr/bin/sips", {"-s", "format", "png", src, "--out", out}, 20) && exists();
#else
            bool ok = false;
#endif
            if (!ok) ok = screenshot(src, w, h, "1", out);
            fs::remove(tmp, ec);
            return ok && exists();
        }
        if (j.kind == ArtifactKind::Html && screenshot(j.path, 1280, 800, "1.5", out)) return true;
#ifdef __APPLE__
        if (j.kind == ArtifactKind::Image) return run("/usr/bin/sips", {"-s", "format", "png", j.path, "--out", out}, 20) && exists();
        fs::path dir = png;
        dir.replace_extension(".ql");
        fs::create_directories(dir, ec);
        run("/usr/bin/qlmanage", {"-t", "-s", "1600", "-o", util::pathToUtf8(dir), j.path}, 25);
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
            if (it->path().extension() == ".png") {
                fs::rename(it->path(), png, ec);
                break;
            }
        std::error_code ec2;
        fs::remove_all(dir, ec2);
        ec.clear();
        return exists();
#else
        std::vector<uint8_t> px;
        int w = 0, h = 0;
        if (!shellThumbnail(j.path, 1024, px, w, h)) return false;
        addFrame(raw, px.data(), w, h, j.large ? kLargeDim : kThumbDim, 100);
        return true;
#endif
        (void)raw;
    }

    // Formats que stb_image lit directement.
    static bool direct(const std::string& path, ArtifactKind k) {
        if (k == ArtifactKind::Animation) return true;
        std::string p = util::toLower(path);
        return k == ArtifactKind::Image && (util::endsWith(p, ".png") || util::endsWith(p, ".jpg") || util::endsWith(p, ".jpeg") ||
                                            util::endsWith(p, ".bmp"));
    }

    void loadImage(const Job& j, Result& r) {
        const int dim = j.large ? kLargeDim : kThumbDim;
        std::vector<unsigned char> data;
        if (direct(j.path, j.kind)) {
            if (j.stamp.size <= kMaxFile && util::readBinary(util::pathFromUtf8(j.path), data)) r.ok = decode(data, dim, r.raw);
            if (r.ok) return;
            // Contenu qui ne correspond pas à l'extension, variante rare (JPEG CMJN…) : le système saura peut-être.
        }
        fs::path png = util::pathFromUtf8(cacheDir) /
                       (hashName(j.path + "|" + std::to_string(j.stamp.mtime / 2) + "|" + std::to_string(j.stamp.size)) + ".png");
        std::error_code ec;
        if (!fs::exists(png, ec) && !convert(j, png, r.raw)) return;
        if (!r.raw.frames.empty()) r.ok = true;
        else if (util::readBinary(png, data)) r.ok = decode(data, dim, r.raw);
    }

    void loadText(const Job& j, Result& r) {
        fs::path p = util::pathFromUtf8(j.path);
        PreviewText& t = r.txt;
        t.dir = util::pathToUtf8(p.parent_path());
        if (j.kind == ArtifactKind::Document) t.text = util::docxToMarkdown(p);
        else if (j.kind == ArtifactKind::Slides) t.text = util::pptxToMarkdown(p);
        else if (j.kind == ArtifactKind::Sheet) t.table = util::xlsxToTable(p);
        else {
            const size_t limit = j.kind == ArtifactKind::Notebook ? (32u << 20) : kTextBytes;
            std::ifstream f(p, std::ios::binary);
            t.text.resize((size_t)std::min<uint64_t>(j.stamp.size, limit));
            f.read(t.text.data(), (std::streamsize)t.text.size());
            t.text.resize((size_t)std::max<std::streamsize>(0, f.gcount()));
            t.truncated = j.stamp.size > limit;
            if (util::startsWith(t.text, "\xEF\xBB\xBF")) t.text.erase(0, 3);
            if (t.truncated) t.text = util::truncateUtf8(t.text, t.text.size() - 4);
            if (t.text.find('\0') != std::string::npos) t.text.clear();  // binaire
            if (j.kind == ArtifactKind::Notebook) t.text = util::notebookToMarkdown(t.text);
            if (j.kind == ArtifactKind::Table)
                t.table = util::parseCsv(t.text, 1000, 50, util::endsWith(util::toLower(j.path), ".tsv") ? '\t' : 0);
        }
        if (j.kind == ArtifactKind::Markdown || j.kind == ArtifactKind::Document || j.kind == ArtifactKind::Slides ||
            j.kind == ArtifactKind::Notebook)
            t.blocks = parseMarkdown(t.text);
        r.ok = !t.text.empty() || !t.table.empty();
    }

    void worker(int q) {
        while (true) {
            Job j;
            {
                std::unique_lock lock(m);
                cv.wait(lock, [&] { return stop || !jobs[q].empty(); });
                if (stop) return;
                j = std::move(jobs[q].front());
                jobs[q].pop_front();
            }
            Result r;
            r.key = j.key;
            r.stamp = j.stamp;
            try {
                if (j.isText) loadText(j, r);
                else loadImage(j, r);
            } catch (const std::exception&) {  // fichier démesuré, disparu en cours de lecture…
                r.ok = false;
                r.raw = {};
            }
            std::lock_guard lock(m);
            results.push_back(std::move(r));
        }
    }

    // --- Fil d'interface ---
    void request(Item& it, const std::string& key, const std::string& path, ArtifactKind kind, bool large, double now) {
        it.used = now;
        if (now - it.checked < 1.5 || it.queued) return;
        it.checked = now;
        Stamp s;
        PreviewState& st = it.isText ? it.txt.state : it.img.state;
        if (!claude::fileStamp(path, s.mtime, s.size)) {
            if (st == PreviewState::Loading) st = PreviewState::None;
            return;
        }
        if (s == it.stamp) return;
        it.stamp = s;
        it.queued = true;  // l'ancien aperçu reste affiché en attendant le nouveau
        if (st == PreviewState::None) st = PreviewState::Loading;
        Job j{key, path, kind, large, it.isText, s};
        {
            std::lock_guard lock(m);
            jobs[it.isText || direct(path, kind) ? 0 : 1].push_back(std::move(j));
        }
        cv.notify_all();
    }

    void drop(Item& it) {
        if (it.img.tex) SDL_DestroyTexture(it.img.tex);
        it.img.tex = nullptr;
        it.frames.clear();
        it.bytes = 0;
    }
};

PreviewStore::PreviewStore() : impl_(std::make_unique<Impl>()) {}
PreviewStore::~PreviewStore() { shutdown(); }

void PreviewStore::init(SDL_Renderer* renderer, const std::string& cacheDir) {
    Impl& d = *impl_;
    d.renderer = renderer;
    d.cacheDir = cacheDir;
    d.browser = findHeadlessBrowser();
    std::error_code ec;
    fs::path dir = util::pathFromUtf8(cacheDir);
    fs::create_directories(dir, ec);
    // Purge des conversions (fichiers PNG de ce dossier seulement) vieilles de 14 jours.
    std::vector<fs::path> old;
    const auto limit = fs::file_time_type::clock::now() - std::chrono::hours(24 * 14);
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->is_regular_file(e2) && it->path().extension() == ".png" && fs::last_write_time(it->path(), e2) < limit && !e2)
            old.push_back(it->path());
    }
    for (auto& p : old) fs::remove(p, ec);
    for (int q = 0; q < 2; ++q) d.threads[q] = std::thread([&d, q] { d.worker(q); });
}

void PreviewStore::shutdown() {
    Impl& d = *impl_;
    {
        std::lock_guard lock(d.m);
        d.stop = true;
    }
    d.cv.notify_all();
    for (auto& t : d.threads)
        if (t.joinable()) t.join();
    for (auto& [k, it] : d.items) d.drop(it);
    d.items.clear();
}

const PreviewImage& PreviewStore::image(const std::string& path, ArtifactKind kind, bool large, double now, bool play) {
    static const PreviewImage none{PreviewState::None};
    Impl& d = *impl_;
    if (!d.renderer || !claude::artifactHasPicture(kind) || (kind == ArtifactKind::Html && !webPages)) return none;
    const std::string key = (large ? "L|" : "V|") + path;
    Item& it = d.items[key];
    d.request(it, key, path, kind, large, now);
    if (play && it.frames.size() > 1 && it.img.tex) {
        if (it.frameAt <= 0 || now - it.frameAt > 1.0) it.frameAt = now;  // reprise après une absence à l'écran
        const int before = it.frame;
        while (now - it.frameAt >= it.delays[(size_t)it.frame] / 1000.0) {
            it.frameAt += it.delays[(size_t)it.frame] / 1000.0;
            it.frame = (it.frame + 1) % (int)it.frames.size();
        }
        if (it.frame != before) SDL_UpdateTexture(it.img.tex, nullptr, it.frames[(size_t)it.frame].data(), it.img.w * 4);
    }
    return it.img;
}

const PreviewText& PreviewStore::text(const std::string& path, ArtifactKind kind, double now) {
    Impl& d = *impl_;
    const std::string key = "T|" + path;
    Item& it = d.items[key];
    it.isText = true;
    d.request(it, key, path, kind, false, now);
    return it.txt;
}

void PreviewStore::pump(double now) {
    Impl& d = *impl_;
    std::vector<Result> done;
    {
        std::lock_guard lock(d.m);
        done.swap(d.results);
    }
    for (Result& r : done) {
        auto f = d.items.find(r.key);
        if (f == d.items.end()) continue;
        Item& it = f->second;
        it.queued = false;
        if (it.isText) {
            it.txt = std::move(r.txt);
            it.txt.state = r.ok ? PreviewState::Ready : PreviewState::None;
            it.bytes = it.txt.text.size() * 3;
            continue;
        }
        if (!r.ok || r.raw.frames.empty()) {
            // Fichier en cours d'écriture : l'aperçu précédent reste ; il sera relu à la prochaine modification.
            if (!it.img.tex) it.img.state = PreviewState::None;
            continue;
        }
        d.drop(it);
        Raw& raw = r.raw;
        SDL_Texture* t = SDL_CreateTexture(d.renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, raw.w, raw.h);
        if (!t || !SDL_UpdateTexture(t, nullptr, raw.frames[0].data(), raw.w * 4)) {
            if (t) SDL_DestroyTexture(t);
            it.img.state = PreviewState::None;
            continue;
        }
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
        it.img = {PreviewState::Ready, t, raw.w, raw.h, raw.srcW, raw.srcH, (int)raw.frames.size(), raw.alpha};
        it.bytes = (size_t)raw.w * raw.h * 4 * (raw.frames.size() > 1 ? raw.frames.size() + 1 : 1);
        it.frame = 0;
        it.frameAt = 0;
        if (raw.frames.size() > 1) it.frames = std::move(raw.frames), it.delays = std::move(raw.delays);
    }
    // Libère ce qui n'est plus affiché : après deux minutes, ou plus tôt si la place manque (le plus ancien d'abord).
    size_t total = 0;
    for (auto& [k, it] : d.items) total += it.bytes;
    while (true) {
        auto victim = d.items.end();
        for (auto i = d.items.begin(); i != d.items.end(); ++i)
            if (!i->second.queued && now - i->second.used > (total > kBudget ? 1.0 : 120.0) &&
                (victim == d.items.end() || i->second.used < victim->second.used))
                victim = i;
        if (victim == d.items.end()) break;
        total -= victim->second.bytes;
        d.drop(victim->second);
        d.items.erase(victim);
    }
}

bool PreviewStore::loading() const {
    for (auto& [k, it] : impl_->items)
        if (it.queued) return true;
    return false;
}

}  // namespace ui
