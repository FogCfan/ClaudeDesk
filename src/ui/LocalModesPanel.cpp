// Modes d'économie (slow / ultra low) dans la page Orchestrateur : choix du mode, carte « Pilotage » (forfait, courbe,
// voie locale, part locale, bilan) et réglages. docs/local-modes/01-plan.md, lot 11.
#include <algorithm>
#include <array>
#include <cmath>

#include <imgui.h>
#include <imgui_stdlib.h>

#include "app/App.h"
#include "claude/LocalRuntime.h"
#include "ui/Theme.h"
#include "util/Strings.h"

namespace {

std::string pts(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.0f %%", v);
    return b;
}

std::string joinList(const std::vector<std::string>& v) {
    std::string s;
    for (auto& x : v) s += (s.empty() ? "" : ", ") + x;
    return s;
}

std::vector<std::string> splitList(const std::string& s) {
    std::vector<std::string> out;
    for (auto& p : util::split(s, ','))
        if (std::string t = util::trim(p); !t.empty()) out.push_back(t);
    return out;
}

bool reviewerCombo(const char* label, std::string& reviewer) {
    const char* ids[] = {"haiku", "sonnet", ""};
    const char* names[] = {"Haiku", "Sonnet", "Aucune relecture"};
    int cur = reviewer == "sonnet" ? 1 : reviewer.empty() ? 2 : 0;
    bool changed = false;
    if (ImGui::BeginCombo(label, names[cur])) {
        for (int i = 0; i < 3; ++i)
            if (ImGui::Selectable(names[i], cur == i)) {
                reviewer = ids[i];
                changed = true;
            }
        ImGui::EndCombo();
    }
    return changed;
}

std::string escalationText(const std::vector<claude::EscalationStep>& chain) {
    std::string s;
    for (auto& e : chain) {
        std::string step = e.isReplan() ? "redécoupage par l'orchestrateur"
                                        : (e.isLocal() ? std::string("local") : e.model) + " ×" + std::to_string(e.attempts);
        s += (s.empty() ? "" : " → ") + step;
    }
    return s;
}

}  // namespace

namespace app {

void App::drawLocalModesChoice(bool settingsLink) {
    if (!orch_) return;
    auto& lm = orch_->settings.localModes;
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::TextUnformatted("Économie de forfait");
    ImGui::PopFont();
    ImGui::SameLine();
    ui::helpMarker("Standard : tout le travail est fait par Claude (comportement habituel).\n"
                   "Slow : les petites tâches testées vont au modèle LOCAL quand c'est rentable (taux de réussite\n"
                   "mesuré, ralentissement borné) ; retour à Claude en cas d'échec. Économie modeste, plus lent.\n"
                   "Ultra low : le modèle local fait l'implémentation, Claude n'intervient qu'en escalade (vérifiée)\n"
                   "et selon une courbe de consommation du forfait. Plus économe, nettement plus lent.\n"
                   "Les deux modes exigent le serveur local (C:\\llm) et des tâches vérifiables par des tests.");
    int mode = (int)lm.mode;
    const char* labels[] = {"Standard", "Slow", "Ultra low"};
    ImGui::BeginDisabled(orch_->running());
    if (ui::segmented("##econ", &mode, labels, 3)) {
        orch_->settings.setEconomyMode((claude::EconomyMode)mode);
        orch_->changed = true;
    }
    ImGui::EndDisabled();
    if (orch_->settings.excellence()) ui::sideNote("Qualité Excellence active : choisir Slow ou Ultra low la désactive.");
    if (lm.active() && settingsLink) {
        ImGui::SameLine();
        if (ui::chip("Réglages ▸")) {
            orchSettingsTab_ = 4;
        }
    }
}

void App::drawPilotage() {
    if (!orch_) return;
    auto& o = *orch_;
    const auto& lm = o.settings.localModes;
    if (!lm.active()) {
        ImGui::TextDisabled("Mode standard : pas de voie locale ni de pilotage du forfait.");
        drawLocalModesChoice();
        return;
    }
    const int64_t nowT = util::nowUnix();
    ImGui::PushTextWrapPos(0);
    drawPilotageBody(nowT);
    ImGui::PopTextWrapPos();
}

void App::drawPilotageBody(int64_t nowT) {
    const auto& pal = ui::palette();
    auto& o = *orch_;
    const auto& lm = o.settings.localModes;
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::TextUnformatted(claude::economyModeLabel(lm.mode));
    ImGui::PopFont();
    // Serveur local
    ImGui::SameLine();
    if (localRt_) {
        claude::LocalServerState s = localRt_->server->state();
        ImVec4 c = s == claude::LocalServerState::Ready ? pal.ok : s == claude::LocalServerState::Down ? pal.err : pal.dim;
        ui::badge((std::string("serveur local : ") + claude::localServerStateLabel(s)).c_str(), c);
        if (ImGui::IsItemHovered() && !localRt_->server->message().empty())
            ImGui::SetTooltip("%s", localRt_->server->message().c_str());
    } else {
        ui::badge("serveur local : pas encore sollicité", pal.dim);
    }
    if (!localRt_ || !localRt_->server->ready()) {
        ImGui::SameLine();
        if (ui::chip("Démarrer le serveur local") && localLane()) localRt_->server->ensureUp(nowT);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Vérifie %s, puis lance le script de démarrage s'il ne répond pas :\n%s",
                              settings_.localLlm.healthUrl.c_str(), settings_.localLlm.startScript.c_str());
    }

