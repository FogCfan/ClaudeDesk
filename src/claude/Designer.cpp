#include "claude/Designer.h"

#include <algorithm>
#include <cctype>

#include "util/Strings.h"

namespace claude {

using nlohmann::json;

namespace {

std::string str(const json& j, const char* key) {
    if (!j.is_object() || !j.contains(key)) return {};
    const json& v = j[key];
    if (v.is_string()) return util::trim(v.get<std::string>());
    if (v.is_array()) {  // une liste là où on attend un texte : on la met en puces
        std::string s;
        for (auto& x : v)
            if (x.is_string()) s += "- " + x.get<std::string>() + "\n";
        return util::trim(s);
    }
    return {};
}

std::vector<std::string> strList(const json& j, const char* key) {
    std::vector<std::string> out;
    if (!j.is_object() || !j.contains(key)) return out;
    const json& v = j[key];
    if (v.is_array()) {
        for (auto& x : v)
            if (x.is_string() && !util::trim(x.get<std::string>()).empty()) out.push_back(util::trim(x.get<std::string>()));
    } else if (v.is_string()) {
        for (auto& l : util::split(v.get<std::string>(), ','))
            if (!util::trim(l).empty()) out.push_back(util::trim(l));
    }
    return out;
}

std::string lower(std::string s) { return util::toLower(s); }

const char* teamSizeText(int t) {
    switch (t) {
        case 1: return "petite (2 à 3 agents)";
        case 2: return "moyenne (4 à 6 agents)";
        case 3: return "grande (7 à 10 agents)";
        default: return "à toi de juger (le plus souvent 3 à 6 agents)";
    }
}

const char* budgetText(const std::string& b) {
    if (b == "low") return "bas (économiser le quota : petits modèles, peu d'agents en parallèle)";
    if (b == "high") return "élevé";
    if (b == "max") return "maximal (abonnement)";
    return "moyen";
}

std::string requestSection(const DesignRequest& r) {
    std::string m = "## Demande de l'humain\n" + util::trim(r.description) + "\n\n";
    ProjectKind k = projectKindFromId(r.kind);
    if (k != ProjectKind::Auto) m += std::string("Type de projet choisi par l'humain : ") + projectKindInfo(k).label + "\n";
    if (!util::trim(r.folder).empty())
        m += "Dossier de travail : `" + util::trim(r.folder) + "`" +
             (r.analyzeFolder ? " — dossier EXISTANT : la conception part de ce qui s'y trouve déjà.\n"
                              : " — dossier neuf (ou contenu à ignorer).\n");
    else
        m += "Dossier de travail : pas encore choisi (projet neuf).\n";
    if (!util::trim(r.tech).empty()) m += "Technologies, outils ou formats imposés : " + util::trim(r.tech) + "\n";
    if (!util::trim(r.constraints).empty()) m += "Contraintes : " + util::trim(r.constraints) + "\n";
    m += std::string("Taille d'équipe : ") + teamSizeText(r.teamSize) + "\n";
    m += std::string("Budget : ") + budgetText(r.budget) + "\n";
    bool any = false;
    for (auto& q : r.answered) {
        if (!any) m += "\n## Réponses aux questions de clarification\n";
        any = true;
        std::string a = q.answer();
        m += "- " + q.question + " → " + (a.empty() ? "au choix du designer" : a) + "\n";
    }
    if (!util::trim(r.clarifications).empty())
        m += "\n## Précisions supplémentaires de l'humain\n" + util::trim(r.clarifications) + "\n";
    return m;
}

const char* kSchema = R"SCH(```json
{"design": {
  "kind": "software|concept|data|document|hybrid",
  "name": "Nom du projet (court, sans / \\ : * ? \" < > |)",
  "summary": "2 à 4 phrases, en langage simple : ce qui sera produit, et les choix que tu as faits faute de précision",
  "stack": ["langages, bibliothèques et outils (logiciel) — ou outils et formats : Markdown, Excel, Python, export PDF…"],
  "objective": "objectif complet pour l'orchestrateur : livrable final, critères d'acceptation vérifiables, priorités (l'essentiel d'abord)",
  "milestones": ["Jalon 1 — livrable vérifiable", "Jalon 2 — …"],
  "conventions": "règles de travail — code : build, tests, style ; documents : public, ton, structure, langue — Markdown court",
  "budget": "low|medium|high|max",
  "visualChecks": true,
  "agents": [
    {"name": "01 Fondations",
     "mission": "une phrase (120 caractères max)",
     "role": "fiche Markdown adressée à l'agent : ## Mission, ## Possède (dossiers, fichiers ou documents), ## Frontières, ## Conventions, ## Vérifications",
     "model": "haiku|sonnet|opus",
     "effort": "low|medium|high",
     "browser": false,
     "leads": []}
  ]
}}
```)SCH";

const char* kTeamRules = R"RULES(## Règles de conception de l'équipe
- Fonctionnement : un ORCHESTRATEUR (le « cerveau », en lecture seule) découpe le travail et le délègue aux agents ;
  chaque agent est une conversation Claude Code distincte dans le même dossier de projet, qui relit sa fiche à chaque tâche,
  ne voit pas les autres conversations et rend un compte rendu court. Plusieurs agents travaillent en parallèle.
- Chaque agent POSSÈDE une partie disjointe du dossier (dossiers, fichiers, documents ou sections) : c'est ce qui
  évite les conflits quand ils travaillent en même temps. Les frontières doivent être nettes.
- Pas d'agent « chef de projet » : c'est le rôle de l'orchestrateur. Un agent tests/qualité seulement si le projet
  le justifie. Une tâche ponctuelle ne justifie pas un agent : chaque agent ajoute du contexte et de la coordination.
- Noms « NN Nom » (01, 02…), dans l'ordre où le travail démarre, courts, en français.
- La fiche (role) est écrite POUR l'agent, autonome et précise : sa mission, ce qu'il possède, ce qui appartient aux
  autres, les conventions, et comment il vérifie son travail (build/tests pour du code ; relecture et sources pour des
  documents ; scripts relancés pour des données ; capture PNG pour le visuel).
- model/effort conseillés : haiku pour le mécanique ET pour un agent qui implémente du code vérifiable (le projet a des
  tests ou un agent qui les écrit avant lui) ; sonnet pour l'agent qui écrit les tests et les interfaces, pour le code
  non vérifiable et pour le travail courant hors code (rédaction, analyse) ; opus seulement pour le délicat
  (architecture, raisonnement, synthèse exigeante).
- L'humain n'est pas forcément technicien : summary, missions et jalons en langage simple, sans jargon inutile.
- browser: true seulement pour un agent qui doit ouvrir des pages web dans Chrome pour les vérifier.
- leads (super agent, RARE) : un agent dont « leads » liste d'autres agents est un super agent — il reçoit des
  missions de l'orchestrateur, les répartit entre ces agents, relit leurs comptes rendus et fait corriger, sans rien
  réaliser lui-même (il ne possède aucun fichier ; model sonnet). Seulement pour une GRANDE équipe (7 agents ou plus)
  où un domaine regroupe 3 agents ou plus qui enchaînent beaucoup d'allers-retours entre eux (ex. données →
  entraînement → évaluation). Un agent n'a qu'un super agent ; un super agent n'en dirige pas un autre. Sinon, laisse
  « leads » vide : l'orchestrateur coordonne déjà, un super agent ajoute une conversation et un tour de plus.
- milestones : 3 à 6 jalons ordonnés, chacun vérifiable. objective : ce que l'orchestrateur doit livrer, et comment
  savoir que c'est fini.
- budget : garde celui demandé sauf raison forte.)RULES";

// Le résumé de la réflexion est affiché en direct dans le Designer (OneShot::thinkingDisplay).
const char* kThinkInFrench = "- Réfléchis en français : l'humain suit ta réflexion en direct.\n";

}  // namespace

std::string DesignQuestion::answer() const {
    if (choice == -2) return util::trim(other);
    if (choice >= 0 && choice < (int)options.size()) return options[(size_t)choice];
    return {};
}

std::string economyDesignRules(const std::string& economyMode) {
    EconomyMode m = economyModeFromId(economyMode);
    if (m == EconomyMode::Standard) return {};
    std::string p = std::string("## Mode d'économie : ") + economyModeLabel(m) + "\n";
    p += m == EconomyMode::UltraLow
             ? "- L'implémentation sera faite surtout par un modèle LOCAL (Qwen, sur la machine de l'humain) ; Claude "
               "n'intervient qu'en escalade, quand le modèle local échoue, et selon une courbe de consommation du forfait.\n"
             : "- Une partie de l'implémentation ira à un modèle LOCAL (Qwen, sur la machine de l'humain) quand c'est "
               "rentable ; le reste et les échecs reviennent aux agents Claude.\n";
    p += R"RULES(- Le modèle local ne voit que les fichiers de sa tâche : il implémente une fonction ou un module derrière une
  interface DÉJÀ écrite, compile et lance les tests. Il ne conçoit pas d'architecture et ne touche jamais aux tests.
- Prévois un agent « Tests » (ex. « 01 Interfaces et tests », sonnet) qui écrit AVANT l'implémentation les en-têtes
  (interfaces) et les tests : tests unitaires dans `tests/` (figés : personne d'autre ne les modifie) et tests
  d'acceptation cachés dans `.claudedesk/acceptance/` (un fichier .cpp par test, avec main(), compilé contre
  `src/` par le CMakeLists.txt fourni). Les autres agents possèdent les modules et reprennent ce que le local rate.
- Le projet doit être vérifiable automatiquement : CMake + CTest, `enable_testing()`, avertissements = erreurs
  acceptés, sources dans `src/`, en-têtes dans `src/` ou `include/`, un `main.cpp` séparé de la logique.
- Découpe en petits modules aux interfaces nettes (quelques centaines de lignes par fichier, entrées et sorties
  simples) : c'est ce qui permet au modèle local de réussir. Évite les dépendances lourdes et le code d'interface
  graphique dans les modules à confier au local.
- conventions : la commande de build et de tests ; objective et milestones : « tests qui passent » à chaque jalon.
)RULES";
    return p;
}

std::string designPrompt(const DesignRequest& r) {
    std::string p = "# Rôle : DESIGNER DE PROJET (ClaudeDesk)\n"
                    "Tu conçois un projet ET l'équipe d'agents Claude Code qui va le réaliser, pilotée par l'orchestrateur "
                    "de ClaudeDesk. Le projet peut être un logiciel, mais aussi des idées et un concept, une analyse de "
                    "données, un rapport ou un audit, ou un mélange. Tu ne réalises rien toi-même : tu produis la "
                    "conception.\n\n";
    p += requestSection(r) + "\n";
    p += designerKindGuidance(projectKindFromId(r.kind)) + "\n\n";
    p += "## Ce que tu dois faire\n";
    p += kThinkInFrench;
    if (r.analyzeFolder && !util::trim(r.folder).empty())
        p += "- Examine d'abord le dossier de travail avec Read, Glob et Grep — lectures ciblées (structure, README, "
             "documents, fichiers de données ou de build, code principal), une quinzaine au plus — et bâtis la conception "
             "sur l'existant : les agents se partagent ce qui existe déjà.\n";
    if (r.allowQuestions && r.answered.empty())
        p += "- Si une information ESSENTIELLE manque et change vraiment la conception (public visé, format du "
             "livrable, plateforme, périmètre…), pose d'abord jusqu'à 4 questions, chacune avec 2 à 4 options et celle que tu recommandes. "
             "Sinon, conçois directement en faisant des choix raisonnables (cite-les dans summary). Ne pose pas de "
             "question de détail.\n"
             "  Format des questions :\n"
             "```json\n{\"questions\": [{\"question\": \"…\", \"why\": \"en quoi ça change la conception\", "
             "\"options\": [\"…\", \"…\"], \"recommended\": 0}]}\n```\n";
    else
        p += "- Ne pose pas de question : conçois directement, en faisant des choix raisonnables (cite-les dans summary).\n";
    p += "- Réponds UNIQUEMENT par un bloc json, sans texte autour.\n\nFormat de la conception :\n";
    p += kSchema;
    p += "\n\n";
    p += kTeamRules;
    if (std::string e = economyDesignRules(r.economyMode); !e.empty()) p += "\n\n" + e;
    return p;
}

std::string refinePrompt(const DesignRequest& r, const ProjectDesign& current, const std::string& feedback) {
    DesignRequest noQ = r;
    std::string p = "# Rôle : DESIGNER DE PROJET (ClaudeDesk)\n"
                    "Tu as conçu un projet et l'équipe d'agents qui va le réaliser. L'humain a pu modifier la conception "
                    "à la main, et te demande maintenant des changements.\n\n";
    p += requestSection(noQ) + "\n";
    p += designerKindGuidance(projectKindFromId(current.kind.empty() ? r.kind : current.kind)) + "\n\n";
    p += "## Conception actuelle (modifications de l'humain comprises)\n```json\n" +
         json{{"design", toJson(current)}}.dump(1) + "\n```\n\n";
    p += "## Changements demandés\n" + util::trim(feedback) + "\n\n";
    p += "## Ce que tu dois faire\n";
    p += kThinkInFrench;
    p += "- Applique les changements demandés, et seulement eux : garde le reste tel quel, y compris les modifications "
         "de l'humain. Si un changement en implique d'autres (un agent supprimé dont les fichiers passent à un autre), "
         "fais-les aussi.\n";
    if (r.analyzeFolder && !util::trim(r.folder).empty())
        p += "- Tu peux relire le dossier de travail (Read, Glob, Grep) si c'est nécessaire.\n";
    p += "- Réponds UNIQUEMENT par la conception COMPLÈTE mise à jour, dans un bloc json au même format :\n";
    p += kSchema;
    p += "\n\n";
    p += kTeamRules;
    if (std::string e = economyDesignRules(current.economyMode != "standard" ? current.economyMode : r.economyMode); !e.empty())
        p += "\n\n" + e;
    return p;
}

std::string thinkingHeadline(const std::string& thinking, int* paragraph, size_t maxLen) {
    if (paragraph) *paragraph = -1;
    // Paragraphes séparés par une ligne vide.
    std::vector<std::string> paras;
    {
        size_t start = 0;
        while (start <= thinking.size()) {
            size_t end = thinking.find("\n\n", start);
            std::string p = util::trim(thinking.substr(start, end == std::string::npos ? std::string::npos : end - start));
            paras.push_back(p);
            if (end == std::string::npos) break;
            start = end + 2;
        }
    }
    auto sentenceEnd = [](const std::string& p) {
        for (size_t i = 0; i < p.size(); ++i)
            if ((p[i] == '.' || p[i] == '!' || p[i] == '?' || p[i] == ':') && (i + 1 == p.size() || p[i + 1] == ' ' || p[i + 1] == '\n'))
                return i;
        return std::string::npos;
    };
    for (int i = (int)paras.size() - 1; i >= 0; --i) {
        const std::string& p = paras[(size_t)i];
        if (p.empty()) continue;
        std::string line;
        if (p.rfind("**", 0) == 0) {  // titre en gras
            size_t close = p.find("**", 2);
            if (close == std::string::npos) continue;  // titre pas encore fini
            line = p.substr(2, close - 2);
        } else {
            size_t e = sentenceEnd(p);
            size_t nl = p.find('\n');
            if (e == std::string::npos && nl == std::string::npos && p.size() < 25) continue;  // trop tôt pour en dire quelque chose
            size_t cut = std::min(e == std::string::npos ? p.size() : e + 1, nl == std::string::npos ? p.size() : nl);
            line = p.substr(0, cut);
        }
        // Sans Markdown ni ponctuation finale « : ».
        std::string clean;
        for (size_t k = 0; k < line.size(); ++k) {
            if (line[k] == '*' || line[k] == '`' || line[k] == '#') continue;
            clean += line[k];
        }
        clean = util::trim(clean);
        while (!clean.empty() && clean.back() == ':') clean.pop_back();
        if (clean.empty()) continue;
        if (paragraph) *paragraph = i;
        return clean.size() > maxLen ? util::truncateUtf8(clean, maxLen) : clean;
    }
    return {};
}

// Le JSON de la réponse : le dernier bloc ```json, sinon du premier « { » au dernier « } ».
static std::string extractJson(const std::string& text) {
    size_t at = text.rfind("```json");
    if (at != std::string::npos) {
        size_t start = text.find('\n', at);
        size_t end = start == std::string::npos ? std::string::npos : text.find("```", start);
        if (start != std::string::npos && end != std::string::npos) return text.substr(start + 1, end - start - 1);
    }
    size_t a = text.find('{'), b = text.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b < a) return {};
    return text.substr(a, b - a + 1);
}

// Caractère interdit dans un nom de dossier (Windows) ?
static bool hasForbidden(const std::string& name) {
    for (char c : name)
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' ||
            (unsigned char)c < 32)
            return true;
    return false;
}

