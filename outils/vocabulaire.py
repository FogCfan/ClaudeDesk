#!/usr/bin/env python3
"""Relève les mots à remplacer (docs/refonte/lexique.md) dans les textes affichés.

Usage : python3 outils/vocabulaire.py [--detail] [--mot MOT]
Code de sortie : 0 s'il ne reste rien, 1 sinon, 2 si le lexique est illisible.
"""
import argparse
import collections
import pathlib
import re
import sys

RACINE = pathlib.Path(__file__).resolve().parent.parent
LEXIQUE = RACINE / "docs" / "refonte" / "lexique.md"

# (fichier, motif cherché dans le texte, raison)
EXCEPTIONS = [
    ("ConfigPanel.cpp", r"Intégration Chrome", "nom d'une fonction de Claude Code"),
    ("App.cpp", r"setup-token|unattended", "texte anglais du CLI, rejoué pour les captures"),
    ("StopAgents.cpp", r"^_\(Reprise", "message envoyé au modèle"),
    ("RequestBar.cpp", r"^Je te laisse décider", "message envoyé au modèle"),
    ("Scenario.cpp", r"", "données des scénarios de capture"),
]

# src/claude : seuls les textes qui finissent à l'écran (le reste part aux modèles).
AFFICHAGE = re.compile(
    r"\b(addLog|addSystemNote|status|event|refuse)\s*\(|\b(errors|warnings)\.push_back\s*\(|"
    r"\b(error_?|status|statusText|waitReason|pauseReason|publishNote_|(?!superNote)\w*[nN]ote|reason|\w*Reason)\s*\+?=(?!=)")
FONCTION_AFFICHEE = re.compile(r"(Label|Reason|Summary|Title|FailureText|Hint|Choices)$")
DEBUT_FONCTION = re.compile(r"^[A-Za-z_][^=;\n]*?\b(\w+)\s*\([^;]*$", re.M)

JETONS_CPP = re.compile(
    r'(?P<com>//[^\n]*|/\*.*?\*/)'
    r'|R"(?P<delim>[^()\s\\]{0,16})\((?P<brut>.*?)\)(?P=delim)"'
    r'|"(?P<txt>(?:\\.|[^"\\\n])*)"'
    r"|(?P<car>'(?:\\.|[^'\\\n])+')", re.S)

NON_AFFICHE = [
    re.compile(r"\(termes? techniques? : [^)]*\)", re.I),  # mention permise en infobulle
    re.compile(r"`[^`]*`"),                       # commandes et code cités
    re.compile(r"@@\w+"),                         # directives
    re.compile(r"(?<![\w-])--?[a-z][\w-]*"),      # options de ligne de commande
    re.compile(r"(?<!\w)/[a-z]+\b"),              # commandes /xxx
    re.compile(r"\b\w+(?:[_/\\.]\w+)+\b"),        # chemins, fichiers, variables
]


def lire_lexique():
    """[(mot affiché, [(forme, regex)])] d'après le tableau « Mot actuel » du lexique."""
    regles, dans_tableau = [], False
    for ligne in LEXIQUE.read_text(encoding="utf-8").splitlines():
        cases = [c.strip() for c in ligne.strip().strip("|").split("|")]
        if not ligne.startswith("|"):
            dans_tableau = False
        elif cases[0] == "Mot actuel":
            dans_tableau = True
        elif dans_tableau and len(cases) > 1 and "gardé" not in cases[1]:
            formes = []
            for f in re.findall(r"`([^`]+)`", cases[0]):
                motif = r"[\s\-]+".join(re.escape(m).replace(r"\*", r"\w*") for m in f.split())
                if f[-1].isalpha():
                    motif += r"s?(?!\w)"
                formes.append((f, re.compile(r"(?<!\w)" + motif, re.I)))
            if formes:
                regles.append((cases[1], formes))
    return regles


def textes(source):
    """Littéraux, les chaînes voisines réunies : (début, fin, texte, [(position, ligne)])."""
    groupe = None
    fin_prec = 0
    for m in JETONS_CPP.finditer(source):
        if m.group("com") is not None or m.group("car") is not None:
            continue
        t = m.group("brut") if m.group("brut") is not None else m.group("txt")
        if m.group("brut") is None:
            t = re.sub(r"\\[ntr]", " ", t).replace('\\"', '"')
        ligne = source.count("\n", 0, m.start()) + 1
        entre = re.sub(r"//[^\n]*|/\*.*?\*/", "", source[fin_prec:m.start()], flags=re.S)
        if groupe and not entre.strip():
            groupe[3].append((len(groupe[2]), ligne))
            groupe[2] += t
            groupe[1] = m.end()
        else:
            if groupe:
                yield groupe
            groupe = [m.start(), m.end(), t, [(0, ligne)]]
        fin_prec = m.end()
    if groupe:
        yield groupe


