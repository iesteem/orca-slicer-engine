/**
 * @file test_print_sequence.cpp
 * @brief Integration test for print-sequence (by-layer vs by-object) handling.
 *
 * The U1 toolchanger cannot print by object safely — tool switches risk
 * colliding with printed parts. SliceEngine::check_print_by_object()
 * (src/SliceEngine.cpp) blocks any plate whose effective print_sequence
 * resolves to ByObject, after per-plate config overrides are applied on top
 * of the global (project-level) setting.
 *
 * Three outcome classes (measured 2026-09-09, matching fixture filenames):
 *   - Global by-object + single plate overriding to by-layer: the per-plate
 *     override wins, slicing succeeds: exit 0.
 *   - Global by-layer + single plate declaring by-object: blocked at
 *     validation, PRINT_BY_OBJECT_CAUTION error, exit 6 (preprocess).
 *   - Two plates, one blocked and one by-layer: the by-layer plate slices
 *     but the job fails overall (all-or-nothing packaging), exit 6.
 * Tag: [integration][seq].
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
    return std::string(ORCA_TEST_FIXTURE_DIR) + "/print_sequence/" + name;
}
} // namespace

// --- Success: per-plate by-layer override beats global by-object. ----------

TEST_CASE("Global by-object with plate by-layer override slices OK", "[integration][seq]")
{
    EngineRun e;
    testutil::run_engine_on(e, fixture("global_by_object_plate_by_layer_ok.3mf"),
                            testutil::tmp_base("print_sequence_gobj_pl"));
    REQUIRE(e->stats().success);
    REQUIRE(e->exit_code() == 0);
    REQUIRE_FALSE(testutil::has_issue_error(e->stats(), "PRINT_BY_OBJECT_CAUTION"));
}

// --- Failure: plate declares by-object under global by-layer. --------------

TEST_CASE("Plate by-object under global by-layer is blocked", "[integration][seq]")
{
    EngineRun e;
    testutil::run_engine_on(e, fixture("global_by_layer_plate_by_object_fail.3mf"),
                            testutil::tmp_base("print_sequence_glyr_pobj"));
    REQUIRE_FALSE(e->stats().success);
    REQUIRE(e->any_error());
    REQUIRE(e->exit_code() == EXIT_PREPROCESS_ERROR);
    // Internal plate ids are 0-based (JSON export adds 1).
    REQUIRE(testutil::has_plate_issue(e->stats(), /*plate_id=*/0, "PRINT_BY_OBJECT_CAUTION",
                                      IssueLevel::error));
}

// --- Partial failure: one blocked plate fails the whole job. ---------------

TEST_CASE("Mixed plates: by-object plate blocks, by-layer plate slices", "[integration][seq]")
{
    EngineRun e;
    testutil::run_engine_on(e, fixture("mixed_plates_partial_fail.3mf"),
                            testutil::tmp_base("print_sequence_mixed"));
    REQUIRE_FALSE(e->stats().success);
    REQUIRE(e->exit_code() == EXIT_PREPROCESS_ERROR);
    REQUIRE(testutil::has_plate_issue(e->stats(), /*plate_id=*/0, "PRINT_BY_OBJECT_CAUTION",
                                      IssueLevel::error));
    // Plate 2 (by-layer, internal id 1) still slices; only plate 1 is blocked.
    REQUIRE(e->stats().plates.size() == 2);
    REQUIRE_FALSE(e->stats().plates[0].success);
    REQUIRE(e->stats().plates[1].success);
}
