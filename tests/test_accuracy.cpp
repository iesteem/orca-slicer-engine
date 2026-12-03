/**
 * @file test_accuracy.cpp
 * @brief Regression baseline: complex multi-color AMS models slice correctly.
 *
 * These fixtures are not tied to a specific bug; they assert the engine
 * produces successful output on real-world multi-plate / multi-extruder models
 * with the expected per-plate extruder set, so a regression that breaks
 * multi-color slicing surfaces here.
 *
 * Outcomes measured 2026-08-07: the four fixtures exercised below slice
 * successfully (exit 0), no error/serious_warning issues, with extruder sets
 * matching each model's color structure. (The unused pen_holder.3mf was
 * removed with the other zero-reference fixtures on 2026-12-02.)
 * Tag: [integration][accuracy].
 */

#include <catch_amalgamated.hpp>

#include <memory>
#include <set>
#include <string>
#include <vector>

#include "libslic3r/Utils.hpp"

#include "Types.hpp"
#include "SliceEngine.hpp"
#include "TestEngineRun.hpp"
#include "TestHelpers.hpp"

namespace {

std::set<int> used_extruders(const SliceOutputStats::PlateStats& ps)
{
    std::set<int> s;
    for (const auto& kv : ps.filament_used_g) s.insert(kv.first);
    return s;
}

// Baseline contract: success, no error/serious_warning, non-zero filament.
void assert_healthy(const SliceEngine& e)
{
    REQUIRE(e.stats().success);
    REQUIRE(e.exit_code() == 0);
    REQUIRE_FALSE(e.stats().plates.empty());
    bool any_error = false;
    for (const auto& iss : e.stats().issues)
        if (iss.level == IssueLevel::error || iss.level == IssueLevel::serious_warning)
            any_error = true;
    REQUIRE_FALSE(any_error);
    for (const auto& ps : e.stats().plates)
    {
        REQUIRE(ps.success);
        REQUIRE(ps.total_filament_g > 0.0);
    }
}

std::string fixture(const char* name)
{
    return std::string(ORCA_TEST_FIXTURE_DIR) + "/accuracy/" + name;
}
} // namespace

TEST_CASE("Single-color models slice correctly", "[integration][accuracy]")
{
    EngineRun bug;
    testutil::run_engine_on(bug, fixture("bug_hotel.3mf"),
                            testutil::tmp_base("accuracy_bug"));
    assert_healthy(*bug);
    REQUIRE(used_extruders(bug->stats().plates[0]) == std::set<int>{0});

    EngineRun hinge;
    testutil::run_engine_on(hinge, fixture("bistable_hinge.3mf"),
                            testutil::tmp_base("accuracy_hinge"));
    assert_healthy(*hinge);
    REQUIRE(used_extruders(hinge->stats().plates[0]) == std::set<int>{0});
}

TEST_CASE("Multi-plate model: per-plate extruder sets correct", "[integration][accuracy]")
{
    // bird_house: 3 plates — single(0), single(1), dual(0,1).
    EngineRun e;
    testutil::run_engine_on(e, fixture("bird_house.3mf"),
                            testutil::tmp_base("accuracy_bird"));
    assert_healthy(*e);
    REQUIRE(e->stats().plates.size() == 3);
    REQUIRE(used_extruders(e->stats().plates[0]) == std::set<int>{0});
    REQUIRE(used_extruders(e->stats().plates[1]) == std::set<int>{1});
    REQUIRE(used_extruders(e->stats().plates[2]) == std::set<int>{0, 1});
}

TEST_CASE("Multi-color AMS plate slices correctly", "[integration][accuracy]")
{
    // plant_pot: plate 1 uses three extruders (0,1,2) — a real AMS multi-color plate.
    EngineRun e;
    testutil::run_engine_on(e, fixture("plant_pot.3mf"),
                            testutil::tmp_base("accuracy_plant"));
    assert_healthy(*e);
    REQUIRE(e->stats().plates.size() == 2);
    REQUIRE(used_extruders(e->stats().plates[1]) == std::set<int>({0, 1, 2}));
}
