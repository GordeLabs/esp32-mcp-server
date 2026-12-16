#!/usr/bin/env python3
"""Tests for the ESP32-MCP core, run against the host simulator (host/esp32-mcp-sim).

The simulator runs the exact MCP, config and safety code that ships in the firmware,
with a fake board underneath and simulated time.

    make -C host && python3 tests/test_sim.py
"""
import json
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SIM = os.path.join(ROOT, "host", "esp32-mcp-sim")
CONFIG = os.path.join(ROOT, "tests", "example-config.json")


class Sim:
    def __init__(self, config=CONFIG, read_only=False):
        env = dict(os.environ)
        if read_only:
            env["ESP32MCP_READ_ONLY"] = "1"
        self.p = subprocess.Popen([SIM, config], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  text=True, env=env)
        self.next_id = 1

    def line(self, text):
        self.p.stdin.write(text + "\n")
        self.p.stdin.flush()
        return json.loads(self.p.stdout.readline())

    def rpc(self, method, params=None):
        msg = {"jsonrpc": "2.0", "id": self.next_id, "method": method}
        self.next_id += 1
        if params is not None:
            msg["params"] = params
        return self.line(json.dumps(msg))

    def call(self, name, **args):
        r = self.rpc("tools/call", {"name": name, "arguments": args})
        assert "result" in r, r
        return r["result"]

    def advance(self, ms):
        self.line(f"#advance {ms}")

    def pin(self, n):
        return self.line(f"#pin {n}")["level"]

    def close(self):
        self.p.stdin.close()
        self.p.wait(timeout=5)
        assert self.p.returncode == 0, f"simulator exited with {self.p.returncode}"


def text(result):
    return result["content"][0]["text"]


def tool(tools, name):
    for t in tools:
        if t["name"] == name:
            return t
    return None


TESTS = []


def test(fn):
    TESTS.append(fn)
    return fn


@test
def initialize_negotiates_version():
    s = Sim()
    r = s.rpc("initialize", {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "t", "version": "1"}})
    assert r["result"]["protocolVersion"] == "2025-11-25"
    assert r["result"]["serverInfo"]["name"] == "esp32-mcp"
    assert "tools" in r["result"]["capabilities"]
    r = s.rpc("initialize", {"protocolVersion": "1999-01-01", "capabilities": {}, "clientInfo": {"name": "t", "version": "1"}})
    assert r["result"]["protocolVersion"] == "2025-11-25", "unknown version must fall back to latest"
    r = s.rpc("initialize", {"protocolVersion": "2024-11-05", "capabilities": {}, "clientInfo": {"name": "t", "version": "1"}})
    assert r["result"]["protocolVersion"] == "2024-11-05"
    s.close()


@test
def tools_list_respects_access():
    s = Sim()
    tools = s.rpc("tools/list")["result"]["tools"]
    names = [t["name"] for t in tools]
    assert names == ["describe", "read", "set", "pulse", "history"], names
    set_ids = tool(tools, "set")["inputSchema"]["properties"]["id"]["enum"]
    assert "pump" in set_ids and "fan" in set_ids
    assert "lamp" not in set_ids, "agent=read part must not be switchable"
    assert "secret" not in set_ids
    read_ids = tool(tools, "read")["inputSchema"]["properties"]["ids"]["items"]["enum"]
    assert "lamp" in read_ids and "board" in read_ids
    assert "secret" not in read_ids, "hidden part must not be exposed"
    pulse_ids = tool(tools, "pulse")["inputSchema"]["properties"]["id"]["enum"]
    assert "fan" not in pulse_ids, "pwm cannot be pulsed"
    assert tool(tools, "set")["annotations"]["destructiveHint"] is True
    assert tool(tools, "read")["annotations"]["readOnlyHint"] is True
    s.close()


@test
def read_only_token_hides_switching():
    s = Sim(read_only=True)
    names = [t["name"] for t in s.rpc("tools/list")["result"]["tools"]]
    assert names == ["describe", "read", "history"], names
    r = s.call("set", id="pump", state="on")
    assert r.get("isError") and "read-only" in text(r)
    assert s.pin(26) == 0
    s.close()


