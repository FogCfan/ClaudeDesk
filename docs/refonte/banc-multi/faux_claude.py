#!/usr/bin/env python3
# FAUX-CLAUDE-BANC : imite `claude -p` en stream-json avec des réponses écrites d'avance. Aucun réseau, aucun quota.
# Le banc (banc.py) le copie dans un dossier temporaire sous le nom « claude ».
# Comportement lu dans `banc.json` du dossier de travail : question, delai_cerveau, delai_agent ; pour les agents :
# fichier (écrit un vrai fichier dans son dossier), autorisation (le premier agent du dépôt en demande une),
# limite = {"dans": s} (limite d'usage du compte, partagée par tous les processus, réinitialisée après s secondes),
# delais = {repère: s} (durée d'une tâche dont la consigne porte le repère), glisse = repère (tâche pendant laquelle
# l'outil dure jusqu'à ce qu'un message soit glissé, à 100 k jetons de contexte).
# Pour le cerveau : tours = [[[entête, consigne], …], …], acces = chemin demandé d'abord, consigne = texte noté
# d'abord, cerveau_charge = nombre de réponses annoncées à 120 k jetons, pousser (publie après le dernier tour) ;
# depot = sous-dossier du dépôt quand le dossier de travail n'est pas versionné.
import json
import os
import queue
import sys
import threading
import time
import uuid

STATE = os.environ.get("BANC_ETAT") or os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "etat")
AGENTS = ["01 Code", "02 Docs"]


def log(**kw):
    os.makedirs(STATE, exist_ok=True)
    with open(os.path.join(STATE, "appels.log"), "a", encoding="utf-8") as f:
        f.write(json.dumps(dict(t=round(time.time(), 3), pid=os.getpid(), cwd=os.getcwd(), **kw)) + "\n")


def emit(obj):
    sys.stdout.write(json.dumps(obj) + "\n")
    sys.stdout.flush()


