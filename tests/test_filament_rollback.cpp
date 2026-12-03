/**
 * @file test_filament_rollback.cpp
 * @brief Integration test for filament preset resolution paths.
 *
 * Drives the full run() on four filament-edge-case fixtures and asserts the
 * actual resolution outcome. Outcomes are MEASURED (2026-08-07), not taken
 * from fixture filenames — two fixtures whose names predict FILAMENT_ROLLBACK_
 * FAILED actually succeed because the engine's PresetRollback substitutes them
 * to official presets (see [[is-compatible-not-computed]]: cloud engine is
 * permissive). Those cases assert success and note the filename/measured
 * divergence in comments so the divergence is traceable, not hidden.
 * Tag: [integration][filament].
 */

#include <catch_amalgamated.hpp>

#include <memory>
#include <string>
#include <vector>

#include "libslic3r/Utils.hpp"

#include "Types.hpp"                   // IssueLevel, EXIT_PREPROCESS_ERROR
#include "SliceEngine.hpp"
#include "TestEngineRun.hpp"
#include "TestHelpers.hpp"

namespace {

bool has_any_filament_substituted(const SliceOutputStats& s)
{
    for (const auto& iss : s.issues)
        if (iss.code == "FILAMENT_SUBSTITUTED" || iss.code == "FILAMENT_ROLLED_BACK")
            return true;
    return false;
}
} // namespace

// --- Failure: an unrecognized filament preset name that cannot be resolved. --

TEST_CASE("Unrecognized filament preset fails with FILAMENT_UNKNOWN", "[integration][filament]")
{
    // Fixture: "耗材类型不支持，切片失败" — uses "Fiberlogy Basic PP", which is
    // not a known preset. The engine cannot substitute it and fails.
    EngineRun e;
    testutil::run_engine_on(
        e, std::string(ORCA_TEST_FIXTURE_DIR) + "/filament/unsupported_type_fail.3mf",
        testutil::tmp_base("filament_unsupported"));
    REQUIRE_FALSE(e->stats().success);
    REQUIRE(e->any_error());
    REQUIRE(e->exit_code() == EXIT_PREPROCESS_ERROR);
    REQUIRE(testutil::has_issue_error(e->stats(), "FILAMENT_UNKNOWN"));
}

// --- Success: known filament type, unknown vendor — substituted to official. --

TEST_CASE("Known type / unknown vendor substitutes and succeeds", "[integration][filament]")
{
    // Fixture: "耗材类型是ABS，厂商是SUKAN不存在的，切片成功" — ABS type, unknown
    // vendor. Substituted to official preset; slices successfully.
    EngineRun e;
    testutil::run_engine_on(
        e, std::string(ORCA_TEST_FIXTURE_DIR) + "/filament/abs_unknown_vendor_ok.3mf",
        testutil::tmp_base("filament_abs_vendor"));
    REQUIRE(e->stats().success);
    REQUIRE(e->exit_code() == 0);
    REQUIRE(has_any_filament_substituted(e->stats()));
}

// --- Divergence: filename predicts ROLLBACK_FAILED, engine actually succeeds. --

TEST_CASE("Malformed filament type substitutes and succeeds (filename divergence)", "[integration][filament]")
{
    // Fixture name: "耗材类型是PLAAAAA...致命错误（FILAMENT_ROLLBACK_FAILED），切片失败".
    // MEASURED: the engine substitutes PLAAAAA to an official preset and slices
    // successfully (exit 0). Filename predicted a fatal rollback failure; the
    // permissive cloud PresetRollback ([[is-compatible-not-computed]]) does not
    // reject it. Asserting the measured outcome; divergence documented here.
    EngineRun e;
    testutil::run_engine_on(
        e, std::string(ORCA_TEST_FIXTURE_DIR) + "/filament/bad_type_rollback_fail.3mf",
        testutil::tmp_base("filament_bad_type"));
    REQUIRE(e->stats().success);
    REQUIRE(e->exit_code() == 0);
    REQUIRE(has_any_filament_substituted(e->stats()));
}

TEST_CASE("Custom filament with no preset match substitutes and succeeds (filename divergence)", "[integration][filament]")
{
    // Fixture name: "自定义的耗材和厂商都是test...切片失败FILAMENT_ROLLBACK_FAILED".
    // MEASURED: substituted to official preset; slices successfully (exit 0).
    // Same filename/measured divergence as above — documented, not hidden.
    EngineRun e;
    testutil::run_engine_on(
        e, std::string(ORCA_TEST_FIXTURE_DIR) + "/filament/custom_no_match_fail.3mf",
        testutil::tmp_base("filament_custom"));
    REQUIRE(e->stats().success);
    REQUIRE(e->exit_code() == 0);
    REQUIRE(has_any_filament_substituted(e->stats()));
}
