# ESP32-MCP Server

[![build](https://github.com/GordeLabs/esp32-mcp-server/actions/workflows/build.yml/badge.svg)](https://github.com/GordeLabs/esp32-mcp-server/actions/workflows/build.yml)
[![license: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
![chips](https://img.shields.io/badge/ESP32%20%C2%B7%20S2%20%C2%B7%20S3%20%C2%B7%20C3%20%C2%B7%20C6-supported-green)
![MCP](https://img.shields.io/badge/MCP-2025--11--25%20%2B%202026--07--28-purple)

**Turn any ESP32 into an MCP server.** Claude, Cursor, VS Code or any other AI agent can then read the
board's sensors and switch its relays over Wi-Fi. Flash it from your browser, pick your parts on the
board's own web page, and paste one line into your agent. You don't write any code.

```
You:    Is the soil dry? If it is, water the plants for 20 seconds.
Claude: read(soil) → 18 %. That's dry.  set(pump, on, for_s=20) → pump is on; auto-off in 20 s.
```

<p align="center">
  <img src="docs/screenshots/board.png" width="240" alt="Live readings and switches">
  <img src="docs/screenshots/parts.png" width="240" alt="Parts editor">
  <img src="docs/screenshots/connect.png" width="240" alt="Connect an agent">
</p>

## How it works

```mermaid
flowchart LR
  A["AI agent<br/>Claude Code · Cursor · VS Code"] -- "HTTP POST /mcp<br/>JSON-RPC + token" --> B["ESP32 running<br/>ESP32-MCP"]
  C["claude.ai · Claude phone app"] -- HTTPS --> T["Cloudflare tunnel<br/>on a home computer"] --> B
  B --> R["relays · PWM · servos"]
  S["sensors · buttons · counters"] --> B
```

The ESP32 runs a small web server. An agent sends an MCP message (for example "call `set` on `pump`
with `for_s` 20"), the firmware checks the token and the safety rules, switches the pin and replies.
Each request gets one reply, with no open connection between them, which keeps it light enough for a
microcontroller.

## Why this one

- **No code and no recompiling.** Most ESP32 MCP examples are code you edit and rebuild for every
  sensor. Here you set up parts in the browser, and the agent's tools follow your setup.
- **Install from the browser.** Plug the board into USB, open the install page and click Install. Enter
  your Wi-Fi details in the same window.
- **Ready-made presets.** Start from a 4-channel relay board, a BME280 climate sensor, plant watering, a
  gate opener, door and motion sensors, or fan and light dimming.
- **Connect any agent.** The board's web page shows copy-paste setup lines for Claude Code, Claude Desktop,
  claude.ai, Cursor, VS Code and any other MCP client.
- **Safe by default.** Relays switch off by themselves after a time limit. You can set interlocks
  between outputs, and agents are rate-limited. Every action an agent takes goes into a log you can read.
- **Works on these chips:** ESP32, ESP32-S2, ESP32-S3, ESP32-C3 and ESP32-C6, with 4 MB of flash or more.

## Quick start (5 minutes)

1. **Flash.** Open the [install page](https://gordelabs.github.io/esp32-mcp-server/) in Chrome or Edge, connect
   the board with USB and click **Install**. If the board doesn't show up, hold its BOOT button while
   you plug it in.
2. **Wi-Fi.** When the install finishes, the same window asks for your Wi-Fi name and password. If you
   skip this step, join the Wi-Fi network `esp32-mcp-xxxx` that the board opens, and a setup page appears.
3. **Claim the board.** Open `http://esp32-mcp-xxxx.local` (the install window shows the link) and choose an
   admin password.
4. **Add your parts.** Open the **Parts** tab and pick a preset or add parts one by one. The editor checks
   every pin before it saves: it catches flash pins, input-only pins, pins used twice and analog pins
   that can't work with Wi-Fi on.
5. **Connect your agent.** Open the **Connect an agent** tab and copy the line for your client. For
   Claude Code it looks like this:

   ```sh
   claude mcp add --transport http greenhouse http://greenhouse.local/mcp \
     --header "Authorization: Bearer emcp_…"
   ```

More detail: [client setup](docs/clients.md) · [using it from claude.ai and your phone](docs/claude-ai.md) ·
[wiring](docs/wiring.md).

## What agents see

There are five tools, and every one is described by the parts you configured. The agent learns your
real part ids, units and limits, so it doesn't have to guess.

| Tool | What it does |
| --- | --- |
| `describe` | Lists the board, its parts, their units, limits and what each part is for |
| `read` | Gets current values for one part, several parts or all of them, plus board health (Wi-Fi signal, memory, uptime) |
| `set` | Turns an output on, off or toggles it, sets a PWM level or servo angle, with an optional `for_s` auto-off |
| `pulse` | Switches a relay on for 10–5000 ms, like a doorbell or a gate button |
| `history` | Gets one value per minute for the last 60 minutes |

Every part is also an MCP resource (`esp32-mcp://<board>/<part>`). Read-only tokens never see `set` or
`pulse`.

## Supported parts

| Type | Parts |
| --- | --- |
| Outputs | `relay`, `gpio_out`, `pwm` (fans, LED strips, dimmers), `servo` |
| Inputs | `digital_in` (buttons, reed switches, PIR motion), `analog` (soil, light, pots; map raw values to %, lux and so on), `counter` (rain gauges, flow meters, anemometers) |
| Climate | `dht11`, `dht22`, `ds18b20`, `bme280`, `bmp280`, `sht3x`, `aht20` |

A board can have up to 16 parts. Each part has a label that the agent sees. You can also set what the agent may do with each part:
`"agent": "control"` (the default), `"read"` (the agent can only look) or `"hidden"`.

## Safety

ESP32-MCP switches real devices, so the firmware enforces the limits itself. It doesn't rely on the
agent being careful.

- **Auto-off.** Relays and digital outputs switch off after `max_on_s` seconds (600 by default; set it to
  0 to turn this off). If an agent asks for a longer `for_s`, the firmware caps it and tells the agent so.
- **Interlocks.** `"interlock": "valve_out"` means this output refuses to turn on while `valve_out` is
  on. Use it for motor forward and reverse, or heating and cooling.
- **Rate limit.** An agent can switch each output at most 10 times a minute.
- **Boot state.** Every output starts in a known state after a power cut (off by default).
- **Activity log.** Every agent action, safety action and settings change is listed in the Activity tab.
- **Safe updates.** Firmware updates go to a second slot. If the new firmware fails to start and run for
  30 seconds, the board rolls back to the previous version.

ESP32-MCP is not a safety device. Don't use it for anything where a wrong switch could hurt someone. Use
mains relays only if you know how to wire them safely.

## Security

- The MCP endpoint needs a token. The board makes one when you claim it, and you can replace it from
  Settings. There is also a second, read-only token.
- The web UI uses your admin password, which is stored as a salted PBKDF2 hash. After 10 wrong
  passwords in a minute, the board stops accepting logins for that minute.
- Requests from other web pages are blocked: the board checks the browser's `Origin` header and needs a
  custom header for every change.
- The board serves plain HTTP on your home network, the same as most smart-home devices. Don't
  forward its port to the internet. To reach it from outside your network, use a tunnel (see
  [docs/claude-ai.md](docs/claude-ai.md)), and remember that anyone with the token URL can control it.
- To factory-reset the board, hold BOOT for 10 seconds.

## Building from source

The firmware uses ESP-IDF v5.4. The easiest way to build it is the Espressif Docker image:

```sh
cd firmware
docker run --rm -v "$PWD/..":/project -w /project/firmware espressif/idf:v5.4.2 \
  idf.py set-target esp32s3 build      # or esp32, esp32s2, esp32c3, esp32c6
idf.py -p /dev/ttyUSB0 flash monitor   # with ESP-IDF installed locally
```

Layout:

```
firmware/main/core/      portable logic: config validation, safety rules, MCP protocol (no ESP-IDF code)
firmware/main/platform/  ESP32 parts: GPIO/ADC/PWM, sensor drivers, Wi-Fi, web server, storage, Improv
webui/index.html         the board's whole web UI (one file, no dependencies, gzipped into the firmware)
boards/*.json            presets shown in the Parts tab
host/                    a simulator that runs the core code on your computer over stdio
install/                 the browser install page (ESP Web Tools)
```

## Testing

Each of these runs in CI on every push.

```sh
make -C host && python3 tests/test_sim.py   # core logic in a simulator, built with ASan and UBSan
pip install mcp && python3 tests/test_sdk.py # official MCP Python SDK against the simulator, both protocol eras
firmware/tools/qemu_start.sh                 # the real ESP32 firmware booted in QEMU...
python3 tests/test_qemu.py                   # ...tested end to end over HTTP: claim, config, auth, auto-off, SDK
```

MCP support: Streamable HTTP with JSON responses. The firmware supports protocol versions 2024-11-05
through 2025-11-25 (with the `initialize` handshake) and 2026-07-28 (stateless, with `server/discover`).

## Contributing

Issues and pull requests are welcome, especially new sensor drivers and board presets. A new preset is
just a JSON file in `boards/`. Run `make -C host && python3 tests/test_sim.py` before you send a change.

## License

MIT
