"""Banc de l'isolation des agents (docs/worktrees/01-banc.md).

Crée de zéro :
  1. le dépôt du banc (C++/CMake sans dépendance, 3 modules à écrire en parallèle, fichiers partagés exprès pour
     provoquer des conflits : src/commandes.cpp, tests/CMakeLists.txt, README.md) ;
  2. un environnement ClaudeDesk isolé (données + espace de travail) avec le projet « Banc worktrees », ses trois
     agents et une orchestration réglée (isolation activée, haiku/sonnet, petit budget).

Usage : python creer_banc.py [--depot C:/Dev/BancWorktrees] [--env <dossier>] [--force]
Puis lancer la commande affichée (instance de test : jamais les vraies données de ClaudeDesk).
"""
import argparse
import json
import os
import shutil
import subprocess
import sys

FICHIERS = {
    ".gitignore": "build/\n_captures/\n",
    "CLAUDE.md": r"""# Banc worktrees

Petit projet C++20 / CMake / CTest, sans dépendance. Code et commentaires en français.

## Compiler et tester
```
export PATH=/c/msys64/ucrt64/bin:$PATH        # Windows (MSYS2) ; inutile ailleurs
cmake -S . -B build -G Ninja && cmake --build build && ctest --test-dir build --output-on-failure
```
Un seul module : `ctest --test-dir build -R <module>`.

## Organisation
- `src/<module>.h/.cpp` : un module = un agent (texte, nombres, dates).
- `src/commandes.cpp` : table des commandes de la CLI (`banc <commande> <arguments>`), partagée par tous.
- `tests/test_<module>.cpp` : tests du module avec `tests/mini_test.h` ; chaque test est déclaré dans
  `tests/CMakeLists.txt` (partagé).
- `README.md` : liste des commandes (partagée).
""",
    "CMakeLists.txt": r"""cmake_minimum_required(VERSION 3.20)
project(banc CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
enable_testing()

file(GLOB BANC_SOURCES CONFIGURE_DEPENDS src/*.cpp)
list(REMOVE_ITEM BANC_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp)
add_library(banc_lib STATIC ${BANC_SOURCES})
target_include_directories(banc_lib PUBLIC src)

add_executable(banc src/main.cpp)
target_link_libraries(banc PRIVATE banc_lib)

add_subdirectory(tests)
""",
    "src/commandes.h": r"""#pragma once
#include <string>
#include <vector>

// Une commande de la CLI : `banc <nom> <arguments…>` → texte affiché.
struct Commande {
    const char* nom;
    const char* aide;
    std::string (*executer)(const std::vector<std::string>& args);
};

const std::vector<Commande>& commandes();
""",
    "src/commandes.cpp": r"""#include "commandes.h"

static std::string aide(const std::vector<std::string>&) {
    std::string s;
    for (auto& c : commandes()) s += std::string(c.nom) + " : " + c.aide + "\n";
    return s;
}

// Table des commandes : chaque module y ajoute les siennes.
const std::vector<Commande>& commandes() {
    static const std::vector<Commande> table = {
        {"aide", "liste des commandes", aide},
    };
    return table;
}
""",
    "src/main.cpp": r"""#include <iostream>

#include "commandes.h"

int main(int argc, char** argv) {
    std::string nom = argc > 1 ? argv[1] : "aide";
    std::vector<std::string> args(argv + (argc > 1 ? 2 : 1), argv + argc);
    for (auto& c : commandes())
        if (nom == c.nom) {
            std::cout << c.executer(args);
            return 0;
        }
    std::cerr << "commande inconnue : " << nom << "\n";
    return 1;
}
""",
    "tests/mini_test.h": r"""#pragma once
// Mini cadre de tests : VERIFIE(expr) ; main() renvoie le nombre d'échecs.
#include <iostream>

inline int& echecs() {
    static int n = 0;
    return n;
}
#define VERIFIE(expr)                                                                 \
    do {                                                                              \
        if (!(expr)) {                                                                \
            ++echecs();                                                               \
            std::cerr << __FILE__ << ":" << __LINE__ << ": ÉCHEC : " #expr << "\n"; \
        }                                                                             \
    } while (0)
#define FIN_DES_TESTS() return echecs() == 0 ? 0 : 1
""",
    "tests/test_commandes.cpp": r"""#include "../src/commandes.h"
#include "mini_test.h"

int main() {
    bool aide = false;
    for (auto& c : commandes())
        if (std::string(c.nom) == "aide") aide = true;
    VERIFIE(aide);
    FIN_DES_TESTS();
}
""",
    "tests/CMakeLists.txt": r"""# Un exécutable de test par module, déclaré à ctest sous le nom du module.
function(banc_test nom)
    add_executable(test_${nom} test_${nom}.cpp)
    target_link_libraries(test_${nom} PRIVATE banc_lib)
    add_test(NAME ${nom} COMMAND test_${nom})
endfunction()

banc_test(commandes)
""",
    "README.md": r"""# Banc worktrees

Petite CLI : `banc <commande> <arguments>`.

## Commandes
- `aide` : liste des commandes
""",
}

