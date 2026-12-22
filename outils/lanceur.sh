#!/usr/bin/env bash
# ---------------------------------------------------------------------------
#  Lanceur de ClaudeDesk : propose les mises à jour, les installe, ouvre l'application.
#  On ne le lance pas à la main : double-clic sur ClaudeDesk.command (macOS) ou
#  ClaudeDesk.bat (Windows). Compatible bash 3.2 (macOS) et bash de MSYS2.
#
#  Rangement (dans build/lanceur/, ignoré par git) :
#    application/   la version adoptée : celle qu'on ouvre (son commit dans application/commit)
#    candidate/     la version qu'on vient de compiler, pas encore essayée
#    precedente/    la version adoptée avant la dernière
#    journal.log    le détail de la dernière installation
#
#  Une installation = preparer → essayer → adopter ; en cas d'échec, revenir.
#
#  Variables réservées aux essais (outils/lanceur_test.sh) :
#    CLAUDEDESK_LANCEUR_DIALOGUE   programme : titre message bouton1 [bouton2] ; sort 0 = bouton1, 1 = bouton2
#    CLAUDEDESK_LANCEUR_COMPILER   commande qui remplace la compilation
#    CLAUDEDESK_LANCEUR_OUVRIR     programme qui reçoit l'exécutable à ouvrir, à la place de l'ouverture
#    CLAUDEDESK_LANCEUR_OUTILS     outils exigés avant de compiler
#    CLAUDEDESK_LANCEUR_DELAI      délai de « git fetch », en secondes
# ---------------------------------------------------------------------------
# Tout est dans des fonctions, lues en entier avant la dernière ligne : une mise à jour
# peut remplacer ce fichier pendant qu'il s'exécute.

set -u

preparer_environnement() {
    case "$OSTYPE" in
        msys*|cygwin*)
            SYSTEME=windows
            PATH="/usr/bin:$PATH"
            PRESET=release
            NOM_EXE=ClaudeDesk.exe
            export LANG=C.UTF-8 LC_ALL=C.UTF-8
            ;;
        *)
            SYSTEME=mac
            PATH="$PATH:/opt/homebrew/bin:/usr/local/bin"
            PRESET=mac-release
            NOM_EXE=ClaudeDesk
            export LC_ALL=en_US.UTF-8
            ;;
    esac
    RACINE=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P) || exit 1
    cd "$RACINE" || exit 1
    BASE="$RACINE/build/lanceur"
    APPLICATION="$BASE/application"
    CANDIDATE="$BASE/candidate"
    PRECEDENTE="$BASE/precedente"
    JOURNAL="$BASE/journal.log"
    EXE_COMPILE="$RACINE/build/$PRESET/$NOM_EXE"
    # Jamais de question de mot de passe dans la fenêtre : dépôt public.
    export GIT_TERMINAL_PROMPT=0 GCM_INTERACTIVE=never
    mkdir -p "$BASE" || exit 1
}

dire() { printf '%s\n' "$*"; }

chemin_lisible() {
    if [ "$SYSTEME" = windows ]; then cygpath -w "$1"; else printf '%s' "$1"; fi
}

# --- Fenêtres --------------------------------------------------------------

# dialogue titre message bouton1 [bouton2] : 0 = bouton1, 1 = bouton2 (ou fenêtre impossible).
dialogue() {
    if [ -n "${CLAUDEDESK_LANCEUR_DIALOGUE:-}" ]; then
        "$CLAUDEDESK_LANCEUR_DIALOGUE" "$@"
        return
    fi
    if [ "$SYSTEME" = windows ]; then
        LANCEUR_TITRE="$1" LANCEUR_MESSAGE="$2" LANCEUR_OUI="$3" LANCEUR_NON="${4:-}" \
            powershell.exe -NoProfile -STA -Command "$(cat "$RACINE/outils/lanceur_fenetre.ps1")" </dev/null
        return
    fi
    local reponse
    reponse=$(osascript - "$@" 2>>"$JOURNAL" <<'FIN'
on run argv
    tell me to activate
    if (count of argv) > 3 then
        set r to display dialog (item 2 of argv) with title (item 1 of argv) buttons {item 4 of argv, item 3 of argv} default button 2
    else
        set r to display dialog (item 2 of argv) with title (item 1 of argv) buttons {item 3 of argv} default button 1
    end if
    return button returned of r
end run
FIN
    ) || { dire "$2"; return 1; }
    [ "$reponse" = "$3" ]
}

