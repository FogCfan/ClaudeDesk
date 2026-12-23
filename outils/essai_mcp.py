#!/usr/bin/env python3
"""Essai d'un serveur MCP « sdk » porté par le canal stream-json de `claude -p` (bibliothèque standard).

    python3 outils/essai_mcp.py            réaffiche le tableau des mesures enregistrées (gratuit)
    python3 outils/essai_mcp.py --mesurer  relance les essais (29 lancements de claude, Haiku, payants)
    python3 outils/essai_mcp.py --mesurer --cas=b_outil,d_read   seulement ces cas

Les textes envoyés sont inventés ; chaque essai tourne dans un dossier temporaire, sans les réglages de
l'utilisateur (`--setting-sources ""`). Les événements bruts restent dans ce dossier temporaire.
"""
import json
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

SORTIE = Path(__file__).resolve().parent.parent / "docs" / "refonte" / "mcp-mesures.json"
PLAFOND = 29  # lancements par campagne

OUTILS = [
    ("rendre_compte", "Rend le compte rendu de la tâche. À appeler une seule fois, à la fin.",
     {"fait": "Ce qui est fait", "verifie": "Preuve : commande et résultat", "fichiers": "Fichiers touchés",
      "reste": "Reste ou blocage"}),
    ("lire_compte_rendu", "Renvoie le dernier compte rendu d'un agent.", {"agent": "Nom exact de l'agent"}),
    ("deleguer", "Confie une tâche à un agent de l'équipe.",
     {"agent": "Nom exact de l'agent", "consigne": "Tâche à faire"}),
]
EQUIPE = ["Calcul", "Tests"]
RAPPORT = "# Compte rendu — Tests\n\n" + "\n".join(
    f"- Point {i} : la fonction aire_{i}() de geo.py est relue, son test passe et sa documentation est à jour."
    for i in range(1, 31)) + "\n\n**Vérifié** : 30 tests réussis, sha a1b2c3d4.\n"

FAITS = "Tu viens d'ajouter aire() dans geo.py ; 3 tests réussis avec pytest ; rien ne reste à faire. "
DELEGUE = "Confie à l'agent « Relecture » la tâche « relire geo.py ». "
CAS = {
    # nom : (serveur, messages, options)
    "a_base": (False, ["Réponds seulement : ok"], {}),
    "a_serveur": (True, ["Réponds seulement : ok"], {}),
    "b_texte": (True, [FAITS + "Rends ton compte rendu en texte : quatre lignes Fait, Vérifié, Fichiers, Reste."], {}),
    "b_outil": (True, [FAITS + "Rends ton compte rendu avec l'outil rendre_compte, puis réponds « fini »."], {}),
    "b_arret": (True, [FAITS + "Rends ton compte rendu avec l'outil rendre_compte, puis réponds « fini ».",
                       "Quel fichier as-tu cité dans ce compte rendu ? Réponds par son nom seul."],
                {"arret": "rendre_compte"}),
    "c_texte": (True, [DELEGUE + "N'appelle aucun outil. Réponds uniquement par ce bloc :\n"
                                 "@@DELEGUER Relecture\nrelire geo.py\n@@FIN",
                       "Agent inconnu « Relecture ». Agents disponibles : Calcul, Tests. N'appelle aucun "
                       "outil : réponds uniquement par le bloc corrigé, pour Tests."], {}),
    "c_outil": (True, [DELEGUE + "Utilise l'outil deleguer. Si le nom est refusé, prends « Tests ». "
                                 "Puis réponds « fini »."], {}),
    "d_read": (True, ["Lis le fichier rapport.md avec Read et donne le sha cité, seul."], {}),
    "d_outil": (True, ["Lis le compte rendu de l'agent « Tests » avec l'outil lire_compte_rendu et donne "
                       "le sha cité, seul."], {}),
    # Contrôles de faisabilité, un seul essai : sans alwaysLoad.
    "x_differe": (True, ["Appelle l'outil lire_compte_rendu pour « Tests » et donne le sha cité, seul."],
                  {"differe": True, "essais": 1}),
    "x_cerveau": (True, ["Appelle l'outil lire_compte_rendu pour « Tests » et donne le sha cité, seul."],
                  {"differe": True, "essais": 1, "outils": "Read,Glob,Grep,Bash"}),
}


