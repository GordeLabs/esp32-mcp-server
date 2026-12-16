#!/usr/bin/env python3
"""Writes the ESP Web Tools manifest for the install page."""
import json
import sys

FAMILIES = {"esp32": "ESP32", "esp32s2": "ESP32-S2", "esp32s3": "ESP32-S3", "esp32c3": "ESP32-C3", "esp32c6": "ESP32-C6"}

version, out = sys.argv[1], sys.argv[2]
manifest = {
    "name": "ESP32-MCP",
    "version": version,
    "new_install_prompt_erase": True,
    "new_install_improv_wait_time": 20,
    "builds": [
        {"chipFamily": fam, "improv": True, "parts": [{"path": f"firmware/esp32-mcp-{t}.factory.bin", "offset": 0}]}
        for t, fam in FAMILIES.items()
    ],
}
with open(out, "w") as f:
    json.dump(manifest, f, indent=2)
