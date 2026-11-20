#pragma once

// Wipe-tower footprint overflow check + auto-shrink planning (WIPE_TOWER_SHRUNK).
//
// Design record (cpp-feature-design-prerequisites harness):
//   Responsibility: "Given the tower's measured first-layer footprint and the
//   printable bed box, decide whether a depth-direction overflow is shrinkable
//   and compute scaled flush-volume config values that fit the bed."
//   Classification: stateless policy (pure free functions, no libslic3r deps)
//   so the lightweight engine-tests target can unit-test it — same pattern as
//   BuildVolumeClassify.hpp. Failure modes: non-shrinkable overflow kinds or a
//   degenerate footprint return ShrinkPlan{feasible=false}; floors are
//   surfaced via ShrinkPlan::floored so the caller reports honestly.
//
// Decision context (2026-11-18, memory salamander-24169-tower-outside-preset-
// drift + docs/precedents/wipe-tower-position-clamp.md P-08 family): the
// engine trusts the 3MF tower position/depth; a tower whose real footprint
// (brim + cone base included) exceeds the bed used to be rejected rc=7 only
// at post-processing. This planner enables an in-engine gate that re-plans
// the tower with reduced volumes instead. Scope decided by the user:
//   - ONLY the depth-direction overflow (tower far edge beyond bed max-Y in
//     tower-local frame) is shrinkable. Near-side brim dip, width overflow,
//     rotated towers and tower/object CONFLICT stay on the rc=7 path.
//   - Volume floors are the upstream defaults: minimal purge 15 mm³,
//     prime volume 45 mm³. A 3MF value already below a floor is never
//     raised (effective floor = min(original, default)).
//
// Depth model backing the scale math (fork WipeTower2, non-SEMM path):
// per-toolchange volume = max(prime_volume, minimal_purge[j]) (Print.cpp
// override), depth = ceil(len/width)*perimeter_width*extra_spacing_wipe with
// len ∝ volume (WipeTower2.cpp get_wipe_depth) — depth is affine-linear in
// volume, so a uniform scale on the volume keys scales the tower far edge
// proportionally (± ceil-line quantization, absorbed by the safety margin).
// flush_volumes_matrix only feeds the tower in the SEMM+purge_in_prime_tower
// path, but is scaled with the same factor for consistency when present.

#include <algorithm>
#include <vector>

namespace orca {

// Parity with libslic3r EPSILON / BuildVolume::SceneEpsilon (1e-4) and
// BuildVolumeClassify.hpp kSceneEpsilon.
inline constexpr double kTowerEpsilon = 1e-4;

// Safety margin (mm) subtracted from the depth budget so ceil-line
// quantization and the sub-linear depth response cannot leave the re-planned
// tower right at the bed edge. 0.5 mm: depth is quantized to whole
// perimeter-width lines (~0.4 mm), so anything smaller can be eaten by a
// single extra line between iterations.
inline constexpr double kTowerShrinkSafetyMargin = 0.5;

// Upstream defaults (PrintConfig.cpp): filament_minimal_purge_on_wipe_tower
// = 15 mm³, prime_volume = 45 mm³. Product decision 2026-11-18: never shrink
// below these.
inline constexpr double kFloorMinimalPurge = 15.0;
inline constexpr double kFloorPrimeVolume  = 45.0;

struct TowerFootprint
{
    // Axis-aligned bbox of the tower's first-layer corner polygon (the fork's
    // Print::first_layer_wipe_tower_corners: tower rect + stabilization-cone
    // ring, brim included), in PLATE-LOCAL mm — the caller subtracts the
    // plate origin before calling (same frame as m_config printable_area).
    double min_x = 0.0, max_x = 0.0, min_y = 0.0, max_y = 0.0;
};

struct BedBox
{
    // Axis-aligned bbox of the printable area polygon, plate-local mm.
    double min_x = 0.0, max_x = 0.0, min_y = 0.0, max_y = 0.0;
};

struct FootprintOverflow
{
    // All values > 0 mean "outside by this many mm" (0 = inside/within eps).
    double far_y   = 0.0; // tower far edge above bed max-Y  (depth direction — shrinkable)
    double near_y  = 0.0; // tower near edge below bed min-Y (brim dip — NOT shrinkable here)
    double width_x = 0.0; // either X side outside            (width is prime_tower_width — NOT shrinkable here)

