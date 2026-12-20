// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/block_lifecycle.hpp"
#include "test_support.hpp"

using namespace tst::micropool;

int main() {
    mp_test::Runner test("mp-block-lifecycle-tests");

    {
        BlockLifecycle lifecycle;
        MP_CHECK(test, lifecycle.state() == BlockState::discovered);
        MP_EQ(test, lifecycle.submission_attempts(), 0u);
        MP_CHECK(test, !lifecycle.can_retry_submission());
        MP_CHECK(test, !lifecycle.reconcile_required());
        MP_CHECK(test, !lifecycle.apply(BlockEvent::submission_attempted));
        MP_CHECK(test, !lifecycle.apply(BlockEvent::submission_accepted));
        MP_CHECK(test, !lifecycle.apply(BlockEvent::block_confirmed));
        MP_CHECK(test, lifecycle.apply(BlockEvent::locally_verified));
        MP_CHECK(test, lifecycle.state() == BlockState::locally_verified);
        MP_CHECK(test, !lifecycle.apply(BlockEvent::locally_verified));
        MP_CHECK(test, !lifecycle.apply(BlockEvent::block_confirmed));
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_attempted));
        MP_CHECK(test, lifecycle.state() == BlockState::submission_attempted);
        MP_EQ(test, lifecycle.submission_attempts(), 1u);
        MP_CHECK(test, !lifecycle.apply(BlockEvent::submission_attempted));
        MP_EQ(test, lifecycle.submission_attempts(), 1u);
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_accepted));
        MP_CHECK(test, lifecycle.state() == BlockState::accepted);
        MP_CHECK(test, !lifecycle.apply(BlockEvent::block_matured));
        MP_CHECK(test, !lifecycle.apply(BlockEvent::submission_attempted));
        MP_CHECK(test, lifecycle.apply(BlockEvent::block_confirmed));
        MP_CHECK(test, lifecycle.state() == BlockState::confirmed);
        MP_CHECK(test, lifecycle.apply(BlockEvent::block_matured));
        MP_CHECK(test, lifecycle.state() == BlockState::matured);
        MP_CHECK(test, !lifecycle.apply(BlockEvent::block_orphaned));
        MP_CHECK(test, !lifecycle.apply(BlockEvent::block_confirmed));
        MP_CHECK(test, !lifecycle.can_retry_submission());
    }

    {
        BlockLifecycle lifecycle;
        MP_CHECK(test, lifecycle.apply(BlockEvent::locally_verified));
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_attempted));
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_outcome_unknown));
        MP_CHECK(test, lifecycle.state() == BlockState::unknown_outcome);
        MP_CHECK(test, lifecycle.reconcile_required());
        MP_CHECK(test, !lifecycle.can_retry_submission());
        MP_CHECK(test, !lifecycle.apply(BlockEvent::submission_attempted));
        MP_EQ(test, lifecycle.submission_attempts(), 1u);
        MP_CHECK(test, !lifecycle.apply(BlockEvent::submission_outcome_unknown));
        MP_CHECK(test, lifecycle.apply(BlockEvent::block_confirmed));
        MP_CHECK(test, lifecycle.state() == BlockState::confirmed);
        MP_CHECK(test, lifecycle.apply(BlockEvent::block_orphaned));
        MP_CHECK(test, lifecycle.state() == BlockState::orphaned);
        MP_CHECK(test, !lifecycle.apply(BlockEvent::block_confirmed));
        MP_CHECK(test, !lifecycle.apply(BlockEvent::block_matured));
    }

    {
        BlockLifecycle lifecycle;
        MP_CHECK(test, lifecycle.apply(BlockEvent::locally_verified));
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_attempted));
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_outcome_unknown));
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_accepted));
        MP_CHECK(test, lifecycle.state() == BlockState::accepted);
        MP_CHECK(test, lifecycle.apply(BlockEvent::block_orphaned));
        MP_CHECK(test, lifecycle.state() == BlockState::orphaned);
    }

    {
        BlockLifecycle lifecycle;
        MP_CHECK(test, lifecycle.apply(BlockEvent::locally_verified));
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_attempted));
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_outcome_unknown));
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_rejected));
        MP_CHECK(test, lifecycle.state() == BlockState::rejected);
        MP_CHECK(test, !lifecycle.apply(BlockEvent::submission_rejected));
        MP_CHECK(test, !lifecycle.apply(BlockEvent::block_confirmed));
        MP_CHECK(test, !lifecycle.apply(BlockEvent::block_orphaned));
        MP_CHECK(test, !lifecycle.apply(BlockEvent::block_matured));
        MP_CHECK(test, !lifecycle.apply(BlockEvent::submission_attempted));
    }

    {
        BlockLifecycle lifecycle;
        MP_CHECK(test, lifecycle.apply(BlockEvent::locally_verified));
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_attempted));
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_rejected));
        MP_CHECK(test, lifecycle.state() == BlockState::rejected);
        MP_CHECK(test, !lifecycle.apply(BlockEvent::submission_accepted));
        MP_CHECK(test, !lifecycle.apply(BlockEvent::submission_outcome_unknown));
    }

    {
        BlockLifecycle lifecycle;
        MP_CHECK(test, lifecycle.apply(BlockEvent::locally_verified));
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_attempted));
        MP_CHECK(test, lifecycle.apply(BlockEvent::submission_outcome_unknown));
        MP_CHECK(test, lifecycle.apply(BlockEvent::block_orphaned));
        MP_CHECK(test, lifecycle.state() == BlockState::orphaned);
        MP_CHECK(test, !lifecycle.apply(BlockEvent::block_orphaned));
        MP_CHECK(test, !lifecycle.apply(BlockEvent::submission_accepted));
    }

    {
        MP_EQ_STRING(test, describe(BlockState::accepted), "accepted");
        MP_EQ_STRING(test, describe(BlockState::confirmed), "confirmed");
        MP_EQ_STRING(test, describe(BlockState::unknown_outcome), "unknown_outcome");
        MP_EQ_STRING(test, describe(BlockEvent::submission_outcome_unknown),
                     "submission_outcome_unknown");
    }

    return test.finish();
}
