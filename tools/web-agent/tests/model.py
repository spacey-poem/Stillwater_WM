#!/usr/bin/env python3
"""The agent's model behind an OpenAI-compatible server (tools/web-agent/openai.cpp), against stand-in servers on this machine: no session, no
internet, no keyring (STILLWATER_AGENT_KEY stands in). PASS/FAIL lines.   tools/web-agent/tests/model.py [build/tools/web-agent/stillwater-web-agent]"""
import http.server, json, os, subprocess, sys, tempfile, threading
root = os.path.dirname(os.path.abspath(__file__)) + "/../../.."
exe = sys.argv[1] if len(sys.argv) > 1 else root + "/build/tools/web-agent/stillwater-web-agent"
bad = 0
def check(what, ok, got=""):
    global bad
    bad += not ok
    print(("PASS " if ok else "FAIL ") + what + ("" if ok else f": {got}"), flush=True)

class Server(http.server.ThreadingHTTPServer):
    def __init__(self, answer, get=None):
        self.seen, self.events, self.answer, self.get = [], [], answer, get
        super().__init__(("127.0.0.1", 0), Handler)
        threading.Thread(target=self.serve_forever, daemon=True).start()
        self.url = f"http://127.0.0.1:{self.server_port}/v1"
class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.server.events.append(("GET", self.path))
        code, out = self.server.get(self.path, self.headers) if self.server.get else (404, {})
        data = out if isinstance(out, bytes) else json.dumps(out).encode()
        self.send_response(code)
        self.send_header("Content-Length", str(len(data))); self.end_headers(); self.wfile.write(data)
    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length) if length else b"{}"
        body = json.loads(raw)
        self.server.events.append(("POST", self.path))
        if self.path.endswith("/chat/completions") or self.path.endswith(":generateContent"):
            self.server.seen.append((self.path, self.headers.get("Authorization") or self.headers.get("x-goog-api-key"), body))
        code, out, more = (self.server.answer(body, self.headers) + ({},))[:3] if (self.path.endswith("/chat/completions") or self.path.endswith(":generateContent")) else (200, {"n_erased": 1}, {})
        data = out if isinstance(out, bytes) else json.dumps(out).encode()
        self.send_response(code)
        for k, v in more.items(): self.send_header(k, v)
        self.send_header("Content-Length", str(len(data))); self.end_headers(); self.wfile.write(data)
    def log_message(self, *a): pass

def words(t): return 200, {"choices": [{"message": {"role": "assistant", "content": t}}], "usage": {"prompt_tokens": 9, "completion_tokens": 3}}
def act(body):  # what a good model says to --check's two questions
    c = body["messages"][1]["content"]
    return json.dumps({"note": "seen", "act": "done", "answer": "Red" if isinstance(c, list) else "harbour"})
def run(url, key="sk-test", model="m-1", pictures=1, args=("--check",), inp=None, provider="openai", extra_env=None):
    with tempfile.TemporaryDirectory() as d:
        os.mkdir(d + "/stillwater")
        open(d + "/stillwater/agent.conf", "w").write(f"provider={provider}\nurl={url}\nmodel={model}\npictures={pictures}\n")
        env = {k: v for k, v in os.environ.items() if k.lower() not in ("http_proxy", "all_proxy")}
        env |= {"XDG_CONFIG_HOME": d, "STILLWATER_NET_SOCKET": "-", "STILLWATER_AGENT_KEY": key, "NO_PROXY": "127.0.0.1", "no_proxy": "127.0.0.1"}
        if extra_env: env |= extra_env
        p = subprocess.run([exe, *args], input=inp, capture_output=True, text=True, env=env, timeout=60)
        return p.returncode, p.stdout.strip(), p.stderr

