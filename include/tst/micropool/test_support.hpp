// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

// Instrumented test build ONLY (MP-006-R3 / AUD-P2-02, AUD-P1-03).
// These seams are compiled exclusively into tst_micropool_instrumented and
// are absent from the distributable library and executable.
#if !defined(MP_TEST_HOOKS)
#error "tst/micropool/test_support.hpp is available only in the instrumented test build"
#endif

#include "tst/micropool/block_evidence.hpp"
#include "tst/micropool/candidate_admission.hpp"
#include "tst/micropool/types.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

struct sqlite3;

namespace tst::micropool {

class Persistence;
class BlockSubmissionController;

namespace test_support {

// Deterministic persistence worker barrier and raw handle access.
struct PersistenceProbe {
    // The worker parks before executing the next dequeued command.
    static void pause_worker(Persistence& persistence);
    static bool wait_worker_parked(Persistence& persistence, std::uint64_t timeout_ms);
    static void resume_worker(Persistence& persistence);
    // Only for tests that have parked the worker or not started it.
    static sqlite3* raw_handle(Persistence& persistence);
    // AUD-P3-03: plant a forged candidate on disk (bypassing only the
    // write-path cryptographic revalidation) so that recovery validation of
    // relationally consistent, cryptographically invalid rows can be tested.
    static void skip_write_revalidation(Persistence& persistence, bool skip);
};

// R3-H: deterministic pool-side partial request write. When armed for a
// request path, http_post_once writes exactly `cap` bytes of the request to
// the real socket (cap < request size), then closes the connection and
// reports a write interruption: transmission_started=true,
// 0 < request_bytes_sent < total, request_fully_sent=false. The receiving
// side observes a genuine N-byte prefix followed by EOF.
//
// Arming: set() in-process, or the environment of the instrumented server
// (MP_TEST_SUBMIT_WRITE_LIMIT_BYTES=<n>, applied to "/mock_submitblock").
// The distribution build contains neither this type nor the check.
struct HttpWriteFault {
    static void set(std::string path, std::size_t cap, bool one_shot = true);
    static void clear();
    // Consumes a one-shot arming when it applies.
    static std::optional<std::size_t> cap_for(std::string_view path);
    static std::uint64_t fired();
};

// R4.1: direct access to the controller's archived-summary/reconciliation
// state so retention pruning can be tested at the owner-loop boundary.
struct ControllerProbe {
    // MP-011A-R1 qualification scaffolding: seed one lifecycle record at a
    // distinct height/hash so retention/reconciliation behavior can be driven
    // through the real controller without mining hundreds of cryptographic
    // blocks. This does not alter production code paths.
    struct SyntheticCandidate {
        std::uint64_t key = 0;
        std::uint64_t height = 0;
        Hash32 canonical_block_hash{};
        Hash32 previous_hash{};
        BlockState state = BlockState::confirmed;
        bool canonical = false;
        std::uint64_t confirmations = 0;
        bool has_intention = true;
        std::size_t serialized_bytes = 512;
        std::uint64_t next_reconcile_ms = 0;
    };

    static void forget_archived(BlockSubmissionController& controller,
                                std::uint64_t sequence);
    static bool reconciliation_targets(const BlockSubmissionController& controller,
                                       std::uint64_t sequence);
    static bool reconciliation_active(const BlockSubmissionController& controller);
    static bool apply_archived_observation(BlockSubmissionController& controller,
                                           std::uint64_t sequence, std::uint64_t now_ms,
                                           std::uint64_t chain_height,
                                           const Hash32& top_hash, bool canonical,
                                           bool orphan_status, std::uint64_t depth,
                                           ReconciliationObservation observation);
    // MP-011A-R4D qualification: apply one coherent fenced
    // canonical-replacement observation to an archived record through the
    // real hysteresis/durable path.
    static bool apply_archived_canonical_replacement(
        BlockSubmissionController& controller, std::uint64_t sequence,
        std::uint64_t now_ms, std::uint64_t chain_height, const Hash32& top_hash,
        const Hash32& candidate_hash, std::uint64_t candidate_height,
        const Hash32& replacement_hash, std::uint64_t replacement_depth);
    static void seed_candidate(BlockSubmissionController& controller,
                               const AdmittedCandidate& base,
                               const SyntheticCandidate& spec,
                               std::uint64_t now_ms);
};

// Forges deliberately invalid AdmittedCandidate objects (starting from a
// genuine one) to prove that the durable write path refuses them. Exists only
// in the instrumented build; production code has no way to build or mutate an
// AdmittedCandidate.
struct CandidateForge {
    struct Mutation {
        std::optional<ProofEdges> proof;
        std::optional<std::uint64_t> nonce8;
        std::optional<std::uint64_t> admission_sequence;
        std::optional<std::uint64_t> height;
        std::optional<Hash32> previous_hash;
        std::optional<std::uint64_t> miner_tx_unlock_time;
        std::optional<UInt128> share_difficulty;
        std::optional<Bytes> serialized_block;
        std::optional<Hash32> canonical_block_hash;
        // Re-admit the original template with this network difficulty and
        // bind the candidate to it (a self-consistent template/target pair).
        std::optional<UInt128> rebind_network_difficulty;
        // Rebuild pre_pow, hashing blob, serialized block and canonical hash
        // from the (mutated) fields so that every byte-level binding is
        // consistent and only the cryptographic proof/target is wrong.
        bool recompute_bytes = false;
    };
    static std::shared_ptr<const AdmittedCandidate> forge(const AdmittedCandidate& base,
                                                          const Mutation& mutation);
};

} // namespace test_support
} // namespace tst::micropool