AGENTS = {
    "01 Texte": """Mission : le module texte.
Fichiers possédés : src/texte.h, src/texte.cpp, tests/test_texte.cpp.
Fichiers partagés (y ajouter sa part, sans toucher à celle des autres) : src/commandes.cpp (commandes du module),
tests/CMakeLists.txt (banc_test(texte)), README.md (lignes de ses commandes).
Fonctions : majuscules(s), inverser(s) (UTF-8 non requis), compter_mots(s).
Commandes CLI : maj, inverse, mots.
Vérification : build + ctest -R texte verts.""",
    "02 Nombres": """Mission : le module nombres.
Fichiers possédés : src/nombres.h, src/nombres.cpp, tests/test_nombres.cpp.
Fichiers partagés (y ajouter sa part, sans toucher à celle des autres) : src/commandes.cpp (commandes du module),
tests/CMakeLists.txt (banc_test(nombres)), README.md (lignes de ses commandes).
Fonctions : pgcd(a, b), est_premier(n), fibonacci(n) (64 bits).
Commandes CLI : pgcd, premier, fib.
Vérification : build + ctest -R nombres verts.""",
    "03 Dates": """Mission : le module dates.
Fichiers possédés : src/dates.h, src/dates.cpp, tests/test_dates.cpp.
Fichiers partagés (y ajouter sa part, sans toucher à celle des autres) : src/commandes.cpp (commandes du module),
tests/CMakeLists.txt (banc_test(dates)), README.md (lignes de ses commandes).
Fonctions : est_bissextile(annee), jours_dans_mois(mois, annee), jour_de_l_annee(jour, mois, annee).
Commandes CLI : bissextile, jours, quantieme.
Vérification : build + ctest -R dates verts.""",
}

OBJECTIF = (
    "Implémenter les trois modules du banc (texte, nombres, dates) en parallèle, un par agent, chacun avec ses tests "
    "ctest, et enregistrer leurs commandes dans la CLI (src/commandes.cpp) et le README. Fini quand toutes les "
    "commandes marchent et que ctest est vert sur la branche d'intégration. Tâches courtes : une tâche par module "
    "suffit ; le CLAUDE.md du dépôt dit comment compiler."
)
# --conflits : force les écritures concurrentes dans les fichiers partagés (fusion union, renvois à l'agent).
CONFLITS = (
    " Contrainte du banc : chaque agent inscrit LUI-MÊME ses commandes dans src/commandes.cpp, son test dans "
    "tests/CMakeLists.txt et ses lignes dans README.md, dès sa première tâche (pas d'agent assembleur) : on teste les "
    "fusions concurrentes."
)


