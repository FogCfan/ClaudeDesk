#!/usr/bin/env bash
# ---------------------------------------------------------------------------
#  Lanceur de ClaudeDesk : propose les mises à jour, les installe, ouvre l'application.
#  On ne le lance pas à la main : double-clic sur ClaudeDesk.command (macOS) ou
#  ClaudeDesk.bat (Windows). Compatible bash 3.2 (macOS) et bash de MSYS2.
#
#  L'application ouverte s'en sert aussi, sans aucune fenêtre ni question :
#    lanceur.sh --preparer        compile et essaie la version visée pendant que ClaudeDesk tourne
#    lanceur.sh --basculer <pid>  attend la fin de ce processus, installe la version prête, rouvre
#  La version visée est le « main » local s'il est en avance sur origin/main, sinon origin/main.
#  L'état se lit dans build/lanceur/bascule.txt (format : docs/architecture.md, « Lanceur et bascule »).
#  Codes de sortie : 0 réussi (ou rien à faire) · 1 rien de prêt · 2 échec · 3 lanceur déjà occupé ·
#  4 l'application ne s'est pas fermée · 64 mauvais usage.
#
#  Rangement (dans build/lanceur/, ignoré par git) :
#    application/   la version adoptée : celle qu'on ouvre (son commit dans application/commit)
#    candidate/     la version qu'on vient de compiler, pas encore essayée
#    precedente/    la version adoptée avant la dernière
#    journal.log    le détail de la dernière installation
#    source/        sources et dossier de compilation de « --preparer » (worktree git détaché)
#    prete/         la version préparée et essayée, qui attend « --basculer »
#    bascule.txt    l'état pour l'application ; nouveautes.txt : le résumé des changements
#    fond.log       les messages des modes sans fenêtre
#
#  Une installation = preparer → essayer → adopter ; en cas d'échec, revenir.
#
#  Variables réservées aux essais (outils/lanceur_test.sh) :
#    CLAUDEDESK_LANCEUR_DIALOGUE   programme : titre message bouton1 [bouton2] ; sort 0 = bouton1, 1 = bouton2
#    CLAUDEDESK_LANCEUR_COMPILER   commande qui remplace la compilation
#    CLAUDEDESK_LANCEUR_OUVRIR     programme qui reçoit l'exécutable à ouvrir, à la place de l'ouverture
#    CLAUDEDESK_LANCEUR_OUTILS     outils exigés avant de compiler
#    CLAUDEDESK_LANCEUR_DELAI      délai de « git fetch », en secondes
#    CLAUDEDESK_LANCEUR_ATTENTE    attente maximale de la fermeture de l'application (120 s)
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
    SOURCE="$BASE/source"
    PRETE="$BASE/prete"
    ETAT="$BASE/bascule.txt"
    SILENCIEUX=""       # oui : aucune fenêtre (--preparer, --basculer)
    PRIORITE=""         # préfixe de la compilation
    EN_PREPARATION=""   # commit annoncé « preparation » et pas encore conclu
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
    [ -z "$SILENCIEUX" ] || return 0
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

# Vrai si un ClaudeDesk lancé depuis ce dossier (défaut : build/) tourne. On ne l'arrête jamais.
application_ouverte() {
    local dossier="${1:-$RACINE/build}"
    if [ "$SYSTEME" = windows ]; then
        LANCEUR_DOSSIER="$(cygpath -w "$dossier")\\" powershell.exe -NoProfile -Command \
            'if (Get-Process ClaudeDesk -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($env:LANCEUR_DOSSIER, [StringComparison]::OrdinalIgnoreCase) }) { exit 0 } else { exit 1 }' </dev/null
        return
    fi
    lsof -a -c ClaudeDesk -d txt -Fn 2>/dev/null | grep -qF "n$dossier/"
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
    demarrer "$exe"
}

demarrer() { # exécutable
    local exe="$1"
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
        $PRIORITE bash -c "$CLAUDEDESK_LANCEUR_COMPILER"
    elif [ "$SYSTEME" = windows ]; then
        PATH="/c/msys64/ucrt64/bin:$PATH"
        { [ -f "build/$PRESET/build.ninja" ] || $PRIORITE cmake --preset "$PRESET"; } \
            && $PRIORITE cmake --build --preset "$PRESET"
    else
        $PRIORITE ./mac.sh release build
    fi
}

