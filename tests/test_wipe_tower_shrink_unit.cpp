// Unit tests for src/WipeTowerShrink.hpp (lightweight engine-tests target,
// no libslic3r). Numeric examples use hand-computable geometry modelled on
// the 2026-11-18 salamander forensics (U1 bed [0.5,1]-[270.5,271], tower
// origin y=114.518, real footprint including brim/cone ring).

#include <catch_amalgamated.hpp>

#include "WipeTowerShrink.hpp"

using orca::BedBox;
using orca::check_tower_footprint;
using orca::plan_wipe_tower_shrink;
using orca::ShrinkInputs;
using orca::TowerFootprint;

// Catch2 v3 has both Catch::Approx (class) and Catch::Matchers::Approx
// (function); an unqualified Approx is ambiguous, so alias the class.
using Catch::Approx;

namespace {

// U1 printable area bbox (plate-local).
BedBox u1_bed() { return BedBox{0.5, 270.5, 1.0, 271.0}; }

} // namespace

TEST_CASE("check_tower_footprint: fully inside bed", "[wipe_tower_shrink]")
{
    TowerFootprint fp{37.0, 247.0, 114.518, 213.730};
    auto o = check_tower_footprint(fp, u1_bed());
    CHECK(!o.any());
    CHECK(o.far_y == 0.0);
    CHECK(o.near_y == 0.0);
    CHECK(o.width_x == 0.0);
}

TEST_CASE("check_tower_footprint: depth-direction overflow", "[wipe_tower_shrink]")
{
    // Salamander-type: tower far edge 6.5 mm beyond bed max-Y, X inside.
    TowerFootprint fp{37.0, 247.0, 114.518, 277.518};
    auto o = check_tower_footprint(fp, u1_bed());
    CHECK(o.any());
    CHECK(o.far_y == Approx(6.518));
    CHECK(o.near_y == 0.0);
    CHECK(o.width_x == 0.0);
}

TEST_CASE("check_tower_footprint: near-side brim dip (Sonic type)", "[wipe_tower_shrink]")
{
    // Tower body in bed, brim dips 0.013 mm below bed min-Y.
    TowerFootprint fp{13.0, 60.0, 0.987, 59.555};
    auto o = check_tower_footprint(fp, u1_bed());
    CHECK(o.any());
    CHECK(o.near_y == Approx(0.013));
    CHECK(o.far_y == 0.0);
    CHECK(o.width_x == 0.0);
}

TEST_CASE("check_tower_footprint: width overflow", "[wipe_tower_shrink]")
{
    TowerFootprint fp{37.0, 272.0, 114.518, 220.0};
    auto o = check_tower_footprint(fp, u1_bed());
    CHECK(o.any());
    CHECK(o.width_x == Approx(1.5));
    CHECK(o.far_y == 0.0);
    CHECK(o.near_y == 0.0);
}

TEST_CASE("check_tower_footprint: mixed far + near overflow reported separately", "[wipe_tower_shrink]")
{
    TowerFootprint fp{37.0, 247.0, 0.5, 277.518};
    auto o = check_tower_footprint(fp, u1_bed());
    CHECK(o.far_y == Approx(6.518));
    CHECK(o.near_y == Approx(0.5));
}

TEST_CASE("plan: no overflow returns infeasible and untouched values", "[wipe_tower_shrink]")
{
    TowerFootprint fp{37.0, 247.0, 114.518, 213.730};
    ShrinkInputs in;
    in.minimal_purges = {50.0, 50.0};
    in.prime_volume   = 15.0;
    auto p = plan_wipe_tower_shrink(fp, u1_bed(), in);
    CHECK(!p.feasible);
    CHECK(p.minimal_purges == std::vector<double>{50.0, 50.0});
    CHECK(p.prime_volume == 15.0);
}

TEST_CASE("plan: spacing >100% alone can cover the overflow", "[wipe_tower_shrink]")
{
    // span=163, budget=271-0.5-114.518=155.982. Spacing 120 -> projected
    // span 163*100/120=135.833 < budget, so f_vol clamps to 1.0 and no
    // volume key is touched; feasible via the spacing knob alone.
    TowerFootprint fp{37.0, 247.0, 114.518, 277.518};
    ShrinkInputs in;
    in.minimal_purges   = {50.0, 50.0};
    in.prime_volume     = 15.0;
    in.extra_spacing_pct = 120.0;
    auto p = plan_wipe_tower_shrink(fp, u1_bed(), in);
    CHECK(p.feasible);
    CHECK(p.used_spacing);
    CHECK(p.extra_spacing_pct == 100.0);
    CHECK(p.volume_scale == 1.0);
    CHECK(p.minimal_purges == std::vector<double>{50.0, 50.0});
    CHECK(p.prime_volume == 15.0);
    CHECK(!p.floored);
}

TEST_CASE("plan: spacing 100% -> volume keys scale by span budget", "[wipe_tower_shrink]")
{
    // span=163, budget=155.982 -> f~0.9569  purge 50 -> 47.9853...
    TowerFootprint fp{37.0, 247.0, 114.518, 277.518};
    ShrinkInputs in;
    in.minimal_purges = {50.0, 50.0};
    in.prime_volume   = 15.0; // below upstream default 45: floor = original -> cannot shrink
    auto p = plan_wipe_tower_shrink(fp, u1_bed(), in);
    CHECK(p.feasible);
    CHECK(!p.used_spacing);
    const double f = 155.982 / 163.0; // 271 - 0.5(margin) - 114.518
    CHECK(p.volume_scale == Approx(f));
    CHECK(p.minimal_purges[0] == Approx(50.0 * f));
    // prime 15 would scale to 14.39 but its floor is min(15,45)=15.
    CHECK(p.prime_volume == 15.0);
    CHECK(p.floored);
}

