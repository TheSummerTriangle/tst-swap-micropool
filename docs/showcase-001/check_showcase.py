#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Documentation and presentation checks for MP-SHOWCASE-001.

Checks local files only: links and anchors, documentation index coverage,
brand/console assets and README claim discipline. No network access, build,
mining, benchmark or GPU use.

Usage: python3 -I docs/showcase-001/check_showcase.py
"""
import pathlib
import re
import struct
import sys
import xml.etree.ElementTree as ET

ROOT = pathlib.Path(__file__).resolve().parents[2]
fails, notes = [], []

PAGES = [ROOT / "README.md", ROOT / "docs" / "README.md"] + sorted(
    p for p in (ROOT / "docs").glob("*.md") if p.name != "README.md"
)
PAGES += [
    ROOT / "docs/showcase-001/README.md",
    ROOT / "docs/assets/showcase/README.md",
]


def slug(h):
    h = re.sub(r"[`*_]", "", h.strip().lower())
    h = re.sub(r"[^\w\- ]", "", h, flags=re.U)
    return h.replace(" ", "-")


def anchors(path):
    return {
        slug(m.group(1))
        for m in re.finditer(r"^#{1,6}\s+(.*)$", path.read_text(encoding="utf-8"), re.M)
    }


def strip_code(text):
    return re.sub(r"```.*?```", "", text, flags=re.S)


def links(text):
    text = strip_code(text)
    for m in re.finditer(r"\]\(([^)\s]+)\)", text):
        yield m.group(1)
    for m in re.finditer(r'(?:href|src)="([^"]+)"', text):
        yield m.group(1)


# 1. local links and anchors
count = 0
for f in PAGES:
    if not f.exists():
        fails.append(f"missing page {f.relative_to(ROOT)}")
        continue
    for target in links(f.read_text(encoding="utf-8")):
        if re.match(r"(https?:|mailto:)", target):
            continue
        count += 1
        path, _, frag = target.partition("#")
        dest = (f.parent / path).resolve() if path else f
        if not dest.exists():
            fails.append(f"{f.relative_to(ROOT)}: missing target {target}")
        elif frag and dest.suffix == ".md" and slug(frag) not in anchors(dest):
            fails.append(f"{f.relative_to(ROOT)}: missing anchor {target}")
notes.append(f"{count} local links and anchors checked in {len(PAGES)} pages")

# 2. docs index coverage
index = (ROOT / "docs/README.md").read_text(encoding="utf-8")
for p in sorted((ROOT / "docs").glob("*.md")):
    if p.name != "README.md" and f"({p.name}" not in index:
        fails.append(f"docs/README.md does not index {p.name}")
notes.append("every docs/*.md is reachable from the index")

# 3. assets: present, well-formed, light, with alt text
LIMITS = {
    "banner.svg": 120_000,
    "mark.svg": 8_000,
    "wordmark-micropool.svg": 120_000,
    "architecture.svg": 120_000,
    "console.png": 500_000,
    "console-panels.png": 500_000,
    "social-preview.png": 400_000,
}
assets = ROOT / "docs/assets/showcase"
for name, limit in LIMITS.items():
    p = assets / name
    if not p.exists():
        fails.append(f"missing asset {name}")
        continue
    size = p.stat().st_size
    if size > limit:
        fails.append(f"{name} is {size} bytes, over {limit}")
    if name.endswith(".svg"):
        try:
            root = ET.fromstring(p.read_bytes())
        except ET.ParseError as e:
            fails.append(f"{name} is not well-formed XML: {e}")
            continue
        if name in ("banner.svg", "wordmark-micropool.svg") and "<text" in p.read_text(
            encoding="utf-8"
        ):
            fails.append(f"{name} contains live <text>; wordmark must be outlined")
        if name == "banner.svg" and not any(c.tag.endswith("title") for c in root):
            fails.append("banner.svg has no <title>")
    else:
        data = p.read_bytes()
        if data[:8] != b"\x89PNG\r\n\x1a\n":
            fails.append(f"{name} is not a PNG")
        else:
            w, h = struct.unpack(">II", data[16:24])
            notes.append(f"{name}: {w}x{h}, {size // 1024} KiB")
            if name == "social-preview.png" and (w, h) != (1280, 640):
                fails.append("social-preview.png must be 1280x640")
            if name.startswith("console-") and w < 1000:
                fails.append(f"{name} is below the intended 2x capture width")
readme = (ROOT / "README.md").read_text(encoding="utf-8")
for m in re.finditer(r"<img\b[^>]*>", readme, flags=re.S):
    tag = m.group(0)
    if not re.search(r'\balt="[^"]*"', tag):
        fails.append(f"README image without alt attribute: {tag[:70]}")
    elif 'alt=""' in tag and "mark.svg" not in tag:
        fails.append(f"README image with empty alt: {tag[:70]}")
notes.append("assets present, well-formed, within size limits; README images have alt text")

# 4. claim discipline and required content
front = {
    ROOT / "README.md": readme,
    ROOT / "docs/README.md": index,
    ROOT / "docs/showcase-001/README.md": (ROOT / "docs/showcase-001/README.md").read_text(
        encoding="utf-8"
    ),
}
rules = [
    (r"(?i)\b(fastest|highest[- ]performing|outperform\w*|faster than|beats?)\b", "superiority wording"),
    (r"(?i)\bsupports? (all|every|any) (nvidia|gpu)", "unqualified hardware claim"),
    (r"(?i)\b(works? with|compatible with) (all|any|every) (public )?pools?", "unqualified pool claim"),
    (r"releases/(latest/)?download", "direct release-asset link (no release exists)"),
    (r"(?i)TODO|FIXME|lorem ipsum", "placeholder text"),
    (r"/home/|C:\\Users|\b192\.168\.|\b10\.\d+\.\d+\.\d+\b", "personal path or private address"),
    (r"[\U0001F300-\U0001FAFF\u2600-\u27BF]", "emoji"),
    (r"img\.shields\.io|badge", "badge"),
]
for f, text in front.items():
    for pat, why in rules:
        hay = text if why == "personal path or private address" else strip_code(text)
        for m in re.finditer(pat, hay):
            fails.append(f"{f.relative_to(ROOT)}: {why}: {m.group(0)!r}")
required = [
    (r"(?i)not production-ready", "development status"),
    (r"(?i)no release or package\s+has been published", "pre-release disclosure"),
    (r"(?i)mainnet is an explicit opt-in mode", "mainnet disclosure"),
    (r"GPL-3\.0-or-later", "license"),
    (r"There is no package yet", "source-only quick start"),
    (r"no developer fee", "no-fee policy"),
    (r"never a private key|never asks for a private key", "no private key statement"),
    (r"(?i)none of the values is a measurement", "illustrative console provenance"),
    (r"https://github\.com/TheSummerTriangle/tst-swap-miner", "companion miner link"),
    (r"docs/assets/showcase/banner\.svg", "banner asset"),
    (r"docs/assets/showcase/architecture\.svg", "architecture asset"),
    (r"docs/assets/showcase/console\.png", "console asset"),
    (r"docs/assets/showcase/console-panels\.png", "console panels asset"),
    (r"docs/PERFORMANCE\.md", "performance link"),
    (r"docs/CONSOLE\.md", "console link"),
    (r"docs/ARCHITECTURE\.md", "architecture link"),
    (r"docs/SERVER-CONFIGURATION\.md", "configuration link"),
    (r"docs/RELEASE-GATES\.md", "release gates link"),
    (r"docs/LICENSE-AUDIT\.md", "license audit link"),
]
for pat, what in required:
    if not re.search(pat, readme):
        fails.append(f"README missing {what}")
# Performance figures must match the retained MP-007 qualification wording.
perf = (ROOT / "docs/PERFORMANCE.md").read_text(encoding="utf-8")
readme_ascii = readme.replace("–", "-")
for shown in (
    "0.004-0.007%",
    "0.177-0.413%",
    "7,696 KiB",
    "0.507-0.607 ms",
    "30.4-31.4",
    "37.8-44.5",
    "2.996-3.467 ms",
    "2.694 ms",
):
    if shown not in readme_ascii:
        fails.append(f"performance figure {shown} missing from README")
    if shown not in perf:
        fails.append(f"performance figure {shown} not found in PERFORMANCE.md")
notes.append("claim-discipline rules applied; README figures matched to retained qualification")

# 5. no roadmap or agent guidance in front-door navigation
for f in (ROOT / "README.md", ROOT / "docs/README.md"):
    t = f.read_text(encoding="utf-8")
    for bad in ("ROADMAP.md", "AGENTS.md"):
        if bad in t:
            fails.append(f"{f.relative_to(ROOT)} links {bad}")
notes.append("no roadmap or agent guidance in README or the docs index")

print("\n".join("ok   " + n for n in notes))
if fails:
    print("\n".join("FAIL " + x for x in fails))
    sys.exit(1)
print("PASS")