preparer() { # dossier de destination (défaut : candidate/) ; compile le dossier courant
    local pid debut=$SECONDS avancement destination="${1:-$CANDIDATE}"
    dire "Étape 1 sur 3 : préparation de la nouvelle version (quelques minutes la première fois)."
    compiler >>"$JOURNAL" 2>&1 </dev/null &
    pid=$!
    while kill -0 "$pid" 2>/dev/null; do
        avancement=$(tail -n 20 "$JOURNAL" | grep -o '^\[[0-9]*/[0-9]*\]' | tail -n 1)
        [ -n "$SILENCIEUX" ] || printf '\r   en cours %s — %d s   ' "$avancement" "$((SECONDS - debut))"
        sleep 1
    done
    printf '\n'
    wait "$pid" || return 1
    [ -x "$EXE_COMPILE" ] || return 1
    copier_application "$EXE_COMPILE" "$destination" >>"$JOURNAL" 2>&1
}

# La nouvelle version s'ouvre sur des données jetables, prend une image d'elle-même et se ferme.
essayer() { # dossier de la version (défaut : candidate/)
    local tmp code=0 a dossier="${1:-$CANDIDATE}"
    [ -n "$SILENCIEUX" ] || dire "Étape 2 sur 3 : essai de la nouvelle version (une fenêtre s'ouvre quelques secondes)."
    tmp=$(mktemp -d "${TMPDIR:-/tmp}/claudedesk-essai.XXXXXX") || return 1
    a="$tmp"
    [ "$SYSTEME" != windows ] || a=$(cygpath -m "$tmp")
    avec_delai 90 "$dossier/$NOM_EXE" --data-dir "$a/data" --workspace "$a/ws" \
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
    # Une version préparée plus tôt est dépassée : ne plus l'annoncer.
    if [ -f "$ETAT" ]; then
        rm -rf "$PRETE"
        ecrire_etat rien "$1" "La nouvelle version est installée."
    fi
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

# Un seul lanceur à la fois. « mkdir » est atomique : le verrou d'un lanceur disparu (coupure)
# n'est repris que par celui qui réussit à créer « reprise-<pid disparu> ».
verrouiller() { # mode
    local pid n=0
    if ! mkdir "$BASE/verrou" 2>/dev/null; then
        pid=$(cat "$BASE/verrou/pid" 2>/dev/null)
        # Son détenteur vient peut-être tout juste de le créer.
        while [ -z "$pid" ] && [ "$n" -lt 2 ]; do
            sleep 1
            pid=$(cat "$BASE/verrou/pid" 2>/dev/null)
            n=$((n + 1))
        done
        [ -z "$pid" ] || ! kill -0 "$pid" 2>/dev/null || return 1
        if ! mkdir "$BASE/verrou/reprise-$pid" 2>/dev/null; then
            # Repris par un autre ; s'il a disparu à son tour, le prochain essai repartira de zéro.
            sleep 1
            [ "$(cat "$BASE/verrou/pid" 2>/dev/null)" != "$pid" ] || rm -rf "$BASE/verrou"
            return 1
        fi
    fi
    echo "$1" >"$BASE/verrou/mode"
    echo $$ >"$BASE/verrou/pid"
    trap liberer EXIT
    trap 'exit 130' INT TERM HUP
}

liberer() {
    if [ -n "$EN_PREPARATION" ]; then
        rm -rf "$PRETE.tmp"
        ecrire_etat echec "$EN_PREPARATION" "La préparation de la nouvelle version a été interrompue."
    fi
    [ "$(cat "$BASE/verrou/pid" 2>/dev/null)" != "$$" ] || rm -rf "$BASE/verrou"
}

# Double-clic alors qu'un autre lanceur travaille.
deja_occupe() {
    if [ "$(cat "$BASE/verrou/mode" 2>/dev/null)" != preparer ]; then
        message "Une installation est déjà en cours. Patientez : ClaudeDesk s'ouvrira tout seul."
        return
    fi
    local suite="Patientez quelques minutes, puis double-cliquez de nouveau."
    if [ -x "$APPLICATION/$NOM_EXE" ]; then
        if application_ouverte; then
            suite="ClaudeDesk est déjà ouvert et vous préviendra quand elle sera prête."
        else
            trouver_git || true
            rouvrir ""
            suite="ClaudeDesk s'ouvre avec la version actuelle et vous préviendra quand elle sera prête."
        fi
    fi
    message "Une nouvelle version est en cours de préparation. $suite"
}

# --- Bascule : préparer pendant que l'application tourne, installer après ----

# Écriture atomique : l'application ne lit jamais un fichier à moitié écrit.
ecrire_atomique() { # fichier ; contenu sur l'entrée standard
    local n=0
    cat >"$1.$$" || return 1
    # Sous Windows, le remplacement échoue tant que le fichier est ouvert en lecture.
    until mv -f "$1.$$" "$1" 2>/dev/null; do
        [ "$n" -lt 20 ] || { rm -f "$1.$$"; return 1; }
        sleep 0.1
        n=$((n + 1))
    done
}

ecrire_etat() { # etat commit message
    printf 'etat=%s\ncommit=%s\nmessage=%s\ndate=%s\n' "$1" "$2" "$3" "$(date '+%Y-%m-%dT%H:%M:%S%z')" \
        | ecrire_atomique "$ETAT"
}

mode_silencieux() {
    preparer_environnement
    SILENCIEUX=oui
    # Hérités de qui nous lance, ils détourneraient git vers un autre dépôt.
    unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_COMMON_DIR
    # Plus rien vers l'appelant : l'application peut se fermer, ses tubes avec elle.
    exec </dev/null >>"$BASE/fond.log" 2>&1
}

# Pose VISE (vide : ne rien préparer, RAISON dit pourquoi).
choisir_version() {
    local local_main distant
    VISE="" RAISON="Aucune version à préparer dans ce dossier."
    local_main=$(depot rev-parse --quiet --verify 'refs/heads/main^{commit}')
    distant=$(depot rev-parse --quiet --verify 'refs/remotes/origin/main^{commit}')
    if [ -z "$distant" ]; then VISE="$local_main"
    elif [ -z "$local_main" ]; then VISE="$distant"
    elif depot merge-base --is-ancestor "$distant" "$local_main"; then VISE="$local_main"
    elif depot merge-base --is-ancestor "$local_main" "$distant"; then VISE="$distant"
    else RAISON="La branche main de ce dossier et celle en ligne ont divergé : rien n'a été préparé."
    fi
}

# Met les sources à part sur ce commit. Ne touche jamais au dossier de l'utilisateur.
source_a_jour() { # commit
    # Sans ce test, « git -C » remonterait jusqu'au dépôt de l'utilisateur.
    if [ -f "$SOURCE/.git" ] && "$GIT" -C "$SOURCE" rev-parse --git-dir >/dev/null 2>&1; then
        "$GIT" -C "$SOURCE" checkout --quiet --force --detach "$1"
    else
        rm -rf "$SOURCE"
        depot worktree add --quiet --force --detach "$SOURCE" "$1"
    fi
}

# Essai sans fenêtre ni prise du premier plan : pilote vidéo factice de SDL, rendu logiciel.
essayer_sans_fenetre() { # dossier de la version
    (
        export SDL_VIDEO_DRIVER=dummy SDL_RENDER_DRIVER=software
        essayer "$1"
    )
}

echec_preparation() { # message
    EN_PREPARATION=""
    rm -rf "$PRETE" "$PRETE.tmp"
    dire "$1" >>"$JOURNAL"
    ecrire_etat echec "$VISE" "$1"
}

mode_preparer() {
    mode_silencieux
    verrouiller preparer || return 3
    : >"$BASE/fond.log"
    VISE=""
    if ! trouver_git; then
        ecrire_etat echec "" "L'outil git manque : les mises à jour sont impossibles."
        return 2
    fi
    if ! depot rev-parse --git-dir >/dev/null 2>&1; then
        ecrire_etat rien "" "Ce dossier ne permet pas les mises à jour."
        return 0
    fi
    conserver_existante
    [ -z "$(depot remote)" ] || chercher_nouveautes
    choisir_version
    if [ -z "$VISE" ]; then
        rm -rf "$PRETE"
        ecrire_etat rien "" "$RAISON"
        return 0
    fi

    local adopte
    adopte=$(commit_adopte)
    # Déjà installée, ou plus ancienne que ce qui est installé.
    if [ "$adopte" = "$VISE" ] || depot merge-base --is-ancestor "$VISE" "$adopte" 2>/dev/null; then
        rm -rf "$PRETE"
        ecrire_etat rien "$VISE" "ClaudeDesk est à jour."
        return 0
    fi
    liste_nouveautes "$adopte" "$VISE" | ecrire_atomique "$BASE/nouveautes.txt"
    if [ -x "$PRETE/$NOM_EXE" ] && [ -e "$PRETE/essayee" ] && [ "$(cat "$PRETE/commit" 2>/dev/null)" = "$VISE" ]; then
        ecrire_etat prete "$VISE" "Nouvelle version prête."
        return 0
    fi

    EN_PREPARATION="$VISE"
    ecrire_etat preparation "$VISE" "Préparation de la nouvelle version…"
    : >"$JOURNAL"
    dire "$(date) — préparation de $VISE" >>"$JOURNAL"
    if ! outils_presents >>"$JOURNAL"; then
        echec_preparation "Il manque des outils : double-cliquez sur le lanceur pour savoir lesquels."
        return 2
    fi
    if ! source_a_jour "$VISE" >>"$JOURNAL" 2>&1; then
        echec_preparation "Les sources de la nouvelle version n'ont pas pu être extraites."
        return 2
    fi
    rm -rf "$PRETE" "$PRETE.tmp"
    if ! (
        cd "$SOURCE" || exit 1
        EXE_COMPILE="$SOURCE/build/$PRESET/$NOM_EXE"
        ! command -v nice >/dev/null 2>&1 || PRIORITE="nice -n 10"
        preparer "$PRETE.tmp"
    ); then
        echec_preparation "La compilation de la nouvelle version a échoué."
        return 2
    fi
    if ! essayer_sans_fenetre "$PRETE.tmp"; then
        echec_preparation "La nouvelle version ne démarre pas correctement."
        return 2
    fi
    if ! { echo "$VISE" >"$PRETE.tmp/commit" && : >"$PRETE.tmp/essayee" && mv "$PRETE.tmp" "$PRETE"; }; then
        echec_preparation "La nouvelle version n'a pas pu être mise de côté."
        return 2
    fi
    EN_PREPARATION=""
    ecrire_etat prete "$VISE" "Nouvelle version prête."
}

# Exécutable de ce dossier que fait tourner le processus (vide si on ne le sait pas).
executable_du_processus() { # pid
    local chemin
    if [ "$SYSTEME" = windows ]; then
        chemin=$(powershell.exe -NoProfile -Command "(Get-Process -Id $1 -ErrorAction SilentlyContinue).Path" </dev/null | tr -d '\r')
        [ -z "$chemin" ] || chemin=$(cygpath -u "$chemin")
    else
        chemin=$(lsof -a -p "$1" -d txt -Fn 2>/dev/null | sed -n 's/^n//p' | grep "/$NOM_EXE\$" | head -n 1)
    fi
    case "$chemin" in "$RACINE/build/"*) printf '%s' "$chemin" ;; esac
}

