#!/usr/bin/env python3
"""Audit chiffré d'une orchestration de ClaudeDesk, sans appeler aucun modèle (docs/refonte/01-amelioration-continue.md).

  python3 outils/audit_orchestrateur.py --lancements [--jour=AAAA-MM-JJ]   coût par lancement (comptes rendus)
  python3 outils/audit_orchestrateur.py --volumes [--jour=AAAA-MM-JJ]       lu/écrit par tâche, depuis les transcriptions
  python3 outils/audit_orchestrateur.py                 projet ClaudeDesk dont le dossier de travail est ce dépôt
  python3 outils/audit_orchestrateur.py <_orchestrateur.json | dossier du projet>
  options : --noter (garde la mesure, pour la comparer la fois suivante)   --json
            --comptes=<dossier>  (par défaut : .claudedesk/comptes-rendus du dépôt)

Lecture seule sur les données de ClaudeDesk. Les mesures notées vont dans _captures/amelioration/mesures.jsonl.
Chaque compte rendu porte en tête une ligne « <!-- mesure {...} --> » : tableau par étape, totaux par modèle. Un compte
rendu sans cette ligne (antérieur à la mesure) est compté, pas chiffré. Le journal des frictions (_frictions.jsonl, à
côté de l'état) est lu s'il existe : nombre par type, puis les trois raisons les plus fréquentes.
"""
import json
import os
import re
import subprocess
import sys
import time
from collections import Counter, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
_c = Path(subprocess.run(["git", "rev-parse", "--git-common-dir"], cwd=HERE, capture_output=True, text=True).stdout.strip() or ".")
REPO = ((_c if _c.is_absolute() else HERE / _c).resolve()).parent
NOTES = REPO / "_captures" / "amelioration" / "mesures.jsonl"


def load(p):
    try:
        return json.loads(Path(p).read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}


def find():
    root = Path.home() / "Documents" / "ClaudeDesk"
    best = [f for f in root.glob("*/_orchestrateur.json")
            if os.path.normcase(os.path.realpath(load(f.parent / "_dossier.json").get("cwd") or "/")) == os.path.normcase(str(REPO))]
    return max(best, key=lambda f: f.stat().st_mtime) if best else None


MESURE = re.compile(r"^<!-- mesure (\{.*\}) -->\s*$", re.M)
TETE = 5  # la mesure suit le titre ; plus bas, ce n'est qu'une citation dans le texte
TITRE = re.compile(r"^# (.+?) — cycle (\d+)", re.M)
# [o<départ>-]c<cycle>-<rang>-<rôle>-<date Unix>.md
NOM = re.compile(r"^(?:o\d+-)?c(\d+)-\d+-.+-(\d+)\.md$")


def comptes(dossier):
    """Un dict par compte rendu (.md) : sa mesure, ou None si le fichier n'en porte pas (antérieur à la mesure)."""
    out = []
    for f in sorted(Path(dossier).glob("*.md")):
        txt = f.read_text(encoding="utf-8", errors="replace")
        titre, mes = TITRE.search(txt), MESURE.search("\n".join(txt.split("\n")[:TETE]))
        try:
            mes = json.loads(mes[1]) if mes else None
        except ValueError:
            mes = None
        nom = NOM.match(f.name)
        out.append({"fichier": f.name, "agent": titre[1] if titre else "?", "etape": int(titre[2]) if titre else 0, "mesure": mes,
                    "unix": int(nom[2]) if nom else None})
    return out