@test
def set_and_auto_off():
    s = Sim()
    r = s.call("set", id="pump", state="on")
    assert not r.get("isError"), r
    assert s.pin(26) == 100
    now = r["structuredContent"]["now"]
    assert now["values"]["on"] is True
    assert 0 < now["auto_off_in_s"] <= 120
    s.advance(119_000)
    assert s.pin(26) == 100
    s.advance(2_000)
    assert s.pin(26) == 0, "max_on_s must switch the pump off"
    log = s.line("#log")
    assert any(e["who"] == "safety" and "pump" in e["text"] for e in log), log
    s.close()


@test
def for_s_is_capped_by_max_on():
    s = Sim()
    r = s.call("set", id="pump", state="on", for_s=300)
    assert "capped" in text(r), text(r)
    r = s.call("set", id="pump", state="on", for_s=5)
    assert r["structuredContent"]["now"]["auto_off_in_s"] == 5
    s.advance(5_100)
    assert s.pin(26) == 0
    s.close()


@test
def interlock_blocks_both_ways():
    s = Sim()
    assert not s.call("set", id="heat", state="on").get("isError")
    r = s.call("set", id="cool", state="on")
    assert r.get("isError") and "interlock" in text(r), text(r)
    assert s.pin(32) == 0
    s.call("set", id="heat", state="off")
    assert not s.call("set", id="cool", state="on").get("isError")
    r = s.call("set", id="heat", state="on")
    assert r.get("isError") and "cool" in text(r)
    s.close()


@test
def rate_limit_per_output():
    s = Sim()
    for i in range(10):
        r = s.call("set", id="gate", state="toggle")
        assert not r.get("isError"), (i, text(r))
    r = s.call("set", id="gate", state="toggle")
    assert r.get("isError") and "this minute" in text(r)
    assert not s.call("set", id="fan", state="on", level=40).get("isError"), "limit is per output"
    s.advance(60_000)
    assert not s.call("set", id="gate", state="toggle").get("isError")
    s.close()


@test
def pwm_levels():
    s = Sim()
    r = s.call("set", id="fan", level=35)
    assert r["structuredContent"]["now"]["values"]["level"] == 35
    assert s.pin(25) == 35
    r = s.call("set", id="fan", state="on", level=120)
    assert r.get("isError")
    s.call("set", id="fan", state="off")
    assert s.pin(25) == 0
    s.close()


@test
def refuses_parts_the_agent_may_not_touch():
    s = Sim()
    r = s.call("set", id="lamp", state="on")
    assert r.get("isError") and "Valid ids" in text(r)
    assert s.pin(5) == 0
    r = s.call("set", id="secret", state="on")
    assert r.get("isError")
    r = s.call("read", ids=["secret"])
    assert r.get("isError")
    r = s.call("set", id="air", state="on")
    assert r.get("isError")
    s.close()


@test
def pulse_returns_after_off():
    s = Sim()
    r = s.call("pulse", id="gate", ms=500)
    assert not r.get("isError"), text(r)
    assert r["structuredContent"]["now"]["values"]["on"] is False
    assert s.pin(4) == 0
    assert s.call("pulse", id="gate", ms=9000).get("isError")
    s.close()


@test
def history_after_some_minutes():
    s = Sim()
    r = s.call("history", id="air")
    assert "No history yet" in text(r)
    s.advance(5 * 60_000 + 5_000)
    r = s.call("history", id="air", channel="humidity", minutes=10)
    d = r["structuredContent"]
    assert d["channel"] == "humidity" and len(d["samples"]) == 5, d
    assert d["min"] == 48.25
    r = s.call("history", id="air", channel="nope")
    assert r.get("isError") and "temperature" in text(r)
    s.close()


