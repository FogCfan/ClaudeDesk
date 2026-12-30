#include "claude/ChangeReview.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <set>

#include <nlohmann/json.hpp>

#include "claude/Orchestrator.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace claude::review {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

constexpr size_t kMaxLines = 20000;             // par fichier
constexpr size_t kMaxNewFile = 400 * 1024;      // fichier non suivi lu en entier
constexpr size_t kMaxNewFiles = 300;
constexpr size_t kDiffCap = (4u << 20) - 1024;  // sortie coupée par ProcessRunner
const char* kEmptyTree = "4b825dc642cb6eb9a060e54bf8d69288fbee4904";

std::string slashes(std::string p) {
    std::replace(p.begin(), p.end(), '\\', '/');
    return p;
}

// Même fichier, quelle que soit l'écriture du chemin (casse sous Windows, liens).
std::string pathKey(const std::string& p) {
    std::error_code ec;
    fs::path c = fs::weakly_canonical(util::pathFromUtf8(p), ec);
    std::string s = slashes(ec ? p : util::pathToUtf8(c));
#ifdef _WIN32
    s = util::toLower(s);
#endif
    return s;
}

// Chemin entre guillemets de git : seuls guillemet, antislash et tabulation y passent avec core.quotePath=false.
std::string unquote(std::string s) {
    if (!s.empty() && s.back() == '\t') s.pop_back();
    if (s.size() < 2 || s.front() != '"' || s.back() != '"') return s;
    std::string out;
    for (size_t i = 1; i + 1 < s.size(); ++i) {
        if (s[i] == '\\' && i + 2 < s.size()) {
            ++i;
            out += s[i] == 't' ? '\t' : s[i] == 'n' ? '\n' : s[i];
        } else {
            out += s[i];
        }
    }
    return out;
}

std::string withoutPrefix(const std::string& quoted) {
    std::string p = unquote(quoted);
    if (p == "/dev/null") return {};
    return p.size() > 2 && p[1] == '/' ? p.substr(2) : p;
}

void push(File& f, char kind, int oldNo, int newNo, std::string text) {
    if (kind == '+') ++f.added;
    if (kind == '-') ++f.removed;
    if (f.lines.size() >= kMaxLines) {
        f.truncated = true;
        return;
    }
    if (!text.empty() && text.back() == '\r') text.pop_back();
    f.lines.push_back({kind, oldNo, newNo, std::move(text)});
}

struct Edit {
    std::string path;
    bool whole = false;  // Write : tout le fichier
    std::vector<std::pair<std::string, std::string>> parts;
};

std::string field(const json& j, const char* key) {
    return j.is_object() && j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string();
}

std::vector<Edit> edits(const std::vector<Entry>& entries, const std::string& cwd) {
    std::vector<Edit> out;
    for (const Entry& e : entries) {
        if (e.kind != EntryKind::ToolUse || e.toolError) continue;
        if (e.toolName != "Edit" && e.toolName != "MultiEdit" && e.toolName != "Write" && e.toolName != "NotebookEdit") continue;
        const json in = json::parse(e.toolInput, nullptr, false);
        Edit ed;
        ed.path = field(in, e.toolName == "NotebookEdit" ? "notebook_path" : "file_path");
        if (ed.path.empty()) continue;
        fs::path p = util::pathFromUtf8(ed.path);
        if (p.is_relative()) p = util::pathFromUtf8(cwd) / p;
        ed.path = slashes(util::pathToUtf8(p.lexically_normal()));
        if (e.toolName == "Write") {
            ed.whole = true;
            ed.parts.push_back({"", field(in, "content")});
        } else if (e.toolName == "NotebookEdit") {
            ed.parts.push_back({"", field(in, "new_source")});
        } else if (in.contains("edits") && in["edits"].is_array()) {
            for (auto& x : in["edits"]) ed.parts.push_back({field(x, "old_string"), field(x, "new_string")});
        } else {
            ed.parts.push_back({field(in, "old_string"), field(in, "new_string")});
        }
        out.push_back(std::move(ed));
    }
    return out;
}

std::vector<std::string> gitArgs(std::vector<std::string> args) {
    args.insert(args.begin(), {"-c", "core.quotePath=false", "-c", "core.safecrlf=false"});
    return args;
}

