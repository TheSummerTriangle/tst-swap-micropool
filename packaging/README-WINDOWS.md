TST Swap MicroPool 0.1.0-early-access (Revision 6) - Windows x64
COMMUNITY BETA - v0.1.0-early-access-r6

Self-hosted solo mining for Swap (XWP). Native, lightweight, headless pool with
an optional Catppuccin Mocha terminal console, setup wizard and read-only
telemetry monitor. No account, cloud service, developer fee or private-key
custody.

Native Windows package status:
  0.1.0-early-access package built natively with MSVC/x64 and exercised by a
  short native package smoke test (launchers, setup wizard, loopback mock
  server, read-only console render, clean shutdown). The Winsock/WSAPoll server
  transport and interactive Mocha console terminal path are implemented for
  Windows. Revision 6 adds automatic network suspension and resume, ledger
  archival and reconciliation fixes and database schema 6. This is an unsigned
  Early Access package, not production-ready; the full Windows qualification and
  the endurance and production gates remain open. See docs/DISTRIBUTION.md and
  docs/RELEASE-GATES.md.

  Upgrading from Revision 5 is one-way: the database moves from schema 5 to 6
  and Revision 5 cannot open it. Stop the pool and back up the database first.
  See docs/MAINNET-DEPLOYMENT.md (roll back).

Windows commands:

  Expand-Archive .\tst-swap-micropool-win64.zip -DestinationPath tst-swap-micropool
  cd tst-swap-micropool
  .\tst-swap-micropool.cmd setup --config micropool-config.json
  .\tst-swap-micropool.cmd launch --config micropool-config.json

Downloads (release page):
  https://github.com/TheSummerTriangle/tst-swap-micropool/releases
  Release tag: v0.1.0-early-access-r6
  Windows: tst-swap-micropool-win64.zip
  Linux:   tst-swap-micropool-linux-x86_64.tar.zst
  Source:  tst-swap-micropool-corresponding-source.tar.zst
  Top-level SHA256SUMS, corresponding-source.manifest.json and build-receipt.json
  are published alongside the packages; both platform packages correspond to the
  same verified source revision.

Launchers and binaries:
  tst-swap-micropool.cmd          unified launcher (launch/setup/monitor/server/help/version)
  tst-swap-micropool-launch.ps1   unified launch helper used by the .cmd launcher
  tst-swap-micropool-setup.cmd    configuration wizard wrapper
  tst-swap-micropool-server.cmd   headless server wrapper
  tst-swap-micropool-console.cmd  Mocha console/monitor wrapper
  mp-micropool-server.exe         headless server executable
  mp-micropool-console.exe        console, monitor and setup wizard executable

`launch` starts the server as an owned child and presents the native Mocha
console in the same terminal. Raw server output is appended to the diagnostic
log; closing that terminal stops the owned server gracefully. The standalone
`server` and read-only `monitor` commands remain available. The setup wizard
supports mock/test, live-isolated testnet/fakechain and
explicit mainnet opt-in. It writes schema-v1 JSON only, starts nothing and
never asks for a private key or seed. Mainnet mode requires your own official
Swap node, fully synchronized on this computer (about 49 GB of SSD space for
its blockchain and growing; see
https://github.com/TheSummerTriangle/tst-swap-micropool/blob/main/docs/NODE-SETUP.md),
durable persistence, a persistent listening port (loopback default) and an
explicit `--live-submit-blocks` opt-in for submission.
See docs\MAINNET-DEPLOYMENT.md before any cutover.

Package contents:
  Server and Mocha console executables, setup wizard, Windows launchers,
  retained mock fixtures under fixtures\, operator documentation under docs\,
  project and third-party licenses, manifest.json and SHA256SUMS.

Verify:
  Get-FileHash .\tst-swap-micropool-win64.zip -Algorithm SHA256
  # Extract, then from inside the extracted folder:
  Get-FileHash .\mp-micropool-server.exe -Algorithm SHA256
  .\tst-swap-micropool.cmd --help
  .\tst-swap-micropool.cmd --version
  .\tst-swap-micropool-server.cmd --help
  .\tst-swap-micropool-console.cmd --help

Corresponding source:
  Source, build configuration, vendored dependencies, tests, packaging recipes
  and operator documentation are published alongside the package as
  tst-swap-micropool-corresponding-source.tar.zst (with its own MANIFEST.json
  and SHA256SUMS).

Qualification limitations:
  This is an unsigned 0.1.0-early-access package, not production-ready or an
  endurance qualification. Full MP-007B W-1..W-3 Windows qualification,
  seven-day endurance, restart/reorg/failure drills and physical power-loss
  qualification remain open/not run.

License: GPL-3.0-or-later. Third-party notices are included.