def tableau_taches(rs):
    """Tableau par tâche terminée (comptes rendus mesurés), puis totaux et moyennes par modèle. Valeur absente = « — »."""
    mes = [r for r in rs if r["mesure"]]
    v = lambda m, k: "—" if m.get(k) in (None, "") else m[k]
    lignes = ["| Étape | Agent | Modèle | Effort | Coût ($) | Appels | Contexte final | Durée (s) | État |",
              "|---|---|---|---|---|---|---|---|---|"]
    for r in sorted(mes, key=lambda r: (r["etape"], r["fichier"])):
        m = r["mesure"]
        lignes.append(f"| {r['etape']} | {r['agent']} | {v(m, 'modele')} | {v(m, 'effort')} | {v(m, 'cout')} | {v(m, 'appels')} | "
                      f"{v(m, 'contexte')} | {v(m, 'duree_s')} | {v(m, 'etat')} |")
    par = defaultdict(list)
    for r in mes:
        par[r["mesure"].get("modele", "?")].append(r["mesure"])
    tot = ["| Modèle | Tâches | Coût total ($) | Coût moyen ($) | Appels moyens | Contexte final moyen | Durée moyenne (s) |",
           "|---|---|---|---|---|---|---|"]
    moy = lambda xs, d=2: ("—" if not xs else round(sum(xs) / len(xs), d) if d else round(sum(xs) / len(xs)))
    for modele, ms in sorted(par.items()):
        couts = [m["cout"] for m in ms if "cout" in m]
        apps = [m["appels"] for m in ms if "appels" in m]
        ctx = [m["contexte"] for m in ms if "contexte" in m]
        durees = [m["duree_s"] for m in ms if "duree_s" in m]
        tot.append(f"| {modele} | {len(ms)} | {round(sum(couts), 4) if couts else '—'} | {moy(couts)} | {moy(apps, 0)} | "
                   f"{moy(ctx, 0)} | {moy(durees, 0)} |")
    sans = len(rs) - len(mes)
    pied = f"\n{len(mes)} compte(s) rendu(s) mesuré(s)." + (
        f" {sans} antérieur(s) à la mesure : compté(s), non chiffré(s)." if sans else "") + \
        " « — » = valeur inconnue (absente de la mesure, jamais 0)."
    return "\n".join(lignes) + "\n\n" + "\n".join(tot) + "\n" + pied


def frictions(fichier):
    """Événements du journal des frictions (lignes abîmées ignorées) ; None si le fichier n'existe pas."""
    try:
        lignes = Path(fichier).read_text(encoding="utf-8", errors="replace").split("\n")
    except OSError:
        return None
    out = []
    for l in lignes:
        try:
            e = json.loads(l)
        except ValueError:
            continue
        if isinstance(e, dict) and isinstance(e.get("date"), int) and e.get("type"):
            out.append(e)
    return out


def resume_frictions(evs):
    if not evs:
        return "Aucune."
    par = Counter(e["type"] for e in evs)
    raisons = Counter(e.get("raison") or "—" for e in evs)
    return "\n".join(["| Type | Nombre |", "|---|---|"] + [f"| {t} | {n} |" for t, n in par.most_common()] +
                     ["", "Raisons les plus fréquentes :"] + [f"- {n} × {r}" for r, n in raisons.most_common(3)])


