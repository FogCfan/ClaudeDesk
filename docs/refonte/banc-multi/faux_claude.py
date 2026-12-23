#!/usr/bin/env python3
# FAUX-CLAUDE-BANC : imite `claude -p` en stream-json avec des réponses écrites d'avance. Aucun réseau, aucun quota.
# Le banc (banc.py) le copie dans un dossier temporaire sous le nom « claude ».
# Comportement lu dans `banc.json` du dossier de travail : question, delai_cerveau, delai_agent ; pour les agents :
# fichier (écrit un vrai fichier dans son dossier), autorisation (le premier agent du dépôt en demande une),
# limite = {"dans": s} (limite d'usage du compte, partagée par tous les processus, réinitialisée après s secondes).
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


def brain_reply(memo, conf):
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


def repo_key():
    # Dépôt du dossier de travail : les worktrees des agents (<dépôt>.agents/<agent>) comptent pour lui.
    return os.getcwd().split(".agents" + os.sep)[0].strip("/").replace("/", "_")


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
    log(args=args[:12])
    if "--version" in args:
        print("9.9.9 (Claude Code)")
        return
    if args[:2] == ["auth", "status"]:
        print(json.dumps({"loggedIn": True, "authMethod": "claude.ai", "subscriptionType": "max"}))
        return
    if "-p" not in args:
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
        log(tour="debut", role=role, session=sid)
        is_usage = text.strip() == "/usage"
        delay = 0 if is_usage else conf.get("delai_cerveau", 0.5) if memo["brain"] else conf.get("delai_agent", 2)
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
            reply = brain_reply(memo, conf)
        else:
            reply = "Fait : la ligne est écrite."
            if conf.get("fichier"):
                name = "travail-%s-%s.txt" % (os.path.basename(repo_key().split("_")[-1]), os.path.basename(os.getcwd()))
                with open(name, "a", encoding="utf-8") as f:
                    f.write("écrit par la session %s\n" % sid)
            with open(done_file(), "a", encoding="utf-8") as f:
                f.write(sid + "\n")
        if not is_usage:
            with open(session(sid), "w", encoding="utf-8") as f:
                json.dump(memo, f)
        emit({"type": "assistant",
              "message": {"id": "msg_" + uuid.uuid4().hex[:12], "role": "assistant",
                          "content": [{"type": "text", "text": reply}]}})
        emit({"type": "result", "subtype": "success", "session_id": sid, "result": reply, "total_cost_usd": 0.0,
              "duration_ms": int(delay * 1000), "usage": {"input_tokens": 10, "output_tokens": 10},
              "permission_denials": denials})
        log(tour="fin", role=role, session=sid, reponse=reply.split("\n")[0])


if __name__ == "__main__":
    main()
