/**
 * @file test_wipe_tower_shrink.cpp
 * @brief Integration test: depth-direction wipe-tower overflow is auto-shrunk
 * to fit the bed (WIPE_TOWER_SHRUNK warning, rc=0) instead of being rejected
 * rc=7 at post-processing.
 *
 * Background (2026-11-18, memory salamander-24169-tower-outside-preset-drift
 * + docs/precedents/wipe-tower-position-clamp.md P-08 family): the engine
 * trusts the 3MF tower position/depth; a tower whose real first-layer
 * footprint (brim + cone base included) exceeds the bed used to die rc=7
 * TOOLPATH_OUTSIDE. apply_wipe_tower_shrink (between run_slicing and
 * export_gcode) now measures Print::first_layer_wipe_tower_corners against
 * the printable area and, when ONLY the depth direction overflows, scales
 * the flush knobs (extra_spacing -> 100% first, then volumes floored at
 * upstream defaults 15/45 mm3) and re-plans (psWipeTower/psSkirtBrim only —
 * objects are not re-sliced).
 *
 * Level contract: the shrink note is a WARNING on a successful plate, NOT a
 * serious_warning — this engine's assemble_plate_stats counts
 * serious_warning into plate_has_error (rc=6), and the product decision is
 * "shrunk tower still delivers".
 *
 * Fixture: wipe_tower_shrink_prime_overflow.3mf (derived from the P-08
 * production file 2c242c10f0e4b521.3mf; prime_volume 30->200,
 * wipe_tower_y 244.697->220). The unmodified parent (all knobs floored,
 * 0.21 mm position-bound overflow) stays rc=7 — pinned by the e2e suite's
 * Case 9, not here.
 *
 * Tag: [integration][wipe_tower].
 */

#include <catch_amalgamated.hpp>

#include <string>

#include <boost/filesystem.hpp>

#include "Types.hpp"                   // IssueLevel, EXIT_OK
#include "SliceEngine.hpp"
#include "TestEngineRun.hpp"
#include "TestHelpers.hpp"

namespace {

// Run helper that also hands back the expected artifact path. The base is
// process-unique, so a cross-process leftover cannot exist; the pre-clean only
// keeps the path clean if the case is re-executed in-process (an occupied path
// would silently relocate the output, P-17 trap).
struct ShrinkRun
{
    EngineRun run;      // destruction order: engine before temp_files
    std::string base;   // process-unique base, also the source of output_file
    std::string output_file;
};

ShrinkRun run_on(const std::string& input_file, const char* tag)
{
    ShrinkRun r;
    r.base = testutil::tmp_base(std::string("wipetowershrink_") + tag);
    r.output_file = r.base + ".gcode.3mf";

    boost::system::error_code ec;
    boost::filesystem::remove(r.output_file, ec);
    boost::filesystem::remove(r.base + ".json", ec);
    boost::filesystem::remove(r.base + ".log", ec);

    testutil::run_engine_on(r.run, input_file, r.base);
    return r;
}

} // namespace

TEST_CASE("Depth-direction tower overflow is auto-shrunk: rc=0 + WIPE_TOWER_SHRUNK warning",
          "[integration][wipe_tower][ok]")
{
    auto e = run_on(std::string(ORCA_TEST_FIXTURE_DIR) + "/wipe_tower_shrink_prime_overflow.3mf",
                    "prime_overflow");

    // Delivery-success shape: rc=0, JSON success, packaged output exists.
    REQUIRE(e.run->stats().success);
    REQUIRE(e.run->exit_code() == EXIT_OK);
    REQUIRE(e.run->exit_code() == 0);
    REQUIRE(e.run->stats().exit_code == 0);
    REQUIRE(boost::filesystem::exists(e.output_file));

    REQUIRE(e.run->stats().plates.size() == 1);
    const auto& p = e.run->stats().plates[0];
    REQUIRE(p.success);

    // Exactly one WIPE_TOWER_SHRUNK, at WARNING level on the successful
    // plate. serious_warning would flip the plate to failed (rc=6) — the
    // exact regression this pins (first implementation made that mistake).
    int shrunk_notes = 0;
    for (const auto& iss : p.issues)
    {
        if (iss.code == "WIPE_TOWER_SHRUNK")
        {
            ++shrunk_notes;
            REQUIRE(iss.level == IssueLevel::warning);
            REQUIRE(iss.object_name == "wipe_tower");
            // The note must be honest about the reduction (no silent fix):
            // names the knob and the before -> after values.
            REQUIRE(iss.message.find("prime_volume 200.0 ->") != std::string::npos);
            REQUIRE(iss.message.find("automatically shrunk") != std::string::npos);
        }
    }
    REQUIRE(shrunk_notes == 1);

    // The rc=7 path it replaced must NOT have fired: no outside, no
    // conflict, and no error/serious_warning anywhere on the plate.
    for (const auto& iss : p.issues)
    {
        REQUIRE(iss.code != "TOOLPATH_OUTSIDE");
        REQUIRE(iss.code != "TOOLPATH_CONFLICT");
        REQUIRE(iss.level != IssueLevel::error);
        REQUIRE(iss.level != IssueLevel::serious_warning);
    }

    // Success path owns a real ~8.5 MB artifact at a per-process-unique path:
    // remove it (+ json/log siblings) or every suite run adds files nothing
    // can ever reclaim (review 2026-12-02).
    boost::system::error_code ec;
    boost::filesystem::remove(e.output_file, ec);
    boost::filesystem::remove(e.base + ".json", ec);
    boost::filesystem::remove(e.base + ".log", ec);
}
