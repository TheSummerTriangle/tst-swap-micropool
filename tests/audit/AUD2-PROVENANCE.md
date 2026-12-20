<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Adopted MP-006-AUDIT-002 regressions

The two scripts in this directory are adopted from the independent closure
audit PR #14 (`b710b07`, `audit/mp-006-claude-002`,
`docs/receipts/mp-006-audit-002/regressions/`). PR #14 is unmodified.

| File | Upstream SHA-256 | Adopted SHA-256 | Adaptations |
|---|---|---|---|
| `aud2_r2_migration_nonce_reuse.py` | `fda35aa8f2d813f1b54bbca629d1f2d89c010e63db6bc6f22f866e4b1090d6a6` | `e960780cb254d4ba37776c724bb43e69ced49c71ec0df4af576cd775dcca5cba` | R4 requires explicit legacy provenance; the supported-upgrade lifetimes pass `--persistence-acknowledge-legacy-migration` with the correct floor (control 0, R2 epoch-3 probe 4). Adds a refusal check: the same R2 database opened without provenance must exit non-zero before `nonce_reservation`/`listening`. Invariant checks and exit codes are otherwise unchanged. |
| `aud2_durable_candidate_lifetime_bound.py` | `b3542fa6d022ad10cbe59c3792e90ec78bb75d7fba27f8f58bcc90298971e1a6` | `e01108b71de6cab75d4b412581556c4b4e94ad3a675729cf0f77ed39de3dbf59` | Only the Python import path argument is adapted to the repository's CTest convention (`<repo/tests>` and `<repo/tests/audit>`). The scenario, limits and exit-code semantics are unchanged. |

The original N-01 script was also run unchanged against R3 `82c50ef` as the
defect-sensitive negative control (exit 1, 3 reused nonce8 / 3 identical
`pre_pow`). See `docs/receipts/mp-006-r4/logs/`.
