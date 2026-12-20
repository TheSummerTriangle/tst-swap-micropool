<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# MP-SHOWCASE-001 — The Glass: review notes

Working notes for the operator reviewing this draft pull request. Product
presentation and documentation only. Not user documentation.

| Item | Where |
|---|---|
| New front door | [README.md](../../README.md) |
| Documentation index | [docs/README.md](../README.md) |
| Brand and console assets | [docs/assets/showcase/](../assets/showcase/) |
| Asset provenance | [docs/assets/showcase/README.md](../assets/showcase/README.md) |
| README previews | [previews/](previews/) |
| Checks | `python3 -I docs/showcase-001/check_showcase.py` |
| Regenerate brand assets | `python3 -I docs/showcase-001/make_assets.py` |
| Regenerate console images | `python3 -I docs/showcase-001/make_console_images.py` |
| Regenerate README previews | `python3 -I docs/showcase-001/render_preview.py README.md docs/showcase-001/previews after` |

## Basis

Branch `docs/mp-showcase-001`, created from integrated `main` at
`ed90ed6221f744ad18affb84f0de6bfe89184b58` (PR #33, a true merge commit of
`4ee5d95` and `559e3cfb` after the PR `linux-release` CI check passed; the
integrated `main` `linux-release` CI run also passed at `ed90ed6`). This
change is documentation and artwork only: no runtime source, build, benchmark,
mining session, daemon connection or mainnet action was performed.

## Before and after

The previous README was a long milestone-by-milestone status wall covering
MP-001 through MP-005 and did not describe the refined MP-009 console. The new
README is a short product front door in the TST Swap Miner house style:

- TST banner, one product statement, status, architecture diagram, console
  screenshots, features, quick start, configuration, verified performance,
  system requirements, companion miner, documentation, support and license.
- Honest development status at the top: no release or package, no mainnet,
  loopback-only ephemeral listener and isolated testnet/fakechain live paths.
- Prominent link to the companion product, TST Swap Miner, including its
  current MicroPool guide for real mainnet mining today.
- A new [docs/README.md](../README.md) index covers every existing guide and
  reference document, with evidence and contributor notes kept below user
  guides.

Full-page local previews (GitHub's renderer is approximated):

- [Desktop, dark](previews/after-desktop-dark.png)
- [Desktop, light](previews/after-desktop-light.png)
- [Mobile, dark](previews/after-mobile-dark.png)
- [Mobile, light](previews/after-mobile-light.png)

## What changed

- **README.md**: rewritten.
- **Brand assets** (`docs/assets/showcase/`): `banner.svg`, `mark.svg`,
  `wordmark-micropool.svg`, `social-preview.png` and `architecture.svg`.
  Original artwork using the approved TST 5 × 5 grid mark, Catppuccin Mocha
  palette and Inter Display / Inter outlines. The banner and wordmark need no
  fonts.
- **Console images** (`docs/assets/showcase/`): `console.png` and
  `console-panels.png`, rendered from the retained MP-009R1 ANSI previews
  under `docs/previews/mp009/`. Those previews were generated from synthetic
  MOCK/test fixture data by the console renderer; the images are labeled as
  illustrative and are not measurements.
- **Documentation index** (`docs/README.md`): new, covering every top-level
  `docs/*.md` page.
- **Working notes and tools** (`docs/showcase-001/`): this record, the asset
  and console-image generators, an approximate GitHub README renderer, the
  local check script and the preview images.
- **Not changed**: runtime source, CMake, tests, protocol, configuration,
  receipts, existing guides or repository settings. No release, tag, package
  or visibility change was made.

## Open owner decisions

1. **Console images.** They come from the retained synthetic MOCK preview
   output, not a new build or a live session. Replacing them with a capture
   from a real run is a later option; if the preview fixture changes, rerun
   `make_console_images.py` and the README previews.
2. **Release and download presentation.** There are no packages yet, so the
   README sends readers to the source build and clearly says so. Update the
   status and quick start when the first release is cut.
3. **Social preview.** `social-preview.png` is ready (1280 × 640) for the
   repository's Settings → General → Social preview; it was not uploaded.
4. **Mainnet status.** The status and architecture text match the current
   guards: mainnet and stagenet are rejected, the listener is loopback
   ephemeral, and live submission is opt-in only for isolated
   testnet/fakechain. Update them only after the corresponding gates change.

## What was checked

`python3 -I docs/showcase-001/check_showcase.py` passes:

- local links and anchors across the README, docs index, top-level docs and
  these notes;
- every top-level `docs/*.md` page is reachable from the docs index;
- all showcase assets are present, well-formed, within size limits and have
  README alt text;
- the banner and wordmark SVGs contain no live text;
- README claim discipline: no direct release-asset links, no superiority
  wording, no private paths, no emoji or decorative shield imagery;
- README performance figures match the retained MP-007 final qualification
  wording in `docs/PERFORMANCE.md`;
- the companion miner is linked prominently and the mainnet and pre-release
  disclaimers are present.

Not checked: external URLs (no network use), GitHub's own renderer (previews
approximate it), any build or test run, and anything requiring a daemon, GPU,
miner or mainnet.
