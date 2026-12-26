// Carte « Publier sur GitHub ? » : une seule fonction de dessin, pour la page Orchestrateur, le volet « Voir » de la
// ligne « À vous » et le tableau de bord. L'envoi passe par orchPublish, qui revérifie ce qui était affiché.
#include <algorithm>
#include <cfloat>
#include <cstdlib>
#include <filesystem>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include "app/ClickProbe.h"
#include "app/App.h"
#include "ui/Anim.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace app {

namespace {

constexpr const char* kLoginCommand = "gh auth login";
constexpr const char* kInstallUrl = "https://cli.github.com";
constexpr size_t kShownTitles = 5;

bool ghInstalled() {
    std::error_code ec;
#ifdef _WIN32
    constexpr char sep = ';';
    const char* exe = "gh.exe";
    if (std::filesystem::exists("C:/Program Files/GitHub CLI/gh.exe", ec)) return true;
#else
    constexpr char sep = ':';
    const char* exe = "gh";
#endif
#ifdef _WIN32
    const wchar_t* wide = _wgetenv(L"PATH");  // getenv rendrait la page de code locale, pas l'UTF-8
    const std::string utf8 = wide ? util::narrow(wide) : std::string();
    const char* path = wide ? utf8.c_str() : nullptr;
#else
    const char* path = std::getenv("PATH");
#endif
    if (path)
        for (const auto& dir : util::split(path, sep))
            if (!dir.empty() && std::filesystem::is_regular_file(util::pathFromUtf8(dir) / exe, ec)) return true;
    return false;
}

void wrapped(const std::string& text, const ImVec4* color = nullptr) {
    ImGui::PushStyleColor(ImGuiCol_Text, color ? *color : ImGui::GetStyleColorVec4(ImGuiCol_Text));
    ImGui::PushTextWrapPos(0.0f);
    ui::plainText(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    app::probe::name(text.c_str());  // essais de vrais clics : « voir » ce texte
}

const char* choiceLabel(PublishChoice c, const claude::PublishRequest& p) {
    switch (c) {
        case PublishChoice::Publish: return "Publier";
        case PublishChoice::PublishAnyway: return "Publier quand même";
        case PublishChoice::Later: return "Pas maintenant";
        case PublishChoice::Retry: return p.state == claude::PublishState::Failed ? "Réessayer" : "Vérifier de nouveau";
        case PublishChoice::CopyLogin: return "Copier la commande";
        case PublishChoice::CopyInstall: return "Copier l'adresse";
        case PublishChoice::Close: return "Fermer";
    }
    return "";
}

}  // namespace

bool App::publishListedFor(const std::string& id, const claude::Orchestrator& e) {
    const claude::PublishRequest& p = e.publishRequest();
    const auto it = publishUi_.find(id);
    bool followed = it != publishUi_.end() && it->second.followed && it->second.closedAt != p.at;
    // Des tests en ligne en échec se montrent même si la carte a été fermée après l'envoi.
    if (p.ci.state == claude::CiState::Failure && p.ci.sha == p.sha && p.at >= util::nowUnix() - (int64_t)now_ - 1)
        followed = it == publishUi_.end() || it->second.closedAt != p.at;
    return publishListed(p, e.settings.publish != claude::kPublishNever, followed);
}

void App::drawRunPublish(const std::string& id) {
    using S = claude::PublishState;
    const claude::Orchestrator* e = orchEngine(id);
    if (!e) return;
    const claude::PublishRequest p = e->publishRequest();  // copie : un clic la change
    PublishCardState& ui = publishUi_[id];
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();

    if (p.state == S::None) return;
    if (p.state == S::Refused) {
        if (now_ < ui.refusedUntil) {
            ui::anim::markBusy();
            wrapped("Pas publié : rien n'a été envoyé.", &pal.dim);
        }
        return;
    }
    if (p.state == S::Published) {
        // Un résultat d'une session précédente ne revient pas ; fermé, il disparaît.
        if (ui.closedAt == p.at || (!ui.followed && p.at < util::nowUnix() - (int64_t)now_ - 1)) return;
    } else if (e->settings.publish == claude::kPublishNever)
        return;

    if (p.state == S::Pending) ui.gate.see(publishStamp(p), now_);
    if (p.state == S::Failed && p.failure == claude::PublishFailure::Auth && now_ - ui.ghCheckedAt > 3.0)
        ui.ghCheckedAt = now_, ui.ghFound = ghInstalled();

    using Ci = claude::CiState;
    const Ci ci = p.state == S::Published && p.ci.sha == p.sha ? p.ci.state : Ci::None;
    const ImVec4 tone = ci == Ci::Failure           ? pal.warn
                        : p.state == S::Published  ? (p.unconfirmed ? pal.warn : pal.ok)
                        : p.state == S::Failed || !p.warnings.empty() ? pal.warn
                                                                      : pal.accent;
    ImGui::PushID("publication");
    ImGui::PushID(id.c_str());
    ImGui::PushStyleColor(ImGuiCol_Border, tone);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f);
    ImGui::BeginChild("##carte", ImVec2(std::min(ImGui::GetContentRegionAvail().x, fs * 46), 0),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);

