#include "claude/LocalTask.h"

#include <regex>

#include <algorithm>
#include <filesystem>

#include "claude/Verifier.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace claude {

using nlohmann::json;

namespace {

std::vector<std::string> strList(const json& j, const char* key) {
    std::vector<std::string> out;
    if (!j.contains(key)) return out;
    const json& v = j[key];
    if (v.is_string()) {
        if (!util::trim(v.get<std::string>()).empty()) out.push_back(util::trim(v.get<std::string>()));
    } else if (v.is_array()) {
        for (auto& x : v)
            if (x.is_string() && !util::trim(x.get<std::string>()).empty()) out.push_back(util::trim(x.get<std::string>()));
    }
    return out;
}

std::string str(const json& j, std::initializer_list<const char*> keys) {
    for (const char* k : keys)
        if (j.contains(k) && j[k].is_string()) return util::trim(j[k].get<std::string>());
    return {};
}

std::string norm(std::string p) {
    std::replace(p.begin(), p.end(), '\\', '/');
    while (p.rfind("./", 0) == 0) p.erase(0, 2);
    return p;
}

bool safeRel(const std::string& p) {
    if (p.empty() || p.front() == '/' || p.find(':') != std::string::npos) return false;
    return p != ".." && p.rfind("../", 0) != 0 && p.find("/../") == std::string::npos &&
           (p.size() < 3 || p.compare(p.size() - 3, 3, "/..") != 0);
}

// Premier objet JSON équilibré du texte.
json firstObject(const std::string& text) {
    for (size_t pos = text.find('{'); pos != std::string::npos; pos = text.find('{', pos + 1)) {
        int depth = 0;
        bool inStr = false, esc = false;
        for (size_t i = pos; i < text.size(); ++i) {
            char c = text[i];
            if (inStr) {
                if (esc) esc = false;
                else if (c == '\\') esc = true;
                else if (c == '"') inStr = false;
            } else if (c == '"') {
                inStr = true;
            } else if (c == '{') {
                ++depth;
            } else if (c == '}' && --depth == 0) {
                json j = json::parse(text.substr(pos, i - pos + 1), nullptr, false);
                if (j.is_object()) return j;
                break;
            }
        }
    }
    return json();
}

}  // namespace

json LocalTask::toJson() const {
    json j = {{"id", id},       {"type", type},         {"goal", goal},           {"write", write},
              {"read", read},   {"frozen", frozen},     {"criterion", criterion}, {"depends_on", dependsOn}};
    if (!agent.empty()) j["agent"] = agent;
    if (!interfaceText.empty()) j["interface"] = interfaceText;
    if (!tests.empty()) j["tests"] = tests;
    return j;
}

LocalTask LocalTask::fromJson(const json& j) {
    LocalTask t;
    if (!j.is_object()) return t;
    t.id = str(j, {"id", "task_id"});
    t.type = str(j, {"type", "task_type"});
    t.agent = str(j, {"agent"});
    t.goal = str(j, {"goal", "objectif", "description"});
    t.interfaceText = str(j, {"interface", "contract", "contrat"});
    t.write = strList(j, "write");
    if (t.write.empty()) t.write = strList(j, "files");
    t.read = strList(j, "read");
    if (t.read.empty()) t.read = strList(j, "context");
    t.frozen = strList(j, "frozen");
    t.criterion = str(j, {"criterion", "critere", "done_when"});
    t.dependsOn = strList(j, "depends_on");
    t.tests = str(j, {"tests", "test_filter", "tests_regex"});
    for (auto* v : {&t.write, &t.read, &t.frozen})
        for (auto& p : *v) p = norm(p);
    return t;
}

bool parseLocalTask(const std::string& body, LocalTask& out, std::string& error) {
    json j = firstObject(body);
    if (!j.is_object()) {
        error = "bloc @@TACHE_LOCALE sans objet JSON valide";
        return false;
    }
    out = LocalTask::fromJson(j);
    out.raw = util::trim(body);
    return true;
}