static DesignAgent agentFromJson(const json& a) {
    DesignAgent ag;
    ag.name = cleanAgentName(str(a, "name"));
    ag.mission = str(a, "mission");
    ag.role = str(a, "role");
    std::string m = lower(str(a, "model")), e = lower(str(a, "effort"));
    if (!m.empty()) ag.model = m;
    if (!e.empty()) ag.effort = e;
    ag.browser = a.is_object() && a.value("browser", false);
    for (auto& n : strList(a, "leads")) ag.leads.push_back(cleanAgentName(n));
    if (ag.leads.empty())
        for (auto& n : strList(a, "dirige")) ag.leads.push_back(cleanAgentName(n));
    if (ag.mission.empty() && !ag.role.empty()) ag.mission = util::firstLine(ag.role, 120);
    return ag;
}

ProjectDesign designFromJson(const json& d) {
    ProjectDesign out;
    if (!d.is_object()) return out;
    {
        std::string k = lower(str(d, "kind"));
        ProjectKind pk = projectKindFromId(k);
        out.kind = pk == ProjectKind::Question || k.empty() ? "software" : (pk == ProjectKind::Auto ? "hybrid" : k);
        if (pk == ProjectKind::Auto && k != "auto") out.kind = "software";  // valeur inconnue : comme avant les types
    }
    out.name = cleanAgentName(str(d, "name"));
    out.summary = str(d, "summary");
    out.stack = strList(d, "stack");
    out.objective = str(d, "objective");
    out.milestones = strList(d, "milestones");
    out.conventions = str(d, "conventions");
    std::string b = lower(str(d, "budget"));
    if (b == "low" || b == "medium" || b == "high" || b == "max") out.budget = b;
    out.visualChecks = d.value("visualChecks", true);
    out.economyMode = economyModeId(economyModeFromId(str(d, "economyMode")));
    if (d.contains("agents") && d["agents"].is_array())
        for (auto& a : d["agents"]) {
            DesignAgent ag = agentFromJson(a);
            if (ag.name.empty()) continue;
            // Noms en double : suffixe, pour ne pas fusionner deux thèmes
            std::string base = ag.name;
            for (int n = 2;; ++n) {
                bool taken = false;
                for (auto& x : out.agents)
                    if (lower(x.name) == lower(ag.name)) taken = true;
                if (!taken) break;
                ag.name = base + " " + std::to_string(n);
            }
            out.agents.push_back(std::move(ag));
        }
    return out;
}

