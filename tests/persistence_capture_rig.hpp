// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
//
// MP-006-R3 deterministic persistence capture rig for controller tests. It
// implements BlockPersistenceHooks without SQLite: every submitted command is
// captured; the test decides when (and with which classified status) each
// completion runs, and can simulate queue backpressure and capacity limits.
#pragma once

#include "tst/micropool/block_submission.hpp"
#include "tst/micropool/persistence.hpp"

#include <cstddef>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace mp_persistence_rig {

using namespace tst::micropool;

class CapturedPersistence {
public:
    struct Entry {
        PersistenceCommand command;
        bool completed = false;
    };

    CapturedPersistence() {
        capacity.available = true;
        capacity.healthy = true;
        capacity.critical_slots = 16;
        capacity.normal_slots = 16;
        capacity.candidates_remaining = 1000;
        capacity.templates_remaining = 1000;
        capacity.evidence_remaining = 1000;
        capacity.evidence_per_candidate_limit = 64;
    }
    CapturedPersistence(const CapturedPersistence&) = delete;
    CapturedPersistence& operator=(const CapturedPersistence&) = delete;

    // When false, submit() refuses (explicit backpressure): nothing captured.
    bool accept = true;
    bool healthy = true;
    std::size_t refused = 0;
    PersistenceCapacity capacity;
    std::vector<Entry> entries;

    BlockPersistenceHooks hooks() {
        BlockPersistenceHooks h;
        h.submit = [this](PersistenceCommand&& command) {
            if (!accept || !healthy) {
                ++refused;
                return false;
            }
            entries.push_back(Entry{std::move(command), false});
            return true;
        };
        h.capacity = [this] {
            PersistenceCapacity c = capacity;
            c.healthy = healthy;
            return c;
        };
        h.healthy = [this] { return healthy; };
        return h;
    }

    std::size_t count(PersistenceCommandType type) const {
        std::size_t n = 0;
        for (const auto& e : entries)
            if (e.command.type == type) ++n;
        return n;
    }
    std::size_t pending(PersistenceCommandType type) const {
        std::size_t n = 0;
        for (const auto& e : entries)
            if (e.command.type == type && !e.completed) ++n;
        return n;
    }
    std::size_t pending_total() const {
        std::size_t n = 0;
        for (const auto& e : entries)
            if (!e.completed) ++n;
        return n;
    }
    const PersistenceCommand* last(PersistenceCommandType type) const {
        for (auto it = entries.rbegin(); it != entries.rend(); ++it)
            if (it->command.type == type) return &it->command;
        return nullptr;
    }

    // Complete the oldest uncompleted command of `type`. Returns false if
    // none is pending. The completion may submit further commands.
    bool complete(PersistenceCommandType type,
                  PersistenceWriteStatus status = PersistenceWriteStatus::committed,
                  std::string error = {}) {
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].command.type != type || entries[i].completed) continue;
            entries[i].completed = true;
            PersistenceCompletion completion = entries[i].command.result_completion;
            if (completion) completion(PersistenceWriteResult{status, std::move(error)});
            return true;
        }
        return false;
    }

    // Re-invoke the completion of the most recent command of `type` (stale /
    // duplicate completion injection).
    bool replay_last(PersistenceCommandType type,
                     PersistenceWriteStatus status = PersistenceWriteStatus::committed) {
        for (std::size_t i = entries.size(); i-- > 0;) {
            if (entries[i].command.type != type) continue;
            PersistenceCompletion completion = entries[i].command.result_completion;
            if (completion) completion(PersistenceWriteResult{status, {}});
            return true;
        }
        return false;
    }

    // Commit every pending command in submission order (including commands
    // submitted by completions) until none remain.
    std::size_t commit_all() {
        std::size_t n = 0;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].completed) continue;
            entries[i].completed = true;
            PersistenceCompletion completion = entries[i].command.result_completion;
            if (completion) completion(PersistenceWriteResult{PersistenceWriteStatus::committed, {}});
            ++n;
        }
        return n;
    }
};

} // namespace mp_persistence_rig
