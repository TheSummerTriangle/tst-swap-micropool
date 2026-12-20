#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Regenerate the TST Swap MicroPool brand assets in docs/assets/showcase/.

Usage: python3 -I docs/showcase-001/make_assets.py

Outputs
  banner.svg               README banner (1280 x 320)
  mark.svg                 square TST mark
  wordmark-micropool.svg   TST Swap MicroPool lockup
  social-preview.png       1280 x 640 repository social preview

The TST lettering is drawn on a 5x5 grid with one-cell strokes, matching the
TST Swap Miner identity and the terminal startup mark. Flat Catppuccin Mocha
Blue (#89b4fa), no imagery. Wordmark text: Inter Display (SIL OFL 1.1),
converted to outlines so the SVGs need no fonts.
Requires: inkscape, rsvg-convert.
"""
import re
import subprocess
import tempfile
from pathlib import Path

OUT = Path(__file__).resolve().parent.parent / "assets" / "showcase"

# Catppuccin Mocha
CRUST, MANTLE, BASE = "#11111b", "#181825", "#1e1e2e"
SURF0, SURF1 = "#313244", "#45475a"
OVER1, SUB0, TEXT, BLUE = "#7f849c", "#a6adc8", "#cdd6f4", "#89b4fa"

# T and S on a 5x5 grid (the S has two clipped corners): (x, y, w, h) cells.
# Letters sit 6 cells apart, so TST is 17 x 5.
T = [(0, 0, 5, 1), (2, 1, 1, 4)]
S = [(0, 0, 4, 1), (0, 1, 1, 1), (0, 2, 5, 1), (4, 3, 1, 1), (1, 4, 4, 1)]
MARK_W, MARK_H = 17, 5


def glyph_path():
    e = 0.02
    parts = []
    for ox, letter in ((0, T), (6, S), (12, T)):
        for x, y, w, h in letter:
            parts.append(
                f"M{ox + x - e:g} {y - e:g}h{w + 2 * e:g}v{h + 2 * e:g}"
                f"h{-(w + 2 * e):g}z"
            )
    return "".join(parts)


def glyph(x, y, unit, color):
    return (
        f'<path transform="translate({x} {y}) scale({unit})" fill="{color}" '
        f'd="{glyph_path()}"/>'
    )


def lockup(width, height, unit, name, name_size, rx, border=True):
    """TST mark plus product name, vertically centered on Mocha Base."""
    gh = MARK_H * unit
    top = (height - gh) / 2
    left = round(height * 0.31)
    text_x = left + MARK_W * unit + round(unit * 3)
    baseline = top + gh
    frame = (
        f'<rect x="0.75" y="0.75" width="{width - 1.5}" height="{height - 1.5}" '
        f'rx="{rx - 0.5}" fill="none" stroke="{SURF0}" stroke-width="1.5"/>'
        if border
        else ""
    )
    return f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width} {height}" width="{width}" height="{height}" role="img" aria-labelledby="t">
  <title id="t">TST {name}</title>
  <!-- SPDX-License-Identifier: GPL-3.0-or-later. Original artwork. Palette: Catppuccin Mocha. -->
  <rect width="{width}" height="{height}" rx="{rx}" fill="{BASE}"/>
  {glyph(left, top, unit, BLUE)}
  <text x="{text_x:g}" y="{baseline:g}" font-family="Inter Display" font-weight="600" font-size="{name_size}" letter-spacing="{-name_size * 0.02:g}" fill="{TEXT}">{name}</text>
  {frame}
</svg>
"""


def banner_svg():
    return lockup(1280, 320, 18, "Swap MicroPool", 100, 18)


def wordmark_micropool_svg():
    return lockup(900, 200, 11, "Swap MicroPool", 78, 14)


def mark_svg():
    unit = 2.7
    w, h = MARK_W * unit, MARK_H * unit
    return f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64" width="64" height="64" role="img" aria-label="TST mark">
  <!-- SPDX-License-Identifier: GPL-3.0-or-later. Original artwork. Palette: Catppuccin Mocha. -->
  <rect width="64" height="64" rx="14" fill="{BLUE}"/>
  {glyph(round((64 - w) / 2, 2), round((64 - h) / 2, 2), unit, CRUST)}
</svg>
"""


def social_svg():
    w, h, unit = 1280, 640, 20
    gh = MARK_H * unit
    left = 120
    top = 205
    text = (
        f'<text x="{left + MARK_W * unit + 60}" y="{top + gh}" '
        f'font-family="Inter Display" font-weight="600" font-size="100" '
        f'letter-spacing="-2" fill="{TEXT}">Swap MicroPool</text>'
        f'<text x="{left}" y="{top + gh + 120}" font-family="Inter" font-weight="400" '
        f'font-size="34" fill="{SUB0}">Self-hosted Swap (XWP) solo mining. '
        f'Open source. No developer fee.</text>'
    )
    return f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}">
  <!-- SPDX-License-Identifier: GPL-3.0-or-later. Original artwork. Palette: Catppuccin Mocha. -->
  <rect width="{w}" height="{h}" fill="{BASE}"/>
  <rect y="{h - 14}" width="{w}" height="14" fill="{BLUE}"/>
  {glyph(left, top, unit, BLUE)}
  {text}
</svg>
"""


def to_outlines(svg_text, name):
    with tempfile.TemporaryDirectory() as tmp:
        src, dst = Path(tmp) / f"{name}-src.svg", Path(tmp) / f"{name}.svg"
        src.write_text(svg_text)
        subprocess.run(
            [
                "inkscape",
                str(src),
                "--export-text-to-path",
                "--export-plain-svg",
                f"--export-filename={dst}",
            ],
            check=True,
            capture_output=True,
        )
        return dst.read_text()


def slim(svg_text):
    """Drop Inkscape metadata and fold whitespace so the file diffs cleanly."""
    svg_text = re.sub(r"<\?xml[^>]*\?>\s*", "", svg_text)
    svg_text = re.sub(r"<metadata.*?</metadata>", "", svg_text, flags=re.S)
    svg_text = re.sub(r'\s(inkscape|sodipodi):[a-z\-]+="[^"]*"', "", svg_text)
    svg_text = re.sub(r"<sodipodi:namedview.*?/>", "", svg_text, flags=re.S)
    svg_text = re.sub(r'\sxmlns:(inkscape|sodipodi|dc|cc|rdf)="[^"]*"', "", svg_text)
    return re.sub(r"\n\s*\n+", "\n", svg_text).strip() + "\n"


def rasterize(svg_path, png_path):
    subprocess.run(["rsvg-convert", str(svg_path), "-o", str(png_path)], check=True)


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "banner.svg").write_text(slim(to_outlines(banner_svg(), "banner")))
    (OUT / "wordmark-micropool.svg").write_text(
        slim(to_outlines(wordmark_micropool_svg(), "wp"))
    )
    (OUT / "mark.svg").write_text(mark_svg())
    with tempfile.TemporaryDirectory() as tmp:
        soc = Path(tmp) / "social.svg"
        soc.write_text(to_outlines(social_svg(), "social"))
        rasterize(soc, OUT / "social-preview.png")
    print("wrote", OUT)


if __name__ == "__main__":
    main()