DesignResponse parseDesignResponse(const std::string& text) {
    DesignResponse r;
    std::string js = extractJson(text);
    if (js.empty()) {
        r.error = "La réponse ne contient pas de JSON.";
        return r;
    }
    json j = json::parse(js, nullptr, false);
    if (!j.is_object()) {
        r.error = "JSON invalide dans la réponse.";
        return r;
    }
    if (j.contains("design") && j["design"].is_object()) {
        r.design = designFromJson(j["design"]);
        r.hasDesign = true;
        r.ok = !r.design.empty();
        if (!r.ok) r.error = "Conception vide.";
        return r;
    }
    if (j.contains("questions") && j["questions"].is_array()) {
        for (auto& q : j["questions"]) {
            DesignQuestion dq = questionFromJson(q);
            if (dq.question.empty()) continue;
            dq.choice = dq.options.empty() ? -2 : std::clamp(dq.recommended, 0, (int)dq.options.size() - 1);
            r.questions.push_back(std::move(dq));
        }
        r.ok = !r.questions.empty();
        if (!r.ok) r.error = "Questions vides.";
        return r;
    }
    // Conception sans enveloppe « design »
    if (j.contains("agents")) {
        r.design = designFromJson(j);
        r.hasDesign = r.ok = !r.design.empty();
        return r;
    }
    r.error = "Réponse inattendue (ni « design » ni « questions »).";
    return r;
}

