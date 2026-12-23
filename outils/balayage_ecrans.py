#!/usr/bin/env python3
"""Ouvre chaque écran (`--panel`) à plusieurs tailles et signale ceux qui figent, s'arrêtent ou ne rendent rien.

    python3 outils/balayage_ecrans.py                      tout le balayage (thème sombre)
    python3 outils/balayage_ecrans.py --clair              thème clair
    python3 outils/balayage_ecrans.py --ecrans 'config*'   quelques écrans (motifs séparés par des virgules)
    python3 outils/balayage_ecrans.py --tailles 640x480    quelques tailles
    python3 outils/balayage_ecrans.py --liste              les écrans connus, sans rien lancer

Chaque cas est une instance isolée de la version mac-debug : dossiers temporaires, faux HOME et faux `claude`
(ceux de docs/refonte/banc-multi), pilote vidéo sans écran (écran fictif de 1024×768, à l'échelle 1 ; `--fenetre` pour le vrai). La liste des écrans est lue dans le code.
Verdicts : ok, figé (délai dépassé), arrêt (code de sortie non nul), vide (pas d'image ou une seule couleur), coupé
(contenu hors de la zone visible à droite, relevé par l'application : --debordements). Les coupures sont regroupées
par fenêtre et élément.
Balayage complet (tous les écrans, les quatre tailles) : liste et images dans _captures/balayage/, la liste précédente
étant gardée en debordements-precedent.md. Balayage partiel (--ecrans ou --tailles restreints) : tout va dans
_captures/balayage-partiel/, sans toucher au balayage complet.
Un cas en échec est rejoué une fois, seul. Code de sortie 1 s'il reste un échec.
"""
import argparse
import concurrent.futures
import fnmatch
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(ROOT / "outils"), str(ROOT / "docs" / "refonte" / "banc-multi")]
import banc  # noqa: E402  (isolement : dossiers temporaires, faux claude)
import versions  # noqa: E402  (image d'exemple, conversion BMP → PNG)

SIZES = ["640x480", "820x600", "1100x800", "1280x800"]
OUT = ROOT / "_captures" / "balayage"
PARTIAL = ROOT / "_captures" / "balayage-partiel"

# Débordements voulus, à ne pas compter : (motif du nom de fenêtre, motif de l'élément, raison).
EXPECTED = [
]

# Valeurs que le balayage n'ouvre pas, et pourquoi.
SKIPPED = {
    "coller": "lit le presse-papiers réel",
    "maj:reel": "interroge le réseau",
    "version:redemarrer:<dépôt>": "bascule réelle vers une autre version",
    "importer:chat:<export>": "demande un export de conversations",
}


def read(path):
    return (ROOT / path).read_text(encoding="utf-8")


def sources():
    return "\n".join(p.read_text(encoding="utf-8") for d in ("src/app", "src/ui") for p in sorted((ROOT / d).glob("*.cpp")))


def body(text, start):
    """Texte d'une définition, de `start` jusqu'au `return` de sa liste statique."""
    return text[text.index(start):].split("return s", 1)[0]


