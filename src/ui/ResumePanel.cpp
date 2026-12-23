// Fenêtre « Importer » : la seule entrée pour reprendre un travail fait ailleurs. On choisit d'abord la source
// (drawImportHome) : discussions de Claude sur cet ordinateur, export claude.ai, ou projet ClaudeDesk d'une autre machine
// (formulaire dans TransferPanel.cpp). Les discussions vont dans un projet — avec historique, puis équipe d'agents proposée
// par le Designer — ou simplement dans un dossier existant. Lecture et import dans un thread ; les appels à Claude sont
// des OneShot sans outils, suivis par tickResume même fenêtre fermée.
// Moteur : workspace/ProjectResume (tests/test_resume.cpp) ; spec : docs/etudes-features/reprise-projet-claude.md.
#include <algorithm>
#include <deque>
#include <functional>
#include <set>
#include <thread>

#include <imgui.h>
#include <imgui_stdlib.h>

#include "app/App.h"
#include "ui/Anim.h"
#include "ui/Icons.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Strings.h"
#include "workspace/ProjectResume.h"
#include "workspace/ProjectTransfer.h"

namespace app {

namespace fs = std::filesystem;
using json = nlohmann::json;

struct ResumeJob {  // travail en arrière-plan ; les résultats ne sont lus qu'une fois `finished` vrai
    resume::Progress progress;
    std::atomic<bool> finished{false};
    bool ok = true;
    std::string error;
    std::vector<claude::HistoryProject> folders;       // liste des dossiers
    std::vector<resume::Source> sources;               // lecture d'un dossier
    int skipped = 0;
    resume::ChatExport chat;                           // lecture d'un export claude.ai
    resume::ImportResult imported;                     // import
    std::map<std::string, std::string> transcripts;    // discussions à résumer : identifiant → texte
    size_t chars = 0;
    fs::path outDir;                                   // export lisible
};
using JobPtr = std::shared_ptr<ResumeJob>;

struct ResumeUi {
    bool open = false, focus = false;
    ImportView view = ImportView::Home;
    int sizedFor = 0;                                  // vue (+ 1) pour laquelle la fenêtre a pris sa taille
    int step = 0;  // 0 discussions, 1 historique, 2 équipe
    // --- 1. Discussions ---
    JobPtr listing;
    std::vector<claude::HistoryProject> folders;
    std::set<std::string> chosen;                      // dossiers cochés (dirName)
    std::map<std::string, JobPtr> scans;               // un par dossier déjà coché
    JobPtr chatJob;
    std::string chatFile;
    int tab = 0;                                       // 0 onglet Code, 1 onglet Chat
    std::string filter, name, cwd;
    bool nameEdited = false;
    int dest = 0;                                      // 0 un projet (avec historique), 1 un dossier existant
    std::string destFolder;                            // chemin du dossier visé ; vide = « Divers »
    bool picked = false;                               // cases touchées par l'utilisateur : ne plus les régler d'office
    std::map<std::string, std::string> known;          // session ou conversation déjà dans les projets → identifiant local
    JobPtr import;
    std::string importFolder, openAfter;               // import vers un dossier : où, et discussion à ouvrir ensuite
    int importSkipped = 0;                             // déjà présentes : ni copiées ni modifiées
    // --- 2. Historique ---
    std::string projectPath, projectName;
    resume::ImportResult imported;
    bool justImported = false;
    JobPtr prepare;                                    // textes à résumer, et leur taille
    bool prepared = false;
    std::map<std::string, std::string> transcripts;
    size_t chars = 0;
    enum class Stage { Idle, Recaps, Periods, Final } stage = Stage::Idle;
    std::deque<std::string> queue;
    std::set<std::string> running, failed;
    int total = 0, streak = 0;                         // streak : échecs de suite
    std::vector<std::string> chunks, partials;
    bool textJob = false;                              // appel de synthèse en cours
    std::string error;
    double cost = 0;
    int model = 0;                                     // rédaction de l'historique : 0 Sonnet, 1 Opus
    JobPtr exporting;
    bool autoPick = false, autoFolder = false;         // tests (--panel importer…) : cocher le premier dossier, importer
    int autoTo = 0;                                    // tests (--panel reprise!…) : enchaîner jusqu'à cette étape
};

namespace {

const char* const kTarget = "#reprise:";

template <class F>
JobPtr launch(F work) {
    auto job = std::make_shared<ResumeJob>();
    std::thread([job, work] {
        try {
            work(*job);
        } catch (const std::exception& e) {
            job->ok = false;
            job->error = e.what();
        }
        job->finished = true;
    }).detach();
    return job;
}
bool running(const JobPtr& j) { return j && !j->finished; }

std::string count(size_t n, const char* one, const char* many) { return std::to_string(n) + " " + (n > 1 ? many : one); }

void dim(const std::string& t) {
    ImGui::PushStyleColor(ImGuiCol_Text, ui::palette().dim);
    ImGui::TextWrapped("%s", t.c_str());
    ImGui::PopStyleColor();
}
bool primary(const char* label) {
    ImGui::PushStyleColor(ImGuiCol_Button, ui::palette().accent);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
    bool hit = ImGui::Button(label);
    ImGui::PopStyleColor(2);
    return hit;
}
void working(const std::string& text, double now) {
    ui::spinner((float)now, ui::palette().accent);
    ui::anim::markBusy();
    ImGui::SameLine();
    ImGui::TextUnformatted(text.c_str());
}
void bar(int done, int total) {
    ImGui::ProgressBar(total ? (float)done / (float)total : 0.0f, ImVec2(-1, ImGui::GetFontSize() * 0.5f), "");
}

ws::Folder* archiveOf(ws::Folder* project) {
    if (project)
        for (auto& c : project->children)
            if (c->archive) return c.get();
    return nullptr;
}
// Discussions reprises, de la plus ancienne à la plus récente.
std::vector<const ws::ConversationMeta*> archived(ws::Folder* project) {
    std::vector<const ws::ConversationMeta*> v;
    if (ws::Folder* a = archiveOf(project))
        for (auto& c : a->conversations) v.push_back(&c);
    std::sort(v.begin(), v.end(), [](auto* a, auto* b) { return a->created < b->created; });
    return v;
}
std::vector<resume::Discussion> discussions(ws::Folder* project) {
    std::vector<resume::Discussion> v;
    for (auto* c : archived(project)) v.push_back({c->title, c->recap, util::pathToUtf8(c->file), c->created, c->updated});
    return v;
}
// Toutes les discussions des projets : identifiant (et session Claude Code) → identifiant local. `archives` : aussi celles
// des thèmes « Historique ».
std::map<std::string, std::string> knownConversations(ws::Workspace& w, bool archives) {
    std::map<std::string, std::string> v;
    std::function<void(ws::Folder*)> rec = [&](ws::Folder* f) {
        if (f->archive && !archives) return;
        for (auto& c : f->conversations) {
            v[c.id] = c.id;
            if (!c.claudeSessionId.empty()) v[c.claudeSessionId] = c.id;
        }
        for (auto& ch : f->children) rec(ch.get());
    };
    for (auto& p : w.projects()) rec(p.get());
    return v;
}
ws::Folder* projectNamed(ws::Workspace& w, const std::string& name) {
    const std::string n = util::toLower(util::sanitizeFileName(util::trim(name)));
    for (auto& p : w.projects())
        if (util::toLower(p->name) == n) return p.get();
    return nullptr;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Ouverture
// ---------------------------------------------------------------------------------------------------------------------

void App::openImport(ImportView view, bool intoFolder) {
    if (!resume_) resume_ = std::make_shared<ResumeUi>();
    ResumeUi& r = *resume_;
    if (view == ImportView::Claude || view == ImportView::Chat) {
        openResume();
        if (running(r.import) || r.stage != ResumeUi::Stage::Idle) return;  // travail en cours : on le montre
        r.view = view;
        r.tab = view == ImportView::Chat ? 1 : 0;
        r.dest = intoFolder ? 1 : 0;
        r.picked = false;
        r.filter.clear();
        // Dossier proposé : celui qui est sélectionné dans l'arbre (jamais une archive)
        ws::Folder* sel = workspace_.findFolderByPath(util::pathFromUtf8(selectedFolder_));
        r.destFolder = sel && !sel->archive ? util::pathToUtf8(sel->path) : std::string();
        return;
    }
    r.open = r.focus = true;
    r.view = view;
}

void App::loadChatExport(const std::string& f) {
    openImport(ImportView::Chat, resume_ && resume_->dest == 1);
    resume_->chatFile = f;
    resume_->chatJob = launch([f](ResumeJob& j) { j.ok = resume::readChatExport(util::pathFromUtf8(f), j.chat, &j.error); });
}

bool App::importArchive(const std::string& zip) {
    if (!util::endsWith(util::toLower(zip), ".zip")) return false;
    transfer::Manifest m;
    if (transfer::readManifest(util::pathFromUtf8(zip), m, nullptr)) {
        openProjectImport(zip);
        return true;
    }
    if (!resume::isChatExport(util::pathFromUtf8(zip))) return false;
    loadChatExport(zip);
    return true;
}

void App::openResume(ws::Folder* project) {
    if (!resume_) resume_ = std::make_shared<ResumeUi>();
    ResumeUi& r = *resume_;
    r.open = r.focus = true;
    r.view = ImportView::Claude;
    // Un travail est en cours : on montre où il en est (une simple lecture, elle, peut être relancée).
    if (running(r.import) || r.stage != ResumeUi::Stage::Idle || (project && resumeBusy())) return;
    if (project) {
        const std::string path = util::pathToUtf8(project->path);
        if (r.projectPath != path) {
            r.projectPath = path;
            r.projectName = project->name;
            r.justImported = r.prepared = false;
            r.failed.clear();
            r.error.clear();
            r.cost = 0;
        }
        r.step = 1;
        return;
    }
    r.step = 0;
    r.scans.clear();  // relire : les discussions ont pu avancer
    r.known = knownConversations(workspace_, true);
    r.listing = launch([](ResumeJob& j) { j.folders = claude::listHistoryProjects(); });
}

bool App::resumeBusy() const {
    if (!resume_) return false;
    const ResumeUi& r = *resume_;
    for (auto& [d, j] : r.scans)
        if (running(j)) return true;
    return running(r.listing) || running(r.chatJob) || running(r.import) || running(r.prepare) || running(r.exporting) ||
           r.stage != ResumeUi::Stage::Idle;
}

// ---------------------------------------------------------------------------------------------------------------------
// Import
// ---------------------------------------------------------------------------------------------------------------------

void App::resumeImport() {
    ResumeUi& r = *resume_;
    resume::ImportPlan plan;
    r.importFolder.clear();
    r.openAfter.clear();
    r.importSkipped = 0;
    // Vers un dossier existant : les discussions cochées, rien d'autre. Déjà présente quelque part : on ne la double pas.
    if (r.dest == 1) {
        ws::Folder* dest = r.destFolder.empty() ? defaultFolder() : workspace_.findFolderByPath(util::pathFromUtf8(r.destFolder));
        if (!dest) {
            toast("Ce dossier n'existe plus : choisissez-en un autre.", true);
            return;
        }
        const auto known = knownConversations(workspace_, true);
        std::string last;
        auto take = [&](const std::vector<resume::Source>& v) {
            for (auto& s : v) {
                if (!s.selected) continue;
                auto it = known.find(s.id);
                last = it != known.end() ? it->second : s.id;
                if (it != known.end()) ++r.importSkipped;
                else plan.sources.push_back(s);
            }
        };
        for (auto& d : r.chosen)
            if (auto it = r.scans.find(d); it != r.scans.end()) take(it->second->sources);
        if (r.chatJob && r.chatJob->finished) take(r.chatJob->chat.conversations);
        if (plan.sources.size() + (size_t)r.importSkipped == 1) r.openAfter = last;  // une seule : on l'ouvre
        r.importFolder = util::pathToUtf8(dest->path);
        plan.archiveDir = r.importFolder;
        plan.config = settings_.defaultConfig;
        plan.fullOutputs = true;
        r.import = launch([plan = std::move(plan)](ResumeJob& j) { j.imported = resume::importAll(plan, &j.progress); });
        return;
    }
    ws::Folder* proj = projectNamed(workspace_, r.name);
    std::string err;
    if (!proj) {
        proj = workspace_.createProject(util::trim(r.name), r.cwd, &err);
        if (!proj) {
            toast("Création du projet impossible : " + err, true);
            return;
        }
        proj->confidential = true;  // des mois d'échanges : jamais envoyés à un compte d'IA tiers sans décision
        workspace_.saveFolderMeta(proj);
    }
    ws::Folder* archive = archiveOf(proj);
    if (!archive) {
        archive = workspace_.createFolder(proj, resume::kArchiveFolder, &err);
        if (!archive) {
            toast("Dossier « Historique » : " + err, true);
            return;
        }
        archive->archive = true;
        workspace_.saveFolderMeta(archive);
    }
    r.projectPath = util::pathToUtf8(proj->path);
    r.projectName = proj->name;
    plan.archiveDir = util::pathToUtf8(archive->path);
    plan.config = settings_.defaultConfig;
    for (auto& c : archive->conversations) {
        resume::Existing e{util::pathToUtf8(c.file), c.updated};
        plan.existing[c.id] = e;
        if (!c.claudeSessionId.empty()) plan.existing[c.claudeSessionId] = e;
    }
    std::set<std::string> open;
    for (auto& oc : open_) open.insert(oc->session->localId);
    const auto elsewhere = knownConversations(workspace_, false);
    auto add = [&](const std::vector<resume::Source>& v) {
        for (auto& s : v) {
            if (!s.selected || open.count(s.id)) continue;  // ouverte dans un onglet : ne pas l'écraser
            // Déjà rangée dans un dossier sous le même identifiant : deux copies se confondraient.
            if (auto it = elsewhere.find(s.id); it != elsewhere.end() && it->second == s.id && !plan.existing.count(s.id)) {
                ++r.importSkipped;
                continue;
            }
            plan.sources.push_back(s);
        }
    };
    std::error_code ec;
    for (auto& d : r.chosen) {
        if (auto it = r.scans.find(d); it != r.scans.end()) add(it->second->sources);
        fs::path mem = util::claudeConfigDir() / "projects" / util::pathFromUtf8(d) / "memory";
        if (fs::is_directory(mem, ec)) plan.memoryDirs.push_back(util::pathToUtf8(mem));
    }
    if (r.chatJob && r.chatJob->finished) {
        add(r.chatJob->chat.conversations);
        std::set<std::string> projects;  // connaissances : seulement celles des projets dont une discussion est cochée,
        for (auto& s : plan.sources)     // ou du projet claude.ai de même nom
            if (!s.project.empty()) projects.insert(util::toLower(s.project));
        for (auto& p : r.chatJob->chat.projects)
            if (projects.count(util::toLower(p.name)) || util::toLower(p.name) == util::toLower(util::trim(r.name)))
                plan.knowledge.push_back(p);
    }
    r.import = launch([plan = std::move(plan)](ResumeJob& j) { j.imported = resume::importAll(plan, &j.progress); });
}

// ---------------------------------------------------------------------------------------------------------------------
// Historique
// ---------------------------------------------------------------------------------------------------------------------

// Textes des discussions sans résumé à jour, lus à l'avance : donne l'estimation, puis alimente les appels.
void App::resumePrepare() {
    ResumeUi& r = *resume_;
    std::vector<std::pair<std::string, std::string>> todo;
    for (auto* c : archived(workspace_.findFolderByPath(util::pathFromUtf8(r.projectPath))))
        if (needsRecap(*c)) todo.push_back({c->id, util::pathToUtf8(c->file)});
    r.prepared = false;
    r.prepare = launch([todo](ResumeJob& j) {
        j.progress.total = (int)todo.size();
        for (auto& [id, file] : todo) {
            ++j.progress.done;
            std::string txt;
            if (!util::readFile(util::pathFromUtf8(file), txt)) continue;
            std::string t = resume::readableTranscript(resume::entriesOf(json::parse(txt, nullptr, false)), resume::kTranscriptChars);
            j.chars += t.size();
            if (!t.empty()) j.transcripts[id] = std::move(t);
        }
    });
}

void App::resumeUnderstand(bool skipFailed) {
    ResumeUi& r = *resume_;
    r.error.clear();
    r.streak = 0;
    r.queue.clear();
    r.partials.clear();
    r.chunks.clear();
    for (auto* c : archived(workspace_.findFolderByPath(util::pathFromUtf8(r.projectPath))))
        if (needsRecap(*c) && r.transcripts.count(c->id) && !(skipFailed && r.failed.count(c->id))) r.queue.push_back(c->id);
    if (!skipFailed) r.failed.clear();
    r.total = (int)r.queue.size();
    r.stage = ResumeUi::Stage::Recaps;
}

void App::resumeStop(const std::string& why) {
    ResumeUi& r = *resume_;
    r.stage = ResumeUi::Stage::Idle;
    r.queue.clear();
    r.error = why;
    for (size_t i = 0; i < jobs_.size(); ++i)
        if (util::startsWith(jobs_[i]->target, kTarget) && !jobs_[i]->finished()) jobs_[i]->cancel();
    r.running.clear();
    r.textJob = false;
}

// Toujours le compte Claude par défaut : ces échanges ne passent jamais par un fournisseur tiers.
bool App::resumeAsk(const std::string& label, const std::string& id, const std::string& model, const std::string& prompt,
                    std::function<void(claude::OneShot&)> done) {
    auto job = std::make_unique<claude::OneShot>();
    job->label = label;
    job->target = kTarget + id;
    job->onDone = [this, done](claude::OneShot& j) {
        resume_->cost += j.costUsd();
        done(j);
    };
    if (!job->start(claudeExe_, model, prompt, util::pathToUtf8(util::homeDir()))) return false;
    jobs_.push_back(std::move(job));
    return true;
}

void App::tickResume() {
    if (!resume_) return;
    ResumeUi& r = *resume_;
    using Stage = ResumeUi::Stage;
    if (r.autoTo >= 5 && !designerBusy() && !designer_.design.empty() && designer_.createdProject.empty() && !designer_.targetProject.empty()) {
        designer_.step = 3;
        r.autoTo = 0;
        designerCreate();
    }
    if (r.listing && r.listing->finished) {
        r.folders = std::move(r.listing->folders);
        r.listing.reset();
        for (auto it = r.chosen.begin(); it != r.chosen.end();)
            it = std::any_of(r.folders.begin(), r.folders.end(), [&](auto& f) { return f.dirName == *it; }) ? std::next(it) : r.chosen.erase(it);
        if ((r.autoTo || r.autoPick) && !r.folders.empty()) r.chosen.insert(r.folders.front().dirName);
    }
    for (auto& d : r.chosen)
        if (!r.scans.count(d))
            r.scans[d] = launch([d](ResumeJob& j) {
                j.sources = resume::scanSessions({d}, resume::appTitles(resume::claudeAppDir()), &j.progress, &j.skipped);
            });
    if (!r.nameEdited)  // nom et dossier de travail proposés : ceux du dossier coché le plus récent
        for (auto& f : r.folders)
            if (r.chosen.count(f.dirName)) {
                r.cwd = f.cwd;
                r.name = util::pathToUtf8(util::pathFromUtf8(f.cwd).filename());
                break;
            }
    if (r.import && r.import->finished) {
        JobPtr job = std::move(r.import);
        r.import.reset();
        if (!job->ok) toast("Import interrompu : " + job->error, true);
        r.imported = job->imported;
        workspace_.rescan();
        dirCache_.clear();
        r.known = knownConversations(workspace_, true);
        if (!r.importFolder.empty()) {
            const ws::Folder* f = workspace_.findFolderByPath(util::pathFromUtf8(r.importFolder));
            std::string s = count((size_t)r.imported.added, "discussion importée", "discussions importées");
            if (f) s += " dans « " + f->displayPath() + " »";
            if (r.importSkipped) s += ", " + count((size_t)r.importSkipped, "déjà dans vos projets", "déjà dans vos projets");
            for (auto& p : r.imported.problems) s += "\n" + p;
            toast(s + ".", !r.imported.problems.empty());
            selectedFolder_ = r.importFolder;
            r.picked = false;
            if (r.imported.problems.empty()) r.open = false;
            if (!r.openAfter.empty() && workspace_.findConversation(r.openAfter).second) {
                page_ = 0;
                openConversation(r.openAfter);
            }
            return;
        }
        r.justImported = true;
        r.failed.clear();
        r.error.clear();
        selectedFolder_ = r.projectPath;
        r.prepared = false;
        r.cost = 0;
        r.step = 1;
        toast("« " + r.projectName + " » : " + count((size_t)(r.imported.added + r.imported.updated), "discussion importée", "discussions importées") + ".");
    }
    if (r.prepare && r.prepare->finished) {
        r.transcripts = std::move(r.prepare->transcripts);
        r.chars = r.prepare->chars;
        r.prepare.reset();
        r.prepared = true;
        if (r.autoTo >= 2) {
            if (r.autoTo == 2) r.autoTo = 0;  // une seule rédaction : la fin relance l'estimation
            resumeUnderstand(false);
        }
    }
    if (r.exporting && r.exporting->finished) {
        JobPtr job = std::move(r.exporting);
        r.exporting.reset();
        const std::string dir = util::pathToUtf8(job->outDir);
        if (job->ok) toast("Discussions exportées : " + dir);
        else toast("Export incomplet : " + job->error, true);
        if (job->ok && optScreenshot_.empty()) util::openInShell(dir);
    }
    if (r.step == 1 && r.open && !r.prepared && !r.prepare && r.stage == Stage::Idle && !r.projectPath.empty()) resumePrepare();

    if (r.stage == Stage::Idle) return;
    ws::Folder* proj = workspace_.findFolderByPath(util::pathFromUtf8(r.projectPath));
    if (!proj) return resumeStop("Le projet n'existe plus.");
    if (r.stage == Stage::Recaps) {
        while (r.running.size() < 3 && !r.queue.empty()) {
            const std::string id = r.queue.front();
            r.queue.pop_front();
            const ws::ConversationMeta* m = workspace_.findConversation(id).second;
            if (!m) continue;
            r.running.insert(id);
            bool ok = resumeAsk("Résumé : " + util::truncateUtf8(m->title, 40), id, settings_.recapModel,
                                resume::recapPrompt(m->title, m->created, r.transcripts[id]), [this, id](claude::OneShot& j) {
                ResumeUi& r = *resume_;
                r.running.erase(id);
                if (j.error() == "Annulé") return;
                const ws::ConversationMeta* m = workspace_.findConversation(id).second;
                if (!j.ok() || !m) {
                    r.failed.insert(id);
                    r.error = j.error();
                    ++r.streak;
                    return;
                }
                r.streak = 0;
                ws::ConversationMeta copy = *m;
                copy.recap = resume::redactSecrets(util::trim(j.result()));
                copy.recapTime = util::nowUnix();
                for (auto& oc : open_)
                    if (oc->session->localId == id) oc->meta.recap = copy.recap, oc->meta.recapTime = copy.recapTime;
                workspace_.updateConversationMeta(copy);
            });
            if (!ok) return resumeStop("Claude Code n'a pas pu démarrer.");
        }
        if (r.streak >= 3) return resumeStop(r.error);  // limite d'usage, connexion… : inutile d'insister
        if (!r.queue.empty() || !r.running.empty()) return;
        if (!r.failed.empty() && r.total > 0) {  // à l'utilisateur de choisir : réessayer, ou continuer sans elles
            r.stage = Stage::Idle;
            return;
        }
        r.chunks = resume::recapChunks(discussions(proj));
        if (r.chunks.empty()) return resumeStop("Aucune discussion résumée : rien à raconter.");
        r.stage = r.chunks.size() > 1 ? Stage::Periods : Stage::Final;
        return;
    }
    if (r.textJob) return;
    const std::string model = r.model == 1 ? "opus" : "sonnet";
    if (r.stage == Stage::Periods) {
        if (r.partials.size() == r.chunks.size()) {
            r.stage = Stage::Final;
            return;
        }
        r.textJob = true;
        if (!resumeAsk("Historique : période " + std::to_string(r.partials.size() + 1), "periode", model,
                       resume::periodPrompt(proj->name, r.chunks[r.partials.size()]), [this](claude::OneShot& j) {
                ResumeUi& r = *resume_;
                r.textJob = false;
                if (j.error() == "Annulé") return;
                if (!j.ok()) return resumeStop(j.error());
                r.partials.push_back(j.result());
            }))
            resumeStop("Claude Code n'a pas pu démarrer.");
        return;
    }
    std::string material;
    for (auto& p : r.partials.empty() ? r.chunks : r.partials) material += p + "\n\n";
    std::string memory;
    if (ws::Folder* a = archiveOf(proj)) {
        const fs::path mem = a->path / util::pathFromUtf8("Mémoire");
        memory = resume::joinMarkdown(mem, 4000, 60000);
        std::error_code ec;
        for (auto& d : fs::directory_iterator(mem, ec))
            if (d.is_directory()) memory += resume::joinMarkdown(d.path(), 4000, 30000);
    }
    r.textJob = true;
    if (!resumeAsk("Historique : " + proj->name, "historique", model, resume::historyPrompt(proj->name, material, memory),
                   [this](claude::OneShot& j) {
            ResumeUi& r = *resume_;
            r.textJob = false;
            if (j.error() == "Annulé") return;
            ws::Folder* proj = workspace_.findFolderByPath(util::pathFromUtf8(r.projectPath));
            if (!j.ok() || !proj) return resumeStop(proj ? j.error() : "Le projet n'existe plus.");
            const std::string doc = resume::historyDocument(proj->name, j.result(), discussions(proj));
            const fs::path file = proj->path / resume::kHistoryFile;
            std::error_code ec;
            if (fs::exists(file, ec)) workspace_.removeFile(proj, file);  // la version précédente va à la corbeille
            if (!util::writeFileAtomic(file, doc)) return resumeStop("HISTORIQUE.md n'a pas pu être écrit.");
            proj->files.push_back(file);
            proj->recap = resume::projectDigest(doc, util::pathToUtf8(file));
            proj->recapTime = util::nowUnix();
            workspace_.saveFolderMeta(proj);
            r.stage = ResumeUi::Stage::Idle;
            r.prepared = false;
            r.error.clear();
            toast("Historique de « " + proj->name + " » prêt.");
            if (r.autoTo >= 3) r.step = 2;
            if (r.autoTo >= 4) resumeTeam();
        }))
        resumeStop("Claude Code n'a pas pu démarrer.");
}

// ---------------------------------------------------------------------------------------------------------------------
// Équipe : la demande part au Designer, qui propose ; l'utilisateur ajuste et valide là-bas.
// ---------------------------------------------------------------------------------------------------------------------

void App::resumeTeam() {
    ResumeUi& r = *resume_;
    ws::Folder* proj = workspace_.findFolderByPath(util::pathFromUtf8(r.projectPath));
    std::string history;
    if (!proj || !util::readFile(proj->path / resume::kHistoryFile, history)) {
        toast("L'historique du projet est introuvable : rédigez-le d'abord.", true);
        return;
    }
    if (designerBusy()) {
        toast("Le Designer travaille déjà sur une autre conception.", true);
        return;
    }
    const std::string cwd = proj->effectiveCwd();
    std::error_code ec;
    const bool there = !cwd.empty() && fs::is_directory(util::pathFromUtf8(cwd), ec);
    designerReset();
    designer_.targetProject = util::pathToUtf8(proj->path);
    designer_.req.kind = "auto";
    designer_.req.folder = cwd;
    designer_.req.analyzeFolder = there;
    designer_.cwd = cwd;
    designer_.req.description = resume::designerRequest(
        proj->name, history, there ? resume::joinMarkdown(util::pathFromUtf8(cwd) / ".claude" / "agents", 2500, 20000) : std::string());
    designerDirty_ = true;
    r.open = false;
    page_ = 3;
    designerRun(false);
}

// ---------------------------------------------------------------------------------------------------------------------
// Fenêtre
// ---------------------------------------------------------------------------------------------------------------------

// Première vue : d'où vient ce qu'on veut reprendre ?
void App::drawImportHome() {
    ResumeUi& r = *resume_;
    const auto& pal = ui::palette();
    const float em = ImGui::GetFontSize(), lh = ImGui::GetTextLineHeight();
    auto card = [&](const char* id, ui::Icon icon, const char* title, const char* text) {
        const float w = ImGui::GetContentRegionAvail().x, pad = em * 0.8f, tx = pad + em * 2.4f, wrap = std::max(em * 6, w - tx - em * 2.2f);
        const float textH = ImGui::CalcTextSize(text, nullptr, false, wrap).y, h = pad * 2 + lh * 1.25f + textH;
        const ImVec2 p = ImGui::GetCursorScreenPos(), q(p.x + w, p.y + h);
        const bool hit = ImGui::InvisibleButton(id, ImVec2(w, h));
        const bool hov = ImGui::IsItemHovered() || ImGui::IsItemFocused();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float rnd = ImGui::GetStyle().FrameRounding + 1;
        dl->AddRectFilled(p, q, ui::col(hov ? ImGui::GetStyleColorVec4(ImGuiCol_FrameBgHovered) : pal.cardBg), rnd);
        dl->AddRect(p, q, ui::col(ImGui::GetStyleColorVec4(ImGuiCol_Border)), rnd);
        ui::drawIcon(dl, icon, ImVec2(p.x + pad, p.y + (h - em * 1.5f) * 0.5f), em * 1.5f);
        dl->AddText(fontBold, em, ImVec2(p.x + tx, p.y + pad), ui::col(ImGui::GetStyleColorVec4(ImGuiCol_Text)), title);
        dl->AddText(ImGui::GetFont(), em, ImVec2(p.x + tx, p.y + pad + lh * 1.25f), ui::col(pal.dim), text, nullptr, wrap);
        const ImVec2 c(q.x - em * 1.1f, p.y + h * 0.5f);  // chevron
        dl->AddLine(ImVec2(c.x - em * 0.18f, c.y - em * 0.32f), ImVec2(c.x + em * 0.14f, c.y), ui::col(pal.dim), 1.5f);
        dl->AddLine(ImVec2(c.x + em * 0.14f, c.y), ImVec2(c.x - em * 0.18f, c.y + em * 0.32f), ui::col(pal.dim), 1.5f);
        ImGui::Spacing();
        return hit;
    };
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::TextWrapped("Que voulez-vous reprendre ?");
    ImGui::PopFont();
    ImGui::Spacing();
    if (running(r.import) || r.stage != ResumeUi::Stage::Idle) {
        working(running(r.import) ? "Import en cours…" : "Historique de « " + r.projectName + " » en cours…", now_);
        ui::sameLineIfFits(em * 4);
        if (ui::chip("Voir")) r.view = ImportView::Claude;
        ImGui::Spacing();
    }
    if (card("##claude", ui::Icon::Chat, "Des discussions de Claude",
             "Application Claude (onglet Code) ou terminal. Elles sont déjà sur cet ordinateur."))
        openImport(ImportView::Claude, r.dest == 1);
    if (card("##chat", ui::Icon::FileData, "Des conversations de claude.ai",
             "Onglet Chat, site web ou mobile. Il faut l'archive que Claude envoie par e-mail."))
        openImport(ImportView::Chat, r.dest == 1);
    if (card("##archive", ui::Icon::Project, "Un projet ClaudeDesk", "Archive .zip exportée depuis un autre ordinateur."))
        openProjectImport();
    dim("Vous avez déjà l'archive ? Glissez-la sur la fenêtre : ClaudeDesk la reconnaît.");
}

void App::drawResumeSources() {
    ResumeUi& r = *resume_;
    const auto& pal = ui::palette();
    const float em = ImGui::GetFontSize();
    const bool importing = running(r.import);
    ImGui::BeginDisabled(importing);

    std::vector<resume::Source*> code, chat;
    int skipped = 0;
    bool scanning = running(r.listing);
    std::string scanText;
    for (auto& d : r.chosen) {
        auto it = r.scans.find(d);
        if (it == r.scans.end() || running(it->second)) {
            scanning = true;
            if (it != r.scans.end())
                scanText = "Lecture des discussions… " + std::to_string(it->second->progress.done) + " / " + std::to_string(it->second->progress.total);
            continue;
        }
        skipped += it->second->skipped;
        for (auto& s : it->second->sources) code.push_back(&s);
    }
    if (r.chatJob && r.chatJob->finished)
        for (auto& s : r.chatJob->chat.conversations) chat.push_back(&s);
    // Un projet se reprend en entier, un dossier reçoit quelques discussions choisies — tant que rien n'a été coché à la main.
    if (!r.picked)
        for (auto* s : code) s->selected = r.dest == 0;
    if (r.autoFolder && !scanning && !code.empty() && !importing) {  // test
        r.autoFolder = false;
        r.picked = true;
        code.back()->selected = true;
        ImGui::EndDisabled();
        resumeImport();
        return;
    }

    dim(r.tab ? "Cochez les conversations à reprendre. Elles s'ajoutent à celles cochées sur cet ordinateur."
              : "Cochez un dossier : ses discussions apparaissent à côté. Rien n'est modifié dans Claude.");
    const float footer = ImGui::GetFrameHeightWithSpacing() * 3 + ImGui::GetTextLineHeightWithSpacing() * (skipped && !r.tab ? 3.6f : 2.6f);
    const float listH = -footer;
    if (r.tab == 0) {
        ImGui::BeginChild("##dossiers", ImVec2(std::min(em * 15, ImGui::GetContentRegionAvail().x * 0.36f), listH),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
        if (running(r.listing)) working("Recherche…", now_);
        else if (r.folders.empty()) dim("Aucune discussion de Claude sur cet ordinateur.");
        for (auto& f : r.folders) {
            ImGui::PushID(f.dirName.c_str());
            bool on = r.chosen.count(f.dirName) > 0;
            const std::string shown = f.cwd.empty() ? f.dirName : ui::shortPath(f.cwd, 1);
            if (ImGui::Checkbox((shown + "  (" + std::to_string(f.sessions) + ")").c_str(), &on)) {
                if (on) r.chosen.insert(f.dirName);
                else r.chosen.erase(f.dirName);
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s\nDernière activité : %s", f.cwd.c_str(), util::humanDate(f.lastModified).c_str());
            ImGui::PopID();
        }
        ImGui::EndChild();
        ImGui::SameLine();
    }
    auto chosen = [](const std::vector<resume::Source*>& v) { return (size_t)std::count_if(v.begin(), v.end(), [](auto* s) { return s->selected; }); };

    ImGui::BeginChild("##discussions", ImVec2(0, listH), ImGuiChildFlags_Borders);
    const std::string l0 = "Cet ordinateur (" + std::to_string(chosen(code)) + ")###t0", l1 = "claude.ai (" + std::to_string(chosen(chat)) + ")###t1";
    const char* const tabs[] = {l0.c_str(), l1.c_str()};
    ui::segmented("##source", &r.tab, tabs, 2);
    auto& list = r.tab ? chat : code;
    if (r.tab) {
        if (running(r.chatJob)) working("Lecture de l'export…", now_);
        else {
            if (chat.empty())
                dim("Dans Claude : Réglages › Confidentialité › Exporter les données. Un lien arrive par e-mail, valable 24 h : "
                    "téléchargez le .zip et choisissez-le ici.");
            if (ImGui::Button(r.chatFile.empty() ? "Choisir l'archive…" : "Autre archive…"))
                openOneFileDialog([this](const std::string& f) {
                    // Un projet ClaudeDesk choisi ici par erreur est reconnu et ouvert au bon endroit.
                    if (!importArchive(f)) loadChatExport(f);
                }, "Export de Claude", "zip;json");
            if (!r.chatFile.empty()) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", ui::shortPath(r.chatFile, 1).c_str());
            }
            if (r.chatJob && !r.chatJob->ok) {
                ImGui::PushStyleColor(ImGuiCol_Text, pal.err);
                ImGui::TextWrapped("%s", r.chatJob->error.c_str());
                ImGui::PopStyleColor();
            }
        }
    }
    if (scanning && !r.tab) working(scanText.empty() ? "Lecture des discussions…" : scanText, now_);
    if (!list.empty()) {
        ImGui::SetNextItemWidth(std::max(em * 8, ImGui::GetContentRegionAvail().x - em * 14));
        ImGui::InputTextWithHint("##filtre", "Filtrer par titre…", &r.filter);
        auto visible = [&](const resume::Source& s) {
            return r.filter.empty() || util::containsInsensitive(s.title, r.filter) || util::containsInsensitive(s.firstPrompt, r.filter) ||
                   util::containsInsensitive(s.project, r.filter);
        };
        auto setAll = [&](bool on) {
            r.picked = true;
            for (auto* s : list)
                if (visible(*s)) s->selected = on;
        };
        ui::sameLineIfFits(em * 6);
        if (ImGui::SmallButton("Tout cocher")) setAll(true);
        ui::sameLineIfFits(em * 7);
        if (ImGui::SmallButton("Tout décocher")) setAll(false);
        const bool wide = ImGui::GetContentRegionAvail().x > em * 26;
        if (ImGui::BeginTable("##liste", wide ? 3 : 1, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY)) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Discussion", ImGuiTableColumnFlags_WidthStretch);
            if (wide) {
                ImGui::TableSetupColumn("Dernier message", ImGuiTableColumnFlags_WidthFixed, em * 8);
                ImGui::TableSetupColumn("Messages", ImGuiTableColumnFlags_WidthFixed, em * 5);
            }
            ImGui::TableHeadersRow();
            for (size_t i = list.size(); i-- > 0;) {  // la plus récente en premier
                auto& s = *list[i];
                if (!visible(s)) continue;
                const bool here = r.known.count(s.id) > 0;
                ImGui::PushID((int)i);
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                if (here) ImGui::PushStyleColor(ImGuiCol_Text, pal.dim);
                if (ImGui::Checkbox((s.title + "##s").c_str(), &s.selected)) r.picked = true;
                if (here) ImGui::PopStyleColor();
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s%s%s\n%s · %s", here ? "Déjà dans vos projets\n" : "",
                                      s.project.empty() ? "" : ("Projet : " + s.project + "\n").c_str(), s.firstPrompt.c_str(),
                                      util::humanDate(s.end).c_str(), count((size_t)s.messages, "message", "messages").c_str());
                if (wide) {
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextDisabled("%s", util::humanDate(s.end).c_str());
                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%d", s.messages);
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    } else if (!r.tab && !scanning) {
        dim(r.chosen.empty() ? "Aucun dossier coché." : "Aucune discussion avec un message de vous dans ce dossier.");
    }
    ImGui::EndChild();
    if (skipped && !r.tab)
        dim(count((size_t)skipped, "session automatique, sans message de vous, est ignorée.", "sessions automatiques, sans message de vous, sont ignorées."));

    // Destination
    const size_t nCode = chosen(code), nChat = chosen(chat);
    static const char* const dests[] = {"Un projet, avec son historique", "Un dossier existant"};
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Vers");
    ImGui::SameLine();
    ui::segmented("##dest", &r.dest, dests, 2);
    bool ready = nCode + nChat > 0 && !scanning && !running(r.chatJob);
    if (r.dest == 0) {
        if (!r.nameEdited && nCode == 0 && nChat > 0 && r.name.empty()) {  // claude.ai seul : le projet d'origine, s'il est connu
            for (auto* s : chat)
                if (s->selected && !s->project.empty()) { r.name = s->project; break; }
            if (r.name.empty()) r.name = "Conversations claude.ai";
        }
        const float labels = ImGui::CalcTextSize("Nom du projetDossier de travail").x + ImGui::GetStyle().ItemInnerSpacing.x * 2 + ImGui::GetStyle().ItemSpacing.x;
        const float w = ImGui::GetContentRegionAvail().x - labels;
        ImGui::SetNextItemWidth(std::max(em * 5, w * 0.4f));
        if (ImGui::InputText("Nom du projet", &r.name)) r.nameEdited = true;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::max(em * 5, w * 0.6f));
        if (ImGui::InputText("Dossier de travail", &r.cwd)) r.nameEdited = true;
        if (util::trim(r.name).empty()) ready = false;
        ws::Folder* existing = r.name.empty() ? nullptr : projectNamed(workspace_, r.name);
        dim(existing ? "Ce projet existe déjà : seules les discussions nouvelles ou poursuivies depuis y seront ajoutées."
                     : "Un nouveau projet confidentiel sera créé : ses échanges ne partent jamais vers un compte d'IA tiers.");
    } else {
        ws::Folder* dest = r.destFolder.empty() ? nullptr : workspace_.findFolderByPath(util::pathFromUtf8(r.destFolder));
        const std::string shown = dest ? dest->displayPath() : std::string("Divers");
        ImGui::SetNextItemWidth(ui::fitItemWidth(em * 24, "Dossier"));
        if (ImGui::BeginCombo("Dossier", shown.c_str())) {
            std::function<void(ws::Folder*)> rec = [&](ws::Folder* f) {
                if (f->archive) return;
                const std::string path = util::pathToUtf8(f->path);
                if (ImGui::Selectable((f->displayPath() + "##" + path).c_str(), f == dest)) r.destFolder = path;
                for (auto& c : f->children) rec(c.get());
            };
            if (ImGui::Selectable("Divers", !dest || dest->name == "Divers")) r.destFolder.clear();
            for (auto& p : workspace_.projects())
                if (p->name != "Divers") rec(p.get());
            ImGui::EndCombo();
        }
        dim(nChat ? "Les discussions de cet ordinateur se reprennent telles quelles ; celles de claude.ai, par « Repartir du résumé »."
                  : "Votre prochain message reprend la discussion exactement là où elle s'était arrêtée.");
    }
    ImGui::EndDisabled();
    if (importing) {
        working("Import… " + std::to_string(r.import->progress.done) + " / " + std::to_string(r.import->progress.total), now_);
        ImGui::SameLine();
        if (ui::chip("Arrêter")) r.import->progress.cancel = true;
        return;
    }
    ImGui::BeginDisabled(!ready);
    const std::string label = nCode + nChat ? "Importer " + count(nCode + nChat, "discussion", "discussions") : std::string("Importer");
    if (primary((label + "###go").c_str())) resumeImport();
    ImGui::EndDisabled();
    if (r.autoTo && nCode && !scanning) resumeImport();
}

void App::drawResumeHistory() {
    ResumeUi& r = *resume_;
    const auto& pal = ui::palette();
    using Stage = ResumeUi::Stage;
    ws::Folder* proj = workspace_.findFolderByPath(util::pathFromUtf8(r.projectPath));
    const auto all = archived(proj);
    if (all.empty()) {
        dim("Aucune discussion importée dans ce projet. Commencez par l'étape 1.");
        return;
    }
    if (r.justImported) {
        std::string s = count((size_t)r.imported.added, "discussion ajoutée", "discussions ajoutées");
        if (r.imported.updated) s += ", " + count((size_t)r.imported.updated, "mise à jour", "mises à jour");
        if (r.importSkipped) s += ", " + count((size_t)r.importSkipped, "laissée dans son dossier actuel", "laissées dans leur dossier actuel");
        if (r.imported.unchanged) s += ", " + count((size_t)r.imported.unchanged, "déjà à jour", "déjà à jour");
        if (r.imported.documents) s += ", " + count((size_t)r.imported.documents, "document", "documents");
        ImGui::TextColored(pal.ok, "%s.", s.c_str());
        for (auto& p : r.imported.problems) ImGui::TextColored(pal.warn, "%s", p.c_str());
        ImGui::Spacing();
    }
    std::error_code ec;
    const fs::path file = proj->path / resume::kHistoryFile;
    const bool have = fs::exists(file, ec);

    ImGui::PushFont(fontBold, 0.0f);
    ImGui::TextUnformatted("Historique du projet");
    ImGui::PopFont();
    ImGui::TextWrapped("Claude résume chaque discussion, puis rédige un document unique : état actuel, reste à faire, décisions et "
                       "raisons, chronologie, votre façon de travailler. Chaque fait renvoie à sa discussion.");
    dim("Les clés et mots de passe reconnus sont masqués avant l'envoi. Tout passe par votre compte Claude.");
    ImGui::Spacing();
    if (r.stage != Stage::Idle) {
        const int done = r.total - (int)r.queue.size() - (int)r.running.size();
        if (r.stage == Stage::Recaps) {
            working("Résumé des discussions : " + std::to_string(done) + " / " + std::to_string(r.total), now_);
            bar(done, r.total);
        } else if (r.stage == Stage::Periods) {
            working("Synthèse par période : " + std::to_string(r.partials.size()) + " / " + std::to_string(r.chunks.size()), now_);
            bar((int)r.partials.size(), (int)r.chunks.size());
        } else {
            working("Rédaction de l'historique…", now_);
        }
        dim("Vous pouvez fermer cette fenêtre et continuer à travailler.");
        if (ImGui::Button("Arrêter")) resumeStop("");
        ImGui::SameLine();
        ImGui::TextDisabled("Les résumés déjà faits sont gardés.");
        return;
    }
    if (running(r.prepare)) {
        working("Estimation… " + std::to_string(r.prepare->progress.done) + " / " + std::to_string(r.prepare->progress.total), now_);
    } else if (r.prepared) {
        const size_t readable = r.transcripts.size();
        if (readable)
            ImGui::TextWrapped("À prévoir : %s et la rédaction finale, soit environ %s jetons lus, pris sur votre forfait Claude.",
                               count(readable, "discussion à résumer", "discussions à résumer").c_str(),
                               util::humanTokens((int64_t)((double)r.chars / 3.3) + (int64_t)readable * 700 + 20000).c_str());
        else
            ImGui::TextWrapped("Toutes les discussions sont résumées : il ne reste que la rédaction de l'historique.");
        static const char* const models[] = {"Sonnet", "Opus"};
        ImGui::TextUnformatted("Rédigé par");
        ImGui::SameLine();
        ui::segmented("##modele", &r.model, models, 2);
        if (!r.failed.empty())
            ImGui::TextColored(pal.warn, "%s", count(r.failed.size(), "résumé a échoué.", "résumés ont échoué.").c_str());
        if (!r.error.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, pal.err);
            ImGui::TextWrapped("%s", util::truncateUtf8(r.error, 300).c_str());
            ImGui::PopStyleColor();
        }
        ImGui::BeginDisabled(claudeExe_.empty());
        const bool again = !r.failed.empty() || !r.error.empty() || (readable && (have || readable < all.size()));
        const char* label = !again ? (have ? "Rédiger à nouveau" : "Rédiger l'historique") : have ? "Mettre l'historique à jour" : "Reprendre";
        if (have && !again ? ImGui::Button(label) : primary(label)) resumeUnderstand(false);
        if (!r.failed.empty() && r.failed.size() < all.size()) {
            ImGui::SameLine();
            if (ImGui::Button("Continuer sans elles")) resumeUnderstand(true);
        }
        ImGui::EndDisabled();
    }
    if (r.cost > 0) ImGui::TextDisabled("Équivalent API de cette rédaction : %s", util::formatUsd(r.cost).c_str());
    ImGui::Separator();
    if (have) {
        if (ImGui::Button("Lire l'historique")) util::openInShell(util::pathToUtf8(file));
        ImGui::SameLine();
        if (primary("Continuer avec une équipe")) r.step = 2;
        ImGui::SameLine();
    }
    if (running(r.exporting)) {
        working("Export… " + std::to_string(r.exporting->progress.done) + " / " + std::to_string(r.exporting->progress.total), now_);
    } else if (ImGui::Button("Exporter en fichiers lisibles…")) {
        openFolderDialog([this](const std::string& dir) { resumeExport(dir); });
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Un dossier avec un fichier Markdown par discussion, et l'historique");
}

void App::resumeExport(const std::string& dir) {
    ResumeUi& r = *resume_;
    ws::Folder* proj = workspace_.findFolderByPath(util::pathFromUtf8(r.projectPath));
    if (!proj || running(r.exporting)) return;
    std::vector<resume::ExportItem> items;
    for (auto* c : archived(proj)) items.push_back({util::pathToUtf8(c->file), c->title, c->created});
    r.exporting = launch([dir, name = proj->name, hist = util::pathToUtf8(proj->path / resume::kHistoryFile), items](ResumeJob& j) {
        j.ok = resume::exportReadable(util::pathFromUtf8(dir), name, hist, items, j.outDir, &j.progress, &j.error);
    });
}

void App::drawResumeTeam() {
    ResumeUi& r = *resume_;
    ws::Folder* proj = workspace_.findFolderByPath(util::pathFromUtf8(r.projectPath));
    std::error_code ec;
    if (!proj || !fs::exists(proj->path / resume::kHistoryFile, ec)) {
        dim("L'équipe se construit à partir de l'historique. Rédigez-le d'abord à l'étape 2.");
        return;
    }
    ImGui::TextWrapped("Le Designer lit l'historique, le dossier de travail et les agents déjà présents, puis propose une équipe qui "
                       "continue dans le même esprit : qui fait quoi, avec quelles règles, et par quoi commencer.");
    dim("Vous relisez et ajustez sa proposition. Aucun agent n'est créé ni lancé avant votre accord, et aucun fichier existant "
        "n'est remplacé.");
    ImGui::Spacing();
    const std::string cwd = proj->effectiveCwd();
    if (cwd.empty() || !fs::is_directory(util::pathFromUtf8(cwd), ec))
        ImGui::TextColored(ui::palette().warn, "Dossier de travail introuvable : la proposition se basera sur l'historique seul.");
    const bool draft = !designer_.design.empty() && designer_.createdProject.empty();
    if (draft) ImGui::TextColored(ui::palette().warn, "Une conception non terminée est dans le Designer. Elle sera remplacée.");
    ImGui::BeginDisabled(claudeExe_.empty() || designerBusy());
    if (primary(draft ? "Remplacer et proposer une équipe" : "Proposer une équipe")) resumeTeam();
    ImGui::EndDisabled();
}

void App::drawResumeWindow() {
    if (!resume_ || !resume_->open) return;
    ResumeUi& r = *resume_;
    const float em = ImGui::GetFontSize();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    // Taille selon la vue : un choix ou un formulaire court n'a pas besoin de la place d'une liste de discussions.
    const bool wide = r.view == ImportView::Claude || r.view == ImportView::Chat;
    const ImVec2 want = wide ? ImVec2(em * 58, em * 38) : ImVec2(em * 40, r.view == ImportView::Home ? em * 21 : em * 28);
    const int key = wide ? 2 : (int)r.view + 1;
    const ImGuiCond cond = r.sizedFor == key ? ImGuiCond_Appearing : ImGuiCond_Always;
    r.sizedFor = key;
    ImGui::SetNextWindowSize(ImVec2(std::min(want.x, vp->WorkSize.x - 32), std::min(want.y, vp->WorkSize.y - 32)), cond);
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f), cond, ImVec2(0.5f, 0.5f));
    if (r.focus) ImGui::SetNextWindowFocus(), r.focus = false;
    const bool project = r.view == ImportView::Claude && r.step > 0 && !r.projectName.empty();
    const std::string title = (project ? "Reprendre « " + r.projectName + " »" : std::string("Importer")) + "###reprise";
    if (ImGui::Begin(title.c_str(), &r.open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking)) {
        if (r.view == ImportView::Home) {
            drawImportHome();
        } else {
            if (ui::chip("‹ Autre source")) r.view = ImportView::Home;
            if (r.view == ImportView::Archive) {
                ImGui::Spacing();
                ImGui::BeginChild("##archive");
                drawProjectImportForm(r.open);
                ImGui::EndChild();
            } else {
                if (r.dest == 0 || r.step > 0) {
                    static const char* const steps[] = {"1. Discussions", "2. Historique", "3. Équipe"};
                    int step = r.step;
                    ui::sameLineIfFits(em * 21);
                    if (ui::segmented("##etapes", &step, steps, 3)) {
                        if (step == 0 && r.folders.empty() && !resumeBusy()) openResume();
                        r.step = step;
                    }
                }
                ImGui::Spacing();
                if (r.step == 0) drawResumeSources();
                else if (r.step == 1) drawResumeHistory();
                else drawResumeTeam();
            }
        }
    }
    ImGui::End();
}

// Tests sans souris : --panel reprise ; reprise!1 (import du dossier le plus récent), reprise!2 (+ historique),
// reprise!3 (+ étape Équipe), reprise!4 (+ proposition du Designer), reprise!5 (+ équipe ajoutée au projet).
// --panel importer[:claude|:dossier|:chat[:<export>]] : fenêtre « Importer » ; history = importer:dossier ;
// importer!:dossier (importe la discussion la plus récente dans « Divers »).
void App::setupResumeTest() {
    if (optPanel_ == "history" || optPanel_ == "importer:dossier" || optPanel_ == "importer!:dossier") {
        openImport(ImportView::Claude, true);
        resume_->autoFolder = optPanel_ == "importer!:dossier";
        resume_->autoPick = true;
        return;
    }
    if (optPanel_ == "importer") return openImport();
    if (optPanel_ == "importer:claude") {
        openImport(ImportView::Claude);
        resume_->autoPick = true;
        return;
    }
    if (util::startsWith(optPanel_, "importer:chat")) {
        if (optPanel_.size() > 14) loadChatExport(optPanel_.substr(14));
        else openImport(ImportView::Chat);
        return;
    }
    if (!util::startsWith(optPanel_, "reprise")) return;
    openResume();
    if (optPanel_.size() > 8 && optPanel_[7] == '!') resume_->autoTo = optPanel_[8] - '0';
}

}  // namespace app
