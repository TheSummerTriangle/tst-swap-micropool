#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Regenerate the README diagrams in docs/assets/showcase/.

Usage: python3 -I docs/showcase-001/make_diagrams.py

Outputs
  architecture.svg   Miner, MicroPool and the operator's own Swap node
  comparison.svg     Original MicroPool vs TST Swap MicroPool, five-minute
                     mainnet observation (values from docs/PERFORMANCE.md)

Flat Catppuccin Mocha, text left as live <text> (Inter, then common system
sans-serif fonts). The comparison bars share a zero baseline and a linear scale
within each row, so a longer TST bar (CPU) is drawn as longer. No network
access, no build, no measurement: the numbers are copied from the retained
comparison table and checked against it by check_showcase.py.
"""
from pathlib import Path

OUT = Path(__file__).resolve().parent.parent / "assets" / "showcase"

CRUST, MANTLE, BASE = "#11111b", "#181825", "#1e1e2e"
SURF0, SURF1, SURF2 = "#313244", "#45475a", "#585b70"
OVER0, OVER1, SUB0, TEXT = "#6c7086", "#7f849c", "#a6adc8", "#cdd6f4"
BLUE, PEACH, TEAL = "#89b4fa", "#fab387", "#94e2d5"
FONT = "Inter, 'Segoe UI', 'Helvetica Neue', Arial, 'DejaVu Sans', sans-serif"
LICENSE = "<!-- SPDX-License-Identifier: GPL-3.0-or-later. Original artwork. Palette: Catppuccin Mocha. -->"

# Source: docs/PERFORMANCE.md, "0.1.0 Early Access measured comparison".
# (label, unit note, original value, new value, original text, new text, verdict, verdict colour)
ROWS = [
    ("Share round-trip time", "mean, lower is better", 13.397, 0.441,
     "13.4 ms", "0.44 ms", "30× lower", TEAL),
    ("Pool memory", "resident, mean, lower is better", 153522.9, 8553.7,
     "153,523 kB", "8,554 kB", "17.9× lower", TEAL),
    ("Pool CPU", "mean, % of one core, lower is better", 6.296, 16.745,
     "6.3%", "16.7%", "2.7× higher", PEACH),
]


def architecture_svg():
    """Portrait layout: stays legible when a phone scales it to column width."""
    w, h = 480, 562
    nx, nw, nh = 40, 400, 100
    ys = [28, 196, 364]
    nodes = [
        ("TST Swap Miner", ["Finds proofs on your NVIDIA GPU"], False),
        ("TST Swap MicroPool", ["Verifies shares, keeps the block ledger,", "builds and submits blocks"], True),
        ("Your Swap node", ["Local daemon, in sync with the", "Swap network"], False),
    ]
    parts = []
    for y, (name, lines, hero) in zip(ys, nodes):
        fill, stroke, sw = (("#24273a", BLUE, 2) if hero else (MANTLE, SURF1, 1.5))
        parts.append(
            f'<rect x="{nx}" y="{y}" width="{nw}" height="{nh}" rx="14" fill="{fill}" stroke="{stroke}" stroke-width="{sw}"/>'
            f'<text x="{nx + 24}" y="{y + 38}" font-family="{FONT}" font-size="21" font-weight="600" fill="{TEXT}">{name}</text>'
        )
        for i, line in enumerate(lines):
            parts.append(
                f'<text x="{nx + 24}" y="{y + 66 + 22 * i}" font-family="{FONT}" font-size="15" fill="{SUB0}">{line}</text>'
            )
    arrows = [("jobs and shares", ys[0] + nh, ys[1]), ("JSON-RPC", ys[1] + nh, ys[2])]
    for label, y1, y2 in arrows:
        parts.append(
            f'<line x1="{nx + 60}" y1="{y1 + 8}" x2="{nx + 60}" y2="{y2 - 10}" stroke="{BLUE}" stroke-width="2" marker-end="url(#arrow)"/>'
            f'<text x="{nx + 84}" y="{(y1 + y2) / 2 + 5}" font-family="{FONT}" font-size="14" fill="{SUB0}">{label}</text>'
        )
    return f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}" role="img" aria-labelledby="t d">
  <title id="t">How TST Swap MicroPool fits together</title>
  <desc id="d">TST Swap Miner sends jobs and shares to TST Swap MicroPool over the MicroPool pool protocol. MicroPool takes work from, and submits blocks to, your own local Swap node over JSON-RPC. The node connects to the Swap network.</desc>
  {LICENSE}
  <defs>
    <marker id="arrow" markerWidth="10" markerHeight="10" refX="8" refY="3" orient="auto" markerUnits="strokeWidth">
      <path d="M0,0 L8,3 L0,6 Z" fill="{BLUE}"/>
    </marker>
  </defs>
  <rect width="{w}" height="{h}" rx="18" fill="{BASE}"/>
  <rect x="0.75" y="0.75" width="{w - 1.5}" height="{h - 1.5}" rx="17.25" fill="none" stroke="{SURF0}" stroke-width="1.5"/>
  {''.join(parts)}
  <line x1="{nx}" y1="496" x2="{nx + nw}" y2="496" stroke="{SURF0}" stroke-width="1"/>
  <text x="{w / 2}" y="524" text-anchor="middle" font-family="{FONT}" font-size="15" fill="{SUB0}">Your miners, your pool, your node.</text>
  <text x="{w / 2}" y="545" text-anchor="middle" font-family="{FONT}" font-size="15" fill="{SUB0}">No account, no cloud, no developer fee.</text>
</svg>
"""