s = Server(lambda b, h: words(act(b)))
r = run(s.url)
check("a good server: text and pictures", r[:2] == (0, "Works, with text and pictures."), r)
path, auth, body = s.seen[0]
check("its address, key and model", path == "/v1/chat/completions" and auth == "Bearer sk-test" and body["model"] == "m-1", (path, auth))
check("held to the form", body["response_format"]["type"] == "json_schema")
check("the picture goes as a PNG", s.seen[1][2]["messages"][1]["content"][1]["image_url"]["url"].startswith("data:image/png;base64,iVBOR"))
s = Server(lambda b, h: words(act(b))); r = run(s.url + "/", key="", pictures=0)
check("no pictures, no key: neither is sent", r[1] == "Works, with text." and len(s.seen) == 1 and s.seen[0][1] is None and s.seen[0][0] == "/v1/chat/completions", (r, s.seen))
s = Server(lambda b, h: (400, {"error": {"message": "response_format is not supported"}}) if "response_format" in b else words(act(b))); r = run(s.url)
check("a server that knows no form", r[0] == 0 and [x[2].get("response_format", {}).get("type") for x in s.seen] == ["json_schema", "json_object", None, None], r)
s = Server(lambda b, h: words(act(b)), get=lambda p, h: (200, [{"id": 0, "is_processing": False}, {"id": 1, "is_processing": True}]) if p == "/slots" else (404, {}))
r = run(s.url)
check("local llama.cpp: idle slots cleared before start", r[0] == 0 and s.events == [("GET", "/slots"), ("POST", "/slots/0?action=erase"), ("POST", "/v1/chat/completions"), ("POST", "/v1/chat/completions")], (r, s.events))
check("local llama.cpp: cache_prompt false on first turn only", s.seen[0][2].get("cache_prompt") is False and "cache_prompt" not in s.seen[1][2], [x[2].get("cache_prompt") for x in s.seen])
s = Server(lambda b, h: (400, {"error": {"message": "Extra inputs are not permitted: cache_prompt"}}) if "cache_prompt" in b else words(act(b)))
r = run(s.url)
check("local server that rejects cache_prompt keeps json_schema", r[0] == 0 and ["cache_prompt" in x[2] for x in s.seen] == [True, False, False] and [x[2]["response_format"]["type"] for x in s.seen] == ["json_schema", "json_schema", "json_schema"], (r, s.seen))
def gem_words(b):
    parts = b["contents"][0]["parts"]
    has_img = len(parts) > 1 and parts[1].get("inlineData", {}).get("mimeType") == "image/png"
    ans = json.dumps({"note": "seen", "act": "done", "answer": "Red" if has_img else "harbour"})
    return 200, {"candidates": [{"content": {"parts": [{"thought": True, "text": '{"act":"give_up"}'}, {"text": ans}]}}], "usageMetadata": {"promptTokenCount": 7, "candidatesTokenCount": 3}}
s = Server(lambda b, h: gem_words(b))
r = run(f"http://127.0.0.1:{s.server_port}/v1beta", key="gk-test", model="models/gemma-4-26b-a4b-it", extra_env={"STILLWATER_AGENT_TEST_GEMINI": "1"})
check("native Gemini: text and pictures", r[:2] == (0, "Works, with text and pictures."), r)
check("native Gemini: path, x-goog-api-key header, no /slots", s.events == [("POST", "/v1beta/models/gemma-4-26b-a4b-it:generateContent")] * 2 and s.seen[0][1] == "gk-test", (s.events, s.seen[0][1]))
check("native Gemini: systemInstruction and responseJsonSchema", "systemInstruction" in s.seen[0][2] and "responseJsonSchema" in s.seen[0][2]["generationConfig"] and "cache_prompt" not in s.seen[0][2], s.seen[0][2].keys())
s = Server(lambda b, h: (400, {"error": {"message": "responseJsonSchema not supported"}}) if "generationConfig" in b else gem_words(b))
r = run(f"http://127.0.0.1:{s.server_port}/v1beta", key="gk-test", model="gemma-4-26b-a4b-it", extra_env={"STILLWATER_AGENT_TEST_GEMINI": "1"})
check("native Gemini: falls back from generationConfig", r[0] == 0 and ["responseJsonSchema" in x[2].get("generationConfig", {}) for x in s.seen] == [True, False, False, False] and ["responseMimeType" in x[2].get("generationConfig", {}) for x in s.seen] == [True, True, False, False], (r, [x[2].get("generationConfig") for x in s.seen]))
import time
attempts = []
def rate_once(b, h):
    attempts.append(time.monotonic())
    if len(attempts) == 1:
        return 429, {"error": {"message": "Quota exceeded", "details": [{"retryDelay": "1s"}]}}
    return gem_words(b)