def screens():
    """Toutes les valeurs de --panel, déduites du code."""
    code = sources()
    found = {""}
    found |= set(re.findall(r'optPanel_ *[=!]= *"([^"]+)"', code))
    found |= {"etape:" + c for c in re.findall(r'\{"([a-z]+)", StepScreen::', code)}  # mode simplifié

    # Familles : la suite de la valeur est lue ailleurs que dans une comparaison entière.
    sections = int(re.search(r"kSectionCount *= *(\d+)", code).group(1))
    found |= {"config"} | {f"config:{i}" for i in range(sections)}
    tour = len(re.findall(r'^ {8}\{"', body(code, "std::vector<TourStep>& tourSteps()"), re.M))
    guide = len(re.findall(r'^ {8}\{"', body(code, "std::vector<GuideSection>& guideSections()"), re.M))
    found |= {"tour"} | {f"tour{i}" for i in range(tour)} | {"guide"} | {f"guide{i}" for i in range(guide)}
    tabs = re.search(r"tabs\[\] *= *\{([^}]*)\}", code).group(1)
    found |= {"comptes"} | {"comptes:" + t for t in re.findall(r'"([^"]+)"', tabs)}
    found |= {"version:" + c for c in re.findall(r'what == "([^"]+)"', code)}
    publish = re.search(r"--panel publier:<cas> : demandes inventées \(([^)]*)\)", code).group(1)
    found |= {"publier:" + c.strip() for c in publish.split(",")}
    gauge = re.search(r"Cas : (sanslimite[^.]*)\.", code).group(1)
    gauge = [c.strip() for c in re.sub(r"\s*//\s*", " ", gauge).split(",")]
    found |= {"orchestrator:jauge:" + c for c in gauge} | {f"orchestrator:jauge:{gauge[0]}:detail"}
    found |= {f"orchestrator:glisser:{m}:0.5" for m in ("budget", "tol", "plafond")}
    found |= {"orchestrator", "orchestrator:chercher:modele", "orchestrator:encours", "orchestrator:plusieurs",
              "dashboard", "dashboard:deleguer", "dashboard:deleguer-saisi", "projets", "a-vous", "a-vous:clics",
              "a-vous:plusieurs", "designer", "login", "maj", "palette", "palette:config", "artefacts",
              "importer:chat", "reprise", "export", "export:<zip>", "import:<zip>", "import!:<zip>", "police:systeme",
              "designer:demo", "designer:creer", "dictee:accueil"}
    found |= {f"reprise!{i}" for i in range(1, 6)}
    found |= {"designer:type-" + k for k in ("auto", "software", "concept", "data", "document", "hybrid")}
    art = re.search(r"--panel artefacts\[([^\]]*)\]", code).group(1)
    found |= {"artefacts" + a for a in art.split("|")}
    found |= {"artefacts:lire:page.html", "artefacts:piloter:courbe.svg"}
    return sorted(s for s in found - set(SKIPPED) if not s.endswith(":") and s != "comptes:")


def expand(spec):
    """`a[:b|:c]|d` (syntaxe de la documentation) → {"a", "a:b", "a:c", "d"}."""
    depth, cut = 0, []
    for i, ch in enumerate(spec):
        depth += (ch == "[") - (ch == "]")
        if ch == "|" and depth == 0:
            cut.append(i)
    if cut:
        parts = [spec[a + 1:b] for a, b in zip([-1] + cut, cut + [len(spec)])]
        return set().union(*(expand(p) for p in parts))
    start = spec.find("[")
    if start < 0:
        return {spec}
    depth = 0
    for end in range(start, len(spec)):
        depth += (spec[end] == "[") - (spec[end] == "]")
        if depth == 0:
            inner = expand(spec[start + 1:end]) | {""}
            return {spec[:start] + i + t for i in inner for t in expand(spec[end + 1:])}
    return {spec}


def undocumented(names):
    patterns = set()
    for doc in ("docs/architecture.md", "CLAUDE.md"):
        for span in re.findall(r"`([^`]+)`", re.sub(r"```.*?```", "", read(doc), flags=re.S)):
            words = re.sub(r"\s*\|\s*", "|", " ".join(span.split()).replace("--panel ", "")).split(" ")
            for spec in expand(words[0]):
                patterns.add(re.sub(r"<[^>]*>", "\0", spec))
    regex = [re.compile(re.escape(p).replace("\0", ".+")) for p in patterns if p.replace("\0", "")]
    return [n for n in names if n and not any(r.fullmatch(re.sub(r"<[^>]*>", "x", n)) for r in regex)]


def uniform(bmp):
    """Vrai si l'image n'a qu'une seule couleur."""
    b = bmp.read_bytes()
    off, = struct.unpack_from("<I", b, 10)
    w, h, _, bits = struct.unpack_from("<iiHH", b, 18)
    n = bits // 8
    stride = (w * n + 3) & ~3
    line = b[off:off + n] * w
    return all(b[off + y * stride:off + y * stride + w * n] == line for y in range(abs(h)))