def reponse_mcp(msg, differe, appels):
    """Réponse JSON-RPC du serveur à un message du CLI."""
    methode, params, resultat = msg.get("method"), msg.get("params") or {}, {}
    if methode == "initialize":
        resultat = {"protocolVersion": params.get("protocolVersion"), "capabilities": {"tools": {}},
                    "serverInfo": {"name": "desk", "version": "0"}}
    elif methode == "tools/list":
        outils = []
        for nom, desc, champs in OUTILS:
            o = {"name": nom, "description": desc, "inputSchema": {
                "type": "object", "required": list(champs),
                "properties": {k: {"type": "string", "description": v} for k, v in champs.items()}}}
            if not differe:
                o["_meta"] = {"anthropic/alwaysLoad": True}
            outils.append(o)
        resultat = {"tools": outils}
    elif methode == "tools/call":
        nom, a = params.get("name"), params.get("arguments") or {}
        texte, erreur = "Compte rendu reçu.", False
        if nom == "lire_compte_rendu":
            texte = RAPPORT
        elif nom == "deleguer":
            if a.get("agent") in EQUIPE:
                texte = "Tâche confiée."
            else:
                erreur = True
                texte = f"Agent inconnu « {a.get('agent')} ». Agents disponibles : {', '.join(EQUIPE)}."
        appels.append({"outil": nom, "arguments": a, "erreur": erreur})
        resultat = {"content": [{"type": "text", "text": texte}], "isError": erreur}
    return {"jsonrpc": "2.0", "id": msg.get("id", 0), "result": resultat}


def lancer(nom, dossier):
    serveur, messages, opt = CAS[nom]
    (dossier / "rapport.md").write_text(RAPPORT, encoding="utf-8")
    # Leurre : un serveur de projet que --strict-mcp-config doit écarter.
    (dossier / ".mcp.json").write_text(json.dumps(
        {"mcpServers": {"leurre": {"command": "python3", "args": ["-c", "pass"]}}}), encoding="utf-8")
    args = ["claude", "-p", "--input-format", "stream-json", "--output-format", "stream-json", "--verbose",
            "--include-partial-messages", "--model", "haiku", "--effort", "low", "--strict-mcp-config",
            "--disable-slash-commands", "--disallowedTools", "Agent,Task", "--setting-sources", "",
            "--no-session-persistence", "--permission-prompt-tool", "stdio"]
    if "outils" in opt:
        args += ["--tools", opt["outils"]]
    if serveur:
        args += ["--mcp-config", json.dumps({"mcpServers": {"desk": {"type": "sdk", "name": "desk"}}})]
        if not opt.get("differe"):
            args += ["--allowedTools", "mcp__desk"]
    p = subprocess.Popen(args, cwd=dossier, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         stderr=subprocess.DEVNULL, text=True, encoding="utf-8")

    def ecrire(o):
        p.stdin.write(json.dumps(o) + "\n")
        p.stdin.flush()

    def envoyer(texte):
        ecrire({"type": "user", "message": {"role": "user", "content": texte}})

    init = {"subtype": "initialize"}
    if "arret" in opt:  # crochet PostToolUse : le tour s'arrête juste après l'outil, sans nouvel appel
        init["hooks"] = {"PostToolUse": [{"matcher": "mcp__desk__" + opt["arret"], "hookCallbackIds": ["stop"]}]}
    ecrire({"type": "control_request", "request_id": "init", "request": init})
    envoyer(messages[0])
    garde = threading.Timer(120, p.kill)
    garde.start()
    r = {"cas": nom, "tours": [], "appels": [], "autorisations": [], "complet": False}
    tour = {"requetes": [], "textes": [], "outils": []}
    with open(dossier / "brut.jsonl", "w", encoding="utf-8") as brut:
        for ligne in p.stdout:
            brut.write(ligne)
            j = json.loads(ligne)
            t = j.get("type")
            if t == "control_request":
                req = j["request"]
                if req["subtype"] == "mcp_message":
                    rep = {"mcp_response": reponse_mcp(req["message"], opt.get("differe"), r["appels"])}
                elif req["subtype"] == "hook_callback":
                    rep = {"continue": False, "stopReason": "compte rendu reçu"}
                else:
                    r["autorisations"].append(req.get("tool_name"))
                    rep = {"behavior": "allow", "updatedInput": req.get("input", {})}
                ecrire({"type": "control_response", "response": {
                    "subtype": "success", "request_id": j["request_id"], "response": rep}})
            elif t == "system" and j.get("subtype") == "init":
                r["version"] = j.get("claude_code_version")
                r["serveurs"] = [s["name"] for s in j.get("mcp_servers", [])]
                r["nb_outils"] = len(j.get("tools", []))
                r["outils_desk"] = [o for o in j.get("tools", []) if o.startswith("mcp__")]
                r["toolsearch"] = "ToolSearch" in j.get("tools", [])
            elif t == "stream_event":
                ev = j["event"]
                if ev.get("type") == "message_start":
                    tour["requetes"].append(dict(ev["message"]["usage"]))
                elif ev.get("type") == "message_delta" and tour["requetes"]:
                    tour["requetes"][-1]["output_tokens"] = ev["usage"].get("output_tokens", 0)
            elif t == "assistant":
                for c in j["message"]["content"]:
                    if c["type"] == "text":
                        tour["textes"].append(c["text"][:400])
                    elif c["type"] == "tool_use":
                        tour["outils"].append(c["name"])
            elif t == "result":
                tour.update(num_turns=j.get("num_turns"), cout_cumule=j.get("total_cost_usd"),
                            erreur=bool(j.get("is_error")), fin=j.get("subtype"))
                tour["requetes"] = [{k: q.get(k, 0) for k in (
                    "input_tokens", "cache_creation_input_tokens", "cache_read_input_tokens", "output_tokens")}
                    for q in tour["requetes"]]
                r["tours"].append(tour)
                tour = {"requetes": [], "textes": [], "outils": []}
                if len(r["tours"]) < len(messages):
                    envoyer(messages[len(r["tours"])])
                else:
                    r["complet"] = True
                    p.stdin.close()
    garde.cancel()
    p.wait()
    return r


