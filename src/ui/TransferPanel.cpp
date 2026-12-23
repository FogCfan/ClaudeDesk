// Transfert de projets entre machines : fenêtre « Exporter le projet », et formulaire d'une archive de projet dans la
// fenêtre « Importer » (ResumePanel.cpp).
// Le travail (inventaire, archive, extraction) tourne dans un thread ; l'interface lit l'avancement (transfer::Progress)
// et termine l'import sur le thread de l'interface (corbeille de l'ancien projet, renommage, relecture des projets).
// Moteur : workspace/ProjectTransfer (testé dans tests/test_transfer.cpp).
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <thread>
#include <utility>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_stdlib.h>

#include "app/App.h"
#include "claude/Verifier.h"
#include "ui/Icons.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Strings.h"
#include "workspace/ProjectTransfer.h"

namespace app {

namespace fs = std::filesystem;

struct TransferJob {
    enum class Kind { Plan, Export, Import } kind = Kind::Plan;
    transfer::Progress progress;
    std::atomic<bool> finished{false};
    bool ok = false;
    std::string error;
    transfer::ExportPlan plan;      // Plan
    transfer::ImportResult result;  // Import
};

struct TransferUi {
    int mode = 0;  // 0 fermée, 1 export, 2 import
    bool focus = false;
    // --- Export ---
    std::string projectPath, projectName, cwd;
    int work = 0;  // 0 modifiés par les agents, 1 tout le dossier, 2 aucun
    bool claudeHistory = true, gitBundle = false;
    // Fichiers trop gros pour l'archive : seuil, envoi par git (branche claudedesk/transfert, Git LFS) et distant
    int thresholdMb = 512;
    bool largeViaGit = true;
    int remote = 0;  // dépôt sans distant : 0 nouveau dépôt GitHub privé, 1 autre adresse
    std::string githubName, remoteUrl;
    int exportedLarge = 0;  // gros fichiers envoyés par git lors du dernier export
    std::shared_ptr<TransferJob> plan;  // inventaire le plus récent
    std::string exported;               // dernière archive écrite
    uint64_t exportedBytes = 0;
    std::string autoExport;             // tests : --panel export:<zip> (export lancé dès l'inventaire fini)
    // --- Import ---
    std::string zip, manifestError;
    transfer::Manifest manifest;
    bool manifestOk = false;
    std::string name, cwdDest;
    int conflict = 0;  // nom déjà pris : 0 remplacer, 1 importer une copie
    bool importClaude = true, importGit = true, importLarge = true;
    std::string checkedCwd;  // état du dossier de travail choisi, relu seulement quand il change
    bool cwdExists = false, cwdEmpty = true, cwdRepo = false;
    std::string staging, finalDir;  // import en cours
    bool replacing = false;
    bool autoImport = false;  // tests : --panel import!:<zip>
    std::string doneSummary;
    std::vector<std::string> doneNotes;
    // --- Travail en cours (export ou import) ---
    std::shared_ptr<TransferJob> job;
};

namespace {

std::string humanBytes(uint64_t b) {
    char buf[32];
    if (b < 1024) std::snprintf(buf, sizeof buf, "%llu o", (unsigned long long)b);
    else if (b < 1024 * 1024) std::snprintf(buf, sizeof buf, "%.0f Ko", b / 1024.0);
    else if (b < 1024ull * 1024 * 1024) std::snprintf(buf, sizeof buf, "%.1f Mo", b / (1024.0 * 1024));
    else std::snprintf(buf, sizeof buf, "%.2f Go", b / (1024.0 * 1024 * 1024));
    std::string s = buf;
    std::replace(s.begin(), s.end(), '.', ',');
    return s;
}

std::string plural(int n, const char* one, const char* many) { return std::to_string(n) + " " + (n > 1 ? many : one); }

transfer::ExportOptions exportOptions(const TransferUi& t) {
    transfer::ExportOptions o;
    o.work = t.work == 1 ? transfer::WorkFiles::All : t.work == 2 ? transfer::WorkFiles::None : transfer::WorkFiles::Modified;
    o.claudeHistory = t.claudeHistory;
    o.gitBundle = t.gitBundle;
    o.largeThreshold = (uint64_t)std::max(1, t.thresholdMb) * 1024 * 1024;
    o.largeViaGit = t.largeViaGit;
    o.remote = t.remote == 1 ? transfer::LargeRemote::Url : transfer::LargeRemote::GitHub;
    o.githubName = t.githubName;
    o.remoteUrl = t.remoteUrl;
    return o;
}

void startPlan(TransferUi& t) {
    if (t.plan) t.plan->progress.cancel = true;
    auto job = std::make_shared<TransferJob>();
    job->kind = TransferJob::Kind::Plan;
    t.plan = job;
    const fs::path proj = util::pathFromUtf8(t.projectPath);
    const std::string cwd = t.cwd;
    const transfer::ExportOptions o = exportOptions(t);
    std::thread([job, proj, cwd, o] {
        claude::ProcessRunner git;
        job->plan = transfer::planExport(proj, cwd, o, &git, &job->progress);
        job->error = job->plan.error;
        job->ok = job->error.empty() && !job->progress.cancel.load();
        job->finished = true;
    }).detach();
}

void startExport(TransferUi& t, std::string path) {
    if (!t.plan || !t.plan->ok || (t.job && !t.job->finished)) return;
    if (!util::endsWith(util::toLower(path), ".zip")) path += ".claudedesk.zip";
    auto job = std::make_shared<TransferJob>();
    job->kind = TransferJob::Kind::Export;
    t.job = job;
    t.exported = path;
    t.exportedLarge = t.largeViaGit ? (int)t.plan->plan.large.size() : 0;
    const transfer::ExportPlan plan = t.plan->plan;
    const transfer::ExportOptions o = exportOptions(t);
    std::thread([job, plan, o, path] {
        claude::ProcessRunner git;
        job->ok = transfer::writeExport(plan, o, util::pathFromUtf8(path), &git, &job->progress, &job->error);
        job->finished = true;
    }).detach();
}

// Barre d'avancement + étape en cours + « Annuler ».
void drawProgress(TransferJob& job) {
    const uint64_t total = job.progress.total.load(), done = job.progress.done.load();
    const float frac = total ? std::min(1.0f, (float)((double)done / (double)total)) : 0.0f;
    ImGui::ProgressBar(total ? frac : -1.0f * (float)ImGui::GetTime(), ImVec2(ImGui::GetFontSize() * 18, 0), "");
    ImGui::SameLine();
    ImGui::Text("%d %%", (int)(frac * 100));
    std::string step = job.progress.step();
    if (!step.empty()) ImGui::TextDisabled("%s", util::truncateUtf8(step, 90).c_str());
    if (ui::chip("Annuler")) job.progress.cancel = true;
}

// Peut-on exporter avec les choix faits pour les gros fichiers ?
bool largeFilesReady(const TransferUi& t, const transfer::ExportPlan& p) {
    if (p.large.empty() || !t.largeViaGit) return true;
    if (!p.tools.lfs) return false;
    if (!p.originUrl.empty()) return true;
    if (t.remote == 1) return !util::trim(t.remoteUrl).empty();
    return !p.tools.ghAccount.empty();
}

// Carte « fichiers trop gros pour l'archive » : envoi par git proposé (dépôt créé s'il n'existe pas).
void drawLargeFilesCard(TransferUi& t, const transfer::ExportPlan& p) {
    const ui::Palette& pal = ui::palette();
    const float em = ImGui::GetFontSize();
    ImGui::Spacing();
    ImGui::TextColored(pal.warn, "%s pour l'archive · %s",
                       plural((int)p.large.size(), "fichier trop gros", "fichiers trop gros").c_str(),
                       humanBytes(p.largeBytes).c_str());
    if (ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();
        for (size_t i = 0; i < p.large.size() && i < 20; ++i)
            ImGui::Text("%s  ·  %s", p.large[i].name.substr(8).c_str(), humanBytes(p.large[i].size).c_str());
        if (p.large.size() > 20) ImGui::TextDisabled("… et %d autres", (int)p.large.size() - 20);
        ImGui::EndTooltip();
    }
    static const char* const choice[] = {"Les envoyer par git", "Les laisser de côté"};
    int c = t.largeViaGit ? 0 : 1;
    if (ui::segmented("##large", &c, choice, 2)) t.largeViaGit = c == 0;
    if (!t.largeViaGit) {
        ImGui::TextDisabled("Ils ne seront pas sur l'autre machine (liste dans le manifeste de l'archive).");
        return;
    }
    if (!p.tools.lfs) {
        ImGui::TextColored(pal.err, "Git LFS n'est pas installé : il transporte les gros fichiers (https://git-lfs.com).");
        return;
    }
    ImGui::TextDisabled("%s", p.gitRepo ? "Dépôt git existant." : "Aucun dépôt git : ClaudeDesk en crée un (git init) dans le dossier de travail.");
    if (!p.originUrl.empty()) {
        ImGui::TextDisabled("Envoyés vers le distant origin : %s", p.originUrl.c_str());
    } else {
        static const char* const remotes[] = {"Nouveau dépôt GitHub privé", "Autre adresse"};
        ui::segmented("##remote", &t.remote, remotes, 2);
        if (t.remote == 0) {
            if (t.githubName.empty()) t.githubName = transfer::githubRepoName(t.projectName);
            ImGui::SetNextItemWidth(em * 16);
            ImGui::InputText("Nom du dépôt", &t.githubName);
            if (p.tools.ghAccount.empty())
                ImGui::TextColored(pal.err, "%s", p.tools.gh ? "GitHub CLI n'est pas connecté : lancez « gh auth login »."
                                                             : "GitHub CLI (gh) est introuvable : installez-le, ou donnez une autre adresse.");
            else
                ImGui::TextDisabled("Créé sur le compte %s, privé, et ajouté comme distant origin.", p.tools.ghAccount.c_str());
        } else {
            ImGui::SetNextItemWidth(em * 24);
            ImGui::InputTextWithHint("##url", "https://… ou git@… (dépôt vide de préférence)", &t.remoteUrl);
        }
    }
    ImGui::TextDisabled("Ils partent par Git LFS sur la branche %s : vos branches, votre index et vos fichiers ne "
                        "changent pas. À l'import, ils sont récupérés automatiquement.",
                        transfer::kTransferBranch);
    const bool github = !p.originUrl.empty() ? p.originUrl.find("github.com") != std::string::npos : t.remote == 0;
    if (github)
        for (const auto& f : p.large)
            if (f.size > 2ull * 1024 * 1024 * 1024) {
                ImGui::TextColored(pal.warn, "GitHub refuse les fichiers Git LFS de plus de 2 Go (offres Free et Pro) : "
                                             "« %s » risque d'être refusé.", f.name.substr(8).c_str());
                break;
            }
}

std::string backupStamp() {
    std::string s = util::isoFromUnix(util::nowUnix()).substr(0, 16);
    std::replace(s.begin(), s.end(), 'T', ' ');
    std::replace(s.begin(), s.end(), ':', 'h');
    return s;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Boîtes de dialogue
// ---------------------------------------------------------------------------------------------------------------------

namespace {
struct OneFileCtx {
    std::mutex* mutex;
    std::vector<std::function<void()>>* results;
    std::function<void(const std::string&)> cb;
    SDL_DialogFileFilter filter;
    std::string name, pattern;  // gardent les chaînes du filtre en vie pendant la boîte
};
void SDLCALL oneFileCallback(void* userdata, const char* const* filelist, int) {
    auto* ctx = static_cast<OneFileCtx*>(userdata);
    if (filelist && filelist[0]) {
        std::string f = filelist[0];
        std::lock_guard lock(*ctx->mutex);
        auto cb = ctx->cb;
        ctx->results->push_back([cb, f] { cb(f); });
    }
    delete ctx;
}
}  // namespace

void App::saveFileDialog(std::function<void(const std::string&)> cb, const std::string& defaultPath,
                         const char* filterName, const char* filterPattern) {
    auto* ctx = new OneFileCtx{&dialogMutex_, &dialogResults_, std::move(cb), {}, filterName, filterPattern};
    ctx->filter = {ctx->name.c_str(), ctx->pattern.c_str()};
    SDL_ShowSaveFileDialog(oneFileCallback, ctx, window_, &ctx->filter, 1, defaultPath.empty() ? nullptr : defaultPath.c_str());
}

void App::openOneFileDialog(std::function<void(const std::string&)> cb, const char* filterName, const char* filterPattern) {
    auto* ctx = new OneFileCtx{&dialogMutex_, &dialogResults_, std::move(cb), {}, filterName, filterPattern};
    ctx->filter = {ctx->name.c_str(), ctx->pattern.c_str()};
    SDL_ShowOpenFileDialog(oneFileCallback, ctx, window_, &ctx->filter, 1, nullptr, false);
}

// ---------------------------------------------------------------------------------------------------------------------
// Ouverture
// ---------------------------------------------------------------------------------------------------------------------

void App::openProjectExport(ws::Folder* project, const std::string& autoPath) {
    if (!project) return;
    while (project->parent) project = project->parent;
    if (!transfer_) transfer_ = std::make_shared<TransferUi>();
    TransferUi& t = *transfer_;
    if (t.job && !t.job->finished) {
        t.focus = true;
        toast("Un transfert est déjà en cours.", true);
        return;
    }
    // Ce qui est en mémoire part sur le disque d'abord : l'archive doit contenir l'état actuel.
    saveAll();
    if (claude::Orchestrator* o = orchEngine(util::pathToUtf8(project->path))) {
        o->changed = true;
        saveOrchestrations();
    }
    t.mode = 1;
    t.focus = true;
    t.projectPath = util::pathToUtf8(project->path);
    t.projectName = project->name;
    t.cwd = project->effectiveCwd();
    t.exported.clear();
    std::error_code ec;
    if (t.cwd.empty() || !fs::is_directory(util::pathFromUtf8(t.cwd), ec)) t.work = 2;
    else if (t.work == 2) t.work = 0;
    t.gitBundle = false;
    t.autoExport = autoPath;
    // Export automatique (tests) : jamais d'envoi par git, qui créerait un vrai dépôt sur le compte de l'utilisateur.
    t.largeViaGit = autoPath.empty();
    startPlan(t);
}

void App::openProjectImport(const std::string& zip, bool autoStart) {
    if (!transfer_) transfer_ = std::make_shared<TransferUi>();
    TransferUi& t = *transfer_;
    const bool busy = t.job && !t.job->finished;
    if (!busy || t.job->kind == TransferJob::Kind::Import) openImport(ImportView::Archive);
    if (busy) {
        toast("Un transfert est déjà en cours.", true);
        return;
    }
    t.doneSummary.clear();
    t.doneNotes.clear();
    t.zip = zip;
    t.manifestOk = false;
    t.manifestError.clear();
    t.checkedCwd = "\x01";  // à relire
    if (zip.empty()) return;
    std::string err;
    if (!transfer::readManifest(util::pathFromUtf8(zip), t.manifest, &err)) {
        t.manifestError = err;
        return;
    }
    t.manifestOk = true;
    t.name = t.manifest.project;
    t.cwdDest = transfer::suggestCwd(t.manifest, util::documentsDir());
    t.importClaude = t.manifest.hasClaude;
    t.importGit = t.manifest.hasBundle;
    t.importLarge = t.manifest.largeCount > 0;
    t.conflict = 0;
    t.autoImport = autoStart;
}

// ---------------------------------------------------------------------------------------------------------------------
// Fin d'un import (thread de l'interface)
// ---------------------------------------------------------------------------------------------------------------------

void App::finishProjectImport() {
    TransferUi& t = *transfer_;
    auto job = t.job;
    std::error_code ec;
    const fs::path staging = util::pathFromUtf8(t.staging), final = util::pathFromUtf8(t.finalDir);
    if (!job->ok) {
        fs::remove_all(staging, ec);  // dossier neuf, sans jonction
        toast("Import interrompu : " + job->error +
                  (job->error == "annulé" ? std::string() : "\nLes fichiers déjà remplacés sont dans la corbeille de Projets."),
              true);
        t.doneSummary.clear();
        return;
    }
    std::string problem;
    if (t.replacing) {
        if (ws::Folder* old = workspace_.findFolderByPath(final)) {
            const std::string oldPath = util::pathToUtf8(old->path);
            if (!orchRuns_.replaceVerdict(oldPath, old->name).ok)
                problem = "l'orchestration de l'ancien projet travaille encore";
            else if (orchEngine(oldPath)) {
                // Retirée sans être enregistrée (orchClose le ferait) : le dossier est en cours de remplacement.
                orchRuns_.requestRemove(oldPath);
                if (orchProject_ == oldPath) showOrchestrator({});
            }
            if (problem.empty()) {
                for (int i = (int)open_.size() - 1; i >= 0; --i)
                    if (util::startsWith(open_[i]->folderPath, oldPath)) closeConversation(i);
                if (!workspace_.removeFolder(old)) problem = "l'ancien projet n'a pas pu aller à la corbeille (fichier ouvert ?)";
            }
        }
    }
    fs::path dest = final;
    if (!problem.empty() || fs::exists(dest, ec)) {
        // Rien n'est perdu : le projet importé prend un autre nom.
        std::string base = util::pathToUtf8(final.filename()) + " (importé)";
        dest = final.parent_path() / util::pathFromUtf8(base);
        for (int n = 2; fs::exists(dest, ec); ++n)
            dest = final.parent_path() / util::pathFromUtf8(base + " " + std::to_string(n));
    }
    fs::rename(staging, dest, ec);
    workspace_.rescan();
    dirCache_.clear();
    orchFileCache_.clear();
    if (ec) {
        toast("Projet extrait mais pas renommé (" + ec.message() + ") : " + util::pathToUtf8(staging), true);
        return;
    }
    settings_.pushRecentCwd(t.cwdDest);
    const auto& r = job->result;
    std::string s = "« " + util::pathToUtf8(dest.filename()) + " » importé : " + plural(r.conversations, "conversation", "conversations");
    if (r.created) s += ", " + plural(r.created, "fichier créé", "fichiers créés");
    if (r.replaced) s += ", " + plural(r.replaced, "fichier remplacé", "fichiers remplacés");
    if (r.sessions) s += ", " + plural(r.sessions, "session reprise", "sessions reprises");
    if (r.largeFiles) s += ", " + plural(r.largeFiles, "gros fichier récupéré depuis git", "gros fichiers récupérés depuis git");
    s += ".";
    t.doneSummary = s;
    t.doneNotes = r.notes;
    if (!problem.empty()) t.doneNotes.insert(t.doneNotes.begin(), "Importé sous un autre nom : " + problem + ".");
    if (r.idsRenewed) t.doneNotes.push_back("Copie : ses conversations ont reçu de nouveaux identifiants.");
    if (r.replaced) t.doneNotes.push_back("Les fichiers remplacés sont dans la corbeille de Projets (.corbeille).");
    if (r.kept) t.doneNotes.push_back(plural(r.kept, "session plus complète sur cette machine a été gardée",
                                             "sessions plus complètes sur cette machine ont été gardées"));
    toast(s);
}

// ---------------------------------------------------------------------------------------------------------------------
// Fenêtre
// ---------------------------------------------------------------------------------------------------------------------

void App::drawTransferWindow() {
    if (!transfer_) return;
    TransferUi& t = *transfer_;
    // Fin d'un travail, même fenêtre fermée
    if (t.job && t.job->finished && t.job->kind != TransferJob::Kind::Plan) {
        auto job = t.job;
        if (job->kind == TransferJob::Kind::Import) {
            finishProjectImport();
        } else if (job->ok) {
            std::error_code ec;
            t.exportedBytes = fs::file_size(util::pathFromUtf8(t.exported), ec);
            toast("Projet exporté : " + ui::shortPath(t.exported, 2) + " (" + humanBytes(t.exportedBytes) + ")");
        } else {
            t.exported.clear();
            toast("Export interrompu : " + job->error, true);
        }
        t.job.reset();
    }
    if (t.mode == 0) return;
    const ui::Palette& pal = ui::palette();
    const float em = ImGui::GetFontSize();
    ImGui::SetNextWindowSize(ImVec2(em * 34, 0), ImGuiCond_Appearing);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.4f),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (t.focus) ImGui::SetNextWindowFocus(), t.focus = false;
    bool open = true;
    if (!ImGui::Begin("Exporter le projet###transfert", &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::End();
        if (!open) t.mode = 0;
        return;
    }
    const bool busy = t.job && !t.job->finished;
    ImGui::PushTextWrapPos(em * 33);

    if (t.mode == 1) {
        // ----------------------------------------------------------------- Export
        ui::icon(ui::Icon::Project);
        ImGui::SameLine();
        ImGui::TextUnformatted(t.projectName.c_str());
        ImGui::TextDisabled("Pour continuer ce projet sur une autre machine : conversations, agents, état de "
                            "l'orchestrateur et fichiers de travail, dans une seule archive .zip.");
        ImGui::Spacing();
        const bool hasCwd = !t.cwd.empty();
        ImGui::BeginDisabled(busy);
        ImGui::TextUnformatted("Fichiers du dossier de travail");
        ImGui::SameLine();
        ui::helpMarker("Modifiés par les agents : les fichiers que Claude a écrits (outils Edit / Write des conversations), "
                       "les changements non commités du dépôt et .claudedesk/ (comptes rendus).\n"
                       "Tout le dossier : sauf ce que .gitignore exclut (sans dépôt : sauf build/, node_modules/, .venv/…).\n"
                       "Aucun : le projet seul, si le dossier est déjà sur l'autre machine (git pull…).");
        ImGui::BeginDisabled(!hasCwd);
        static const char* const workLabels[] = {"Modifiés par les agents", "Tout le dossier", "Aucun"};
        int work = t.work;
        if (ui::segmented("##work", &work, workLabels, 3) && work != t.work) {
            t.work = work;
            startPlan(t);
        }
        ImGui::EndDisabled();
        if (hasCwd) {
            ImGui::TextDisabled("%s", ui::shortPath(t.cwd, 3).c_str());
            ImGui::BeginDisabled(t.work == 2);
            ImGui::TextUnformatted("Gros fichiers : au-delà de");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(em * 5);
            ImGui::InputInt("##seuil", &t.thresholdMb, 0, 0);
            t.thresholdMb = std::clamp(t.thresholdMb, 1, 3500);
            if (ImGui::IsItemDeactivatedAfterEdit()) startPlan(t);
            ImGui::SameLine();
            ImGui::TextUnformatted("Mo");
            ImGui::SameLine();
            ui::helpMarker("Un fichier plus gros ne va pas dans l'archive : ClaudeDesk propose de l'envoyer par git "
                           "(et crée le dépôt s'il n'existe pas). Les plus gros passent aussi par git quand l'archive "
                           "dépasserait 3,5 Go, la limite d'un .zip.");
            ImGui::EndDisabled();
        }
        if (ui::checkboxWrapped("Historique de Claude Code, pour reprendre les conversations", &t.claudeHistory,
                                "Les sessions de Claude Code (~/.claude/projects) et la mémoire du dossier : sans elles, "
                                "les conversations s'affichent sur l'autre machine mais repartent de zéro."))
            startPlan(t);
        const bool canBundle = t.plan && t.plan->finished && t.plan->plan.gitRepo;
        ImGui::BeginDisabled(!canBundle);
        ui::checkboxWrapped("Historique git complet (git bundle)", &t.gitBundle,
                            "Toutes les branches et tous les commits du dépôt, y compris ceux de l'isolation des agents "
                            "(orch/…). À l'import : clone si le dossier de travail n'existe pas, sinon branches "
                            "rangées sous import/… sans rien fusionner.");
        ImGui::EndDisabled();
        ImGui::EndDisabled();

        // Contenu
        ImGui::Spacing();
        ImGui::Separator();
        if (!t.plan || !t.plan->finished) {
            ui::spinner((float)ImGui::GetTime(), pal.dim);
            ImGui::SameLine();
            std::string step = t.plan ? t.plan->progress.step() : std::string();
            ImGui::TextDisabled("%s", step.empty() ? "Analyse…" : util::truncateUtf8(step, 80).c_str());
        } else if (!t.plan->ok) {
            ImGui::TextColored(pal.err, "%s", t.plan->error.empty() ? "Analyse interrompue." : t.plan->error.c_str());
        } else {
            const transfer::ExportPlan& p = t.plan->plan;
            auto row = [&](const char* label, const std::string& value) {
                ImGui::TextDisabled("%s", label);
                ImGui::SameLine(em * 8);
                ImGui::TextUnformatted(value.c_str());
            };
            row("Projet", plural(p.conversations, "conversation", "conversations") + " · " +
                              plural(p.projectCount, "fichier", "fichiers") + " · " + humanBytes(p.projectBytes));
            if (p.workCount) row("Travail", plural(p.workCount, "fichier", "fichiers") + " · " + humanBytes(p.workBytes));
            if (p.agentCount) {
                row("Agents", plural(p.agentCount, "fichier", "fichiers") + " dans leurs copies de travail");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Fichiers modifiés dans <dossier>.agents/<agent> (isolation des agents), peut-être pas "
                                      "encore intégrés.");
            }
            if (p.claudeCount) {
                std::string v = plural(p.sessionsFound, "session", "sessions") + " · " + humanBytes(p.claudeBytes);
                row("Claude Code", v);
            }
            if (p.sessionsMissing) {
                ImGui::TextColored(pal.warn, "%s dans ~/.claude/projects : %s pas être reprise%s.",
                                   plural(p.sessionsMissing, "session introuvable", "sessions introuvables").c_str(),
                                   p.sessionsMissing > 1 ? "ces conversations ne pourront" : "cette conversation ne pourra",
                                   p.sessionsMissing > 1 ? "s" : "");
            }
            if (!p.outside.empty()) {
                ImGui::TextColored(pal.warn, "%s par les agents hors du dossier de travail : non exportés.",
                                   plural((int)p.outside.size(), "fichier modifié", "fichiers modifiés").c_str());
                if (ImGui::IsItemHovered()) {
                    ImGui::BeginTooltip();
                    for (size_t i = 0; i < p.outside.size() && i < 20; ++i) ImGui::TextUnformatted(p.outside[i].c_str());
                    if (p.outside.size() > 20) ImGui::TextDisabled("… et %d autres", (int)p.outside.size() - 20);
                    ImGui::EndTooltip();
                }
            }
            if (!p.skipped.empty()) {
                ImGui::TextColored(pal.warn, "%s de côté : trop gros, et hors du dossier de travail (pas de git possible).",
                                   plural((int)p.skipped.size(), "fichier laissé", "fichiers laissés").c_str());
                if (ImGui::IsItemHovered()) {
                    ImGui::BeginTooltip();
                    for (auto& s : p.skipped) ImGui::TextUnformatted(s.c_str());
                    ImGui::EndTooltip();
                }
            }
            if (!p.large.empty()) drawLargeFilesCard(t, p);
            ImGui::TextDisabled("Total : %s avant compression%s%s", humanBytes(p.totalBytes()).c_str(),
                                t.gitBundle ? ", plus l'historique git" : "",
                                !p.large.empty() && t.largeViaGit ? (", et " + humanBytes(p.largeBytes) + " par git").c_str() : "");
        }
        if (!orchRuns_.replaceVerdict(t.projectPath, {}).ok)
            ImGui::TextColored(pal.warn, "L'orchestration travaille : l'archive sera une photo de cet instant.");

        ImGui::Spacing();
        if (busy) {
            drawProgress(*t.job);
        } else {
            if (!t.exported.empty()) {
                ImGui::TextColored(pal.ok, "Exporté : %s (%s)", ui::shortPath(t.exported, 2).c_str(), humanBytes(t.exportedBytes).c_str());
                if (ui::chip("Ouvrir le dossier"))
                    util::openInShell(util::pathToUtf8(util::pathFromUtf8(t.exported).parent_path()));
                if (t.exportedLarge)
                    ImGui::TextColored(pal.ok, "%s par git (branche %s).",
                                       plural(t.exportedLarge, "gros fichier envoyé", "gros fichiers envoyés").c_str(),
                                       transfer::kTransferBranch);
                ImGui::TextDisabled("Sur l'autre machine : Fichier › Importer…, ou glissez l'archive sur ClaudeDesk.");
            }
            const bool ready = t.plan && t.plan->finished && t.plan->ok && largeFilesReady(t, t.plan->plan);
            if (ready && !t.autoExport.empty()) startExport(t, std::exchange(t.autoExport, std::string()));
            ImGui::BeginDisabled(!ready);
            if (ImGui::Button("Exporter…")) {
                const std::string def = util::pathToUtf8(util::documentsDir() /
                                                         util::pathFromUtf8(util::sanitizeFileName(t.projectName) + ".claudedesk.zip"));
                auto weak = std::weak_ptr<TransferUi>(transfer_);
                saveFileDialog(
                    [weak](const std::string& chosen) {
                        if (auto tp = weak.lock()) startExport(*tp, chosen);
                    },
                    def, "Projet ClaudeDesk", "zip");
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Fermer")) open = false;
        }
    }
    ImGui::PopTextWrapPos();
    ImGui::End();
    if (!open) {
        t.mode = 0;
        if (t.plan && !t.plan->finished) t.plan->progress.cancel = true;
    }
}

// Formulaire d'import d'une archive de projet (vue de la fenêtre « Importer »).
void App::drawProjectImportForm(bool& open) {
    if (!transfer_) transfer_ = std::make_shared<TransferUi>();
    TransferUi& t = *transfer_;
    const ui::Palette& pal = ui::palette();
    const float em = ImGui::GetFontSize();
    const bool busy = t.job && !t.job->finished;
    if (busy && t.job->kind == TransferJob::Kind::Export) {
        ImGui::TextDisabled("Un export est en cours : l'import sera possible juste après.");
        return;
    }
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled("Un projet complet : conversations, agents et fichiers. Sur l'autre ordinateur : Fichier › Exporter un projet.");
    ImGui::Spacing();
    ImGui::BeginDisabled(busy);
    if (ImGui::Button(t.zip.empty() ? "Choisir l'archive…" : "Autre archive…")) {
        openOneFileDialog([this](const std::string& f) { if (!importArchive(f)) openProjectImport(f); }, "Projet ClaudeDesk", "zip");
    }
    ImGui::EndDisabled();
    if (!t.zip.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", ui::shortPath(t.zip, 2).c_str());
    }
    if (!t.manifestError.empty()) ImGui::TextColored(pal.err, "%s", t.manifestError.c_str());
    if (t.manifestOk && !t.doneSummary.empty() && !busy) {
        // Import terminé : le bilan seul (le formulaire décrirait un état périmé)
        ImGui::Spacing();
        ImGui::TextColored(pal.ok, "%s", t.doneSummary.c_str());
        for (auto& n : t.doneNotes) ImGui::BulletText("%s", n.c_str());
        ImGui::Spacing();
        if (ImGui::Button("Fermer")) open = false;
    } else if (t.manifestOk) {
        const transfer::Manifest& m = t.manifest;
        ImGui::Spacing();
        ui::icon(ui::Icon::Project);
        ImGui::SameLine();
        ImGui::TextUnformatted(m.project.c_str());
        std::string info = plural(m.conversations, "conversation", "conversations");
        if (m.workFiles) info += " · " + plural(m.workFiles, "fichier de travail", "fichiers de travail");
        if (m.agentFiles) info += " · " + plural(m.agentFiles, "fichier d'agent", "fichiers d'agents");
        info += " · " + humanBytes(m.bytes);
        ImGui::TextDisabled("%s", info.c_str());
        int64_t when = util::unixFromIso(m.created);
        ImGui::TextDisabled("Exporté %s%s", when ? util::humanWhen(when).c_str() : m.created.c_str(),
                            m.sourceOs.empty() ? "" : (" depuis " + std::string(m.sourceOs == "windows" ? "Windows"
                                                                                : m.sourceOs == "macos" ? "macOS"
                                                                                                        : "Linux")).c_str());
        ImGui::Spacing();
        ImGui::BeginDisabled(busy);
        ImGui::SetNextItemWidth(ui::fitItemWidth(em * 20, "Nom du projet"));
        ImGui::InputText("Nom du projet", &t.name);
        const std::string cleanName = util::sanitizeFileName(util::trim(t.name));
        const fs::path finalDir = workspace_.root() / util::pathFromUtf8(cleanName);
        ws::Folder* existing = cleanName.empty() ? nullptr : workspace_.findFolderByPath(finalDir);
        bool orchBlocks = false;
        if (existing) {
            static const char* const conflictLabels[] = {"Remplacer", "Importer une copie"};
            ImGui::TextColored(pal.warn, "Ce projet existe déjà ici.");
            ImGui::SameLine();
            ui::segmented("##conflict", &t.conflict, conflictLabels, 2);
            ImGui::TextDisabled(t.conflict == 0
                                    ? "L'ancien projet part dans la corbeille de Projets une fois l'import réussi."
                                    : "Les deux projets coexistent ; la copie reçoit de nouveaux identifiants.");
            const OrchVerdict v = orchRuns_.replaceVerdict(util::pathToUtf8(existing->path), existing->name);
            orchBlocks = t.conflict == 0 && !v.ok;
            if (orchBlocks) {
                ImGui::PushStyleColor(ImGuiCol_Text, pal.err);
                ImGui::TextWrapped("%s", v.reason.c_str());
                ImGui::PopStyleColor();
            }
        }
        if (!m.sourceCwd.empty()) {
            ImGui::SetNextItemWidth(ui::fitItemWidth(em * 20, "Parcourir…  "));
            ImGui::InputText("##cwd", &t.cwdDest);
            ImGui::SameLine();
            if (ImGui::Button("Parcourir…")) openFolderDialog([this](const std::string& p) {
                if (transfer_) transfer_->cwdDest = p;
            });
            ui::sameLineIfFits(ImGui::CalcTextSize("Dossier de travail").x);
            ImGui::TextUnformatted("Dossier de travail");
            if (t.checkedCwd != t.cwdDest) {
                t.checkedCwd = t.cwdDest;
                std::error_code ec;
                const fs::path c = util::pathFromUtf8(t.cwdDest);
                t.cwdExists = !t.cwdDest.empty() && fs::is_directory(c, ec);
                t.cwdEmpty = !t.cwdExists || fs::is_empty(c, ec);
                t.cwdRepo = t.cwdExists && fs::exists(c / ".git", ec);
            }
            ImGui::TextDisabled("Sur l'autre machine : %s", ui::shortPath(m.sourceCwd, 3).c_str());
            if (t.cwdDest.empty()) ImGui::TextColored(pal.warn, "Sans dossier de travail, les fichiers de travail ne sont pas copiés.");
            else if (!t.cwdExists) ImGui::TextDisabled("Sera créé.");
            else if (!t.cwdEmpty)
                ImGui::TextDisabled("Dossier existant : un fichier différent de celui de l'archive part d'abord dans la corbeille.");
        }
        if (m.hasClaude)
            ui::checkboxWrapped("Reprendre les conversations (historique de Claude Code)", &t.importClaude,
                                "Copie les sessions dans ~/.claude/projects, sous le nouveau dossier de travail : les "
                                "conversations continuent là où elles s'étaient arrêtées. Une session plus complète "
                                "déjà présente ici est gardée.");
        if (m.largeCount) {
            ui::checkboxWrapped(("Récupérer automatiquement les " + plural(m.largeCount, "gros fichier", "gros fichiers") +
                                 " depuis git (" + humanBytes(m.largeBytes) + ")").c_str(),
                                &t.importLarge,
                                "Clone la branche claudedesk/transfert dans un dossier temporaire et place les fichiers "
                                "dans le dossier de travail (un fichier différent part d'abord dans la corbeille). Le "
                                "dépôt doit être accessible depuis cette machine (GitHub : gh auth login).");
            ImGui::TextDisabled("%s", m.largeRemote.c_str());
            if (t.importLarge && t.cwdDest.empty())
                ImGui::TextColored(pal.warn, "Choisissez un dossier de travail pour y placer les gros fichiers.");
        }
        if (m.hasBundle) {
            ui::checkboxWrapped("Historique git", &t.importGit,
                                "Dossier absent ou vide : clone du dépôt (toutes les branches, distant d'origine rétabli). "
                                "Dépôt existant : branches de l'archive sous import/…, rien n'est fusionné.");
            if (t.importGit && t.cwdExists && !t.cwdEmpty && !t.cwdRepo)
                ImGui::TextColored(pal.warn, "Le dossier existe sans dépôt git : l'historique ne sera pas appliqué.");
        }
        ImGui::EndDisabled();

        ImGui::Spacing();
        if (busy) {
            drawProgress(*t.job);
        } else {
            const bool okName = !cleanName.empty();
            ImGui::BeginDisabled(!okName || orchBlocks);
            ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
            const bool go = ImGui::Button("Importer");
            ImGui::PopStyleColor(2);
            if (go || (std::exchange(t.autoImport, false) && okName && !orchBlocks)) {
                std::error_code ec;
                const bool replacing = existing && t.conflict == 0;
                fs::path final = finalDir;
                std::string projName = cleanName;
                if (existing && !replacing) {  // copie : premier nom libre
                    for (int n = 2; fs::exists(final, ec); ++n) {
                        projName = cleanName + " (" + std::to_string(n) + ")";
                        final = workspace_.root() / util::pathFromUtf8(projName);
                    }
                }
                transfer::ImportOptions o;
                o.cwd = t.cwdDest;
                o.claudeHistory = t.importClaude;
                o.gitBundle = t.importGit;
                o.largeFromGit = t.importLarge;
                o.newIds = existing && !replacing;
                // Identifiants déjà utilisés ailleurs dans « Projets » (le projet remplacé ne compte pas)
                std::function<void(ws::Folder*)> collect = [&](ws::Folder* f) {
                    if (replacing && f == existing) return;
                    for (auto& c : f->conversations) o.existingIds.insert(c.id);
                    for (auto& ch : f->children) collect(ch.get());
                };
                for (auto& p : workspace_.projects()) collect(p.get());
                o.backupDir = workspace_.root() / ".corbeille" /
                              util::pathFromUtf8(util::sanitizeFileName("import " + backupStamp() + " " + projName));
                t.staging = util::pathToUtf8(workspace_.root() / util::pathFromUtf8(".import-" + util::newUuid().substr(0, 8)));
                t.finalDir = util::pathToUtf8(final);
                t.replacing = replacing;
                t.doneSummary.clear();
                t.doneNotes.clear();
                t.checkedCwd = "\x01";
                auto job = std::make_shared<TransferJob>();
                job->kind = TransferJob::Kind::Import;
                t.job = job;
                const fs::path zip = util::pathFromUtf8(t.zip), staging = util::pathFromUtf8(t.staging);
                std::thread([job, zip, staging, final, o] {
                    claude::ProcessRunner git;
                    job->ok = transfer::importProject(zip, staging, final, o, &git, &job->progress, job->result, &job->error);
                    job->finished = true;
                }).detach();
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Fermer")) open = false;
        }
    }
    if (!t.manifestOk && !busy) {
        ImGui::Spacing();
        if (ImGui::Button("Fermer")) open = false;
    }
    ImGui::PopTextWrapPos();
}

}  // namespace app