std::vector<EnvOverride> gitEnv() {
    std::vector<EnvOverride> env = quietGitEnv(false);
    env.push_back({"GIT_LITERAL_PATHSPECS", "1"});  // « [id].tsx » est un nom de fichier, pas un motif
    env.push_back({"GIT_OPTIONAL_LOCKS", "0"});     // lire l'état ne gêne pas un git lancé à côté
    return env;
}

}  // namespace

std::vector<File> parseDiff(const std::string& diff) {
    std::vector<File> out;
    int oldLeft = 0, newLeft = 0, oldNo = 0, newNo = 0;
    for (const std::string& l : util::splitLines(diff)) {
        if (oldLeft > 0 || newLeft > 0) {
            File& f = out.back();
            const char k = l.empty() ? ' ' : l[0];
            if (k == '+' && newLeft > 0) push(f, '+', 0, newNo++, l.substr(1)), --newLeft;
            else if (k == '-' && oldLeft > 0) push(f, '-', oldNo++, 0, l.substr(1)), --oldLeft;
            else if (k == ' ') push(f, ' ', oldNo++, newNo++, l.empty() ? "" : l.substr(1)), --oldLeft, --newLeft;
            continue;  // « \ No newline… », avertissement mêlé à la sortie
        }
        if (util::startsWith(l, "diff --git ")) {
            File f;
            const std::string names = l.substr(11);  // « a/P b/P » : sans ligne ---/+++, le nom se lit ici
            if (names.size() > 5 && names[0] == 'a') f.path = names.substr(2, (names.size() - 5) / 2);
            else if (names[0] == '"') f.path = withoutPrefix(names.substr(0, names.find("\" ") + 1));
            out.push_back(std::move(f));
            continue;
        }
        if (out.empty()) continue;
        File& f = out.back();
        if (util::startsWith(l, "@@ ")) {
            int a = 0, b = 1, c = 0, d = 1;
            const size_t plus = l.find('+');
            if (plus == std::string::npos) continue;
            std::sscanf(l.c_str(), "@@ -%d,%d", &a, &b);
            std::sscanf(l.c_str() + plus, "+%d,%d", &c, &d);
            oldNo = a, oldLeft = b, newNo = c, newLeft = d;
            const size_t end = l.find("@@", 3);
            push(f, '@', a, c, end == std::string::npos ? "" : util::trim(l.substr(end + 2)));
        } else if (util::startsWith(l, "--- ")) {
            if (std::string p = withoutPrefix(l.substr(4)); p.empty()) f.state = FileState::Added;
            else if (f.state != FileState::Renamed) f.path = p;
        } else if (util::startsWith(l, "+++ ")) {
            if (std::string p = withoutPrefix(l.substr(4)); p.empty()) f.state = FileState::Deleted;
            else f.path = p;
        } else if (util::startsWith(l, "new file mode")) {
            f.state = FileState::Added;
        } else if (util::startsWith(l, "deleted file mode")) {
            f.state = FileState::Deleted;
        } else if (util::startsWith(l, "rename from ")) {
            f.state = FileState::Renamed;
            f.oldPath = unquote(l.substr(12));
        } else if (util::startsWith(l, "rename to ")) {
            f.path = unquote(l.substr(10));
        } else if (util::startsWith(l, "Binary files ")) {
            f.binary = true;
        }
    }
    return out;
}

File addedFile(const std::string& path, const std::string& content) {
    File f;
    f.path = path;
    f.state = FileState::Added;
    if (content.find('\0') != std::string::npos) {
        f.binary = true;
        return f;
    }
    int n = 0;
    std::vector<std::string> lines = util::splitLines(content);
    if (!lines.empty() && lines.back().empty()) lines.pop_back();
    for (std::string& l : lines) push(f, '+', 0, ++n, std::move(l));
    return f;
}

std::vector<std::string> touchedPaths(const std::vector<Entry>& entries, const std::string& cwd) {
    std::vector<std::string> out;
    std::set<std::string> seen;
    for (const Edit& e : edits(entries, cwd))
        if (seen.insert(e.path).second) out.push_back(e.path);
    return out;
}

