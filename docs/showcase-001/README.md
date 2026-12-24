<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Presentation notes

How the front-door README and its artwork are made and checked. Product
presentation only. Not user documentation.

| Item | Where |
|---|---|
| Front door | [README.md](../../README.md) |
| Documentation index | [docs/README.md](../README.md) |
| Brand, diagram and console assets | [docs/assets/showcase/](../assets/showcase/) |
| Asset provenance | [docs/assets/showcase/README.md](../assets/showcase/README.md) |
| Checks | `python3 -I docs/showcase-001/check_showcase.py` |
| Regenerate brand assets | `python3 -I docs/showcase-001/make_assets.py` |
| Regenerate diagrams | `python3 -I docs/showcase-001/make_diagrams.py` |
| Regenerate console images | `python3 -I docs/showcase-001/make_console_images.py` |
| Render README previews | `python3 -I docs/showcase-001/render_preview.py README.md docs/showcase-001/previews after` |

## Principles

- The README is a short front door. Method, limits and reference material live
  in linked guides, and the Early Access qualification is stated once.
- It is written to sit beside the TST Swap Miner README: same banner lockup,
  Catppuccin Mocha palette, section rhythm and tone, with its own content.
- Every figure shown comes from the retained comparison table in
  [PERFORMANCE.md](../PERFORMANCE.md). `comparison.svg` draws bars from zero on a
  linear scale per row, so the CPU trade-off is drawn as the longer bar.
- Console images are rendered from the retained synthetic MOCK previews under
  `docs/previews/mp-ui-011r2/`. They are labeled as illustrative and are not
  measurements.
- Diagrams are drawn on narrow canvases so their text stays legible when a phone
  scales them to the column width.

## Previews

`previews/` holds full-page local renders in desktop and mobile, light and dark.
They approximate GitHub's renderer and are a design aid, not proof of how
GitHub displays the page.

- [Desktop, dark](previews/after-desktop-dark.png)
- [Desktop, light](previews/after-desktop-light.png)
- [Mobile, dark](previews/after-mobile-dark.png)
- [Mobile, light](previews/after-mobile-light.png)

## What the checks cover

`check_showcase.py` reads local files only: no network, build, benchmark, GPU or
daemon.

- Local links and anchors across the README, docs index, top-level docs and these notes.
- Every top-level `docs/*.md` page is reachable from the docs index.
- Assets are present, well-formed, within size limits and have README alt text.
- The banner and wordmark SVGs contain no live text.
- README discipline: no superiority wording, personal paths, emoji or decorative shields, and
  no internal mission identifiers.
- README performance figures match the retained comparison table.
- Required content is present: one Early Access notice, the network-safety
  warning, license, the companion miner link and the download links.

Not checked by `check_showcase.py`: external URLs, GitHub's own renderer, or
anything that needs a build, daemon, GPU, miner or mainnet.

`tools/check_public_links.py` extends the local checks to every Markdown file
and validates release tags and assets. Run it with `--online` and a GitHub token
before publishing a release; CI runs both scripts in the `docs-links` job.