DesignCheck checkDesign(const ProjectDesign& d) {
    DesignCheck c;
    if (util::trim(d.name).empty()) c.errors.push_back("Le projet n'a pas de nom.");
    if (hasForbidden(d.name))
        c.errors.push_back("Le nom du projet contient des caractères interdits (/ \\ : * ? \" < > |).");
    if (util::trim(d.objective).empty()) c.errors.push_back("L'objectif de l'orchestrateur est vide.");
    if (d.agents.empty()) c.errors.push_back("L'équipe n'a aucun agent.");
    for (size_t i = 0; i < d.agents.size(); ++i) {
        const auto& a = d.agents[i];
        if (util::trim(a.name).empty()) {
            c.errors.push_back("L'agent n° " + std::to_string(i + 1) + " n'a pas de nom.");
            continue;
        }
        if (hasForbidden(a.name))
            c.errors.push_back("« " + a.name + " » : caractères interdits dans le nom.");
        for (size_t k = 0; k < i; ++k)
            if (lower(util::trim(d.agents[k].name)) == lower(util::trim(a.name)))
                c.errors.push_back("Deux agents s'appellent « " + a.name + " ».");
        if (util::trim(a.role).empty()) c.warnings.push_back("« " + a.name + " » n'a pas de fiche de rôle : il ne saura pas ce qu'il possède.");
    }
    // Super agents : sous-équipe d'agents existants, ordinaires, chacun dirigé par un seul super agent.
    std::vector<std::string> led;
    for (const auto& a : d.agents) {
        if (a.leads.empty()) continue;
        for (const auto& m : a.leads) {
            const DesignAgent* member = nullptr;
            for (const auto& b : d.agents)
                if (lower(b.name) == lower(m)) member = &b;
            if (!member)
                c.errors.push_back("Chef d'équipe « " + a.name + " » : « " + m + " » n'est pas un agent de l'équipe.");
            else if (lower(member->name) == lower(a.name))
                c.errors.push_back("Chef d'équipe « " + a.name + " » : il ne peut pas se diriger lui-même.");
            else if (!member->leads.empty())
                c.errors.push_back("Chef d'équipe « " + a.name + " » : « " + m + " » est lui-même un chef d'équipe (un seul niveau).");
            else if (std::find(led.begin(), led.end(), lower(m)) != led.end())
                c.errors.push_back("« " + m + " » est dirigé par deux chefs d'équipe.");
            else
                led.push_back(lower(m));
        }
        if (a.leads.size() < 2)
            c.warnings.push_back("Chef d'équipe « " + a.name + " » : pour un seul agent, l'orchestrateur peut lui confier le travail directement.");
    }
    if (!led.empty() && d.agents.size() < 6)
        c.warnings.push_back("Chef d'équipe dans une petite équipe : il ajoute une conversation et un tour de plus pour peu de gain.");
    if (d.agents.size() == 1) c.warnings.push_back("Un seul agent : l'orchestrateur n'aura rien à paralléliser.");
    if (d.agents.size() > 10) c.warnings.push_back("Plus de 10 agents : beaucoup de coordination et de contexte fixe.");
    if (d.milestones.empty()) c.warnings.push_back("Aucun jalon : l'orchestrateur devra découper seul.");
    return c;
}