def measure(o):
    tasks = [t for t in o.get("tasks", []) if t.get("sent")]
    done = [t for t in tasks if t.get("done")]
    num = lambda t, k: t.get(k) or 0
    paid = [t for t in done if not t.get("freeAccount")]
    cost = sum(num(t, "cost") for t in paid)
    groups = defaultdict(list)
    for t in paid:
        groups[(t.get("agent", "?"), f"{t.get('model') or 'défaut'} {t.get('effort') or ''}".strip())].append(t)
    stopped = [t for t in done if t.get("stopNote")]
    read, write = sum(num(t, "cacheRead") for t in paid), sum(num(t, "cacheWrite") for t in paid)
    spans = [(t["sentAt"], t["doneAt"]) for t in done if num(t, "sentAt") and num(t, "doneAt") >= num(t, "sentAt")]
    busy, end = 0, 0
    for a, b in sorted(spans):
        busy += max(0, b - max(a, end))
        end = max(end, b)
    work = sum(b - a for a, b in spans)
    lost = [t for t in paid if t.get("failed") or t.get("stopNote") or t.get("guardNote")]
    brain = o.get("brainSpentUsd") or 0
    return {
        "date": int(time.time()), "cycles": o.get("cycle", 0), "taches": len(done),
        "echecs": sum(1 for t in done if t.get("failed")), "interrompues": len(stopped),
        "gardeFous": sum(1 for t in done if t.get("guardNote")),
        "corrections": sum(num(t, "fixRounds") for t in done), "relancesVides": sum(num(t, "retries") for t in done),
        "coutAgents": round(cost, 3), "coutCerveau": round(brain, 3),
        # Coût des agents absent de l'état (étapes passées non conservées) : la part serait un faux « 100 % ».
        "partCerveau": ("non mesurable" if brain and not cost else round(brain / (brain + cost), 3) if brain + cost else 0),
        "coutPerdu": round(sum(num(t, "cost") for t in lost), 3),
        "coutParTache": round(cost / len(paid), 3) if paid else 0,
        "relectureParAppel": int(read / max(1, sum(num(t, "calls") for t in paid))),
        "partCache": round(read / (read + write), 3) if read + write else 0,
        "parallelisme": round(work / busy, 2) if busy else 0,
        "attentesHumain": len(o.get("qaHistory", [])),
        "_groupes": [{"agent": a, "modele": m, "taches": len(v), "cout": round(sum(num(t, "cost") for t in v), 3),
                      "appels": sum(num(t, "calls") for t in v), "contexteMax": max(num(t, "contextEnd") for t in v),
                      "echecs": sum(1 for t in v if t.get("failed"))} for (a, m), v in groups.items()],
        "_cheres": [{"agent": t.get("agent"), "cout": round(num(t, "cost"), 3), "appels": num(t, "calls"),
                     "contexte": num(t, "contextEnd"), "tache": " ".join((t.get("task") or "").split())[:110]}
                    for t in sorted(paid, key=lambda t: -num(t, "cost"))[:5]],
        "_blocages": [l.get("text", "")[:200] for l in o.get("log", [])
                      if any(w in l.get("text", "").lower() for w in ("⛔", "refus", "impossible", "échec", "ignoré", "limite", "conflit"))][-15:],
    }


def leads(m, s):
    """Pistes déduites des chiffres : à vérifier avant d'agir, jamais des conclusions."""
    p = []
    if m["taches"] < 5:
        p.append("Moins de 5 tâches terminées : chiffres trop fragiles pour conclure.")
    if isinstance(m["partCerveau"], float) and m["partCerveau"] > 0.25:
        p.append(f"Le cerveau pèse {m['partCerveau']:.0%} du coût : modèle plus léger entre deux jalons (@@CERVEAU), comptes rendus plus courts.")
    if m["coutPerdu"] > 0.1 * max(0.01, m["coutAgents"]):
        p.append(f"{m['coutPerdu']:.2f} $ dans des tâches échouées ou coupées : les découper, préciser la consigne.")
    if m["gardeFous"]:
        p.append(f"{m['gardeFous']} tâche(s) coupée(s) par un garde-fou (maxCallsPerTask={s.get('maxCallsPerTask')}, "
                 f"taskContextLimit={s.get('taskContextLimit')}) : limite trop basse, ou tâche trop grosse ?")
    if m["relectureParAppel"] > 90000:
        p.append(f"{m['relectureParAppel'] // 1000} k jetons relus par appel : rotation plus tôt (rotateAtTokens={s.get('rotateAtTokens')}).")
    if m["parallelisme"] and s.get("maxParallel", 1) > 1 and m["parallelisme"] < 1.2:
        p.append(f"Parallélisme réel {m['parallelisme']} pour {s.get('maxParallel')} places : tâches trop dépendantes les unes des autres ?")
    if m["corrections"] > m["taches"] * 0.3:
        p.append("Beaucoup de renvois après fusion : réserver les fichiers (fichiers=), vérifier avant de rendre.")
    return p