    ImGui::PushFont(fontBold, 0.0f);
    wrapped(p.state == S::Published ? (p.unconfirmed                        ? "Publication envoyée"
                                       : p.commitCount > 0 || p.createRepo ? "Publié sur GitHub"
                                                                           : "Rien à publier")
            : p.state == S::Failed  ? "La publication a échoué"
            : p.state == S::Sending ? "Publication en cours"
                                    : "Publier sur GitHub ?");
    ImGui::PopFont();
    if (orchList().size() > 1) wrapped(orchName(id), &pal.dim);
    // Le contenu défile au besoin ; les boutons restent visibles dessous.
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0),
                                        ImVec2(FLT_MAX, std::max(fs * 8, ImGui::GetMainViewport()->WorkSize.y * 0.52f)));
    ImGui::BeginChild("##contenu", ImVec2(0, 0), ImGuiChildFlags_AutoResizeY);

    if (p.state == S::Checking) {
        ui::anim::markBusy();
        wrapped("Contrôle de ce qui partirait…", &pal.dim);
    } else {
        if (p.state != S::Published && !p.sha.empty()) {
            if (p.state != S::Failed && !p.summary.empty()) wrapped(p.summary);
            if (!p.remote.empty())
                wrapped(repoLabel(p) + " · branche " + p.remoteBranch, &pal.dim);
        }
        if (p.state == S::Pending || p.state == S::Sending) {
            wrapped(publishCountText(p.commitCount) + " · version " + p.sha.substr(0, 8), &pal.dim);
            if (!p.blocked.empty()) wrapped(p.blocked, &pal.warn);
            if (!p.warnings.empty()) {
                ImGui::Spacing();
                wrapped("Un secret semble faire partie de l'envoi :", &pal.warn);
                for (size_t i = 0; i < p.warnings.size() && i < 8; ++i) {
                    const auto& w = p.warnings[i];
                    ImGui::Bullet();
                    wrapped((w.file.empty() ? std::string("tout l'envoi") : w.file) + " : " + w.kind +
                            (w.commit.empty() ? "" : " (" + w.commit + ")"));
                }
                if (p.warnings.size() > 8) wrapped("… et " + std::to_string(p.warnings.size() - 8) + " de plus.", &pal.dim);
            }
            ImGui::Spacing();
            const size_t n = p.commits.size();
            for (size_t i = 0; i < std::min(n, kShownTitles); ++i) {
                ImGui::Bullet();
                wrapped(p.commits[i]);
            }
            if (n > kShownTitles) {
                const size_t more = (size_t)std::max<int>(p.commitCount, (int)n) - kShownTitles;
                const std::string label = std::to_string(more) + (more > 1 ? " autres" : " autre") + "###autres";
                if (ImGui::TreeNode(label.c_str())) {
                    for (size_t i = kShownTitles; i < n; ++i) {
                        ImGui::Bullet();
                        wrapped(p.commits[i]);
                    }
                    if ((size_t)p.commitCount > n)
                        wrapped("Et " + std::to_string((size_t)p.commitCount - n) + " plus anciennes.", &pal.dim);
                    ImGui::TreePop();
                }
            }
            ImGui::Spacing();
            const std::string check = p.verification.empty() || util::startsWith(p.verification, "non vérifiée")
                                          ? std::string()
                                          : " : " + p.verification;
            // « vérifiée après fusion » se suffit : « ✓ Vérifiée après fusion ».
            if (p.verified)
                wrapped(util::startsWith(p.verification, "vérifiée") ? "✓ V" + p.verification.substr(1) : "✓ Vérifié" + check,
                        &pal.ok);
            else wrapped("⚠ Non vérifié" + check, &pal.warn);
            if (const std::string left = publishPendingText(p.uncommittedCount); !left.empty()) {
                wrapped(left, &pal.dim);
                if (ImGui::IsItemHovered()) {
                    std::string files;
                    for (auto& f : p.uncommitted) files += (files.empty() ? "" : "\n") + f;
                    ImGui::SetTooltip("%s", files.c_str());
                }
            }
        }
        if (p.state == S::Sending) {
            ui::anim::markBusy();
            wrapped("Envoi en cours…", &pal.dim);
        } else if (p.state == S::Published) {
            wrapped(p.commitCount > 0 || p.createRepo
                        ? repoLabel(p) + " · branche " + p.remoteBranch + " · " + publishCountText(p.commitCount)
                        : p.message,
                    &pal.dim);
            if (p.unconfirmed) wrapped(p.message, &pal.warn);
            if (ci != Ci::None) {
                if (ci == Ci::Watching) ui::anim::markBusy();
                const char* label = ci == Ci::Watching      ? "Tests en ligne en cours…"
                                    : ci == Ci::Success     ? "✓ Tests en ligne réussis"
                                    : ci == Ci::Failure     ? "⚠ Tests en ligne en échec"
                                    : ci == Ci::NoRuns      ? "Pas de tests en ligne"
                                    : ci == Ci::Unavailable ? "Tests en ligne non suivis"
                                                            : "Tests en ligne sans résultat";
                wrapped(label, ci == Ci::Success ? &pal.ok : ci == Ci::Failure ? &pal.warn : &pal.dim);
                const std::string tip = ci == Ci::Failure       ? p.ci.detail
                                        : ci == Ci::Watching    ? "Relevés toutes les minutes, pendant une heure au plus."
                                        : ci == Ci::Unavailable ? (p.ci.detail.empty() ? std::string("La publication est faite.")
                                                                         : p.ci.detail + ". La publication est faite.")
                                        : ci == Ci::Timeout     ? "Suivi arrêté après une heure : voyez la page du dépôt."
                                                                : "";
                if (!tip.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip.c_str());
            }
            if (const std::string web = repoWebUrl(p.remoteUrl); !web.empty())
                ImGui::TextLinkOpenURL("Voir le dépôt", web.c_str());
        } else if (p.state == S::Failed) {
            wrapped(p.message);
            using F = claude::PublishFailure;
            if (p.failure == F::Auth) {
                if (ui.ghFound) {
                    wrapped("Dans un terminal, lancez cette commande, suivez les questions, puis réessayez :", &pal.dim);
                    wrapped(kLoginCommand);
                } else {
                    wrapped("L'outil de connexion de GitHub (gh) n'est pas installé. Installez-le depuis :", &pal.dim);
                    wrapped(kInstallUrl);
                }
            } else if (p.failure == F::NoRemote)
                wrapped("Dans le dossier du projet : git remote add origin <adresse du dépôt>, puis réessayez.", &pal.dim);
            else if (p.failure == F::RemoteAhead)
                wrapped("Dans le dossier du projet : git pull --rebase, puis réessayez.", &pal.dim);
            if (!p.detail.empty() && ImGui::TreeNode("Détails")) {
                wrapped(p.detail, &pal.dim);
                ImGui::TreePop();
            }
        }
    }

    ImGui::EndChild();

    // --- Boutons ---
    const std::vector<PublishChoice> choices = publishChoices(p, ui.ghFound);
    if (!choices.empty()) {
        ImGui::Spacing();
        const bool confirm = p.state == S::Pending && ui.gate.confirm;
        if (p.state == S::Pending && ui.gate.changed)
            wrapped("La demande a changé : relisez-la avant de publier.", &pal.warn);
        if (confirm) wrapped("Ce contenu sera visible dans le dépôt en ligne. Publier malgré tout ?", &pal.warn);
        const bool inert = p.state == S::Pending && ui.gate.inert(now_);
        if (inert) ui::anim::markBusy();
        ImGui::BeginDisabled(inert);
        bool first = true;
        for (const PublishChoice c : choices) {
            const char* label = confirm && c == PublishChoice::PublishAnyway ? "Oui, publier"
                                : confirm && c == PublishChoice::Later       ? "Annuler"
                                                                             : choiceLabel(c, p);
            if (!first) ui::sameLineIfFits(ui::buttonWidth(label));
            // « Publier quand même » n'est jamais orange.
            const bool accent = first && c != PublishChoice::PublishAnyway && c != PublishChoice::Close;
            if (accent) ui::pushAccentButton();
            const bool clicked = ImGui::Button(label);
            if (accent) ui::popAccentButton();
            first = false;
            if (!clicked) continue;
            if (confirm && c == PublishChoice::Later)
                ui.gate.confirm = false;
            else if (c == PublishChoice::PublishAnyway && !confirm)
                ui.gate.askConfirm(now_);
            else if (c == PublishChoice::CopyLogin || c == PublishChoice::CopyInstall) {
                ImGui::SetClipboardText(c == PublishChoice::CopyLogin ? kLoginCommand : kInstallUrl);
                toast("Copié.");
            } else if (c == PublishChoice::Close)
                ui.closedAt = p.at, ui.followed = false;
            else if (orchPublish(id, c, ui.gate.stamp)) {
                ui.gate.confirm = ui.gate.changed = false;
                ui.followed = c != PublishChoice::Later;
                ui.closedAt = 0;
                if (c == PublishChoice::Later) ui.refusedUntil = now_ + 6;
            }
        }
        ImGui::EndDisabled();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::PopID();
    ImGui::PopID();
}