# Attend la fin du processus, sans jamais l'arrêter. Sous Windows, « pid » est celui de Windows.
attendre_fin() { # pid secondes
    if [ "$SYSTEME" = windows ]; then
        powershell.exe -NoProfile -Command \
            "Wait-Process -Id $1 -Timeout $2 -ErrorAction SilentlyContinue; if (Get-Process -Id $1 -ErrorAction SilentlyContinue) { exit 1 } else { exit 0 }" </dev/null
        return
    fi
    local fin=$((SECONDS + $2))
    while kill -0 "$1" 2>/dev/null; do
        [ "$SECONDS" -lt "$fin" ] || return 1
        sleep 0.2
    done
}

# Rouvre ce qui tournait ; à défaut, ce qu'un double-clic ouvrirait.
rouvrir() { # exécutable qui tournait (ou vide)
    if [ -n "$1" ] && [ -x "$1" ]; then demarrer "$1"
    elif travail_protege; then ouvrir travail
    else ouvrir
    fi
}

echec_bascule() { # commit exécutable-qui-tournait message
    if [ ! -d "$APPLICATION" ] && [ -d "$PRECEDENTE" ]; then mv "$PRECEDENTE" "$APPLICATION"; fi
    rm -rf "$CANDIDATE" "$PRETE"
    ecrire_etat echec "$1" "$3"
    rouvrir "$2"
}