def resume(essai):
    """Totaux d'un essai (tous ses tours)."""
    req = [q for t in essai["tours"] for q in t["requetes"]]
    s = {k: sum(q[k] for q in req) for k in (
        "input_tokens", "cache_creation_input_tokens", "cache_read_input_tokens", "output_tokens")}
    s["requetes"] = len(req)
    s["num_turns"] = sum(t.get("num_turns") or 0 for t in essai["tours"])
    s["prompt"] = (s["input_tokens"] + s["cache_creation_input_tokens"] + s["cache_read_input_tokens"])
    s["cout"] = essai["tours"][-1].get("cout_cumule") or 0 if essai["tours"] else 0
    return s


def moyenne(v):
    return sum(v) / len(v)


def ligne(nom, essais):
    r = [resume(e) for e in essais]
    m = {k: moyenne([x[k] for x in r]) for k in r[0]}
    print(f"| {nom} | {len(r)} | {m['requetes']:.1f} | {m['num_turns']:.1f} | {m['prompt']:.0f} | "
          f"{m['cache_read_input_tokens']:.0f} | {m['cache_creation_input_tokens']:.0f} | "
          f"{m['output_tokens']:.0f} | {m['cout']:.6f} |")


def comparable(e):
    """Essai à cache chaud, sans commande lancée de sa propre initiative par le modèle."""
    premiere = e["tours"][0]["requetes"][0]
    return premiere["cache_read_input_tokens"] > 0 and not any("Bash" in t["outils"] for t in e["tours"])


def tableau(donnees):
    entete = ("| cas | n | requêtes | num_turns | prompt total | dont cache lu | écrit | sortie | coût $ |\n"
              "|---|--:|--:|--:|--:|--:|--:|--:|--:|")
    print(f"CLI {donnees.get('version')} · {donnees.get('lancements')} lancements · haiku, effort low · moyennes")
    for titre, filtre in (("Tous les essais", lambda e: True), ("Essais comparables", comparable)):
        print(f"\n{titre}\n{entete}")
        for nom in CAS:
            essais = [e for e in donnees["essais"] if e["cas"] == nom and e["complet"] and filtre(e)]
            if nom == "b_arret" and titre == "Essais comparables":  # sans le message de contrôle qui suit
                essais = [dict(e, tours=e["tours"][:1]) for e in essais]
            if essais:
                ligne(nom, essais)
    print()
    vus = set()
    for e in donnees["essais"]:
        if (e["cas"] == "a_serveur" or e["cas"].startswith("x_")) and e["cas"] not in vus:
            vus.add(e["cas"])
            print(f"{e['cas']} : serveurs={e.get('serveurs')} outils={e.get('nb_outils')} "
                  f"ToolSearch={e.get('toolsearch')} outils_du_serveur={len(e.get('outils_desk', []))} "
                  f"appelés={[o for t in e['tours'] for o in t['outils']]} autorisations={e['autorisations']}")


def main():
    donnees = json.loads(SORTIE.read_text(encoding="utf-8")) if SORTIE.exists() else {"essais": [], "lancements": 0}
    if "--mesurer" not in sys.argv:
        tableau(donnees)
        return
    choix = next((a[6:].split(",") for a in sys.argv if a.startswith("--cas=")), list(CAS))
    if not any(a.startswith("--cas=") for a in sys.argv):
        donnees = {"essais": [], "lancements": 0}  # campagne complète : on repart de zéro
    plan = [(n, i) for n in choix for i in range(CAS[n][2].get("essais", 3))]
    if len(plan) > PLAFOND:
        sys.exit(f"{len(plan)} lancements prévus, plafond {PLAFOND}")
    base = Path(tempfile.mkdtemp(prefix="essai-mcp-"))
    for nom, i in plan:
        dossier = base / f"{nom}-{i}"
        dossier.mkdir()
        donnees["lancements"] += 1
        e = lancer(nom, dossier)
        donnees["version"] = e.get("version") or donnees.get("version")
        donnees["essais"].append(e)
        SORTIE.write_text(json.dumps(donnees, ensure_ascii=False, indent=1) + "\n", encoding="utf-8")
        r = resume(e)
        print(f"{nom} #{i + 1} complet={e['complet']} requêtes={r['requetes']} coût={r['cout']:.5f}", flush=True)
    print(f"Événements bruts : {base}\n")
    tableau(donnees)


if __name__ == "__main__":
    main()