TEST_CASE("plan: spacing 103% -> both knobs move", "[wipe_tower_shrink]")
{
    // projected span = 163*100/103 = 158.252; f_vol = 156.432/158.252 = 0.9885...
    TowerFootprint fp{37.0, 247.0, 114.518, 277.518};
    ShrinkInputs in;
    in.minimal_purges   = {50.0, 50.0};
    in.prime_volume     = 60.0;
    in.extra_spacing_pct = 103.0;
    in.flush_matrix     = {0.0, 200.0, 200.0, 0.0};
    auto p = plan_wipe_tower_shrink(fp, u1_bed(), in);
    CHECK(p.feasible);
    CHECK(p.used_spacing);
    CHECK(p.extra_spacing_pct == 100.0);
    const double f = 155.982 / (163.0 * 100.0 / 103.0);
    CHECK(p.volume_scale == Approx(f));
    CHECK(p.minimal_purges[0] == Approx(50.0 * f));
    CHECK(p.prime_volume == Approx(60.0 * f));
    CHECK(p.flush_matrix[1] == Approx(200.0 * f));
    CHECK(p.flush_matrix[0] == 0.0); // zero entries stay zero
    CHECK(!p.floored);
}

TEST_CASE("plan: volume floor clamps extreme shrink", "[wipe_tower_shrink]")
{
    // Huge depth overflow: span=485.482, budget=156.432 -> f=0.3222...;
    // purge 50 -> 16.11 (> floor 15, not floored); purge 20 -> 6.44 clamps to 15.
    TowerFootprint fp{37.0, 247.0, 114.518, 600.0};
    ShrinkInputs in;
    in.minimal_purges = {50.0, 20.0};
    in.prime_volume   = 100.0;
    auto p = plan_wipe_tower_shrink(fp, u1_bed(), in);
    CHECK(p.feasible);
    CHECK(p.floored);
    const double f = 155.982 / 485.482;
    CHECK(p.minimal_purges[0] == Approx(50.0 * f));
    CHECK(p.minimal_purges[1] == 15.0); // clamped at upstream default
    CHECK(p.prime_volume == 45.0);      // 100*f=32.2 clamps at upstream default 45
}

TEST_CASE("plan: originals below defaults never move (no raise, no shrink)", "[wipe_tower_shrink]")
{
    // purge 10 (below default 15) and prime 30 (below default 45) with an
    // overflow only spacing can address; spacing already 100 -> infeasible.
    TowerFootprint fp{37.0, 247.0, 114.518, 277.518};
    ShrinkInputs in;
    in.minimal_purges = {10.0, 10.0};
    in.prime_volume   = 30.0;
    auto p = plan_wipe_tower_shrink(fp, u1_bed(), in);
    CHECK(!p.feasible);
    CHECK(p.minimal_purges == std::vector<double>{10.0, 10.0});
    CHECK(p.prime_volume == 30.0);
}

TEST_CASE("plan: near-side dip is out of scope even with depth overflow", "[wipe_tower_shrink]")
{
    TowerFootprint fp{37.0, 247.0, 0.987, 277.518};
    ShrinkInputs in;
    in.minimal_purges = {50.0};
    in.prime_volume   = 100.0;
    auto p = plan_wipe_tower_shrink(fp, u1_bed(), in);
    CHECK(!p.feasible);
    CHECK(p.minimal_purges == std::vector<double>{50.0});
    CHECK(p.prime_volume == 100.0);
}

TEST_CASE("plan: width overflow is out of scope", "[wipe_tower_shrink]")
{
    TowerFootprint fp{37.0, 272.0, 114.518, 277.518};
    ShrinkInputs in;
    in.minimal_purges = {50.0};
    in.prime_volume   = 100.0;
    auto p = plan_wipe_tower_shrink(fp, u1_bed(), in);
    CHECK(!p.feasible);
}

TEST_CASE("plan: tower origin beyond bed max-Y is infeasible (position problem)", "[wipe_tower_shrink]")
{
    // min_y=275 > bed max 271: even zero depth cannot fit; no knob can help.
    TowerFootprint fp{37.0, 247.0, 275.0, 300.0};
    ShrinkInputs in;
    in.minimal_purges = {50.0};
    in.prime_volume   = 100.0;
    auto p = plan_wipe_tower_shrink(fp, u1_bed(), in);
    CHECK(!p.feasible);
}

TEST_CASE("plan: overflow within the safety-margin band still plans a shrink", "[wipe_tower_shrink]")
{
    // far edge 271.03 (0.03 beyond max-Y, above eps): budget targets
    // 270.95, so a small but real scale is planned.
    TowerFootprint fp{37.0, 247.0, 114.518, 271.03};
    ShrinkInputs in;
    in.minimal_purges = {50.0};
    in.prime_volume   = 100.0;
    auto p = plan_wipe_tower_shrink(fp, u1_bed(), in);
    CHECK(p.feasible);
    const double f = (271.0 - orca::kTowerShrinkSafetyMargin - 114.518) / (271.03 - 114.518);
    CHECK(p.volume_scale == Approx(f));
}