std::vector<File> filesFromEntries(const std::vector<Entry>& entries, const std::string& cwd) {
    std::vector<File> out;
    const std::string base = slashes(cwd) + "/";
    for (const Edit& e : edits(entries, cwd)) {
        const std::string path = util::startsWith(e.path, base) ? e.path.substr(base.size()) : e.path;
        auto it = std::find_if(out.begin(), out.end(), [&](const File& f) { return f.path == path; });
        if (it == out.end()) {
            out.push_back({});
            it = out.end() - 1;
            it->path = path;
            it->touched = true;
        }
        if (e.whole) {  // réécrit en entier : seul le dernier contenu compte
            File f = addedFile(path, e.parts[0].second);
            f.state = FileState::Modified;
            f.touched = true;
            *it = std::move(f);
            continue;
        }
        for (auto& [before, after] : e.parts) {
            push(*it, '@', 0, 0, "");
            if (!before.empty())
                for (auto& l : util::splitLines(before)) push(*it, '-', 0, 0, l);
            if (!after.empty())
                for (auto& l : util::splitLines(after)) push(*it, '+', 0, 0, l);
        }
    }
    return out;
}

std::string reviewMessage(const std::vector<Comment>& comments, const std::string& general) {
    std::string out;
    if (!comments.empty()) {
        out = "J'ai relu tes modifications. Prends en compte ces remarques :\n";
        for (const Comment& c : comments) {
            out += "\n- `" + c.path + (c.line > 0 ? ":" + std::to_string(c.line) : "") + "`" +
                   (c.removed ? " (ligne retirée)" : "");
            if (std::string q = util::trim(c.quote); !q.empty()) {
                util::replaceAll(q, "`", "'");
                out += " — `" + util::truncateUtf8(q, 160) + "`";
            }
            std::string text = util::trim(c.text);
            util::replaceAll(text, "\n", "\n  ");
            out += "\n  " + text + "\n";
        }
    }
    if (std::string g = util::trim(general); !g.empty()) out += (out.empty() ? "" : "\n") + g + "\n";
    return out;
}

std::vector<std::string> secretWarnings(const std::vector<File>& files) {
    std::vector<std::string> out;
    for (const File& f : files) {
        if (f.state == FileState::Deleted) continue;
        if (std::string k = sensitiveFileKind(f.path); !k.empty()) {
            out.push_back(f.path + " : " + k);
            continue;
        }
        for (const Line& l : f.lines) {
            if (l.kind != '+') continue;
            if (std::string k = secretKindIn(l.text); !k.empty()) {
                out.push_back(f.path + (l.newNo ? ":" + std::to_string(l.newNo) : "") + " : " + k);
                break;
            }
        }
        if (f.truncated) out.push_back(f.path + " : trop gros pour être vérifié en entier");
    }
    return out;
}

std::string branchName(const std::string& title) {
    std::string out;
    for (char c : util::toLower(util::foldAccents(title))) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out += c;
        else if (!out.empty() && out.back() != '-') out += '-';
        if (out.size() >= 48) break;
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out.empty() ? "modifications" : out;
}

// --- Lecture -----------------------------------------------------------------------------------------------------

void Loader::start(const std::string& dir, std::vector<std::string> touched) {
    step_ = 0;
    op_ = -1;
    dir_ = dir;
    touched_ = std::move(touched);
    next_ = {};
    found_.clear();
    error.clear();
}

void Loader::cancel(CommandRunner& runner) {
    if (op_ >= 0) runner.cancel(op_);
    step_ = op_ = -1;
}

void Loader::finish() {
    std::set<std::string> mine;
    for (auto& t : touched_) mine.insert(pathKey(t));
    if (!mine.empty())
        for (File& f : found_) f.touched = mine.count(pathKey(next_.root + "/" + f.path)) > 0;
    std::stable_sort(found_.begin(), found_.end(), [](const File& a, const File& b) { return a.path < b.path; });
    repo = std::move(next_);
    files = std::move(found_);
    next_ = {};
    found_.clear();
    step_ = op_ = -1;
}