def lancements(rs):
    """Regroupe les comptes rendus datés par lancement. Méthode : les comptes rendus n'ont pas d'identifiant de lancement ;
    un numéro de cycle plus petit que le précédent (ordre des dates Unix du nom) ouvre un nouveau lancement.
    Renvoie (groupes, comptes rendus sans date lisible)."""
    dates = sorted((r for r in rs if r.get("unix")), key=lambda r: (r["unix"], r["fichier"]))
    groupes = []
    for r in dates:
        if not groupes or r["etape"] < groupes[-1][-1]["etape"]:
            groupes.append([])
        groupes[-1].append(r)
    return groupes, [r for r in rs if not r.get("unix")]


def tableau_lancements(rs):
    """Coût par lancement. Un compte rendu sans mesure est compté à part : son coût n'est jamais supposé."""
    groupes, sans_date = lancements(rs)
    lignes = ["| Lancement | Début (heure locale) | Comptes rendus | Mesurés | Sans mesure | Coût mesuré ($) | Par modèle : tâches, coût ($) |",
              "|---|---|---|---|---|---|---|"]
    for i, g in enumerate(groupes, 1):
        mes = [r["mesure"] for r in g if r["mesure"]]
        cout = round(sum(m["cout"] for m in mes if "cout" in m), 4)
        par = defaultdict(lambda: [0, 0.0, 0])
        for m in mes:
            p = par[m.get("modele", "?")]
            p[0] += 1
            if "cout" in m:
                p[1] += m["cout"]
            else:
                p[2] += 1
        det = "; ".join(f"{k} {v[0]}, {round(v[1], 4)} $" + (f" ({v[2]} sans coût)" if v[2] else "")
                        for k, v in sorted(par.items())) or "—"
        debut = time.strftime("%Y-%m-%d %H:%M", time.localtime(g[0]["unix"]))
        lignes.append(f"| {i} | {debut} | {len(g)} | {len(mes)} | {len(g) - len(mes)} | {cout} | {det} |")
    pied = (f"\nMéthode : lancement = suite de comptes rendus dont le cycle ne redescend pas (ordre des dates Unix du nom). "
            f"Aucun identifiant de lancement n'existe ailleurs. {len(sans_date)} compte(s) rendu(s) sans date lisible, non rangés.")
    return "\n".join(lignes) + pied


CONSIGNE = re.compile(r"(?:cycle|numéro) (\d+)\]")
TRANSCRIPTIONS = Path.home() / ".claude" / "projects"


def consigne_cycle(f):
    """Cycle inscrit dans la première consigne d'une transcription d'agent, ou None."""
    try:
        with open(f, encoding="utf-8", errors="replace") as h:
            for l in h:
                try:
                    e = json.loads(l)
                except ValueError:
                    continue
                if e.get("type") == "user":
                    c = (e.get("message") or {}).get("content")
                    texte = c if isinstance(c, str) else " ".join(x.get("text", "") for x in c if isinstance(x, dict)) if isinstance(c, list) else ""
                    m = CONSIGNE.search(texte[:300])
                    return int(m[1]) if m else None
    except OSError:
        pass
    return None


def transcriptions():
    """(numéro d'agent, cycle, date de modification, chemin) pour chaque transcription des dossiers d'agents ClaudeDesk."""
    out = []
    for d in TRANSCRIPTIONS.glob("*-ClaudeDesk-agents-*"):
        num = re.search(r"-agents-(\d+)-", d.name)
        for f in d.glob("*.jsonl"):
            cyc = consigne_cycle(f) if num else None
            if cyc:
                out.append((num[1], cyc, f.stat().st_mtime, f))
    return out


