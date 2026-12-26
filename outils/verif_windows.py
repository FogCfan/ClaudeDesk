#!/usr/bin/env python3
"""Vérifie depuis macOS ou Linux que les sources modifiées compilent encore pour Windows (compilation seule, sans lien).

  python3 outils/verif_windows.py              fichiers modifiés depuis main, plus ceux qui incluent un en-tête modifié
  python3 outils/verif_windows.py --depuis <branche ou commit>
  python3 outils/verif_windows.py --tout | src/ui/Theme.cpp …

Ne remplace pas une vraie compilation sous Windows : signale surtout les branches _WIN32 cassées. Le premier lancement
installe le compilateur zig (paquet Python « ziglang », ~100 Mo téléchargés) dans <dépôt>.versions/_zig.
"""
import os
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(subprocess.run(["git", "rev-parse", "--show-toplevel"], cwd=Path(__file__).resolve().parent, capture_output=True,
                           text=True, check=True).stdout.strip())
_c = Path(subprocess.run(["git", "rev-parse", "--git-common-dir"], cwd=ROOT, capture_output=True, text=True).stdout.strip())
REPO = (_c if _c.is_absolute() else ROOT / _c).resolve().parent
TOOLS = REPO.parent / (REPO.name + ".versions") / "_zig"


def git(*a):
    return subprocess.run(["git", *a], cwd=ROOT, capture_output=True, text=True, check=True).stdout.splitlines()


def sdk_roots():
    """Dossiers de SDK macOS où chercher zlib.h (le SDK actif d'abord)."""
    r = subprocess.run(["xcrun", "--show-sdk-path"], capture_output=True, text=True)
    roots = [r.stdout.strip()] if r.returncode == 0 and r.stdout.strip() else []
    roots.append("/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk")
    return roots


def main():
    if os.name == "nt":
        sys.exit("Sous Windows, compiler normalement : debug.bat build")
    py = TOOLS / "bin" / "python"
    if not py.exists():
        print("Installation du compilateur zig…", flush=True)
        subprocess.run([sys.executable, "-m", "venv", str(TOOLS)], check=True)
        subprocess.run([str(py), "-m", "pip", "install", "-q", "ziglang"], check=True)
    args = sys.argv[1:]
    sources = sorted(p for p in ROOT.glob("src/**/*.cpp") if not p.stem.endswith(("_posix", "_curl", "_mac")))
    if "--tout" in args:
        todo = sources
    elif args and args[0] != "--depuis":
        todo = [ROOT / a for a in args]
    else:
        ref = args[1] if len(args) > 1 else "main"
        base = git("merge-base", ref, "HEAD")[0]
        changed = {ROOT / f for f in git("diff", "--name-only", base) + git("ls-files", "-o", "--exclude-standard")}
        headers = {f.name for f in changed if f.suffix == ".h"}
        todo = [s for s in sources if s in changed or any(
            Path(i).name in headers for i in re.findall(r'#include "([^"]+)"', s.read_text(encoding="utf-8", errors="replace")))]
    if not todo:
        return print("Rien à vérifier.")
    imgui = next((d for d in (ROOT / "build/_deps/imgui-src", REPO / "build/_deps/imgui-src") if d.exists()), None)
    if not imgui:
        sys.exit("ImGui absent : compiler une fois en Debug d'abord.")
    doctest = [d for d in (ROOT / "build/_deps/doctest-src", REPO / "build/_deps/doctest-src") if d.exists()][:1]
    prefix = next(p for p in (Path("/opt/homebrew/include"), Path("/usr/local/include"), Path("/usr/include")) if (p / "SDL3").exists())
    with tempfile.TemporaryDirectory() as tmp:
        for lib in ("SDL3", "nlohmann"):  # seulement ces en-têtes : les autres du système ne valent pas pour Windows
            os.symlink(prefix / lib, Path(tmp) / lib)
        # zlib : seuls zlib.h et zconf.h (l'API est la même sous Windows), jamais tout le dossier du SDK
        zdir = next((d for d in (Path(sdk) / "usr/include" for sdk in sdk_roots()) if (d / "zlib.h").exists()), None)
        if not zdir:
            sys.exit("zlib.h introuvable dans le SDK macOS (installer les outils en ligne de commande).")
        for h in ("zlib.h", "zconf.h"):
            os.symlink(zdir / h, Path(tmp) / h)
        inc = [f"-I{p}" for p in (ROOT / "src", ROOT, tmp, imgui, imgui / "misc/cpp", imgui / "misc/freetype", imgui / "backends", *doctest)]

        def one(f):
            r = subprocess.run([str(py), "-m", "ziglang", "c++", "-target", "x86_64-windows-gnu", "-std=c++20", "-DUNICODE",
                                "-D_UNICODE", "-c", "-o", str(Path(tmp) / (f.stem + ".obj")), *inc, str(f)],
                               capture_output=True, text=True, cwd=ROOT)
            return f, r
        bad = 0
        with ThreadPoolExecutor(max(2, (os.cpu_count() or 4) // 2)) as pool:
            for f, r in pool.map(one, todo):
                if r.returncode:
                    bad += 1
                    print(f"ÉCHEC {f.relative_to(ROOT)}\n" + "\n".join(l for l in r.stderr.splitlines() if "error" in l)[:1500])
        print(f"{len(todo) - bad} fichier(s) sur {len(todo)} compilent pour Windows.")
        sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
