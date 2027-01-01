# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
cmake_minimum_required(VERSION 3.20)
project(tst_swap_micropool VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

function(mp_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion)
    endif()
endfunction()

add_library(tst_micropool_blake2 STATIC third_party/blake2/blake2b-ref.c)
target_include_directories(tst_micropool_blake2 PUBLIC third_party/blake2)
set_target_properties(tst_micropool_blake2 PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)

add_library(tst_micropool_yyjson STATIC third_party/yyjson/yyjson.c)
target_include_directories(tst_micropool_yyjson PUBLIC third_party/yyjson)
target_compile_definitions(tst_micropool_yyjson PUBLIC
    YYJSON_DISABLE_UTILS=1
    YYJSON_DISABLE_NON_STANDARD=1
    YYJSON_DISABLE_FAST_FP_CONV=1)

# SQLite 3.55.0 amalgamation (public domain; admission record in
# third_party/README.md, docs/LICENSE-AUDIT.md and docs/PROVENANCE.md).
# Unwanted features are removed with the supported SQLITE_OMIT_* options; the
# SQLITE_ENABLE_* macros are deliberately left undefined (defining them to 0
# would ENABLE the feature because SQLite tests them with #ifdef). FTS3/4/5,
# R-Tree, Geopoly, session, DBSTAT and the other extensions are not enabled.
add_library(tst_micropool_sqlite STATIC third_party/sqlite/sqlite3.c)
target_include_directories(tst_micropool_sqlite PUBLIC third_party/sqlite)
target_compile_definitions(tst_micropool_sqlite PUBLIC
    SQLITE_THREADSAFE=1
    SQLITE_DEFAULT_MEMSTATUS=0
    SQLITE_DQS=0
    SQLITE_TRUSTED_SCHEMA=0
    SQLITE_DEFAULT_FOREIGN_KEYS=1
    SQLITE_OMIT_DEPRECATED
    SQLITE_OMIT_LOAD_EXTENSION
    SQLITE_OMIT_JSON
    SQLITE_OMIT_SHARED_CACHE
    SQLITE_OMIT_PROGRESS_CALLBACK
    SQLITE_USE_ALLOCA
    SQLITE_MAX_MMAP_SIZE=0)
set_target_properties(tst_micropool_sqlite PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
if(NOT MSVC)
    target_compile_options(tst_micropool_sqlite PRIVATE
        -Wno-stringop-overread
        -Wno-discarded-qualifiers)
endif()

set(MP_CORE_SOURCES
    src/block_lifecycle.cpp
    src/block_submission.cpp
    src/block_template.cpp
    src/candidate_admission.cpp
    src/candidate_sink.cpp
    src/config_file.cpp
    src/console.cpp
    src/consensus/cuckaroo29s.cpp
    src/daemon_bridge.cpp
    src/daemon_http.cpp
    src/daemon_rpc.cpp
    src/consensus/keccak.cpp
    src/consensus/text.cpp
    src/framing.cpp
    src/integer.cpp
    src/jobs.cpp
    src/mock_chain.cpp
    src/persistence/persistence.cpp
    src/protocol.cpp
    src/recovery_data.cpp
    src/server_config.cpp
    src/server.cpp
    src/template_source.cpp
    src/telemetry.cpp
    src/verification.cpp)

# Distributable core library and executable. Test hooks (crash boundaries,
# persistence fault injection, write-limit seams, worker barriers, the
# historical-fixture nonce override and the candidate forging factory) are
# compiled out: MP_TEST_HOOKS is never defined for these targets.
add_library(tst_micropool STATIC ${MP_CORE_SOURCES})
target_compile_features(tst_micropool PUBLIC cxx_std_20)
target_include_directories(tst_micropool PUBLIC include)
target_link_libraries(tst_micropool PRIVATE tst_micropool_yyjson tst_micropool_blake2 tst_micropool_sqlite)
if(WIN32)
    target_compile_definitions(tst_micropool PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
    target_compile_definitions(tst_micropool PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(tst_micropool PRIVATE ws2_32 psapi)
endif()
mp_enable_warnings(tst_micropool)
add_executable(mp-micropool-server src/server_main.cpp)
target_link_libraries(mp-micropool-server PRIVATE tst_micropool)
mp_enable_warnings(mp-micropool-server)

# MP-009 optional terminal console/monitor and setup wizard. The headless
# server above does not depend on a terminal, curses, web runtime or network.
add_executable(mp-micropool-console src/console_main.cpp)
target_link_libraries(mp-micropool-console PRIVATE tst_micropool tst_micropool_yyjson)
mp_enable_warnings(mp-micropool-console)
if(NOT MSVC)
    set_source_files_properties(src/consensus/cuckaroo29s.cpp PROPERTIES
        COMPILE_OPTIONS "-Wno-sign-conversion")
endif()

include(CTest)
if(BUILD_TESTING)
    # Instrumented (test-only) core library and executable. Never installed or
    # distributed; every test target links this library and never the
    # distributable one, so no binary mixes the two builds.
    add_library(tst_micropool_instrumented STATIC ${MP_CORE_SOURCES} src/test_support.cpp)
    target_compile_features(tst_micropool_instrumented PUBLIC cxx_std_20)
    target_include_directories(tst_micropool_instrumented PUBLIC include)
    target_compile_definitions(tst_micropool_instrumented PUBLIC MP_TEST_HOOKS=1)
    target_link_libraries(tst_micropool_instrumented PRIVATE tst_micropool_yyjson tst_micropool_blake2 tst_micropool_sqlite)
    if(WIN32)
        target_compile_definitions(tst_micropool_instrumented PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
        target_compile_definitions(tst_micropool_instrumented PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(tst_micropool_instrumented PRIVATE ws2_32 psapi)
    endif()
    mp_enable_warnings(tst_micropool_instrumented)
    add_executable(mp-micropool-server-instrumented src/server_main.cpp)
    target_link_libraries(mp-micropool-server-instrumented PRIVATE tst_micropool_instrumented)
    mp_enable_warnings(mp-micropool-server-instrumented)
    set(MP_TEST_LIB tst_micropool_instrumented)
    add_executable(mp-framing-tests tests/unit/framing_tests.cpp)
    target_include_directories(mp-framing-tests PRIVATE tests)
    target_link_libraries(mp-framing-tests PRIVATE ${MP_TEST_LIB})
    mp_enable_warnings(mp-framing-tests)
    add_test(NAME mp-framing COMMAND mp-framing-tests)
    set_tests_properties(mp-framing PROPERTIES TIMEOUT 10)

    add_executable(mp-integer-tests tests/unit/integer_tests.cpp)
    target_include_directories(mp-integer-tests PRIVATE tests)
    target_link_libraries(mp-integer-tests PRIVATE ${MP_TEST_LIB})
    mp_enable_warnings(mp-integer-tests)
    add_test(NAME mp-integer COMMAND mp-integer-tests)
    set_tests_properties(mp-integer PROPERTIES TIMEOUT 10)

    add_executable(mp-protocol-tests tests/unit/protocol_tests.cpp)
    target_include_directories(mp-protocol-tests PRIVATE tests)
    target_link_libraries(mp-protocol-tests PRIVATE ${MP_TEST_LIB})
    mp_enable_warnings(mp-protocol-tests)
    add_test(NAME mp-protocol COMMAND mp-protocol-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/micropool-reject.jsonl")
    set_tests_properties(mp-protocol PROPERTIES TIMEOUT 10)

    add_executable(mp-job-tests tests/unit/jobs_tests.cpp)
    target_include_directories(mp-job-tests PRIVATE tests)
    target_link_libraries(mp-job-tests PRIVATE ${MP_TEST_LIB})
    mp_enable_warnings(mp-job-tests)
    add_test(NAME mp-jobs COMMAND mp-job-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block")
    set_tests_properties(mp-jobs PROPERTIES TIMEOUT 10)

    add_executable(mp-persistence-tests tests/unit/persistence_tests.cpp)
    target_include_directories(mp-persistence-tests PRIVATE tests)
    target_link_libraries(mp-persistence-tests PRIVATE ${MP_TEST_LIB})
    mp_enable_warnings(mp-persistence-tests)
    add_test(NAME mp-persistence COMMAND mp-persistence-tests)
    set_tests_properties(mp-persistence PROPERTIES TIMEOUT 10)

    add_executable(mp-block-lifecycle-tests tests/unit/block_lifecycle_tests.cpp)
    target_include_directories(mp-block-lifecycle-tests PRIVATE tests)
    target_link_libraries(mp-block-lifecycle-tests PRIVATE ${MP_TEST_LIB})
    mp_enable_warnings(mp-block-lifecycle-tests)
    add_test(NAME mp-block-lifecycle COMMAND mp-block-lifecycle-tests)
    set_tests_properties(mp-block-lifecycle PROPERTIES TIMEOUT 10)

    add_executable(mp-block-submission-tests tests/unit/block_submission_tests.cpp)
    target_include_directories(mp-block-submission-tests PRIVATE tests)
    target_link_libraries(mp-block-submission-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-block-submission-tests)
    add_test(NAME mp-block-submission COMMAND mp-block-submission-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.block")
    set_tests_properties(mp-block-submission PROPERTIES TIMEOUT 60)

    # MP-011A-R1: deterministic hot-ledger starvation qualification.
    add_executable(mp-mp011a-r1-tests tests/qualification/mp011a_r1_tests.cpp)
    target_include_directories(mp-mp011a-r1-tests PRIVATE tests)
    target_link_libraries(mp-mp011a-r1-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-mp011a-r1-tests)
    add_test(NAME mp-mp011a-r1 COMMAND mp-mp011a-r1-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    set_tests_properties(mp-mp011a-r1 PROPERTIES TIMEOUT 60)

    # MP-011A-R2: guarded confirmed-immature archival implementation qualification.
    add_executable(mp-mp011a-r2-tests tests/qualification/mp011a_r2_tests.cpp)
    target_include_directories(mp-mp011a-r2-tests PRIVATE tests)
    target_link_libraries(mp-mp011a-r2-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-mp011a-r2-tests)
    add_test(NAME mp-mp011a-r2 COMMAND mp-mp011a-r2-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    set_tests_properties(mp-mp011a-r2 PROPERTIES TIMEOUT 60)

    # MP-011A-R4A: reconciliation fairness, summary budget and archive recovery.
    add_executable(mp-mp011a-r4-tests tests/qualification/mp011a_r4_tests.cpp)
    target_include_directories(mp-mp011a-r4-tests PRIVATE tests)
    target_link_libraries(mp-mp011a-r4-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-mp011a-r4-tests)
    add_test(NAME mp-mp011a-r4 COMMAND mp-mp011a-r4-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    set_tests_properties(mp-mp011a-r4 PROPERTIES TIMEOUT 120)

    # MP-011A-R4B: lifecycle observability, confirmation progress and state consistency.
    add_executable(mp-mp011a-r4b-tests tests/qualification/mp011a_r4b_tests.cpp)
    target_include_directories(mp-mp011a-r4b-tests PRIVATE tests)
    target_link_libraries(mp-mp011a-r4b-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-mp011a-r4b-tests)
    add_test(NAME mp-mp011a-r4b COMMAND mp-mp011a-r4b-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    set_tests_properties(mp-mp011a-r4b PROPERTIES TIMEOUT 120)

    # MP-011A-R4D: verified canonical-replacement recovery policy.
    add_executable(mp-mp011a-r4d-tests tests/qualification/mp011a_r4d_tests.cpp)
    target_include_directories(mp-mp011a-r4d-tests PRIVATE tests)
    target_link_libraries(mp-mp011a-r4d-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson tst_micropool_sqlite)
    mp_enable_warnings(mp-mp011a-r4d-tests)
    add_test(NAME mp-mp011a-r4d COMMAND mp-mp011a-r4d-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    set_tests_properties(mp-mp011a-r4d PROPERTIES TIMEOUT 180)

    add_executable(mp-foundation-pipeline-tests tests/integration/foundation_pipeline_tests.cpp)
    target_include_directories(mp-foundation-pipeline-tests PRIVATE tests)
    target_link_libraries(mp-foundation-pipeline-tests PRIVATE ${MP_TEST_LIB})
    mp_enable_warnings(mp-foundation-pipeline-tests)
    add_test(NAME mp-foundation-pipeline COMMAND mp-foundation-pipeline-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/micropool-reject.jsonl")
    set_tests_properties(mp-foundation-pipeline PROPERTIES TIMEOUT 10)

    add_library(mp_swap_oracle STATIC
        tests/oracle/oracle.cpp
        tests/oracle/swap/cuckaroo29s.cpp
        tests/oracle/swap/blake2b-ref.c
        tests/oracle/swap/keccak.c
        tests/oracle/swap/hash.c
        tests/oracle/swap/tree-hash.c)
    target_include_directories(mp_swap_oracle
        PUBLIC tests/oracle
        PRIVATE tests/oracle/swap tests/oracle/include)
    if(WIN32)
        target_include_directories(mp_swap_oracle PRIVATE tests/compat/msvc)
    endif()
    target_compile_features(mp_swap_oracle PRIVATE cxx_std_20)
    target_compile_definitions(mp_swap_oracle PRIVATE _GNU_SOURCE=1)
    set_target_properties(mp_swap_oracle PROPERTIES
        C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
    target_link_libraries(mp_swap_oracle PRIVATE ${MP_TEST_LIB})
    if(NOT MSVC)
        target_compile_options(mp_swap_oracle PRIVATE -Wno-stringop-overflow)
    endif()

    # MP-008C: test-only independent proof re-verification (official sources).
    add_executable(mp-oracle-verify tools/live-daemon/oracle_verify.cpp)
    target_link_libraries(mp-oracle-verify PRIVATE ${MP_TEST_LIB} mp_swap_oracle)
    mp_enable_warnings(mp-oracle-verify)

    add_executable(mp-consensus-tests tests/unit/consensus_tests.cpp)
    target_include_directories(mp-consensus-tests PRIVATE tests)
    target_link_libraries(mp-consensus-tests PRIVATE ${MP_TEST_LIB} mp_swap_oracle)
    mp_enable_warnings(mp-consensus-tests)
    add_test(NAME mp-consensus COMMAND mp-consensus-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt")
    set_tests_properties(mp-consensus PROPERTIES TIMEOUT 60)

    add_executable(mp-block-template-tests tests/unit/block_template_tests.cpp)
    target_include_directories(mp-block-template-tests PRIVATE tests)
    target_link_libraries(mp-block-template-tests PRIVATE ${MP_TEST_LIB} mp_swap_oracle)
    mp_enable_warnings(mp-block-template-tests)
    add_test(NAME mp-block-template COMMAND mp-block-template-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.block"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.block")
    set_tests_properties(mp-block-template PROPERTIES TIMEOUT 60)

    add_executable(mp-verification-tests tests/unit/verification_tests.cpp)
    target_include_directories(mp-verification-tests PRIVATE tests)
    target_link_libraries(mp-verification-tests PRIVATE ${MP_TEST_LIB} mp_swap_oracle)
    mp_enable_warnings(mp-verification-tests)
    add_test(NAME mp-verification COMMAND mp-verification-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.txt")
    set_tests_properties(mp-verification PROPERTIES TIMEOUT 60)

    add_executable(mp-block-submission-observations tests/observations/block_submission_observations.cpp)
    target_include_directories(mp-block-submission-observations PRIVATE tests)
    target_link_libraries(mp-block-submission-observations PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-block-submission-observations)

    add_executable(mp-server-observations tests/observations/server_observations.cpp)
    target_include_directories(mp-server-observations PRIVATE tests)
    target_link_libraries(mp-server-observations PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-server-observations)

    add_executable(mp-daemon-rpc-tests tests/unit/daemon_rpc_tests.cpp)
    target_include_directories(mp-daemon-rpc-tests PRIVATE tests)
    target_link_libraries(mp-daemon-rpc-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-daemon-rpc-tests)
    add_test(NAME mp-daemon-rpc COMMAND mp-daemon-rpc-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block")
    set_tests_properties(mp-daemon-rpc PROPERTIES TIMEOUT 30)

    add_executable(mp-daemon-bridge-state-tests tests/unit/daemon_bridge_state_tests.cpp)
    target_include_directories(mp-daemon-bridge-state-tests PRIVATE tests)
    target_link_libraries(mp-daemon-bridge-state-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-daemon-bridge-state-tests)
    add_test(NAME mp-daemon-bridge-state COMMAND mp-daemon-bridge-state-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.block")
    set_tests_properties(mp-daemon-bridge-state PROPERTIES TIMEOUT 30)

    add_executable(mp-daemon-rpc-fault-tests tests/integration/daemon_rpc_fault_tests.cpp)
    target_include_directories(mp-daemon-rpc-fault-tests PRIVATE tests)
    target_link_libraries(mp-daemon-rpc-fault-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-daemon-rpc-fault-tests)
    add_test(NAME mp-daemon-rpc-fault COMMAND mp-daemon-rpc-fault-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.block")
    set_tests_properties(mp-daemon-rpc-fault PROPERTIES TIMEOUT 90)

    add_executable(mp-live-isolated-wire-tests tests/integration/live_isolated_wire_tests.cpp)
    target_include_directories(mp-live-isolated-wire-tests PRIVATE tests)
    target_link_libraries(mp-live-isolated-wire-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-live-isolated-wire-tests)
    add_test(NAME mp-live-isolated-wire COMMAND mp-live-isolated-wire-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block")
    set_tests_properties(mp-live-isolated-wire PROPERTIES TIMEOUT 60)

    add_executable(mp-live-isolated-submit-tests tests/integration/live_isolated_submit_tests.cpp)
    target_include_directories(mp-live-isolated-submit-tests PRIVATE tests)
    target_link_libraries(mp-live-isolated-submit-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-live-isolated-submit-tests)
    add_test(NAME mp-live-isolated-submit COMMAND mp-live-isolated-submit-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block")
    set_tests_properties(mp-live-isolated-submit PROPERTIES TIMEOUT 60)

    # MP-008B: verbatim responses captured from a real official daemon.
    add_executable(mp-live-daemon-fixture-tests tests/integration/live_daemon_fixture_tests.cpp)
    target_include_directories(mp-live-daemon-fixture-tests PRIVATE tests)
    target_link_libraries(mp-live-daemon-fixture-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson mp_swap_oracle)
    mp_enable_warnings(mp-live-daemon-fixture-tests)
    add_test(NAME mp-live-daemon-fixture COMMAND mp-live-daemon-fixture-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swapd-v3.4.1")
    set_tests_properties(mp-live-daemon-fixture PROPERTIES TIMEOUT 60)

    add_executable(mp-daemon-bridge-pipeline-tests tests/integration/daemon_bridge_pipeline_tests.cpp)
    target_include_directories(mp-daemon-bridge-pipeline-tests PRIVATE tests)
    target_link_libraries(mp-daemon-bridge-pipeline-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-daemon-bridge-pipeline-tests)
    add_test(NAME mp-daemon-bridge-pipeline COMMAND mp-daemon-bridge-pipeline-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.block")
    set_tests_properties(mp-daemon-bridge-pipeline PROPERTIES TIMEOUT 90)

    add_executable(mp-server-daemon-lifecycle-tests tests/integration/server_daemon_lifecycle_tests.cpp)
    target_include_directories(mp-server-daemon-lifecycle-tests PRIVATE tests)
    target_link_libraries(mp-server-daemon-lifecycle-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-server-daemon-lifecycle-tests)
    add_test(NAME mp-server-daemon-lifecycle COMMAND mp-server-daemon-lifecycle-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.block")
    set_tests_properties(mp-server-daemon-lifecycle PROPERTIES TIMEOUT 60)

    add_executable(mp-server-retained-sink-tests tests/integration/server_retained_sink_tests.cpp)
    target_include_directories(mp-server-retained-sink-tests PRIVATE tests)
    target_link_libraries(mp-server-retained-sink-tests PRIVATE ${MP_TEST_LIB})
    mp_enable_warnings(mp-server-retained-sink-tests)
    add_test(NAME mp-server-retained-sink COMMAND mp-server-retained-sink-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block")
    set_tests_properties(mp-server-retained-sink PROPERTIES TIMEOUT 30)

    add_executable(mp-block-submission-r2-tests tests/integration/block_submission_r2_tests.cpp)
    target_include_directories(mp-block-submission-r2-tests PRIVATE tests)
    target_link_libraries(mp-block-submission-r2-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-block-submission-r2-tests)
    add_test(NAME mp-block-submission-r2 COMMAND mp-block-submission-r2-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block")
    set_tests_properties(mp-block-submission-r2 PROPERTIES TIMEOUT 90)

    add_executable(mp-block-submission-r1-tests tests/integration/block_submission_r1_tests.cpp)
    target_include_directories(mp-block-submission-r1-tests PRIVATE tests)
    target_link_libraries(mp-block-submission-r1-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-block-submission-r1-tests)
    add_test(NAME mp-block-submission-r1 COMMAND mp-block-submission-r1-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block")
    set_tests_properties(mp-block-submission-r1 PROPERTIES TIMEOUT 90)

    add_executable(mp-block-submission-pipeline-tests tests/integration/block_submission_pipeline_tests.cpp)
    target_include_directories(mp-block-submission-pipeline-tests PRIVATE tests)
    target_link_libraries(mp-block-submission-pipeline-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-block-submission-pipeline-tests)
    add_test(NAME mp-block-submission-pipeline COMMAND mp-block-submission-pipeline-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.block")
    set_tests_properties(mp-block-submission-pipeline PROPERTIES TIMEOUT 90)

    add_executable(mp-server-authority-deadline-tests tests/integration/server_authority_deadline_tests.cpp)
    target_include_directories(mp-server-authority-deadline-tests PRIVATE tests)
    target_link_libraries(mp-server-authority-deadline-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-server-authority-deadline-tests)
    add_test(NAME mp-server-authority-deadline COMMAND mp-server-authority-deadline-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block")
    set_tests_properties(mp-server-authority-deadline PROPERTIES TIMEOUT 60)

    add_executable(mp-server-core-tests tests/unit/server_core_tests.cpp)
    target_include_directories(mp-server-core-tests PRIVATE tests)
    target_link_libraries(mp-server-core-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-server-core-tests)
    add_test(NAME mp-server-core COMMAND mp-server-core-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block")
    set_tests_properties(mp-server-core PROPERTIES TIMEOUT 30)

    add_executable(mp-server-wire-tests tests/integration/server_wire_tests.cpp)
    target_include_directories(mp-server-wire-tests PRIVATE tests)
    target_link_libraries(mp-server-wire-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-server-wire-tests)
    add_test(NAME mp-server-wire COMMAND mp-server-wire-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/micropool-reject.jsonl")
    set_tests_properties(mp-server-wire PROPERTIES TIMEOUT 60)

    add_executable(mp-server-transport-tests tests/integration/server_transport_tests.cpp)
    target_include_directories(mp-server-transport-tests PRIVATE tests)
    target_link_libraries(mp-server-transport-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-server-transport-tests)
    add_test(NAME mp-server-transport COMMAND mp-server-transport-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.block")
    set_tests_properties(mp-server-transport PROPERTIES TIMEOUT 60)

    add_executable(mp-server-limits-tests tests/integration/server_limits_tests.cpp)
    target_include_directories(mp-server-limits-tests PRIVATE tests)
    target_link_libraries(mp-server-limits-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-server-limits-tests)
    add_test(NAME mp-server-limits COMMAND mp-server-limits-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block")
    set_tests_properties(mp-server-limits PROPERTIES TIMEOUT 60)

    # MP-007B (P1-B, P1-C): deferred-submit parse-once and fair verification
    # grant rotation across contention, arrivals and departures.
    add_executable(mp-server-dispatch-fairness-tests tests/integration/server_dispatch_fairness_tests.cpp)
    target_include_directories(mp-server-dispatch-fairness-tests PRIVATE tests)
    target_link_libraries(mp-server-dispatch-fairness-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-server-dispatch-fairness-tests)
    add_test(NAME mp-server-dispatch-fairness COMMAND mp-server-dispatch-fairness-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block")
    set_tests_properties(mp-server-dispatch-fairness PROPERTIES TIMEOUT 120)

    # MP-007B (P2-A): per-connection read backpressure for sustained
    # verification-limited floods (burst allowance, ordering, job delivery,
    # deadlines, isolation).
    add_executable(mp-server-backpressure-tests tests/integration/server_backpressure_tests.cpp)
    target_include_directories(mp-server-backpressure-tests PRIVATE tests)
    target_link_libraries(mp-server-backpressure-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-server-backpressure-tests)
    add_test(NAME mp-server-backpressure COMMAND mp-server-backpressure-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block")
    set_tests_properties(mp-server-backpressure PROPERTIES TIMEOUT 60)

    # MP-007B (P1-A): event-driven owner wakeup (signal paths, idle wakeups,
    # capped template backlog burst, concurrent producers, prompt shutdown,
    # bridge cadence).
    add_executable(mp-server-owner-wake-tests tests/integration/server_owner_wake_tests.cpp)
    target_include_directories(mp-server-owner-wake-tests PRIVATE tests)
    target_link_libraries(mp-server-owner-wake-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-server-owner-wake-tests)
    add_test(NAME mp-server-owner-wake COMMAND mp-server-owner-wake-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block")
    set_tests_properties(mp-server-owner-wake PROPERTIES TIMEOUT 120)

    add_executable(mp-server-recovery-deadline-tests tests/integration/server_recovery_deadline_tests.cpp)
    target_include_directories(mp-server-recovery-deadline-tests PRIVATE tests)
    target_link_libraries(mp-server-recovery-deadline-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-server-recovery-deadline-tests)
    add_test(NAME mp-server-recovery-deadline COMMAND mp-server-recovery-deadline-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block")
    set_tests_properties(mp-server-recovery-deadline PROPERTIES TIMEOUT 60)

    add_executable(mp-console-tests tests/unit/console_tests.cpp)
    target_include_directories(mp-console-tests PRIVATE tests)
    target_link_libraries(mp-console-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-console-tests)
    add_test(NAME mp-console COMMAND mp-console-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/mp009-snapshot.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/mp009-wizard-config.json")
    set_tests_properties(mp-console PROPERTIES TIMEOUT 30)

    add_executable(mp-graphrate-tests tests/unit/graphrate_tests.cpp)
    target_include_directories(mp-graphrate-tests PRIVATE tests)
    target_link_libraries(mp-graphrate-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-graphrate-tests)
    add_test(NAME mp-graphrate COMMAND mp-graphrate-tests)
    set_tests_properties(mp-graphrate PROPERTIES TIMEOUT 15)

    find_package(Python3 COMPONENTS Interpreter)
    if(NOT WIN32 AND Python3_Interpreter_FOUND)
        add_test(NAME mp-consensus-differential
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_consensus.py
                $<TARGET_FILE:mp-consensus-tests>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.txt"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.block"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.block")
        set_tests_properties(mp-consensus-differential PROPERTIES TIMEOUT 60)

        add_test(NAME mp-server-cli
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_server_cli.py
                $<TARGET_FILE:mp-micropool-server>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        set_tests_properties(mp-server-cli PROPERTIES TIMEOUT 30)

        add_test(NAME mp-console-cli
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_console_cli.py
                $<TARGET_FILE:mp-micropool-server>
                $<TARGET_FILE:mp-micropool-console>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        set_tests_properties(mp-console-cli PROPERTIES TIMEOUT 45)

        add_test(NAME mp-launch-cli
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_launch_cli.py
                $<TARGET_FILE:mp-micropool-server>
                $<TARGET_FILE:mp-micropool-console>
                "${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/tst-swap-micropool"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        set_tests_properties(mp-launch-cli PROPERTIES TIMEOUT 60)

        add_test(NAME mp-packaging-cli
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_packaging.py
                $<TARGET_FILE:mp-micropool-server>
                $<TARGET_FILE:mp-micropool-console>
                "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(mp-packaging-cli PROPERTIES TIMEOUT 180)

        add_test(NAME mp-daemon-bridge-cli
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_daemon_bridge_cli.py
                $<TARGET_FILE:mp-micropool-server>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        set_tests_properties(mp-daemon-bridge-cli PROPERTIES TIMEOUT 60)

        add_test(NAME mp-live-isolated-cli
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_live_isolated_cli.py
                $<TARGET_FILE:mp-micropool-server>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        set_tests_properties(mp-live-isolated-cli PROPERTIES TIMEOUT 60)

        add_test(NAME mp-mainnet-cli
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_mainnet_cli.py
                $<TARGET_FILE:mp-micropool-server>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        set_tests_properties(mp-mainnet-cli PROPERTIES TIMEOUT 60)

        add_test(NAME mp-network-lifecycle-cli
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_network_lifecycle_cli.py
                $<TARGET_FILE:mp-micropool-server>
                $<TARGET_FILE:mp-micropool-console>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        set_tests_properties(mp-network-lifecycle-cli PROPERTIES TIMEOUT 90)

        # Optional cross-repository qualification with an actual miner session
        # binary; skipped unless explicitly supplied at configure time.
        if(TST_MINER_SESSION_BIN)
            add_test(NAME mp-miner-recovery-integration
                COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_miner_recovery_integration.py
                    $<TARGET_FILE:mp-micropool-server>
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
                    "${TST_MINER_SESSION_BIN}")
            set_tests_properties(mp-miner-recovery-integration PROPERTIES TIMEOUT 90)
        endif()
    endif()

    add_executable(mp-mp006-r1-tests tests/unit/mp006_r1_tests.cpp)
    target_include_directories(mp-mp006-r1-tests PRIVATE tests)
    target_link_libraries(mp-mp006-r1-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-mp006-r1-tests)
    add_test(NAME mp-mp006-r1 COMMAND mp-mp006-r1-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block")
    set_tests_properties(mp-mp006-r1 PROPERTIES TIMEOUT 60)

    add_executable(mp-mp006-r2-tests tests/unit/mp006_r2_tests.cpp)
    target_include_directories(mp-mp006-r2-tests PRIVATE tests)
    target_link_libraries(mp-mp006-r2-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-mp006-r2-tests)
    add_test(NAME mp-mp006-r2 COMMAND mp-mp006-r2-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276123.block")
    set_tests_properties(mp-mp006-r2 PROPERTIES TIMEOUT 90)

    # MP-006-R3 / R3-H: socket-level pool-side partial request write.
    add_executable(mp-mp006-r3-partial-write-tests tests/unit/mp006_r3_partial_write_tests.cpp)
    target_include_directories(mp-mp006-r3-partial-write-tests PRIVATE tests)
    target_link_libraries(mp-mp006-r3-partial-write-tests PRIVATE ${MP_TEST_LIB})
    mp_enable_warnings(mp-mp006-r3-partial-write-tests)
    add_test(NAME mp-mp006-r3-partial-write COMMAND mp-mp006-r3-partial-write-tests)
    set_tests_properties(mp-mp006-r3-partial-write PROPERTIES TIMEOUT 60)

    # MP-006-R3 / R3-C: N / N+1 for every durable and queue bound + recovery.
    add_executable(mp-mp006-r3-bounds-tests tests/unit/mp006_r3_bounds_tests.cpp)
    target_include_directories(mp-mp006-r3-bounds-tests PRIVATE tests)
    target_link_libraries(mp-mp006-r3-bounds-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson)
    mp_enable_warnings(mp-mp006-r3-bounds-tests)
    add_test(NAME mp-mp006-r3-bounds COMMAND mp-mp006-r3-bounds-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    set_tests_properties(mp-mp006-r3-bounds PROPERTIES TIMEOUT 120)

    # MP-006-R3 / R3-G: vendored SQLite compile-options regression.
    add_executable(mp-sqlite-compile-options-test tests/unit/sqlite_compile_options_test.c)
    target_link_libraries(mp-sqlite-compile-options-test PRIVATE tst_micropool_sqlite)
    add_test(NAME mp-sqlite-compile-options COMMAND mp-sqlite-compile-options-test)
    set_tests_properties(mp-sqlite-compile-options PROPERTIES TIMEOUT 30)

    # MP-006-R3 / R3-D: opaque authority negative-compile suite (POSIX compiler driver).
    if(NOT WIN32 AND Python3_Interpreter_FOUND)
        add_test(NAME mp-negative-compile
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_negative_compile.py
                ${CMAKE_CXX_COMPILER} "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(mp-negative-compile PROPERTIES TIMEOUT 300)
    endif()

    # Adopted (ported) MP-006-AUDIT-001 authority/write-validation regression.
    add_executable(mp-audit-authority-write-validation-r3
        tests/audit/aud_authority_and_write_validation_r3.cpp)
    target_include_directories(mp-audit-authority-write-validation-r3 PRIVATE tests)
    target_link_libraries(mp-audit-authority-write-validation-r3 PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson tst_micropool_sqlite)
    mp_enable_warnings(mp-audit-authority-write-validation-r3)
    add_test(NAME mp-audit-authority-write-validation-r3
        COMMAND mp-audit-authority-write-validation-r3
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block")
    set_tests_properties(mp-audit-authority-write-validation-r3 PROPERTIES TIMEOUT 120)

    # Independent MP-006-AUDIT-003 regressions, adopted from PR #15 (0404cae).
    add_executable(mp-aud3-persistence-closure tests/audit/aud3_persistence_closure.cpp)
    target_include_directories(mp-aud3-persistence-closure PRIVATE tests)
    target_link_libraries(mp-aud3-persistence-closure PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson tst_micropool_sqlite)
    mp_enable_warnings(mp-aud3-persistence-closure)
    add_test(NAME mp-aud3-persistence-closure COMMAND mp-aud3-persistence-closure
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    set_tests_properties(mp-aud3-persistence-closure PROPERTIES TIMEOUT 180)

    add_executable(mp-mp007d-schema-v5-tests tests/unit/mp007d_schema_v5_tests.cpp)
    target_include_directories(mp-mp007d-schema-v5-tests PRIVATE tests)
    target_link_libraries(mp-mp007d-schema-v5-tests PRIVATE ${MP_TEST_LIB} tst_micropool_yyjson tst_micropool_sqlite)
    mp_enable_warnings(mp-mp007d-schema-v5-tests)
    add_test(NAME mp-mp007d-schema-v5 COMMAND mp-mp007d-schema-v5-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    set_tests_properties(mp-mp007d-schema-v5 PROPERTIES TIMEOUT 180)

    add_executable(mp-mp006-r2-persistence-tests tests/unit/mp006_r2_persistence_tests.cpp)
    target_include_directories(mp-mp006-r2-persistence-tests PRIVATE tests third_party/sqlite)
    target_link_libraries(mp-mp006-r2-persistence-tests PRIVATE ${MP_TEST_LIB} tst_micropool_sqlite tst_micropool_yyjson)
    mp_enable_warnings(mp-mp006-r2-persistence-tests)
    add_test(NAME mp-mp006-r2-persistence COMMAND mp-mp006-r2-persistence-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.block")
    set_tests_properties(mp-mp006-r2-persistence PROPERTIES TIMEOUT 30)

    add_executable(mp-exclusive-lock-test tests/integration/exclusive_lock_test.cpp)
    target_include_directories(mp-exclusive-lock-test PRIVATE tests)
    target_link_libraries(mp-exclusive-lock-test PRIVATE ${MP_TEST_LIB})
    mp_enable_warnings(mp-exclusive-lock-test)
    add_test(NAME mp-exclusive-lock COMMAND mp-exclusive-lock-test)
    set_tests_properties(mp-exclusive-lock PROPERTIES TIMEOUT 30)

    if(NOT WIN32 AND Python3_Interpreter_FOUND)
        add_test(NAME mp-block-submission-cli
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_block_submission_cli.py
                $<TARGET_FILE:mp-micropool-server>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        set_tests_properties(mp-block-submission-cli PROPERTIES TIMEOUT 90)

        # MP-011A-R8: real-server verified canonical replacement regression.
        add_test(NAME mp-mp011a-r8-replacement-e2e
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/mp011a_r8_replacement_e2e.py
                $<TARGET_FILE:mp-micropool-server>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests"
                20)
        set_tests_properties(mp-mp011a-r8-replacement-e2e PROPERTIES TIMEOUT 60)

        add_test(NAME mp-mp006-r1-crash
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/mp006_r1_crash_harness.py
                $<TARGET_FILE:mp-micropool-server-instrumented>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        set_tests_properties(mp-mp006-r1-crash PROPERTIES TIMEOUT 300)

        add_test(NAME mp-mp006-r2-crash
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/mp006_r2_crash_harness.py
                $<TARGET_FILE:mp-micropool-server-instrumented>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        set_tests_properties(mp-mp006-r2-crash PROPERTIES TIMEOUT 600)

        # MP-006-R3 / AUD-P3-03: crashes inside open multi-statement transactions.
        add_test(NAME mp-mp006-r3-mid-transaction
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/mp006_r3_mid_transaction.py
                $<TARGET_FILE:mp-micropool-server-instrumented>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        set_tests_properties(mp-mp006-r3-mid-transaction PROPERTIES TIMEOUT 300)

        # MP-006-R3 / R3-H: end-to-end pool-side partial transmission + restart.
        add_test(NAME mp-mp006-r3-partial-transmission
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/mp006_r3_partial_transmission.py
                $<TARGET_FILE:mp-micropool-server-instrumented>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        set_tests_properties(mp-mp006-r3-partial-transmission PROPERTIES TIMEOUT 120)

        # MP-006-R3 / R3-F: hooks absent from distribution, honored when instrumented.
        add_test(NAME mp-hook-isolation
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_hook_isolation.py
                $<TARGET_FILE:mp-micropool-server>
                $<TARGET_FILE:mp-micropool-server-instrumented>)
        set_tests_properties(mp-hook-isolation PROPERTIES TIMEOUT 60)

        # MP-006-R3 / R3-A: multi-lifetime nonce restart (distribution server).
        add_test(NAME mp-mp006-r3-nonce-restart
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/mp006_r3_nonce_restart.py
                $<TARGET_FILE:mp-micropool-server>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        set_tests_properties(mp-mp006-r3-nonce-restart PROPERTIES TIMEOUT 120)

        # MP-006-R3 / R3-E: retention, archival, archived re-reconciliation.
        add_test(NAME mp-mp006-r3-retention
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/mp006_r3_retention.py
                $<TARGET_FILE:mp-micropool-server>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests")
        set_tests_properties(mp-mp006-r3-retention PROPERTIES TIMEOUT 300)

        # Adopted MP-006-AUDIT-001 reproductions (tests/audit/, provenance in
        # audit_support.py). Exit 0 = defect not present. Run against the
        # distribution server.
        foreach(aud
                aud_nonce_epoch_cli_reuse
                aud_persistence_disabled_nonce
                aud_env_test_hooks_in_release
                aud_concurrent_startup
                aud_lifetime_candidate_saturation
                aud_storage_bounds_unenforced
                aud_reboot_evidence_order
                aud_partial_http_characterization
                aud2_durable_candidate_lifetime_bound)
            add_test(NAME mp-audit-${aud}
                COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/audit/${aud}.py
                    $<TARGET_FILE:mp-micropool-server>
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests")
            set_tests_properties(mp-audit-${aud} PROPERTIES TIMEOUT 400
                SKIP_RETURN_CODE 77 RESOURCE_LOCK mp_audit_serial)
        endforeach()
    endif()

    if(WIN32 AND Python3_Interpreter_FOUND)
        add_test(NAME mp-windows-console-cli
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_windows_console_cli.py
                $<TARGET_FILE:mp-micropool-server>
                $<TARGET_FILE:mp-micropool-console>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        set_tests_properties(mp-windows-console-cli PROPERTIES TIMEOUT 120)

        add_test(NAME mp-windows-packaging-cli
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_windows_packaging.py
                $<TARGET_FILE:mp-micropool-server>
                $<TARGET_FILE:mp-micropool-console>
                "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(mp-windows-packaging-cli PROPERTIES TIMEOUT 300)
    endif()
endif()
