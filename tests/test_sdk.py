#!/usr/bin/env python3
"""Conformance check with the official MCP Python SDK, in both protocol eras.

    pip install mcp
    python3 tests/test_sdk.py                         # against the host simulator over stdio
    python3 tests/test_sdk.py http://<board>/mcp TOKEN  # against a real board (or QEMU) over HTTP

It connects twice: once with mode="auto" (2026-07-28 server/discover) and once with
mode="legacy" (2025-11-25 initialize handshake), lists the tools, reads every part and
switches an output when the board has one.
"""
import asyncio
import json
import os
import sys

import httpx2
from mcp import Client, StdioServerParameters

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def server_for(args):
    if args:
        url = args[0]
        token = args[1] if len(args) > 1 else ""
        headers = {"Authorization": f"Bearer {token}"} if token else {}
        return url, headers
    return StdioServerParameters(command=os.path.join(ROOT, "host", "esp32-mcp-sim"),
                                 args=[os.path.join(ROOT, "tests", "example-config.json")]), None


async def run(mode, args):
    srv, headers = server_for(args)
    kwargs = {"mode": mode}
    if headers is not None:
        from mcp.client.streamable_http import streamable_http_client
        http = httpx2.AsyncClient(headers=headers, timeout=20)
        srv = streamable_http_client(srv, http_client=http)
    async with Client(srv, **kwargs) as client:
        tools = await client.list_tools()
        names = [t.name for t in tools.tools]
        assert names[:2] == ["describe", "read"], names
        d = await client.call_tool("describe", {})
        assert not d.is_error, d
        r = await client.call_tool("read", {})
        assert not r.is_error, r
        readings = json.loads(r.content[0].text)["readings"]
        switched = None
        if "set" in names:
            set_tool = next(t for t in tools.tools if t.name == "set")
            target = set_tool.input_schema["properties"]["id"]["enum"][0]
            s = await client.call_tool("set", {"id": target, "state": "on", "for_s": 2})
            assert not s.is_error, s
            off = await client.call_tool("set", {"id": target, "state": "off"})
            assert not off.is_error, off
            switched = target
        bad = await client.call_tool("read", {"ids": ["does_not_exist"]})
        assert bad.is_error
        res = await client.list_resources()
        era = getattr(client, "protocol_version", None) or "?"
        print(f"ok    mode={mode:6} tools={names} parts={len(readings)} switched={switched} resources={len(res.resources)} era={era}")


async def main():
    args = sys.argv[1:]
    for mode in ("auto", "legacy"):
        await run(mode, args)


if __name__ == "__main__":
    asyncio.run(main())
