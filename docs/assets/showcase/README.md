<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Showcase assets

Original artwork for the README and repository presentation, generated from
code by [`make_assets.py`](../../showcase-001/make_assets.py),
[`make_diagrams.py`](../../showcase-001/make_diagrams.py) and
[`make_console_images.py`](../../showcase-001/make_console_images.py).

| File | Use |
|---|---|
| `banner.svg` | README banner: TST mark and product name. Text converted to outlines, so it needs no fonts. |
| `mark.svg` | Square mark: the TST lettering on a Blue tile. Reads at 16 px. |
| `wordmark-micropool.svg` | TST Swap MicroPool lockup. |
| `wordmark-miner.svg` | TST Swap Miner lockup, same grid and proportions. A copy of the file in the miner repository, used for the companion link in the README. |
| `social-preview.png` | 1280 × 640 repository social preview, for upload under Settings → General. |
| `console.png` | Final packaged MOCK console: startup identity, overview and block lifecycle event from synthetic fixture data. Not a measurement. |
| `console-panels.png` | Final packaged MOCK shares and network panels from the same preview source. Not a measurement. Not used in the README. |
| `architecture.svg` | Miner, MicroPool and your own Swap node, drawn in portrait so it stays legible on a phone. |
| `comparison.svg` | Original MicroPool against TST Swap MicroPool: share round-trip time, memory and CPU. Values copied from the retained comparison table in `docs/PERFORMANCE.md`. |

Palette: [Catppuccin Mocha](https://github.com/catppuccin/catppuccin) (MIT),
with Blue `#89b4fa` as the accent. Typefaces: Inter and Inter Display (SIL Open
Font License 1.1) for the wordmark outlines (the diagrams use live Inter text with a system sans-serif fallback); JetBrains Mono (SIL Open Font
License 1.1) for the console image.

The TST lettering is drawn on a 5 × 5 grid with one-cell strokes, flat, with no
imagery. The same mark and text branding are used by TST Swap Miner and the
MicroPool console startup display. The artwork is original and copies no other
project's branding.

The console images are renderings of the ANSI preview files under
`docs/previews/mp-ui-011r2/`, captured from the packaged MP-UI-011R2 console
using `tests/fixtures/mp009-snapshot.json` (synthetic MOCK/test data with a
synthetic candidate transition). No pool, daemon, miner, wallet or GPU was
involved in producing the images, and their numbers are not measurements.