std::string projectNotes(const ProjectDesign& d) {
    ProjectKind k = projectKindFromId(d.kind);
    std::string n = std::string("Type : ") + projectKindInfo(k).label + ".\n\n" + util::trim(d.summary) + "\n";
    if (!d.stack.empty()) {
        n += k == ProjectKind::Software ? "\n## Pile\n" : "\n## Outils\n";
        for (auto& s : d.stack) n += "- " + s + "\n";
    }
    if (!util::trim(d.conventions).empty()) n += "\n## Conventions\n" + util::trim(d.conventions) + "\n";
    if (!d.milestones.empty()) {
        n += "\n## Jalons\n";
        for (size_t i = 0; i < d.milestones.size(); ++i) n += std::to_string(i + 1) + ". " + d.milestones[i] + "\n";
    }
    n += "\n(Conçu avec le Designer de ClaudeDesk.)\n";
    return n;
}

std::string agentNotes(const DesignAgent& a) {
    // La première phrase sert de résumé à l'orchestrateur (liste des agents) : mission + modèle conseillé.
    std::string n = util::trim(a.mission);
    if (!n.empty() && n.back() != '.' && n.back() != '!' && n.back() != '?') n += ".";
    n += " Modèle conseillé : " + a.model + (a.effort.empty() ? "" : ", effort " + a.effort) + ".";
    if (!a.leads.empty()) {
        std::string team;
        for (auto& m : a.leads) team += (team.empty() ? "" : ", ") + m;
        n += " Super agent : dirige " + team + ".";
    }
    n += "\n\n";
    n += util::trim(a.role) + "\n";
    return n;
}

static std::string slugFile(const std::string& name) {
    std::string s = util::sanitizeFileName(name);
    std::replace(s.begin(), s.end(), ' ', '-');
    return s.empty() ? "agent" : s;
}