def read_json(path, default):
    try:
        with open(path, encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return default


def arg(name):
    a = sys.argv
    return a[a.index(name) + 1] if name in a and a.index(name) + 1 < len(a) else ""


def session(sid):
    return os.path.join(STATE, "session-" + sid + ".json")


def brain_reply(memo, conf, text):
    if conf.get("acces") and not memo.get("acces"):
        memo["acces"] = True
        return "@@ACCES %s\nRelire la référence.\n@@FIN" % os.path.abspath(conf["acces"])
    if conf.get("consigne") and not memo.get("consigne"):
        memo["consigne"] = True
        return "@@CONSIGNE\n%s\n@@FIN" % conf["consigne"]
    if conf.get("tours") or conf.get("pousser"):
        return rounds(memo, conf, text)
    if conf.get("question") and not memo.get("asked"):
        memo["asked"] = True
        return "@@HUMAIN\nFaut-il garder le format actuel ?\n@@FIN"
    if not memo.get("delegated"):
        memo["delegated"] = True
        memo["done_before"] = count_done()
        return "".join("@@DELEGUER %s\nÉcris une ligne dans le journal.\n@@FIN\n" % a for a in AGENTS)
    if count_done() - memo.get("done_before", 0) >= len(AGENTS):
        return "@@TERMINE\nLes deux tâches sont faites.\n@@FIN"
    return "@@ATTENDRE\n@@FIN"


def rounds(memo, conf, text):
    tours = conf.get("tours") or [[[a, "Écris une ligne dans le journal."] for a in AGENTS]]
    sent = memo.get("tour", 0)
    if count_done() - memo.get("done_before", 0) >= sum(len(t) for t in tours[:sent]):
        if sent < len(tours):
            memo.setdefault("done_before", count_done())
            memo["tour"] = sent + 1
            return "".join("@@DELEGUER %s\n%s\n@@FIN\n" % (h, body) for h, body in tours[sent])
        if conf.get("pousser"):
            if not memo.get("pousse"):
                memo["pousse"] = True
                return "@@POUSSER Essai de publication\n@@FIN\n@@ATTENDRE\n@@FIN"
            ends = ("tests en ligne réussis", "tests en ligne en échec", "Publication en échec")
            if not any(end in text for end in ends):
                return "@@ATTENDRE\n@@FIN"
        return "@@TERMINE\nLes tâches sont faites.\n@@FIN"
    return "@@ATTENDRE\n@@FIN"


def repo_key():
    # Dépôt du dossier de travail : les worktrees des agents (<dépôt>.agents/<agent>) comptent pour lui.
    here = os.getcwd().split(".agents" + os.sep)[0]
    sub = read_json("banc.json", {}).get("depot")
    return (os.path.join(here, sub) if sub else here).strip("/").replace("/", "_")


def done_file():
    return os.path.join(STATE, "finis-" + repo_key())


def limit_until():
    return read_json(os.path.join(STATE, "limite.json"), 0)


def rate_limit():
    now = int(time.time())
    until = limit_until()
    if now < until:
        return {"rateLimitType": "five_hour", "status": "rejected", "utilization": 1.0, "resetsAt": until}
    return {"rateLimitType": "five_hour", "status": "allowed", "utilization": 0.2, "resetsAt": now + 9000}


def first_of_repo(what):
    try:
        os.close(os.open(os.path.join(STATE, what + "-" + repo_key()), os.O_CREAT | os.O_EXCL | os.O_WRONLY))
        return True
    except FileExistsError:
        return False


def count_done():
    try:
        with open(done_file(), encoding="utf-8") as f:
            return len(f.readlines())
    except OSError:
        return 0


def main():
    args = sys.argv[1:]
    log(args=args)
    if "--version" in args:
        print("9.9.9 (Claude Code)")
        return
    if args[:2] == ["auth", "status"]:
        print(json.dumps({"loggedIn": True, "authMethod": "claude.ai", "subscriptionType": "max"}))
        return
    if "-p" not in args:
        return
    if arg("--output-format") == "json":  # résumé demandé à part : la demande arrive en texte, la réponse en un objet
        sys.stdin.read()
        print(json.dumps({"type": "result", "subtype": "success", "is_error": False,
                          "result": "Résumé : rien à signaler.", "session_id": str(uuid.uuid4())}))
        return

    sid = arg("--resume") or str(uuid.uuid4())
    prompt_file = arg("--append-system-prompt-file") or arg("--system-prompt-file")
    system = ""
    if prompt_file:
        try:
            with open(prompt_file, encoding="utf-8") as f:
                system = f.read()
        except OSError:
            pass

    lines = queue.Queue()

    def reader():
        for line in sys.stdin:
            lines.put(line)
        lines.put(None)

    threading.Thread(target=reader, daemon=True).start()
    pending = []
    answers = {}  # request_id -> réponse de l'application à une demande d'autorisation

    def control(msg):
        emit({"type": "control_response",
              "response": {"subtype": "success", "request_id": msg.get("request_id", ""),
                           "response": {"commands": [], "models": []}}})

    def wait(seconds):
        # Attend sans cesser de répondre aux demandes de contrôle ; False : interrompu ou application partie.
        end = time.time() + seconds
        while time.time() < end:
            try:
                line = lines.get(timeout=0.05)
            except queue.Empty:
                continue
            if line is None:
                os._exit(0)
            msg = json.loads(line)
            if msg.get("type") == "control_request":
                control(msg)
                if msg.get("request", {}).get("subtype") == "interrupt":
                    return False
            elif msg.get("type") == "control_response":
                answers[msg.get("response", {}).get("request_id", "")] = msg["response"].get("response", {})
            else:
                pending.append(msg)
        return True

    while True:
        if pending:
            msg = pending.pop(0)
        else:
            line = lines.get()
            if line is None:
                return
            msg = json.loads(line)
        if msg.get("type") == "control_request":
            control(msg)
            continue
        if msg.get("type") != "user":
            continue

        if msg.get("uuid"):  # comme le CLI : chaque message est annoncé ; sans cela l'application ne glisse rien
            emit({"type": "command_lifecycle", "command_uuid": msg["uuid"], "state": "started", "session_id": sid})
        content = msg.get("message", {}).get("content", "")
        text = content if isinstance(content, str) else "".join(b.get("text", "") for b in content)
        os.makedirs(STATE, exist_ok=True)
        memo = read_json(session(sid), {})
        if "brain" not in memo:
            memo["brain"] = "@@TERMINE" in system + text
        conf = read_json("banc.json", {})
        emit({"type": "system", "subtype": "init", "session_id": sid, "tools": []})
        emit({"type": "rate_limit_event", "rate_limit_info": rate_limit()})
        role = "cerveau" if memo["brain"] else "agent"
        log(tour="debut", role=role, session=sid, texte=text)
        is_usage = text.strip() == "/usage"
        delay = 0 if is_usage else conf.get("delai_cerveau", 0.5) if memo["brain"] else conf.get("delai_agent", 2)
        marker = "" if memo["brain"] else next((m for m in conf.get("delais", {}) if m in text), "")
        if marker and not is_usage:
            delay = conf["delais"][marker]
        if not is_usage and role == "agent" and conf.get("glisse") and conf["glisse"] in text:
            tool = "toolu_long_" + uuid.uuid4().hex[:8]
            emit({"type": "assistant", "message": {"id": "msg_" + uuid.uuid4().hex[:12], "role": "assistant",
                  "content": [{"type": "tool_use", "id": tool, "name": "Bash", "input": {"command": "make"}}],
                  "usage": {"input_tokens": 100500, "output_tokens": 10}}})
            end = time.time() + 20
            while time.time() < end and not any(m.get("type") == "user" for m in pending):
                wait(0.1)
            slipped = [m for m in pending if m.get("type") == "user"]
            pending[:] = [m for m in pending if m.get("type") != "user"]
            emit({"type": "user", "message": {"role": "user", "content": [
                  {"type": "tool_result", "tool_use_id": tool, "content": "ok"}]}})
            for m in slipped:  # CLI 2.1.358 : lu dans le même tour, annoncé après le résultat de l'outil
                emit({"type": "command_lifecycle", "command_uuid": m.get("uuid", ""), "state": "started",
                      "session_id": sid})
                log(glisse=str(m.get("message", {}).get("content", "")), uuid=m.get("uuid", ""), session=sid)
        ok = wait(delay)
        if not ok:
            emit({"type": "result", "subtype": "error_during_execution", "is_error": True, "session_id": sid})
            log(tour="interrompu", role=role, session=sid)
            continue
        if not is_usage and role == "agent":
            if conf.get("limite") and first_of_repo("vu"):
                path = os.path.join(STATE, "limite.json")
                if not os.path.exists(path):
                    with open(path, "w") as f:
                        json.dump(int(time.time() + conf["limite"].get("dans", 6)), f)
            if conf.get("autorisation") and first_of_repo("demande"):
                rid = "perm-" + uuid.uuid4().hex[:8]
                command = "echo " + os.path.basename(repo_key().split("_")[-1])
                emit({"type": "control_request", "request_id": rid,
                      "request": {"subtype": "can_use_tool", "tool_name": "Bash", "tool_use_id": "toolu_" + rid,
                                  "input": {"command": command}}})
                log(demande=rid, commande=command, role=role, session=sid)
                while rid not in answers:
                    if not wait(0.1):
                        break
                log(reponse_demande=rid, decision=answers.get(rid, {}).get("behavior", ""), session=sid)
            if conf.get("question_agent") and first_of_repo("question_agent"):
                time.sleep(3)  # après la demande d'autorisation de l'autre agent
                rid = "ask-" + uuid.uuid4().hex[:8]
                questions = [{"header": "Format", "question": "Sous quel format exporter les mesures ?",
                              "options": [{"label": "CSV", "description": "Lisible dans un tableur"},
                                          {"label": "JSON", "description": "Reprise par les scripts"}]}]
                emit({"type": "control_request", "request_id": rid,
                      "request": {"subtype": "can_use_tool", "tool_name": "AskUserQuestion",
                                  "tool_use_id": "toolu_" + rid, "input": {"questions": questions}}})
                log(question_agent=rid, role=role, session=sid)
                while rid not in answers:
                    if not wait(0.1):
                        break
                log(reponse_question=rid, reponses=answers.get(rid, {}).get("updatedInput", {}).get("answers"))
        if not is_usage and time.time() < limit_until():
            text = "You've hit your session limit · resets soon"
            emit({"type": "rate_limit_event", "rate_limit_info": rate_limit()})
            emit({"type": "assistant", "error": "rate_limit",
                  "message": {"id": "msg_" + uuid.uuid4().hex[:12], "role": "assistant",
                              "content": [{"type": "text", "text": text}]}})
            emit({"type": "result", "subtype": "success", "is_error": True, "session_id": sid, "result": text})
            log(tour="refuse", role=role, session=sid)
            continue
        denials = []
        usage = None
        if not is_usage and role == "agent" and conf.get("refus") and first_of_repo("refus"):
            # Un appel Bash refusé par le CLI : appel, résultat d'erreur « Permission … denied », puis permission_denials.
            rid = "toolu_refus_" + uuid.uuid4().hex[:8]
            tool_input = {"command": "outil-fictif --token FAUXSECRET123 --cible test"}
            emit({"type": "assistant", "message": {"id": "msg_" + uuid.uuid4().hex[:12], "role": "assistant",
                  "content": [{"type": "tool_use", "id": rid, "name": "Bash", "input": tool_input}]}})
            emit({"type": "user", "message": {"role": "user", "content": [{"type": "tool_result", "tool_use_id": rid,
                  "is_error": True, "content": "Permission to use Bash has been denied."}]}})
            denials.append({"tool_use_id": rid, "tool_name": "Bash", "tool_input": tool_input})
            log(refus=rid, role=role, session=sid)
        if is_usage:
            reply = "Current session: %d%% used" % round(rate_limit()["utilization"] * 100)
        elif memo["brain"]:
            # Un scénario à étapes survit à une conversation neuve : sa mémoire suit le dépôt, pas la session.
            scripted = any(conf.get(k) for k in ("acces", "consigne", "tours", "pousser"))
            if scripted:
                path = os.path.join(STATE, "memo-" + repo_key())
                shared = read_json(path, {})
                reply = brain_reply(shared, conf, text)
                shared["reponses"] = shared.get("reponses", 0) + 1
                with open(path, "w", encoding="utf-8") as f:
                    json.dump(shared, f)
                if shared["reponses"] <= conf.get("cerveau_charge", 0):
                    usage = {"input_tokens": 120000, "output_tokens": 10}
            else:
                reply = brain_reply(memo, conf, text)
        else:
            reply = "Fait : la ligne est écrite." + (" " + marker if marker else "")
            if conf.get("fichier"):
                name = "travail-%s-%s.txt" % (os.path.basename(repo_key().split("_")[-1]), os.path.basename(os.getcwd()))
                with open(name, "a", encoding="utf-8") as f:
                    f.write("écrit par la session %s\n" % sid)
            with open(done_file(), "a", encoding="utf-8") as f:
                f.write(sid + "\n")
        if not is_usage:
            with open(session(sid), "w", encoding="utf-8") as f:
                json.dump(memo, f)
        final = {"id": "msg_" + uuid.uuid4().hex[:12], "role": "assistant", "content": [{"type": "text", "text": reply}]}
        if usage:
            final["usage"] = usage
        emit({"type": "assistant", "message": final})
        emit({"type": "result", "subtype": "success", "session_id": sid, "result": reply, "total_cost_usd": 0.0,
              "duration_ms": int(delay * 1000), "usage": {"input_tokens": 10, "output_tokens": 10},
              "permission_denials": denials})
        log(tour="fin", role=role, session=sid, reponse=reply.split("\n")[0])


if __name__ == "__main__":
    main()