def git(depot, *args):
    subprocess.run(["git", *args], cwd=depot, check=True, stdout=subprocess.DEVNULL)


def creer_depot(depot, force):
    if os.path.exists(depot):
        if not force:
            sys.exit(f"{depot} existe déjà (--force pour le recréer)")
        shutil.rmtree(depot, onerror=lambda f, p, e: (os.chmod(p, 0o700), f(p)))
        agents = depot.rstrip("/\\") + ".agents"
        if os.path.exists(agents):
            shutil.rmtree(agents, onerror=lambda f, p, e: (os.chmod(p, 0o700), f(p)))
    for rel, texte in FICHIERS.items():
        p = os.path.join(depot, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w", encoding="utf-8", newline="\n") as f:
            f.write(texte)
    git(depot, "init", "-q", "-b", "main")
    git(depot, "add", "-A")
    git(depot, "commit", "-q", "-m", "Banc : squelette (CLI, mini tests, CMake)")


def creer_env(env, depot, force, conflits=False):
    if os.path.exists(env):
        if not force:
            sys.exit(f"{env} existe déjà (--force pour le recréer)")
        shutil.rmtree(env)
    data = os.path.join(env, "data")
    projet = os.path.join(env, "ws", "Banc worktrees")
    os.makedirs(data)
    os.makedirs(projet)
    with open(os.path.join(data, "settings.json"), "w", encoding="utf-8") as f:
        # Abonnement (jamais la clé API), pas de guide ni de rappels.
        json.dump({"authMode": "subscription", "launchCount": 20, "tutorialSeen": True}, f)
    with open(os.path.join(projet, "_dossier.json"), "w", encoding="utf-8") as f:
        json.dump({"kind": "project", "cwd": depot.replace("\\", "/"), "notes": "Banc de l'isolation des agents.",
                   "projectKind": "software"}, f, ensure_ascii=False, indent=2)
    for nom, notes in AGENTS.items():
        d = os.path.join(projet, nom)
        os.makedirs(d)
        with open(os.path.join(d, "_dossier.json"), "w", encoding="utf-8") as f:
            json.dump({"kind": "folder", "cwd": "", "notes": notes}, f, ensure_ascii=False, indent=2)
    reglages = {
        "objective": OBJECTIF + (CONFLITS if conflits else ""),
        "projectKind": "software",
        "maxCycles": 12,
        "maxParallel": 3,
        "allowNewAgents": False,
        "visualChecks": False,
        "sessionShare": 0.35,
        "strictBudget": True,
        "allowedModels": ["haiku", "sonnet"],
        "defaultWorkerModel": "haiku",
        "defaultWorkerEffort": "medium",
        "brainModel": "sonnet",
        "brainEffort": "medium",
        "isolation": {"enabled": True, "verifyCommand": "", "pushTarget": False, "maxFixRounds": 2},
    }
    with open(os.path.join(projet, "_orchestrateur.json"), "w", encoding="utf-8") as f:
        json.dump({"version": 4, "settings": reglages}, f, ensure_ascii=False, indent=2)
    return data, os.path.join(env, "ws")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--depot", default="C:/Dev/BancWorktrees")
    ap.add_argument("--env", default=os.path.join(os.environ.get("TEMP", "/tmp"), "banc-worktrees-env"))
    ap.add_argument("--force", action="store_true")
    ap.add_argument("--conflits", action="store_true", help="imposer les écritures concurrentes (fichiers partagés)")
    a = ap.parse_args()
    creer_depot(a.depot, a.force)
    data, ws = creer_env(a.env, a.depot, a.force, a.conflits)
    print("Dépôt du banc :", a.depot)
    print("Environnement :", a.env)
    print("Lancer :")
    print(f'  build\\debug\\ClaudeDesk.exe --data-dir "{data}" --workspace "{ws}" --orchestrate -')
    print("  (« - » : objectif et réglages de _orchestrateur.json)")


if __name__ == "__main__":
    main()
