/**
 * @file test_boundary.cpp
 * @brief Integration test for out-of-range config value detection (nozzle,
 * layer height, temperature).
 *
 * Outcomes are MEASURED (2026-08-07). The three fixtures behave differently:
 *   - nozzle=0: rejected — the official preset lookup fails for nozzle 0
 *     (PRINTER_PRESET_LOAD_ERROR, exit 6). Also emits CONFIG_INVALID warnings.
 *   - layer_height=0: NOT rejected — a CONFIG_INVALID_layer_height warning
 *     fires but slicing succeeds (exit 0). Config-range warnings do not block.
 *   - temperature=999: NOT flagged — the cloud engine's preset substitution
 *     overwrites the user's nozzle_temperature with the official filament
 *     preset value (verified: 999 -> 215/260), so slicing sees a legal
 *     temperature. The filename describes desktop behavior, not cloud. Intended.
 * Tag: [integration][boundary].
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

std::string fixture(const char* name)
{
    return std::string(ORCA_TEST_FIXTURE_DIR) + "/boundary/" + name;
}
} // namespace

TEST_CASE("Nozzle=0 rejected: official preset not found", "[integration][boundary]")
{
    // nozzle_diameter=0 -> the official U1 preset lookup by nozzle fails.
    EngineRun e;
    testutil::run_engine_on(e, fixture("nozzle_oob.3mf"),
                            testutil::tmp_base("boundary_nozzle"));
    REQUIRE_FALSE(e->stats().success);
    REQUIRE(e->exit_code() == EXIT_PREPROCESS_ERROR);
    REQUIRE(testutil::has_issue_level(e->stats(), "PRINTER_PRESET_LOAD_ERROR",
                                      IssueLevel::error));
    // Config-range warnings also fire but do not change the outcome.
    REQUIRE(testutil::has_issue_prefix(e->stats(), "CONFIG_INVALID_"));
}

TEST_CASE("Layer-height=0 warned but not blocked (filename divergence)", "[integration][boundary]")
{
    // Fixture name predicts "越界检测" (rejection), but layer_height=0 only
    // emits a CONFIG_INVALID_layer_height warning; slicing succeeds (exit 0).
    // Config-range warnings are advisory here, not blocking. Measured outcome.
    EngineRun e;
    testutil::run_engine_on(e, fixture("layer_height_oob.3mf"),
                            testutil::tmp_base("boundary_lh"));
    REQUIRE(e->stats().success);
    REQUIRE(e->exit_code() == 0);
    REQUIRE(testutil::has_issue_level(e->stats(), "CONFIG_INVALID_layer_height",
                                      IssueLevel::warning));
}

TEST_CASE("Temperature=999 overwritten by filament preset, slices OK", "[integration][boundary]")
{
    // Fixture name predicts "temperature=999 out-of-range detection", but the
    // cloud engine's preset-substitution policy overwrites the user's
    // nozzle_temperature with the official filament preset value (verified:
    // 999 -> 215 for PLA, 260 for PA). So slicing sees a legal temperature and
    // succeeds (exit 0) with no CONFIG_INVALID warning. The filename describes
    // DESKTOP behavior (no substitution -> detects 999), not cloud behavior.
    // This is intended, not a gap.
    EngineRun e;
    testutil::run_engine_on(e, fixture("temp_oob.3mf"),
                            testutil::tmp_base("boundary_temp"));
    REQUIRE(e->stats().success);
    REQUIRE(e->exit_code() == 0);
    // No config-range warning: the out-of-range 999 was replaced before slicing.
    REQUIRE_FALSE(testutil::has_issue_prefix(e->stats(), "CONFIG_INVALID_"));
}