def masquer(texte):
    """Efface (en gardant les positions) tout ce qui n'est pas lu par l'utilisateur."""
    texte = re.sub(r"##.*", lambda m: " " * len(m.group()), texte, flags=re.S) \
        if not re.search(r"(^|\s)## ", texte) else texte  # « ## » d'un titre Markdown : affiché
    for motif in NON_AFFICHE:
        texte = motif.sub(lambda m: " " * len(m.group()), texte)
    return texte.replace("**", "  ")


def affiche(chemin, source, debut, fin, texte):
    brut = texte.strip()
    # Clé JSON, identifiant, valeur de --panel : un seul mot sans majuscule initiale ni accent.
    if re.fullmatch(r"[a-z][A-Za-z0-9_:.\-]*", texte):
        return False
    if re.search(r"[\[(]\s*$", source[max(0, debut - 20):debut]) and re.match(r"\s*\]", source[fin:fin + 5]):
        return False  # j["clé"]
    if any(chemin.name == f and re.search(x, brut) for f, x, _ in EXCEPTIONS):
        return False
    # Table des réglages : la dernière chaîne d'une entrée ne sert qu'à la recherche.
    if chemin.name == "OrchSettingsModel.cpp" and re.match(r"\s*\},", source[fin:fin + 20]):
        return False
    # Texte comparé à un message reçu, pas affiché.
    if re.search(r"(startsWith\([^;\n\"]*,|\bfind\()\s*$", source[max(0, debut - 60):debut]):
        return False
    if chemin.parent.name == "claude":
        fonctions = DEBUT_FONCTION.findall(source[:debut])
        if fonctions and FONCTION_AFFICHEE.search(fonctions[-1]):
            return True
        coupe = max(source.rfind(c, 0, debut) for c in (";", "{", "}"))
        return bool(AFFICHAGE.search(source[coupe + 1:debut]))
    return True


def relever(regles):
    trouves = []
    fichiers = [f for d in ("ui", "app", "claude") for f in sorted((RACINE / "src" / d).glob("*.cpp"))]
    for chemin in fichiers:
        source = chemin.read_text(encoding="utf-8")
        for debut, fin, texte, lignes in textes(source):
            if not affiche(chemin, source, debut, fin, texte):
                continue
            propre = masquer(texte)
            pris = []
            # Les expressions longues d'abord : « mode de permission » ne compte pas deux fois.
            formes = sorted(((f, rx, nouveau) for nouveau, fs in regles for f, rx in fs), key=lambda x: -len(x[0]))
            for forme, rx, nouveau in formes:
                for m in rx.finditer(propre):
                    if any(m.start() < b and a < m.end() for a, b in pris):
                        continue
                    pris.append(m.span())
                    ligne = [li for pos, li in lignes if pos <= m.start()][-1]
                    extrait = " ".join(texte[max(0, m.start() - 35):m.end() + 35].split())
                    mot = next(fs[0][0] for n, fs in regles if n == nouveau)
                    trouves.append((mot.rstrip("*"), str(chemin.relative_to(RACINE)), ligne, m.group(), extrait))
    return sorted(trouves, key=lambda t: (t[1], t[2]))


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--detail", action="store_true", help="une ligne par occurrence (fichier:ligne)")
    p.add_argument("--mot", help="limiter à un mot du lexique (première forme de sa ligne)")
    args = p.parse_args()
    regles = lire_lexique()
    if not regles:
        print(f"Tableau « Mot actuel » introuvable dans {LEXIQUE}", file=sys.stderr)
        return 2
    trouves = relever(regles)
    if args.mot:
        trouves = [t for t in trouves if t[0] == args.mot]
    if args.detail:
        for mot, f, ligne, forme, extrait in trouves:
            print(f"{f}:{ligne}: [{mot}] {extrait}")
    for titre, rang in (("Par mot", 0), ("Par fichier", 1)):
        print(f"\n{titre}")
        for cle, n in collections.Counter(t[rang] for t in trouves).most_common():
            print(f"{n:5}  {cle}")
    print(f"\nTotal : {len(trouves)} occurrence(s) à remplacer")
    return 1 if trouves else 0


if __name__ == "__main__":
    sys.exit(main())