std::vector<std::string> validateLocalTask(LocalTask& t, const LocalModesSettings& modes, const LocalTaskContext& ctx) {
    std::vector<std::string> e;
    if (t.id.empty()) e.push_back("« id » manquant");
    else if (ctx.taskTypes.count(t.id)) e.push_back("identifiant déjà utilisé : « " + t.id + " » (une nouvelle tentative = un nouvel id)");
    if (!isLocalTaskType(t.type)) {
        std::string list;
        for (auto& x : localTaskTypes()) list += (list.empty() ? "" : ", ") + x;
        e.push_back("type inconnu « " + t.type + " » (" + list + ")");
    }
    if (t.goal.empty()) e.push_back("« goal » manquant : ce qu'il faut faire");
    if (!t.tests.empty()) {
        try {
            std::regex re(t.tests);
        } catch (const std::regex_error&) {
            e.push_back("« tests » n'est pas une expression régulière valide : " + t.tests);
        }
    }
    if (t.criterion.empty())
        e.push_back("« criterion » manquant : un critère de fin OBJECTIF (tests nommés, compilation) est obligatoire");
    if (t.write.empty()) e.push_back("« write » vide : liste des fichiers à écrire");

    if (t.frozen.empty() && !t.isTestWriting()) t.frozen = modes.verification.frozenPaths;
    const std::string hidden = norm(modes.verification.hiddenTestsDir);
    for (auto& w : t.write) {
        if (!safeRel(w)) {
            e.push_back("chemin refusé (absolu ou « .. ») : " + w);
            continue;
        }
        if (t.isTestWriting()) continue;  // la tâche write_tests écrit justement les tests figés et cachés
        if (isUnderFrozen(w, t.frozen)) e.push_back("« " + w + " » est figé (tests) : une tâche d'implémentation ne l'écrit pas");
        if (!hidden.empty() && isUnderFrozen(w, {hidden})) e.push_back("« " + w + " » est dans les tests cachés");
    }
    for (auto& r : t.read)
        if (!safeRel(r)) e.push_back("chemin refusé (absolu ou « .. ») : " + r);

    for (auto& d : t.dependsOn)
        if (!ctx.taskTypes.count(d)) e.push_back("dépendance inconnue : « " + d + " »");

    if (!t.isTestWriting() && t.type != "visual_check" && isLocalTaskType(t.type)) {
        // Ordre imposé : les tests avant l'implémentation.
        bool testsReady = ctx.frozenTestsExist;
        for (auto& d : t.dependsOn) {
            auto it = ctx.taskTypes.find(d);
            if (it != ctx.taskTypes.end() && it->second == "write_tests") testsReady = true;
        }
        if (!testsReady)
            e.push_back("pas de tests pour vérifier cette tâche : émets d'abord une tâche write_tests (agent Claude) et "
                        "cite-la dans « depends_on »");
    }
    if (t.isTestWriting() && t.agent.empty() && !ctx.agents.empty())
        e.push_back("« agent » manquant : une tâche write_tests est confiée à un agent Claude de l'équipe");
    if (!t.agent.empty() && !ctx.agents.empty()) {
        bool known = false;
        for (auto& a : ctx.agents)
            if (util::toLower(a) == util::toLower(t.agent) || util::startsWith(util::toLower(a), util::toLower(t.agent)))
                known = true;
        if (!known) e.push_back("agent inconnu : « " + t.agent + " »");
    }
    return e;
}

bool frozenTestsExist(const std::string& projectDir, const std::vector<std::string>& frozenPaths) {
    return !projectDir.empty() && !hashFrozen(projectDir, frozenPaths).empty();
}

std::string localTaskAgentMessage(const LocalTask& t, const LocalModesSettings& modes) {
    auto list = [](const std::vector<std::string>& v) {
        std::string s;
        for (auto& x : v) s += "- `" + x + "`\n";
        return s;
    };
    std::string m = "**Tâche " + t.id + "** (" + t.type + ")\n\n" + t.goal + "\n";
    if (!t.interfaceText.empty()) m += "\n**Interface et contrat (à respecter exactement)**\n" + t.interfaceText + "\n";
    m += "\n**Fichiers à écrire**\n" + list(t.write);
    if (!t.read.empty()) m += "\n**Contexte utile**\n" + list(t.read);
    if (t.isTestWriting()) {
        m += "\n**Tests d'abord** : ces tests serviront à vérifier automatiquement un exécutant moins fiable (modèle "
             "local). Écris l'interface (en-têtes), des tests visibles qui couvrent le contrat, et des tests d'acceptation "
             "CACHÉS dans `" + modes.verification.hiddenTestsDir + "` : un CMakeLists.txt autonome (projet CMake avec "
             "enable_testing) qui compile ces tests contre les sources du projet via la variable PROJECT_DIR, et les "
             "déclare avec add_test. Les tests cachés couvrent les cas limites que les visibles n'annoncent pas. "
             "Vérifie que tout compile (les tests peuvent échouer tant que l'implémentation manque) et ne fournis PAS "
             "l'implémentation.\n";
    } else {
        m += "\n**Tests figés** (ne pas modifier, toute modification est rejetée) :\n" + list(t.frozen);
    }
    m += "\n**Critère de fin** : " + t.criterion + "\n";
    return m;
}