mode_basculer() { # pid
    local pid="$1" attente="${CLAUDEDESK_LANCEUR_ATTENTE:-120}" en_cours commit="" limite
    mode_silencieux
    trap '' HUP   # doit survivre à l'application qui l'a lancé
    en_cours=$(executable_du_processus "$pid")
    limite=$((SECONDS + (attente < 30 ? attente : 30)))
    until verrouiller basculer; do
        if [ "$SECONDS" -ge "$limite" ]; then
            # L'application se ferme sans doute : la personne doit la retrouver.
            attendre_fin "$pid" "$attente" || return 4
            trouver_git || true
            rouvrir "$en_cours"
            return 3
        fi
        sleep 1
    done
    trap '' HUP
    trouver_git || true
    conserver_existante
    [ ! -f "$PRETE/commit" ] || commit=$(cat "$PRETE/commit")

    if ! attendre_fin "$pid" "$attente" || ! attendre_dossier_libre "$attente"; then
        [ -z "$commit" ] || ecrire_etat prete "$commit" "ClaudeDesk ne s'est pas fermé : rien n'a été changé."
        return 4
    fi
    if [ -z "$commit" ] || [ ! -x "$PRETE/$NOM_EXE" ]; then
        ecrire_etat rien "$(commit_adopte)" "Aucune nouvelle version n'est prête."
        rouvrir "$en_cours"
        return 1
    fi
    if [ ! -e "$PRETE/essayee" ] && ! essayer_sans_fenetre "$PRETE"; then
        echec_bascule "$commit" "$en_cours" "La nouvelle version ne démarre pas correctement : la précédente a été rouverte."
        return 2
    fi
    rm -f "$PRETE/essayee"
    if ! { rm -rf "$CANDIDATE" && mv "$PRETE" "$CANDIDATE" && adopter "$commit"; }; then
        echec_bascule "$commit" "$en_cours" "La nouvelle version n'a pas pu être mise en place : la précédente a été rouverte."
        return 2
    fi
    # Plus récente que toute compilation faite à la main : le double-clic suivant ne doit pas revenir en arrière.
    touch "$APPLICATION/$NOM_EXE"
    # Dossier propre, sur main et simplement en retard : on l'avance. Sinon on n'y touche pas.
    if ! travail_protege && depot merge-base --is-ancestor HEAD "$commit" 2>/dev/null; then
        depot merge --ff-only --quiet "$commit" >>"$JOURNAL" 2>&1 || dire "dossier laissé tel quel" >>"$JOURNAL"
    fi
    ecrire_etat rien "$commit" "La nouvelle version est installée."
    ouvrir || return 2
}

# Une autre fenêtre lancée depuis application/ empêche de la remplacer.
attendre_dossier_libre() { # secondes
    local fin=$((SECONDS + $1))
    while application_ouverte "$APPLICATION"; do
        [ "$SECONDS" -lt "$fin" ] || return 1
        sleep 1
    done
}

principal() {
    case "${1:-}" in
        "") installer_et_ouvrir ;;
        --preparer) mode_preparer ;;
        --basculer)
            case "${2:-}" in
                ''|0*|*[!0-9]*) dire "usage : lanceur.sh --basculer <pid>"; return 64 ;;
            esac
            mode_basculer "$2"
            ;;
        *) dire "usage : lanceur.sh [--preparer | --basculer <pid>]"; return 64 ;;
    esac
}

# Le double-clic.
installer_et_ouvrir() {
    preparer_environnement
    verrouiller installer || { deja_occupe; return 0; }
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
