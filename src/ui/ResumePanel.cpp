// « Reprendre un projet Claude » : importer les discussions d'un projet mené dans l'application Claude, en faire un
// historique, puis préparer l'équipe d'agents qui continue (Designer). Lecture et import dans un thread ; les appels à
// Claude sont des OneShot sans outils, suivis par tickResume même fenêtre fermée.
// Moteur : workspace/ProjectResume (tests/test_resume.cpp) ; spec : docs/etudes-features/reprise-projet-claude.md.
#include <algorithm>
#include <deque>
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
    JobPtr import;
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

void App::openResume(ws::Folder* project) {
    if (!resume_) resume_ = std::make_shared<ResumeUi>();
    ResumeUi& r = *resume_;
    r.open = r.focus = true;
    if (resumeBusy()) return;  // un travail est en cours : on montre où il en est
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
    auto add = [&](const std::vector<resume::Source>& v) {
        for (auto& s : v)
            if (s.selected && !open.count(s.id)) plan.sources.push_back(s);  // ouverte dans un onglet : ne pas l'écraser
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
        if (r.autoTo && !r.folders.empty()) r.chosen.insert(r.folders.front().dirName);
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
        r.justImported = true;
        r.failed.clear();
        r.error.clear();
        workspace_.rescan();
        dirCache_.clear();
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

void App::drawResumeSources() {
    ResumeUi& r = *resume_;
    const auto& pal = ui::palette();
    const float em = ImGui::GetFontSize();
    const bool importing = running(r.import);
    ImGui::BeginDisabled(importing);
    dim("Cochez le dossier du projet : ses discussions de l'onglet Code apparaissent à droite. Rien n'est modifié dans Claude.");
    const float footer = ImGui::GetFrameHeightWithSpacing() * 3.4f + ImGui::GetTextLineHeightWithSpacing();
    ImGui::BeginChild("##dossiers", ImVec2(em * 15, -footer), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
    if (running(r.listing)) working("Recherche…", now_);
    else if (r.folders.empty()) dim("Aucune discussion de l'onglet Code sur cet ordinateur.");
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

    std::vector<resume::Source*> code, chat;
    int skipped = 0;
    bool scanning = false;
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
    auto chosen = [](const std::vector<resume::Source*>& v) { return (size_t)std::count_if(v.begin(), v.end(), [](auto* s) { return s->selected; }); };
    const size_t nCode = chosen(code), nChat = chosen(chat);

    ImGui::BeginChild("##discussions", ImVec2(0, -footer), ImGuiChildFlags_Borders);
    const std::string l0 = "Onglet Code (" + std::to_string(nCode) + ")", l1 = "Onglet Chat (" + std::to_string(nChat) + ")";
    const char* const tabs[] = {l0.c_str(), l1.c_str()};
    ui::segmented("##source", &r.tab, tabs, 2);
    auto& list = r.tab ? chat : code;
    if (r.tab) {
        if (running(r.chatJob)) working("Lecture de l'export…", now_);
        else {
            if (ImGui::Button(r.chatFile.empty() ? "Choisir l'export claude.ai…" : "Choisir un autre export…"))
                openOneFileDialog([this](const std::string& f) {
                    resume_->chatFile = f;
                    resume_->chatJob = launch([f](ResumeJob& j) { j.ok = resume::readChatExport(util::pathFromUtf8(f), j.chat, &j.error); });
                }, "Export de Claude", "zip;json");
            ImGui::SameLine();
            ui::helpMarker("Les discussions de l'onglet Chat ne sont pas sur votre ordinateur.\n"
                           "Dans Claude : Réglages › Confidentialité › Exporter les données.\n"
                           "Un lien arrive par e-mail (valable 24 h) : téléchargez le fichier .zip et choisissez-le ici.");
            if (r.chatJob && !r.chatJob->ok) ImGui::TextColored(pal.err, "%s", r.chatJob->error.c_str());
            else if (!chat.empty()) dim("Cochez les discussions de ce projet. L'export ne dit pas toujours à quel projet elles appartiennent.");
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
        ui::sameLineIfFits(em * 6);
        if (ImGui::SmallButton("Tout cocher"))
            for (auto* s : list) if (visible(*s)) s->selected = true;
        ui::sameLineIfFits(em * 7);
        if (ImGui::SmallButton("Tout décocher"))
            for (auto* s : list) if (visible(*s)) s->selected = false;
        if (ImGui::BeginTable("##liste", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY)) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Discussion", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Dernier message", ImGuiTableColumnFlags_WidthFixed, em * 8);
            ImGui::TableSetupColumn("Messages", ImGuiTableColumnFlags_WidthFixed, em * 5);
            ImGui::TableHeadersRow();
            for (size_t i = list.size(); i-- > 0;) {  // la plus récente en premier
                auto& s = *list[i];
                if (!visible(s)) continue;
                ImGui::PushID((int)i);
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::Checkbox((s.title + "##s").c_str(), &s.selected);
                if (ImGui::IsItemHovered() && !s.firstPrompt.empty())
                    ImGui::SetTooltip("%s%s", s.project.empty() ? "" : ("Projet : " + s.project + "\n").c_str(), s.firstPrompt.c_str());
                ImGui::TableSetColumnIndex(1);
                ImGui::TextDisabled("%s", util::isoFromUnix(s.end).substr(0, 10).c_str());
                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%d", s.messages);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    } else if (!r.tab && !scanning) {
        dim(r.chosen.empty() ? "Aucun dossier coché." : "Aucune discussion avec un message de vous dans ce dossier.");
    }
    ImGui::EndChild();
    if (skipped)
        dim(count((size_t)skipped, "session automatique, sans message de vous, est ignorée.", "sessions automatiques, sans message de vous, sont ignorées."));

    ImGui::SetNextItemWidth(em * 14);
    if (ImGui::InputText("Nom du projet", &r.name)) r.nameEdited = true;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(std::max(em * 8, ImGui::GetContentRegionAvail().x - em * 9));
    if (ImGui::InputText("Dossier de travail", &r.cwd)) r.nameEdited = true;
    ws::Folder* existing = r.name.empty() ? nullptr : projectNamed(workspace_, r.name);
    dim(existing ? "Ce projet existe déjà : seules les discussions nouvelles ou poursuivies depuis y seront ajoutées."
                 : "Un nouveau projet confidentiel sera créé : ses échanges ne partent jamais vers un compte d'IA tiers.");
    ImGui::EndDisabled();
    if (importing) {
        working("Import… " + std::to_string(r.import->progress.done) + " / " + std::to_string(r.import->progress.total), now_);
        ImGui::SameLine();
        if (ui::chip("Arrêter")) r.import->progress.cancel = true;
        return;
    }
    ImGui::BeginDisabled(nCode + nChat == 0 || util::trim(r.name).empty() || scanning || running(r.chatJob));
    if (primary(("Importer " + count(nCode + nChat, "discussion", "discussions")).c_str())) resumeImport();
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
            ImGui::TextWrapped("À prévoir : %s et la rédaction finale, soit environ %s jetons lus, pris sur votre quota Claude.",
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
    ImGui::SetNextWindowSize(ImVec2(std::min(em * 58, vp->WorkSize.x - 32), std::min(em * 38, vp->WorkSize.y - 32)), ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    if (r.focus) ImGui::SetNextWindowFocus(), r.focus = false;
    if (ImGui::Begin("Reprendre un projet Claude###reprise", &r.open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking)) {
        static const char* const steps[] = {"1. Discussions", "2. Historique", "3. Équipe"};
        int step = r.step;
        if (ui::segmented("##etapes", &step, steps, 3)) {
            if (step == 0 && r.folders.empty() && !resumeBusy()) openResume();
            r.step = step;
        }
        if (r.step && !r.projectName.empty()) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", r.projectName.c_str());
        }
        ImGui::Spacing();
        if (r.step == 0) drawResumeSources();
        else if (r.step == 1) drawResumeHistory();
        else drawResumeTeam();
    }
    ImGui::End();
}

// Tests sans souris : --panel reprise ; reprise!1 (import du dossier le plus récent), reprise!2 (+ historique),
// reprise!3 (+ étape Équipe), reprise!4 (+ proposition du Designer), reprise!5 (+ équipe ajoutée au projet).
void App::setupResumeTest() {
    if (!util::startsWith(optPanel_, "reprise")) return;
    openResume();
    if (optPanel_.size() > 8 && optPanel_[7] == '!') resume_->autoTo = optPanel_[8] - '0';
}

}  // namespace app