def setup(name, light):
    """Instance isolée neuve : deux projets avec agents, fichiers d'exemple, réglages neutres."""
    b = banc.Bench("balayage")
    b.work = Path(b.tmp) / "travail"
    b.work.mkdir()
    (b.work / "courbe.svg").write_text(versions.SVG, encoding="utf-8")
    (b.work / "page.html").write_text("<h1>Essai</h1><p>Page d'exemple.</p>", encoding="utf-8")
    (b.work / "ventes.csv").write_text("mois,total\njanvier,12\nfevrier,18\n", encoding="utf-8")
    (b.work / "rapport.md").write_text("# Rapport\n\nTexte d'exemple.\n", encoding="utf-8")
    settings = Path(b.data) / "settings.json"
    s = json.loads(settings.read_text(encoding="utf-8"))
    s.update(launchCount=50, autoRefreshUsage=False, cliUpdates="off", authMode="subscription",
             defaultConfig={"model": "haiku"}, theme=1 if light else 0)
    settings.write_text(json.dumps(s), encoding="utf-8")
    b.guard()
    return b


def hot_line(pid):
    """macOS : où le programme figé passe son temps (ligne de src/ la plus profonde de la pile du fil principal)."""
    if sys.platform != "darwin":
        return ""
    try:
        text = subprocess.run(["/usr/bin/sample", str(pid), "1"], capture_output=True, text=True, timeout=30).stdout
    except (OSError, subprocess.TimeoutExpired):
        return ""
    main = text.split("Call graph:", 1)[-1]
    main = re.split(r"\n {4}\d+ Thread_(?!.*main-thread)", main, maxsplit=1)[0]
    frames = re.findall(r"^([^\d\n]*)(\d+) (.+?) +\(in ClaudeDesk\).*? (\w+\.(?:cpp|h)):(\d+)", main, re.M)
    ours = {p.name for p in (ROOT / "src").rglob("*.[ch]*")}
    frames = [f for f in frames if f[3] in ours and "util" not in f[2].split("(")[0]]
    if not frames:
        return ""
    # La boucle : la trame la plus profonde (la plus indentée) parmi celles présentes dans la plupart des échantillons.
    top = max(int(f[1]) for f in frames)
    _, _, function, source, line = max((f for f in frames if int(f[1]) >= top * 0.25), key=lambda f: len(f[0]))
    return f"{source}:{line} ({function.split('(')[0]})"


def window_name(name):
    """Nom stable d'une fenêtre ImGui : sans les identifiants hexadécimaux que la bibliothèque y ajoute."""
    return re.sub(r"_[0-9A-F]{8}", "", name)


def clipped(report):
    """Coupures relevées par l'application, débordements voulus retirés."""
    found = json.loads(report.read_text(encoding="utf-8"))
    for f in found:
        f["fenetre"] = window_name(f["fenetre"])
    return [f for f in found if not any(fnmatch.fnmatchcase(f["fenetre"], w) and fnmatch.fnmatchcase(f["element"], e)
                                        for w, e, _ in EXPECTED)]


def grouped(cuts):
    """Une ligne par fenêtre, genre et élément : écrans et tailles touchés, pixels."""
    groups = {}
    for screen, size, found in cuts:
        for f in found:
            g = groups.setdefault((f["fenetre"], f["genre"], f["element"]), {"cas": {}, "px": []})
            g["cas"][screen, size] = max(f["px"], g["cas"].get((screen, size), 0))
            g["px"].append(f["px"])
    return sorted(groups.items(), key=lambda kv: (-len(kv[1]["cas"]), kv[0]))


def describe(key, g):
    window, kind, element = key
    screens_ = sorted({s for s, _ in g["cas"]})
    sizes = sorted({z for _, z in g["cas"]}, key=lambda z: int(z.split("x")[0]))
    shown = ", ".join(screens_[:4]) + (f"… (+{len(screens_) - 4})" if len(screens_) > 4 else "")
    px = f"{min(g['px'])}" if min(g["px"]) == max(g["px"]) else f"{min(g['px'])}-{max(g['px'])}"
    return window, kind, element or "(texte ou dessin)", px, " ".join(sizes), len(g["cas"]), shown


