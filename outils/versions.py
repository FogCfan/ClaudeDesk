#!/usr/bin/env python3
"""Compiler, lancer et comparer plusieurs versions de l'interface de ClaudeDesk (docs/refonte/00-plan.md).

  python3 outils/versions.py                      menu
  python3 outils/versions.py liste
  python3 outils/versions.py lancer a b           compile au besoin, puis ouvre chaque version dans sa fenêtre
  python3 outils/versions.py captures [a b]       photographie les mêmes écrans dans chaque version + page de comparaison
  python3 outils/versions.py captures --ici a     idem avec le build du dossier courant (agents : sans attendre le commit)
  python3 outils/versions.py preparer             configure la compilation du dossier courant (worktree d'agent neuf)
  python3 outils/versions.py verifier             Debug + tests du dossier courant (vérification avant intégration)
  python3 outils/versions.py page                 refait seulement la page _captures/refonte/index.html

Une version = une branche « exp/ui-<nom> ». « actuelle » = la branche ouverte dans le dépôt ; « tronc » = orch/integration.
Tout est isolé de l'application en service : dossier <dépôt>.versions (sources, exécutables, données d'essai), jamais les
vraies données. Un seul dossier de compilation sert à toutes les versions, l'une après l'autre : disque et mémoire ménagés.
"""
import html
import json
import os
import platform
import shutil
import struct
import subprocess
import sys
import zlib
from datetime import datetime
from pathlib import Path

WINDOWS = platform.system() == "Windows"
PRESET = "debug" if WINDOWS else "mac-debug"
EXE = "ClaudeDesk.exe" if WINDOWS else "ClaudeDesk"

# (identifiant, titre, valeur de --panel, taille). Ces noms de --panel sont un contrat : chaque version les garde.
SCREENS = [
    ("accueil", "Accueil", "", "1400x880"),
    ("conversation", "Cockpit : une conversation", "artefacts:un", "1400x880"),
    ("projets", "Cockpit : projets", "projets:fichiers", "1400x880"),
    ("tableau", "Tableau de bord", "dashboard", "1400x880"),
    ("orchestrateur", "Orchestrateur", "orchestrator", "1400x880"),
    ("orch-budget", "Orchestrateur : budget", "orchestrator:budget", "1400x880"),
    ("orch-execution", "Orchestrateur : exécution", "orchestrator:execution", "1400x880"),
    ("designer", "Designer", "designer", "1400x880"),
    ("comptes", "Comptes", "comptes", "1400x880"),
    ("config", "Configuration", "config:1", "1400x880"),
    ("clair", "Thème clair", "light", "1400x880"),
    ("etroit", "Fenêtre étroite", "artefacts:un", "820x700"),
]
SVG = ('<svg xmlns="http://www.w3.org/2000/svg" width="640" height="320"><rect width="640" height="320" fill="#fff"/>'
       + "".join(f'<rect x="{40 + i * 48}" y="{280 - h}" width="34" height="{h}" fill="#d97757"/>'
                 for i, h in enumerate((60, 80, 75, 110, 130, 120, 160, 185, 175, 210, 225, 245))) + "</svg>")


def git(*args, cwd=None, check=True):
    r = subprocess.run(["git", *args], cwd=cwd, capture_output=True, text=True, encoding="utf-8")
    if check and r.returncode:
        sys.exit(f"git {' '.join(args)} : {r.stderr.strip()}")
    return r.stdout.strip() if r.returncode == 0 else ""


# Dépôt principal, même appelé depuis le worktree d'un agent.
_common = Path(git("rev-parse", "--git-common-dir", cwd=Path(__file__).resolve().parent))
if not _common.is_absolute():
    _common = Path(__file__).resolve().parent / _common
REPO = _common.resolve().parent
BASE = REPO.parent / (REPO.name + ".versions")
OUT = REPO / "_captures" / "refonte"


