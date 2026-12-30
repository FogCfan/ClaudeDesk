// La ligne « À vous » : sous la barre de menus, à hauteur fixe, ce qui attend une réponse ; volet « Voir » à droite.
// Elle ne change jamais seule de demande, et répond toujours par identifiant (jamais par position).
#include <algorithm>
#include <cmath>
#include <cstdio>

#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

#include "util/Shortcuts.h"
#include "app/App.h"
#include "claude/Transcript.h"
#include "ui/Anim.h"
#include "ui/Dictation.h"
#include "ui/Markdown.h"
#include "ui/Theme.h"
#include "util/Strings.h"

namespace app {

using json = nlohmann::json;

namespace {

constexpr double kLockSeconds = 0.6;  // boutons inactifs juste après un changement de demande
constexpr size_t kShortOption = 28;   // au-delà, la réponse ne se donne pas sur la ligne

std::string jstr(const json& j, const char* k) {
    return j.is_object() && j.contains(k) && j[k].is_string() ? j[k].get<std::string>() : std::string();
}

float radioWidth(const std::string& label) {
    return ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(label.c_str()).x;
}

}  // namespace

// La liste commune, moins ce qui est déjà affiché : conversation à l'écran, demandes de la page Orchestrateur.
std::vector<DashRequest> App::barRequests() {
    std::vector<DashRequest> all = dashRequests();
    std::vector<std::string> inView;
    bool chefInView = false;
    if (page_ == 0) {
        if (const OpenConversation* oc = active(); oc && !oc->hiddenTab && !isOrchBrain(oc->session->localId))
            inView.push_back(oc->session->localId);
    } else if (page_ == 2) {
        for (auto& [oc, who] : orchestrationConversations()) inView.push_back(oc->session->localId);
        chefInView = true;
    }
    std::erase_if(all, [&](const DashRequest& r) {
        // Questions et publications : la page Orchestrateur montre celles de son projet.
        return r.convId.empty() ? chefInView && r.orch == orchProject_ : std::find(inView.begin(), inView.end(), r.convId) != inView.end();
    });
    return all;
}

void App::drawRequestBar() {
    if (page_ == 1) {  // le tableau de bord montre déjà les demandes
        barKey_.clear();
        return;
    }
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    const ImGuiStyle& st = ImGui::GetStyle();
    const float height = std::round(ImGui::GetFrameHeight() + fs * 0.6f), pad = std::round(fs * 0.6f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::GetStyleColorVec4(ImGuiCol_MenuBarBg));
    const bool open = ImGui::BeginViewportSideBar("##avous", ImGui::GetMainViewport(), ImGuiDir_Up, height,
                                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (!open) {
        ImGui::End();
        return;
    }
    barHit_[0] = barHit_[1] = ImVec4(0, 0, 0, 0);
    const ImVec2 p0 = ImGui::GetWindowPos();
    const float right = p0.x + ImGui::GetWindowWidth() - pad, textX = p0.x + pad;
    const float y = p0.y + std::round((height - ImGui::GetFrameHeight()) * 0.5f);
    ImGui::GetWindowDrawList()->AddLine(ImVec2(p0.x, p0.y + height - 1), ImVec2(right + pad, p0.y + height - 1),
                                        ImGui::GetColorU32(ImGuiCol_Border));

    // --- La demande affichée : la même tant qu'elle existe ---
    const std::vector<DashRequest> all = barRequests();
    auto it = std::find_if(all.begin(), all.end(), [&](const DashRequest& r) { return r.key == barKey_; });
    if (it == all.end()) it = all.begin();
    const std::string key = all.empty() ? std::string() : it->key;
    if (key != barKey_) barKey_ = key, barSince_ = now_, barChoice_ = -1;

    OpenConversation* oc = nullptr;  // nul : question du chef de projet
    claude::PermissionRequest req;   // copie : répondre la retire
    if (!all.empty() && !it->convId.empty())
        if (const int i = indexOfConversation(it->convId); i >= 0) {
            oc = open_[i].get();
            for (auto& p : oc->session->permissions)
                if (p.requestId == it->requestId) req = p;
        }

    if (all.empty()) {
        ImGui::SetCursorScreenPos(ImVec2(textX, y));
        ImGui::AlignTextToFramePadding();
        const char* text = dashRequests().empty() ? "Rien ne vous attend." : "La demande est affichée ci-dessous.";
        ImGui::TextDisabled("%s", ui::fitText(text, right - textX).c_str());
        ImGui::End();
        return;
    }

    const DashRequest& r = *it;
    const bool locked = now_ - barSince_ < kLockSeconds;
    if (locked) ui::anim::markBusy();
    const bool narrowBar = ImGui::GetWindowWidth() < fs * 45;

    // Ce qui est demandé, et les choix qui tiennent sur la ligne.
    std::string what;
    std::vector<std::string> options;
    bool permission = false, plan = false;
    const char* risk = nullptr;
    if (r.publish) {
        what = r.what;  // la version envoyée se lit sur la carte : pas d'accord depuis la ligne
    } else if (r.access) {
        what = r.what;  // chemin, raison et avertissement se lisent sur la carte : pas d'accord depuis la ligne
    } else if (const claude::Orchestrator* e = oc ? nullptr : orchEngine(r.orch); !oc && e) {
        const auto& qs = e->questions;
        what = qs.empty() ? util::firstLine(e->humanQuestion, 400)
                          : (qs[0].title.empty() ? util::firstLine(qs[0].text, 400) : qs[0].title);
        if (qs.size() == 1) options = qs[0].options;
        if (qs.size() > 1) what = std::to_string(qs.size()) + " questions : " + what;
    } else if (oc && req.isQuestion) {
        const json qs = req.input.value("questions", json::array());
        if (!qs.empty()) what = jstr(qs[0], "question");
        if (qs.size() == 1 && !qs[0].value("multiSelect", false))
            for (auto& o : qs[0].value("options", json::array())) options.push_back(jstr(o, "label"));
        if (qs.size() > 1) what = std::to_string(qs.size()) + " questions : " + what;
    } else if (oc) {
        plan = req.toolName == "ExitPlanMode";
        permission = !plan;
        if (req.toolName == "Bash" || req.toolName == "PowerShell") risk = commandRisk(jstr(req.input, "command"));
        std::string sum;
        for (const char* k : {"description", "command", "file_path", "path", "url"})
            if (!(sum = jstr(req.input, k)).empty()) break;
        what = plan   ? std::string("propose un plan à valider")
               : risk ? "veut " + std::string(risk) + " : " + sum
                      : "veut " + claude::toolAction(req.toolName) + " : " + sum;
    }
    what = util::firstLine(what, 400);
    const std::string line = r.who + (permission || plan ? " " : " : ") + what;

    const bool shortOptions = !options.empty() && options.size() <= 3 &&
                              std::all_of(options.begin(), options.end(),
                                          [](const std::string& o) { return o.size() <= kShortOption; });

    const std::string more = all.size() > 1 ? "+" + std::to_string(all.size() - 1) + (all.size() > 2 ? " autres" : " autre")
                                            : std::string();
    const float gap = st.ItemSpacing.x;
    const float moreW = more.empty() ? 0 : ui::buttonWidth(more.c_str()) + gap;
    const float markW = ImGui::CalcTextSize("!").x + gap * 1.5f;
    const float room = right - textX - markW - moreW;
    float controlsW = 0;
    bool inlineChoices = false, inlinePermission = false;
    if (!narrowBar && permission) {
        controlsW = ui::buttonWidth("Refuser") + ui::buttonWidth("Autoriser") + ui::buttonWidth("Détails") + gap * 3;
        inlinePermission = room - controlsW > fs * 12;
    } else if (!narrowBar && shortOptions) {
        controlsW = ui::buttonWidth("Répondre") + ui::buttonWidth("Voir") + gap * 2;
        for (auto& o : options) controlsW += radioWidth(o) + gap;
        inlineChoices = room - controlsW > fs * 12;
    }
    if (!inlineChoices && !inlinePermission) controlsW = ui::buttonWidth("Voir") + gap;

    ImGui::SetCursorScreenPos(ImVec2(textX, y));
    ImGui::AlignTextToFramePadding();
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::TextColored(r.question ? pal.link : pal.warn, "%s", r.question ? "?" : "!");
    ImGui::PopFont();
    const std::string shown = ui::fitText(line, room - controlsW);
    ImGui::SameLine(0, gap * 1.5f);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(shown.c_str());
    if (ImGui::IsItemHovered() && shown != line) ImGui::SetTooltip("%s", line.c_str());

    ImGui::SetCursorScreenPos(ImVec2(right - moreW - controlsW + gap, y));
    ImGui::BeginDisabled(locked);
    auto next = [&] { ImGui::SameLine(0, gap); };
    auto mainButton = [&](const char* label, bool orange) {
        if (orange) ui::pushAccentButton();
        const bool clicked = ImGui::Button(label);
        if (orange) ui::popAccentButton();
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        barHit_[0] = ImVec4(a.x, a.y, b.x, b.y);
        return clicked;
    };
    auto see = [&](const char* label) {
        if (ImGui::Button(label)) barDrawer_ = barDrawer_ == key ? std::string() : key;
    };
    if (inlinePermission) {
        const bool deny = ImGui::Button("Refuser");
        next();
        const bool allow = mainButton("Autoriser", !risk);
        next();
        see("Détails");
        if (allow || deny) answerRequest(*oc, req.requestId, allow);
    } else if (inlineChoices) {
        for (size_t i = 0; i < options.size(); ++i) {
            if (ImGui::RadioButton((options[i] + "##opt" + std::to_string(i)).c_str(), barChoice_ == (int)i))
                barChoice_ = (int)i;
            if (i == 0) {
                const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
                barHit_[1] = ImVec4(a.x, a.y, b.x, b.y);
            }
            next();
        }
        const bool valid = barChoice_ >= 0 && barChoice_ < (int)options.size();
        ImGui::BeginDisabled(!valid);
        const bool send = mainButton("Répondre", true);
        ImGui::EndDisabled();
        next();
        see("Voir");
        if (send && valid) answerFromBar(r, options[barChoice_]);
    } else {
        see("Voir");
    }
    if (moreW > 0) {
        next();
        if (ImGui::Button(more.c_str()))
            barKey_ = all[(size_t)(it - all.begin() + 1) % all.size()].key, barSince_ = now_, barChoice_ = -1;
    }
    ImGui::EndDisabled();
    ImGui::End();
}

// Réponse à une question à choix unique donnée sur la ligne : visée par identifiant ou numéro de question.
void App::answerFromBar(const DashRequest& r, const std::string& choice) {
    if (!r.convId.empty()) {
        const int i = indexOfConversation(r.convId);
        if (i < 0) return;
        OpenConversation& oc = *open_[i];
        for (auto& p : oc.session->permissions) {
            if (p.requestId != r.requestId) continue;
            const claude::PermissionRequest req = p;  // copie : répondre la retire
            const json qs = req.input.value("questions", json::array());
            if (qs.empty()) return;
            const std::string question = jstr(qs[0], "question");
            oc.answers[question] = choice;
            oc.otherAnswers[question].clear();
            sendQuestionAnswers(oc, req);
            return;
        }
        return;
    }
    const claude::Orchestrator* e = orchEngine(r.orch);
    if (!e) return;
    std::string title;
    if (!e->questions.empty())
        title = e->questions[0].title.empty() ? util::firstLine(e->questions[0].text, 140) : e->questions[0].title;
    // Refusée (question remplacée, chef occupé) : la raison est dite, le choix reste coché.
    const OrchVerdict v = orchAnswer(r.orch, r.questionSeq, (title.empty() ? "" : "**" + title + "**\n") + choice);
    if (!v.ok) toast(v.reason, true);
}

// La question d'un chef de projet et son formulaire, pour l'orchestration `id`, affichée ou non. La saisie est
// gardée par orchestration ; la réponse part avec le numéro de la question montrée.
void App::drawRunQuestion(const std::string& id) {
    const auto& pal = ui::palette();
    const claude::Orchestrator* e = orchEngine(id);
    claude::OrchForm* form = orchForm(id);
    if (!e || !form || e->state != claude::OrchState::WaitingHuman) return;
    std::vector<claude::HumanQuestion> qs = e->questions;
    if (qs.empty()) {
        claude::HumanQuestion q;
        q.title = q.text = e->humanQuestion;
        qs.push_back(q);
    }
    form->sync(e->questionSeq, qs);
    const int seq = form->seq;
    const int64_t until = e->openQuestionsUntil();  // questions du départ, avant un objectif ouvert
    auto send = [&](const std::string& answer) {
        const OrchVerdict v = orchAnswer(id, seq, answer);
        if (v.ok) askError_.erase(id);
        else askError_[id] = v.reason;
    };
    float pulse = settings_.animations ? 0.6f + 0.4f * (float)std::sin(now_ * 3.0) : 1.0f;
    if (settings_.animations) ui::anim::markBusy();
    ImGui::PushID(id.c_str());
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(pal.warn.x, pal.warn.y, pal.warn.z, pulse));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(pal.warn.x, pal.warn.y, pal.warn.z, 0.07f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 2.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f);
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, std::max(ImGui::GetFontSize() * 10,
                                                                              ImGui::GetMainViewport()->WorkSize.y * 0.47f)));
    ImGui::BeginChild("##question", ImVec2(0, 0),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::PushTextWrapPos(0.0f);
    if (until > 0)
        ImGui::TextColored(pal.warn, "❓ Avant de commencer");
    else
        ImGui::TextColored(pal.warn, qs.size() > 1 ? "❓ L'orchestrateur a %d questions pour vous" : "❓ L'orchestrateur a besoin de vous",
                           (int)qs.size());
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    ImGui::PushTextWrapPos(0.0f);
    if (until > 0)
        ImGui::TextDisabled("Votre objectif laisse des choix ouverts. Sans réponse à %s, l'agent commence et choisit lui-même.",
                            claude::hourLabel(until).c_str());
    else
        ImGui::TextDisabled("L'orchestration est en attente. Elle reprend dès votre réponse.");
    ImGui::PopTextWrapPos();
    ui::MdStyle md{fontUi, fontBold, fontMono, settings_.wrapCode, fontItalic};
    auto placeholder = [](const std::string& value, const char* hint) {
        if (!value.empty() || ImGui::IsItemActive()) return;
        const ImVec2 p = ImGui::GetItemRectMin(), pad = ImGui::GetStyle().FramePadding;
        ImGui::GetWindowDrawList()->AddText(ImVec2(p.x + pad.x, p.y + pad.y), ImGui::GetColorU32(ImGuiCol_TextDisabled), hint);
    };
    bool anyAnswer = !util::trim(form->extra).empty();
    for (size_t i = 0; i < qs.size(); ++i) {
        ImGui::PushID((int)i);
        ImGui::Spacing();
        if (qs.size() > 1) {
            if (i > 0) ImGui::Separator();
            ImGui::TextColored(pal.accent, "Question %d / %d", (int)i + 1, (int)qs.size());
        }
        ui::renderMarkdown(ui::parseMarkdown(qs[i].text), md, 885000 + (int)i);
        int& sel = form->sel[i];
        for (size_t k = 0; k < qs[i].options.size(); ++k) {
            const bool on = sel == (int)k;
            const bool rec = util::containsInsensitive(qs[i].options[k], "recommand");
            ImGui::PushID((int)k);
            if (on) ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(pal.accent.x, pal.accent.y, pal.accent.z, 0.35f));
            const std::string label = std::string(on ? "◉  " : "○  ") + qs[i].options[k];
            if (ImGui::Selectable(label.c_str(), on)) sel = (int)k;
            if (on) ImGui::PopStyleColor();
            if (rec && !on && ImGui::IsItemHovered()) ImGui::SetTooltip("Option recommandée par l'orchestrateur");
            ImGui::PopID();
        }
        if (!qs[i].options.empty()) {
            const bool other = sel == -2;
            if (ImGui::Selectable(other ? "◉  Autre :" : "○  Autre :", other, ImGuiSelectableFlags_None,
                                  ImVec2(ImGui::CalcTextSize("○  Autre :").x, 0)))
                sel = -2;
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1);
            if (ui::withMic("##other", ImGui::CalcItemWidth(), [&](float w) {
                    ImGui::SetNextItemWidth(w);
                    return ImGui::InputTextWithHint("##other", "votre propre réponse", &form->other[i]);
                }))
                sel = -2;
        } else {
            // Réponses suggérées dans la question (« réponds « … » ») : un clic remplit la réponse.
            for (size_t k = 0; k < qs[i].suggestions.size(); ++k) {
                ImGui::PushID(500 + (int)k);
                const std::string b = "Répondre « " + qs[i].suggestions[k] + " »";
                if (ImGui::Button(b.c_str())) form->other[i] = qs[i].suggestions[k];
                ImGui::PopID();
                ImGui::SameLine();
            }
            if (!qs[i].suggestions.empty()) ImGui::NewLine();
            ui::withMic("##free", 0, [&](float w) {
                return ImGui::InputTextMultiline("##free", &form->other[i], ImVec2(w, ImGui::GetTextLineHeight() * 2.5f),
                                                 ImGuiInputTextFlags_WordWrap);
            });
            placeholder(form->other[i], "Votre réponse…");
            if (!util::trim(form->other[i]).empty()) sel = -2;
        }
        if (sel >= 0 || (sel == -2 && !util::trim(form->other[i]).empty())) anyAnswer = true;
        ImGui::PopID();
    }
    if (until > 0 && anyAnswer)  // réponse en cours : on ne commence pas sans elle
        if (claude::OrchRun* run = orchRuns_.find(id)) run->engine.holdOpenQuestions(util::nowUnix());
    ImGui::Spacing();
    // Dans une carte du tableau de bord, le champ facultatif est replié.
    const bool folded = feedCard_ && !ImGui::TreeNode("Précisions (facultatif)###extrafold");
    if (!folded) {
        if (!feedCard_) ImGui::TextDisabled(until > 0 ? "Autres précisions (facultatif)" : "Précisions pour l'orchestrateur (facultatif)");
        ui::withMic("##extra", 0, [&](float w) {
            return ImGui::InputTextMultiline("##extra", &form->extra, ImVec2(w, ImGui::GetTextLineHeight() * 2.5f),
                                             ImGuiInputTextFlags_WordWrap);
        });
        placeholder(form->extra, "Une consigne pour la suite, une contrainte, un contexte…");
        if (feedCard_) ImGui::TreePop();
    }
    ImGui::BeginDisabled(!anyAnswer);
    ui::pushAccentButton();
    bool submit = ImGui::Button("Envoyer la réponse");
    ui::popAccentButton();
    ImGui::EndDisabled();
    if (anyAnswer && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && ImGui::GetIO().KeyCtrl &&
        ImGui::IsKeyPressed(ImGuiKey_Enter, false))
        submit = true;
    ui::sameLineIfFits(ImGui::CalcTextSize(util::shortcutText("Ctrl+Entrée").c_str()).x);
    ImGui::TextDisabled("%s", util::shortcutText("Ctrl+Entrée").c_str());
    ui::sameLineIfFits(ui::buttonWidth("Laissez-le décider"));
    if (ImGui::Button("Laissez-le décider"))
        send(until > 0 ? "Décide toi-même, et note tes choix dans le compte rendu." :
             "Je te laisse décider : choisis l'option la plus prudente (ou celle que tu recommandes), justifie-la en "
             "une phrase, et continue.");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip(until > 0 ? "L'agent commence tout de suite et choisit lui-même." : "L'orchestrateur tranche lui-même et continue.");
    ui::sameLineIfFits(ui::buttonWidth("Voir la discussion"));
    const bool discussion = ImGui::Button("Voir la discussion");
    if (submit) {
        std::string answer;
        for (size_t i = 0; i < qs.size(); ++i) {
            const std::string a = form->sel[i] >= 0 ? qs[i].options[form->sel[i]] : util::trim(form->other[i]);
            const std::string title = qs[i].title.empty() ? util::firstLine(qs[i].text, 140) : qs[i].title;
            if (qs.size() > 1) answer += "**" + std::to_string(i + 1) + ". " + title + "**\n";
            else if (!qs[i].options.empty()) answer += "**" + title + "**\n";
            answer += (a.empty() ? "(pas de réponse : décide)" : a) + "\n\n";
        }
        if (!util::trim(form->extra).empty()) answer += "Précisions : " + util::trim(form->extra) + "\n";
        send(util::trim(answer));
    }
    if (auto it = askError_.find(id); it != askError_.end()) {
        ImGui::PushTextWrapPos(0.0f);
        ui::plainText(it->second, pal.warn);
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    ImGui::PopID();
    if (discussion) orchShow(id, true);
}

