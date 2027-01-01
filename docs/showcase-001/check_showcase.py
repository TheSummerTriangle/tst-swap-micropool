#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
"""Documentation and presentation checks for the front-door README.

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
    "comparison.svg": 120_000,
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
# The front door speaks to users: no internal mission or gate identifiers.
for m in re.finditer(r"\b(MP|W|AUD|RC)-\d+[A-Z0-9-]*|(?i:\bmission\b)", strip_code(readme)):
    fails.append(f"README.md: internal identifier: {m.group(0)!r}")
if len(re.findall(r"\[!(?:IMPORTANT|WARNING|NOTE|CAUTION)\]", readme)) != 1:
    fails.append("README must carry exactly one status notice")
RELEASE = "https://github.com/TheSummerTriangle/tst-swap-micropool/releases"
tag_match = re.search(re.escape(RELEASE) + r"/tag/(v[0-9A-Za-z._-]+)", readme)
TAG = tag_match.group(1) if tag_match else "__missing__"
if not tag_match:
    fails.append("README missing current release page link")
version_match = re.search(
    r'version\s*=\s*"([^"]+)"',
    (ROOT / "include/tst/micropool/version.hpp").read_text(encoding="utf-8"),
)
VERSION = version_match.group(1) if version_match else "__missing__"
if not version_match:
    fails.append("version.hpp missing version string")
required = [
    (r"(?i)not yet production-ready", "development status"),
    (r"(?i)never expose its port to the internet", "network safety warning"),
    (r"(?i)mainnet mode is an explicit opt-in", "mainnet disclosure"),
    (r"GPL-3\.0-or-later", "license"),
    (r"(?i)zero developer fee", "no-fee policy"),
    (r"never a private key or seed", "no private key statement"),
    (r"(?i)none of the values is a measurement", "illustrative console provenance"),
    (r"https://github\.com/TheSummerTriangle/tst-swap-miner\)", "companion miner link"),
    (re.escape(f"{RELEASE}/download/{TAG}/tst-swap-micropool-linux-x86_64.tar.zst"), "Linux download"),
    (re.escape(f"{RELEASE}/download/{TAG}/tst-swap-micropool-win64.zip"), "Windows download"),
    (re.escape(f"{RELEASE}/download/{TAG}/SHA256SUMS"), "checksum link"),
    (re.escape(f"{RELEASE}/download/{TAG}/tst-swap-micropool-provenance.zip"), "provenance ZIP link"),
    (re.escape(f"{RELEASE}/download/{TAG}/tst-swap-micropool-corresponding-source.tar.zst"), "corresponding source link"),
    (re.escape(f"{RELEASE}/tag/{TAG}"), "release page link"),
    (re.escape(VERSION), "Early Access version"),
    (r"docs/assets/showcase/banner\.svg", "banner asset"),
    (r"docs/assets/showcase/architecture\.svg", "architecture asset"),
    (r"docs/assets/showcase/comparison\.svg", "comparison asset"),
    (r"docs/assets/showcase/console\.png", "console asset"),
    (r"docs/PERFORMANCE\.md", "performance link"),
    (r"docs/CONSOLE\.md", "console link"),
    (r"docs/ARCHITECTURE\.md", "architecture link"),
    (r"docs/SERVER-CONFIGURATION\.md", "configuration link"),
    (r"docs/MAINNET-DEPLOYMENT\.md", "mainnet deployment link"),
    (r"docs/NODE-SETUP\.md", "Swap node setup link"),
    (r"(?i)needs your own swap node", "Swap node requirement"),
    (r"docs/TROUBLESHOOTING\.md", "troubleshooting link"),
    (r"docs/RELEASE-GATES\.md", "release gates link"),
    (r"docs/LICENSE-AUDIT\.md", "license audit link"),
]
if "Windows x64:** Revision 6 is pending" in readme:  # no Windows asset published for this revision yet
    required = [r for r in required if r[1] != "Windows download"]
for pat, what in required:
    if not re.search(pat, readme):
        fails.append(f"README missing {what}")

# Performance figures: every number shown must come from the retained
# comparison table in docs/PERFORMANCE.md, and the ratios must follow from it.
perf = (ROOT / "docs/PERFORMANCE.md").read_text(encoding="utf-8")
row = {}
for key, label in (
    ("rtt", "Miner share RTT mean"),
    ("mem", "Pool resident memory mean"),
    ("cpu", "Pool CPU mean"),
    ("acc", "Shares accepted in window"),
    ("rate", "Miner rolling graphrate mean"),
):
    m = re.search(r"^\|\s*" + re.escape(label) + r"[^|]*\|([^|]*)\|([^|]*)\|", perf, re.M)
    if m:
        row[key] = (m.group(1).strip(), m.group(2).strip())
    else:
        fails.append(f"PERFORMANCE.md comparison row not found: {label}")
if len(row) == 5:
    num = lambda t: float(re.search(r"[\d,]+\.?\d*", t).group(0).replace(",", ""))
    ratios = {
        "rtt": num(row["rtt"][0]) / num(row["rtt"][1]),
        "mem": num(row["mem"][0]) / num(row["mem"][1]),
        "cpu": num(row["cpu"][1]) / num(row["cpu"][0]),
    }
    notes.append(
        "ratios from PERFORMANCE.md: latency %.1fx lower, memory %.1fx lower, CPU %.2fx higher"
        % (ratios["rtt"], ratios["mem"], ratios["cpu"])
    )
    svg = (assets / "comparison.svg").read_text(encoding="utf-8")
    shown = {
        "30\u00d7 lower": round(ratios["rtt"]) == 30,
        "17.9\u00d7 lower": f"{ratios['mem']:.1f}" == "17.9",
        "2.7\u00d7 higher": f"{ratios['cpu']:.1f}" == "2.7",
    }
    for text, ok in shown.items():
        if not ok:
            fails.append(f"ratio {text!r} does not follow from PERFORMANCE.md")
        if text not in svg:
            fails.append(f"comparison.svg is missing {text!r}")
    for text in ("about 18\u00d7", "about 30\u00d7", "about 2.7\u00d7"):
        if text not in readme:
            fails.append(f"README is missing {text!r}")
    # README table cells, matched to the retained table (memory is shown rounded to kB).
    perf_ascii = perf.replace("\u2212", "-")
    for table_cell in (
        "13.397 ms (21 ms)", "0.441 ms (1.0 ms)",
        "153,523 kB (159,852 kB)", "8,554 kB (8,712 kB)",
        "6.296%", "16.745%", "128 of 128", "136 of 136",
        "13.745 g/s", "13.671 g/s (\u22120.54%)",
    ):
        if table_cell not in readme:
            fails.append(f"performance figure {table_cell!r} missing from README")
    for source in ("13.397 ms", "0.441 ms", "153,522.9 kB", "8,553.7 kB", "159,852", "8,712",
                   "6.296%", "16.745%", "128 / 128", "136 / 136", "13.745 g/s", "13.671 g/s", "-0.54%"):
        if source not in perf_ascii:
            fails.append(f"performance figure {source!r} not found in PERFORMANCE.md")
notes.append("claim-discipline rules applied; README and chart figures matched to the retained comparison")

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
