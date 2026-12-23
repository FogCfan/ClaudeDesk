#!/usr/bin/env python3
# FAUX-CLAUDE-BANC : imite `claude -p` en stream-json avec des réponses écrites d'avance. Aucun réseau, aucun quota.
# Le banc (banc.py) le copie dans un dossier temporaire sous le nom « claude ».
# Comportement lu dans `banc.json` du dossier de travail : question, delai_cerveau, delai_agent.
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


def done_file():
    return os.path.join(STATE, "finis-" + os.getcwd().strip("/").replace("/", "_"))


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
        emit({"type": "rate_limit_event",
              "rate_limit_info": {"rateLimitType": "five_hour", "utilization": 0.2,
                                  "resetsAt": int(time.time()) + 9000}})
        role = "cerveau" if memo["brain"] else "agent"
        log(tour="debut", role=role, session=sid)
        is_usage = text.strip() == "/usage"
        delay = 0 if is_usage else conf.get("delai_cerveau", 0.5) if memo["brain"] else conf.get("delai_agent", 2)
        ok = wait(delay)
        if not ok:
            emit({"type": "result", "subtype": "error_during_execution", "is_error": True, "session_id": sid})
            log(tour="interrompu", role=role, session=sid)
            continue
        if is_usage:
            reply = "Current session: 20% used"
        elif memo["brain"]:
            reply = brain_reply(memo, conf)
        else:
            reply = "Fait : la ligne est écrite."
            with open(done_file(), "a", encoding="utf-8") as f:
                f.write(sid + "\n")
        if not is_usage:
            with open(session(sid), "w", encoding="utf-8") as f:
                json.dump(memo, f)
        emit({"type": "assistant",
              "message": {"id": "msg_" + uuid.uuid4().hex[:12], "role": "assistant",
                          "content": [{"type": "text", "text": reply}]}})
        emit({"type": "result", "subtype": "success", "session_id": sid, "result": reply, "total_cost_usd": 0.0,
              "duration_ms": int(delay * 1000), "usage": {"input_tokens": 10, "output_tokens": 10}})
        log(tour="fin", role=role, session=sid, reponse=reply.split("\n")[0])


if __name__ == "__main__":
    main()
