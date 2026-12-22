#include "workspace/ProjectTransfer.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <functional>
#include <map>
#include <thread>

#include "claude/History.h"
#include "claude/Orchestrator.h"
#include "claude/Transcript.h"
#include "claude/Verifier.h"
#include "util/Paths.h"
#include "util/Strings.h"
#include "util/Zip.h"
#include "workspace/Workspace.h"

namespace transfer {

using json = nlohmann::json;

namespace {


void setError(std::string* error, const std::string& msg) {
    if (error) *error = msg;
}

// Chemin UTF-8 avec « / », sans « / » final (sauf racine « C:/ » ou « / »).
std::string normSlash(std::string p) {
    std::replace(p.begin(), p.end(), '\\', '/');
    while (p.size() > 1 && p.back() == '/' && !(p.size() == 3 && p[1] == ':')) p.pop_back();
    return p;
}

bool isAbsolutePath(const std::string& p) { return (!p.empty() && (p[0] == '/' || p[0] == '\\')) || (p.size() >= 2 && p[1] == ':'); }

// `pathN` (normalisé) est-il sous `rootN` (normalisé) ? `rest` = chemin relatif (vide si égal).
bool underRoot(const std::string& pathN, const std::string& rootN, std::string& rest) {
    if (rootN.empty() || pathN.size() < rootN.size()) return false;
    if (util::toLower(pathN.substr(0, rootN.size())) != util::toLower(rootN)) return false;
    if (pathN.size() == rootN.size()) {
        rest.clear();
        return true;
    }
    if (pathN[rootN.size()] != '/') return false;
    rest = pathN.substr(rootN.size() + 1);
    return true;
}

std::string relName(const fs::path& p, const fs::path& root) {
    std::string r = util::pathToUtf8(p.lexically_relative(root));
    std::replace(r.begin(), r.end(), '\\', '/');
    return r;
}

std::string osName() {
#ifdef _WIN32
    return "windows";
#elif defined(__APPLE__)
    return "macos";
#else
    return "linux";
#endif
}

// Commande git synchrone (thread de travail uniquement).
bool runGit(claude::CommandRunner* r, const std::string& cwd, const std::vector<std::string>& args, std::string& out,
            int timeoutSeconds, Progress* progress) {
    out.clear();
    if (!r) return false;
    int id = r->start("git", args, cwd, timeoutSeconds);
    claude::CommandResult res;
    bool cancelled = false;
    while (!r->poll(id, res)) {
        if (progress && progress->cancel.load() && !cancelled) {
            r->cancel(id);
            cancelled = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    out = res.output.empty() ? res.error : res.output;
    return res.ok();
}

std::string firstLineOf(const std::string& s) { return util::firstLine(s, 200); }

// gh n'est pas toujours dans le PATH sous Windows (installé sans redémarrer la session).
std::string ghExe() {
#ifdef _WIN32
    std::error_code ec;
    const char* full = "C:/Program Files/GitHub CLI/gh.exe";
    if (fs::exists(full, ec)) return full;
#endif
    return "gh";
}

// Configuration de Git LFS passée en ligne de commande : ne dépend pas de `git lfs install` sur la machine.
std::vector<std::string> lfsConfig() {
    return {"-c", "filter.lfs.clean=git-lfs clean -- %f", "-c", "filter.lfs.smudge=git-lfs smudge -- %f",
            "-c", "filter.lfs.process=git-lfs filter-process", "-c", "filter.lfs.required=true"};
}

// Motif .gitattributes désignant exactement ce chemin (espaces et jokers neutralisés).
std::string attrPattern(const std::string& rel) {
    std::string out = "/";
    for (char c : rel) {
        if (c == ' ' || c == '\t') out += '?';
        else if (c == '*' || c == '?' || c == '[' || c == '\\' || c == '#' || c == '!') out += '\\', out += c;
        else out += c;
    }
    return out;
}

// Suppression d'un dossier temporaire contenant un dépôt git (objets en lecture seule sous Windows).
void removeTreeForce(const fs::path& root) {
    std::error_code ec;
    if (!fs::exists(root, ec)) return;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
        fs::permissions(it->path(), fs::perms::owner_all, fs::perm_options::add, ec);
    fs::remove_all(root, ec);
}

// Empreinte d'objet git dans une sortie où stdout et stderr sont mêlés (avertissements possibles).
std::string hashIn(const std::string& out) {
    for (const auto& raw : util::splitLines(out)) {
        std::string l = util::trim(raw);
        if ((l.size() == 40 || l.size() == 64) && l.find_first_not_of("0123456789abcdef") == std::string::npos) return l;
    }
    return {};
}

std::vector<std::string> concat(std::vector<std::string> a, const std::vector<std::string>& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

// Chemin entre guillemets de `git status` / `git ls-files` (caractères spéciaux échappés à la C).
std::string gitUnquote(const std::string& s) {
    if (s.size() < 2 || s.front() != '"' || s.back() != '"') return s;
    std::string out;
    for (size_t i = 1; i + 1 < s.size(); ++i) {
        char c = s[i];
        if (c != '\\' || i + 2 >= s.size()) {
            out += c;
            continue;
        }
        char n = s[++i];
        if (n >= '0' && n <= '7' && i + 2 < s.size()) {
            int v = (n - '0') * 64 + (s[i + 1] - '0') * 8 + (s[i + 2] - '0');
            out += (char)v;
            i += 2;
        } else if (n == 't') out += '\t';
        else if (n == 'n') out += '\n';
        else out += n;
    }
    return out;
}

// Dossiers jamais exportés en mode « tout le dossier » sans git (produits de compilation, dépendances, caches).
bool excludedDir(const std::string& name) {
    static const char* names[] = {".git", "node_modules", "__pycache__", ".venv", "venv", "build", ".vs",
                                  ".idea", ".cache", ".pytest_cache", "_fond", ".gradle", "target"};
    for (const char* n : names)
        if (name == n) return true;
    return util::startsWith(name, "cmake-build-");
}

// Fichiers réguliers sous `dir` (liens de dossiers non suivis : jonctions des worktrees, liens symboliques).
void walkFiles(const fs::path& dir, const std::function<void(const fs::path&)>& onFile, bool exclusions) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return;
    fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        const auto& e = *it;
        std::error_code e2;
        if (e.is_symlink(e2) || util::isDirectoryLink(e.path())) {
            if (e.is_directory(e2)) it.disable_recursion_pending();
            continue;
        }
        if (e.is_directory(e2)) {
            if (exclusions && excludedDir(util::pathToUtf8(e.path().filename()))) it.disable_recursion_pending();
            continue;
        }
        if (e.is_regular_file(e2)) onFile(e.path());
    }
}

// « cwd » d'une session Claude Code (premières lignes qui en portent un).
std::string sessionCwd(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::string line;
    for (int n = 0; n < 200 && std::getline(in, line); ++n) {
        auto p = line.find("\"cwd\":\"");
        if (p == std::string::npos) continue;
        size_t q = p + 6, e = q + 1;
        while (e < line.size() && line[e] != '"') e += line[e] == '\\' ? 2 : 1;
        if (e >= line.size()) continue;
        try {
            return json::parse(line.substr(q, e - q + 1)).get<std::string>();
        } catch (...) {
        }
    }
    return {};
}

fs::path claudeProjects(const fs::path& override) {
    return override.empty() ? util::claudeConfigDir() / "projects" : override;
}

}  // namespace

// --- Chemins -------------------------------------------------------------------------------------------------------

void PathMap::add(const std::string& from, const std::string& to) {
    std::string f = normSlash(util::trim(from));
    if (f.empty() || to.empty()) return;
    for (auto& r : rules_)
        if (util::toLower(r.first) == util::toLower(f)) return;  // la première règle donnée l'emporte
    rules_.emplace_back(f, to);
    std::stable_sort(rules_.begin(), rules_.end(),
                     [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
}

bool PathMap::apply(const std::string& in, std::string& out) const {
    if (in.empty() || !isAbsolutePath(in)) return false;
    std::string n = normSlash(in);
    for (const auto& [from, to] : rules_) {
        if (n.size() < from.size() || util::toLower(n.substr(0, from.size())) != util::toLower(from)) continue;
        std::string rest = n.substr(from.size());
        // Chemin entier seulement ; « <dossier>.agents » = worktrees des agents du dossier, déplacés avec lui.
        if (!rest.empty() && rest[0] != '/') {
            if (!util::startsWith(rest, ".agents") || (rest.size() > 7 && rest[7] != '/')) continue;
        }
        char sep = to.find('\\') != std::string::npos ? '\\'
                   : to.find('/') != std::string::npos ? '/'
#ifdef _WIN32
                                                       : '\\';
#else
                                                       : '/';
#endif
        std::string dst = to;
        while (dst.size() > 1 && (dst.back() == '/' || dst.back() == '\\') && !(dst.size() == 3 && dst[1] == ':'))
            dst.pop_back();
        if (sep != '/') std::replace(rest.begin(), rest.end(), '/', sep);
        out = dst + rest;
        return true;
    }
    return false;
}

std::string PathMap::map(const std::string& in) const {
    std::string out;
    return apply(in, out) ? out : in;
}

void remapJson(json& j, const PathMap& paths, const std::vector<std::pair<std::string, std::string>>* ids) {
    if (j.is_object()) {
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (it.key() == "entries") {  // transcript : historique, laissé tel quel, sauf les fichiers de ses aperçus
                if (it->is_array())
                    for (auto& e : *it)
                        for (const char* list : {"artifacts", "media"})
                            if (e.is_object() && e.contains(list)) remapJson(e[list], paths, nullptr);
                continue;
            }
            remapJson(it.value(), paths, ids);
        }
    } else if (j.is_array()) {
        for (auto& v : j) remapJson(v, paths, ids);
    } else if (j.is_string()) {
        const std::string& s = j.get_ref<const std::string&>();
        if (ids)
            for (const auto& [from, to] : *ids)
                if (s == from) {
                    j = to;
                    return;
                }
        std::string out;
        if (paths.apply(s, out)) j = out;
    }
}

std::string remapSessionCwd(const std::string& jsonl, const PathMap& paths) {
    static const std::string key = "\"cwd\":\"";
    std::string out;
    out.reserve(jsonl.size() + 256);
    size_t pos = 0;
    for (;;) {
        size_t p = jsonl.find(key, pos);
        if (p == std::string::npos) break;
        size_t q = p + key.size() - 1, e = q + 1;
        while (e < jsonl.size() && jsonl[e] != '"' && jsonl[e] != '\n') e += jsonl[e] == '\\' ? 2 : 1;
        if (e >= jsonl.size() || jsonl[e] != '"') break;
        out.append(jsonl, pos, q - pos);
        std::string lit = jsonl.substr(q, e - q + 1), mapped;
        try {
            std::string v = json::parse(lit).get<std::string>();
            out += paths.apply(v, mapped) ? json(mapped).dump() : lit;
        } catch (...) {
            out += lit;
        }
        pos = e + 1;
    }
    out.append(jsonl, pos, std::string::npos);
    return out;
}

const char* workFilesId(WorkFiles w) {
    switch (w) {
        case WorkFiles::None: return "none";
        case WorkFiles::All: return "all";
        case WorkFiles::Modified: break;
    }
    return "modified";
}

WorkFiles workFilesFromId(const std::string& id) {
    if (id == "none") return WorkFiles::None;
    if (id == "all") return WorkFiles::All;
    return WorkFiles::Modified;
}

// --- Export -------------------------------------------------------------------------------------------------------

ExportPlan planExport(const fs::path& projectDir, const std::string& cwdIn, const ExportOptions& opt,
                      claude::CommandRunner* git, Progress* progress) {
    ExportPlan plan;
    plan.projectDir = projectDir;
    plan.projectName = util::pathToUtf8(projectDir.filename());
    plan.cwd = cwdIn;
    std::error_code ec;
    if (!fs::is_directory(projectDir, ec)) {
        plan.error = "dossier du projet introuvable : " + util::pathToUtf8(projectDir);
        return plan;
    }
    const fs::path cwdPath = util::pathFromUtf8(cwdIn);
    plan.cwdExists = !cwdIn.empty() && fs::is_directory(cwdPath, ec);
    plan.gitRepo = plan.cwdExists && fs::exists(cwdPath / ".git", ec);
    const std::string cwdN = normSlash(cwdIn), agentsN = cwdN.empty() ? std::string() : cwdN + ".agents";

    std::set<std::string> names;
    enum class Cat { Project, Work, Agent, Claude };
    auto add = [&](const std::string& name, const fs::path& src, Cat cat) {
        if (!names.insert(name).second) return;
        std::error_code e;
        uint64_t size = fs::file_size(src, e);
        if (e) return;
        if (size > opt.largeThreshold || size >= 0xFFFFFFFFull) {
            // Trop gros pour l'archive : un fichier du dossier de travail peut partir par git, le reste est signalé.
            if (cat == Cat::Work) {
                plan.large.push_back({name, src, size});
                plan.largeBytes += size;
            } else {
                plan.skipped.push_back(util::pathToUtf8(src));
            }
            return;
        }
        plan.files.push_back({name, src, size});
        switch (cat) {
            case Cat::Project: plan.projectCount++, plan.projectBytes += size; break;
            case Cat::Work: plan.workCount++, plan.workBytes += size; break;
            case Cat::Agent: plan.agentCount++, plan.agentBytes += size; break;
            case Cat::Claude: plan.claudeCount++, plan.claudeBytes += size; break;
        }
    };

    // 1. Le dossier du projet (tout, y compris les fichiers de référence et l'état de l'orchestrateur)
    if (progress) progress->setStep("Lecture du projet…");
    std::vector<fs::path> convFiles;
    walkFiles(
        projectDir,
        [&](const fs::path& p) {
            const std::string fn = util::pathToUtf8(p.filename());
            if (util::endsWith(fn, ".tmp") || util::endsWith(fn, ".part")) return;
            if (util::endsWith(fn, ".conv.json")) convFiles.push_back(p);
            add("projet/" + relName(p, projectDir), p, Cat::Project);
        },
        false);

    // 2. Conversations : sessions Claude Code et fichiers modifiés par les outils Edit/Write
    std::map<std::string, std::string> edited;  // clé en minuscules → chemin absolu « / »
    struct Session {
        std::string id, cwd;
    };
    std::vector<Session> sessions;
    if (progress) progress->total = convFiles.size(), progress->done = 0;
    for (const auto& f : convFiles) {
        if (progress && progress->cancel.load()) break;
        if (progress) progress->setStep("Lecture des conversations… " + util::pathToUtf8(f.filename())), progress->done++;
        std::string txt;
        if (!util::readFile(f, txt)) continue;
        json j = json::parse(txt, nullptr, false);
        if (!j.is_object()) continue;
        plan.conversations++;
        std::string ccwd = j.value("cwd", std::string());
        if (ccwd.empty()) ccwd = cwdIn;
        std::string sid = j.value("claudeSessionId", std::string());
        if (!sid.empty()) sessions.push_back({sid, ccwd});
        if (opt.work == WorkFiles::None) continue;
        std::vector<claude::Entry> ents;
        for (const auto& e : j.value("entries", json::array()))
            if (e.value("kind", "") == "tool") ents.push_back(claude::entryFromJson(e));
        for (const auto& fe : claude::fileEditsSince(ents, 0, std::string())) {
            std::string abs = fe.path;
            if (!isAbsolutePath(abs)) abs = normSlash(ccwd) + "/" + abs;
            abs = normSlash(abs);
            edited.emplace(util::toLower(abs), abs);
        }
    }

    // 3. Fichiers de travail
    if (opt.work != WorkFiles::None && plan.cwdExists) {
        if (progress) progress->setStep("Inventaire des fichiers de travail…");
        for (const auto& [key, abs] : edited) {
            std::string rest;
            const fs::path p = util::pathFromUtf8(abs);
            if (!agentsN.empty() && underRoot(abs, agentsN, rest)) {
                auto slash = rest.find('/');
                if (slash == std::string::npos) continue;
                if (fs::is_regular_file(p, ec)) add("agents/" + rest, p, Cat::Agent);
                else plan.missing.push_back(abs);
            } else if (underRoot(abs, cwdN, rest) && !rest.empty()) {
                if (fs::is_regular_file(p, ec)) add("travail/" + rest, p, Cat::Work);
                else plan.missing.push_back(abs);
            } else {
                plan.outside.push_back(abs);
            }
        }
        auto addRel = [&](const std::string& rel) {
            if (rel.empty() || util::startsWith(rel, ".git/")) return;
            const fs::path p = cwdPath / util::pathFromUtf8(rel);
            std::error_code e;
            if (fs::is_regular_file(p, e) && !fs::is_symlink(p, e)) add("travail/" + rel, p, Cat::Work);
        };
        std::string out;
        if (opt.work == WorkFiles::Modified) {
            // Modifications non commitées (fichiers créés par des commandes, que les outils Edit/Write ne voient pas)
            if (plan.gitRepo &&
                runGit(git, cwdIn, {"-c", "core.quotepath=off", "status", "--porcelain", "--untracked-files=all"}, out,
                       120, progress)) {
                for (const auto& line : util::splitLines(out)) {
                    if (line.size() < 4 || line[2] != ' ') continue;
                    if (line[0] == 'D' || line[1] == 'D') continue;
                    std::string path = line.substr(3);
                    if (auto arrow = path.find(" -> "); arrow != std::string::npos) path = path.substr(arrow + 4);
                    addRel(gitUnquote(path));
                }
            }
        } else {
            bool listed = false;
            if (plan.gitRepo && runGit(git, cwdIn,
                                       {"-c", "core.quotepath=off", "ls-files", "--cached", "--others", "--exclude-standard"},
                                       out, 300, progress)) {
                listed = true;
                for (const auto& line : util::splitLines(out))
                    if (!util::startsWith(line, "warning:") && !util::startsWith(line, "fatal:")) addRel(gitUnquote(line));
            }
            if (!listed) walkFiles(cwdPath, [&](const fs::path& p) { add("travail/" + relName(p, cwdPath), p, Cat::Work); }, true);
        }
        // Comptes rendus complets, tests d'acceptation cachés… (non versionnés : .gitignore « * »)
        walkFiles(cwdPath / ".claudedesk", [&](const fs::path& p) { add("travail/" + relName(p, cwdPath), p, Cat::Work); },
                  false);
    }

    // 4. Sessions Claude Code (reprise des conversations) et mémoire du dossier de travail
    if (opt.claudeHistory) {
        if (progress) progress->setStep("Recherche des sessions Claude Code…");
        const fs::path root = claudeProjects(opt.claudeProjectsDir);
        std::vector<std::string> allDirs;
        bool listedDirs = false;
        std::map<std::string, std::string> dirCwd;
        std::set<std::string> seen;
        for (const auto& s : sessions) {
            if (!seen.insert(s.id).second) continue;
            std::string found;
            const std::string guess = claude::encodeProjectDir(s.cwd);
            if (!s.cwd.empty() && fs::exists(root / util::pathFromUtf8(guess) / util::pathFromUtf8(s.id + ".jsonl"), ec))
                found = guess;
            if (found.empty()) {
                if (!listedDirs) {
                    listedDirs = true;
                    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
                        if (it->is_directory()) allDirs.push_back(util::pathToUtf8(it->path().filename()));
                }
                for (const auto& d : allDirs)
                    if (fs::exists(root / util::pathFromUtf8(d) / util::pathFromUtf8(s.id + ".jsonl"), ec)) {
                        found = d;
                        break;
                    }
            }
            if (found.empty()) {
                plan.sessionsMissing++;
                continue;
            }
            plan.sessionsFound++;
            const fs::path dir = root / util::pathFromUtf8(found);
            const fs::path file = dir / util::pathFromUtf8(s.id + ".jsonl");
            if (!dirCwd.count(found)) {
                std::string c = sessionCwd(file);
                dirCwd[found] = c.empty() ? s.cwd : c;
            }
            add("claude/" + found + "/" + s.id + ".jsonl", file, Cat::Claude);
            walkFiles(dir / util::pathFromUtf8(s.id),
                      [&](const fs::path& p) { add("claude/" + found + "/" + relName(p, dir), p, Cat::Claude); }, false);
        }
        if (!cwdIn.empty()) {
            const std::string enc = claude::encodeProjectDir(cwdIn);
            const fs::path dir = root / util::pathFromUtf8(enc);
            bool any = false;
            walkFiles(dir / "memory", [&](const fs::path& p) {
                add("claude/" + enc + "/" + relName(p, dir), p, Cat::Claude);
                any = true;
            }, false);
            if (any && !dirCwd.count(enc)) dirCwd[enc] = cwdIn;
        }
        for (const auto& [d, c] : dirCwd) plan.claudeDirs.push_back({{"dir", d}, {"cwd", c}});
    }

    // 5. Dépôt git : adresse du dépôt distant (rétablie après un clone depuis l'archive) et branche
    if (plan.gitRepo && git) {
        std::string out;
        if (runGit(git, cwdIn, {"config", "--get", "remote.origin.url"}, out, 30, progress)) plan.originUrl = util::trim(out);
        if (runGit(git, cwdIn, {"rev-parse", "--abbrev-ref", "HEAD"}, out, 30, progress)) plan.branch = util::trim(out);
    }
    std::sort(plan.outside.begin(), plan.outside.end());

    // 6. Archive trop lourde : les plus gros fichiers de travail passent aussi par git
    if (plan.totalBytes() > opt.archiveLimit) {
        std::vector<size_t> work;
        for (size_t i = 0; i < plan.files.size(); ++i)
            if (util::startsWith(plan.files[i].name, "travail/")) work.push_back(i);
        std::sort(work.begin(), work.end(), [&](size_t a, size_t b) { return plan.files[a].size > plan.files[b].size; });
        std::set<size_t> moved;
        for (size_t i : work) {
            if (plan.totalBytes() <= opt.archiveLimit) break;
            const PlannedFile& f = plan.files[i];
            plan.large.push_back(f);
            plan.largeBytes += f.size;
            plan.workBytes -= f.size;
            plan.workCount--;
            moved.insert(i);
        }
        std::vector<PlannedFile> keep;
        for (size_t i = 0; i < plan.files.size(); ++i)
            if (!moved.count(i)) keep.push_back(std::move(plan.files[i]));
        plan.files = std::move(keep);
    }
    std::sort(plan.large.begin(), plan.large.end(), [](const PlannedFile& a, const PlannedFile& b) { return a.size > b.size; });

    // 7. Outils pour l'envoi par git (seulement s'il y a de gros fichiers)
    if (!plan.large.empty() && git) {
        if (progress) progress->setStep("Vérification de git, Git LFS et GitHub…");
        plan.tools.checked = true;
        std::string out;
        plan.tools.git = runGit(git, plan.cwdExists ? cwdIn : std::string(), {"--version"}, out, 30, progress);
        plan.tools.lfs = plan.tools.git && runGit(git, plan.cwdExists ? cwdIn : std::string(), {"lfs", "version"}, out, 30, progress);
        int id = git->start(ghExe(), {"api", "user", "--jq", ".login"}, plan.cwdExists ? cwdIn : std::string(), 30);
        claude::CommandResult res;
        while (!git->poll(id, res)) std::this_thread::sleep_for(std::chrono::milliseconds(15));
        plan.tools.gh = res.error.empty();
        if (res.ok()) plan.tools.ghAccount = util::trim(res.output);
    }
    if (progress) progress->setStep("");
    return plan;
}

std::string githubRepoName(const std::string& projectName) {
    std::string out;
    for (unsigned char c : projectName) {
        if (std::isalnum(c) || c == '.' || c == '_' || c == '-') out += (char)c;
        else if (!out.empty() && out.back() != '-') out += '-';
    }
    while (!out.empty() && (out.back() == '-' || out.back() == '.')) out.pop_back();
    while (!out.empty() && (out.front() == '-' || out.front() == '.')) out.erase(0, 1);
    return out.empty() ? std::string("projet-claudedesk") : out;
}

namespace {

// Envoi des gros fichiers par git : dépôt créé au besoin, distant créé au besoin, commit des fichiers par Git LFS sur
// la branche kTransferBranch construit avec un index temporaire (l'index, les branches et le dossier de
// l'utilisateur ne changent pas), puis push sans forcer. `info` reçoit ce que le manifeste doit retenir.
bool pushLargeFiles(const ExportPlan& plan, const ExportOptions& opt, claude::CommandRunner* git, Progress* progress,
                    json& info, std::string* error) {
    auto fail = [&](const std::string& msg) {
        setError(error, "envoi des gros fichiers par git : " + msg);
        return false;
    };
    if (!git) return fail("git indisponible");
    const std::string cwd = plan.cwd;
    const fs::path cwdPath = util::pathFromUtf8(cwd);
    std::error_code ec;
    std::string out;
    if (!runGit(git, cwd, {"lfs", "version"}, out, 30, progress))
        return fail("Git LFS n'est pas installé (https://git-lfs.com) — il transporte les fichiers de plus de 100 Mo");
    bool repoCreated = false, remoteCreated = false;
    if (!fs::exists(cwdPath / ".git", ec)) {
        if (progress) progress->setStep("Création du dépôt git…");
        if (!runGit(git, cwd, {"init", "-b", "main"}, out, 60, progress)) return fail("git init : " + firstLineOf(out));
        repoCreated = true;
    }
    std::string url;
    if (runGit(git, cwd, {"config", "--get", "remote.origin.url"}, out, 30, progress)) url = util::trim(out);
    if (url.empty()) {
        if (opt.remote == LargeRemote::Url) {
            if (util::trim(opt.remoteUrl).empty()) return fail("aucune adresse de dépôt");
            if (!runGit(git, cwd, {"remote", "add", "origin", util::trim(opt.remoteUrl)}, out, 30, progress))
                return fail("git remote add : " + firstLineOf(out));
        } else {
            if (progress) progress->setStep("Création du dépôt GitHub privé…");
            const std::string name = githubRepoName(opt.githubName.empty() ? plan.projectName : opt.githubName);
            int id = git->start(ghExe(), {"repo", "create", name, "--private", "--source", cwd, "--remote", "origin"}, cwd, 180);
            claude::CommandResult res;
            while (!git->poll(id, res)) std::this_thread::sleep_for(std::chrono::milliseconds(15));
            if (!res.ok()) return fail("gh repo create : " + firstLineOf(res.output.empty() ? res.error : res.output));
        }
        remoteCreated = true;
        if (runGit(git, cwd, {"config", "--get", "remote.origin.url"}, out, 30, progress)) url = util::trim(out);
        if (url.empty()) return fail("distant « origin » introuvable après sa création");
    }

    // Index temporaire + attributs temporaires (rien d'écrit dans .gitattributes ni dans l'index de l'utilisateur)
    if (progress) progress->setStep("Préparation des gros fichiers (Git LFS)…");
    std::string gitDir;
    if (!runGit(git, cwd, {"rev-parse", "--absolute-git-dir"}, out, 30, progress)) return fail("dépôt illisible");
    gitDir = util::trim(out);
    const fs::path tmp = util::pathFromUtf8(gitDir) / "claudedesk-transfert";
    removeTreeForce(tmp);
    fs::create_directories(tmp, ec);
    std::string attrs, cwdN = normSlash(cwd);
    std::vector<std::string> rels;
    for (const auto& f : plan.large) {
        const std::string rel = f.name.substr(8);  // « travail/ »
        rels.push_back(rel);
        attrs += attrPattern(rel) + " filter=lfs diff=lfs merge=lfs -text\n";
    }
    const fs::path attrFile = tmp / "attributes";
    if (!util::writeFileAtomic(attrFile, attrs)) return fail("écriture impossible dans " + gitDir);
    claude::ProcessRunner idx;  // même git, avec l'index temporaire
    idx.env = {{"GIT_INDEX_FILE", util::pathToUtf8(tmp / "index")}};
    const std::vector<std::string> cfg = concat(lfsConfig(), {"-c", "core.attributesFile=" + util::pathToUtf8(attrFile),
                                                               "-c", "core.autocrlf=false"});
    for (size_t i = 0; i < rels.size(); i += 40) {
        if (progress && progress->cancel.load()) return fail("annulé");
        std::vector<std::string> args = concat(cfg, {"add", "-f", "--"});
        for (size_t k = i; k < rels.size() && k < i + 40; ++k) args.push_back(rels[k]);
        if (progress) progress->setStep("Git LFS : " + rels[i] + (rels.size() > 1 ? " …" : ""));
        if (!runGit(&idx, cwd, args, out, 3600, progress)) return fail("git add : " + firstLineOf(out));
    }
    // .gitattributes DANS le commit : le clone de l'autre machine sait que ces fichiers sont dans LFS.
    if (!runGit(&idx, cwd, {"hash-object", "-w", util::pathToUtf8(attrFile)}, out, 30, progress))
        return fail("git hash-object : " + firstLineOf(out));
    const std::string attrBlob = hashIn(out);
    if (attrBlob.empty()) return fail("git hash-object : " + firstLineOf(out));
    if (!runGit(&idx, cwd, {"update-index", "--add", "--cacheinfo", "100644," + attrBlob + ",.gitattributes"}, out, 30, progress))
        return fail("git update-index : " + firstLineOf(out));
    if (!runGit(&idx, cwd, {"write-tree"}, out, 120, progress) || hashIn(out).empty())
        return fail("git write-tree : " + firstLineOf(out));
    const std::string tree = hashIn(out);

    // Parent : la branche de transfert du distant (envoi précédent, peut-être depuis l'autre machine), sinon la locale
    std::string parent;
    const std::string ref = std::string("refs/heads/") + kTransferBranch;
    if (runGit(git, cwd, {"fetch", "--no-tags", "origin", ref}, out, 600, progress) &&
        runGit(git, cwd, {"rev-parse", "FETCH_HEAD"}, out, 30, progress))
        parent = hashIn(out);
    else if (runGit(git, cwd, {"rev-parse", "--verify", "--quiet", ref}, out, 30, progress))
        parent = hashIn(out);
    std::vector<std::string> commitArgs;
    std::string who;
    if (!runGit(git, cwd, {"config", "user.name"}, who, 30, progress) || util::trim(who).empty())
        commitArgs = {"-c", "user.name=ClaudeDesk", "-c", "user.email=claudedesk@localhost"};
    commitArgs = concat(commitArgs, {"commit-tree", tree, "-m",
                                     "ClaudeDesk : gros fichiers du projet « " + plan.projectName + " » (transfert)"});
    if (!parent.empty()) commitArgs.insert(commitArgs.end(), {"-p", parent});
    if (!runGit(git, cwd, commitArgs, out, 60, progress) || hashIn(out).empty())
        return fail("git commit-tree : " + firstLineOf(out));
    const std::string commit = hashIn(out);
    if (!runGit(git, cwd, {"update-ref", ref, commit}, out, 30, progress)) return fail("git update-ref : " + firstLineOf(out));

    // Envoi : d'abord les objets LFS, puis la branche (jamais forcé)
    if (progress) progress->setStep("Envoi des gros fichiers (Git LFS)… " + url);
    if (!runGit(git, cwd, concat(lfsConfig(), {"lfs", "push", "origin", kTransferBranch}), out, 6 * 3600, progress))
        return fail("git lfs push : " + firstLineOf(out));
    if (progress) progress->setStep("Envoi de la branche " + std::string(kTransferBranch) + "…");
    if (!runGit(git, cwd, concat(lfsConfig(), {"push", "origin", ref + ":" + ref}), out, 1800, progress))
        return fail("git push : " + firstLineOf(out));
    removeTreeForce(tmp);
    // Les objets LFS sont sur le distant : leur copie locale (un doublon des gros fichiers dans .git/lfs) est libérée.
    if (runGit(git, cwd, {"ls-tree", "-r", commit}, out, 120, progress)) {
        for (const auto& line : util::splitLines(out)) {
            auto tab = line.find('\t');
            if (tab == std::string::npos || line.find(" blob ") == std::string::npos) continue;
            const std::string blob = hashIn(line.substr(line.find(" blob ") + 6, tab - line.find(" blob ") - 6));
            std::string ptr;
            if (blob.empty() || !runGit(git, cwd, {"cat-file", "-p", blob}, ptr, 30, progress)) continue;
            auto o = ptr.find("oid sha256:");
            if (o == std::string::npos) continue;
            const std::string oid = ptr.substr(o + 11, 64);
            if (oid.size() == 64)
                fs::remove(util::pathFromUtf8(gitDir) / "lfs" / "objects" / oid.substr(0, 2) / oid.substr(2, 2) / oid, ec);
        }
    }
    json files = json::array();
    for (const auto& f : plan.large) files.push_back({{"name", f.name}, {"size", f.size}});
    info = {{"remote", url},          {"branch", kTransferBranch}, {"commit", commit},          {"lfs", true},
            {"files", files},         {"bytes", plan.largeBytes},  {"repoCreated", repoCreated}, {"remoteCreated", remoteCreated}};
    return true;
}

}  // namespace

bool writeExport(const ExportPlan& plan, const ExportOptions& opt, const fs::path& zip, claude::CommandRunner* git,
                 Progress* progress, std::string* error) {
    // Gros fichiers par git d'abord : en cas d'échec, aucune archive incomplète n'est produite.
    json largeInfo;
    if (opt.largeViaGit && !plan.large.empty() && !plan.cwd.empty()) {
        if (!pushLargeFiles(plan, opt, git, progress, largeInfo, error)) return false;
    }
    fs::path part = zip;
    part += ".part";
    std::error_code ec;
    util::ZipWriter w;
    if (!w.open(part, error)) return false;
    auto fail = [&](const std::string& msg) {
        setError(error, msg);
        w.finish();
        std::error_code e;
        fs::remove(part, e);
        return false;
    };
    if (progress) progress->total = plan.totalBytes(), progress->done = 0;
    std::vector<std::string> vanished;
    for (const auto& f : plan.files) {
        if (progress && progress->cancel.load()) return fail("annulé");
        if (progress) progress->setStep("Archivage… " + f.name);
        std::string err;
        uint64_t before = progress ? progress->done.load() : 0;
        if (!w.addFile(f.name, f.source, &err, [&](uint64_t n) { if (progress) progress->done += n; },
                       progress ? &progress->cancel : nullptr)) {
            if (util::startsWith(err, "illisible")) {  // supprimé depuis l'inventaire : on continue
                vanished.push_back(f.name);
                if (progress) progress->done = before + f.size;
                continue;
            }
            return fail(err);
        }
    }
    bool bundled = false;
    std::string bundleNote;
    if (opt.gitBundle && plan.gitRepo) {
        if (progress) progress->setStep("Historique git (git bundle)…");
        fs::path tmp = part;
        tmp += ".bundle";
        std::string out;
        if (!git) bundleNote = "git indisponible";
        else if (runGit(git, plan.cwd, {"bundle", "create", util::pathToUtf8(tmp), "--exclude=refs/heads/claudedesk/*", "--all"},
                          out, 1800, progress)) {
            std::string err;
            if (!w.addFile("git/depot.bundle", tmp, &err, {}, progress ? &progress->cancel : nullptr)) {
                fs::remove(tmp, ec);
                return fail(err);
            }
            bundled = true;
        } else {
            bundleNote = firstLineOf(out);
        }
        fs::remove(tmp, ec);
    }
    json m = {
        {"format", kFormat},
        {"version", kFormatVersion},
        {"created", util::isoFromUnix(util::nowUnix())},
        {"os", osName()},
        {"project", {{"name", plan.projectName}, {"conversations", plan.conversations}}},
        {"source",
         {{"projectDir", util::pathToUtf8(plan.projectDir)},
          {"workspace", util::pathToUtf8(plan.projectDir.parent_path())},
          {"cwd", plan.cwd},
          {"home", util::pathToUtf8(util::homeDir())}}},
        {"options",
         {{"work", workFilesId(opt.work)}, {"claudeHistory", opt.claudeHistory}, {"gitBundle", opt.gitBundle}}},
        {"counts",
         {{"project", plan.projectCount},
          {"work", plan.workCount},
          {"agents", plan.agentCount},
          {"claude", plan.claudeCount},
          {"sessions", plan.sessionsFound},
          {"sessionsMissing", plan.sessionsMissing},
          {"bytes", plan.totalBytes()}}},
        {"claudeDirs", plan.claudeDirs},
        {"git", {{"bundle", bundled}, {"originUrl", plan.originUrl}, {"branch", plan.branch}, {"note", bundleNote}}},
        {"outside", plan.outside},
        {"missing", plan.missing},
        {"skipped", plan.skipped},
        {"vanished", vanished},
    };
    if (!largeInfo.is_null()) m["largeFiles"] = largeInfo;
    else if (!plan.large.empty()) {  // gros fichiers laissés de côté : listés pour l'utilisateur
        json left = json::array();
        for (const auto& f : plan.large) left.push_back({{"name", f.name}, {"size", f.size}});
        m["largeLeft"] = left;
    }
    if (!w.addData(kManifestName, m.dump(2, ' ', false, json::error_handler_t::replace), error)) return fail(*error);
    if (!w.finish(error)) {
        fs::remove(part, ec);
        return false;
    }
    fs::remove(zip, ec);
    fs::rename(part, zip, ec);
    if (ec) {
        setError(error, "impossible de renommer l'archive : " + ec.message());
        return false;
    }
    if (progress) progress->setStep("");
    return true;
}

// --- Import -------------------------------------------------------------------------------------------------------

namespace {

bool parseManifest(const util::ZipReader& z, Manifest& m, std::string* error) {
    const auto* it = z.find(kManifestName);
    if (!it) {
        setError(error, "ce fichier n'est pas un export de projet ClaudeDesk (manifeste absent)");
        return false;
    }
    std::string txt;
    if (!z.read(*it, txt, error)) return false;
    json j = json::parse(txt, nullptr, false);
    if (!j.is_object() || j.value("format", "") != kFormat) {
        setError(error, "manifeste illisible ou d'un autre format");
        return false;
    }
    if (j.value("version", 0) > kFormatVersion) {
        setError(error, "archive faite par une version plus récente de ClaudeDesk : mettez ClaudeDesk à jour");
        return false;
    }
    m.raw = j;
    const json proj = j.value("project", json::object()), src = j.value("source", json::object()),
               counts = j.value("counts", json::object()), g = j.value("git", json::object());
    m.project = proj.value("name", std::string("Projet importé"));
    m.conversations = proj.value("conversations", 0);
    m.created = j.value("created", std::string());
    m.sourceOs = j.value("os", std::string());
    m.sourceCwd = src.value("cwd", std::string());
    m.sourceProjectDir = src.value("projectDir", std::string());
    m.sourceHome = src.value("home", std::string());
    m.work = j.value("options", json::object()).value("work", std::string("modified"));
    m.projectFiles = counts.value("project", 0);
    m.workFiles = counts.value("work", 0);
    m.agentFiles = counts.value("agents", 0);
    m.claudeFiles = counts.value("claude", 0);
    m.bytes = counts.value("bytes", (uint64_t)0);
    m.originUrl = g.value("originUrl", std::string());
    m.branch = g.value("branch", std::string());
    m.hasBundle = z.find("git/depot.bundle") != nullptr;
    if (const json lf = j.value("largeFiles", json::object()); lf.is_object() && !lf.empty()) {
        m.largeRemote = lf.value("remote", std::string());
        m.largeBranch = lf.value("branch", std::string(kTransferBranch));
        m.largeCommit = lf.value("commit", std::string());
        m.largeCount = (int)lf.value("files", json::array()).size();
        m.largeBytes = lf.value("bytes", (uint64_t)0);
    }
    for (const auto& i : z.items())
        if (util::startsWith(i.name, "claude/")) {
            m.hasClaude = true;
            break;
        }
    return true;
}

enum class Placed { Created, Replaced, Identical, Failed };

// Range `dest` dans `backup` (déplacement, sinon copie). Faux si impossible.
bool backupFile(const fs::path& dest, const fs::path& backup) {
    std::error_code ec;
    fs::create_directories(backup.parent_path(), ec);
    fs::remove(backup, ec);
    fs::rename(dest, backup, ec);
    if (!ec) return true;
    ec.clear();
    fs::copy_file(dest, backup, fs::copy_options::overwrite_existing, ec);
    return !ec;
}

Placed place(const util::ZipReader& z, const util::ZipReader::Item& it, const fs::path& dest, const fs::path& backup,
             Progress* progress, std::string* error) {
    std::error_code ec;
    auto onBytes = [&](uint64_t n) { if (progress) progress->done += n; };
    bool existed = fs::exists(dest, ec);
    if (existed) {
        uint32_t crc = 0;
        uint64_t size = 0;
        if (fs::is_regular_file(dest, ec) && util::crc32File(dest, crc, &size) && size == it.size && crc == it.crc) {
            onBytes(it.size);
            return Placed::Identical;
        }
        if (!fs::is_regular_file(dest, ec)) {
            setError(error, util::pathToUtf8(dest) + " existe déjà et n'est pas un fichier");
            return Placed::Failed;
        }
        if (!backupFile(dest, backup)) {
            setError(error, "sauvegarde impossible avant remplacement : " + util::pathToUtf8(dest));
            return Placed::Failed;
        }
    }
    if (!z.extract(it, dest, error, onBytes, progress ? &progress->cancel : nullptr)) return Placed::Failed;
    return existed ? Placed::Replaced : Placed::Created;
}

// Même règle que place(), depuis un fichier du disque (déplacé, ou copié s'il est sur un autre volume).
Placed placeFromDisk(const fs::path& src, const fs::path& dest, const fs::path& backup, std::string* error) {
    std::error_code ec;
    bool existed = fs::exists(dest, ec);
    if (existed) {
        uint32_t a = 0, b = 0;
        uint64_t sa = 0, sb = 0;
        if (fs::is_regular_file(dest, ec) && util::crc32File(dest, a, &sa) && util::crc32File(src, b, &sb) && sa == sb && a == b)
            return Placed::Identical;
        if (!fs::is_regular_file(dest, ec) || !backupFile(dest, backup)) {
            setError(error, "sauvegarde impossible avant remplacement : " + util::pathToUtf8(dest));
            return Placed::Failed;
        }
    }
    fs::create_directories(dest.parent_path(), ec);
    fs::rename(src, dest, ec);
    if (ec) {
        ec.clear();
        fs::copy_file(src, dest, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            setError(error, "copie impossible vers " + util::pathToUtf8(dest) + " : " + ec.message());
            return Placed::Failed;
        }
    }
    return existed ? Placed::Replaced : Placed::Created;
}

void count(ImportResult& r, Placed p) {
    if (p == Placed::Created) r.created++;
    else if (p == Placed::Replaced) r.replaced++;
    else if (p == Placed::Identical) r.identical++;
}

// Gros fichiers envoyés par git à l'export : clone de la branche de transfert dans un dossier temporaire (le dépôt
// de travail n'est pas touché), puis placement des fichiers. Un échec n'arrête pas l'import : il est expliqué.
void fetchLargeFiles(const Manifest& m, const ImportOptions& opt, claude::CommandRunner* git, Progress* progress,
                     ImportResult& r) {
    const std::string branch = m.largeBranch.empty() ? std::string(kTransferBranch) : m.largeBranch;
    const std::string manual = "à la main : git clone --branch " + branch + " " + m.largeRemote;
    std::string out;
    if (!runGit(git, std::string(), {"lfs", "version"}, out, 30, progress)) {
        r.notes.push_back("Gros fichiers non récupérés : Git LFS n'est pas installé (https://git-lfs.com). Ensuite, " + manual);
        return;
    }
    std::error_code ec;
    const fs::path tmp = opt.backupDir / "_git-transfert";
    removeTreeForce(tmp);
    fs::create_directories(tmp.parent_path(), ec);
    if (progress) progress->setStep("Récupération des gros fichiers depuis git… " + m.largeRemote);
    std::vector<std::string> args = {"clone", "--depth", "1", "--no-tags", "--single-branch", "--branch", branch,
                                     "--config", "filter.lfs.process=git-lfs filter-process",
                                     "--config", "filter.lfs.smudge=git-lfs smudge -- %f",
                                     "--config", "filter.lfs.clean=git-lfs clean -- %f",
                                     "--config", "filter.lfs.required=true",
                                     m.largeRemote, util::pathToUtf8(tmp)};
    if (!runGit(git, util::pathToUtf8(tmp.parent_path()), args, out, 6 * 3600, progress)) {
        r.notes.push_back("Gros fichiers non récupérés (" + firstLineOf(out) + "). " + manual);
        removeTreeForce(tmp);
        return;
    }
    // La version de l'export, même si la branche a avancé depuis (autre export)
    const std::string dir = util::pathToUtf8(tmp);
    if (!m.largeCommit.empty() && runGit(git, dir, {"rev-parse", "HEAD"}, out, 30, progress) && hashIn(out) != m.largeCommit) {
        if (!(runGit(git, dir, {"fetch", "--depth", "1", "origin", m.largeCommit}, out, 3600, progress) &&
              runGit(git, dir, {"checkout", "-q", m.largeCommit}, out, 3600, progress)))
            r.notes.push_back("Gros fichiers : version la plus récente de la branche " + branch + " (celle de l'export est introuvable).");
    }
    const fs::path cwdPath = util::pathFromUtf8(opt.cwd);
    int missing = 0;
    for (const auto& f : m.raw.value("largeFiles", json::object()).value("files", json::array())) {
        const std::string name = f.value("name", std::string());
        if (!util::startsWith(name, "travail/")) continue;
        const std::string rel = name.substr(8);
        if (!util::safeZipName(rel)) continue;
        const fs::path src = tmp / util::pathFromUtf8(rel);
        std::string head;
        if (!fs::is_regular_file(src, ec)) {
            missing++;
            continue;
        }
        if (fs::file_size(src, ec) < 1024 && util::readFile(src, head) && util::startsWith(head, "version https://git-lfs")) {
            r.notes.push_back("« " + rel + " » : le contenu Git LFS n'a pas été téléchargé (pointeur seul). " + manual);
            continue;
        }
        if (progress) progress->setStep("Gros fichiers… " + rel);
        std::string err;
        Placed p = placeFromDisk(src, cwdPath / util::pathFromUtf8(rel), opt.backupDir / "travail" / util::pathFromUtf8(rel), &err);
        if (p == Placed::Failed) {
            r.notes.push_back("« " + rel + " » non placé : " + err);
            continue;
        }
        count(r, p);
        r.largeFiles++;
    }
    if (missing) r.notes.push_back(std::to_string(missing) + " gros fichier(s) absent(s) de la branche " + branch + ".");
    removeTreeForce(tmp);
}

}  // namespace

bool readManifest(const fs::path& zip, Manifest& m, std::string* error) {
    util::ZipReader z;
    if (!z.open(zip, error)) return false;
    return parseManifest(z, m, error);
}

std::string suggestCwd(const Manifest& m, const fs::path& documentsDir) {
    if (m.sourceCwd.empty()) return {};
    PathMap home;
    if (!m.sourceHome.empty()) home.add(m.sourceHome, util::pathToUtf8(util::homeDir()));
    std::string cand = home.map(m.sourceCwd);
    std::string n = normSlash(cand);
    std::string name = n.substr(n.find_last_of('/') + 1);
    if (name.empty()) name = m.project;
    std::error_code ec;
#ifndef _WIN32
    const bool foreign = cand.size() >= 2 && cand[1] == ':';  // chemin Windows sur macOS / Linux
#else
    const bool foreign = !cand.empty() && cand[0] == '/';     // chemin macOS / Linux sous Windows
#endif
    if (!foreign) {
        fs::path p = util::pathFromUtf8(cand);
        if (p.has_parent_path() && fs::is_directory(p.parent_path(), ec)) return util::pathToUtf8(p.make_preferred());
    }
    return util::pathToUtf8(documentsDir / "Projets" / util::pathFromUtf8(util::sanitizeFileName(name)));
}

bool importProject(const fs::path& zip, const fs::path& stagingDir, const fs::path& finalProjectDir,
                   const ImportOptions& opt, claude::CommandRunner* git, Progress* progress, ImportResult& r,
                   std::string* error) {
    util::ZipReader z;
    if (!z.open(zip, error)) return false;
    Manifest m;
    if (!parseManifest(z, m, error)) return false;
    std::error_code ec;
    if (fs::exists(stagingDir, ec)) {
        setError(error, "le dossier d'import existe déjà : " + util::pathToUtf8(stagingDir));
        return false;
    }
    if (opt.backupDir.empty()) {
        setError(error, "aucun dossier de sauvegarde");
        return false;
    }
    auto isCancelled = [&] { return progress && progress->cancel.load(); };

    PathMap map;
    if (!m.sourceCwd.empty() && !opt.cwd.empty()) map.add(m.sourceCwd, opt.cwd);
    if (!m.sourceProjectDir.empty()) map.add(m.sourceProjectDir, util::pathToUtf8(finalProjectDir));
    if (!m.sourceHome.empty()) map.add(m.sourceHome, util::pathToUtf8(util::homeDir()));

    uint64_t total = 0;
    for (const auto& it : z.items())
        if (!it.isDir()) total += it.size;
    if (progress) progress->total = total, progress->done = 0;
    auto skipBytes = [&](const util::ZipReader::Item& it) { if (progress) progress->done += it.size; };

    // 1. Historique git : d'abord, pour que le clone crée le dossier de travail avant d'y écrire les fichiers
    const fs::path cwdPath = util::pathFromUtf8(opt.cwd);
    if (const auto* b = z.find("git/depot.bundle")) {
        if (opt.gitBundle && !opt.cwd.empty() && git) {
            if (progress) progress->setStep("Historique git…");
            const fs::path bundle = opt.backupDir / "depot.bundle";
            std::string err, out;
            if (!z.extract(*b, bundle, &err, [&](uint64_t n) { if (progress) progress->done += n; },
                           progress ? &progress->cancel : nullptr)) {
                r.notes.push_back("Historique git non restauré : " + err);
            } else {
                const std::string bundleS = util::pathToUtf8(bundle);
                bool keepBundle = false;
                const bool exists = fs::exists(cwdPath, ec);
                const bool empty = !exists || fs::is_empty(cwdPath, ec);
                if (fs::exists(cwdPath / ".git", ec)) {
                    // Dépôt déjà là : rien n'est écrasé, les branches de l'archive arrivent sous import/…
                    if (runGit(git, opt.cwd, {"fetch", bundleS, "+refs/heads/*:refs/remotes/import/*"}, out, 600, progress))
                        r.notes.push_back("Dépôt existant : les branches de l'archive sont disponibles sous import/<branche> "
                                          "(rien n'a été fusionné).");
                    else
                        r.notes.push_back("Branches de l'archive non récupérées : " + firstLineOf(out)), keepBundle = true;
                } else if (empty) {
                    fs::create_directories(cwdPath.parent_path(), ec);
                    if (runGit(git, util::pathToUtf8(cwdPath.parent_path()), {"clone", bundleS, opt.cwd}, out, 1800, progress)) {
                        r.cloned = true;
                        // Toutes les branches en local (orch/integration, orch/<agent>, exp/… de l'isolation)
                        runGit(git, opt.cwd, {"fetch", "--update-head-ok", bundleS, "+refs/heads/*:refs/heads/*"}, out, 600,
                               progress);
                        if (!m.originUrl.empty()) runGit(git, opt.cwd, {"remote", "set-url", "origin", m.originUrl}, out, 30, progress);
                        else runGit(git, opt.cwd, {"remote", "remove", "origin"}, out, 30, progress);
                    } else {
                        r.notes.push_back("Clone impossible : " + firstLineOf(out));
                        keepBundle = true;
                    }
                } else {
                    r.notes.push_back("Le dossier de travail existe déjà sans dépôt git : historique git non appliqué.");
                    keepBundle = true;
                }
                if (keepBundle) r.notes.push_back("Historique git gardé dans " + bundleS + ".");
                else fs::remove(bundle, ec);
            }
        } else {
            skipBytes(*b);
        }
    }
    if (isCancelled()) {
        setError(error, "annulé");
        return false;
    }

    // 2. Identifiants des conversations : renouvelés pour une copie, ou s'ils existent déjà dans « Projets »
    std::vector<std::pair<std::string, std::string>> ids;
    if (opt.newIds || !opt.existingIds.empty()) {
        bool collide = opt.newIds;
        std::vector<std::string> found;
        for (const auto& it : z.items()) {
            if (!util::startsWith(it.name, "projet/") || !util::endsWith(it.name, ".conv.json")) continue;
            std::string txt;
            if (!z.read(it, txt, nullptr)) continue;
            json j = json::parse(txt, nullptr, false);
            if (!j.is_object()) continue;
            std::string id = j.value("id", std::string());
            if (id.empty()) continue;
            found.push_back(id);
            if (opt.existingIds.count(id)) collide = true;
        }
        if (collide) {
            for (const auto& id : found) ids.emplace_back(id, util::newUuid());
            r.idsRenewed = !ids.empty();
        }
    }

    // 3. Le projet, dans le dossier d'attente
    if (progress) progress->setStep("Projet…");
    fs::create_directories(stagingDir, ec);
    if (ec) {
        setError(error, "impossible de créer " + util::pathToUtf8(stagingDir) + " : " + ec.message());
        return false;
    }
    for (const auto& it : z.items()) {
        if (isCancelled()) {
            setError(error, "annulé");
            return false;
        }
        if (it.isDir() || !util::startsWith(it.name, "projet/")) continue;
        const std::string rel = it.name.substr(7);
        if (!util::safeZipName(rel)) {
            r.notes.push_back("Ignoré (nom dangereux) : " + it.name);
            skipBytes(it);
            continue;
        }
        fs::path dest = stagingDir / util::pathFromUtf8(rel);
        const std::string fn = util::pathToUtf8(dest.filename());
        if (util::endsWith(fn, ".json")) {
            std::string txt;
            if (!z.read(it, txt, error)) return false;
            json j = json::parse(txt, nullptr, false);
            if (j.is_object()) {
                remapJson(j, map, ids.empty() ? nullptr : &ids);
                const bool conv = util::endsWith(fn, ".conv.json");
                if (conv) {
                    r.conversations++;
                    if (!ids.empty()) dest = dest.parent_path() / util::pathFromUtf8(ws::conversationFileName(
                                                                      j.value("title", std::string("Conversation")),
                                                                      j.value("id", std::string("00000000"))));
                }
                if (fn == "_orchestrateur.json" && rel == fn) {
                    // Jamais de reprise automatique sur la nouvelle machine : chemins, comptes et outils à vérifier.
                    std::string st = j.value("state", std::string());
                    if (st == "thinking" || st == "working" || st == "usagePause") {
                        if (st != "usagePause") j["resumeState"] = st;
                        j["state"] = "paused";
                        j["pauseReason"] = "projet importé depuis une autre machine : vérifiez le dossier de travail, "
                                           "puis cliquez sur Reprendre";
                    }
                    j["resumeOnLaunch"] = false;
                }
                txt = j.dump(fn == "_dossier.json" ? 2 : 1, ' ', false, json::error_handler_t::replace);
            }
            fs::create_directories(dest.parent_path(), ec);
            if (!util::writeFileAtomic(dest, txt)) {
                setError(error, "écriture impossible : " + util::pathToUtf8(dest));
                return false;
            }
            skipBytes(it);
        } else if (!z.extract(it, dest, error, [&](uint64_t n) { if (progress) progress->done += n; },
                              progress ? &progress->cancel : nullptr)) {
            return false;
        }
        r.projectFiles++;
    }

    // 4. Fichiers de travail et des worktrees d'agents (les fichiers remplacés vont à la corbeille)
    bool agentsAside = false;
    int workSkipped = 0;
    for (const auto& it : z.items()) {
        if (isCancelled()) {
            setError(error, "annulé");
            return false;
        }
        if (it.isDir()) continue;
        const bool work = util::startsWith(it.name, "travail/"), agent = util::startsWith(it.name, "agents/");
        if (!work && !agent) continue;
        const std::string rel = it.name.substr(work ? 8 : 7);
        if (!util::safeZipName(rel) || opt.cwd.empty()) {
            if (!util::safeZipName(rel)) r.notes.push_back("Ignoré (nom dangereux) : " + it.name);
            else workSkipped++;
            skipBytes(it);
            continue;
        }
        if (progress) progress->setStep("Fichiers… " + rel);
        fs::path dest, backup;
        if (work) {
            dest = cwdPath / util::pathFromUtf8(rel);
            backup = opt.backupDir / "travail" / util::pathFromUtf8(rel);
        } else {
            const std::string agentName = rel.substr(0, rel.find('/'));
            const std::string inner = rel.substr(rel.find('/') + 1);
            fs::path wt = util::pathFromUtf8(opt.cwd + ".agents") / util::pathFromUtf8(agentName);
            if (fs::exists(wt / ".git", ec)) {
                dest = wt / util::pathFromUtf8(inner);
            } else {
                // Pas de worktree ici : ClaudeDesk le recrée depuis la branche d'intégration à la prochaine tâche ;
                // un dossier ordinaire à sa place l'en empêcherait. Fichiers rangés à part.
                dest = cwdPath / ".claudedesk" / "import-agents" / util::pathFromUtf8(rel);
                agentsAside = true;
            }
            backup = opt.backupDir / "agents" / util::pathFromUtf8(rel);
        }
        Placed p = place(z, it, dest, backup, progress, error);
        if (p == Placed::Failed) return false;
        count(r, p);
    }
    if (workSkipped)
        r.notes.push_back(workSkipped == 1 ? std::string("1 fichier de travail ignoré : aucun dossier de travail choisi.")
                                           : std::to_string(workSkipped) + " fichiers de travail ignorés : aucun dossier de travail choisi.");
    // 4 bis. Gros fichiers restés sur git
    if (!m.largeRemote.empty()) {
        if (opt.largeFromGit && !opt.cwd.empty() && git) {
            fetchLargeFiles(m, opt, git, progress, r);
        } else {
            r.notes.push_back(std::to_string(m.largeCount) + " gros fichier(s) sont restés sur git : " + m.largeRemote +
                              ", branche " + (m.largeBranch.empty() ? std::string(kTransferBranch) : m.largeBranch) + ".");
        }
    }
    if (isCancelled()) {
        setError(error, "annulé");
        return false;
    }
    if (agentsAside)
        r.notes.push_back("Fichiers des agents non intégrés rangés dans .claudedesk/import-agents/ du dossier de travail "
                          "(leurs worktrees n'existent pas sur cette machine).");

    // 5. Sessions Claude Code, sous le dossier encodé du NOUVEAU dossier de travail
    std::map<std::string, std::string> dirCwd;
    for (const auto& d : m.raw.value("claudeDirs", json::array()))
        if (d.is_object()) dirCwd[d.value("dir", std::string())] = d.value("cwd", std::string());
    const fs::path claudeRoot = claudeProjects(opt.claudeProjectsDir);
    for (const auto& it : z.items()) {
        if (isCancelled()) {
            setError(error, "annulé");
            return false;
        }
        if (it.isDir() || !util::startsWith(it.name, "claude/")) continue;
        if (!opt.claudeHistory) {
            skipBytes(it);
            continue;
        }
        const std::string rel = it.name.substr(7);
        const auto slash = rel.find('/');
        if (!util::safeZipName(rel) || slash == std::string::npos) {
            skipBytes(it);
            continue;
        }
        const std::string dir = rel.substr(0, slash), inner = rel.substr(slash + 1);
        std::string newDir = dir, mapped;
        if (auto c = dirCwd.find(dir); c != dirCwd.end() && map.apply(c->second, mapped))
            newDir = claude::encodeProjectDir(mapped);
        const fs::path dest = claudeRoot / util::pathFromUtf8(newDir) / util::pathFromUtf8(inner);
        const fs::path backup = opt.backupDir / "claude" / util::pathFromUtf8(newDir) / util::pathFromUtf8(inner);
        if (progress) progress->setStep("Sessions Claude Code… " + inner);
        if (util::endsWith(inner, ".jsonl")) {
            std::string txt, cur;
            if (!z.read(it, txt, error)) return false;
            txt = remapSessionCwd(txt, map);
            skipBytes(it);
            const bool existed = util::readFile(dest, cur);
            if (existed && cur == txt) {
                r.identical++;
            } else if (existed && cur.size() > txt.size() && cur.compare(0, txt.size(), txt) == 0) {
                r.kept++;  // la session a continué sur cette machine : la version d'ici est plus complète
            } else {
                if (existed && !backupFile(dest, backup)) {
                    setError(error, "sauvegarde impossible avant remplacement : " + util::pathToUtf8(dest));
                    return false;
                }
                fs::create_directories(dest.parent_path(), ec);
                if (!util::writeFileAtomic(dest, txt)) {
                    setError(error, "écriture impossible : " + util::pathToUtf8(dest));
                    return false;
                }
                existed ? r.replaced++ : r.created++;
            }
            if (inner.find('/') == std::string::npos) r.sessions++;
        } else {
            Placed p = place(z, it, dest, backup, progress, error);
            if (p == Placed::Failed) return false;
            count(r, p);
        }
    }
    if (const json o = m.raw.value("outside", json::array()); o.is_array() && !o.empty())
        r.notes.push_back(o.size() == 1 ? std::string("1 fichier modifié hors du dossier de travail n'était pas dans l'archive")
                                        : std::to_string(o.size()) +
                                              " fichiers modifiés hors du dossier de travail n'étaient pas dans l'archive");
    if (progress) progress->setStep("");
    return true;
}

}  // namespace transfer