std::vector<ScaffoldFile> scaffoldFiles(const ProjectDesign& d, bool claudeMd, bool plan, bool agentDocs) {
    std::vector<ScaffoldFile> v;
    ProjectKind kind = projectKindFromId(d.kind);
    if (claudeMd) {
        std::string c = "# " + d.name + "\n\n" + util::trim(d.summary) + "\n";
        if (kind != ProjectKind::Software) {
            std::string hint = conversationKindHint(kind);
            if (!hint.empty()) c += "\n## Méthode\n" + hint + "\n";
        }
        if (!d.stack.empty()) {
            c += kind == ProjectKind::Software ? "\n## Pile\n" : "\n## Outils\n";
            for (auto& s : d.stack) c += "- " + s + "\n";
        }
        if (!util::trim(d.conventions).empty()) c += "\n## Conventions\n" + util::trim(d.conventions) + "\n";
        c += std::string("\n## Équipe (orchestrateur ClaudeDesk)\n"
                         "Le travail est réparti entre des agents qui possèdent chacun une partie du ") +
             projectFolderWord(kind) +
             " ; ne modifie pas ce qui appartient à un autre agent sans que la tâche le demande. Fiches détaillées : "
             "`docs/agents/`.\n\n"
             "| Agent | Mission |\n|---|---|\n";
        for (auto& a : d.agents) {
            std::string m = a.mission;
            if (!a.leads.empty()) {
                std::string team;
                for (auto& x : a.leads) team += (team.empty() ? "" : ", ") + x;
                m += " (super agent : dirige " + team + ")";
            }
            c += "| " + a.name + " | " + m + " |\n";
        }
        if (plan) c += "\nPlan et jalons : `docs/PLAN.md`.\n";
        if (d.visualChecks) c += "\n## Captures\nLes captures de vérification visuelle vont dans `_captures/` (ignoré par git).\n";
        v.push_back({"CLAUDE.md", c});
    }
    if (plan) {
        std::string p = "# Plan — " + d.name + "\n\n## Objectif\n" + util::trim(d.objective) + "\n";
        if (!d.milestones.empty()) {
            p += "\n## Jalons\n";
            for (size_t i = 0; i < d.milestones.size(); ++i) p += std::to_string(i + 1) + ". " + d.milestones[i] + "\n";
        }
        v.push_back({"docs/PLAN.md", p});
    }
    if (agentDocs)
        for (auto& a : d.agents)
            v.push_back({"docs/agents/" + slugFile(a.name) + ".md", "# " + a.name + "\n\n" + agentNotes(a)});
    // Modes d'économie (logiciel) : emplacements des tests figés et cachés, vérifiés par ClaudeDesk (Verifier).
    if (economyModeFromId(d.economyMode) != EconomyMode::Standard && kind == ProjectKind::Software) {
        v.push_back({"tests/README.md", R"MD(# Tests

Tests unitaires du projet, lancés par `ctest`. **Figés** : seul l'agent chargé des tests les écrit ; aucun autre
exécutant (agents Claude, modèle local) ne peut les modifier — ClaudeDesk compare leurs empreintes avant et après
chaque tentative, et rejette toute modification.
)MD"});
        v.push_back({".claudedesk/acceptance/CMakeLists.txt", R"CM(# Tests d'acceptation cachés (ClaudeDesk, modes slow / ultra low).
# Un fichier .cpp par test, avec main() (code de retour non nul = échec), compilé contre les sources du projet.
# ClaudeDesk configure ce dossier avec -DPROJECT_DIR=<dossier du projet> ; les exécutants ne voient que le nom
# des tests en échec, jamais leur contenu.
cmake_minimum_required(VERSION 3.20)
project(acceptance CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT DEFINED PROJECT_DIR)
    message(FATAL_ERROR "PROJECT_DIR manquant : -DPROJECT_DIR=<dossier du projet>")
endif()
file(TO_CMAKE_PATH "${PROJECT_DIR}" PROJECT_DIR)  # C:\x\y -> C:/x/y (glob et filtre ci-dessous)
enable_testing()
file(GLOB_RECURSE ACC_SOURCES CONFIGURE_DEPENDS "${PROJECT_DIR}/src/*.cpp")
list(FILTER ACC_SOURCES EXCLUDE REGEX "/main\\.cpp$")
file(GLOB ACC_TESTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
foreach(t ${ACC_TESTS})
    get_filename_component(n ${t} NAME_WE)
    add_executable(${n} ${t} ${ACC_SOURCES})
    target_include_directories(${n} PRIVATE "${PROJECT_DIR}/src" "${PROJECT_DIR}/include")
    add_test(NAME ${n} COMMAND ${n})
endforeach()
)CM"});
        v.push_back({".gitignore", "build/\n.claudedesk/build/\n_captures/\n"});
    }
    return v;
}

BudgetPreset budgetPresetFromName(const std::string& n) {
    if (n == "low") return BudgetPreset::Low;
    if (n == "high") return BudgetPreset::High;
    if (n == "max") return BudgetPreset::Max;
    return BudgetPreset::Medium;
}

const char* budgetName(BudgetPreset p) {
    switch (p) {
        case BudgetPreset::Low: return "low";
        case BudgetPreset::High: return "high";
        case BudgetPreset::Max: return "max";
        default: return "medium";
    }
}

void applyDesign(const ProjectDesign& d, OrchestratorSettings& s) {
    applyBudgetPreset(s, budgetPresetFromName(d.budget));
    s.autoLead = true;  // comme un projet neuf : enregistré à faux, il vaudrait « Équipe complète », 2 à 6 fois plus chère
    std::string o = util::trim(d.objective);
    if (!d.milestones.empty()) {
        o += "\n\nJalons, dans l'ordre :\n";
        for (size_t i = 0; i < d.milestones.size(); ++i) o += std::to_string(i + 1) + ". " + d.milestones[i] + "\n";
    }
    s.setRunObjective(false, util::trim(o));
    s.projectKind = d.kind.empty() ? "software" : d.kind;
    s.visualChecks = d.visualChecks;
    s.browserAgents.clear();
    for (auto& a : d.agents)
        if (a.browser) s.browserAgents.push_back(a.name);
    s.superAgents.clear();
    for (auto& a : d.agents)
        if (!a.leads.empty()) {
            SuperAgentDef def{a.name, {}};
            for (auto& m : a.leads)  // nom exact de l'agent de l'équipe (casse comprise)
                for (auto& b : d.agents)
                    if (lower(b.name) == lower(m) && b.leads.empty()) def.team.push_back(b.name);
            if (!def.team.empty()) s.superAgents.push_back(std::move(def));
        }
    // Mode d'économie choisi dans le Designer ; vérification par défaut (tests/ figés, .claudedesk/acceptance/ cachés).
    s.setEconomyMode(economyModeFromId(d.economyMode));
}

json toJson(const ProjectDesign& d) {
    json agents = json::array();
    for (auto& a : d.agents)
    {
        agents.push_back({{"name", a.name},   {"mission", a.mission}, {"role", a.role},
                          {"model", a.model}, {"effort", a.effort},   {"browser", a.browser}});
        if (!a.leads.empty()) agents.back()["leads"] = a.leads;
    }
    return {{"kind", d.kind},       {"name", d.name},               {"summary", d.summary},         {"stack", d.stack},
            {"objective", d.objective}, {"milestones", d.milestones}, {"conventions", d.conventions},
            {"budget", d.budget},   {"visualChecks", d.visualChecks}, {"economyMode", d.economyMode}, {"agents", agents}};
}

json toJson(const DesignQuestion& q) {
    return {{"question", q.question}, {"why", q.why},     {"options", q.options},
            {"recommended", q.recommended}, {"choice", q.choice}, {"other", q.other}};
}

DesignQuestion questionFromJson(const json& j) {
    DesignQuestion q;
    if (!j.is_object()) return q;
    q.question = str(j, "question");
    q.why = str(j, "why");
    q.options = strList(j, "options");
    q.recommended = j.contains("recommended") && j["recommended"].is_number_integer() ? j["recommended"].get<int>() : 0;
    q.choice = j.contains("choice") && j["choice"].is_number_integer() ? j["choice"].get<int>() : -1;
    q.other = j.value("other", "");
    return q;
}

json DesignerDraft::toJson() const {
    json qs = json::array(), ans = json::array(), hist = json::array();
    for (auto& q : questions) qs.push_back(claude::toJson(q));
    for (auto& q : req.answered) ans.push_back(claude::toJson(q));
    for (auto& h : history) hist.push_back(claude::toJson(h));
    return {{"step", step},
            {"request",
             {{"kind", req.kind}, {"description", req.description}, {"folder", req.folder}, {"analyzeFolder", req.analyzeFolder},
              {"tech", req.tech}, {"constraints", req.constraints}, {"teamSize", req.teamSize}, {"budget", req.budget},
              {"economyMode", req.economyMode}, {"allowQuestions", req.allowQuestions}, {"answered", ans}, {"clarifications", req.clarifications}}},
            {"questions", qs},
            {"design", claude::toJson(design)},
            {"history", hist},
            {"feedback", feedback},
            {"model", model},
            {"effort", effort},
            {"permissionMode", permissionMode},
            {"cwd", cwd},
            {"writeClaudeMd", writeClaudeMd},
            {"writePlan", writePlan},
            {"writeAgentDocs", writeAgentDocs},
            {"openOrchestrator", openOrchestrator},
            {"startNow", startNow},
            {"targetProject", targetProject},
            {"createdProject", createdProject},
            {"lastCostUsd", lastCostUsd},
            {"totalCostUsd", totalCostUsd}};
}

void DesignerDraft::fromJson(const json& j) {
    if (!j.is_object()) return;
    step = std::clamp(j.value("step", 0), 0, 3);
    if (j.contains("request") && j["request"].is_object()) {
        const json& r = j["request"];
        req.kind = r.value("kind", "auto");
        req.description = r.value("description", "");
        req.folder = r.value("folder", "");
        req.analyzeFolder = r.value("analyzeFolder", false);
        req.tech = r.value("tech", "");
        req.constraints = r.value("constraints", "");
        req.teamSize = std::clamp(r.value("teamSize", 0), 0, 3);
        req.budget = r.value("budget", "medium");
        req.economyMode = economyModeId(economyModeFromId(r.value("economyMode", "standard")));
        req.allowQuestions = r.value("allowQuestions", true);
        req.answered.clear();
        for (auto& q : r.value("answered", json::array())) req.answered.push_back(questionFromJson(q));
        req.clarifications = r.value("clarifications", "");
    }
    questions.clear();
    for (auto& q : j.value("questions", json::array())) questions.push_back(questionFromJson(q));
    design = designFromJson(j.value("design", json::object()));
    history.clear();
    for (auto& h : j.value("history", json::array())) history.push_back(designFromJson(h));
    feedback = j.value("feedback", "");
    model = j.value("model", model);
    effort = j.value("effort", effort);
    permissionMode = j.value("permissionMode", permissionMode);
    cwd = j.value("cwd", "");
    writeClaudeMd = j.value("writeClaudeMd", true);
    writePlan = j.value("writePlan", true);
    writeAgentDocs = j.value("writeAgentDocs", true);
    openOrchestrator = j.value("openOrchestrator", true);
    startNow = j.value("startNow", false);
    targetProject = j.value("targetProject", "");
    createdProject = j.value("createdProject", "");
    lastCostUsd = j.value("lastCostUsd", 0.0);
    totalCostUsd = j.value("totalCostUsd", lastCostUsd);
    if (step == 1 && questions.empty()) step = 0;
    if (step >= 2 && design.empty()) step = 0;
}

ProjectDesign demoDesign(ProjectKind kind) {
    ProjectDesign d;
    if (kind == ProjectKind::Document) {
        d.kind = "document";
        d.name = "Audit sécurité Atelier Martin";
        d.summary = "Audit de la sécurité informatique d'une PME de 20 personnes (atelier de menuiserie) : état des lieux, "
                    "risques classés et plan d'action chiffré, pour le gérant qui n'est pas informaticien. Choix faits : "
                    "rapport Word d'une quinzaine de pages, résumé d'une page en tête.";
        d.stack = {"Markdown", "Tableaux de risques", "Export Word (pandoc)"};
        d.objective = "Livrer le rapport d'audit (rapport.md et rapport.docx) : résumé pour le gérant, constats par "
                      "domaine (postes, sauvegardes, messagerie, réseau, accès), risques classés par gravité, "
                      "recommandations priorisées avec coût et délai. Critères : chaque constat s'appuie sur un document "
                      "ou une réponse au questionnaire ; relecture croisée faite ; vocabulaire accessible.";
        d.milestones = {"Plan du rapport et questionnaire validés par l'humain", "Constats par domaine, sourcés",
                        "Analyse des risques (gravité × probabilité)", "Recommandations chiffrées et priorisées",
                        "Rédaction finale, relecture et export Word"};
        d.conventions = "- Public : le gérant (non technicien) — phrases courtes, jargon expliqué\n"
                        "- Chaque constat cite sa source (document fourni, réponse au questionnaire)\n"
                        "- Sections dans `sections/`, assemblées dans `rapport.md`";
        d.budget = "medium";
        d.visualChecks = false;
        d.agents = {
            {"01 Collecte", "Rassemble les informations : documents fournis, questionnaire, inventaire.",
             "## Mission\nRéunir les faits.\n\n## Possède\n- `sources/`, `questionnaire.md`\n\n## Frontières\nNe "
             "rédige pas le rapport.\n\n## Vérifications\nChaque fait noté avec sa source.",
             "sonnet", "medium", false},
            {"02 Analyse", "Constats et risques par domaine, avec leur gravité.",
             "## Mission\nTransformer les faits en constats et risques.\n\n## Possède\n- `sections/constats-*.md`, "
             "`risques.md`\n\n## Vérifications\nChaque risque relié à au moins un constat sourcé.",
             "opus", "medium", false},
            {"03 Rédaction", "Rapport final clair pour le gérant, résumé et export Word.",
             "## Mission\nRédiger et assembler.\n\n## Possède\n- `rapport.md`, `sections/resume.md`, "
             "`sections/recommandations.md`\n\n## Vérifications\nPlan respecté, export Word ouvert sans erreur.",
             "sonnet", "medium", false},
            {"04 Relecture", "Relecture critique : exactitude, sources, clarté, cohérence.",
             "## Mission\nRelire comme le gérant et comme un auditeur.\n\n## Possède\n- `relecture.md`\n\n"
             "## Frontières\nSignale, ne réécrit pas les sections des autres.\n\n## Vérifications\nListe des "
             "points corrigés ou ouverts.",
             "sonnet", "high", false},
        };
        return d;
    }
    d.kind = "software";
    d.name = "Carnet de recettes";
    d.summary = "Application web de gestion de recettes : saisie, recherche par ingrédient, liste de courses générée "
                "pour la semaine. Choix faits : front React + Vite, API Node/Express, base SQLite (un seul utilisateur).";
    d.stack = {"TypeScript", "React + Vite", "Node.js / Express", "SQLite", "Vitest", "Playwright"};
    d.objective = "Livrer une application utilisable localement (npm run dev) : créer, modifier et rechercher des "
                  "recettes, planifier la semaine et obtenir la liste de courses agrégée. Critères : tests unitaires et "
                  "de bout en bout au vert, captures des trois écrans principaux. L'essentiel d'abord : la saisie et la "
                  "recherche, puis la planification.";
    d.milestones = {"Squelette du dépôt, build et tests qui tournent", "API des recettes (CRUD + recherche) testée",
                    "Écrans Recettes et Recherche", "Planning de la semaine et liste de courses",
                    "Tests de bout en bout et finitions visuelles"};
    d.conventions = "- `npm run build` et `npm test` doivent passer avant chaque compte rendu\n- Textes de l'interface en français\n"
                    "- Un composant React par fichier, CSS modules";
    d.budget = "medium";
    d.agents = {
        {"01 Fondations", "Dépôt, outillage, build, tests et intégration continue.",
         "## Mission\nMettre en place et garder sain le socle du dépôt.\n\n## Possède\n- `package.json`, configs (Vite, "
         "TS, ESLint, Vitest, Playwright)\n- `.github/`\n\n## Frontières\nNe touche pas au code applicatif (`server/`, "
         "`web/`).\n\n## Vérifications\n`npm run build && npm test`",
         "sonnet", "medium", false},
        {"02 API", "API Express et base SQLite : modèles, routes, recherche par ingrédient.",
         "## Mission\nConcevoir et implémenter l'API.\n\n## Possède\n- `server/`\n\n## Frontières\nLe front consomme "
         "l'API via `web/src/api.ts` (appartient à 03 Interface).\n\n## Vérifications\n`npm test -- server`",
         "sonnet", "medium", false},
        {"03 Interface", "Écrans React : recettes, recherche, planning, liste de courses.",
         "## Mission\nConstruire l'interface.\n\n## Possède\n- `web/`\n\n## Frontières\nN'écrit pas dans `server/`.\n\n"
         "## Vérifications\n`npm test -- web` et une capture de chaque écran modifié dans `_captures/`.",
         "sonnet", "medium", false},
        {"04 Recette", "Tests de bout en bout et vérification visuelle dans le navigateur.",
         "## Mission\nVérifier l'application comme un utilisateur.\n\n## Possède\n- `e2e/`\n\n## Frontières\nSignale "
         "les défauts dans son compte rendu, ne corrige pas le code des autres.\n\n## Vérifications\n`npx playwright "
         "test`, captures dans `_captures/`.",
         "haiku", "medium", true},
    };
    return d;
}

}  // namespace claude
