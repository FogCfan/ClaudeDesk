// « Une chose à la fois » : répondre, confier un travail, retrouver un résultat. Les réponses, les autorisations
// et le départ passent par les mêmes fonctions que le reste de l'application.
#include <algorithm>
#include <string>
#include <vector>

#include <imgui.h>
#include <imgui_stdlib.h>
#include <nlohmann/json.hpp>

#include "app/App.h"
#include "ui/StepUi.h"
#include "ui/Theme.h"
#include "util/Strings.h"
#include "util/Paths.h"

namespace app {
using nlohmann::json;
using step::Choice;

namespace {

std::string field(const json& j, const char* key) {
    return j.is_object() && j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string();
}

bool bigButton(const char* label, bool main) {
    if (main) ui::pushAccentButton();
    const bool pressed = ImGui::Button(label, ImVec2(-1, std::max(48.0f, ImGui::GetFontSize() * 1.9f)));
    if (main) ui::popAccentButton();
    return pressed;
}

// Champ de réponse : Entrée envoie, Ctrl+Entrée va à la ligne. Vrai quand un texte non vide est envoyé.
bool textStep(std::string& text, bool& focus, const char* send, float lines) {
    if (focus) ImGui::SetKeyboardFocusHere(), focus = false;
    const bool enter = ImGui::InputTextMultiline(
        "##texte", &text, ImVec2(-1, ImGui::GetFontSize() * lines),
        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CtrlEnterForNewLine | ImGuiInputTextFlags_WordWrap);
    ImGui::Dummy(ImVec2(0, 8));
    const bool click = bigButton(send, true);
    return (enter || click) && !util::trim(text).empty();
}

}  // namespace

// Une demande par écran : autorisation, plan, question d'agent ou question du chef de projet.
void App::drawStepAnswer(std::string& keys) {
    StepState& st = step_;
    const auto& pal = ui::palette();
    const std::vector<DashRequest> requests = dashRequests();
    if (requests.empty()) {
        step::title(fontBold, "Rien n'attend");
        step::paragraph("Aucune question ni autorisation pour l'instant.", true);
        if (step::drawChoices({{1, "Revenir à l'accueil"}}, st.focus)) st.back();
        return;
    }
    std::vector<std::string> ids;
    for (auto& r : requests) ids.push_back(r.key);
    const int at = stepRequestIndex(ids, st.request);
    const DashRequest r = requests[at];
    if (st.request != r.key) {  // nouvelle demande : saisie vidée, frappes ignorées un instant
        st.request = r.key, st.question = 0, st.reply.clear(), st.detail = false, st.focus = true;
        st.armedAt = now_ + DashQueue::kInert;
        st.scrollTop = true;
    }
    const bool armed = now_ >= st.armedAt;
    const std::string rank = requests.size() > 1 ? "Demande " + std::to_string(at + 1) + " sur " +
                                                       std::to_string(requests.size()) + " · "
                                                 : std::string();
    const std::string next = requests[(at + 1) % requests.size()].key;
    step::paragraph(rank + r.who, true);
    ImGui::PushID(r.key.c_str());  // identifiants neufs : aucune présélection héritée de l'écran précédent

    OpenConversation* oc = nullptr;
    const claude::PermissionRequest* p = nullptr;
    for (auto& o : open_)
        if (o->session->localId == r.convId)
            for (auto& q : o->session->permissions)
                if (q.requestId == r.requestId) oc = o.get(), p = &q;

    if (r.publish) {
        step::title(fontBold, "Publication à valider");
        step::paragraph(r.what);
        const int n = step::drawChoices({{1, "Ouvrir la page"}, {2, "Plus tard"}}, st.focus);
        if (armed && n == 1) leaveStepPage(2), orchShow(r.orch, false);
        if (armed && n == 2) st.request = next;
    } else if (r.convId.empty()) {  // question du chef de projet
        if (const claude::Orchestrator* e = orchEngine(r.orch)) {
            step::title(fontBold, "Le chef de projet demande");
            step::paragraph(e->humanQuestion);
            const bool send = textStep(st.reply, st.focus, "Répondre", 4);
            const bool later = requests.size() > 1 && bigButton("Plus tard", false);
            if (armed && send) {
                const OrchVerdict v = orchAnswer(r.orch, r.questionSeq, util::trim(st.reply));
                if (!v.ok) toast(v.reason);
                else toast("Réponse envoyée.");
            } else if (later) st.request = next;
            keys = "Échap : retour     Entrée : répondre     Ctrl+Entrée : à la ligne     F1 : aide";
        }
    } else if (!p) {
        step::paragraph("Cette demande n'existe plus.");
    } else if (p->isQuestion) {
        const json questions = p->input.value("questions", json::array());
        if (st.question >= (int)questions.size()) st.question = 0;
        const json q = questions.empty() ? json::object() : questions[st.question];
        const std::string text = field(q, "question");
        const bool multi = q.value("multiSelect", false);
        step::title(fontBold, questions.size() > 1 ? ("Question " + std::to_string(st.question + 1) + " sur " +
                                                      std::to_string(questions.size())).c_str()
                                                   : "Question");
        step::paragraph(text);
        auto picked = util::split(oc->answers[text], '\x1f');
        std::vector<Choice> c;
        std::vector<std::string> labels;
        for (auto& o : q.value("options", json::array())) {
            if (labels.size() >= 6) break;
            labels.push_back(field(o, "label"));
            const bool on = multi && std::find(picked.begin(), picked.end(), labels.back()) != picked.end();
            c.push_back({(int)labels.size(), labels.back() + (on ? "  (choisi)" : ""), field(o, "description")});
        }
        const int count = (int)labels.size();
        if (multi) c.push_back({count + 1, "Valider ma sélection", {}, oc->answers[text].empty()});
        c.push_back({8, "Écrire ma réponse"});
        c.push_back({9, requests.size() > 1 ? "Plus tard" : "Ne pas répondre"});
        const int n = step::drawChoices(c, st.focus);
        bool done = false;
        if (armed && n >= 1 && n <= count) {
            const std::string& label = labels[n - 1];
            if (multi) {
                const auto it = std::find(picked.begin(), picked.end(), label);
                if (it != picked.end()) picked.erase(it);
                else picked.push_back(label);
                std::string joined;
                for (auto& x : picked)
                    if (!x.empty()) joined += (joined.empty() ? "" : "\x1f") + x;
                oc->answers[text] = joined;
            } else {
                oc->answers[text] = label, oc->otherAnswers[text].clear(), done = true;
            }
        } else if (armed && multi && n == count + 1) {
            done = !oc->answers[text].empty();
        } else if (armed && n == 8) {
            st.push(StepScreen::Reply);
        } else if (armed && n == 9) {
            if (requests.size() > 1) st.request = next;
            else answerRequest(*oc, p->requestId, false, false, "L'utilisateur a préféré ne pas répondre.");
        }
        if (done) stepNextQuestion(*oc, *p);
    } else {
        const bool plan = p->toolName == "ExitPlanMode";
        const std::string command = field(p->input, "command");
        step::title(fontBold, plan ? "Approuver ce plan ?" : command.empty() ? "Autoriser cette action ?" : "Autoriser cette commande ?");
        if (!plan && command.empty()) step::paragraph("Claude demande " + claude::toolAuthorization(p->toolName));
        const std::string summary = requestSummary(*p);
        if (!summary.empty() && summary != command) step::paragraph(summary);
        if (!command.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, pal.codeText);
            ImGui::PushFont(fontMono, 0.0f);
            auto lines = util::splitLines(command);
            std::string shown;
            for (size_t i = 0; i < lines.size() && i < 4; ++i) shown += (i ? "\n" : "") + lines[i];
            step::paragraph(lines.size() > 4 ? shown + "\n…" : shown);
            ImGui::PopFont();
            ImGui::PopStyleColor();
            step::paragraph("Dossier : " + ui::shortPath(oc->session->cwd, 3), true);
            if (const char* risk = commandRisk(command)) step::paragraph(std::string("Attention : ") + risk);
        }
        if (plan || st.detail) drawRequestDetail(*p);
        std::vector<Choice> c{{1, plan ? "Approuver" : "Autoriser cette fois"},
                              {2, plan ? "Continuer à planifier" : "Refuser"}};
        const std::string always = plan ? std::string() : requestAlways(*p);
        if (!always.empty()) c.push_back({3, "Toujours autoriser", always});
        if (!plan) c.push_back({4, st.detail ? "Masquer le détail" : "Voir le détail"});
        if (requests.size() > 1) c.push_back({5, "Plus tard"});
        st.focus = false;  // jamais de réponse présélectionnée : Entrée seule ne décide rien
        const int n = step::drawChoices(c, st.focus);
        if (armed && n == 1) answerRequest(*oc, p->requestId, true, plan);
        else if (armed && n == 2) answerRequest(*oc, p->requestId, false, false);
        else if (armed && n == 3) answerRequest(*oc, p->requestId, true, true);
        else if (n == 4) st.detail = !st.detail;
        else if (armed && n == 5) st.request = next;
    }
    ImGui::PopID();
}

