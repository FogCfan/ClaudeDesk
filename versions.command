#!/usr/bin/env bash
# Double-clic : choisir une ou plusieurs versions de l'interface à ouvrir, ou les comparer en images (outils/versions.py).
cd "$(dirname "$0")" || exit 1
export PATH="$PATH:/opt/homebrew/bin:/usr/local/bin"
python3 outils/versions.py "$@"