def versions():
    v = {"actuelle": "HEAD"}
    if git("rev-parse", "--verify", "--quiet", "refs/heads/orch/integration", cwd=REPO, check=False):
        v["tronc"] = "orch/integration"
    for b in git("for-each-ref", "--format=%(refname:short)", "refs/heads/exp", cwd=REPO).splitlines():
        v[b[7:] if b.startswith("exp/ui-") else b.replace("/", "-")] = b
    return v


def label(name):
    return {"actuelle": "Version actuelle", "tronc": "Base commune"}.get(name, "Version " + name.upper())


def pick(names):
    v = versions()
    if not names:
        return list(v)
    for n in names:
        if n not in v:
            sys.exit(f"Version inconnue : {n}. Disponibles : {', '.join(v)}")
    return names


def configure(src, *more):
    """Réutilise les sources déjà téléchargées par le dépôt principal, sans rien y écrire."""
    deps = REPO / "build" / "_deps"
    extra = [f"-DFETCHCONTENT_SOURCE_DIR_{d.upper()}={deps / (d + '-src')}" for d in ("imgui", "doctest")
             if (deps / (d + "-src") / "CMakeLists.txt").exists() or (deps / (d + "-src") / "imgui.h").exists()]
    subprocess.run(["cmake", "--preset", PRESET, *more, *extra], cwd=src, check=True, stdout=subprocess.DEVNULL)


