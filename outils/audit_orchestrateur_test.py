#!/usr/bin/env python3
"""Tests de outils/audit_orchestrateur.py sur des fichiers inventés, dans un dossier temporaire.

  python3 outils/audit_orchestrateur_test.py
"""
import importlib.util
import json
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("audit", HERE / "audit_orchestrateur.py")
audit = importlib.util.module_from_spec(spec)
spec.loader.exec_module(audit)

echecs, cas = [], 0


def verifie(nom, condition, detail=""):
    global cas
    cas += 1
    if not condition:
        echecs.append(f"{nom} {detail}")


def mesure(cout, modele="sonnet"):
    return f'<!-- mesure {json.dumps({"modele": modele, "effort": "medium", "cout": cout, "appels": 5, "contexte": 1000, "duree_s": 60, "etat": "reussie"})} -->'


def rapport(dossier, nom, etape, ligne_mesure=None, titre="01 Socle"):
    corps = f"# {titre} — cycle {etape}\n\n"
    if ligne_mesure is not None:
        corps = ligne_mesure + "\n" + corps
    (dossier / nom).write_text(corps + "Texte.\n", encoding="utf-8")


with tempfile.TemporaryDirectory() as tmp:
    t = Path(tmp)
    rd = t / "comptes"
    rd.mkdir()

    # Deux suites : le numéro 1 reprend après le numéro 3 (dates Unix 1000 à 1400).
    rapport(rd, "c1-01-socle-1000.md", 1, mesure(0.5))
    rapport(rd, "c2-01-socle-1100.md", 2, mesure(0.25, "haiku"))
    rapport(rd, "c3-01-socle-1200.md", 3)                     # sans mesure : compté, jamais chiffré
    rapport(rd, "c1-02-socle-1300.md", 1, mesure(2.0))        # le cycle redescend : nouveau lancement
    rapport(rd, "c2-02-socle-1400.md", 2, "<!-- mesure {abîmé -->")  # ligne abîmée : sans mesure
    (rd / "README.md").write_text("Sans date dans le nom.\n", encoding="utf-8")

    rs = audit.comptes(rd)
    groupes, sans_date = audit.lancements(rs)
    verifie("lancements : deux groupes", len(groupes) == 2, f"obtenu {len(groupes)}")
    verifie("lancements : tailles 3 et 2", [len(g) for g in groupes] == [3, 2], f"obtenu {[len(g) for g in groupes]}")
    verifie("lancements : fichier sans date rangé à part", [r["fichier"] for r in sans_date] == ["README.md"])

    tab = audit.tableau_lancements(rs)
    ligne1 = [l for l in tab.split("\n") if l.startswith("| 1 |")][0]
    verifie("coût du lancement 1 = somme des mesures (0,75)", "| 0.75 |" in ligne1, ligne1)
    verifie("sans mesure : 2 mesurés, 1 sans mesure au premier lancement", "| 3 | 2 | 1 |" in ligne1, ligne1)
    verifie("ligne abîmée : pas de coût inventé au second lancement",
            [l for l in tab.split("\n") if l.startswith("| 2 |")][0].split("|")[6].strip() == "2.0",
            tab)

    # Journal des frictions : une ligne abîmée est ignorée, les autres comptées.
    fr = t / "_frictions.jsonl"
    fr.write_text('{"date": 1000, "type": "refus", "raison": "x"}\n{abîmé\n{"date": 1001, "type": "refus", "raison": "x"}\n',
                  encoding="utf-8")
    verifie("frictions : deux événements valides sur trois lignes", len(audit.frictions(fr)) == 2)

    # Volumes : un Read (7 caractères sérialisés), un Write, un appel inconnu.
    tr = t / "transcription.jsonl"
    lignes = [
        {"type": "user", "message": {"content": "[Consigne — numéro 2]\n\nTexte."}},
        {"type": "assistant", "message": {"content": [{"type": "tool_use", "id": "a", "name": "Read", "input": {"file_path": "f"}}]}},
        {"type": "user", "message": {"content": [{"type": "tool_result", "tool_use_id": "a", "content": "abcde"}]}},
        {"type": "assistant", "message": {"content": [{"type": "tool_use", "id": "b", "name": "Write", "input": {"content": "xy"}}]}},
        {"type": "user", "message": {"content": [{"type": "tool_result", "tool_use_id": "b", "content": "ok"}]}},
    ]
    tr.write_text("\n".join(json.dumps(l, ensure_ascii=False) for l in lignes) + "\n{abîmé\n", encoding="utf-8")
    v = audit.volume(tr)
    verifie("volume : résultats lus = tailles sérialisées (7 + 4)", v["lu"] == len('"abcde"') + len('"ok"'), str(v))
    verifie("volume : seuls les résultats Read comptés à part", v["luRead"] == len('"abcde"'), str(v))
    verifie("volume : écrit = entrée sérialisée du Write", v["ecrit"] == len(json.dumps({"content": "xy"}, ensure_ascii=False)), str(v))
    verifie("volume : deux appels d'outils", v["appels"] == 2, str(v))

    # Résultat mêlant texte et image : l'image (base64) ne compte ni dans le texte lu, ni en caractères ;
    # elle est comptée à part. Un tool_use_id répété n'est compté qu'une fois.
    tr2 = t / "transcription2.jsonl"
    bloc_texte = {"type": "text", "text": "abcde"}
    image = {"type": "image", "source": {"type": "base64", "media_type": "image/png", "data": "Q" * 5000}}
    lignes2 = [
        {"type": "assistant", "message": {"content": [{"type": "tool_use", "id": "p", "name": "Read", "input": {"file_path": "x.png"}}]}},
        {"type": "user", "message": {"content": [{"type": "tool_result", "tool_use_id": "p", "content": [bloc_texte, image]}]}},
        {"type": "assistant", "message": {"content": [{"type": "tool_use", "id": "q", "name": "Bash", "input": {"command": "ls"}}]}},
        {"type": "user", "message": {"content": [{"type": "tool_result", "tool_use_id": "q", "content": "abc"}]}},
        {"type": "user", "message": {"content": [{"type": "tool_result", "tool_use_id": "q", "content": "abc"}]}},
    ]
    tr2.write_text("\n".join(json.dumps(l, ensure_ascii=False) for l in lignes2) + "\n", encoding="utf-8")
    v2 = audit.volume(tr2)
    verifie("volume : image comptée à part (nombre 1)", v2.get("images") == 1, str(v2))
    verifie("volume : texte d'un résultat mixte seul compté dans lu",
            v2["lu"] == len(json.dumps(bloc_texte, ensure_ascii=False)) + len('"abc"'), str(v2))
    verifie("volume : texte du Read mixte seul dans dont Read",
            v2["luRead"] == len(json.dumps(bloc_texte, ensure_ascii=False)), str(v2))
    verifie("cycle de la consigne lu", audit.consigne_cycle(tr) == 2)

print(f"{cas} cas, {len(echecs)} échec(s)")
for e in echecs:
    print("ÉCHEC", e)
sys.exit(1 if echecs else 0)
