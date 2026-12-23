#!/usr/bin/env bash
# ---------------------------------------------------------------------------
#  Essais du lanceur : faux « origin » local, clone, fausses fenêtres et fausse
#  compilation, le tout dans un dossier temporaire. Ne touche pas à ce dépôt.
#      bash outils/lanceur_test.sh          (GARDER=1 : conserve le dossier)
#  Demande un compilateur C (« déjà ouverte » : il faut un vrai processus ClaudeDesk).
# ---------------------------------------------------------------------------
set -u

ICI=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)
T=$(mktemp -d "${TMPDIR:-/tmp}/lanceur-essais.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
OCCUPANT=""
menage() {
    [ -z "$OCCUPANT" ] || kill "$OCCUPANT" 2>/dev/null
    [ -n "${GARDER:-}" ] && echo "Dossier conservé : $T" || rm -rf "$T"
}
trap menage EXIT

case "$OSTYPE" in
    msys*|cygwin*) PRESET=release; NOM=ClaudeDesk.exe ;;
    *) PRESET=mac-release; NOM=ClaudeDesk ;;
esac

export GIT_CONFIG_GLOBAL="$T/gitconfig" GIT_CONFIG_NOSYSTEM=1
printf '[user]\n name = Essai\n email = essai@example.invalid\n[init]\n defaultBranch = main\n[core]\n autocrlf = false\n' >"$GIT_CONFIG_GLOBAL"

# Fausse fenêtre : note ce qu'on lui montre, répond selon $T/reponses (défaut : premier bouton).
cat >"$T/dialogue" <<'FIN'
#!/usr/bin/env bash
printf '=== %s\n%s\n[%s|%s]\n' "$1" "$2" "$3" "${4:-}" >>"$T/fenetres"
r=$(head -n 1 "$T/reponses" 2>/dev/null)
[ -z "$r" ] || { tail -n +2 "$T/reponses" >"$T/reponses.n"; mv "$T/reponses.n" "$T/reponses"; }
[ "$r" = fermer ] && { kill "$(cat "$T/occupant")"; sleep 1; exit 0; }
[ "$r" != non ]
FIN

