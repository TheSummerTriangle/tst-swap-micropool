// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/candidate_sink.hpp"

#include <algorithm>
#include <utility>

namespace tst::micropool {

std::string_view describe(ParentEligibility eligibility) noexcept {
    switch (eligibility) {
    case ParentEligibility::unknown_parent: return "unknown_parent";
    case ParentEligibility::current_parent_eligible: return "current_parent_eligible";
    case ParentEligibility::same_parent_superseded: return "same_parent_superseded";
    case ParentEligibility::incompatible_parent: return "incompatible_parent";
    }
    return "unknown_parent";
}

MockCandidateSink::MockCandidateSink(std::size_t capacity)
    : capacity_(capacity == 0 ? 1 : capacity) {}

CandidateAdmissionResult MockCandidateSink::admit(const CandidateRecord& candidate) {
    std::lock_guard<std::mutex> lock(mutex_);
    Key key = candidate.block_hash;
    const auto inserted = seen_.insert(key).second;
    if (!inserted) {
        ++duplicates_;
        return {CandidateAdmissionStatus::duplicate, 0};
    }
    if (records_.size() >= capacity_) {
        seen_.erase(key);
        ++capacity_rejections_;
        return {CandidateAdmissionStatus::capacity_exhausted, 0};
    }
    CandidateRecord stored = candidate;
    stored.mock_admitted = true;
    records_.push_back(std::move(stored));
    return {CandidateAdmissionStatus::admitted,
            static_cast<std::uint64_t>(records_.size())};
}

std::size_t MockCandidateSink::admitted_count() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return records_.size();
}

std::size_t MockCandidateSink::capacity() const noexcept { return capacity_; }

std::vector<CandidateRecord> MockCandidateSink::records() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return records_;
}

std::size_t MockCandidateSink::duplicate_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return duplicates_;
}

std::size_t MockCandidateSink::capacity_rejection_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return capacity_rejections_;
}

std::vector<std::shared_ptr<const TemplateSnapshot>>
MockCandidateSink::retained_template_refs() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::shared_ptr<const TemplateSnapshot>> out;
    std::set<const TemplateSnapshot*> seen;
    for (const auto& record : records_) {
        if (record.original_template && seen.insert(record.original_template.get()).second)
            out.push_back(record.original_template);
    }
    return out;
}

void MockCandidateSink::reclassify_after_authority_change(
    bool tip_known, const Hash32* top_hash, std::uint64_t tip_height) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& record : records_) {
        if (!tip_known || top_hash == nullptr) {
            record.parent_eligibility = ParentEligibility::unknown_parent;
        } else if (record.height == tip_height && record.previous_hash == *top_hash) {
            record.parent_eligibility = ParentEligibility::same_parent_superseded;
        } else {
            record.parent_eligibility = ParentEligibility::incompatible_parent;
        }
        // Retained historical candidates never retain submission eligibility
        // based on expired or changed chain evidence.
        record.requires_canonical_chain_check = true;
    }
}

} // namespace tst::micropool
