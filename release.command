#!/usr/bin/env bash
# ---------------------------------------------------------------------------
#  Équivalent macOS de release.bat : compile ClaudeDesk en Release puis le lance.
#    ./release.command          compile puis lance
#    ./release.command build    compile seulement
#  Double-cliquer dessus dans le Finder suffit. Première fois : tout est compilé ;
#  ensuite, seulement les fichiers modifiés (rien si rien n'a changé).
#  L'exécutable : build/mac-release/ClaudeDesk
# ---------------------------------------------------------------------------
cd "$(dirname "$0")" || exit 1
export PATH="$PATH:/opt/homebrew/bin:/usr/local/bin"

echo "== Compilation Release =="
if ! ./mac.sh release build; then
    echo
    echo "[ERREUR] La compilation a échoué (voir les messages ci-dessus)."
    [[ -t 0 ]] && read -n 1 -s -r -p "Appuyer sur une touche pour fermer."
    exit 1
fi

if [[ "${1:-}" == "build" ]]; then
    echo "OK : build/mac-release/ClaudeDesk"
    exit 0
fi
# Détaché du terminal : fermer la fenêtre ne ferme pas ClaudeDesk.
nohup ./build/mac-release/ClaudeDesk >/dev/null 2>&1 &
disown
echo "ClaudeDesk est lancé : cette fenêtre peut être fermée."