def write_report(path, groups, theme, total):
    lines = [f"# Contenu coupé à droite (thème {theme}, {total} cas)", "",
             "| Fenêtre | Genre | Élément | px | Tailles | Cas | Écrans (détail : tailles, px) |", "|---" * 7 + "|"]
    for key, g in groups:
        row = list(describe(key, g))[:6]
        by_screen = {}
        for (screen, size), px in sorted(g["cas"].items()):
            by_screen.setdefault(screen, []).append(f"{size} {px}")
        row.append(" ; ".join(f"{s} ({', '.join(v)})" for s, v in by_screen.items()))
        lines.append("| " + " | ".join(str(c).replace("|", "\\|") for c in row) + " |")
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def run(panel, size, args, diagnose=False):
    """Ouvre un écran ; rend (verdict, détail)."""
    b = setup(panel, args.clair)
    tmp = Path(b.tmp)
    shot, log, cuts = tmp / "ecran.bmp", tmp / "journal.txt", tmp / "debordements.json"
    env = dict(b.env(), USERPROFILE=b.home, APPDATA=b.home)
    if not args.fenetre:
        env.update(SDL_VIDEO_DRIVER="dummy", SDL_RENDER_DRIVER="software")
    base = [banc.APP, "--data-dir", b.data, "--workspace", b.ws, "--cwd", str(b.work), "--nowait", "--size", size,
            "--after", "2", "--screenshot", str(shot), "--debordements", str(cuts)]
    try:
        if "<zip>" in panel:  # l'archive à importer vient d'un export du même dossier d'essai
            archive = str(tmp / "projet.zip")
            subprocess.run(base + ["--panel", "export:" + archive], env=env, cwd=tmp, timeout=args.delai,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if not os.path.exists(archive):
                return "arrêt", "archive d'essai non produite par export:<zip>"
            shot.unlink(missing_ok=True)
            panel = panel.replace("<zip>", archive)
        with open(log, "w") as out:
            proc = subprocess.Popen(base + (["--panel", panel] if panel else []), env=env, cwd=tmp, stdout=out,
                                    stderr=out, stdin=subprocess.DEVNULL)
            try:
                code = proc.wait(timeout=args.delai)
            except subprocess.TimeoutExpired:
                where = hot_line(proc.pid) if diagnose else ""
                proc.kill()  # uniquement l'instance lancée ici
                proc.wait()
                return "figé", where
            except BaseException:
                proc.kill()
                proc.wait()
                raise
        tail = " | ".join(log.read_text(errors="replace").strip().splitlines()[-3:])[-400:]
        if code != 0:
            verdict = "arrêt", f"code {code} {tail}"
        elif not shot.exists() or shot.stat().st_size == 0:
            verdict = "vide", "pas d'image " + tail
        elif uniform(shot):
            verdict = "vide", "image d'une seule couleur"
        elif not cuts.exists():
            verdict = "arrêt", "relevé des débordements absent (version mac-debug à recompiler ?)"
        elif found := clipped(cuts):
            verdict = "coupé", found
        else:
            verdict = "ok", ""
        keep = verdict[0] != "ok" or args.garder
        if keep and shot.exists() and shot.stat().st_size:
            versions.bmp_to_png(shot, args.sortie / (slug(panel, size) + ".png"))
        return verdict
    except subprocess.TimeoutExpired:
        return "figé", "pendant la préparation (export)"
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def slug(panel, size):
    return re.sub(r"[^\w.-]+", "-", os.path.basename(panel) or "accueil") + "_" + size


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--ecrans", help="motifs séparés par des virgules (ex. 'config*,designer*')")
    p.add_argument("--tailles", default=",".join(SIZES))
    p.add_argument("--clair", action="store_true", help="thème clair")
    p.add_argument("--paralleles", type=int, default=3)
    p.add_argument("--delai", type=float, default=25, help="secondes avant de déclarer un cas figé")
    p.add_argument("--garder", action="store_true", help="garder aussi les images des cas réussis")
    p.add_argument("--fenetre", action="store_true",
                   help="vraies fenêtres (elles s'affichent) au lieu du pilote sans écran")
    p.add_argument("--liste", action="store_true")
    args = p.parse_args()

    names = screens()
    known = len(names)
    missing = undocumented(names)
    if args.ecrans:
        patterns = args.ecrans.split(",")
        names = [n for n in names if any(fnmatch.fnmatchcase(n or "accueil", m) for m in patterns)]
    if args.liste:
        print("\n".join(n or "accueil (sans --panel)" for n in names))
    if missing:
        print("Absentes de la documentation :", ", ".join(missing))
    if args.liste:
        print(f"{len(names)} écrans ; non ouverts : " + " ; ".join(f"{k} ({v})" for k, v in SKIPPED.items()))
        return 0
    sizes = args.tailles.split(",")
    cases = [(n, s) for n in names for s in sizes]
    if not cases:
        print("Aucun écran ne correspond.")
        return 2
    partial = len(names) < known or set(sizes) != set(SIZES)
    out = args.sortie = PARTIAL if partial else OUT
    out.mkdir(parents=True, exist_ok=True)
    ignore = out.parent / ".gitignore"
    if not ignore.exists():
        ignore.write_text("*\n")
    report = out / "debordements.md"
    for old in [*out.glob("*.png"), *([report] if partial else [])]:
        old.unlink(missing_ok=True)

    start = time.monotonic()
    print(f"{len(cases)} cas ({len(names)} écrans × {len(sizes)} tailles)", flush=True)
    failed, cuts = [], []
    with concurrent.futures.ThreadPoolExecutor(args.paralleles) as pool:
        futures = {pool.submit(run, n, s, args): (n, s) for n, s in cases}
        for done, future in enumerate(concurrent.futures.as_completed(futures), 1):
            verdict, detail = future.result()
            if verdict == "coupé":  # mesure répétable : pas de rejeu
                n, s = futures[future]
                cuts.append((n or "accueil", s, detail))
            elif verdict != "ok":
                failed.append(futures[future])
            if done % 100 == 0:
                print(f"  {done}/{len(cases)}, {len(failed)} à rejouer", flush=True)

    # Rejeu, un par un (la charge ne doit pas faire passer un écran lent pour figé) ; la pile n'est relevée qu'une
    # fois par écran.
    failures, located = [], {}
    for n, s in sorted(failed):
        verdict, detail = run(n, s, args, diagnose=not located.get(n))
        if verdict == "ok":
            print(f"  instable (réussi au rejeu) : {n or 'accueil'} {s}")
            continue
        if verdict == "coupé":
            cuts.append((n or "accueil", s, detail))
            continue
        if verdict == "figé":
            detail = located[n] = detail or located.get(n, "")
        failures.append((n or "accueil", s, verdict, detail))

    for n, s, verdict, detail in failures:
        print(f"{verdict:6} {s:9} {n}  {detail}")
    theme = "clair" if args.clair else "sombre"
    groups = grouped(sorted(cuts, key=lambda c: c[:2]))
    if not partial and report.exists():  # gardée pour comparer ; remplacée seulement une fois le balayage terminé
        report.replace(out / "debordements-precedent.md")
    if groups:
        write_report(report, groups, theme, len(cases))
        for key, g in groups:
            window, kind, element, px, sizes, count, shown = describe(key, g)
            print(f"coupé  {window} [{kind}] {element} : {px} px, {count} cas, {sizes} ({shown})")
    print(f"{len(failures)} échec(s) et {len(cuts)} cas coupé(s) ({len(groups)} défaut(s)) sur {len(cases)} cas, thème "
          f"{theme}, {time.monotonic() - start:.0f} s" + (f" ; détail : {out.relative_to(ROOT)}/" if failures or cuts else ""))
    return 1 if failures or cuts else 0


if __name__ == "__main__":
    sys.exit(main())