bool Loader::tick(CommandRunner& runner) {
    if (step_ < 0) return false;
    enum { Root, Head, Branch, Diff, Untracked, Remotes, Base, Unsent, End };
    if (op_ < 0) {
        std::vector<std::string> args;
        switch (step_) {
            case Root: args = {"rev-parse", "--show-toplevel"}; break;
            case Head: args = {"rev-parse", "--verify", "-q", "HEAD"}; break;
            case Branch: args = {"symbolic-ref", "--short", "-q", "HEAD"}; break;
            case Diff:
                args = {"diff", next_.hasCommit ? "HEAD" : kEmptyTree, "--no-color", "--no-ext-diff", "--no-textconv", "-M",
                        "--src-prefix=a/", "--dst-prefix=b/"};
                break;
            case Untracked: args = {"ls-files", "--others", "--exclude-standard"}; break;
            case Remotes: args = {"config", "--get-regexp", "^remote\\..*\\.url$"}; break;
            case Base:
                args = {"for-each-ref", "--format=%(refname:short) %(symref:short)", "refs/remotes/" + next_.remote + "/HEAD",
                        "refs/remotes/" + next_.remote + "/main", "refs/remotes/" + next_.remote + "/master"};
                break;
            case Unsent: args = {"rev-list", "--count", "HEAD", "--not", "--remotes=" + next_.remote}; break;
            default: break;
        }
        op_ = runner.startWithEnv("git", gitArgs(args), step_ == Root ? dir_ : next_.root, 60, gitEnv());
        return false;
    }
    CommandResult r;
    if (!runner.poll(op_, r)) return false;
    op_ = -1;
    const std::vector<std::string> lines = util::splitLines(r.output);
    const std::string first = lines.empty() ? std::string() : util::trim(lines[0]);
    switch (step_) {
        case Root:
            if (!r.ok()) {  // pas un dépôt, ou git absent : l'appelant montre les modifications des outils
                if (!r.error.empty()) error = r.error;
                finish();
                return true;
            }
            next_.git = true;
            next_.root = slashes(first);
            break;
        case Head: next_.hasCommit = r.ok(); break;
        case Branch: next_.branch = r.ok() ? first : std::string(); break;
        case Diff:
            if (!r.ok()) error = "Différences illisibles : " + util::truncateUtf8(r.error.empty() ? util::trim(r.output) : r.error, 300);
            found_ = parseDiff(r.output);
            if (r.output.size() >= kDiffCap && !found_.empty()) {
                found_.back().truncated = true;
                error = "Trop de modifications pour tout afficher : la fin manque.";
            }
            break;
        case Untracked: {
            if (!r.ok()) break;
            size_t n = 0, bytes = 0;
            for (const std::string& l : lines) {
                const std::string path = unquote(l);
                if (path.empty() || path.back() == '/') continue;
                std::error_code ec;
                const fs::path full = util::pathFromUtf8(next_.root) / util::pathFromUtf8(path);
                const auto size = fs::file_size(full, ec);
                if (ec) continue;  // avertissement de git, fichier disparu
                File f;
                std::string content;
                if (++n <= kMaxNewFiles && size <= kMaxNewFile && bytes < kDiffCap && util::readFile(full, content)) {
                    bytes += content.size();
                    f = addedFile(path, content);
                } else {
                    f.path = path;
                    f.state = FileState::Added;
                    f.truncated = true;
                }
                found_.push_back(std::move(f));
            }
            break;
        }
        case Remotes:
            for (const std::string& l : lines) {  // « remote.origin.url https://… »
                const size_t sp = l.find(' ');
                if (sp == std::string::npos || !util::startsWith(l, "remote.") || sp < 12) continue;
                const std::string name = l.substr(7, sp - 11);
                if (!next_.remote.empty() && name != "origin") continue;
                next_.remote = name;
                next_.remoteUrl = maskSecrets(l.substr(sp + 1));
                if (const size_t at = next_.remoteUrl.find('@'), sl = next_.remoteUrl.find("://");
                    at != std::string::npos && sl != std::string::npos && sl < at)
                    next_.remoteUrl.erase(sl + 3, at - sl - 2);  // identifiants écrits dans l'adresse
            }
            break;
        case Base:
            for (const std::string& l : lines) {
                const std::string prefix = next_.remote + "/";
                std::string name = l.substr(0, l.find(' '));
                if (const size_t sp = l.find(' '); sp != std::string::npos && sp + 1 < l.size()) name = l.substr(sp + 1);
                if (!util::startsWith(name, prefix) || name == prefix + "HEAD") continue;
                next_.base = name.substr(prefix.size());
                break;
            }
            if (next_.base.empty()) next_.base = "main";
            break;
        case Unsent: next_.unsent = r.ok() ? std::atoi(first.c_str()) : 0; break;
        default: break;
    }
    ++step_;
    if (step_ == Base && next_.remote.empty()) step_ = End;
    if (step_ == Unsent && !next_.hasCommit) step_ = End;
    if (step_ < End) return false;
    finish();
    return true;
}

// --- Commit, envoi, pull request ---------------------------------------------------------------------------------

