#!/usr/bin/env python3
"""Données inventées pour chronométrer le tableau de bord : 12 projets, dont 8 avec un _orchestrateur.json de
quelques Mo (tâches, comptes rendus, journal).

    python3 docs/refonte/banc-clics/donnees_tableau.py <dossier vide>   crée <dossier>/data et <dossier>/ws
    ClaudeDesk --data-dir <dossier>/data --workspace <dossier>/ws --panel dashboard
"""
import json
import os
import sys
import time

root = sys.argv[1]
now = int(time.time())


def write(path, value):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        json.dump(value, f, ensure_ascii=False, indent=1)


write(os.path.join(root, "data", "settings.json"), {"tutorialSeen": True, "dashSeenAt": now - 3600})
report = "Fait : module relu, tests ajoutés.\nVérifié : 120 tests réussis.\n" * 90
states = ["finished", "paused", "waiting", "working"]
for p in range(12):
    folder = os.path.join(root, "ws", "Projet %02d" % p)
    write(os.path.join(folder, "_dossier.json"), {"kind": "project"})
    for c in range(8):
        write(os.path.join(folder, "01 Code", "c%d-%d.conv.json" % (p, c)),
              {"id": "c%d-%d" % (p, c), "title": "Conversation %d" % c, "created": now - 9000, "updated": now - 100,
               "entries": [{"role": "assistant", "text": report}] * 4})
    if p >= 8:
        continue
    write(os.path.join(folder, "_orchestrateur.json"), {
        "version": 5, "state": states[p % 4], "cycle": 4 + p,
        "humanQuestion": "Quelle base choisir ?" if states[p % 4] == "waiting" else "",
        "settings": {"maxCycles": 30, "objective": "Objectif inventé " * 20},
        "tasks": [{"agent": "01 Code", "task": "Consigne inventée. " * 80, "report": report, "cycle": i // 3,
                   "sent": True, "done": True, "reported": True} for i in range(300 + 40 * p)],
        "log": [{"t": now - 7200 + i * 3, "important": False,
                 "text": "✓ 01 Code a terminé sa tâche" if i % 7 == 0 else "Agent au travail : lecture des fichiers"}
                for i in range(2400)]})
