#!/usr/bin/env python3
"""Parcours à vrais clics : vraie application (mac-debug), faux `claude`, données inventées.

    python3 docs/refonte/banc-clics/banc.py             les trois parcours et la preuve d'échec
    python3 docs/refonte/banc-clics/banc.py a c         seulement ceux-là
    python3 docs/refonte/banc-clics/banc.py --captures _captures/refonte

Les clics passent par la file d'événements d'ImGui : ni la souris ni le clavier du système. L'isolement (dossiers
temporaires, faux `claude`) est celui de ../banc-multi/banc.py. Aucun parcours ne clique « Oui, publier ».
"""
import os
import subprocess
import sys

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "banc-multi"))
from banc import Bench, Failure, check, launch  # noqa: E402

SHOTS = None  # dossier des captures (--captures)


def shot(bench, name):
    return [{"pause": 0.5}, {"capture": os.path.join(bench.tmp, name + ".bmp")}, {"pause": 0.5}] if SHOTS else []


def play(bench, steps, *options):
    bench.start(steps + [{"fin": True}], "--size", "1280x800", *options).wait_exit()
    for line in bench.lines():
        check("erreur" not in line, line.get("erreur", ""))
    if SHOTS:
        os.makedirs(SHOTS, exist_ok=True)
        for f in sorted(os.listdir(bench.tmp)):
            if f.endswith(".bmp") and f != "fin.bmp":
                png = os.path.join(SHOTS, "clics-%s.png" % f[:-4])
                subprocess.run(["sips", "-s", "format", "png", "-Z", "1280", os.path.join(bench.tmp, f), "--out", png],
                               check=True, stdout=subprocess.DEVNULL)
    return len([l for l in bench.lines() if "ok" in l or "echec attendu" in l])


def scenario_a():
    """Palette : Ctrl+K, taper, Entrée, la page s'ouvre."""
    b = Bench("clics-a")
    q = {"dans": "##palette"}
    n = play(b, [{"pause": 1}, {"absent": "Modes extrêmes"}, {"touche": "Ctrl+K"}, {"saisir": "configuration"}] +
             shot(b, "a-palette") + [{"touche": "Enter"}, {"voir": "Modes extrêmes"}] + shot(b, "a-page") +
             # Puis à la souris : rouvrir, cliquer la ligne du tableau de bord.
             [{"touche": "Ctrl+K"}, {"saisir": "tableau de bord"}, dict({"cliquer": "Tableau de bord"}, **q),
              {"voir": "Déléguer"}] + shot(b, "a-clic"))
    return b, "%d étapes" % n


def scenario_b():
    """La question d'un orchestrateur, répondue depuis « À vous »."""
    b = Bench("clics-b", Alpha={"question": True, "delai_agent": 1})
    n = play(b, [launch("Alpha"), {"attendre": "Alpha", "jusqua": "question"}, {"pause": 1}] + shot(b, "b-question") +
             [{"cliquer": "Voir"}, {"pause": 1}] + shot(b, "b-volet") +
             [{"cliquer": "Envoyer la réponse", "dans": "##voir", "echec": "grisé", "delai": 1},
              {"cliquer": "##free", "dans": "##voir"}, {"saisir": "Oui, garder le format"},
              {"cliquer": "Envoyer la réponse", "dans": "##voir"}, {"attendre": "Alpha", "jusqua": "termine"}])
    history = b.saved("Alpha").get("qaHistory", [])
    check(history and "Oui, garder le format" in history[-1].get("a", ""), "réponse absente de qaHistory")
    return b, "%d étapes ; « Envoyer » grisé avant la saisie ; réponse dans qaHistory, orchestration finie" % n


def scenario_c():
    """Carte de publication avec un secret : refus, puis seconde confirmation. On s'arrête avant « Oui, publier »."""
    b = Bench("clics-c")
    later, again = "Pas maintenant", "Publier quand même"
    n = play(b, [{"pause": 2}] + shot(b, "c-carte") +
             [{"cliquer": again}, {"voir": "Oui, publier"}] + shot(b, "c-confirmation") +
             [{"cliquer": "Annuler"}, {"absent": "Oui, publier"}, {"cliquer": again}, {"voir": "Oui, publier"},
              {"cliquer": "Annuler"}, {"cliquer": later}, {"voir": "Pas publié : rien n'a été envoyé."}] +
             shot(b, "c-refus"),
             # La demande inventée n'est créée que sur une instance de capture.
             "--panel", "publier:secret", "--screenshot", os.path.join(b.tmp, "fin.bmp"), "--after", "900",
             "--nowait")
    check(not os.path.exists(os.path.join(b.tmp, "depots", "0", ".git")), "un dépôt a été créé")
    return b, "%d étapes ; confirmation demandée deux fois, refus « rien n'a été envoyé » ; rien de publié" % n


def scenario_d():
    """Une demande d'autorisation : ses trois boutons sont visibles ; « Refuser » la fait disparaître."""
    b = Bench("clics-d")
    buttons = ["Autoriser  (Option+A)", "Toujours autoriser  (Option+T)", "Refuser  (Option+R)"]
    n = play(b, [{"pause": 2}] + [{"voir": label} for label in buttons] + shot(b, "d-boutons") +
             [{"cliquer": buttons[2]}, {"absent": buttons[2]}] + shot(b, "d-refus"),
             "--panel", "autorisation", "--screenshot", os.path.join(b.tmp, "fin.bmp"), "--after", "900", "--nowait")
    return b, "%d étapes ; trois boutons visibles ; « Refuser » retire la demande" % n


def scenario_x():
    """Preuve que le banc détecte : un clic impossible fait échouer le scénario."""
    b = Bench("clics-x")
    # D'abord un bouton recouvert par la palette (l'étape réussit parce que le clic échoue), puis un bouton absent.
    b.start([{"pause": 1}, {"touche": "Ctrl+K"}, {"voir": "Tableau de bord"},
             {"cliquer": "Orchestrateur*", "echec": "recouvert", "delai": 1}, {"touche": "Escape"},
             {"cliquer": "Ce bouton n'existe pas", "delai": 2}, {"fin": True}], "--size", "1280x800")
    try:
        b.wait_exit()
    except Failure as e:
        check("absent de l'écran" in str(e), str(e))
        covered = [l["echec attendu"] for l in b.lines() if "echec attendu" in l]
        check(covered, "le bouton recouvert n'a pas été signalé")
        return b, "%s ; puis %s" % (covered[0], str(e).split("} : ", 1)[-1])
    raise Failure("un clic impossible a réussi")


def main():
    global SHOTS
    args = sys.argv[1:]
    if "--captures" in args:
        i = args.index("--captures")
        SHOTS = os.path.abspath(args[i + 1])
        del args[i:i + 2]
    every = {"a": scenario_a, "b": scenario_b, "c": scenario_c, "d": scenario_d, "x": scenario_x}
    failed = 0
    for key in args or every:
        try:
            bench, proof = every[key]()
            print("%s  RÉUSSI  %s" % (key, proof))
            bench.cleanup()
        except Failure as e:  # le dossier temporaire est gardé pour comprendre
            failed += 1
            print("%s  ÉCHOUÉ  %s" % (key, e))
    print("%d parcours échoué(s)" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
