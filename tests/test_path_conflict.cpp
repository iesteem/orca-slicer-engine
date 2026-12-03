/**
 * @file test_path_conflict.cpp
 * @brief Integration test for toolpath-conflict detection.
 *
 * Drives the full run() on fixtures whose objects are too close / overlap in
 * a way that produces G-code path conflicts. All measured outcomes (2026-08-07):
 * slicing produces a plate (run_ok true) but the result is unusable —
 * EXIT_POSTPROCESS_ERROR (7), any_error, success=false, and a TOOLPATH_CONFLICT
 * issue at serious_warning level. This verifies the validate-classification
 * unit tests (test_validate_classify.cpp) hold end-to-end: the conflict is
 * surfaced AND blocks output.
 *
 * Tag: [integration][pathconflict].
 */

#include <catch_amalgamated.hpp>

#include <string>
#include <vector>

#include <boost/filesystem.hpp>

#include "Types.hpp"                   // IssueLevel, EXIT_POSTPROCESS_ERROR
#include "SliceEngine.hpp"
#include "TestEngineRun.hpp"
#include "TestHelpers.hpp"

namespace {

// Run full pipeline. output_base comes from the caller's testutil::tmp_base so
// concurrent test processes never share an artifact path.
EngineRun run_on(const std::string& input_file, const std::string& output_base)
{
    EngineRun r;
    testutil::run_engine_on(r, input_file, output_base);
    return r;
}

// The common path-conflict outcome: a plate is produced but marked unusable,
// a TOOLPATH_CONFLICT serious_warning fires, and the pipeline exits with
// postprocess error. Asserts all of these.
void assert_toolpath_conflict(const SliceEngine& e)
{
    // Slicing ran far enough to produce a plate, but the result is unusable.
    REQUIRE(e.any_error());
    REQUIRE(e.any_postprocess_warning());
    REQUIRE(e.exit_code() == EXIT_POSTPROCESS_ERROR);
    REQUIRE_FALSE(e.stats().success);

    // The conflict is surfaced as a serious_warning.
    REQUIRE(testutil::has_issue_level(e.stats(), "TOOLPATH_CONFLICT", IssueLevel::serious_warning));
}
} // namespace

TEST_CASE("Toolpath conflict (multi-plate) blocks output", "[integration][pathconflict]")
{
    auto e = run_on(std::string(ORCA_TEST_FIXTURE_DIR) + "/path_conflict/toolpath_conflict_fail.3mf",
                    testutil::tmp_base("pc_tp_fail"));
    assert_toolpath_conflict(*e);
    // This fixture also escalates print-by-object collisions to error.
    REQUIRE(testutil::has_issue_level(e->stats(), "PRINT_BY_OBJECT_CAUTION", IssueLevel::error));
}

TEST_CASE("Toolpath conflict (self-overlap) blocks output", "[integration][pathconflict]")
{
    auto e = run_on(std::string(ORCA_TEST_FIXTURE_DIR) + "/path_conflict/conflict_serious_warning_2.3mf",
                    testutil::tmp_base("pc_sw2"));
    assert_toolpath_conflict(*e);
}

TEST_CASE("Toolpath conflict (frame/side) blocks output", "[integration][pathconflict]")
{
    auto e = run_on(std::string(ORCA_TEST_FIXTURE_DIR) + "/path_conflict/conflict_trigger_warning.3mf",
                    testutil::tmp_base("pc_trig"));
    assert_toolpath_conflict(*e);
}

TEST_CASE("Toolpath conflict (too close, 168 layers) blocks output", "[integration][pathconflict]")
{
    auto e = run_on(std::string(ORCA_TEST_FIXTURE_DIR) + "/path_conflict/too_close_84_fail.3mf",
                    testutil::tmp_base("pc_close84"));
    assert_toolpath_conflict(*e);
}

// --- Spiral-lift near boundary: in-repo fixture (was external + SKIP). ------

TEST_CASE("Spiral-lift near boundary downgrades to warning, slices OK", "[integration][pathconflict]")
{
    // Small in-repo fixture (28KB, replaces the former ~85MB external-pool one
    // that SKIPped without the pool and was never verified end-to-end there).
    // Model sits within the 3.5mm spiral-lift clearance of the bed edge: the
    // serious_warning is downgraded to a plain warning and slicing succeeds.
    // Verified live 2026-08-21: exit 0, SPIRAL_LIFT_NEAR_BOUNDARY warning.
    auto e = run_on(std::string(ORCA_TEST_FIXTURE_DIR) + "/path_conflict/spiral_lift_near_boundary.3mf",
                    testutil::tmp_base("pc_spiral"));
    REQUIRE(e->stats().success);
    REQUIRE(e->exit_code() == 0);
    REQUIRE(testutil::has_issue_level(e->stats(), "SPIRAL_LIFT_NEAR_BOUNDARY", IssueLevel::warning));
}


// --- 514d: 10-plate real-world project, 2 plates conflict (serious_warning). ---
// Largest mixed-outcome sample: plates 4 and 6 carry object collisions
// (TOOLPATH_CONFLICT serious_warning -> plate fails), the other 8 slice
// cleanly. Guards the serious_warning -> plate-failure propagation on a
// multi-plate project where most plates succeed, plus all-or-nothing
// packaging. Existing conflict fixtures are single-plate / all-fail shapes.
TEST_CASE("10-plate project: 2 conflict plates fail, 8 clean siblings succeed", "[integration][pathconflict][multiplate]")
{
    const std::string base = testutil::tmp_base("pc_p514d");
    auto e = run_on(std::string(ORCA_TEST_FIXTURE_DIR) + "/path_conflict/multi_plate_conflict_514d.3mf", base);

    assert_toolpath_conflict(*e);

    // Exactly the two conflicting plates fail; the clean eight do not.
    REQUIRE(e->stats().plates.size() == 10);
    int failed = 0;
    for (const auto& p : e->stats().plates) {
        bool has_conflict = false;
        for (const auto& iss : p.issues)
            if (iss.code == "TOOLPATH_CONFLICT")
                has_conflict = true;
        REQUIRE(p.success == !has_conflict);
        if (has_conflict) ++failed;
    }
    REQUIRE(failed == 2);

    // All-or-nothing: no gcode.3mf despite 8 successful plates.
    REQUIRE_FALSE(boost::filesystem::exists(base + ".gcode.3mf"));
}
