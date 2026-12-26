// Demandes de Claude : autorisation d'un outil, questions à choix (AskUserQuestion)
// et validation de plan (ExitPlanMode).
#include <algorithm>
#include <cfloat>

#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

#include "util/Shortcuts.h"
#include "app/App.h"
#include "ui/Dictation.h"
#include "ui/Theme.h"
#include "util/Strings.h"
#include "util/Paths.h"

namespace app {

using json = nlohmann::json;

namespace {

std::string jstr(const json& j, const char* k) {
    return j.is_object() && j.contains(k) && j[k].is_string() ? j[k].get<std::string>() : std::string();
}

void mono(ImFont* f, const std::string& text, const ImVec4* color = nullptr, int maxLines = 30) {
    ImGui::PushFont(f, ImGui::GetStyle().FontSizeBase * 0.84f);
    if (color) ImGui::PushStyleColor(ImGuiCol_Text, *color);
    ImGui::PushTextWrapPos(0.0f);
    int n = 0;
    ui::SelScope sel(text.c_str());
    for (auto& l : util::splitLines(text)) {
        if (++n > maxLines) {
            ImGui::TextDisabled("… (%d lignes au total)", (int)util::splitLines(text).size());
            break;
        }
        ui::plainText(l);
    }
    ImGui::PopTextWrapPos();
    if (color) ImGui::PopStyleColor();
    ImGui::PopFont();
}

std::string describeSuggestion(const json& s) {
    std::string type = jstr(s, "type");
    if (type == "setMode") return "passer en mode « " + jstr(s, "mode") + " » pour la session";
    if (type == "addRules" || type == "replaceRules") {
        std::string r;
        for (auto& rule : s.value("rules", json::array())) {
            if (!r.empty()) r += ", ";
            r += jstr(rule, "toolName");
            if (!jstr(rule, "ruleContent").empty()) r += "(" + jstr(rule, "ruleContent") + ")";
        }
        return "toujours autoriser " + r + (jstr(s, "destination") == "session" ? " (session)" : " (" + jstr(s, "destination") + ")");
    }
    if (type == "addDirectories") return "autoriser l'accès au dossier";
    return type;
}

}  // namespace

void App::answerRequest(OpenConversation& oc, const std::string& requestId, bool allow, bool always,
                        const std::string& reason) {
    auto& s = *oc.session;
    for (auto& p : s.permissions) {
        if (p.requestId != requestId) continue;
        const bool plan = p.toolName == "ExitPlanMode";
        if (allow && (always || plan)) {
            for (auto& sg : p.suggestions)
                if (jstr(sg, "type") == "setMode") s.config.permissionMode = jstr(sg, "mode");
            if (plan && s.config.permissionMode == "plan") s.config.permissionMode = "default";
        }
        s.respondPermission(requestId, allow,
                            !allow && reason.empty() && plan ? std::string("Continue à affiner le plan.") : reason,
                            nullptr, allow && always);
        return;
    }
}

void App::drawQuestionFields(OpenConversation& oc, const claude::PermissionRequest& p) {
    int qi = 0;
    for (auto& q : p.input.value("questions", json::array())) {
        std::string question = jstr(q, "question");
        bool multi = q.value("multiSelect", false);
        ImGui::PushID(qi++);
        ImGui::SeparatorText(jstr(q, "header").c_str());
        ImGui::PushTextWrapPos(0.0f);
        ui::plainText(question);
        ImGui::PopTextWrapPos();
        std::string& ans = oc.answers[question];
        auto selected = util::split(ans, '\x1f');
        auto isSel = [&](const std::string& l) { return std::find(selected.begin(), selected.end(), l) != selected.end(); };
        int oi = 0;
        for (auto& opt : q.value("options", json::array())) {
            std::string label = jstr(opt, "label");
            ImGui::PushID(oi++);
            bool sel = isSel(label);
            bool clicked = multi ? ImGui::Checkbox(label.c_str(), &sel) : ImGui::RadioButton(label.c_str(), sel);
            if (clicked) {
                if (multi) {
                    std::vector<std::string> v;
                    for (auto& x : selected)
                        if (!x.empty() && x != label) v.push_back(x);
                    if (sel) v.push_back(label);
                    ans.clear();
                    for (auto& x : v) ans += (ans.empty() ? "" : "\x1f") + x;
                } else {
                    ans = label;
                    oc.otherAnswers[question].clear();
                }
            }
            if (!jstr(opt, "description").empty()) {
                ImGui::SameLine();
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextDisabled("— %s", jstr(opt, "description").c_str());
                ImGui::PopTextWrapPos();
            }
            ImGui::PopID();
        }
        ImGui::SetNextItemWidth(-1);
        if (ui::withMic("##other", ImGui::CalcItemWidth(), [&](float w) {
                ImGui::SetNextItemWidth(w);
                return ImGui::InputTextWithHint("##other", "Autre réponse (texte libre)…", &oc.otherAnswers[question]);
            }) && !multi)
            ans.clear();
        ImGui::PopID();
    }
}

void App::sendQuestionAnswers(OpenConversation& oc, const claude::PermissionRequest& p) {
    json answers = json::object();
    for (auto& q : p.input.value("questions", json::array())) {
        std::string question = jstr(q, "question");
        std::string a = oc.answers[question];
        util::replaceAll(a, "\x1f", ", ");
        std::string other = util::trim(oc.otherAnswers[question]);
        if (!other.empty()) a = a.empty() ? other : a + ", " + other;
        answers[question] = a;
    }
    json updated = p.input;
    updated["answers"] = answers;
    oc.answers.clear();
    oc.otherAnswers.clear();
    oc.session->respondPermission(p.requestId, true, {}, updated);
}

void App::drawRequestDetail(const claude::PermissionRequest& p) {
    const auto& pal = ui::palette();
    const json& in = p.input;
    if (p.toolName == "Bash" || p.toolName == "PowerShell") {
        if (!jstr(in, "description").empty()) ImGui::TextDisabled("%s", jstr(in, "description").c_str());
        mono(fontMono, jstr(in, "command"), &pal.codeText);
    } else if (p.toolName == "Edit" || p.toolName == "MultiEdit") {
        ui::plainText(jstr(in, "file_path"));
        auto diff = [&](const json& e) {
            mono(fontMono, jstr(e, "old_string"), &pal.diffDel, 15);
            mono(fontMono, jstr(e, "new_string"), &pal.diffAdd, 15);
        };
        if (in.contains("edits")) for (auto& e : in["edits"]) diff(e);
        else diff(in);
    } else if (p.toolName == "Write") {
        ui::plainText(jstr(in, "file_path"));
        mono(fontMono, jstr(in, "content"), &pal.diffAdd, 20);
    } else if (p.toolName == "WebFetch") {
        ui::plainText(jstr(in, "url"));
        ui::plainText(jstr(in, "prompt"), ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    } else if (p.toolName == "ExitPlanMode") {
        ui::MdStyle md{fontUi, fontBold, fontMono, settings_.wrapCode, fontItalic};
        ui::renderMarkdown(ui::parseMarkdown(jstr(in, "plan")), md, 99991);
    } else {
        mono(fontMono, in.dump(2, ' ', false, json::error_handler_t::replace), nullptr, 20);
    }
}

std::string requestSummary(const claude::PermissionRequest& p) {
    std::string sum;
    for (const char* k : {"description", "command", "file_path", "notebook_path", "path", "url", "pattern"})
        if (!(sum = jstr(p.input, k)).empty()) break;
    if (sum.empty() && p.toolName != "ExitPlanMode") sum = p.description.empty() ? p.toolName : p.description;
    return sum;
}

std::string requestAlways(const claude::PermissionRequest& p) {
    std::string all;
    if (p.suggestions.is_array())
        for (auto& sg : p.suggestions) all += (all.empty() ? "" : " · ") + describeSuggestion(sg);
    return all;
}

void App::drawPendingRequest(OpenConversation& oc, const claude::PermissionRequest& p, const std::string& who,
                             bool dashboard) {
    const auto& pal = ui::palette();
    ImGui::PushID(oc.session->localId.c_str());
    ImGui::PushID(p.requestId.c_str());
    const bool plan = p.toolName == "ExitPlanMode";

    ImGui::PushFont(fontBold, 0.0f);
    ImGui::PushTextWrapPos(0.0f);
    std::string what = p.isQuestion ? "pose une question"
                       : plan       ? "propose un plan à valider"
                                    : "demande " + claude::toolAuthorization(p.toolName);
    ImGui::TextColored(p.isQuestion ? pal.link : pal.warn, "%s %s", who.c_str(), what.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopFont();

    if (p.isQuestion) {
        drawQuestionFields(oc, p);
        ui::pushAccentButton();
        const bool send = ImGui::Button("Répondre");
        ui::popAccentButton();
        ui::sameLineIfFits(ui::buttonWidth("Ignorer"));
        const bool skip = ui::smallButton("Ignorer");
        if (send) sendQuestionAnswers(oc, p);
        else if (skip) answerRequest(oc, p.requestId, false, false, "L'utilisateur a préféré ne pas répondre.");
    } else {
        // Résumé d'une ligne : description de la commande, sinon commande, fichier ou adresse.
        const std::string sum = requestSummary(p);
        const std::string command = dashboard ? jstr(p.input, "command") : std::string();
        if (!command.empty()) {  // la commande à autoriser se lit avant de répondre
            auto lines = util::splitLines(command);
            std::string shown;
            for (size_t i = 0; i < lines.size() && i < 6; ++i) shown += (i ? "\n" : "") + lines[i];
            if (sum != command) {
                ImGui::PushTextWrapPos(0.0f);
                ui::plainText(util::firstLine(sum, 160));
                ImGui::PopTextWrapPos();
            }
            ImGui::PushFont(fontMono, 0.0f);
            ImGui::PushTextWrapPos(0.0f);
            ui::plainText(shown, pal.codeText);
            ImGui::PopTextWrapPos();
            ImGui::PopFont();
            if (lines.size() > 6) ImGui::TextDisabled("%d lignes de plus : voir « Détails »", (int)lines.size() - 6);
            ImGui::TextDisabled("dossier : %s", ui::shortPath(oc.session->cwd, 3).c_str());
        } else if (!sum.empty()) {
            ImGui::PushTextWrapPos(0.0f);
            ui::plainText(util::firstLine(sum, 160));
            ImGui::PopTextWrapPos();
        }
        if (ImGui::TreeNode(plan ? "Plan" : "Détails")) {
            drawRequestDetail(p);
            ImGui::TreePop();
        }
        const char* yes = plan ? "Approuver" : "Autoriser";
        const char* no = plan ? "Continuer à planifier" : "Refuser";
        // Au tableau de bord, chaque raccourci est écrit sur son bouton ; muet tant que la demande vient de changer.
        const bool keys = dashboard && !(ImGui::GetCurrentContext()->CurrentItemFlags & ImGuiItemFlags_Disabled);
        auto hot = [&](ImGuiKey k) { return keys && ImGui::Shortcut(ImGuiMod_Alt | k, ImGuiInputFlags_RouteGlobal); };
        const std::string yesLbl = (dashboard ? yes + std::string("  ") + util::shortcutText("Alt+A") : std::string(yes)) + "##allow";
        const std::string noLbl = (dashboard ? no + std::string("  ") + util::shortcutText("Alt+R") : std::string(no)) + "##deny";
        const std::string alwaysStr = dashboard ? "Toujours autoriser  " + util::shortcutText("Alt+T") + "##always"
                                        : std::string("Toujours autoriser##always");
        const char* alwaysLbl = alwaysStr.c_str();
        ui::pushAccentButton();
        bool allow = ImGui::Button(yesLbl.c_str());
        allow = hot(ImGuiKey_A) || allow;
        ui::popAccentButton();
        bool always = false;
        if (!plan && p.suggestions.is_array() && !p.suggestions.empty()) {
            ui::sameLineIfFits(ui::buttonWidth(alwaysLbl));
            always = ui::smallButton(alwaysLbl);
            if (ImGui::IsItemHovered()) {
                ImGui::BeginTooltip();
                for (auto& sg : p.suggestions) ImGui::BulletText("%s", describeSuggestion(sg).c_str());
                ImGui::EndTooltip();
            }
            always = hot(ImGuiKey_T) || always;
        }
        ui::sameLineIfFits(ui::buttonWidth(noLbl.c_str()));
        bool deny = ui::smallButton(noLbl.c_str());
        deny = hot(ImGuiKey_R) || deny;
        ui::sameLineIfFits(ImGui::GetFontSize() * 14);
        ImGui::SetNextItemWidth(-1);
        ui::withMic("##why", ImGui::CalcItemWidth(), [&](float w) {
            ImGui::SetNextItemWidth(w);
            return ImGui::InputTextWithHint("##why", "Raison du refus (facultative)", &oc.denyReason);
        });
        if (allow || always) {
            answerRequest(oc, p.requestId, true, always || plan);
            oc.denyReason.clear();
        } else if (deny) {
            answerRequest(oc, p.requestId, false, false, oc.denyReason);
            oc.denyReason.clear();
        }
    }
    ImGui::PopID();
    ImGui::PopID();
}

void App::demoRequests() {
    if (!orch_) return;
    ws::Folder* project = orchProjectFolder();
    if (!project || project->agents().empty()) return;
    const auto agents = project->agents();
    auto add = [&](ws::Folder* f, const char* tool, json input, json suggestions) {
        OpenConversation* oc = newConversation(f, {}, false);
        if (!oc) return;
        oc->hiddenTab = page_ == 2;  // le tableau de bord ne montre que les onglets
        oc->session->title = "Demande inventée";
        claude::PermissionRequest p;
        p.requestId = std::string("demo-") + tool;
        p.toolName = tool;
        p.input = std::move(input);
        p.suggestions = std::move(suggestions);
        p.isQuestion = p.toolName == "AskUserQuestion";
        orch_->agentConv[f->name] = oc->session->localId;
        oc->session->permissions.push_back(std::move(p));
    };
    add(agents.front(), "Bash",
        {{"command", "cmake --build --preset debug 2>&1 | tail -n 30"}, {"description", "Compiler la version de test"}},
        json::array({{{"type", "addRules"}, {"destination", "session"}, {"rules", json::array({{{"toolName", "Bash"}}})}}}));
    add(agents.back(), "AskUserQuestion",
        {{"questions",
          json::array({{{"header", "Format"},
                        {"question", "Sous quel format exporter les mesures ?"},
                        {"options", json::array({{{"label", "CSV"}, {"description", "Lisible dans un tableur"}},
                                                 {{"label", "JSON"}, {"description", "Reprise par les scripts"}}})}}})}},
        json::array());
    if (page_ == 1 || optPanel_.rfind("a-vous", 0) == 0) {  // et une question du chef de projet
        orch_->state = claude::OrchState::WaitingHuman;
        orch_->cycle = 2;
        orch_->humanQuestion = "Faut-il publier la version d'essai dès ce soir, ou attendre la relecture ?";
        ++orch_->questionSeq;
    }
    active_ = firstVisibleTab();
    selectTab_ = -1;
}

void App::demoSeveral() {
    struct Invented {
        const char *name, *agent, *task;
    };
    std::vector<ws::Folder*> projects;
    for (const Invented& d : {Invented{"Boutique en ligne", "Paiement", "Brancher la page de paiement."},
                              Invented{"Station météo", "Capteurs", "Lire les trois capteurs."}}) {
        const auto cwd = workspace_.root().parent_path() / "depots" / util::pathFromUtf8(d.agent);
        std::error_code ec;
        std::filesystem::create_directories(cwd, ec);
        ws::Folder* p = workspace_.createProject(d.name, util::pathToUtf8(cwd));
        if (!p || !workspace_.createFolder(p, d.agent) || !loadOrchestrator(p)) return;
        shownRun()->engaged = true;  // reste chargée quand l'autre est affichée
        projects.push_back(p);
    }
    const int64_t now = util::nowUnix();
    for (size_t i = 0; i < projects.size(); ++i) {
        const std::string id = util::pathToUtf8(projects[i]->path);
        claude::Orchestrator& o = *orchEngine(id);
        o.cycle = i ? 1 : 3;
        o.settings.maxCycles = 8;
        o.settings.agentApprovals = "ask";
        o.settings.budgetMode = "subscription";  // sans quoi le premier tour l'« apprend » et l'annonce
        o.subscription = true;
        o.log.push_back({now - 60, i ? "Mise en pause : les tâches en cours se terminent." : "Question posée."});
        claude::OrchTask t;
        t.agent = projects[i]->agents().front()->name;
        t.task = i ? "Lire les trois capteurs." : "Brancher la page de paiement.";
        t.sent = true;
        o.tasks.push_back(t);
        if (i) {  // une seconde tâche en file, avec sa raison d'attente
            claude::OrchTask next = t;
            next.sent = false;
            next.waitReason = "attend une place";
            o.tasks.push_back(next);
        }
        OpenConversation* oc = newConversation(projects[i]->agents().front(), {}, false);
        if (!oc) return;
        oc->hiddenTab = true;
        oc->session->title = "Demande inventée";
        claude::PermissionRequest p;
        p.requestId = "demo-" + std::to_string(i);
        p.toolName = "Bash";
        p.input = {{"command", i ? "python3 releve.py --essai" : "npm test"},
                   {"description", i ? "Relever les capteurs" : "Lancer les tests du paiement"}};
        oc->session->permissions.push_back(std::move(p));
        o.agentConv[t.agent] = oc->session->localId;
        o.tasks.front().convId = oc->session->localId;  // sans conversation, la tâche serait tenue pour perdue
        // Page Orchestrateur : le tour relèverait la tâche d'une orchestration active, sans processus derrière elle.
        if (i == 0 && optPanel_.rfind("orchestrator", 0) == 0) o.tasks.clear();
        if (i == 0) {
            o.state = claude::OrchState::WaitingHuman;
            claude::HumanQuestion q;
            q.title = q.text = "Quel moyen de paiement proposer en premier ?";
            q.options = {"Carte bancaire (recommandé)", "Virement"};
            o.questions = {q};
            o.humanQuestion = q.text;
            ++o.questionSeq;
        } else
            o.state = claude::OrchState::Paused;
    }
    // Page Orchestrateur : le projet qui pose la question est affiché ; « :refus » en ajoute un troisième dans le même
    // dépôt, dont le lancement est refusé.
    if (optPanel_.rfind("orchestrator:plusieurs", 0) == 0) {
        showOrchestrator(util::pathToUtf8(projects.front()->path));
        if (optPanel_ == "orchestrator:plusieurs:refus")
            if (ws::Folder* p = workspace_.createProject("Boutique mobile", projects.front()->effectiveCwd());
                p && workspace_.createFolder(p, "Écrans"))
                loadOrchestrator(p);
    }
    active_ = firstVisibleTab();
    selectTab_ = -1;
    ++orchFrame_;  // la synthèse de cette image date d'avant ces états
    if (optPanel_ == "a-vous:plusieurs:voir")
        for (auto& r : barRequests())
            if (r.convId.empty()) barKey_ = barDrawer_ = r.key;
}

// --panel autorisation : deux demandes inventées (« npm test » et un relevé). La première est dans la conversation
// ouverte ; la seconde, dans une conversation en arrière-plan, passe par « À vous ». Rien n'est lancé : seulement sur
// une instance de capture.
void App::demoAuthorization() {
    if (optScreenshot_.empty() || optDataDir_.empty() || optWorkspace_.empty()) return;
    using json = nlohmann::json;
    const auto cwd = workspace_.root().parent_path() / "depots" / "paiement";
    std::error_code ec;
    std::filesystem::create_directories(cwd, ec);
    ws::Folder* project = workspace_.createProject("Boutique en ligne", util::pathToUtf8(cwd));
    if (!project || !workspace_.createFolder(project, "Paiement")) return;
    ws::Folder* agent = project->agents().front();
    auto ask = [](claude::ClaudeSession& s, const std::string& id, const std::string& command,
                  const std::string& description) {
        claude::PermissionRequest p;
        p.requestId = id;
        p.toolName = "Bash";
        p.input = {{"command", command}, {"description", description}};
        json rule = {{"toolName", "Bash"}, {"ruleContent", command}};
        p.suggestions = json::array({json{{"type", "addRules"}, {"behavior", "allow"}, {"destination", "session"},
                                          {"rules", json::array({rule})}}});
        s.permissions.push_back(std::move(p));
    };
    OpenConversation* background = newConversation(agent, {}, false);
    if (!background) return;
    background->hiddenTab = true;
    background->session->title = "Relevé des capteurs";
    ask(*background->session, "demo-fond", "python3 releve.py --essai", "Relever les capteurs");
    OpenConversation* shown = newConversation(agent, {}, true);
    if (!shown) return;
    shown->session->title = "Tests du paiement";
    ask(*shown->session, "demo-ouvert", "npm test", "Lancer les tests du paiement");
    selectTab_ = -1;
}

// --panel consigne : une réponse inventée qui note une consigne permanente, après un compte rendu signalant une
// tâche trop grosse. Rien n'est lancé.
void App::demoStandingRule() {
    if (optScreenshot_.empty() || optDataDir_.empty() || optWorkspace_.empty()) return;
    const auto cwd = workspace_.root().parent_path() / "depots" / "paiement";
    std::error_code ec;
    std::filesystem::create_directories(cwd, ec);
    ws::Folder* project = workspace_.createProject("Boutique en ligne", util::pathToUtf8(cwd));
    if (!project || !workspace_.createFolder(project, "Paiement") || !loadOrchestrator(project)) return;
    OpenConversation* shown = newConversation(project->agents().front(), {}, true);
    if (!shown) return;
    shown->session->title = "Orchestrateur";
    shownRun()->engaged = true;
    orch_->brainConvId = shown->session->localId;  // la carte n'existe que dans cette discussion
    auto push = [&](claude::EntryKind kind, const char* text) {
        claude::Entry e;
        e.kind = kind;
        e.time = util::nowUnix();
        e.text = text;
        shown->session->entries.push_back(std::move(e));
    };
    push(claude::EntryKind::User,
         "# Comptes rendus — cycle 2\n\n**Tâche :** ajouter la page de paiement\n"
         "_Coût : ≈ 1,20 $ équiv. API · 64 appels d'outils · contexte final 162 k · 4,1 M relus en cache_\n"
         "_⚠ tâche trop grosse : découper la suite._");
    push(claude::EntryKind::Assistant,
         "Je découpe la suite en tâches plus courtes.\n\n@@CONSIGNE\n"
         "Toujours lancer les tests du paiement avant de proposer une publication, et ne jamais toucher au dossier "
         "src/anciens_moyens_de_paiement/adaptateurs_bancaires_historiques sans accord.\n@@FIN");
    shown->expanded.insert(1000000);  // compte rendu déplié
    page_ = 2;
    orchShowDiscussion_ = true;
    selectTab_ = -1;
    ++orchFrame_;
}

void App::drawPermissionPanel(OpenConversation& oc) {
    auto& s = *oc.session;
    if (s.permissions.empty()) return;
    const auto& pal = ui::palette();
    claude::PermissionRequest& p = s.permissions.front();
    float maxH = std::min(ImGui::GetContentRegionAvail().y * 0.55f, ImGui::GetFontSize() * 20);

    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.cardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, p.isQuestion ? pal.link : pal.warn);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 2.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f);
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, maxH));
    ImGui::BeginChild(("##perm" + p.requestId).c_str(), ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);

    if (p.isQuestion) {
        // --- Questions à choix ---
        ImGui::PushFont(fontBold, 0.0f);
        ImGui::TextColored(pal.link, "Claude vous pose %s", p.input.value("questions", json::array()).size() > 1 ? "des questions" : "une question");
        ImGui::PopFont();
        drawQuestionFields(oc, p);
        ImGui::Dummy(ImVec2(0, 4));
        const bool send = ImGui::Button("Répondre");
        ImGui::SameLine();
        const bool skip = ImGui::Button("Ignorer");
        if (send) sendQuestionAnswers(oc, p);
        else if (skip) s.respondPermission(p.requestId, false, "L'utilisateur a préféré ne pas répondre.");
    } else if (p.toolName == "ExitPlanMode") {
        // --- Validation d'un plan ---
        ImGui::PushFont(fontBold, 0.0f);
        ImGui::TextColored(pal.accent, "Claude a terminé son plan");
        ImGui::PopFont();
        drawRequestDetail(p);
        ImGui::Separator();
        if (ImGui::Button("Approuver et passer à l'action")) {
            answerRequest(oc, p.requestId, true, true);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Claude sort du mode plan et commence les modifications.");
        ImGui::SameLine();
        if (ImGui::Button("Continuer à planifier")) s.respondPermission(p.requestId, false, oc.denyReason.empty() ? "Continue à affiner le plan." : oc.denyReason);
        ImGui::SetNextItemWidth(-1);
        ui::withMic("##why", ImGui::CalcItemWidth(), [&](float w) {
            ImGui::SetNextItemWidth(w);
            return ImGui::InputTextWithHint("##why", "Remarques sur le plan (envoyées si vous continuez à planifier)…", &oc.denyReason);
        });
    } else {
        // --- Autorisation d'un outil ---
        ImGui::PushFont(fontBold, 0.0f);
        ImGui::TextColored(pal.warn, "Claude demande %s", claude::toolAuthorization(p.toolName).c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Outil : %s", p.toolName.c_str());
        ImGui::PopFont();
        if (!p.description.empty() && p.description != p.toolName) {
            ImGui::SameLine();
            ImGui::TextDisabled("— %s", p.description.c_str());
        }
        drawRequestDetail(p);
        ImGui::Dummy(ImVec2(0, 4));
        bool allow = ImGui::Button(("Autoriser  (" + util::shortcutText("Alt+A") + ")##allow").c_str()) || ImGui::Shortcut(ImGuiMod_Alt | ImGuiKey_A, ImGuiInputFlags_RouteGlobal);
        bool always = false;
        if (p.suggestions.is_array() && !p.suggestions.empty()) {
            ImGui::SameLine();
            always = ImGui::Button(("Toujours autoriser  (" + util::shortcutText("Alt+T") + ")##always").c_str()) || ImGui::Shortcut(ImGuiMod_Alt | ImGuiKey_T, ImGuiInputFlags_RouteGlobal);
            if (ImGui::IsItemHovered()) {
                ImGui::BeginTooltip();
                for (auto& sg : p.suggestions) ImGui::BulletText("%s", describeSuggestion(sg).c_str());
                ImGui::EndTooltip();
            }
        }
        ImGui::SameLine();
        bool deny = ImGui::Button(("Refuser  (" + util::shortcutText("Alt+R") + ")##deny").c_str()) || ImGui::Shortcut(ImGuiMod_Alt | ImGuiKey_R, ImGuiInputFlags_RouteGlobal);
        {
            const char* whyHint = "Raison du refus / consigne pour Claude (optionnel)";
            const ImGuiStyle& st = ImGui::GetStyle();
            // Le champ passe sous les boutons s'il ne peut pas afficher son texte indicatif en entier.
            ui::sameLineIfFits(ImGui::CalcTextSize(whyHint).x + 2 * st.FramePadding.x + ImGui::GetFrameHeight() + st.ItemSpacing.x);
            ImGui::SetNextItemWidth(-1);
            ui::withMic("##why", ImGui::CalcItemWidth(), [&](float w) {
                ImGui::SetNextItemWidth(w);
                return ImGui::InputTextWithHint("##why", whyHint, &oc.denyReason);
            });
        }
        if (allow || always) {
            answerRequest(oc, p.requestId, true, always);
            oc.denyReason.clear();
        } else if (deny) {
            s.respondPermission(p.requestId, false, oc.denyReason);
            oc.denyReason.clear();
        }
    }
    if (s.permissions.size() > 1) ImGui::TextDisabled("%d autre(s) demande(s) en attente", (int)s.permissions.size() - 1);
    ImGui::EndChild();
    oc.permPanelHeight = ImGui::GetItemRectSize().y + ImGui::GetStyle().ItemSpacing.y;
}

}  // namespace app
