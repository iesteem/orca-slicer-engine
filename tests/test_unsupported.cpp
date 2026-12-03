/**
 * @file test_unsupported.cpp
 * @brief Integration test for unsupported-feature rejection.
 *
 * Two cases (measured 2026-08-07):
 *   - Print-by-object on a fixture that would collide: rejected with
 *     PRINT_BY_OBJECT_CAUTION error, exit 6.
 *   - Variable layer height with organic supports: rejected with
 *     ORGANIC_SUPPORT_VARIABLE_LAYER_HEIGHT error, exit 7 (postprocess).
 * Tag: [integration][unsupported].
 */

#include <catch_amalgamated.hpp>

#include <string>

#include "Types.hpp"                   // IssueLevel, EXIT_PREPROCESS_ERROR, EXIT_POSTPROCESS_ERROR
#include "SliceEngine.hpp"
#include "TestEngineRun.hpp"
#include "TestHelpers.hpp"

namespace {

EngineRun run_on(const std::string& input_file, const char* tag)
{
    const std::string base = testutil::tmp_base(std::string("uns_") + tag);
    EngineRun r;
    testutil::run_engine_on(r, input_file, base);
    return r;
}
} // namespace

TEST_CASE("Print-by-object collision rejected", "[integration][unsupported]")
{
    auto e = run_on(std::string(ORCA_TEST_FIXTURE_DIR) + "/unsupported/print_sequential_fail.3mf", "pbo");
    REQUIRE_FALSE(e->stats().success);
    REQUIRE(e->exit_code() == EXIT_PREPROCESS_ERROR);
    REQUIRE(testutil::has_issue_error(e->stats(), "PRINT_BY_OBJECT_CAUTION"));
}

TEST_CASE("Variable layer height with organic supports rejected", "[integration][unsupported]")
{
    // Small in-repo fixture (24KB, replaces the former ~40MB external-pool one
    // that SKIPped without the pool). Variable layer height + organic support
    // → blocking ORGANIC_SUPPORT_VARIABLE_LAYER_HEIGHT. This fixture trips the
    // check during validation (EXIT_PREPROCESS_ERROR = 6), not post-processing
    // like the old external one — pinned to measured behavior.
    auto e = run_on(std::string(ORCA_TEST_FIXTURE_DIR) + "/unsupported/variable_layer_organic_support.3mf", "vlh");
    REQUIRE_FALSE(e->stats().success);
    REQUIRE(e->exit_code() == EXIT_PREPROCESS_ERROR);
    REQUIRE(testutil::has_issue_error(e->stats(), "ORGANIC_SUPPORT_VARIABLE_LAYER_HEIGHT"));
}