// --panel publier:<cas> : demandes inventées (demande, secret, nonverifie, connexion, publie, ci, nonconfirme, tableau, a-vous, attente) pour les
// captures. Rien n'est envoyé. Seulement sur une instance de capture, avec des données et un espace de travail à part.
void App::demoPublish(const std::string& cas) {
    if (optScreenshot_.empty() || optDataDir_.empty() || optWorkspace_.empty()) return;
    using json = nlohmann::json;
    const int count = cas == "tableau" || cas == "a-vous" ? 2 : 1;
    const char* names[] = {"Boutique en ligne", "Station météo"};
    std::string shown;
    for (int i = 0; i < count; ++i) {
        const auto cwd = workspace_.root().parent_path() / "depots" / std::to_string(i);
        std::error_code ec;
        std::filesystem::create_directories(cwd, ec);
        ws::Folder* project = workspace_.createProject(names[i], util::pathToUtf8(cwd));
        if (!project || !workspace_.createFolder(project, "Développement")) return;
        showOrchestrator({});
        if (!loadOrchestrator(project)) return;
        claude::OrchRun& run = *shownRun();
        run.engaged = true;
        const bool secret = cas == "secret", failed = cas == "connexion" || cas == "tableau-echec", ci = cas == "ci",
                   unread = cas == "nonconfirme", done = cas == "publie" || ci || unread;
        json request = {
            {"state", (int)(failed ? claude::PublishState::Failed : done ? claude::PublishState::Published
                                                                         : claude::PublishState::Pending)},
            {"summary", i ? "Relevé des trois capteurs, avec leur page." : "La page de paiement et ses tests sont prêts."},
            {"sha", i ? "77d0c1a9e2f4" : "3f9a2c7b51de"},
            {"branch", "main"},
            {"remoteBranch", "main"},
            {"remote", "origin"},
            {"remoteUrl", i ? "git@github.com:exemple/station-meteo.git" : "https://github.com/exemple/boutique.git"},
            {"commitCount", i ? 1 : 8},
            {"commits", i ? json::array({"Lit les trois capteurs"})
                          : json::array({"Ajoute la page de paiement", "Valide la carte avant l'envoi",
                                         "Affiche les erreurs en clair", "Teste le paiement refusé",
                                         "Corrige le total avec remise", "Met à jour le mode d'emploi",
                                         "Range les images", "Prépare la page"})},
            {"verified", cas != "nonverifie" && !i},
            {"verification", cas != "nonverifie" && !i ? "vérifiée après fusion" : "aucune vérification configurée"},
            {"uncommittedCount", cas == "nonverifie" ? 2 : 0},
            {"uncommitted", cas == "nonverifie" ? json::array({"brouillon.txt", "essai.log"}) : json::array()},
            {"warnings", secret ? json::array({{{"file", "config/.env"}, {"commit", "3f9a2c7b"}, {"kind", "fichier .env"}},
                                               {{"file", "src/paiement.js"}, {"commit", "91bc04aa"}, {"kind", "clé d'API"}}})
                                : json::array()},
            {"failure", (int)(failed ? claude::PublishFailure::Auth : claude::PublishFailure::None)},
            {"unconfirmed", unread},
            {"message", unread ? "Envoyée, non confirmée : la version en ligne sera relue dans un moment."
                        : failed ? claude::publishFailureText(claude::PublishFailure::Auth) : ""},
            {"detail", failed ? "fatal: could not read Username for 'https://github.com'" : ""},
            {"at", util::nowUnix()}};
        if (ci)
            request["ci"] = {{"state", (int)claude::CiState::Failure}, {"sha", request["sha"]}, {"repo", "exemple/boutique"},
                             {"detail", "- Windows : https://github.com/exemple/boutique/actions/runs/1842"}};
        json saved = run.engine.toJson();
        saved["publishRequest"] = request;
        saved["state"] = "finished";
        saved["finalSummary"] = "Objectif atteint : la page est prête.";
        saved["cycle"] = 3;
        saved["publishHold"] = cas == "attente";
        run.engine.fromJson(saved);
        // Équipe au repos, accord attendu : posé après le chargement, qui mettrait en pause un travail en cours.
        if (cas == "attente") run.engine.state = claude::OrchState::Working;
        if (i == 0) shown = run.project;
    }
    showOrchestrator(shown);
    page_ = cas == "tableau" || cas == "tableau-echec" ? 1 : cas == "a-vous" ? 0 : 2;
    orchListFrame_ = 0;  // la synthèse de cette image date d'avant ces projets
    if (cas == "a-vous")
        if (const auto all = barRequests(); !all.empty()) barKey_ = barDrawer_ = all.front().key;
}

}  // namespace app