std::string localModesBrainRules(const LocalModesSettings& modes) {
    if (!modes.active()) return {};
    const bool ultra = modes.mode == EconomyMode::UltraLow;
    std::string p = "\n\n## Mode d'économie : ";
    p += ultra ? "ULTRA LOW" : "SLOW";
    p += "\n";
    p += ultra ? "Le travail d'implémentation est fait par un modèle LOCAL (gratuit, lent, moins fiable), avec escalade "
                 "automatique vers Claude en cas d'échec répété. Ton forfait doit durer : découpe finement et vérifiablement.\n"
               : "Une partie des tâches peut être confiée à un modèle LOCAL (gratuit, plus lent) quand c'est rentable ; "
                 "ClaudeDesk décide, tâche par tâche, et revient à Claude en cas d'échec.\n";
    p += R"(
Pour ce travail, émets des tâches typées, une par bloc :
@@TACHE_LOCALE
{"id": "<identifiant unique>", "type": "<type>", "agent": "<agent de l'équipe>",
 "goal": "<quoi faire, précisément>", "interface": "<signatures et contrat à respecter>",
 "write": ["<fichiers à écrire>"], "read": ["<fichiers de contexte utiles>"],
 "criterion": "<critère objectif : tests nommés verts, compilation sans avertissement>",
 "tests": "<regex des noms ctest, visibles ET cachés, qui valident CETTE tâche>",
 "depends_on": ["<id des tâches préalables>"]}
@@FIN
Types : impl_function, impl_module, fix_bug, refactor_local, write_tests, visual_check.

Règles :
1. Tests d'abord. Une tâche `write_tests` (toujours confiée à un agent Claude, jamais au modèle local) écrit
   l'interface (en-têtes), les tests visibles dans `)" + (modes.verification.frozenPaths.empty() ? std::string("tests/") : modes.verification.frozenPaths.front()) +
         R"(` et les tests d'acceptation cachés dans
   `)" + modes.verification.hiddenTestsDir + R"(` (un CMakeLists.txt qui compile ces tests contre les sources du projet, variable
   PROJECT_DIR). Chaque tâche d'implémentation cite ses tests dans `depends_on`.
2. Une tâche = quelques fichiers, un contexte qui tient en ~20 000 jetons, un critère vérifiable par la machine.
   Les tâches indépendantes avancent en parallèle : demande à l'agent de tests de NOMMER les tests par module
   (`test_fixed`, `acc_fixed_*`…) et donne à chaque tâche `tests` (ex. `_fixed`) ; sans `tests`, toute la suite doit
   passer, donc une tâche échoue tant que les autres modules ne sont pas faits. C'est une expression régulière qui
   cherche une SOUS-CHAÎNE : choisis-la sans ambiguïté (`ring` attrape aussi `to_string` ; `_ring` non).
   Un module DENSE (beaucoup de fonctions aux règles fines : arrondis, saturation, analyse de texte) se découpe en
   une tâche par groupe de fonctions, avec des tests nommés par fonction (`_fixed_parse`, `_fixed_mul`…) : le modèle
   local dépasse son contexte ou ses échanges sur un module entier (mesuré : Fixed complet = 3 échecs sur 3).
   Les tests sont FIGÉS : l'exécutant ne peut pas les modifier ; une modification entraîne le rejet.
3. ClaudeDesk vérifie chaque tentative (compilation sans avertissement, tests figés, tests cachés), la fait relire par
   Claude, puis te rend un compte rendu JSON compact : {task_id, status, model, attempts, files_changed, diff_stat,
   failing_checks, summary}. Ne relis pas tout le code : fie-toi aux vérifications, lis seulement en cas de doute.
4. Si une tâche revient « replan », découpe-la autrement (plus petit, interface plus explicite) au lieu de la renvoyer
   telle quelle. Les tâches de conception, d'architecture ou floues restent des @@DELEGUER classiques.
)";
    return p;
}

}  // namespace claude