def volume(f):
    """Tailles en caractères sérialisés : texte des résultats d'outils (tout, et Read seul), contenus écrits (Write, Edit),
    nombre d'images et d'appels. Un tool_use_id répété n'est compté qu'une fois. Aucun contenu n'est gardé."""
    noms, vus, lu, lu_read, ecrit, appels, images = {}, set(), 0, 0, 0, 0, 0
    with open(f, encoding="utf-8", errors="replace") as h:
        for l in h:
            try:
                e = json.loads(l)
            except ValueError:
                continue
            c = (e.get("message") or {}).get("content")
            if not isinstance(c, list):
                continue
            for x in c:
                if not isinstance(x, dict):
                    continue
                if x.get("type") == "tool_use":
                    appels += 1
                    noms[x.get("id")] = x.get("name", "")
                    if x.get("name") in ("Write", "Edit"):
                        ecrit += len(json.dumps(x.get("input"), ensure_ascii=False))
                elif x.get("type") == "tool_result":
                    # Un même résultat peut apparaître plusieurs fois dans le fichier : compté une fois.
                    tid = x.get("tool_use_id")
                    if tid is not None:
                        if tid in vus:
                            continue
                        vus.add(tid)
                    cc = x.get("content")
                    if isinstance(cc, list):
                        # Images (base64) : comptées en nombre, jamais en caractères.
                        blocs = [b for b in cc if isinstance(b, dict) and b.get("type") == "image"]
                        images += len(blocs)
                        n = sum(len(json.dumps(b, ensure_ascii=False)) for b in cc
                                if not (isinstance(b, dict) and b.get("type") == "image"))
                    else:
                        n = len(json.dumps(cc, ensure_ascii=False))
                    lu += n
                    if noms.get(tid) == "Read":
                        lu_read += n
    return {"lu": lu, "luRead": lu_read, "ecrit": ecrit, "appels": appels, "images": images}


def tableau_volumes(rs, jour=None):
    """Par tâche mesurée : appels, contexte final, volume lu et écrit. Relie le compte rendu à la transcription de même
    agent et de même cycle la plus proche de sa date ; « candidats » dit combien il y en avait (plus d'un = lien incertain)."""
    idx = transcriptions()
    lignes = ["| Étape | Agent | Modèle | Appels (mesure) | Outils appelés (transcription) | Contexte final | Lu (car., texte) | dont Read (car.) | Écrit (car.) | Images | Candidats |",
              "|---|---|---|---|---|---|---|---|---|---|---|"]
    for r in sorted((r for r in rs if r["mesure"] and r.get("unix")), key=lambda r: r["unix"]):
        if jour and time.strftime("%Y-%m-%d", time.localtime(r["unix"])) != jour:
            continue
        m = r["mesure"]
        num = re.match(r"(\d+)", r["agent"])
        cands = [t for t in idx if num and t[0] == num[1] and t[1] == r["etape"]]
        if not cands:
            lignes.append(f"| {r['etape']} | {r['agent']} | {m.get('modele', '—')} | {m.get('appels', '—')} | — | {m.get('contexte', '—')} | — | — | — | 0 |")
            continue
        v = volume(min(cands, key=lambda t: abs(t[2] - r["unix"]))[3])
        lignes.append(f"| {r['etape']} | {r['agent']} | {m.get('modele', '—')} | {m.get('appels', '—')} | {v['appels']} | "
                      f"{m.get('contexte', '—')} | {v['lu']} | {v['luRead']} | {v['ecrit']} | {v['images']} | {len(cands)} |")
    return "\n".join(lignes)


def rapport_comptes(argv):
    dossier, jour = REPO / ".claudedesk" / "comptes-rendus", None
    for a in argv:
        if a.startswith("--comptes="):
            dossier = Path(a.split("=", 1)[1])
        if a.startswith("--jour="):
            jour = a.split("=", 1)[1]
    rs = comptes(dossier) if dossier.is_dir() else []
    if "--lancements" in argv:
        print("## Coût par lancement\n\n" + (tableau_lancements(rs) if rs else "Aucun compte rendu."))
    if "--volumes" in argv:
        print("\n## Volumes par tâche (transcriptions locales, tailles seulement)\n\n" + tableau_volumes(rs, jour))


