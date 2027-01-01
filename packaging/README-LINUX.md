TST Swap MicroPool 0.1.0-early-access (Revision 6) - Linux x86_64
COMMUNITY BETA - v0.1.0-early-access-r6

Self-hosted solo mining for Swap (XWP). Native, lightweight, headless pool with
an optional Catppuccin Mocha terminal console, setup wizard and read-only
telemetry monitor. No account, cloud service, developer fee or private-key
custody.

This is an unsigned 0.1.0-early-access package built from the verified release
source revision. Revision 6 adds automatic network suspension and resume, ledger
archival and reconciliation fixes and database schema 6. It is not
production-ready: full Windows qualification, seven-day endurance,
restart/reorg/failure drills and physical power-loss qualification remain open.
See docs/RELEASE-GATES.md.

Upgrading from Revision 5 is one-way: the database moves from schema 5 to 6 and
Revision 5 cannot open it. Stop the pool and back up the database first. See
docs/MAINNET-DEPLOYMENT.md (roll back).

Quick start:
  mkdir tst-swap-micropool
  tar --zstd -xf tst-swap-micropool-linux-x86_64.tar.zst -C tst-swap-micropool
  cd tst-swap-micropool
  sha256sum -c SHA256SUMS
  ./tst-swap-micropool setup --config micropool-config.json
  ./tst-swap-micropool launch --config micropool-config.json

The setup wizard supports mock/test, live-isolated testnet/fakechain and
explicit mainnet opt-in. It writes schema-v1 JSON only, never starts a server
or listener, never asks for a private key or seed, and redacts the public wallet
address on its review screen. Mainnet mode requires your own official Swap node,
fully synchronized on this computer (about 49 GB of SSD space for its blockchain
and growing; see
https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/NODE-SETUP.md),
durable SQLite persistence, a persistent listening port (loopback default) and
an explicit `--live-submit-blocks` opt-in for block submission.
See docs/MAINNET-DEPLOYMENT.md before any cutover.

Downloads (release page):
  https://github.com/TheSummerTriangle/tst-swap-micropool/releases
  Release tag: v0.1.0-early-access-r6
  Linux:  tst-swap-micropool-linux-x86_64.tar.zst
  Windows: tst-swap-micropool-win64.zip
  Source: tst-swap-micropool-corresponding-source.tar.zst
  Top-level SHA256SUMS, corresponding-source.manifest.json and build-receipt.json
  are published alongside the packages; both platform packages correspond to the
  same verified source revision.

Launchers and binaries:
  ./tst-swap-micropool            unified launcher (launch/setup/monitor/server/help/version)
  ./tst-swap-micropool-setup      configuration wizard wrapper
  ./tst-swap-micropool-server     headless server wrapper
  ./tst-swap-micropool-console    Mocha console/monitor wrapper
  ./mp-micropool-server           headless server executable
  ./mp-micropool-console          console, monitor and setup wizard executable

`launch` starts the server as an owned child and presents the native Mocha
console in the same terminal. Raw server output is appended to the diagnostic
log; closing that terminal stops the owned server gracefully. The standalone
`server` and read-only `monitor` commands remain available. Console keys:
H overview, S shares/workers, B blocks, N daemon/network, P persistence, ? help;
A/J/V/C preferences; Q closes only the standalone monitor, where quitting never
stops the pool. Interactive keyboard mode requires a TTY; non-interactive output
is read-only and supports `--once`, `--panel` and JSON.

Mock quick smoke (no daemon, miner or wallet):
  ./tst-swap-micropool server --mock-mode --bind 127.0.0.1 --port 0 \
    --fixture-dir fixtures --fixture-height 16276122 \
    --telemetry-snapshot micropool-telemetry.json
  # In another terminal:
  ./tst-swap-micropool monitor --snapshot micropool-telemetry.json --once

Package contents:
  Server and Mocha console executables, setup wizard, Linux launchers,
  retained mock fixtures under fixtures/, operator documentation under docs/,
  project and third-party licenses, manifest.json and SHA256SUMS.

Documentation:
  docs/NODE-SETUP.md            official Swap node setup for mainnet
  docs/INSTALLATION.md          download, verify, extract, update and remove
  docs/QUICK-START.md           from package to mock or mainnet operation
  docs/CONSOLE.md               Mocha panels, keys, preferences and wizard
  docs/MAINNET-DEPLOYMENT.md    explicit mainnet opt-in, listener and rollback
  docs/SERVER-CONFIGURATION.md  every flag, default and validation rule
  docs/DISTRIBUTION.md          package contract and release boundaries
  docs/RELEASE-NOTES-0.1.0.md   release highlights and measured comparison
  docs/PERFORMANCE.md           measured comparison and performance method
  docs/TST-UI-001-MOCHA-DESIGN.md shared console design contract
  docs/TROUBLESHOOTING.md       common problems and what to try
  docs/RELEASE-GATES.md         open qualification gates
  docs/QUALIFICATION-HISTORY.md dated qualification and gate record
  docs/LICENSE-AUDIT.md         third-party provenance and licenses

Runtime:
  Linux x86_64. CPU-only verification; no GPU, CUDA toolkit, Electron,
  external database, account or cloud service is required. The package records
  the built binary glibc symbol floor in manifest.json. A local Swap daemon is
  needed only for live-isolated or mainnet mode. The mining protocol is plain
  TCP without TLS or authentication; never expose the listener to the internet.

Verify:
  sha256sum -c SHA256SUMS
  ./tst-swap-micropool --help
  ./tst-swap-micropool --version
  ./tst-swap-micropool-server --help
  ./tst-swap-micropool-console --help

Corresponding source:
  Source, build configuration, vendored dependencies, tests, packaging recipes
  and operator documentation are published alongside the package as
  tst-swap-micropool-corresponding-source.tar.zst (with its own MANIFEST.json
  and SHA256SUMS).

Qualification limitations:
  This is an unsigned 0.1.0-early-access package, not a production/endurance
  qualification. Full MP-007B W-1..W-3 Windows qualification, seven-day
  endurance, restart/reorg/failure drills and physical power-loss qualification
  remain open/not run. Linux x86_64 package smoke tests do not replace those
  gates.

License: GPL-3.0-or-later. Third-party notices are included.