# Fausse compilation : « l'application » est un script portant la version du dépôt.
cat >"$T/compiler" <<'FIN'
#!/usr/bin/env bash
[ ! -e "$T/casser-compilation" ] || { echo "erreur: compilation cassée"; exit 1; }
echo "[1/1] Faux objet"
pwd -P >>"$T/compilations"
ps -o nice= -p $$ 2>/dev/null | tr -d ' ' >"$T/priorite"
[ -s "$T/priorite" ] || nice >"$T/priorite"      # MSYS : « ps » sans « -o »
while [ -e "$T/compilation-lente" ]; do sleep 0.2; done
v=$(cat version)
mkdir -p "build/$PRESET/fonts" && echo police >"build/$PRESET/fonts/f"
rm -f "build/$PRESET/$NOM"
{
    echo '#!/usr/bin/env bash'
    echo "version='$v'"
    cat <<'APP'
if [ "${1:-}" = --data-dir ]; then
    echo "${SDL_VIDEO_DRIVER:-ecran}" >"$T/pilote"
    [ ! -e "$T/casser-essai" ] || exit 3
    [ -f "$(dirname "$0")/fonts/f" ] || exit 4
    while [ $# -gt 0 ]; do [ "$1" != --screenshot ] || echo image >"$2"; shift; done
    exit 0
fi
echo "$version $0" >>"$T/ouvertures"
APP
} >"build/$PRESET/$NOM"
chmod +x "build/$PRESET/$NOM"
FIN
chmod +x "$T/dialogue" "$T/compiler"
export T PRESET NOM

export CLAUDEDESK_LANCEUR_DIALOGUE="$T/dialogue" CLAUDEDESK_LANCEUR_COMPILER="$T/compiler"

# Dépôt « origin » (publier = y committer) → clone de l'utilisateur.
git init --quiet "$T/origin"
mkdir -p "$T/origin/outils"
cp "$ICI/lanceur.sh" "$T/origin/outils/"
echo 'build/' >"$T/origin/.gitignore"
publier() { # version
    (cd "$T/origin" && echo "$1" >version && git add -A && git commit --quiet -m "feat: nouveauté $1") || { echo "publication impossible"; exit 1; }
}
publier v1
git clone --quiet "$T/origin" "$T/clone"
L="$T/clone/build/lanceur"

N=0 ECHECS=0 CAS=""
lancer() {
    : >"$T/fenetres"
    : >"$T/ouvertures.avant"
    [ ! -f "$T/ouvertures" ] || cp "$T/ouvertures" "$T/ouvertures.avant"
    "$BASH" "$T/clone/outils/lanceur.sh" "$@" >"$T/sortie" 2>&1
    CODE=$?
}
# Version ouverte par le dernier lancement (l'application est détachée : on l'attend un peu).
ouverte() {
    local n=0
    while [ "$n" -lt 30 ]; do
        if [ "$(wc -l <"$T/ouvertures" 2>/dev/null || echo 0)" -gt "$(wc -l <"$T/ouvertures.avant")" ]; then
            tail -n 1 "$T/ouvertures" | cut -d' ' -f1
            return
        fi
        sleep 0.1
        n=$((n + 1))
    done
    echo aucune
}
cas() { N=$((N + 1)); CAS="$1"; OK=1; }
verifier() { # libellé, commande…
    local l="$1"
    shift
    "$@" || { OK=0; echo "   ✗ $CAS : $l (code $CODE)"; sed 's/^/      /' "$T/sortie" "$T/fenetres"; }
}
fin() { if [ "$OK" = 1 ]; then echo "ok      $CAS"; else echo "ÉCHEC   $CAS"; ECHECS=$((ECHECS + 1)); fi; }
egal() { [ "$1" = "$2" ] || { echo "   attendu « $2 », obtenu « $1 »"; return 1; }; }
fenetre() { grep -qF -- "$1" "$T/fenetres"; }
sans_fenetre() { [ ! -s "$T/fenetres" ]; }
adopte() { cat "$L/application/commit"; }
tete() { git -C "$T/clone" rev-parse HEAD; }
repondre() { printf '%s\n' "$@" >"$T/reponses"; }

cas "premier lancement : compile puis ouvre"
lancer
verifier "code 0" egal "$CODE" 0
verifier "v1 ouverte" egal "$(ouverte)" v1
verifier "commit adopté" egal "$(adopte)" "$(tete)"
verifier "aucune fenêtre" sans_fenetre
fin

cas "à jour : ouvre sans rien demander"
lancer
verifier "aucune fenêtre" sans_fenetre
verifier "v1" egal "$(ouverte)" v1
fin

cas "pas de réseau : ouvre sans rien demander"
git -C "$T/clone" remote set-url origin "$T/nulle-part.git"
lancer
verifier "aucune fenêtre" sans_fenetre
verifier "v1" egal "$(ouverte)" v1
git -C "$T/clone" remote set-url origin "$T/origin"
fin

publier v2
cas "« Plus tard » : rien n'est téléchargé"
avant=$(tete)
repondre non
lancer
verifier "fenêtre" fenetre "Nouvelle version disponible"
verifier "titre du commit" fenetre "nouveauté v2"
verifier "boutons" fenetre "[Installer|Plus tard]"
verifier "v1" egal "$(ouverte)" v1
verifier "HEAD inchangé" egal "$(tete)" "$avant"
fin

cas "installation réussie"
lancer
verifier "code 0" egal "$CODE" 0
verifier "v2 ouverte" egal "$(ouverte)" v2
verifier "commit adopté" egal "$(adopte)" "$(git -C "$T/origin" rev-parse main)"
verifier "précédente gardée" test -x "$L/precedente/$NOM"
fin

publier v3
cas "compilation en échec : version précédente"
touch "$T/casser-compilation"
lancer
verifier "code 2" egal "$CODE" 2
verifier "v2 ouverte" egal "$(ouverte)" v2
verifier "journal indiqué" fenetre "journal.log"
verifier "cause au journal" grep -q "compilation cassée" "$L/journal.log"
verifier "code avancé" egal "$(tete)" "$(git -C "$T/origin" rev-parse main)"
rm "$T/casser-compilation"
fin

cas "nouvelle tentative proposée après échec"
repondre non
lancer
verifier "proposée" fenetre "pas encore installée"
verifier "titre" fenetre "nouveauté v3"
verifier "v2" egal "$(ouverte)" v2
lancer
verifier "v3 installée" egal "$(ouverte)" v3
verifier "commit adopté" egal "$(adopte)" "$(tete)"
fin

publier v4
cas "essai en échec : version précédente"
touch "$T/casser-essai"
lancer
verifier "code 2" egal "$CODE" 2
verifier "v3 ouverte" egal "$(ouverte)" v3
verifier "message" fenetre "n'a pas pu être installée"
verifier "candidate retirée" test ! -e "$L/candidate"
rm "$T/casser-essai"
# La compilation a produit v4 (refusée) : elle ne doit pas être ouverte à la place de v3.
repondre non
lancer
verifier "toujours v3" egal "$(ouverte)" v3
lancer
verifier "v4 installée" egal "$(ouverte)" v4
fin

publier v5
cas "fichiers suivis modifiés : aucune mise à jour"
echo mien >>"$T/clone/version"
avant=$(tete)
lancer
verifier "aucune fenêtre" sans_fenetre
verifier "v4" egal "$(ouverte)" v4
verifier "HEAD inchangé" egal "$(tete)" "$avant"
verifier "travail intact" grep -q mien "$T/clone/version"
git -C "$T/clone" checkout --quiet -- version
fin

cas "autre branche que main : aucune mise à jour"
git -C "$T/clone" checkout --quiet -b essai-perso
lancer
verifier "aucune fenêtre" sans_fenetre
verifier "v4" egal "$(ouverte)" v4
git -C "$T/clone" checkout --quiet main
fin

cas "commits locaux en avance : aucune mise à jour"
git -C "$T/clone" commit --quiet --allow-empty -m "local"
avant=$(tete)
lancer     # origin a aussi avancé : historiques divergents
verifier "divergent, aucune fenêtre" sans_fenetre
verifier "v4" egal "$(ouverte)" v4
verifier "HEAD inchangé" egal "$(tete)" "$avant"
git -C "$T/clone" reset --quiet --hard HEAD~1     # clone jetable des essais
git -C "$T/clone" merge --quiet --ff-only origin/main
git -C "$T/clone" commit --quiet --allow-empty -m "local"
lancer
verifier "en avance, aucune fenêtre" sans_fenetre
git -C "$T/clone" reset --quiet --hard HEAD~1
fin

cas "application déjà ouverte : demande de la fermer, sans compiler"
cat >"$T/occupant.c" <<'FIN'
#include <unistd.h>
int main(void) { sleep(120); return 0; }
FIN
cp "$L/application/$NOM" "$T/application.sauvee"
if cc -o "$T/occupant-bin" "$T/occupant.c" 2>/dev/null; then
    mkdir -p "$T/clone/build/debug" && cp "$T/occupant-bin" "$T/clone/build/debug/$NOM"
    "$T/clone/build/debug/$NOM" & OCCUPANT=$!
    disown
    echo "$OCCUPANT" >"$T/occupant"
    sleep 1
    repondre oui non
    lancer
    verifier "demande" fenetre "Fermez-le"
    verifier "rien d'ouvert" egal "$(ouverte)" aucune
    verifier "rien de compilé" egal "$(cat "$T/clone/build/$PRESET/$NOM" | grep -c "version='v5'")" 0
    verifier "processus vivant" kill -0 "$OCCUPANT"
    repondre oui fermer     # « Installer », puis la personne ferme ClaudeDesk et clique « Continuer »
    lancer
    verifier "v5 après fermeture" egal "$(ouverte)" v5
    sleep 1
    OCCUPANT=""
else
    OK=0
    echo "   ✗ compilateur C absent"
fi
fin

publier v6
cas "fichier non suivi qui gêne : rien n'est écrasé"
echo nouveau >"$T/origin/ajout"
publier v7
echo a-moi >"$T/clone/ajout"
lancer
verifier "message" fenetre "n'a pas pu être téléchargée"
verifier "fichier intact" grep -q a-moi "$T/clone/ajout"
verifier "v5 ouverte" egal "$(ouverte)" v5
rm "$T/clone/ajout"
fin

cas "deux lanceurs à la fois : le second s'efface"
mkdir -p "$L/verrou" && echo $$ >"$L/verrou/pid"
lancer
verifier "message" fenetre "déjà en cours"
verifier "rien d'ouvert" egal "$(ouverte)" aucune
rm -rf "$L/verrou"
fin

cas "outil manquant : commande à lancer"
repondre oui oui
CLAUDEDESK_LANCEUR_OUTILS="outil-absent" lancer
verifier "outil nommé" fenetre "outil-absent"
verifier "commande" fenetre "cmake ninja sdl3"
verifier "v5 ouverte" egal "$(ouverte)" v5
fin

cas "version compilée à la main avant le lanceur : conservée si l'installation échoue"
rm -rf "$L"
# Binaire présent, d'une version reconnaissable, sans aucune trace du lanceur.
(cd "$T/clone" && echo v-main >version && "$T/compiler" >/dev/null && git checkout --quiet -- version)
touch "$T/casser-compilation"
lancer
verifier "proposée" fenetre "Nouvelle version disponible"
verifier "ancienne ouverte" egal "$(ouverte)" v-main
rm "$T/casser-compilation"
fin

# --- Préparer pendant que l'application tourne, basculer ensuite -----------

etat() { sed -n "s/^${1:-etat}=//p" "$L/bascule.txt" 2>/dev/null; }
origine() { git -C "$T/origin" rev-parse main; }
compilations() { wc -l <"$T/compilations" | tr -d ' '; }
absent() { [ ! -e "$1" ]; }
# Tout ce que le lanceur ne doit pas toucher : état git, fichiers, version compilée à la main.
empreinte() {
    (
        cd "$T/clone" || exit 1
        git status --porcelain
        git symbolic-ref HEAD
        git rev-parse HEAD
        git stash list
        find . -path ./.git -prune -o -path ./build/lanceur -prune -o -type f -print | sort | while IFS= read -r f; do
            cksum "$f"
        done
    )
}
# Clone neuf, application installée.
repartir() {
    rm -rf "$T/clone" "$T/reponses"
    git clone --quiet "$T/origin" "$T/clone"
    lancer
    ouverte >/dev/null
}
# Une « application » en cours : un processus qui se ferme seul après « secondes ».
application_en_cours() { sleep "$1" & APPLI=$!; disown; }

repartir
publier w1
cas "préparer, origin/main en avance : prête, sans rien toucher"
avant=$(empreinte)
adopte_avant=$(adopte)
rm -f "$T/pilote"
lancer --preparer
verifier "code 0" egal "$CODE" 0
verifier "état" egal "$(etat)" prete
verifier "commit" egal "$(etat commit)" "$(origine)"
verifier "date" test -n "$(etat date)"
verifier "message" test -n "$(etat message)"
verifier "nouveautés" grep -q "nouveauté w1" "$L/nouveautes.txt"
verifier "aucune fenêtre" sans_fenetre
verifier "rien d'ouvert" egal "$(ouverte)" aucune
verifier "essai sans écran" egal "$(cat "$T/pilote")" dummy
verifier "priorité basse" test "$(cat "$T/priorite")" -gt 0
verifier "compilé à part" egal "$(tail -n 1 "$T/compilations")" "$L/source"
verifier "application intacte" egal "$(adopte)" "$adopte_avant"
verifier "dossier intact" egal "$(empreinte)" "$avant"
fin

cas "préparer deux fois : déjà prête, rien à recompiler"
n=$(compilations)
lancer --preparer
verifier "code 0" egal "$CODE" 0
verifier "état" egal "$(etat)" prete
verifier "pas de compilation" egal "$(compilations)" "$n"
fin

cas "bascule : attend la fin du processus, installe, rouvre, avance le dossier"
application_en_cours 3
: >"$T/ouvertures.avant"
[ ! -f "$T/ouvertures" ] || cp "$T/ouvertures" "$T/ouvertures.avant"
"$BASH" "$T/clone/outils/lanceur.sh" --basculer "$APPLI" >"$T/sortie" 2>&1 &
BASCULE=$!
sleep 1
verifier "attend" egal "$(adopte)" "$(tete)"
kill -HUP "$BASCULE"     # la fermeture de l'application ne doit pas l'emporter
wait "$BASCULE"; CODE=$?
verifier "code 0" egal "$CODE" 0
verifier "nouvelle version ouverte" egal "$(ouverte)" w1
verifier "adoptée" egal "$(adopte)" "$(origine)"
verifier "dossier avancé" egal "$(tete)" "$(origine)"
verifier "précédente gardée" test -x "$L/precedente/$NOM"
verifier "état" egal "$(etat)" rien
verifier "plus rien de prêt" absent "$L/prete"
verifier "verrou rendu" absent "$L/verrou"
lancer
verifier "double-clic : aucune fenêtre" sans_fenetre
verifier "double-clic : w1" egal "$(ouverte)" w1
lancer --preparer
verifier "rien à préparer" egal "$(etat)" rien
fin

cas "préparer, main local en avance : c'est lui qui est préparé"
(cd "$T/clone" && echo w-local >version && git commit --quiet -am "feat: travail local")
(cd "$T/clone" && echo v-main >version && "$T/compiler" >/dev/null && git checkout --quiet -- version)
avant=$(empreinte)
lancer --preparer
verifier "état" egal "$(etat)" prete
verifier "commit local" egal "$(etat commit)" "$(tete)"
verifier "résumé" grep -q "travail local" "$L/nouveautes.txt"
verifier "dossier intact" egal "$(empreinte)" "$avant"
fin

cas "bascule d'un développeur : le double-clic suivant ne revient pas en arrière"
# Compilation incrémentale sans édition de liens : l'exécutable prêt est plus ancien que celui fait à la main.
touch -t 202001010000 "$L/prete/$NOM"
application_en_cours 1
lancer --basculer "$APPLI"
verifier "code 0" egal "$CODE" 0
verifier "w-local ouverte" egal "$(ouverte)" w-local
lancer
verifier "double-clic : w-local" egal "$(ouverte)" w-local
verifier "dossier intact" egal "$(empreinte)" "$avant"
fin

repartir
publier w2
cas "dossier modifié, sur une autre branche : préparation et bascule sans y toucher"
git -C "$T/clone" checkout --quiet -b essai-perso
echo mien >>"$T/clone/version"
echo brouillon >"$T/clone/notes-perso"
avant=$(empreinte)
lancer --preparer
verifier "état" egal "$(etat)" prete
verifier "dossier intact après préparation" egal "$(empreinte)" "$avant"
application_en_cours 1
lancer --basculer "$APPLI"
verifier "w2 ouverte" egal "$(ouverte)" w2
verifier "dossier intact après bascule" egal "$(empreinte)" "$avant"
fin

repartir
cas "branches divergentes : rien n'est préparé"
git -C "$T/clone" commit --quiet --allow-empty -m "local"
publier w3
n=$(compilations)
lancer --preparer
verifier "code 0" egal "$CODE" 0
verifier "état" egal "$(etat)" rien
verifier "message" grep -q "divergé" "$L/bascule.txt"
verifier "pas de compilation" egal "$(compilations)" "$n"
verifier "rien de prêt" absent "$L/prete"
fin

repartir
publier w4
cas "préparation, compilation en échec : état echec, version en place intacte"
touch "$T/casser-compilation"
avant=$(empreinte)
adopte_avant=$(adopte)
lancer --preparer
verifier "code 2" egal "$CODE" 2
verifier "état" egal "$(etat)" echec
verifier "cause au journal" grep -q "compilation cassée" "$L/journal.log"
verifier "aucune fenêtre" sans_fenetre
verifier "rien de prêt" absent "$L/prete"
verifier "adoptée intacte" egal "$(adopte)" "$adopte_avant"
verifier "dossier intact" egal "$(empreinte)" "$avant"
verifier "pas de marque d'échec" absent "$L/echec"
rm "$T/casser-compilation"
fin

cas "préparation, essai en échec : état echec"
touch "$T/casser-essai"
lancer --preparer
verifier "code 2" egal "$CODE" 2
verifier "état" egal "$(etat)" echec
verifier "rien de prêt" absent "$L/prete"
verifier "adoptée intacte" egal "$(adopte)" "$adopte_avant"
rm "$T/casser-essai"
fin

cas "préparation coupée : reprise au lancement suivant"
mkdir -p "$L/verrou"
true & MORT=$!; wait "$MORT"
echo "$MORT" >"$L/verrou/pid"; echo preparer >"$L/verrou/mode"
printf 'etat=preparation\ncommit=x\nmessage=x\ndate=x\n' >"$L/bascule.txt"
lancer --preparer
verifier "code 0" egal "$CODE" 0
verifier "état" egal "$(etat)" prete
verifier "verrou rendu" absent "$L/verrou"
fin

cas "préparation interrompue par un signal : état echec"
publier w5
touch "$T/compilation-lente"
"$BASH" "$T/clone/outils/lanceur.sh" --preparer >"$T/sortie" 2>&1 &
PREPA=$!
n=0; while [ "$(etat)" != preparation ] && [ "$n" -lt 50 ]; do sleep 0.2; n=$((n + 1)); done
kill -TERM "$PREPA"
rm "$T/compilation-lente"     # le signal est pris en compte à la fin de l'étape en cours
wait "$PREPA"; CODE=$?
verifier "code 130" egal "$CODE" 130
verifier "état" egal "$(etat)" echec
verifier "verrou rendu" absent "$L/verrou"
verifier "rien de prêt" absent "$L/prete"
fin

cas "deux préparations à la fois : une seule compile, le double-clic est renseigné"
touch "$T/compilation-lente"
n=$(compilations)
"$BASH" "$T/clone/outils/lanceur.sh" --preparer >"$T/sortie-1" 2>&1 &
PREPA=$!
i=0; while [ "$(compilations)" = "$n" ] && [ "$i" -lt 100 ]; do sleep 0.2; i=$((i + 1)); done
lancer --preparer
verifier "seconde : code 3" egal "$CODE" 3
verifier "seconde : sans fenêtre" sans_fenetre
lancer
verifier "double-clic : code 0" egal "$CODE" 0
verifier "double-clic : réponse" fenetre "en cours de préparation"
verifier "double-clic : version actuelle" test "$(ouverte)" != aucune
rm "$T/compilation-lente"
wait "$PREPA"; CODE=$?
verifier "première : code 0" egal "$CODE" 0
verifier "état" egal "$(etat)" prete
verifier "une seule compilation" egal "$(compilations)" "$((n + 1))"
fin

cas "installation par double-clic : la version préparée n'est plus annoncée"
lancer
verifier "w5 ouverte" egal "$(ouverte)" w5
verifier "état" egal "$(etat)" rien
verifier "rien de prêt" absent "$L/prete"
fin

publier w6
cas "le processus ne se ferme pas : abandon sans rien changer, sans le tuer"
lancer --preparer
adopte_avant=$(adopte)
avant=$(empreinte)
application_en_cours 30
CLAUDEDESK_LANCEUR_ATTENTE=2 lancer --basculer "$APPLI"
verifier "code 4" egal "$CODE" 4
verifier "processus vivant" kill -0 "$APPLI"
verifier "rien d'ouvert" egal "$(ouverte)" aucune
verifier "adoptée intacte" egal "$(adopte)" "$adopte_avant"
verifier "toujours prête" egal "$(etat)" prete
verifier "dossier intact" egal "$(empreinte)" "$avant"
kill "$APPLI"
fin

cas "bascule, essai en échec : version précédente rouverte"
rm "$L/prete/essayee"
touch "$T/casser-essai"
application_en_cours 1
lancer --basculer "$APPLI"
verifier "code 2" egal "$CODE" 2
verifier "w5 rouverte" egal "$(ouverte)" w5
verifier "adoptée intacte" egal "$(adopte)" "$adopte_avant"
verifier "état" egal "$(etat)" echec
verifier "rien de prêt" absent "$L/prete"
verifier "dossier intact" egal "$(empreinte)" "$avant"
rm "$T/casser-essai"
fin

cas "bascule sans version prête : l'application est rouverte"
application_en_cours 1
lancer --basculer "$APPLI"
verifier "code 1" egal "$CODE" 1
verifier "w5 rouverte" egal "$(ouverte)" w5
fin

cas "échec : c'est l'exécutable qui tournait qui est rouvert"
lancer --preparer
rm "$L/prete/essayee"
touch "$T/casser-essai"
mkdir -p "$T/clone/build/debug" && cp "$T/occupant-bin" "$T/clone/build/debug/$NOM"
"$T/clone/build/debug/$NOM" & APPLI=$!
disown
printf '#!/usr/bin/env bash\necho "$1" >"$T/rouvert"\n' >"$T/ouvrir" && chmod +x "$T/ouvrir"
(sleep 2; kill "$APPLI") &
CLAUDEDESK_LANCEUR_OUVRIR="$T/ouvrir" lancer --basculer "$APPLI"
wait
verifier "code 2" egal "$CODE" 2
verifier "même exécutable" egal "$(cat "$T/rouvert")" "$T/clone/build/debug/$NOM"
rm "$T/casser-essai"
fin

cas "mauvais usage : code 64, rien n'est lancé"
lancer --basculer abc
verifier "pid invalide" egal "$CODE" 64
lancer --basculer 0
verifier "pid nul" egal "$CODE" 64
lancer --inconnu
verifier "option inconnue" egal "$CODE" 64
verifier "rien d'ouvert" egal "$(ouverte)" aucune
fin

echo
echo "$N cas, $ECHECS échec(s)"
[ "$ECHECS" = 0 ]
