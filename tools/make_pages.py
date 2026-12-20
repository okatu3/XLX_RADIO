#!/usr/bin/env python3
"""Builds the two flasher pages (web/simple/, web/scan/) from web/page.tmpl.html.

Each edition gets its own page and manifest and neither page links to the other, so a buyer who is given
one link can only install that edition. Usage: python3 tools/make_pages.py [VERSION]
"""
import json
import os
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "web")
VERSION = sys.argv[1] if len(sys.argv) > 1 else "dev"

SCAN_BLOCK = """<label for="scanmods">スキャンするモジュール</label>
<input id="scanmods" value="ABCDE" style="text-transform:uppercase" maxlength="12">
<p class="hint">上のリフレクターのモジュールを並べて入れます（例：ABCDE）。1 秒ごとに順に回り、交信があるとそこで止まります。</p>
<p class="hint"><label style="display:inline;font-weight:400"><input type="checkbox" id="scanon" checked style="width:auto;transform:scale(1.4);margin-right:8px">すぐにスキャンを始める</label></p>
"""

EDITIONS = {
    "simple": dict(ED="SIMPLE", DESC="1 つのモジュールを聞き続ける版です。", COLOR="#1e63c4", COLOR_DARK="#6ea3ff",
                   SCAN_BLOCK=""),
    "scan": dict(ED="SCAN", DESC="いくつかのモジュールを順に回り、交信があったところで止まる版です。", COLOR="#b4500a",
                 COLOR_DARK="#ff9f5a", SCAN_BLOCK=SCAN_BLOCK),
}

tmpl = open(os.path.join(ROOT, "page.tmpl.html"), encoding="utf-8").read()
for key, v in EDITIONS.items():
    page = tmpl
    for k, val in v.items():
        page = page.replace("{{" + k + "}}", val)
    assert "{{" not in page, key
    d = os.path.join(ROOT, key)
    os.makedirs(d, exist_ok=True)
    open(os.path.join(d, "index.html"), "w", encoding="utf-8").write(page)
    manifest = {
        "name": "XLX RADIO " + v["ED"],
        "version": VERSION,
        "new_install_prompt_erase": True,
        # ESP Web Tools picks the build that matches the connected chip
        "builds": [{"chipFamily": "ESP32-S3",
                    "parts": [{"path": "../firmware/xlx_radio_%s.bin" % key, "offset": 0}]},
                   {"chipFamily": "ESP32",
                    "parts": [{"path": "../firmware/xlx_radio_%s_esp32.bin" % key, "offset": 0}]}],
    }
    open(os.path.join(d, "manifest.json"), "w", encoding="utf-8").write(json.dumps(manifest, indent=2) + "\n")
print("pages written for", ", ".join(EDITIONS), "version", VERSION)
