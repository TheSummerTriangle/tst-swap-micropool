<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# AGENTS.md — Rules for TST Swap MicroPool contributors and agents

This repository implements **TST Swap MicroPool**. Read this file before touching code or running commands.

## 1. Mission and current phase

TST Swap MicroPool is an independent, native, lightweight personal solo-mining pool for Swap (XWP), designed to pair with TST Swap Miner while remaining compatible with the legacy Swap MicroPool wire contract.

**Current phase:** Early Access maintenance and 1.0 readiness. The repository contains the tested C++20 library, loopback-first TCP server, daemon bridge, consensus verifier, block construction and submission, SQLite persistence, Mocha console, setup wizard, packaging and operator documentation. It is **not production-ready**: open qualification gates are recorded in `docs/RELEASE-GATES.md` and `docs/QUALIFICATION-HISTORY.md`.

## 2. Hard operational prohibitions

- Do not stop, restart, pause, reconfigure or disturb existing production mining infrastructure, the existing MicroPool, the live Swap daemon or the GPU coordinator.
- Do not acquire GPU leases, initiate GPU workloads, provision paid infrastructure or submit mainnet block candidates without explicit supervisor authorization.
- Do not bind to existing production service ports (including 14650 and 14651), the LAN or the internet during development.
- Do not modify `TheSummerTriangle/tst-miner` or other product repositories from this repository's changes.
- Do not publish or commit credentials, tokens, keys, wallet data, private infrastructure details, raw node logs or blockchain state.
- Use offline fixtures and isolated loopback mock services only. Development and tests are CPU-only unless a later milestone explicitly changes this after supervisor approval.
- Do not add developer fees, wallet private-key custody or a payout engine.
- Do not create or modify public releases, tags or release assets without supervisor approval.
- Do not publish private qualification receipts, raw logs, personal paths or private research in public documentation.

## 3. Source of truth and coordination

- Coordination: use an open GitHub issue in this repository.
- Canonical project status and phase boundaries: `ROADMAP.md`, `docs/RELEASE-GATES.md` and `docs/QUALIFICATION-HISTORY.md`.
- Canonical wire contract: `docs/PROTOCOL.md`.
- Canonical licensing/admission record: `docs/LICENSE-AUDIT.md` and `third_party/README.md`.
- Public documentation index: `docs/README.md`; public release links are validated by `tools/check_public_links.py`.
- A claim without a receipt or reproducible command is a lead, not a fact.
- Write `unknown` or mark a gap instead of inventing a number, commit, receipt or qualification result.

## 4. Evidence discipline

Every implementation claim must identify:

- platform, compiler toolchain, build type and exact source commit;
- commands executed and test counts;
- whether the result is an offline unit/integration check, sanitizer run, or a proposed future target;
- provenance for any imported file or fixture;
- any unexecuted test as **NOT RUN** and any unmet prerequisite as **BLOCKED**.

Proposed performance targets are not results. Do not label the project or any increment production-ready without the corresponding qualification campaign and supervisor approval.

## 5. Roles

| Role | Responsibility |
|---|---|
| **Supervisor** (repository owner) | Merges PRs, accepts/rejects candidates, guards scope, security and licensing |
| **Lead implementer** | Maintains architecture, code, tests and receipts within the approved phase |
| **Protocol reviewer** | Checks legacy wire compatibility, exact integers, framing and security boundaries |
| **Provenance reviewer** | Checks upstream revision, per-file licenses, dependency admission and sanitization |
| **Independent qualification reviewer** | Reproduces builds and tests; does not rely on author assertions |

Record agent ID (`<tool>/<instance>`) in PR descriptions and owner fields where applicable.

## 6. Workflow

1. Work against an open GitHub issue in this repository (or open one for a real gap).
2. Use scoped branches: `docs/<topic>`, `protocol/<topic>`, `console/<topic>`, `fix/<topic>`, `ingest/<source>-<YYYY-MM-DD>`.
3. Keep changes scoped. Do not mix unrelated refactors with evidence changes.
4. Every PR cites exact commits, commands and receipt files.
5. Draft PR for review. **No self-merge.** Supervisor approval is required.
6. Never force-push shared branches or rewrite published history.
7. For public documentation changes, run `python3 -I docs/showcase-001/check_showcase.py` and `python3 -I tools/check_public_links.py --online`, and keep release links version-specific.

## 7. Licensing rules

- Project license: **GPL-3.0-or-later**. Agent-written source files carry an `SPDX-License-Identifier: GPL-3.0-or-later` line.
- Permissive dependencies (for example yyjson MIT) are admitted only with exact revision, file hashes and retained license text.
- Do not import original MicroPool JavaScript, generated verifier/WASM, third-party kernels or unknown-license material. The legacy 0BSD metadata lacks a standalone grant and the generated verifier contains third-party notices.
- Do not combine GPL-2.0-only material (for example `cryptonote-swap-pool`) into a GPLv3 distribution.
- Future public builds must not depend on inaccessible private repositories or network fetches during configure/build/test.

## 8. Definition of done

- [ ] Scope stayed inside the current campaign boundary.
- [ ] Tests cover the implemented behavior, including negative controls.
- [ ] Debug, Release, ASan and UBSan builds/tests are recorded as applicable.
- [ ] Provenance and license records updated for every imported file.
- [ ] Receipts store exact commands, toolchain versions, commit identities and results.
- [ ] Secret/sanitization review passed.
- [ ] Public documentation checks pass when public docs change.
- [ ] Draft PR opened; independent supervisor review requested; no self-merge.

## 9. Escalation

Stop and ask the supervisor when authorization is unclear, a license is unresolved, a change would affect live infrastructure, a claim depends on an offline machine or production service, or evidence conflicts with an existing baseline.

Long live TST Research.
