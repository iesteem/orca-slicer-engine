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

#include <memory>
#include <string>
#include <vector>

#include <boost/filesystem.hpp>

#include "libslic3r/Utils.hpp"

#include "Types.hpp"                   // IssueLevel, EXIT_OK
#include "SliceEngine.hpp"
#include "TestEngineRun.hpp"

static const char* kResources = ORCA_TEST_RESOURCES;

namespace {

// Same shape as test_need_support_on.cpp's run_on, including the
// stale-artifact pre-clean: a leftover gcode.3mf from a killed previous run
// must not satisfy the existence assertions below.
struct ShrinkRun
{
    EngineRun run;      // destruction order: engine before temp_files
    std::string output_file;
};

ShrinkRun run_on(const std::string& input_file, const char* tag)
{
    Slic3r::set_resources_dir(kResources);
    Slic3r::set_data_dir(kResources);

    std::string base = std::string("/tmp/orca_test_wipetowershrink_") + tag;
    boost::system::error_code ec;
    boost::filesystem::remove(base + ".gcode.3mf", ec);

    EngineConfig cfg;
    cfg.input_file = input_file;
    cfg.max_size_mb = 0;
    cfg.temp_dir = "/tmp";
    cfg.output_base = base;

    ShrinkRun r;
    r.run.engine = std::make_unique<SliceEngine>(cfg, r.run.temp_files);
    r.run.engine->run();
    r.output_file = base + ".gcode.3mf";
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
}