message() {
    dire "$1"
    dialogue "ClaudeDesk" "$1" "OK" || true
}

# --- Git -------------------------------------------------------------------

trouver_git() {
    GIT=""
    if [ "$SYSTEME" = windows ]; then
        # Git for Windows d'abord : c'est lui qui connaît les réglages d'un clone qu'il a fait.
        local c
        for c in "/c/Program Files/Git/cmd/git.exe" "${LOCALAPPDATA:-}/Programs/Git/cmd/git.exe" /usr/bin/git; do
            if [ -x "$c" ]; then GIT="$c"; return 0; fi
        done
    else
        GIT=$(command -v git) || return 1
        # Sans les outils d'Apple, /usr/bin/git n'est qu'une invitation à les installer.
        if [ "$GIT" = /usr/bin/git ] && ! xcode-select -p >/dev/null 2>&1; then GIT=""; return 1; fi
        return 0
    fi
    GIT=$(command -v git) || return 1
}

depot() { "$GIT" -c core.quotepath=off "$@"; }

# Lance une commande et l'arrête si elle dépasse « secondes » (macOS n'a pas « timeout »).
avec_delai() {
    local limite=$(($1 * 5)) n=0 pid
    shift
    "$@" &
    pid=$!
    while kill -0 "$pid" 2>/dev/null; do
        if [ "$n" -ge "$limite" ]; then
            kill "$pid" 2>/dev/null
            sleep 1
            kill -9 "$pid" 2>/dev/null
            wait "$pid" 2>/dev/null
            return 124
        fi
        sleep 0.2
        n=$((n + 1))
    done
    wait "$pid"
}

chercher_nouveautes() {
    dire "Recherche de nouveautés…"
    avec_delai "${CLAUDEDESK_LANCEUR_DELAI:-20}" "$GIT" -c http.lowSpeedLimit=1000 -c http.lowSpeedTime=15 \
        fetch --quiet origin '+refs/heads/main:refs/remotes/origin/main' >/dev/null 2>&1 \
        || dire "Impossible de vérifier (pas de réseau ?)."
}

# Vrai si le dossier contient un travail en cours auquel il ne faut pas toucher.
travail_protege() {
    [ -n "$GIT" ] || return 0
    [ "$(depot symbolic-ref --quiet --short HEAD 2>/dev/null)" = main ] || return 0
    local modifies
    modifies=$(depot status --porcelain --untracked-files=no 2>/dev/null) || return 0
    [ -z "$modifies" ] || return 0
    # Commits locaux absents d'origin/main : en avance ou divergent.
    if depot rev-parse --quiet --verify refs/remotes/origin/main >/dev/null 2>&1; then
        [ "$(depot rev-list --count refs/remotes/origin/main..HEAD)" = 0 ] || return 0
    fi
    return 1
}

liste_nouveautes() { # depuis, jusqu'à
    local plage="$1..$2" total titre n=0
    depot rev-parse --quiet --verify "$1^{commit}" >/dev/null 2>&1 || plage="$2"
    total=$(depot rev-list --no-merges --count "$plage" 2>/dev/null) || return 0
    while IFS= read -r titre; do
        titre=$(printf '%s' "$titre" | sed 's/^[a-z]*([^)]*): //; s/^[a-z]*: //')
        [ "${#titre}" -le 80 ] || titre="${titre:0:79}…"
        printf '•  %s\n' "$titre"
        n=$((n + 1))
    done <<FIN
$(depot log --no-merges --max-count=6 --format=%s "$plage" 2>/dev/null)
FIN
    if [ "$((total - n))" = 1 ]; then echo "… et un autre changement"
    elif [ "$total" -gt "$n" ]; then echo "… et $((total - n)) autres changements"
    fi
}