    // --- Forfait (ultra low) ---------------------------------------------------------------------------------------
    if (lm.mode == claude::EconomyMode::UltraLow) {
        ImGui::Spacing();
        const claude::PacerDecision& d = o.lastPacer;
        if (!o.pacer.active()) {
            ImGui::TextDisabled("Le pilote démarre avec l'orchestration (point de départ de la courbe : l'usage à ce moment).");
        } else {
            float width = ImGui::GetContentRegionAvail().x;
            float used = d.usage >= 0 ? (float)(d.usage / 100.0) : 0.f;
            std::string overlay = d.usage >= 0 ? pts(d.usage) + " consommés" : std::string("mesure en attente");
            ui::usageBar(used, overlay.c_str(), ImGui::GetFontSize() * 0.6f, std::max(width * 0.6f, ImGui::GetFontSize() * 8),
                         "##pilotbar");
            // Repères : courbe (maintenant) et plafond, sur la barre.
            // Repères sur la piste seule (usageBar : piste à gauche, valeur écrite à droite).
            ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            b.x = a.x + std::max(ImGui::GetFontSize() * 1.5f,
                                 (b.x - a.x) - ImGui::CalcTextSize(overlay.c_str()).x - ImGui::GetFontSize() * 0.5f);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            auto mark = [&](double pct, ImVec4 col) {
                if (pct < 0) return;
                float x = a.x + (b.x - a.x) * (float)std::clamp(pct / 100.0, 0.0, 1.0);
                dl->AddLine(ImVec2(x, a.y - 3), ImVec2(x, b.y + 3), ImGui::GetColorU32(col), 2.0f);
            };
            mark(d.curve, pal.link);
            mark(d.ceiling, pal.err);
            ImGui::TextColored(pal.link, "│");
            ImGui::SameLine(0, 2);
            ImGui::TextDisabled("courbe %s", pts(d.curve).c_str());
            ImGui::SameLine();
            ImGui::TextColored(pal.err, "│");
            ImGui::SameLine(0, 2);
            ImGui::TextDisabled("limite %s (tâches %s)", pts(d.ceiling).c_str(), pts(d.workerCeiling).c_str());
            if (d.horizonEnd > nowT) {
                ImGui::SameLine();
                ImGui::TextDisabled("· fin de l'horizon dans %s", util::humanDuration(d.horizonEnd - nowT).c_str());
            }
            ImVec4 stc = d.state == claude::PacerState::Below ? pal.ok
                         : d.state == claude::PacerState::Prudent || d.state == claude::PacerState::Exhausted ? pal.err
                                                                                                              : pal.warn;
            ImGui::TextColored(stc, "%s", claude::pacerStateLabel(d.state));
            ImGui::SameLine();
            ImGui::TextDisabled("— %s", d.reason.c_str());
            ImGui::TextDisabled("Coût estimé d'une tentative : haiku ≈ %.1f pt, sonnet ≈ %.1f pt (appris des mesures).",
                                o.pacer.estimatedCost("haiku"), o.pacer.estimatedCost("sonnet"));
        }
    }