    bool any() const { return far_y > kTowerEpsilon || near_y > kTowerEpsilon || width_x > kTowerEpsilon; }
};

// Classify the footprint against the bed. Pure; no exceptions.
inline FootprintOverflow check_tower_footprint(const TowerFootprint& fp, const BedBox& bed)
{
    FootprintOverflow o;
    if (fp.max_y > bed.max_y + kTowerEpsilon) o.far_y = fp.max_y - bed.max_y;
    if (fp.min_y < bed.min_y - kTowerEpsilon) o.near_y = bed.min_y - fp.min_y;
    if (fp.min_x < bed.min_x - kTowerEpsilon || fp.max_x > bed.max_x + kTowerEpsilon)
        o.width_x = std::max(bed.min_x - fp.min_x, fp.max_x - bed.max_x);
    return o;
}

// Current values of the knobs the planner may scale, read from the effective
// (post-substitution) config that just produced the overflowing tower.
struct ShrinkInputs
{
    std::vector<double> minimal_purges;    // filament_minimal_purge_on_wipe_tower, per slot
    double              prime_volume     = 0.0;
    double              extra_spacing_pct = 100.0; // wipe_tower_extra_spacing, percent (120 == 120%)
    std::vector<double> flush_matrix;     // flush_volumes_matrix flat (may be empty)
    // Effective per-toolchange volume driving tower depth in the non-SEMM
    // path: max(prime_volume, max(minimal_purges)). Used only when a learned
    // SpanModel is supplied; 0 disables model-based scaling.
    double driver_volume = 0.0;
};

// Learned affine depth model span = slope * driver_volume + offset, fitted
// by the caller (secant method) from consecutive (driver_volume, span)
// measurements. Depth is NOT purely proportional to volume — walls, brim,
// the stabilization-cone ring and first-layer recomputation contribute a
// volume-independent component — so a proportional planner systematically
// under-shrinks. slope <= 0 means "no model" (pure proportional fallback).
struct SpanModel
{
    double slope  = 0.0;
    double offset = 0.0;
    bool   valid() const { return slope > kTowerEpsilon; }
};

struct ShrinkPlan
{
    bool feasible = false; // false: overflow kind not shrinkable, or no knob can move
    // New knob values (entries that were not scaled keep their input value).
    std::vector<double> minimal_purges;
    double              prime_volume      = 0.0;
    double              extra_spacing_pct = 100.0;
    std::vector<double> flush_matrix;
    // Diagnostics for logging / the WIPE_TOWER_SHRUNK issue message.
    double volume_scale = 1.0;   // uniform volume scale applied before floors
    bool   used_spacing = false; // extra_spacing was reduced to 100%
    bool   floored      = false; // at least one volume key hit its floor
};

// Plan a shrink so the tower far edge fits the bed. Only depth-direction
// overflow is addressed (user decision 2026-11-18); any other overflow kind
// returns feasible=false with inputs echoed back untouched. The near edge
// (tower-origin side) is position-fixed, so the required scale applies to the
// depth span (max_y - min_y), targeting far edge = bed.max_y - safety margin.
//
// Knob order: (1) extra_spacing > 100% -> 100% (near-zero quality cost);
// (2) volume keys scaled by the remaining factor, floored as described above.
// The volume factor comes from the learned SpanModel when supplied (secant
// iteration on driver_volume), else from the proportional assumption
// f = budget / span. feasible=true iff at least one knob actually changed.
inline ShrinkPlan plan_wipe_tower_shrink(const TowerFootprint& fp, const BedBox& bed, const ShrinkInputs& in,
                                         const SpanModel& model = {})
{
    ShrinkPlan plan;
    plan.minimal_purges    = in.minimal_purges;
    plan.prime_volume      = in.prime_volume;
    plan.extra_spacing_pct = in.extra_spacing_pct;
    plan.flush_matrix      = in.flush_matrix;

    const FootprintOverflow o = check_tower_footprint(fp, bed);
    if (!(o.far_y > kTowerEpsilon))               // no depth overflow
        return plan;
    if (o.near_y > kTowerEpsilon || o.width_x > kTowerEpsilon) // out of scope kinds present
        return plan;

    const double span = fp.max_y - fp.min_y;
    if (span <= kTowerEpsilon)
        return plan; // degenerate footprint; nothing to scale

    const double budget = (bed.max_y - kTowerShrinkSafetyMargin) - fp.min_y; // allowed span
    if (budget <= kTowerEpsilon)
        return plan; // even a zero-depth tower would not fit; position problem

    // Knob 1: extra spacing -> 100%. depth ∝ volume × spacing, so spacing
    // reduction shrinks the span by (100 / original_pct).
    if (in.extra_spacing_pct > 100.0 + kTowerEpsilon)
    {
        plan.extra_spacing_pct = 100.0;
        plan.used_spacing      = true;
    }
    const double projected_span =
        plan.used_spacing ? span * (100.0 / std::max(in.extra_spacing_pct, 1.0)) : span;

    // Knob 2: uniform volume scale. Prefer the learned affine model (secant
    // on driver_volume — the response is sub-linear, so the proportional
    // guess over-estimates what a scale achieves); fall back to proportional
    // on the (spacing-reduced) span for the first attempt.
    double f = 0.0;
    if (model.valid() && in.driver_volume > kTowerEpsilon)
    {
        const double v_target = (budget - model.offset) / model.slope;
        f = v_target / in.driver_volume;
    }
    else
    {
        f = budget / projected_span;
    }
    if (f > 1.0) f = 1.0;
    if (f < 0.0) f = 0.0; // unreachable target — floors will clamp to the minimum
    plan.volume_scale = f;

    bool moved = plan.used_spacing;

    for (double& v : plan.minimal_purges)
    {
        const double floor   = std::min(v, kFloorMinimalPurge); // never raise below-default originals
        const double scaled  = v * f;
        const double clamped = std::max(scaled, floor);
        if (clamped < v - kTowerEpsilon) moved = true;
        if (clamped > scaled + kTowerEpsilon) plan.floored = true;
        v = clamped;
    }

    {
        const double floor   = std::min(plan.prime_volume, kFloorPrimeVolume);
        const double scaled  = plan.prime_volume * f;
        const double clamped = std::max(scaled, floor);
        if (clamped < plan.prime_volume - kTowerEpsilon) moved = true;
        if (clamped > scaled + kTowerEpsilon) plan.floored = true;
        plan.prime_volume = clamped;
    }

    for (double& v : plan.flush_matrix)
    {
        // Matrix entries may legitimately be 0 (unused pairs); only shrink,
        // never raise.
        v = std::max(v * f, std::min(v, 0.0));
    }

    plan.feasible = moved;
    return plan;
}

} // namespace orca