# --- Application -----------------------------------------------------------

# Vrai si un ClaudeDesk lancé depuis ce dossier tourne. On ne l'arrête jamais.
application_ouverte() {
    if [ "$SYSTEME" = windows ]; then
        LANCEUR_DOSSIER="$(cygpath -w "$RACINE/build")\\" powershell.exe -NoProfile -Command \
            'if (Get-Process ClaudeDesk -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($env:LANCEUR_DOSSIER, [StringComparison]::OrdinalIgnoreCase) }) { exit 0 } else { exit 1 }' </dev/null
        return
    fi
    lsof -a -c ClaudeDesk -d txt -Fn 2>/dev/null | grep -qF "n$RACINE/build/"
}

commit_adopte() {
    if [ -f "$APPLICATION/commit" ]; then cat "$APPLICATION/commit"; fi
}

copier_application() { # exécutable compilé, dossier de destination
    local source_dir
    source_dir=$(dirname "$1")
    rm -rf "$2" && mkdir -p "$2" && cp -p "$1" "$2/$NOM_EXE" || return 1
    if [ -d "$source_dir/fonts" ]; then cp -R "$source_dir/fonts" "$2/fonts" || return 1; fi
    if [ "$SYSTEME" = windows ]; then
        local dll
        for dll in "$source_dir"/*.dll; do
            [ ! -f "$dll" ] || cp -p "$dll" "$2/" || return 1
        done
    fi
}

# Une version compilée à la main avant le lanceur devient la première « version adoptée ».
conserver_existante() {
    [ ! -x "$APPLICATION/$NOM_EXE" ] && [ -x "$EXE_COMPILE" ] && [ ! -e "$BASE/echec" ] || return 0
    copier_application "$EXE_COMPILE" "$APPLICATION" && echo inconnu >"$APPLICATION/commit"
}

ouvrir() {
    local exe="$APPLICATION/$NOM_EXE"
    # Travail en cours : une compilation faite à la main, plus récente, l'emporte.
    if [ "${1:-}" = travail ] && [ -x "$EXE_COMPILE" ] && [ ! -e "$BASE/echec" ] && [ "$EXE_COMPILE" -nt "$exe" ]; then
        exe="$EXE_COMPILE"
    fi
    if [ ! -x "$exe" ]; then
        message "ClaudeDesk n'a pas encore pu être préparé sur cet ordinateur."
        return 1
    fi
    dire "Ouverture de ClaudeDesk. Cette fenêtre peut être fermée."
    if [ -n "${CLAUDEDESK_LANCEUR_OUVRIR:-}" ]; then
        "$CLAUDEDESK_LANCEUR_OUVRIR" "$exe"
    elif [ "$SYSTEME" = windows ]; then
        MSYS2_ARG_CONV_EXCL='*' cmd.exe /c start "" "$(cygpath -w "$exe")" </dev/null
    else
        nohup "$exe" >/dev/null 2>&1 </dev/null &
        disown
    fi
}

# --- Installation : préparer, essayer, adopter, revenir --------------------

outils_presents() {
    local manquants="" o liste="${CLAUDEDESK_LANCEUR_OUTILS:-}"
    if [ -z "$liste" ]; then
        [ -z "${CLAUDEDESK_LANCEUR_COMPILER:-}" ] || return 0
        if [ "$SYSTEME" = windows ]; then
            PATH="/c/msys64/ucrt64/bin:$PATH"
            liste="cmake ninja g++"
        else
            liste="cmake ninja c++"
        fi
    fi
    for o in $liste; do
        command -v "$o" >/dev/null 2>&1 || manquants="$manquants $o"
    done
    if [ "$SYSTEME" = mac ] && ! xcode-select -p >/dev/null 2>&1; then
        message "Il manque les outils d'Apple. Ouvrez l'application Terminal, tapez cette ligne puis Entrée :

xcode-select --install"
        return 1
    fi
    [ -z "$manquants" ] && return 0
    local commande="brew install cmake ninja sdl3 nlohmann-json freetype" ou="l'application Terminal"
    if [ "$SYSTEME" = windows ]; then
        commande='pacman -S mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,sdl3,nlohmann-json,freetype}'
        ou="MSYS2 UCRT64"
    elif ! command -v brew >/dev/null 2>&1; then
        ou="l'application Terminal (après avoir installé Homebrew, voir brew.sh)"
    fi
    message "Il manque des outils :$manquants. Ouvrez $ou, tapez cette ligne puis Entrée :

$commande"
    return 1
}

compiler() {
    if [ -n "${CLAUDEDESK_LANCEUR_COMPILER:-}" ]; then
        bash -c "$CLAUDEDESK_LANCEUR_COMPILER"
    elif [ "$SYSTEME" = windows ]; then
        PATH="/c/msys64/ucrt64/bin:$PATH"
        { [ -f "build/$PRESET/build.ninja" ] || cmake --preset "$PRESET"; } && cmake --build --preset "$PRESET"
    else
        ./mac.sh release build
    fi
}

preparer() {
    local pid debut=$SECONDS avancement
    dire "Étape 1 sur 3 : préparation de la nouvelle version (quelques minutes la première fois)."
    compiler >>"$JOURNAL" 2>&1 </dev/null &
    pid=$!
    while kill -0 "$pid" 2>/dev/null; do
        avancement=$(tail -n 20 "$JOURNAL" | grep -o '^\[[0-9]*/[0-9]*\]' | tail -n 1)
        printf '\r   en cours %s — %d s   ' "$avancement" "$((SECONDS - debut))"
        sleep 1
    done
    printf '\n'
    wait "$pid" || return 1
    [ -x "$EXE_COMPILE" ] || return 1
    copier_application "$EXE_COMPILE" "$CANDIDATE" >>"$JOURNAL" 2>&1
}