    // --- Part locale -----------------------------------------------------------------------------------------------
    ImGui::Spacing();
    if (localRt_ && localRt_->stats) {
        claude::RunSummary rs = claude::summarize(localRt_->stats->since(o.runStartedAt));
        if (rs.tasksSucceeded > 0) {
            ImGui::Text("%d tâche(s) typée(s) réussie(s), dont %d en local", rs.tasksSucceeded, rs.tasksSucceededLocally);
            ImGui::SameLine();
            ui::usageBar((float)rs.localShare(), pts(rs.localShare() * 100).c_str(), ImGui::GetFontSize() * 0.5f,
                         ImGui::GetFontSize() * 8, "##localshare");
        }
        if (!rs.byExecutor.empty() && ImGui::BeginTable("##exec", 5, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn("Exécutant");
            ImGui::TableSetupColumn("Tentatives");
            ImGui::TableSetupColumn("Réussies");
            ImGui::TableSetupColumn("Temps");
            ImGui::TableSetupColumn("Coût estimé");
            ImGui::TableHeadersRow();
            for (auto& [ex, r] : rs.byExecutor) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(ex.c_str());
                ImGui::TableNextColumn();
                ImGui::Text("%d", r.attempts);
                ImGui::TableNextColumn();
                ImGui::Text("%d", r.successes);
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(util::humanDuration((int64_t)r.seconds).c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(util::formatUsd(r.costUsd).c_str());
            }
            ImGui::EndTable();
        }
    }

    // --- Voie locale : tâches typées ---------------------------------------------------------------------------------
    bool any = false;
    for (auto& t : o.tasks) {
        if (t.localId.empty()) continue;
        if (!any) {
            ImGui::Spacing();
            ImGui::SeparatorText("Tâches typées");
            any = true;
        }
        std::string st;
        ImVec4 col = pal.dim;
        if (t.done) {
            st = t.failed ? "✗ échec" : "✓ réussie";
            col = t.failed ? pal.err : pal.ok;
        } else if (t.waitingQuota) {
            st = "⏸ attend le forfait";
            col = pal.warn;
        } else if (t.viaLocal && localRt_ && localRt_->lane->has(t.localId)) {
            st = (t.verifying ? "vérification de " + t.model + " : " : std::string()) + localRt_->lane->status(t.localId);
            col = pal.link;
        } else if (t.sent) {
            st = "chez " + t.agent + (t.model.empty() ? "" : " (" + t.model + ")");
        } else {
            st = "en attente";
        }
        ImGui::TextUnformatted(t.localId.c_str());
        ImGui::SameLine();
        ui::badge(t.localType.c_str(), pal.dim);
        ImGui::SameLine();
        ImGui::TextColored(col, "%s", st.c_str());
        if (ImGui::IsItemHovered() && !t.localRouting.empty())
            ImGui::SetTooltip("Répartition : %s%s%s", t.localRouting.c_str(), t.lastFailure.empty() ? "" : "\n\nDernier échec :\n",
                              util::truncateUtf8(t.lastFailure, 800).c_str());
    }
    if (!any) ImGui::TextDisabled("Aucune tâche typée pour l'instant : l'orchestrateur les émet avec @@TACHE_LOCALE.");

    if (o.state == claude::OrchState::Finished) {
        ImGui::Spacing();
        ImGui::SeparatorText("Bilan");
        ImGui::TextUnformatted(economyReportText().c_str());
    }
}

void App::drawLocalModesSettings(const std::function<bool(const char*)>& show) {
    if (!orch_) return;
    auto& o = *orch_;
    auto& lm = o.settings.localModes;
    float w = ImGui::GetFontSize() * 10;
    auto ch = [&](bool c) {
        if (c) o.changed = true;
    };
    if (show("economy")) {
        drawLocalModesChoice(false);
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("Mode, pilotage et voie locale : lisez docs/local-modes/02-utilisation.md. Le pilotage se règle à chaud "
                            "(effet à la décision suivante).");
        ImGui::PopTextWrapPos();
    }

    auto& llm = settings_.localLlm;
    if (show("llmScript") || show("llmContext") || show("llmThinking")) {
        ImGui::SeparatorText("Serveur local (tous les projets)");
        ImGui::TextDisabled("%s · %s", llm.model.c_str(), llm.baseUrl.c_str());
    }
    if (show("llmScript")) {
        ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 9);
        ImGui::InputText("Script de démarrage", &llm.startScript);
    }
    if (show("llmContext")) {
        ImGui::SetNextItemWidth(w);
        ui::sliderInt("Contexte d'une tâche", &llm.maxTaskContextTokens, 4000, 48000, "%d jetons");
    }
    if (show("llmThinking")) {
        ImGui::SetNextItemWidth(w);
        ui::sliderInt("Réflexion par requête", &llm.thinkingBudget, 0, 16000, "%d jetons", 0,
                      {"désactivée", llm.thinkingBudget == 0});
        ImGui::SameLine();
        ui::helpMarker("Sans limite, Qwen remplit son contexte de réflexion (mesuré dans le benchmark) : 8 000 jetons\n"
                       "laissent la place d'écrire le code.");
    }

