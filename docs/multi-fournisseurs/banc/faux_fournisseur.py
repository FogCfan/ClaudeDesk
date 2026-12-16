"""Faux fournisseur compatible OpenAI (/v1/chat/completions, flux SSE) pour le banc de la passerelle de ClaudeDesk.

Aucun modèle : des réponses scriptées, pour vérifier de bout en bout `claude -p` → passerelle → traduction → amont,
appels d'outils compris, sans GPU ni quota.

  - Dernier message « tool » : répond par un texte qui cite le résultat de l'outil (« RESULTAT_OUTIL: … »).
  - Dernier message utilisateur contenant « LIS:<chemin> » : appelle l'outil Read sur ce chemin (arguments envoyés en
    plusieurs morceaux, comme les vrais fournisseurs).
  - Sinon : « Bonjour depuis le faux fournisseur ».
  - « QUOTA » dans le message : 429 avec retry-after (pour observer la bascule).

Usage : python faux_fournisseur.py [port]   (127.0.0.1 seulement ; journal des requêtes dans faux_fournisseur.log)
"""
import json
import os
import re
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 18765
LOG = os.path.join(os.path.dirname(os.path.abspath(__file__)), "faux_fournisseur.log")


def text_of(content):
    if isinstance(content, str):
        return content
    if isinstance(content, list):
        return "\n".join(p.get("text", "") for p in content if isinstance(p, dict))
    return ""


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def _json(self, code, obj, extra=None):
        body = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path.endswith("/models"):
            self._json(200, {"data": [{"id": "faux-petit"}, {"id": "faux-grand"}]})
        else:
            self._json(404, {"error": {"message": "inconnu"}})

    def do_POST(self):
        n = int(self.headers.get("Content-Length", "0"))
        req = json.loads(self.rfile.read(n) or b"{}")
        msgs = req.get("messages", [])
        last = msgs[-1] if msgs else {}
        with open(LOG, "a", encoding="utf-8") as f:
            f.write(json.dumps({"t": time.time(), "auth": self.headers.get("Authorization", ""),
                                "model": req.get("model"), "n_messages": len(msgs),
                                "roles": [m.get("role") for m in msgs],
                                "textes": [text_of(m.get("content"))[:300] for m in msgs[1:]], "tools": len(req.get("tools", [])),
                                "max_tokens": req.get("max_tokens"), "stream": req.get("stream", False)},
                               ensure_ascii=False) + "\n")
        # Toute la partie « utilisateur » depuis le dernier message de l'assistant (Claude Code y ajoute son contexte).
        user_text = ""
        for m in reversed(msgs):
            if m.get("role") == "assistant":
                break
            if m.get("role") == "user":
                user_text = text_of(m.get("content")) + "\n" + user_text
        if "QUOTA" in user_text and last.get("role") == "user":
            self._json(429, {"error": {"message": "Rate limit reached (faux)"}}, {"Retry-After": "30"})
            return
        tool_call = None
        tool_msg = None  # résultat d'outil depuis le dernier message de l'assistant
        for m in reversed(msgs):
            if m.get("role") == "assistant":
                break
            if m.get("role") == "tool":
                tool_msg = m
        if tool_msg is not None:
            reply = "RESULTAT_OUTIL: " + text_of(tool_msg.get("content"))[:200].replace("\n", " ")
        else:
            m = re.search(r"LIS:(\S+)", user_text)
            if m:
                tool_call = {"name": "Read", "arguments": json.dumps({"file_path": m.group(1)})}
                reply = "Je lis le fichier."
            else:
                reply = "Bonjour depuis le faux fournisseur"

        if not req.get("stream"):
            msg = {"role": "assistant", "content": reply}
            if tool_call:
                msg["tool_calls"] = [{"id": "call_faux1", "type": "function", "function": tool_call}]
            self._json(200, {"choices": [{"message": msg, "finish_reason": "tool_calls" if tool_call else "stop"}],
                             "usage": {"prompt_tokens": 1234, "completion_tokens": 56}})
            return

        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Connection", "close")
        self.end_headers()

        def send(obj):
            self.wfile.write(("data: " + json.dumps(obj) + "\n\n").encode())
            self.wfile.flush()

        send({"choices": [{"delta": {"role": "assistant", "reasoning_content": "réflexion cachée"}}]})
        for word in reply.split(" "):
            send({"choices": [{"delta": {"content": word + " "}}]})
        if tool_call:
            args = tool_call["arguments"]
            send({"choices": [{"delta": {"tool_calls": [{"index": 0, "id": "call_faux1", "type": "function",
                                                         "function": {"name": "Read", "arguments": ""}}]}}]})
            for i in range(0, len(args), 7):
                send({"choices": [{"delta": {"tool_calls": [{"index": 0, "function": {"arguments": args[i:i + 7]}}]}}]})
        send({"choices": [{"delta": {}, "finish_reason": "tool_calls" if tool_call else "stop"}]})
        send({"choices": [], "usage": {"prompt_tokens": 1234, "completion_tokens": 56}})
        self.wfile.write(b"data: [DONE]\n\n")
        self.wfile.flush()
        self.close_connection = True


if __name__ == "__main__":
    srv = ThreadingHTTPServer(("127.0.0.1", PORT), Handler)
    print(f"faux fournisseur prêt sur http://127.0.0.1:{PORT}/v1", flush=True)
    srv.serve_forever()