// Volet « Voir » : la demande entière, à droite, sans quitter la page.
void App::drawRequestDrawer() {
    if (barDrawer_.empty()) return;
    const std::vector<DashRequest> all = barRequests();
    auto it = std::find_if(all.begin(), all.end(), [&](const DashRequest& r) { return r.key == barDrawer_; });
    if (it == all.end() || barDrawer_ != barKey_) {
        barDrawer_.clear();
        return;
    }
    const float fs = ImGui::GetFontSize();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float w = std::min(fs * 30, vp->WorkSize.x);
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - w, vp->WorkPos.y));
    ImGui::SetNextWindowSize(ImVec2(w, vp->WorkSize.y));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##voir", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoDocking);
    ImGui::PopStyleVar();
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("À vous");
    ImGui::PopFont();
    ImGui::SameLine(ImGui::GetContentRegionMax().x - ui::buttonWidth("Fermer"));
    bool close = ui::smallButton("Fermer");
    ImGui::Separator();
    if (it->publish) {
        drawRunPublish(it->orch);
    } else if (it->access) {
        drawRunAccess(it->orch, it->access);
    } else if (it->convId.empty()) {
        if (orchList().size() > 1) ImGui::TextDisabled("%s", it->who.c_str());
        drawRunQuestion(it->orch);
    } else if (const int i = indexOfConversation(it->convId); i >= 0) {
        OpenConversation& oc = *open_[i];
        for (auto& p : oc.session->permissions)
            if (p.requestId == it->requestId) {
                const claude::PermissionRequest req = p;  // copie : répondre la retire
                drawPendingRequest(oc, req, it->who);
                break;
            }
        ImGui::Spacing();
        if (ui::smallButton("Ouvrir la conversation")) focusConversation(i), close = true;
    }
    ImGui::End();
    if (close) barDrawer_.clear();
}

// --panel a-vous:clics : clics simulés par les événements d'ImGui (jamais la vraie souris) qui répondent réellement sur
// la ligne ; chaque clic et le nombre de demandes restantes sortent sur la sortie d'erreur.
void App::scriptRequestBar() {
    if (optPanel_ != "a-vous:clics" || barScriptStep_ < 0) return;
    ImGuiIO& io = ImGui::GetIO();
    const double since = now_ - barScriptAt_;
    // Pas : 0 « Autoriser » ; 1 premier choix de la question ; 2 « Répondre ».
    const ImVec4 r = barHit_[barScriptStep_ == 1 ? 1 : 0];
    if (r.z <= r.x || since < 1.0) return;
    io.AddMousePosEvent((r.x + r.z) * 0.5f, (r.y + r.w) * 0.5f);
    if (since > 1.2) io.AddMouseButtonEvent(0, true);
    if (since > 1.35) {
        io.AddMouseButtonEvent(0, false);
        std::fprintf(stderr, "a-vous : clic %d, %d demande(s) avant l'effet\n", barScriptStep_ + 1,
                     (int)dashRequests().size());
        barScriptAt_ = now_;
        if (++barScriptStep_ > 2) barScriptStep_ = -1;
    }
}

}  // namespace app