# La nouvelle version s'ouvre sur des données jetables, prend une image d'elle-même et se ferme.
essayer() {
    local tmp code=0 a
    dire "Étape 2 sur 3 : essai de la nouvelle version (une fenêtre s'ouvre quelques secondes)."
    tmp=$(mktemp -d "${TMPDIR:-/tmp}/claudedesk-essai.XXXXXX") || return 1
    a="$tmp"
    [ "$SYSTEME" != windows ] || a=$(cygpath -m "$tmp")
    avec_delai 90 "$CANDIDATE/$NOM_EXE" --data-dir "$a/data" --workspace "$a/ws" \
        --nowait --screenshot "$a/x.bmp" --after 3 >>"$JOURNAL" 2>&1 </dev/null || code=$?
    dire "essai : code $code, image $([ -s "$tmp/x.bmp" ] && echo produite || echo absente)" >>"$JOURNAL"
    [ -s "$tmp/x.bmp" ] || [ "$code" != 0 ] || code=1
    rm -rf "$tmp"
    return "$code"
}

adopter() { # commit
    dire "Étape 3 sur 3 : mise en place."
    echo "$1" >"$CANDIDATE/commit" || return 1
    rm -rf "$PRECEDENTE"
    if [ -d "$APPLICATION" ]; then mv "$APPLICATION" "$PRECEDENTE" >>"$JOURNAL" 2>&1 || return 1; fi
    mv "$CANDIDATE" "$APPLICATION" >>"$JOURNAL" 2>&1 || return 1
    rm -f "$BASE/echec"
}

# Après un échec : la version adoptée reste (ou revient) en place.
revenir() {
    if [ ! -d "$APPLICATION" ] && [ -d "$PRECEDENTE" ]; then mv "$PRECEDENTE" "$APPLICATION"; fi
    rm -rf "$CANDIDATE"
    : >"$BASE/echec"
}

echec_installation() {
    revenir
    local suite="La version précédente va s'ouvrir."
    [ -x "$APPLICATION/$NOM_EXE" ] || suite=""
    message "La nouvelle version n'a pas pu être installée. $suite Envoyez ce fichier à la personne qui vous aide : $(chemin_lisible "$JOURNAL")"
}