def comparison_svg():
    """640 px canvas: text stays readable when scaled to a phone column."""
    w = 640
    left, right = 24, w - 24
    bar_max = 330
    top = 112
    row_h = 138
    h = top + row_h * len(ROWS) + 92
    parts = [
        f'<text x="{left}" y="40" font-family="{FONT}" font-size="14" font-weight="600" letter-spacing="2" fill="{BLUE}">SAME MINER, SAME GPU, SAME NODE</text>',
        f'<rect x="{left}" y="58" width="12" height="12" rx="3" fill="{OVER0}"/>'
        f'<text x="{left + 20}" y="69" font-family="{FONT}" font-size="14" fill="{SUB0}">Original MicroPool</text>'
        f'<rect x="{left + 168}" y="58" width="12" height="12" rx="3" fill="{BLUE}"/>'
        f'<text x="{left + 188}" y="69" font-family="{FONT}" font-size="14" fill="{SUB0}">TST Swap MicroPool</text>',
    ]
    for i, (label, note, a, b, at, bt, verdict, color) in enumerate(ROWS):
        y0 = top + i * row_h
        scale = bar_max / max(a, b)
        wa, wb = max(a * scale, 3), max(b * scale, 3)
        parts.append(
            f'<line x1="{left}" y1="{y0 - 14}" x2="{right}" y2="{y0 - 14}" stroke="{SURF0}" stroke-width="1"/>'
            f'<text x="{left}" y="{y0 + 18}" font-family="{FONT}" font-size="18" font-weight="600" fill="{TEXT}">{label}</text>'
            f'<text x="{right}" y="{y0 + 18}" text-anchor="end" font-family="{FONT}" font-size="20" font-weight="700" fill="{color}">{verdict}</text>'
            f'<text x="{left}" y="{y0 + 38}" font-family="{FONT}" font-size="13" fill="{OVER1}">{note}</text>'
            f'<rect x="{left}" y="{y0 + 52}" width="{wa:.1f}" height="24" rx="5" fill="{OVER0}"/>'
            f'<text x="{left + wa + 10:.1f}" y="{y0 + 70}" font-family="{FONT}" font-size="15" fill="{SUB0}">{at}</text>'
            f'<rect x="{left}" y="{y0 + 84}" width="{wb:.1f}" height="24" rx="5" fill="{BLUE}"/>'
            f'<text x="{left + wb + 10:.1f}" y="{y0 + 102}" font-family="{FONT}" font-size="15" font-weight="600" fill="{TEXT}">{bt}</text>'
        )
    foot = top + row_h * len(ROWS) + 8
    notes = [
        "One five-minute window per pool: Windows, RTX 3080 12 GB,",
        "mainnet node at difficulty 8. Bars start at zero and each row has",
        "its own scale. An observation, not a benchmark campaign.",
    ]
    parts.append(f'<line x1="{left}" y1="{foot - 14}" x2="{right}" y2="{foot - 14}" stroke="{SURF0}" stroke-width="1"/>')
    for i, line in enumerate(notes):
        parts.append(
            f'<text x="{left}" y="{foot + 10 + 20 * i}" font-family="{FONT}" font-size="13" fill="{OVER1}">{line}</text>'
        )
    return f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}" role="img" aria-labelledby="t d">
  <title id="t">Original MicroPool compared with TST Swap MicroPool</title>
  <desc id="d">Mean share round-trip time fell from 13.4 ms to 0.44 ms, about 30 times lower. Pool resident memory fell from 153,523 kB to 8,554 kB, 17.9 times lower. Pool CPU use rose from 6.3% to 16.7% of one core, 2.7 times higher. One five-minute window per pool on a Windows RTX 3080 12 GB against a mainnet node at difficulty 8.</desc>
  {LICENSE}
  <rect width="{w}" height="{h}" rx="18" fill="{BASE}"/>
  <rect x="0.75" y="0.75" width="{w - 1.5}" height="{h - 1.5}" rx="17.25" fill="none" stroke="{SURF0}" stroke-width="1.5"/>
  {''.join(parts)}
</svg>
"""


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "architecture.svg").write_text(architecture_svg())
    (OUT / "comparison.svg").write_text(comparison_svg())
    print("wrote", OUT)


if __name__ == "__main__":
    main()