s = Server(rate_once)
r = run(f"http://127.0.0.1:{s.server_port}/v1beta", key="gk-test", model="gemma-4-26b-a4b-it", pictures=0, extra_env={"STILLWATER_AGENT_TEST_GEMINI": "1"})
check("native Gemini: waits retryDelay on 429", r[0] == 0 and len(attempts) == 2 and (attempts[1] - attempts[0]) >= 0.9, (r, attempts))
s = Server(lambda b, h: (429, {"error": {"message": "Quota exceeded per day", "details": [{"retryDelay": "1s"}]}}))
r = run(f"http://127.0.0.1:{s.server_port}/v1beta", key="gk-test", model="gemma-4-26b-a4b-it", pictures=0, extra_env={"STILLWATER_AGENT_TEST_GEMINI": "1"})
check("native Gemini: daily 429 fails immediately", r[0] == 1 and len(s.seen) == 1 and "429" in r[1], (r, len(s.seen)))
s = Server(lambda b, h: words("<think>{maybe}</think>Sure! {hm}\n```json\n" + act(b) + "\n```\nDone.")); r = run(s.url)
check("thoughts, words and a fence round the answer", r[0] == 0, r)
s = Server(lambda b, h: (401, {"error": {"message": "Incorrect API key"}})); r = run(s.url)
check("a wrong key: said, asked once", r[0] == 1 and "doesn't take the key" in r[1] and "sk-test" not in r[1] + r[2] and len(s.seen) == 1, r)
t = Server(lambda b, h: words(act(b))); s = Server(lambda b, h: (307, b"", {"Location": t.url + "/chat/completions"})); r = run(s.url)
check("sent on to another address: not followed", r[0] == 1 and "another address" in r[1] and not t.seen, (r, t.seen))
s = Server(lambda b, h: words(act(b)) if isinstance(b["messages"][1]["content"], str) else words('{"note":"","act":"done","answer":"I see none"}')); r = run(s.url)
check("a model without eyes", r[0] == 1 and "didn't see a picture" in r[1], r)
s = Server(lambda b, h: words("I would click the first link")); r = run(s.url)
check("no choice in it", r[0] == 1 and "gave no choice" in r[1] and len(s.seen) == 2, r)
s = Server(lambda b, h: (200, b"x" * (3 << 20))); r = run(s.url)
check("an endless answer is cut off", r[0] == 1, r[:2])
for u, w in (("http://api.example.com/v1", "needs https"), ("ftp://a/", "begin with"), ("https://a@evil.example/v1", "without a name"), ("https://", "no server"), ("http://10.evil.example/v1", "needs https"), ("http://127.0.0.1.evil.example/v1", "needs https")):
    r = run(u); check("refused: " + u, r[0] == 1 and w in r[1], r)
r = run("https://api.example.com/v1", key="a\r\nX-Evil: 1"); check("a key with a line break", r[0] == 1 and "character" in r[1], r)
r = run("", args=("--key", "set", "https://api.example.com/v1"), inp="a b\n"); check("such a key isn't kept either", r[:2] == (2, "That is no key."), r)
r = run("https://127.0.0.1:9/v1"); check("nobody there: a line, no hang", r[0] == 1 and r[1].startswith("127.0.0.1: "), r)
sys.exit(bad > 0)