void Sender::start(const Repo& repo, const SendRequest& q) {
    *this = {};
    root_ = repo.root;
    branch = q.newBranch.empty() ? repo.branch : q.newBranch;
    running_ = true;
    if (branch.empty()) {
        error = "Aucune branche : donnez un nom à la nouvelle branche.";
        return;
    }
    auto git = [&](const char* id, std::vector<std::string> args, int timeout) {
        steps_.push_back({id, "git", gitArgs(std::move(args)), timeout});
    };
    if (!q.newBranch.empty()) git("branch", {"switch", "-c", q.newBranch}, 60);
    if (!q.paths.empty()) {
        size_t length = 0;
        for (auto& p : q.paths) length += p.size() + 3;
        const bool listed = length < 24000;  // limite d'une ligne de commande Windows
        if (!listed && !q.all) {
            error = "Trop de fichiers choisis pour un seul commit : prenez-les tous, ou moins.";
            return;
        }
        auto with = [&](std::vector<std::string> args) {
            if (listed) {
                args.push_back("--");
                args.insert(args.end(), q.paths.begin(), q.paths.end());
            }
            return args;
        };
        // Index remis à l'état du dernier commit pour ces fichiers : un renommage ou une suppression déjà préparés
        // seraient sinon introuvables. Ce que vous avez préparé d'autre n'est ni touché ni emporté (--only).
        if (listed && repo.hasCommit) git("stage", with({"reset", "-q"}), 120);
        git("stage", with({"add", "-A"}), 300);
        std::vector<std::string> commit = {"commit", "-m", q.message};
        if (listed) commit.push_back("--only");
        git("commit", with(commit), 900);  // les vérifications du dépôt (hooks) peuvent être longues
    }
    if (q.push || q.pullRequest) git("push", {"push", "-u", repo.remote, "HEAD:refs/heads/" + branch}, 600);
    if (q.pullRequest) {
        std::vector<std::string> args = {"pr", "create", "--head", branch, "--base", repo.base, "--title", q.title, "--body", q.body};
        if (q.draft) args.push_back("--draft");
        steps_.push_back({"pr", ghExe(), std::move(args), 120});
    }
}

std::string Sender::what() const {
    if (!running_ || at_ >= steps_.size()) return {};
    const std::string id = steps_[at_].id;
    return id == "push" ? "Envoi…" : id == "pr" ? "Pull request…" : id == "branch" ? "Nouvelle branche…" : "Commit…";
}

void Sender::fail(const Step& step, const CommandResult& r) {
    const std::string id = step.id, out = r.output + "\n" + r.error;
    detail = maskSecrets(util::truncateUtf8(util::trim(out), 1200));
    if (id == "branch") error = "La branche n'a pas été créée.";
    else if (id == "push") error = publishFailureText(classifyPublishFailure(out));
    else if (id == "pr") error = r.exitCode == -1 ? "GitHub CLI (gh) est introuvable : la pull request n'a pas été ouverte."
                                                 : "La pull request n'a pas été ouverte.";
    else if (out.find("Please tell me who you are") != std::string::npos || out.find("unable to auto-detect email") != std::string::npos)
        error = "Git ne sait pas qui vous êtes : réglez user.name et user.email.";
    else error = "Le commit n'a pas été fait.";
}

bool Sender::tick(CommandRunner& runner) {
    if (!running_) return false;
    if (!error.empty() || at_ >= steps_.size()) {
        running_ = false;
        return true;
    }
    const Step& step = steps_[at_];
    if (op_ < 0) {
        op_ = runner.startWithEnv(step.exe, step.args, root_, step.timeout, gitEnv());
        return false;
    }
    CommandResult r;
    if (!runner.poll(op_, r)) return false;
    op_ = -1;
    const std::string id = step.id;
    if (id == "pr") {
        for (const std::string& l : util::splitLines(r.output))
            if (const size_t at = l.find("https://"); at != std::string::npos && l.find("/pull/") != std::string::npos)
                url = util::trim(l.substr(at));
        // Déjà ouverte pour cette branche : l'envoi l'a mise à jour.
        if (!r.ok() && !(r.output.find("already exists") != std::string::npos && !url.empty())) fail(step, r);
    } else if (!r.ok()) {
        fail(step, r);
    } else if (id == "commit") {
        committed = true;
    } else if (id == "push") {
        pushed = true;
    }
    ++at_;
    return false;
}

}  // namespace claude::review