    if (show("frozen") || show("hiddenTests") || show("checkWerror") || show("checkUnit") || show("checkSan"))
        ImGui::SeparatorText("Vérification (ce projet)");
    if (show("frozen")) {
        std::string frozen = joinList(lm.verification.frozenPaths);
        ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 9);
        if (ImGui::InputText("Chemins figés", &frozen)) {
            lm.verification.frozenPaths = splitList(frozen);
            o.changed = true;
        }
        ImGui::SameLine();
        ui::helpMarker("Séparés par des virgules. Aucun exécutant ne peut les modifier : leurs empreintes SHA-256 sont\n"
                       "comparées avant et après chaque tentative, toute modification est un rejet.");
    }
    if (show("hiddenTests")) {
        ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 9);
        ch(ImGui::InputText("Tests cachés", &lm.verification.hiddenTestsDir));
    }
    auto checkBox = [&](const char* label, const char* id) {
        bool on = std::find(lm.verification.checks.begin(), lm.verification.checks.end(), id) != lm.verification.checks.end();
        if (ImGui::Checkbox(label, &on)) {
            auto& c = lm.verification.checks;
            c.erase(std::remove(c.begin(), c.end(), std::string(id)), c.end());
            if (on) c.push_back(id);
            o.changed = true;
        }
    };
    bool first = true;
    for (auto [id, label, check] : {std::array{"checkWerror", "Avertissements = erreurs", "build_werror"},
                                    std::array{"checkUnit", "Tests unitaires", "unit_tests"},
                                    std::array{"checkSan", "Sanitizers si disponibles", "sanitizers_if_available"}}) {
        if (!show(id)) continue;
        if (!first) ui::sameLineIfFits(ImGui::CalcTextSize(label).x + ImGui::GetFrameHeight() * 1.5f);
        first = false;
        checkBox(label, check);
    }

    if (lm.mode == claude::EconomyMode::Slow) {
        if (show("slowRate") || show("slowdown") || show("slowAttempts") || show("slowReviewer"))
            ImGui::SeparatorText("Slow");
        if (show("slowRate")) {
            int rate = (int)std::lround(lm.slow.minLocalSuccessRate * 100);
            ImGui::SetNextItemWidth(w);
            if (ui::sliderInt("Réussite locale minimale", &rate, 30, 100, "%d %%")) {
                lm.slow.minLocalSuccessRate = rate / 100.0;
                o.changed = true;
            }
        }
        if (show("slowdown")) {
            float slow = (float)lm.slow.maxSlowdown;
            ImGui::SetNextItemWidth(w);
            if (ui::sliderFloat("Ralentissement maximal", &slow, 1.0f, 4.0f, "× %.1f")) {
                lm.slow.maxSlowdown = slow;
                o.changed = true;
            }
            ImGui::SameLine();
            ui::helpMarker("Durée locale estimée (file du GPU comprise) rapportée à la durée réelle des tâches d'agents.");
        }
        if (show("slowAttempts")) {
            ImGui::SetNextItemWidth(w);
            ch(ui::sliderInt("Tentatives locales", &lm.slow.localAttempts, 1, 4));
        }
        if (show("slowReviewer")) {
            ImGui::SetNextItemWidth(w);
            ch(reviewerCombo("Relecture##slow", lm.slow.reviewer));
        }
    }
    if (lm.mode == claude::EconomyMode::UltraLow) {
        if (show("target") || show("horizon") || show("margin") || show("reserve") || show("weeklyGuard") || show("ultraReviewer"))
            ImGui::SeparatorText("Ultra low — pilotage du forfait");
        auto& p = lm.ultraLow.pacing;
        if (show("target")) {
            int target = (int)std::lround(p.targetUsagePct);
            ImGui::SetNextItemWidth(w);
            if (ui::sliderInt("Usage visé", &target, 20, 100, "%d %% de la limite de 5 h")) {
                p.targetUsagePct = target;
                o.changed = true;
            }
        }
        if (show("horizon")) {
            const char* horizons[] = {"until_session_reset", "1h", "2h", "3h", "4h"};
            const char* hnames[] = {"jusqu'à la réinitialisation", "1 h", "2 h", "3 h", "4 h"};
            int hc = 0;
            for (int i = 0; i < 5; ++i)
                if (p.horizon == horizons[i]) hc = i;
            ImGui::SetNextItemWidth(w);
            if (ImGui::BeginCombo("Horizon", hnames[hc])) {
                for (int i = 0; i < 5; ++i)
                    if (ImGui::Selectable(hnames[i], hc == i)) {
                        p.horizon = horizons[i];
                        o.changed = true;
                    }
                ImGui::EndCombo();
            }
        }
        float margin = (float)p.safetyMarginPct, reserve = (float)p.orchestratorReservePct;
        ImGui::SetNextItemWidth(w);
        if (show("margin") && ui::sliderFloat("Marge de sécurité", &margin, 0, 10, "%.0f points")) {
            p.safetyMarginPct = margin;
            o.changed = true;
        }
        ImGui::SetNextItemWidth(w);
        if (show("reserve") && ui::sliderFloat("Réserve de l'orchestrateur", &reserve, 0, 20, "%.0f points")) {
            p.orchestratorReservePct = reserve;
            o.changed = true;
        }
        if (show("weeklyGuard")) {
            int guard = p.weeklyLimitGuardPct < 0 ? 0 : (int)std::lround(p.weeklyLimitGuardPct);
            ImGui::SetNextItemWidth(w);
            if (ui::sliderInt("Garde hebdomadaire", &guard, 0, 100, "%d %%", 0, {"aucune", guard == 0})) {
                p.weeklyLimitGuardPct = guard == 0 ? -1 : guard;
                o.changed = true;
            }
        }
        if (show("ultraReviewer")) {
            ImGui::SetNextItemWidth(w);
            ch(reviewerCombo("Relecture##ultra", lm.ultraLow.reviewer));
            ImGui::TextDisabled("Escalade : %s", escalationText(lm.ultraLow.escalation).c_str());
            ImGui::SameLine();
            ui::helpMarker("Chaque tentative Claude est vérifiée comme les tentatives locales (tests figés et cachés).\n"
                           "Claude n'est sollicité que si le pilote l'autorise (sous la courbe) ; sinon la tâche tente\n"
                           "encore en local, puis attend la réinitialisation de la limite de 5 h.");
        }
    }

    if (!show("*")) return;  // pendant une recherche : réglages seuls
    ImGui::SeparatorText("Statistiques");
    if (!localRt_) {
        ImGui::TextDisabled("Chargées au premier usage de la voie locale (journal + calibration par le benchmark).");
        return;
    }
    ImGui::TextDisabled("%d mesures du benchmark (%s) · %zu tentatives au journal · outils : %s",
                        localRt_->calibrated, llm.benchResults.c_str(), localRt_->stats->records().size(),
                        localRt_->toolsDir.empty() ? "cmake/ninja introuvables" : localRt_->toolsDir.c_str());
    if (ImGui::BeginTable("##rates", 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Type");
        ImGui::TableSetupColumn("Réussite locale");
        ImGui::TableSetupColumn("Durée typique");
        ImGui::TableHeadersRow();
        for (auto& type : claude::localTaskTypes()) {
            if (type == "write_tests") continue;
            double r = localRt_->stats->successRate("local", type);
            double s = localRt_->stats->typicalSeconds("local", type);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(type.c_str());
            ImGui::TableNextColumn();
            if (r < 0) ImGui::TextDisabled("inconnue");
            else ImGui::Text("%s (%d mesures)", pts(r * 100).c_str(), localRt_->stats->samples("local", type));
            ImGui::TableNextColumn();
            if (s < 0) ImGui::TextDisabled("—");
            else ImGui::TextUnformatted(util::humanDuration((int64_t)s).c_str());
        }
        ImGui::EndTable();
    }
}

}  // namespace app
