#!/usr/bin/env python3
"""End-to-end test against real firmware running in QEMU (or a real board on a bench).

    firmware/tools/qemu_start.sh
    python3 tests/test_qemu.py http://127.0.0.1:8080

Claims the fresh board, saves a config through the web API, checks the HTTP security
rules, then runs the official MCP SDK against /mcp in both protocol eras.
"""
import http.cookiejar
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request

BASE = sys.argv[1].rstrip("/") if len(sys.argv) > 1 else "http://127.0.0.1:8080"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
jar = http.cookiejar.CookieJar()
opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(jar), urllib.request.ProxyHandler({}))


def call(method, path, body=None, headers=None, raw=False):
    data = None if body is None else (body if isinstance(body, bytes) else json.dumps(body).encode())
    h = {"X-ESP32-MCP": "1", "Content-Type": "application/json"}
    h.update(headers or {})
    req = urllib.request.Request(BASE + path, data=data, method=method, headers=h)
    try:
        with opener.open(req, timeout=20) as r:
            text = r.read().decode()
            return r.status, (text if raw else (json.loads(text) if text else None))
    except urllib.error.HTTPError as e:
        text = e.read().decode()
        return e.code, (text if raw else (json.loads(text) if text else None))


def check(name, cond, detail=""):
    print(("ok    " if cond else "FAIL  ") + name + ("" if cond else f": {detail}"))
    if not cond:
        sys.exit(1)


st, s = call("GET", "/api/state")
check("board answers", st == 200, st)
if not s["claimed"]:
    st, _ = call("POST", "/api/claim", {"password": "qemu-test-pass"})
    check("claim", st == 200, st)
else:
    st, _ = call("POST", "/api/login", {"password": "qemu-test-pass"})
    check("login", st == 200, st)

st, r = call("PUT", "/api/config", {"name": "bench", "parts": [{"id": "x", "type": "relay", "pin": 6}]})
check("flash pin refused", st == 422 and "flash" in r["problems"][0], r)

cfg = {"name": "bench", "parts": [
    {"id": "pump", "type": "relay", "label": "Water pump", "pin": 26, "max_on_s": 30},
    {"id": "fan", "type": "pwm", "pin": 25},
    {"id": "door", "type": "digital_in", "pin": 27},
    {"id": "soil", "type": "analog", "pin": 34, "unit": "%", "map": [3000, 1200, 0, 100]},
    {"id": "air", "type": "bme280", "i2c": {"sda": 21, "scl": 22}},
]}
st, r = call("PUT", "/api/config", cfg)
check("config saved", st == 200, r)
st, tok = call("GET", "/api/tokens")
token = tok["main"]
check("token issued", token.startswith("emcp_") and len(token) == 48, token)

ping = {"jsonrpc": "2.0", "id": 1, "method": "ping"}
st, _ = call("POST", "/mcp", ping, raw=True)
check("no token -> 401", st == 401, st)
st, _ = call("POST", "/mcp", ping, {"Authorization": f"Bearer {token}", "Origin": "http://evil.example"}, raw=True)
check("foreign Origin -> 403", st == 403, st)
st, r = call("POST", f"/mcp/{token}", ping)
check("token in path works", st == 200 and r["result"] == {}, r)
st, _ = call("GET", "/mcp", raw=True)
check("GET /mcp -> 405", st == 405, st)
st, _ = call("POST", f"/mcp/{token}", {"jsonrpc": "2.0", "method": "notifications/initialized"}, raw=True)
check("notification -> 202", st == 202, st)

st, r = call("POST", f"/mcp/{token}", {"jsonrpc": "2.0", "id": 2, "method": "tools/call",
                                       "params": {"name": "set", "arguments": {"id": "pump", "state": "on", "for_s": 2}}})
check("agent switches pump on", "auto-off in 2 s" in r["result"]["structuredContent"]["result"], r)
time.sleep(3.5)
st, r = call("POST", f"/mcp/{token}", {"jsonrpc": "2.0", "id": 3, "method": "tools/call",
                                       "params": {"name": "read", "arguments": {"ids": ["pump"]}}})
check("firmware timer switched it off", r["result"]["structuredContent"]["readings"][0]["values"]["on"] is False, r)
st, log = call("GET", "/api/log")
check("safety action logged", any(e["who"] == "safety" for e in log), log)

env = dict(os.environ, NO_PROXY="127.0.0.1,localhost", no_proxy="127.0.0.1,localhost")
res = subprocess.run([sys.executable, os.path.join(ROOT, "tests", "test_sdk.py"), BASE + "/mcp", token], env=env,
                     capture_output=True, text=True, timeout=180)
print(res.stdout.strip())
check("official MCP SDK over HTTP (both eras)", res.returncode == 0, res.stderr[-800:])
print("\nall end-to-end checks passed")