installer() { # commit visé (vide : pas de git)
    : >"$JOURNAL"
    dire "$(date) — installation de ${1:-?}" >>"$JOURNAL"
    outils_presents || return 1
    if preparer && essayer && adopter "${1:-inconnu}"; then
        dire "La nouvelle version est installée."
        return 0
    fi
    echec_installation
    return 1
}

# Attend que ClaudeDesk soit fermé ; faux si la personne préfère plus tard.
attendre_fermeture() {
    while application_ouverte; do
        dialogue "ClaudeDesk" "ClaudeDesk est ouvert. Fermez-le, puis cliquez sur « Continuer »." \
            "Continuer" "Plus tard" || return 1
    done
}

# Un seul lanceur à la fois.
verrouiller() {
    if ! mkdir "$BASE/verrou" 2>/dev/null; then
        local pid
        pid=$(cat "$BASE/verrou/pid" 2>/dev/null)
        if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
            message "Une installation est déjà en cours. Patientez : ClaudeDesk s'ouvrira tout seul."
            return 1
        fi
    fi
    echo $$ >"$BASE/verrou/pid"
    trap 'rm -rf "$BASE/verrou"' EXIT
    trap 'exit 130' INT TERM HUP
}

principal() {
    preparer_environnement
    verrouiller || return 0
    trouver_git || true
    conserver_existante

    local installe="" adopte tete vise retard=0 code=0 intro
    [ ! -x "$APPLICATION/$NOM_EXE" ] || installe=oui

    if [ -z "$GIT" ]; then
        local aide="xcode-select --install   (dans l'application Terminal)"
        [ "$SYSTEME" != windows ] || aide="pacman -S git   (dans MSYS2 UCRT64)"
        message "Les mises à jour sont impossibles : l'outil « git » manque. Pour l'installer : $aide"
        [ -n "$installe" ] || { installer "" || return 2; }
        ouvrir
        return
    fi

    [ -z "$(depot remote 2>/dev/null)" ] || travail_protege || chercher_nouveautes

    if travail_protege; then
        dire "Des changements sont en cours dans ce dossier : pas de mise à jour."
        if [ -z "$installe" ] && [ ! -x "$EXE_COMPILE" ]; then
            installer "$(depot rev-parse HEAD 2>/dev/null)" || return 2
        fi
        ouvrir travail
        return
    fi

    tete=$(depot rev-parse HEAD)
    vise="$tete"
    if depot rev-parse --quiet --verify refs/remotes/origin/main >/dev/null; then
        retard=$(depot rev-list --count HEAD..refs/remotes/origin/main)
        [ "$retard" = 0 ] || vise=$(depot rev-parse refs/remotes/origin/main)
    fi
    adopte=$(commit_adopte)

    if [ -n "$installe" ]; then
        if [ "$adopte" = "$vise" ]; then
            ouvrir
            return
        fi
        intro="Nouveautés :"
        [ "$retard" != 0 ] || intro="La dernière version n'est pas encore installée. L'installer maintenant ?"
        if ! dialogue "Nouvelle version disponible" "$intro

$(liste_nouveautes "$adopte" "$vise")

L'installation prend quelques minutes." "Installer" "Plus tard"; then
            application_ouverte || ouvrir
            return
        fi
    fi

    # « Plus tard » ici laisse ouverte la version déjà en cours.
    attendre_fermeture || return 0

    if [ "$retard" != 0 ] && ! depot merge --ff-only --quiet refs/remotes/origin/main >>"$JOURNAL" 2>&1; then
        message "La mise à jour n'a pas pu être téléchargée dans ce dossier. Envoyez ce fichier à la personne qui vous aide : $(chemin_lisible "$JOURNAL")"
        [ -z "$installe" ] || { ouvrir; return 2; }
        vise="$tete"
    fi

    installer "$vise" || code=2
    if [ -x "$APPLICATION/$NOM_EXE" ]; then ouvrir || code=2; fi
    return "$code"
}

principal "$@"; exit $?
