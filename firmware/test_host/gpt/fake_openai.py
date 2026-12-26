"""Stands in for OpenAI and the speech service, for a test build of the puck (sdkconfig.test).

  python3 fake_openai.py [port]    prints one line per request, never the tokens

What the "speech service" heard is set with  curl 'localhost:PORT/say?text=...'
Special questions: "long", "search", "limit", "expired", "drop", "slow".
"""
import json
import sys
import time
import urllib.parse
import wave
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from io import BytesIO

heard = {"text": "What is the capital of Australia?"}
state = {"refresh": 0, "expire": False}
last = {}
SHORT = "The capital of Australia is **Canberra**. It was chosen in 1908 as a compromise between Sydney and Melbourne."
LONG = " ".join(f"This is sentence number {i}, which goes on for a little while so there is plenty to say." for i in range(1, 25))


class H(BaseHTTPRequestHandler):
    def reply(self, code, m):
        b = json.dumps(m).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def log_message(self, *a):
        pass

    def do_GET(self):
        q = urllib.parse.parse_qs(urllib.parse.urlparse(self.path).query)
        if "text" in q:
            heard["text"] = q["text"][0]
        self.reply(200, {"heard": heard["text"], "last": last})

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        t = time.strftime("%H:%M:%S")
        if self.path == "/token":
            f = {k: v[0] for k, v in urllib.parse.parse_qs(body.decode()).items()}
            state["refresh"] += 1
            print(t, "token", sorted(f), "refresh", f.get("refresh_token", "")[:12], "...", len(f.get("refresh_token", "")), flush=True)
            if f.get("refresh_token") == "ended":
                return self.reply(400, {"error": "invalid_grant"})
            return self.reply(200, {"access_token": "access." + "a" * 1800, "expires_in": 3600,
                                    "refresh_token": f"rt{state['refresh']}." + "r" * 900, "token_type": "Bearer"})
        if self.path == "/stt":
            wav = body[body.index(b"RIFF"):body.rindex(b"\r\n--")]
            w = wave.open(BytesIO(wav))
            open("/tmp/puck-heard.wav", "wb").write(wav)
            print(t, "stt", w.getframerate(), "Hz", w.getnchannels(), "ch", round(w.getnframes() / w.getframerate(), 2), "s", flush=True)
            return self.reply(200, {"text": " " + heard["text"]})
        m = json.loads(body)
        said = m["input"][-1]["content"]
        last.clear()
        last.update(m)
        print(t, "responses", len(m["input"]), "items:", said, flush=True)
        if "expired" in said and not state["expire"]:
            state["expire"] = True
            return self.reply(401, {"error": {"code": "invalid_token"}})
        if "limit" in said:
            return self.reply(429, {"error": {"code": "subscription_sharing_usage_limit_exceeded", "message": "x"}})
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()

        def ev(kind, **k):
            self.wfile.write(f"event: {kind}\ndata: {json.dumps({'type': kind, **k})}\n\n".encode())
            self.wfile.flush()

        try:
            ev("response.created", response={"instructions": "x" * 3000})
            if "slow" in said:
                time.sleep(20)
            if "search" in said:
                ev("response.output_item.added", item={"type": "web_search_call"})
                time.sleep(2)
            text = LONG if "long" in said else SHORT
            for i in range(0, len(text), 7):
                ev("response.output_text.delta", delta=text[i:i + 7])
                time.sleep(0.02)
                if "drop" in said and i > 50:
                    return
            ev("response.completed", response={"output": text, "pad": "y" * 90000})
            print(t, "  sent all", flush=True)
        except (BrokenPipeError, ConnectionResetError):
            print(t, "  the puck hung up", flush=True)


ThreadingHTTPServer(("", int(sys.argv[1]) if len(sys.argv) > 1 else 8790), H).serve_forever()