def main():
    if "--lancements" in sys.argv or "--volumes" in sys.argv:
        return rapport_comptes(sys.argv[1:])
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    src = Path(args[0]) if args else find()
    if not src:
        sys.exit("Aucun projet ClaudeDesk n'a ce dépôt pour dossier de travail : donner le chemin de son _orchestrateur.json.")
    if src.is_dir():
        src = src / "_orchestrateur.json"
    o = load(src)
    if not o:
        sys.exit(f"Illisible : {src}")
    m, s = measure(o), o.get("settings", {})
    last = None
    if NOTES.exists():
        lines = [json.loads(l) for l in NOTES.read_text(encoding="utf-8").splitlines() if l.strip()]
        last = next((l for l in reversed(lines) if l.get("source") == str(src)), None)
    if "--noter" in sys.argv:
        NOTES.parent.mkdir(parents=True, exist_ok=True)
        with open(NOTES, "a", encoding="utf-8") as f:
            f.write(json.dumps({"source": str(src), **{k: v for k, v in m.items() if k[0] != "_"}}, ensure_ascii=False) + "\n")
    if "--json" in sys.argv:
        return print(json.dumps(m, ensure_ascii=False, indent=1))
    names = {"cycles": "Cycles", "taches": "Tâches terminées", "echecs": "Échecs", "interrompues": "Interrompues",
             "gardeFous": "Coupées par un garde-fou", "corrections": "Renvois après fusion", "relancesVides": "Comptes rendus vides relancés",
             "coutAgents": "Coût des agents ($ équivalent API)", "coutCerveau": "Coût du cerveau ($)", "partCerveau": "Part du cerveau",
             "coutPerdu": "Coût des tâches perdues ($)", "coutParTache": "Coût moyen d'une tâche ($)",
             "relectureParAppel": "Jetons relus par appel", "partCache": "Part lue en cache", "parallelisme": "Parallélisme réel",
             "attentesHumain": "Questions posées à l'humain"}
    print(f"# Audit de « {src.parent.name} »\n\n| Mesure | Valeur | Avant |\n|---|---|---|")
    for k, n in names.items():
        print(f"| {n} | {m[k]} | {last.get(k, '') if last else ''} |")
    print("\n## Par agent et modèle\n\n| Agent | Modèle | Tâches | Coût | Appels | Contexte max | Échecs |\n|---|---|---|---|---|---|---|")
    for g in sorted(m["_groupes"], key=lambda g: -g["cout"]):
        print(f"| {g['agent']} | {g['modele']} | {g['taches']} | {g['cout']} | {g['appels']} | {g['contexteMax']} | {g['echecs']} |")
    dossier = REPO / ".claudedesk" / "comptes-rendus"
    for a in sys.argv[1:]:
        if a.startswith("--comptes="):
            dossier = Path(a.split("=", 1)[1])
    rs = comptes(dossier) if dossier.is_dir() else []
    print(f"\n## Tâches terminées (comptes rendus de {dossier})\n")
    print(tableau_taches(rs) if rs else "Aucun compte rendu.")
    print("\n## Tâches les plus chères\n")
    for t in m["_cheres"]:
        print(f"- {t['cout']} $ · {t['agent']} · {t['appels']} appels · contexte {t['contexte']} : {t['tache']}")
    evs = frictions(src.parent / "_frictions.jsonl")
    if evs is not None:
        print("\n## Frictions\n")
        print(resume_frictions(evs))
    print("\n## Limites et blocages rencontrés (journal)\n")
    print("\n".join("- " + b for b in m["_blocages"]) or "Aucun.")
    print("\n## Pistes à vérifier\n")
    print("\n".join("- " + p for p in leads(m, s)) or "Rien d'anormal dans les chiffres.")


if __name__ == "__main__":
    main()
