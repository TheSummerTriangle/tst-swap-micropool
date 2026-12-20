#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Render the README console images from the retained MP-009 ANSI previews.

The previews under docs/previews/mp009/ were produced by the console renderer
from tests/fixtures/mp009-snapshot.json, which is synthetic MOCK/test data.
This script performs no build and starts no pool, console, miner or daemon.

Usage: python3 -I docs/showcase-001/make_console_images.py
Requires: google-chrome, magick.
"""
import html
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PREVIEWS = ROOT / "docs" / "previews" / "mp009"
OUT = ROOT / "docs" / "assets" / "showcase"

BASE, MANTLE = "#1e1e2e", "#181825"
SURF0, SURF1 = "#313244", "#45475a"
OVER1, TEXT = "#7f849c", "#cdd6f4"

SGR = re.compile(r"\x1b\[([0-9;]*)m")


def ansi_to_html(text):
    out, pos, fg, bold = [], 0, None, False

    def emit(chunk):
        if not chunk:
            return
        chunk = html.escape(chunk)
        style = (f"color:{fg};" if fg else "") + ("font-weight:700;" if bold else "")
        out.append(f'<span style="{style}">{chunk}</span>' if style else chunk)

    for m in SGR.finditer(text):
        emit(text[pos:m.start()])
        codes = [c for c in m.group(1).split(";") if c] or ["0"]
        i = 0
        while i < len(codes):
            c = codes[i]
            if c == "0":
                fg, bold = None, False
            elif c == "1":
                bold = True
            elif c == "39":
                fg = None
            elif c == "38" and codes[i + 1:i + 2] == ["2"] and len(codes) >= i + 5:
                fg = "#%02x%02x%02x" % tuple(int(v) for v in codes[i + 2:i + 5])
                i += 4
            i += 1
        pos = m.end()
    emit(text[pos:])
    return "".join(out)


def mark_rows(html_text):
    """Join the half-block logo rows so the TST mark has no horizontal seams."""
    out = []
    for line in html_text.split("\n"):
        is_logo = ("▀" in line or "█" in line) and len(out) < 8
        out.append(f'<span class="mk">{line}</span>' if is_logo else line)
    return "\n".join(out)


def preview(name):
    return PREVIEWS.joinpath(name).read_text(encoding="utf-8").rstrip("\n")


def hero_body():
    """TST mark, the main status panel and the block lifecycle.

    summary-100.ansi opens with the mark and a short state block that the
    status panel repeats, so keep the mark, drop the repeated block and join the
    status panel to the blocks panel. Every line comes from the retained previews.
    """
    summary = preview("summary-100.ansi").split("\n")
    plain = [re.sub(r"\x1b\[[0-9;]*m", "", line) for line in summary]
    mark = summary[:3]
    panel = next(i for i, line in enumerate(plain) if line.startswith("\u2500\u2500 TST Swap MicroPool"))
    return "\n".join(mark + [""] + summary[panel:]) + "\n\n" + preview("panel-blocks-100.ansi")


def render_image(body, out_name, window_size):
    page = f"""<!doctype html><meta charset="utf-8"><style>
html,body{{margin:0;background:transparent}}
.win{{display:inline-block;background:{BASE};border-radius:12px;overflow:hidden;border:1px solid {SURF0}}}
.bar{{height:34px;background:{MANTLE};display:flex;align-items:center;padding:0 14px;gap:8px;border-bottom:1px solid {SURF0}}}
.dot{{width:11px;height:11px;border-radius:50%;background:{SURF1}}}
.ttl{{margin-left:10px;color:{OVER1};font:12px 'Inter',sans-serif}}
span.mk{{display:inline-block;line-height:1.3;height:1.3em;vertical-align:top}}
pre{{margin:0;padding:18px 22px 22px;color:{TEXT};font:14px/1.42 'JetBrainsMonoNerdFontMono','JetBrains Mono','DejaVu Sans Mono',monospace;white-space:pre}}
</style><div class="win"><div class="bar"><i class="dot"></i><i class="dot"></i><i class="dot"></i><span class="ttl">mp-micropool-console · MOCK preview</span></div>
<pre>{mark_rows(ansi_to_html(body))}</pre></div>"""
    out = OUT / out_name
    OUT.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "console.html"
        src.write_text(page, encoding="utf-8")
        shot = Path(tmp) / "raw.png"
        subprocess.run(
            [
                "google-chrome",
                "--headless=new",
                "--no-sandbox",
                "--disable-gpu",
                "--hide-scrollbars",
                "--default-background-color=00000000",
                "--force-device-scale-factor=2",
                f"--window-size={window_size}",
                f"--screenshot={shot}",
                f"file://{src}",
            ],
            check=True,
            capture_output=True,
        )
        subprocess.run(
            ["magick", str(shot), "-trim", "+repage", "-strip", "-colors", "128", str(out)],
            check=True,
        )
    print("wrote", out)


def main():
    render_image(hero_body(), "console.png", "1000,1300")
    render_image(
        preview("panel-shares-100.ansi") + "\n\n" + preview("panel-network-100.ansi"),
        "console-panels.png",
        "1000,1400",
    )


if __name__ == "__main__":
    main()