void App::stepNextQuestion(OpenConversation& oc, const claude::PermissionRequest& p) {
    const int total = (int)p.input.value("questions", json::array()).size();
    if (++step_.question < total) {
        step_.focus = true, step_.armedAt = now_ + DashQueue::kInert;
    } else {
        sendQuestionAnswers(oc, p);
        step_.question = 0;
        toast("Réponse envoyée.");
    }
}

// Réponse libre à la question d'un agent.
void App::drawStepReply(std::string& keys) {
    StepState& st = step_;
    for (auto& o : open_)
        for (auto& p : o->session->permissions) {
            const json questions = p.input.value("questions", json::array());
            if (!p.isQuestion || st.request.find(p.requestId) == std::string::npos ||
                st.question >= (int)questions.size())
                continue;
            const std::string text = field(questions[st.question], "question");
            step::title(fontBold, "Votre réponse");
            step::paragraph(text);
            if (textStep(st.reply, st.focus, "Répondre", 4)) {
                o->answers[text].clear();
                o->otherAnswers[text] = util::trim(st.reply);
                st.reply.clear();
                st.back();
                stepNextQuestion(*o, p);
            }
            keys = "Échap : retour     Entrée : répondre     Ctrl+Entrée : à la ligne     F1 : aide";
            return;
        }
    st.back();  // demande disparue
}