@test
def servo_config_and_angles():
    s = Sim()
    cfg = {"name": "blinds", "parts": [{"id": "blind", "type": "servo", "pin": 18}]}
    r = s.line("#config " + json.dumps(cfg))
    assert r["ok"], r
    assert r["config"]["parts"][0]["boot"] == 90
    assert s.call("set", id="blind", state="off").get("isError")
    r = s.call("set", id="blind", level=45)
    assert r["structuredContent"]["now"]["values"]["angle"] == 45
    names = [t["name"] for t in s.rpc("tools/list")["result"]["tools"]]
    assert "pulse" not in names, "no pulsable parts, so no pulse tool"
    s.close()


@test
def config_validation_catches_mistakes():
    s = Sim()
    bad = {"name": "Bad Name", "parts": [
        {"id": "a", "type": "relay", "pin": 6},
        {"id": "b", "type": "relay", "pin": 35},
        {"id": "c", "type": "relay", "pin": 26},
        {"id": "c", "type": "dht22", "pin": 26},
        {"id": "d", "type": "analog", "pin": 4},
        {"id": "e", "type": "relay", "pin": 2, "interlock": "zzz"},
        {"id": "f", "type": "teleporter", "pin": 3},
        {"id": "g", "type": "bme280"},
    ]}
    r = s.line("#config " + json.dumps(bad))
    assert not r["ok"]
    e = r["errors"]
    for needle in ["name", "flash", "input-only", "used twice", "both use GPIO 26", "analog", "zzz",
                   "teleporter", "i2c.sda"]:
        assert needle in e, (needle, e)
    good = {"name": "ok", "parts": [
        {"id": "t1", "type": "bme280", "i2c": {"sda": 21, "scl": 22}},
        {"id": "t2", "type": "sht3x", "i2c": {"sda": 21, "scl": 22}},
    ]}
    assert s.line("#config " + json.dumps(good))["ok"], "two sensors may share one I2C bus"
    s.close()


@test
def jsonrpc_edge_cases():
    s = Sim()
    r = s.line("{not json")
    assert r["error"]["code"] == -32700
    r = s.rpc("prompts/list")
    assert r["error"]["code"] == -32601
    r = s.rpc("tools/call", {"name": "explode", "arguments": {}})
    assert r["error"]["code"] == -32602
    r = s.line(json.dumps([
        {"jsonrpc": "2.0", "id": "a", "method": "ping"},
        {"jsonrpc": "2.0", "method": "notifications/initialized"},
        {"jsonrpc": "2.0", "id": 7, "method": "tools/list"},
    ]))
    assert isinstance(r, list) and [x["id"] for x in r] == ["a", 7]
    # a lone notification produces no output; the next request must still line up
    s.p.stdin.write(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}) + "\n")
    assert s.rpc("ping")["result"] == {}
    s.close()


@test
def resources_mirror_parts():
    s = Sim()
    s.advance(3_000)  # first sensor sample
    res = s.rpc("resources/list")["result"]["resources"]
    uris = [x["uri"] for x in res]
    assert "esp32-mcp://greenhouse/air" in uris and "esp32-mcp://greenhouse/secret" not in uris
    r = s.rpc("resources/read", {"uri": "esp32-mcp://greenhouse/air"})
    body = json.loads(r["result"]["contents"][0]["text"])
    assert body["values"]["pressure"] == 1013.2
    r = s.rpc("resources/read", {"uri": "esp32-mcp://greenhouse/secret"})
    assert r["error"]["code"] == -32002
    s.close()


@test
def empty_board_still_works():
    p = subprocess.Popen([SIM], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    out, _ = p.communicate(json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/call",
                                       "params": {"name": "describe", "arguments": {}}}) + "\n" +
                           json.dumps({"jsonrpc": "2.0", "id": 2, "method": "tools/list"}) + "\n", timeout=5)
    lines = [json.loads(x) for x in out.splitlines()]
    assert "No parts are configured" in lines[0]["result"]["content"][0]["text"]
    assert [t["name"] for t in lines[1]["result"]["tools"]] == ["describe", "read", "history"]


def main():
    failed = 0
    for fn in TESTS:
        try:
            fn()
            print(f"ok    {fn.__name__}")
        except Exception as e:  # noqa: BLE001
            failed += 1
            print(f"FAIL  {fn.__name__}: {e!r}")
    print(f"\n{len(TESTS) - failed}/{len(TESTS)} passed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
