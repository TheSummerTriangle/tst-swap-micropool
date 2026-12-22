<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Security policy

## Reporting a vulnerability

Do not open a public issue for security problems. Report them privately with
GitHub's private vulnerability reporting: open the [Security tab](https://github.com/TheSummerTriangle/tst-swap-micropool/security)
and choose **Report a vulnerability**. You need a GitHub account, and only the maintainers can see your report.

Include the affected version or commit, platform, configuration mode,
reproduction steps and a minimal sanitised proof of concept. Never include
private keys, seed words, wallet secrets or unredacted node logs.

This is a best-effort volunteer project; there is no bug bounty or response SLA.

## Scope and safety

TST Swap MicroPool is an unsigned 0.1.0-early-access Early Access preview. Reports are most
useful for consensus verification, share acceptance, block construction and
submission, the daemon bridge, persistence and crash recovery, the console and
setup wizard, and release packaging.

The mining protocol is plain TCP without TLS or authentication. Never expose
the listener to the internet; mainnet mode is an explicit opt-in for a personal
self-hosted solo pool. The pool needs only a public receiving address, never a
private key.