// Confier un travail : projet, objectif, récapitulatif.
void App::drawStepGive(std::string& keys) {
    StepState& st = step_;
    ws::Folder* f = st.project.empty() ? nullptr : workspace_.findFolderByPath(util::pathFromUtf8(st.project));

    if (st.screen() == StepScreen::GiveProject) {
        step::title(fontBold, "Confier dans quel projet ?");
        std::vector<Choice> c;
        std::vector<std::string> paths;
        for (auto& p : workspace_.projects())
            if (p->name != "Divers") c.push_back({0, p->name}), paths.push_back(util::pathToUtf8(p->path));
        if (paths.empty()) {
            step::paragraph("Aucun projet. La page complète permet d'en créer un.");
            if (step::drawChoices({{1, "Ouvrir la page Orchestrateur"}}, st.focus)) leaveStepPage(2);
            return;
        }
        const int i = step::drawList(c, st);
        if (i >= 0) {
            if (st.project != paths[i]) st.goal.clear();
            st.project = paths[i];
            st.push(StepScreen::GiveGoal);
        }
        return;
    }
    if (!f) {
        st.back();
        return;
    }
    if (st.screen() == StepScreen::GiveGoal) {
        step::title(fontBold, "Quel travail ?");
        step::paragraph("Projet : " + f->name, true);
        if (textStep(st.goal, st.focus, "Continuer", 5)) st.push(StepScreen::GiveRecap), st.checkedAt = -1;
        keys = "Échap : retour     Entrée : continuer     Ctrl+Entrée : à la ligne     F1 : aide";
        return;
    }

    // Mêmes contrôles que la page : lus une fois par seconde (accès au disque).
    DelegateDraft draft;
    draft.objective = st.goal, draft.typed = true, draft.suggest = false;
    if (st.checkedAt < 0 || now_ - st.checkedAt > 1.0) {
        st.block = delegateBlockFor(st.project, draft, st.preview);
        st.checkedAt = now_;
    }
    const claude::OrchestratorSettings s = draftSettings(st.preview.settings, draft);
    const int level = budgetIndex(s, budgetChoice_[st.project].custom);
    const bool sub = claude::Orchestrator::resolveSubscription(s, subscriptionBilling());
    std::string team;
    for (auto* a : f->agents()) team += (team.empty() ? "" : ", ") + a->name;

    step::title(fontBold, "Démarrer ce travail ?");
    step::paragraph("Projet : " + f->name);
    step::paragraph("Objectif : " + util::firstLine(st.goal, 200));
    step::paragraph(std::string("Budget : ") +
                    (level > 3 ? "personnalisé" : claude::budgetPresetLabel(claude::kBudgetPresets[level], sub)));
    step::paragraph(budgetHint(s, level > 3), true);
    if (!team.empty()) step::paragraph("Équipe : " + team, true);
    const bool blocked = !st.block.empty();
    if (blocked) step::paragraph("Impossible de démarrer : " + st.block);
    if (!st.error.empty()) step::paragraph(st.error);
    const int n = step::drawChoices({{1, "Démarrer", {}, blocked}, {2, "Ouvrir la page Orchestrateur (réglages)"}}, st.focus);
    if (n == 1 && !blocked) {
        st.error.clear();
        if (launchOrchestration(f, st.goal, draft, st.error)) {
            st.goal.clear();
            st.stack = {StepScreen::Home, StepScreen::GiveDone}, st.changed();
        }
    } else if (n == 2) {
        const std::string id = st.project;
        leaveStepPage(2);
        orchShow(id, false);
    }
}

void App::drawStepResults() {
    StepState& st = step_;
    std::vector<Choice> c;
    std::vector<std::string> ids;
    for (auto& o : open_) {
        const auto& entries = o->session->entries;
        for (auto e = entries.rbegin(); e != entries.rend(); ++e)
            if (e->kind == claude::EntryKind::Assistant && !e->text.empty()) {
                std::string shown;  // première ligne lisible, sans les directives « @@… »
                for (const auto& line : util::splitLines(e->text))
                    if (!util::trim(line).empty() && line.rfind("@@", 0) != 0) {
                        shown = util::firstLine(line, 120);
                        break;
                    }
                c.push_back({0, o->session->title, shown});
                ids.push_back(o->session->localId);
                break;
            }
    }
    step::title(fontBold, c.empty() ? "Aucun résultat" : "Quel résultat ?");
    if (c.empty()) {
        step::paragraph("Les réponses des discussions ouvertes apparaîtront ici.", true);
        if (step::drawChoices({{1, "Revenir à l'accueil"}}, st.focus)) st.back();
        return;
    }
    const int i = step::drawList(c, st);
    if (i >= 0) st.conv = ids[i], st.push(StepScreen::Read);
}

}  // namespace app