def jobs():
    return str(max(2, (os.cpu_count() or 4) // 2))  # la moitié des cœurs : l'application en service reste fluide


def build(name):
    """Exécutable de la version, compilé seulement si la branche a avancé."""
    sha = git("rev-parse", versions()[name], cwd=REPO)
    dest = BASE / name
    app = dest / f"app-{sha[:10]}"
    if (app / EXE).exists():
        return app / EXE
    src = BASE / "_atelier"
    if not (src / ".git").exists():
        BASE.mkdir(parents=True, exist_ok=True)
        git("worktree", "prune", cwd=REPO)
        git("worktree", "add", "--detach", str(src), sha, cwd=REPO)
    else:
        git("checkout", "-q", "--detach", "--force", sha, cwd=src)
    print(f"== {label(name)} : compilation ({sha[:8]})", flush=True)
    if not (src / "build" / PRESET / "build.ninja").exists():
        configure(src, "-DCLAUDEDESK_BUILD_TESTS=OFF")
    if subprocess.run(["cmake", "--build", "--preset", PRESET, "-j", jobs()], cwd=src).returncode:
        print(f"!! {label(name)} ne compile pas.")
        return None
    out = src / "build" / PRESET
    # Nouveau dossier à chaque fois : on ne réécrit jamais un exécutable peut-être ouvert.
    tmp = dest / "app-en-cours"
    shutil.rmtree(tmp, ignore_errors=True)
    tmp.mkdir(parents=True)
    shutil.copy2(out / EXE, tmp / EXE)
    for dll in out.glob("*.dll"):
        shutil.copy2(dll, tmp / dll.name)
    shutil.copytree(out / "fonts", tmp / "fonts")
    for old in dest.glob("app-*"):
        if old not in (tmp, app):
            shutil.rmtree(old, ignore_errors=True)
    tmp.rename(app)
    return app / EXE


def prepare(where):
    """Données d'essai : réglages neutres et un dossier de travail avec un graphique."""
    (where / "data").mkdir(parents=True, exist_ok=True)
    (where / "travail").mkdir(exist_ok=True)
    (where / "travail" / "courbe.svg").write_text(SVG, encoding="utf-8")
    s = where / "data" / "settings.json"
    if not s.exists():
        s.write_text(json.dumps({"launchCount": 50, "tutorialSeen": True, "autoRefreshUsage": False, "cliUpdates": "off",
                                 "authMode": "subscription", "defaultConfig": {"model": "haiku"}}), encoding="utf-8")


def command(exe, where, *more):
    return [str(exe), "--data-dir", str(where / "data"), "--workspace", str(where / "projets"), "--cwd",
            str(where / "travail"), *more]


def launch(name):
    exe = build(name)
    if not exe:
        return
    where = BASE / name / "essai"
    first = not (where / "projets").exists()
    prepare(where)
    with open(BASE / name / "journal.txt", "w") as log:
        subprocess.Popen(command(exe, where, "--titre", label(name), *(["--panel", "example"] if first else [])), stdout=log,
                         stderr=log, stdin=subprocess.DEVNULL, start_new_session=True)
    print(f"{label(name)} est ouverte (données d'essai : {where}).")


def bmp_to_png(src, dst):
    """Sans dépendance : BMP 24 ou 32 bits non compressé de SDL → PNG."""
    b = src.read_bytes()
    off, = struct.unpack_from("<I", b, 10)
    w, h, _, bits = struct.unpack_from("<iiHH", b, 18)
    n, up = bits // 8, h > 0
    h = abs(h)
    stride = (w * n + 3) & ~3
    rows = bytearray()
    for y in range(h):
        p = off + (h - 1 - y if up else y) * stride
        line, rgb = b[p:p + w * n], bytearray(w * 3)
        rgb[0::3], rgb[1::3], rgb[2::3] = line[2::n], line[1::n], line[0::n]
        rows += b"\0" + rgb

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    dst.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                    + chunk(b"IDAT", zlib.compress(bytes(rows), 6)) + chunk(b"IEND", b""))


def capture(name, exe):
    # Pilote vidéo sans écran : aucune fenêtre ne s'ouvre et ne prend le clavier pendant que l'utilisateur travaille.
    env = dict(os.environ, SDL_VIDEO_DRIVER="dummy", SDL_RENDER_DRIVER="software")
    tmp = BASE / "_captures" / name
    shutil.rmtree(tmp, ignore_errors=True)
    seed = tmp / "graine"
    prepare(seed)
    shot = tmp / "c.bmp"

    def run(where, panel, size):
        shot.unlink(missing_ok=True)
        args = command(exe, where, "--size", size, "--nowait", "--screenshot", str(shot), "--after", "3")
        try:
            subprocess.run(args + (["--panel", panel] if panel else []), env=env, timeout=45, stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL)
        except subprocess.TimeoutExpired:
            pass
        return shot.exists()
    run(seed, "example", "1400x880")
    dest = OUT / name
    dest.mkdir(parents=True, exist_ok=True)
    missing = []
    for sid, title, panel, size in SCREENS:
        where = tmp / "essai"
        shutil.rmtree(where, ignore_errors=True)
        shutil.copytree(seed, where)
        (dest / f"{sid}.png").unlink(missing_ok=True)
        if run(where, panel, size):
            bmp_to_png(shot, dest / f"{sid}.png")
        else:
            missing.append(title)
    shutil.rmtree(tmp, ignore_errors=True)
    print(f"{label(name)} : {len(SCREENS) - len(missing)} captures" + (f", manquantes : {', '.join(missing)}" if missing else ""))


CSS = """body{margin:0;padding:24px;background:#1b1a18;color:#d8d4cc;font:15px/1.5 -apple-system,'Segoe UI',sans-serif}
h1{font-size:22px;margin:0 0 4px}h2{font-size:17px;margin:32px 0 10px}p{color:#9d978c;margin:0 0 12px}
.rang{display:grid;gap:14px;grid-template-columns:repeat(var(--n),minmax(0,1fr))}figure{margin:0}
img{width:100%;border:1px solid #3a3834;border-radius:6px;display:block}figcaption{color:#9d978c;font-size:13px;margin-bottom:4px}
.vide{border:1px dashed #3a3834;border-radius:6px;padding:40px 0;text-align:center;color:#6f6a62}a{color:inherit}
table{border-collapse:collapse;width:100%}td,th{text-align:left;padding:7px 10px;border-bottom:1px solid #33312d;vertical-align:top}
b.code{color:#e08a6a;white-space:nowrap}"""


def page():
    OUT.mkdir(parents=True, exist_ok=True)
    order = list(versions())
    found = sorted((d.name for d in OUT.iterdir() if d.is_dir() and d.name != "idees" and any(d.glob("*.png"))),
                   key=lambda n: (order.index(n) if n in order else 99, n))
    e = html.escape
    h = [f"<!DOCTYPE html><html lang=fr><meta charset=utf-8><title>Versions de ClaudeDesk</title><style>{CSS}</style>"
         f"<h1>Versions de ClaudeDesk</h1><p>{datetime.now():%d/%m/%Y %H:%M} · cliquer sur une image pour l'agrandir. Pour donner "
         "votre avis, citez les codes : « garder A-02, mettre B-05 dans A, abandonner C-01 ».</p>"]
    ideas = []
    for f in sorted((OUT / "idees").glob("*.json")) if (OUT / "idees").exists() else []:
        try:
            ideas.append(json.loads(f.read_text(encoding="utf-8")))
        except (ValueError, OSError):
            print(f"Fiche illisible : {f.name}")
    if ideas:
        h.append("<h2>Idées</h2><table><tr><th>Code<th>Page<th>Idée<th>Pourquoi<th>État</tr>")
        for i in ideas:
            h.append("<tr>" + "".join(f"<td>{c}" for c in (f"<b class=code>{e(str(i.get('code', '?')))}</b>",
                     *(e(str(i.get(k, ""))) for k in ("page", "idee", "pourquoi", "etat")))) + "</tr>")
        h.append("</table>")
    for sid, title, _, _ in SCREENS:
        h.append(f"<h2>{e(title)}</h2><div class=rang style='--n:{max(1, len(found))}'>")
        for v in found:
            img = f"{v}/{sid}.png"
            h.append(f"<figure><figcaption>{e(label(v))}</figcaption>" + (f"<a href='{img}'><img src='{img}' alt=''></a>"
                     if (OUT / img).exists() else "<div class=vide>pas de capture</div>") + "</figure>")
        h.append("</div>")
    (OUT / "index.html").write_text("\n".join(h), encoding="utf-8")
    print(f"Comparaison : {OUT / 'index.html'}")


def show():
    for n, ref in versions().items():
        print(f"  {n:<12} {label(n):<18} {git('log', '-1', '--format=%cd  %s', '--date=format:%d/%m %H:%M', ref, cwd=REPO)}")


def open_file(p):
    if WINDOWS:
        os.startfile(p)
    else:
        subprocess.run(["open" if platform.system() == "Darwin" else "xdg-open", str(p)])


def menu():
    print("Versions de ClaudeDesk\n")
    show()
    ans = input("\nVersions à ouvrir (ex. « a b »), « images » pour les comparer, Entrée pour quitter : ").strip().lower().split()
    if ans == ["images"]:
        do_captures([])
        open_file(OUT / "index.html")
    else:
        for n in pick(ans) if ans else []:
            launch(n)


def do_captures(names):
    for n in pick(names):
        exe = build(n)
        if exe:
            capture(n, exe)
    page()


def main():
    a = sys.argv[1:]
    if not a:
        return menu()
    cmd, rest = a[0], a[1:]
    if cmd == "liste":
        show()
    elif cmd == "lancer" and rest:
        for n in pick(rest):
            launch(n)
    elif cmd == "captures" and rest[:1] == ["--ici"] and len(rest) == 2:
        exe = Path.cwd() / "build" / PRESET / EXE
        if not exe.exists():
            sys.exit(f"Compiler d'abord : {exe} n'existe pas.")
        capture(rest[1], exe)
        page()
    elif cmd == "captures":
        do_captures(rest)
    elif cmd == "preparer":
        configure(Path.cwd())
    elif cmd == "verifier":
        if not (Path.cwd() / "build" / PRESET / "build.ninja").exists():
            configure(Path.cwd())
        for step in (["cmake", "--build", "--preset", PRESET, "-j", jobs()], ["ctest", "--preset", PRESET]):
            if subprocess.run(step).returncode:
                sys.exit(1)
    elif cmd == "page":
        page()
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
