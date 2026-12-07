/**
 * @file test_slice_e2e.cpp
 * @brief End-to-end integration test driving the FULL run() pipeline
 * (geometry + per-plate slicing + packaging), asserting slicing outcomes
 * (success / structured failure) across real fixtures.
 *
 * Companion to test_geometry_preprocess.cpp (which stops before slicing).
 * Tag: [integration][slice].
 */

#include <catch_amalgamated.hpp>

#include <cstdlib>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <boost/filesystem.hpp>

#include "Types.hpp"                   // SliceOutputStats, Issue, IssueLevel
#include "SliceEngine.hpp"
#include "TestHelpers.hpp"

namespace {

// RAII: remove a path on scope exit. Cleans the gcode.3mf that run() produces.
struct PathCleanup {
    std::string path;
    explicit PathCleanup(std::string p) : path(std::move(p))
    {
        // Pre-clean: the base is process-unique, so no cross-process leftover
        // can exist; this guards in-process reuse of one base (the bv_dir
        // case re-runs the same path) so exists()/file_size() assertions
        // always inspect this run's artifact.
        boost::system::error_code ec;
        boost::filesystem::remove(path, ec);
    }
    ~PathCleanup() {
        boost::system::error_code ec;
        boost::filesystem::remove(path, ec);
    }
};

// Full-pipeline run state for one fixture: owns the engine through EngineRun
// (which keeps the temp_files reference valid) plus the expected /tmp artifact
// path and its RAII cleanup. The base comes from testutil::tmp_base so the
// fixtures directory is not polluted and concurrent processes never collide.
struct SliceRun {
    EngineRun run;
    std::string output_file;        // expected gcode.3mf path under /tmp
    PathCleanup cleanup;
    SliceRun() : cleanup("") {}
};

std::unique_ptr<SliceRun> run_full(const char* fixture_path, const char* tag)
{
    auto r = std::make_unique<SliceRun>();
    const std::string base = testutil::tmp_base(tag);
    r->output_file = base + ".gcode.3mf";
    r->cleanup = PathCleanup(r->output_file);   // pre-cleans before the run

    testutil::run_engine_on(r->run, fixture_path, base);
    return r;
}

// (A format/single-plate override overload of run_full lived here until plate
// selection was removed on 2026-11-11 — the engine now always slices all
// plates; the 2-arg overload above covers every case.)

// Rewrite src→dst as the same zip, optionally dropping members (drop =
// comma-separated member names; empty keeps all) and/or stripping every
// plate-block thumbnail_file declaration from model_settings.config
// (strip_attr). std::system python3, the make_zip_slip_3mf pattern
// (test_file_validation.cpp) — libzip is not linked into the test binary. The
// python source deliberately contains no double quotes: the regex matches the
// XML quoting with '.' so the outer shell quoting stays a single level.
void craft_thumbnail_variant(const std::string& src, const std::string& dst,
                             const std::string& drop, bool strip_attr)
{
    boost::system::error_code ec;
    boost::filesystem::remove(dst, ec);
    const std::string cmd =
        "python3 -c \"import zipfile,re;"
        "src='" + src + "';dst='" + dst + "';drop=set('" + drop + "'.split(','));sa=" +
        (strip_attr ? "1" : "0") + ";"
        "zin=zipfile.ZipFile(src);o=zipfile.ZipFile(dst,'w',zipfile.ZIP_DEFLATED);"
        "items=[(i.filename,zin.read(i.filename)) for i in zin.infolist() if i.filename not in drop];"
        "items=[(n,re.sub(rb'<metadata key=.thumbnail_file. value=[^>]*/>\\n?',b'',d)) "
        "if (sa and n=='Metadata/model_settings.config') else (n,d) for n,d in items];"
        "[o.writestr(n,d) for n,d in items];o.close()\"";
    REQUIRE(std::system(cmd.c_str()) == 0);
}

// Message of the first aggregated issue carrying `code`; empty when absent.
std::string first_issue_message(const SliceOutputStats& s, const std::string& code)
{
    for (const auto& iss : s.issues)
        if (iss.code == code)
            return iss.message;
    return "";
}

} // namespace

// ============================================================================
// Case 1 — A clean model slices end-to-end: run() succeeds, a non-empty
// gcode.3mf is packaged, and the plate carries real filament/time stats.
// Verifies the full pipeline (load → preset sub → geometry → slice → export →
// package) actually produces printable output.
// ============================================================================
TEST_CASE("Clean model slices end-to-end and produces gcode.3mf", "[integration][slice][ok]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/geom_above_bed_ok.3mf", "above_bed_ok");

    REQUIRE(r->run->stats().success);
    REQUIRE_FALSE(r->run->stats().plates.empty());

    const auto& plate = r->run->stats().plates.front();
    REQUIRE(plate.success);
    REQUIRE(plate.gcode_file == r->output_file);

    // The packaged gcode.3mf must exist and be non-trivially sized.
    REQUIRE(boost::filesystem::exists(r->output_file));
    REQUIRE(boost::filesystem::file_size(r->output_file) > 1000);

    // Real slicing produced real filament usage and print time (sign invariants
    // only — exact values depend on the model/profile).
    REQUIRE(plate.total_filament_g > 0.0);
    REQUIRE(plate.print_time > 0.0f);

    REQUIRE(!r->run->any_error());
    REQUIRE(r->run->exit_code() == 0);
}

// ============================================================================
// Case 2 — A model that exceeds the bed footprint is rejected at the
// build-volume stage, NOT sliced. run() fails with exit 6; the plate is
// present but unsuccessful with an empty gcode; a BUILD_VOLUME_OUTSIDE_XY
// error issue is emitted.
// ============================================================================
TEST_CASE("Out-of-bed model fails at build-volume check", "[integration][slice][fail]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/slice_oob_fail.3mf", "oob_fail");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->any_error());
    REQUIRE(r->run->exit_code() == 6);

    // The plate exists but did not produce output.
    REQUIRE_FALSE(r->run->stats().plates.empty());
    const auto& plate = r->run->stats().plates.front();
    REQUIRE_FALSE(plate.success);
    REQUIRE(plate.gcode_file.empty());

    // No gcode.3mf should have been packaged.
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));

    // The failure must be classified as a build-volume XY error.
    REQUIRE(testutil::has_issue_level(r->run->stats(), "BUILD_VOLUME_OUTSIDE_XY", IssueLevel::error));
}

// ============================================================================
// Case 3 — A too-tall model is rejected at the build-volume stage with a
// BUILD_VOLUME_TOO_HIGH error. (Same structure as Case 2, different cause.)
// ============================================================================
TEST_CASE("Too-tall model fails at build-volume check", "[integration][slice][fail]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/geom_too_high.3mf", "too_high");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->any_error());
    REQUIRE(r->run->exit_code() == 6);
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));

    REQUIRE(testutil::has_issue_level(r->run->stats(), "BUILD_VOLUME_TOO_HIGH", IssueLevel::error));
}

// ============================================================================
// Case 4 — A partially-sunk model slices successfully (the below-bed portion
// is clipped, not printed), AND emits an OBJECT_INTENTIONALLY_BELOW_BED
// warning so the user knows part of the model is below z=0.
// ============================================================================
TEST_CASE("Partial-sink model slices with a below-bed warning", "[integration][slice][ok]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/geom_partial_sink_ok.3mf", "partial_sink_ok");

    REQUIRE(r->run->stats().success);
    REQUIRE(boost::filesystem::exists(r->output_file));
    REQUIRE(r->run->exit_code() == 0);

    // The below-bed notice must be surfaced as a warning.
    REQUIRE(testutil::has_issue_level(r->run->stats(), "OBJECT_INTENTIONALLY_BELOW_BED", IssueLevel::warning));
}

// ============================================================================
// Case 4b — A fully-below-bed model (27mm cube, world Z -53.5..-26.5, nothing
// above z=0) is auto-raised by ensure_on_bed and slices successfully, with an
// OBJECT_BELOW_BED_ADJUSTED warning. Complements Case 4: the partial sink is
// preserved (INTENTIONALLY_BELOW_BED), the full sink must be lifted.
// ============================================================================
TEST_CASE("Fully-below-bed model is auto-raised with an adjusted warning", "[integration][slice][ok]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/geom_fully_below_bed.3mf", "fully_below_bed");

    REQUIRE(r->run->stats().success);
    REQUIRE(boost::filesystem::exists(r->output_file));
    REQUIRE(r->run->exit_code() == 0);

    // The lift must be surfaced as a warning (bake_instance_z_into_mesh,
    // SliceEngineGeometry.cpp).
    REQUIRE(testutil::has_issue_level(r->run->stats(), "OBJECT_BELOW_BED_ADJUSTED", IssueLevel::warning));
    // It was lifted, not left intentionally sunk.
    REQUIRE_FALSE(testutil::has_issue_level(r->run->stats(), "OBJECT_INTENTIONALLY_BELOW_BED", IssueLevel::warning));
}

// ============================================================================
// (Cases 5 and 6 covered single-plate GCODE mode and PLATE_NOT_FOUND until
// plate selection was removed on 2026-11-11: the C API now rejects
// plate_id > 0 (see test_c_api.cpp) and the engine always slices all plates.
// Case numbers are anchors, not positions — the gap is intentional.)
// ============================================================================

// ============================================================================
// Case 7 — All-or-nothing packaging suppression (finalize_output,
// SliceEngineOutput.cpp). When a plate fails (m_any_error=true),
// package_output() is NOT called even though a placeholder plate exists in
// stats. This is distinct from Case 2, which asserts the failure
// CLASSIFICATION (BUILD_VOLUME_OUTSIDE_XY); Case 7 asserts the packaging
// GATE: the !m_any_error clause in finalize_output (SliceEngineOutput.cpp)
// blocks output despite stats.plates being non-empty (the build-volume issue
// carries a real plate_id, so patch_orphan_plate_issues creates a placeholder
// failed plate — contrast Case 6 where plates is empty).
//
// Known secondary gap (no fixture today): the empty-gcode-layers path
// (SliceEnginePlate.cpp, all_gcode_layers_valid / remove_unusable_gcode)
// leaves m_plate_results genuinely non-empty on failure, which would exercise
// has_output=true && m_any_error=true directly.
// No existing fixture triggers it; this case covers the gate indirectly via
// the placeholder-plate + no-output-file combination.
// ============================================================================
TEST_CASE("Failed plate suppresses gcode.3mf packaging (all-or-nothing)", "[integration][slice][fail][package]")
{
    // slice_oob_fail.3mf: single plate, build-volume XY failure.
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/slice_oob_fail.3mf", "oob_no_package");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->any_error());
    REQUIRE(r->run->exit_code() == 6);

    // A placeholder failed plate exists (build-volume issue has a real plate_id,
    // so patch_orphan_plate_issues creates one). This is the load-bearing
    // contrast with Case 6: plates is NON-empty here.
    REQUIRE_FALSE(r->run->stats().plates.empty());
    const auto& plate = r->run->stats().plates.front();
    REQUIRE_FALSE(plate.success);
    REQUIRE(plate.gcode_file.empty());  // assemble_plate_stats returns early on failure

    // Core gate assertion: m_any_error=true suppresses package_output() even
    // though stats.plates is non-empty. No gcode.3mf is produced.
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));
}

// (Case 8 removed 2026-08-25: depended on a ~30MB fixture in the external
// pool that no longer exists on this machine, so it could only ever SKIP.
// The TOOLPATH_OUTSIDE post-slice path stays covered by the wipe-tower
// single-plate case and the 2-plate mixed-outcome case, both in-repo.)

// ============================================================================
// Case 9 — wipe-tower fixture, post-2.4.1-base reality (2026-10-12).
// Small single-plate fixture (擦除塔gcode路径超限.3mf, renamed
// wipe_tower_toolpath_outside.3mf). Historically the object sat inside the
// build volume while its wipe tower + brim extruded past the bed edge
// (exit 7, TOOLPATH_OUTSIDE, package suppressed). Upstream b626b4be62
// ("Feature sync gitlab to github main #937", merged 2026-10-10) reworked
// the wipe-tower partition algorithm and GCode transition generation; the
// tower footprint for this geometry now stays inside the bed, so the
// out-of-bed condition is no longer reproducible with this in-repo fixture
// (verified live: exit 0, clean plate, package written). The case now pins
// that clean outcome — a regression that REINTRODUCES out-of-bed toolpaths
// for this fixture would flip it red. The TOOLPATH_OUTSIDE detection port
// itself stays covered by Case 11 (toolpath_outside_mixed_7855).
// ============================================================================
TEST_CASE("Wipe tower fixture stays in-bed on 2.4.1 base (Case 9 fixture drift)", "[integration][slice][ok][wipe]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/wipe_tower_toolpath_outside.3mf", "wipe_tower_inbed");

    REQUIRE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 0);
    REQUIRE(boost::filesystem::exists(r->output_file));

    // Single plate: clean success, no out-of-bed flag anywhere.
    REQUIRE(r->run->stats().plates.size() == 1);
    const auto& p = r->run->stats().plates[0];
    REQUIRE(p.success);
    REQUIRE_FALSE(p.toolpath_outside);
    bool has_issue = false;
    for (const auto& iss : p.issues)
        if (iss.code == "TOOLPATH_OUTSIDE" && iss.level == IssueLevel::error)
            has_issue = true;
    REQUIRE_FALSE(has_issue);
    REQUIRE_FALSE(testutil::has_issue_level(r->run->stats(), "TOOLPATH_OUTSIDE", IssueLevel::error));
}

// (Case 10 removed 2026-08-25: the 5479 ToolOrdering heap-corruption
// known-crash placeholder. It expected a hard SIGSEGV (upstream libslic3r
// bug, desktop crashes too — see memory [[toolordering-heap-corruption-5479]]
// for evidence and the two falsified fixes). Running it kills the whole test
// process, and ctest's unfiltered invocation matched its hidden tag, turning
// every full-suite run red. When an ASan build identifies the real heap
// corruptor (or upstream fixes it), re-add as a normal slice-success case.)

// ============================================================================
// Case 11 — mixed-outcome TOOLPATH_OUTSIDE on a 2-plate project (7855).
// In-repo, always-runnable counterpart of Case 8 (which needs a ~30MB
// external fixture and SKIPs on machines without it): plate 1's toolpaths
// exceed the bed, plate 2 stays clean. Guards the plate-local coordinate
// shift (global grid offsets must not flag every plate) at minimal cost.
// ============================================================================
TEST_CASE("Toolpath outside on 2-plate project: only offending plate flagged", "[integration][slice][fail][toolpath]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/toolpath_outside_mixed_7855.3mf", "outside_mixed");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 7);
    // Struct mirror stamped at the build_statistics() tail (JSON exit_code
    // reads this field) — must agree with the rc the C API returns.
    REQUIRE(r->run->stats().exit_code == 7);
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));

    REQUIRE(r->run->stats().plates.size() == 2);
    int flagged = 0;
    for (const auto& p : r->run->stats().plates) {
        bool has_outside = false;
        for (const auto& iss : p.issues)
            if (iss.code == "TOOLPATH_OUTSIDE" && iss.level == IssueLevel::error) {
                has_outside = true;
                // 2026-11-11 attribution (gcode-body verified): this fixture's
                // offender is the wipe tower — Prime tower extrusions reach
                // Y=275.2 vs bed Y max 271, while object extrusions stay
                // inside (X<=215<270.5, Y<=196.5<271). Synthetic name: the
                // tower is not a model object.
                REQUIRE(iss.object_name == "wipe_tower");
            }
        REQUIRE(p.toolpath_outside == has_outside);
        REQUIRE(p.success == !has_outside);
        if (has_outside) ++flagged;
    }
    REQUIRE(flagged == 1);
}

// ============================================================================
// Case 11b — TOOLPATH_OUTSIDE with OBJECT attribution (立方体 skirt fixture).
// Derived from a user-supplied single-cube U1 project (2026-11-11): the only
// object "立方体" sits with its bbox INSIDE the bed (X[241,268] vs 270.5, so
// the pre-slice build-volume check passes) while its 10-loop skirt extrudes
// to X=274.67 — 4.2mm past the edge. Single extruder, no wipe tower: the
// issue's object_name must come from the nearest-object attribution path,
// not the erWipeTower role channel (which Case 11 above covers). Gcode-body
// verified: skirt is the sole offender (brim_ears maxes at 270.39, walls at
// 267.89). Fixture is transform-only repack of the original 3mf (inner mesh
// path 立方体_1.model kept verbatim — BBS .rels chain references it).
// ============================================================================
TEST_CASE("Toolpath outside: object-owned skirt attributed to the object name", "[integration][slice][fail][toolpath]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/toolpath_outside_object_skirt.3mf", "outside_object");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 7);
    REQUIRE(r->run->stats().exit_code == 7);

    REQUIRE(r->run->stats().plates.size() == 1);
    const auto& p = r->run->stats().plates[0];
    REQUIRE_FALSE(p.success);
    REQUIRE(p.toolpath_outside);

    int outside_issues = 0;
    for (const auto& iss : p.issues)
        if (iss.code == "TOOLPATH_OUTSIDE" && iss.level == IssueLevel::error)
        {
            ++outside_issues;
            // Object attribution path: nearest object bbox names the owner
            // of the offending skirt. One issue per plate is a contract
            // invariant (error_code aggregation counts occurrences).
            REQUIRE(iss.object_name == "立方体");
        }
    REQUIRE(outside_issues == 1);
}

// ============================================================================
// Case 11c — TOOLPATH_OUTSIDE object attribution on the UNMODIFIED user 3mf
// (left-edge variant, 2026-11-11). The original 立方体 project as delivered:
// the cube sits at X[6.6,33.6] against the LEFT bed edge (X min 0.5) and its
// own 10-loop skirt extrudes to X=-1.90 — 2.4mm outside. Byte-identical user
// file (md5-verified against the source), zero repack — paired with 11b
// (transform-only repack of the same model against the right edge) this also
// guards the attribution path against repack-only artifacts. Gcode-body
// verified during the package-2.2.1 delivery smoke run.
// ============================================================================
TEST_CASE("Toolpath outside: as-delivered user cube attributes object name (left edge)", "[integration][slice][fail][toolpath]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/toolpath_outside_object_skirt_left.3mf", "outside_object_left");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 7);
    REQUIRE(r->run->stats().exit_code == 7);

    REQUIRE(r->run->stats().plates.size() == 1);
    const auto& p = r->run->stats().plates[0];
    REQUIRE_FALSE(p.success);
    REQUIRE(p.toolpath_outside);

    int outside_issues = 0;
    for (const auto& iss : p.issues)
        if (iss.code == "TOOLPATH_OUTSIDE" && iss.level == IssueLevel::error)
        {
            ++outside_issues;
            REQUIRE(iss.object_name == "立方体");
        }
    REQUIRE(outside_issues == 1);
}

// ============================================================================
// Case 12 — missing-PrintConfig-key model (10632 / historical 44ae crash).
// The 3MF omits keys (seam_slope_type, thumbnails, ...) that libslic3r
// dereferences without null checks; without the FullPrintConfig::defaults()
// backfill in normalize_loaded_config (6808fe9) loading dies with SIGSEGV.
// This fixture is the actual historical crasher (model id 44ae). Reaching
// these assertions proves the backfill keeps the pipeline alive; the clean
// single-plate success proves it does not corrupt valid config either.
// ============================================================================
TEST_CASE("Model with missing config keys slices via backfill (historical 44ae SIGSEGV)", "[integration][slice][ok][backfill]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/missing_keys_backfill_10632.3mf", "backfill_10632");

    REQUIRE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 0);
    REQUIRE(r->run->stats().plates.size() == 1);
    REQUIRE(boost::filesystem::exists(r->output_file));
}

// ============================================================================
// Case 12.5 — four-plate mix (圆柱体), post-2.4.1-base reality (2026-10-12).
// 64KB in-repo fixture. Historically the densest per-plate outcome mix:
//   plate 1 TOOLPATH_OUTSIDE + BED_FILAMENT_MISMATCH, plate 3 build-volume XY,
//   plates 2 & 4 clean — three detection stages interleaved, exit 7.
// Upstream b626b4be62 (merged 2026-10-10) reworked wipe-tower partitioning /
// GCode transition generation, so plate 1's out-of-bed toolpath condition no
// longer reproduces (verified live: plate 1 now clean). Remaining mix:
//   plate 3 build-volume XY (preprocess) fails, plates 1/2/4 clean, exit 6
// (EXIT_PREPROCESS_ERROR — no postprocess failure class remains). Still
// guards: per-plate independent sentencing, clean-sibling isolation, and
// exit-code class aggregation. The postprocess-in-mix coverage moved to
// Case 11 (toolpath_outside_mixed_7855).
// ============================================================================
TEST_CASE("Four-plate project: build-volume failure on one plate, clean siblings unaffected (Case 12.5 drift)", "[integration][slice][fail][mixed]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/cylinder_four_plate_mixed.3mf", "cyl_mixed");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 6);
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));

    REQUIRE(r->run->stats().plates.size() == 4);
    // Plate 1: was TOOLPATH_OUTSIDE + BED_FILAMENT_MISMATCH pre-2.4.1; now a
    // clean plate (fixture-drift pin — flip red if out-of-bed ever returns).
    REQUIRE(r->run->stats().plates[0].success);
    REQUIRE_FALSE(r->run->stats().plates[0].toolpath_outside);
    // Plate 2: clean sibling must succeed despite neighbours failing.
    REQUIRE(r->run->stats().plates[1].success);
    // Plate 3: build-volume XY rejection (preprocessing).
    REQUIRE_FALSE(r->run->stats().plates[2].success);
    bool has_bv = false;
    for (const auto& iss : r->run->stats().plates[2].issues)
        if (iss.code == "BUILD_VOLUME_OUTSIDE_XY" && iss.level == IssueLevel::error)
            has_bv = true;
    REQUIRE(has_bv);
    // Plate 4: clean sibling.
    REQUIRE(r->run->stats().plates[3].success);
}

// ============================================================================
// Cases 14 — build-volume directional subdivision fixtures (方向细分系列).
// Seven 20KB-class fixtures, one per boundary direction. Each drives the
// preprocess build-volume check into a different directional error so the
// subdivision logic (which bed edge was crossed, X vs Y vs Z) is asserted
// individually rather than "some OOB happened". Measured against the 270mm
// U1 bed; the 左右都出 case also guards the desktop-parity escalation of
// Fully_Outside from warning to blocking error (was: warning + late
// TOOLPATH_OUTSIDE at exit 7; now: BUILD_VOLUME_FULLY_OUTSIDE at exit 6,
// matching the desktop "move it fully inside or off the plate" dialog).
// ============================================================================

TEST_CASE("Build-volume directional errors: each boundary direction produces its own message", "[integration][slice][fail][buildvol]")
{
    struct Dir { const char* fixture; const char* needle; };
    const Dir cases[] = {
        {"上侧超出",    "Y=276.6 > 271.0"},
        {"下侧超出",    "Y=-20.8 < 1.0"},
        {"右侧超出",    "X=284.2 > 270.5"},
        {"左侧超出",    "X=-10.3 < 0.5"},
        {"超高模型",    "Z=297.0"},
    };
    for (const auto& c : cases)
    {
        INFO("fixture: " << c.fixture);
        auto r = run_full((std::string(ORCA_TEST_FIXTURE_DIR) + "/build_volume_dir/" + c.fixture + ".3mf").c_str(), "bv_dir");
        REQUIRE_FALSE(r->run->stats().success);
        REQUIRE(r->run->exit_code() == 6);
        bool found = false;
        for (const auto& iss : r->run->stats().issues)
            if (iss.code == "BUILD_VOLUME_OUTSIDE_XY" || iss.code == "BUILD_VOLUME_TOO_HIGH")
                if (iss.message.find(c.needle) != std::string::npos)
                    found = true;
        REQUIRE(found);
    }
}

TEST_CASE("Fully-outside instance blocks at preprocess with dedicated error (左右都出)", "[integration][slice][fail][buildvol]")
{
    // Object wider than the bed: completely outside the build volume while
    // still placed on the plate. Desktop blocks this at validation; the engine
    // previously emitted only a warning and failed later at post-processing.
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/build_volume_dir/左右都出.3mf", "bv_fully");
    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 6);
    bool found = false;
    for (const auto& iss : r->run->stats().issues)
        if (iss.code == "BUILD_VOLUME_FULLY_OUTSIDE" && iss.level == IssueLevel::error)
            found = true;
    REQUIRE(found);
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));
}

TEST_CASE("Multi-direction overflow lists every crossed edge (上下左右侧超出)", "[integration][slice][fail][buildvol]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/build_volume_dir/上下左右侧超出.3mf", "bv_multi");
    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 6);
    int xy_errors = 0;
    for (const auto& iss : r->run->stats().issues)
        if (iss.code == "BUILD_VOLUME_OUTSIDE_XY" && iss.level == IssueLevel::error)
            ++xy_errors;
    // Crosses Y-high, Y-low and X-high: at least three directional errors.
    REQUIRE(xy_errors >= 3);
}

// ============================================================================
// Case 12 — Fully-outside-XY model: a lying cylinder (279mm across, rotated
// ~5.7° around X) whose convex-hull corners are all >135mm from the bed
// center of the 270mm circular bed. calc_print_volume_state therefore
// classifies it Fully_Outside (vertex-inside test only; edge-bed
// intersection is Z-clip only). Regression: this state used to emit only a
// non-blocking warning and slicing proceeded; it must now be a blocking
// pre-process error (exit 6, no slicing stage, no output).
// ============================================================================
TEST_CASE("Fully-outside-XY model blocked at pre-process (exit 6)", "[integration][slice][fail][build_volume]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/build_volume/fully_outside_xy.3mf", "fully_outside_xy");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->any_error());
    REQUIRE(r->run->exit_code() == 6);
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));

    REQUIRE(testutil::has_issue_level(r->run->stats(), "BUILD_VOLUME_FULLY_OUTSIDE", IssueLevel::error));
}

// ============================================================================
// Case 13 — Too-high AND fully-outside-XY model. A vertical 279x279
// footprint, z=271 cylinder: every convex-hull corner outside the circular
// bed (Fully_Outside) AND top z exceeds printable height 270.05.
//
// The pre-check (run_build_volume_check) fires FIRST and aborts the plate
// before Print::validate ever runs, so the height violation is carried by
// the Fully_Outside error, not by BUILD_VOLUME_TOO_HIGH — that code only
// appears when an instance is Partly_Outside (pre-check classifier) or when
// the pre-check passes but validate still catches the height (validate
// path, e.g. brim/support pushing effective layers past printable_height).
//
// Regressions locked in:
//   1. Fully_Outside blocks at pre-process with exit 6 (it used to be a
//      non-blocking warning; the plate then sliced all the way through and
//      failed only post-slice via TOOLPATH_OUTSIDE/TOOL_HEIGHT_OUTSIDE).
//   2. The abort happens BEFORE slicing, so no post-processing toolpath
//      issues may appear.
// ============================================================================
TEST_CASE("Too-high + fully-outside model: double error, aborted before slicing", "[integration][slice][fail][build_volume]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/build_volume/too_high_and_fully_outside.3mf", "too_high_fully_outside");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->any_error());
    REQUIRE(r->run->exit_code() == 6);
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));

    // Blocking error present; BUILD_VOLUME_TOO_HIGH must NOT appear (the
    // pre-check aborts before Print::validate — see the case comment).
    REQUIRE(testutil::has_issue_level(r->run->stats(), "BUILD_VOLUME_FULLY_OUTSIDE", IssueLevel::error));
    REQUIRE_FALSE(testutil::has_issue_level(r->run->stats(), "BUILD_VOLUME_TOO_HIGH", IssueLevel::error));

    // Aborted before slicing: no post-processing toolpath diagnostics.
    for (const auto& iss : r->run->stats().issues) {
        REQUIRE_FALSE(iss.code == "TOOLPATH_OUTSIDE");
        REQUIRE_FALSE(iss.code == "TOOL_HEIGHT_OUTSIDE");
    }
}

// ============================================================================
// Case 14 — Straddling object with almost nothing above the bed. The stored
// transform places the 27mm cube at world Z [-26.95, +0.05]: min_z < 0 AND
// max_z >= 0, so ensure_on_bed(allow_negative_z=true) semantics treat it as
// author-intended sinking and preserve it as stored (no raise). Only 0.05mm
// pokes above the bed, so slicing yields zero layers.
//
// Verified to match desktop Orca behaviour (same straddle branch, same
// "No layers were detected" failure). Regressions locked in:
//   1. The straddle is reported as OBJECT_INTENTIONALLY_BELOW_BED warning
//      (NOT OBJECT_BELOW_BED_ADJUSTED — no raise must ever fire here).
//   2. Zero layers aborts with exit 4 / SLICING_FATAL_ERROR instead of
//      producing an empty-but-"successful" gcode.
// ============================================================================
TEST_CASE("Straddling object with 0.05mm above bed: preserved, empty layers, exit 4", "[integration][slice][fail][below_bed]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/geom_straddle_empty_layers.3mf", "straddle_empty_layers");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->any_error());
    REQUIRE(r->run->exit_code() == 4);
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));

    REQUIRE(testutil::has_issue_level(r->run->stats(), "SLICING_FATAL_ERROR", IssueLevel::error));
    REQUIRE(testutil::has_issue_level(r->run->stats(), "OBJECT_INTENTIONALLY_BELOW_BED", IssueLevel::warning));
    REQUIRE_FALSE(testutil::has_issue_level(r->run->stats(), "OBJECT_BELOW_BED_ADJUSTED", IssueLevel::warning));
}

// ============================================================================
// Case 15 — Multi-plate with one empty plate: benign skip, partial success
// (slice_empty_plate_skip.3mf: plate 1 carries the cube, plate 2's <plate>
// block has no model_instance). Desktop-parity semantics: an empty plate
// among good ones is NOT a failure — the good plate slices and packages,
// rc stays 0, and the skip is visible as a warning-level EMPTY_PLATE issue
// carrying the skipped plate's id. This case would fail pre-fix in the
// observability direction (empty plate invisible in JSON) — the companion
// zero-product failures are Cases 16/17.
// ============================================================================
TEST_CASE("Multi-plate with one empty plate: benign skip, partial success", "[integration][slice][ok][empty_plate]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/slice_empty_plate_skip.3mf", "empty_plate_skip");

    // Partial success: good plate sliced and packaged; empty plate is a
    // benign skip (desktop parity), not a failure.
    REQUIRE(r->run->stats().success);
    REQUIRE_FALSE(r->run->any_error());
    REQUIRE(r->run->exit_code() == 0);
    REQUIRE(boost::filesystem::exists(r->output_file));

    // The skip is visible as a warning attributed to the second plate
    // (internal 0-based id 1), but gets NO placeholder plate entry —
    // plates[] holds only the sliced plate, so overall success is untouched
    // (patch_orphan_plate_issues fabricates placeholders for error-level
    // orphans only).
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 1, "EMPTY_PLATE", IssueLevel::warning));
    REQUIRE(r->run->stats().plates.size() == 1);
    REQUIRE(r->run->stats().plates.front().plate_id == 0);
    REQUIRE(r->run->stats().plates.front().success);

    // P-24 quiet path: this fixture's explicit map agrees with geometry, so
    // the always-rebuild reassignment must be a no-op and stay SILENT —
    // desktop-authored files never see a PLATE_MEMBERSHIP_REBUILT tip.
    REQUIRE_FALSE(testutil::has_issue_level(r->run->stats(), "PLATE_MEMBERSHIP_REBUILT", IssueLevel::tip));

    // Thumbnail-gate exemption lock: plate 2 is empty (and plate 1 carries a
    // thumbnail), so the station thumbnail rule must stay silent here.
    REQUIRE_FALSE(testutil::has_issue_any(r->run->stats(), "PLATE_THUMBNAIL_MISSING"));
}

// ============================================================================
// (Case 16 covered single-plate selection of an empty plate until plate
// selection was removed on 2026-11-11. Its zero-product / EMPTY_PLATE
// assertions live on in Case 15 (benign skip, all-plates) and Case 17
// (all plates empty, zero-product exit 6).)
// ============================================================================

// ============================================================================
// Case 17 — Multi-plate, ALL plates empty (slice_all_plates_empty_fail.3mf:
// both <plate> blocks lack model_instance references AND the build item is
// printable="0" — regenerated 2026-10-08, see P-23: with the geometric
// membership rebuild live, a printable="1" cube would be enrolled onto plate
// 1 and this case would flip to success). Same zero-product contract as the
// removed Case 16, plus per-plate attribution of every skip.
// ============================================================================
TEST_CASE("All plates empty: zero product fails with exit 6 and both skips visible", "[integration][slice][fail][empty_plate]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/slice_all_plates_empty_fail.3mf", "all_plates_empty");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->any_error());
    REQUIRE(r->run->exit_code() == 6);
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));

    // Both skips visible, each attributed to its own plate.
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 0, "EMPTY_PLATE", IssueLevel::warning));
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 1, "EMPTY_PLATE", IssueLevel::warning));
    REQUIRE(r->run->stats().plates.empty());
    REQUIRE(r->run->stats().error_message == "No plates completed successfully");
    // Zero-product observability (P-23 Fix B): the failure must be visible
    // at error level in the issue list, not only via error_message/exit code.
    REQUIRE(testutil::has_issue_level(r->run->stats(), "NO_PLATES_PRODUCED", IssueLevel::error));
    // The rebuild ran but enrolled nothing (unprintable instance excluded),
    // so it must stay silent — no tip.
    REQUIRE_FALSE(testutil::has_issue_level(r->run->stats(), "PLATE_MEMBERSHIP_REBUILT", IssueLevel::tip));
}

// ============================================================================
// Case 18 — Regression: object-level speed overrides delivered via
// different_settings_to_system must not crash Model::findMaxSpeed during
// brim generation. Production model 4e59b4a1a391c740.3mf (BBS project,
// 2 plates) carries support_speed (coFloats) etc. as object-level config;
// the unchecked dynamic_cast<ConfigOptionFloat*> in the single-arg
// opt_float(key) null-deref'd → SIGSEGV (exit 139) at "Generating skirt
// & brim" on unfixed libslic3r builds. Fixed in the OrcaSlicer fork
// (Model.cpp findMaxSpeed, commit 656353d876).
//
// Regressions locked in:
//   1. Both plates slice successfully — exit 0, success, no error issue
//      (no crash, no structured failure either).
//   2. The packaged gcode.3mf exists and is non-trivially sized.
// ============================================================================
TEST_CASE("Object-level speed override via different_settings_to_system: no findMaxSpeed crash, 2 plates ok", "[integration][slice][ok][findmax_speed]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/4e59b4a1a391c740.3mf", "findmax_speed_override");

    REQUIRE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 0);
    REQUIRE_FALSE(r->run->any_error());

    REQUIRE(r->run->stats().plates.size() == 2);
    for (const auto& plate : r->run->stats().plates)
        REQUIRE(plate.success);

    REQUIRE(boost::filesystem::exists(r->output_file));
    REQUIRE(boost::filesystem::file_size(r->output_file) > 1000);
}

// ============================================================================
// Case 19 — P-08 positive control, paired with Case 9. Same geometry as the
// P-08 fixture 2c242c10f0e4b521.3mf (wipe tower y=244.697 → tower top 271.21
// past the 271 printable edge → exit 7), but re-saved through desktop Orca's
// IMPORT path, which discards the stored wipe_tower_x/y and auto-places a
// fresh tower (13/214.5). Locks in both halves:
//   1. P-08 control half: with an in-bounds tower position the very same
//      model stays free of TOOLPATH_OUTSIDE anywhere (the engine only ever
//      rejected the data, never the geometry); the plate's
//      toolpath_outside flag stays false end-to-end.
//   2. Delivery-refusal half (contract change 2026-11-18,
//      PRINT_NEED_SUPPORT_ON escalation): the model's FRAME REAR.stl and
//      Toy Truck Olik.stl both carry floating cantilevers with effective
//      support off (0.08mm preset substituted, no user override recorded in
//      different_settings_to_system[0]) — previously a rc=0 delivery with a
//      dismissable PRINT_WARNING, now honestly refused rc=7 with two
//      per-object errors. This case doubles as the escalation's
//      multi-object blast-radius pin.
// See docs/precedents/wipe-tower-position-clamp.md (user-side workaround).
// ============================================================================
TEST_CASE("P-08 model re-saved via Orca import: in-bounds tower, refused for floating cantilevers", "[integration][slice][fail][toolpath][support]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/wipe_tower_import_regen_ok.3mf", "wipe_tower_regen_ok");

    // New delivery contract: refused, not delivered.
    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 7);
    REQUIRE(r->run->any_error());

    REQUIRE(r->run->stats().plates.size() == 1);
    const auto& p = r->run->stats().plates[0];
    REQUIRE_FALSE(p.success);

    // P-08 control half: the tower position was the only P-08 problem — with
    // the regenerated in-bounds tower there is still no TOOLPATH_OUTSIDE.
    REQUIRE_FALSE(p.toolpath_outside);
    REQUIRE_FALSE(testutil::has_issue_level(r->run->stats(), "TOOLPATH_OUTSIDE", IssueLevel::error));

    // Escalation half: exactly two per-object PRINT_NEED_SUPPORT_ON errors
    // (FRAME REAR.stl and Toy Truck Olik.stl, both floating cantilever).
    int need_support_errors = 0;
    for (const auto& iss : p.issues)
        if (iss.code == "PRINT_NEED_SUPPORT_ON" && iss.level == IssueLevel::error)
            ++need_support_errors;
    REQUIRE(need_support_errors == 2);

    // Refused delivery: no packaged output.
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));
}

// ============================================================================
// Case 20 — Plate-less 3MF (third-party exporter: no <plate> records, no
// plate thumbnails) slices as a SYNTHESIZED single plate holding every
// printable instance — the desktop Orca semantics (its GUI keeps the default
// plate and assigns instances geometrically). Verifies the D1''' fix:
//   1. exit 0, exactly one plate, that plate succeeds;
//   2. a PLATE_DATA_SYNTHESIZED tip marks the synthesis for cloud triage;
//   3. real output is produced.
// Golden reference: desktop Orca 2.4.0 sliced this very file to 1 object,
// 68 layers, 21.28 g — the filament bounds below guard against both an
// empty slice and a duplicated-instance regression around that value.
// ============================================================================
TEST_CASE("Plate-less 3MF slices as synthesized single plate", "[integration][slice][ok][plateless]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/plateless_single.3mf", "plateless_single");

    REQUIRE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 0);
    REQUIRE_FALSE(r->run->any_error());

    REQUIRE(r->run->stats().plates.size() == 1);
    const auto& p = r->run->stats().plates[0];
    REQUIRE(p.success);

    // Desktop golden: 21.28 g single object — bracket it loosely.
    REQUIRE(p.total_filament_g > 5.0);
    REQUIRE(p.total_filament_g < 40.0);

    REQUIRE(testutil::has_issue_level(r->run->stats(), "PLATE_DATA_SYNTHESIZED", IssueLevel::tip));

    REQUIRE(boost::filesystem::exists(r->output_file));
    REQUIRE(boost::filesystem::file_size(r->output_file) > 1000);
}

// ============================================================================
// Case 21 — Plate-less 3MF whose single instance carries tz=48.613 (mesh
// locally centered around 0): exercises synthesized-plate + Z-bake Step-1
// in the same run. The baked model occupies world z[0,97.2] on the bed and
// must slice clean on the synthesized plate.
// ============================================================================
TEST_CASE("Plate-less 3MF with baked instance Z slices clean", "[integration][slice][ok][plateless]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/plateless_zbake.3mf", "plateless_zbake");

    REQUIRE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 0);
    REQUIRE(r->run->stats().plates.size() == 1);
    REQUIRE(r->run->stats().plates[0].success);

    REQUIRE(testutil::has_issue_level(r->run->stats(), "PLATE_DATA_SYNTHESIZED", IssueLevel::tip));
    REQUIRE(boost::filesystem::exists(r->output_file));
}

// ============================================================================
// Case 22 — Plate-less 3MF whose only item is printable="0": the whole file
// has no printable instance. Desktop refuses to slice such a file upfront;
// the engine must hard-fail (exit 6, PLATELESS_NO_PRINTABLE_INSTANCES error)
// instead of the pre-fix silent exit-0-with-no-output.
// ============================================================================
TEST_CASE("Plate-less 3MF with all objects unprintable fails loudly", "[integration][slice][fail][plateless]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/plateless_unprintable.3mf", "plateless_unprintable");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->any_error());
    REQUIRE(r->run->exit_code() == 6);

    REQUIRE(testutil::has_issue_level(r->run->stats(), "PLATELESS_NO_PRINTABLE_INSTANCES", IssueLevel::error));
    // Fix B suppression gate (P-23): the failure is already attributed by the
    // specific PLATELESS_NO_PRINTABLE_INSTANCES error, so the generic
    // NO_PLATES_PRODUCED must stay silent — single attribution.
    REQUIRE_FALSE(testutil::has_issue_level(r->run->stats(), "NO_PLATES_PRODUCED", IssueLevel::error));
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));

    // Thumbnail-gate exemption lock: a synthesized plate with zero printable
    // instances counts as empty — the gate must not steal this attribution.
    REQUIRE_FALSE(testutil::has_issue_any(r->run->stats(), "PLATE_THUMBNAIL_MISSING"));
}

// ============================================================================
// Case 23 — Plate-less 3MF with an out-of-bed object (obj4 xmin=0 vs bed
// xmin=0.5): the synthesized plate enrolls every printable instance, so the
// existing build-volume check classifies it PARTLY_OUTSIDE and fails hard.
// KNOWN DIVERGENCE (anchored, by design for now): desktop Orca slices the
// in-bed objects and only excludes the outside one; the engine rejects the
// whole task. Revisit with the "exclude + warn" follow-up, not silently.
// ============================================================================
TEST_CASE("Plate-less 3MF with out-of-bed object fails at build-volume", "[integration][slice][fail][plateless]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/plateless_oob_fail.3mf", "plateless_oob_fail");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->any_error());
    REQUIRE(r->run->exit_code() == 6);

    REQUIRE(testutil::has_issue_level(r->run->stats(), "BUILD_VOLUME_OUTSIDE_XY", IssueLevel::error));
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));
}

// ============================================================================
// Case 23b — Station plate-thumbnail gate (2026-12-04). The model station
// audits delivered gcode.3mf for a per-plate thumbnail: the <plate> block
// must carry a thumbnail_file field and the referenced PNG must exist in
// Metadata/. The headless engine cannot render one, so the output thumbnail
// is entirely input-sourced (importer mirrors the archive's Metadata/*.png
// into the backup temp dir, exporter copies from there — chain documented on
// validate_plate_thumbnails), and the exporter keys both the output field
// and the PNG copy on PlateData::thumbnail_file. So the engine audits the
// INPUT before slicing:
//   - a plate that does not declare thumbnail_file gets the conventional
//     Metadata/plate_N.png adopted when the archive holds it (reported as a
//     PLATE_THUMBNAIL_ADOPTED tip) — otherwise its PNG would never transit;
//   - a non-empty plate left with no usable thumbnail fails rc=6 with a
//     PLATE_THUMBNAIL_MISSING error whose message names the missing half.
// Variants are crafted at runtime from committed fixtures
// (craft_thumbnail_variant) so no near-duplicate binaries are committed.
// ============================================================================
TEST_CASE("Plate with declared but absent thumbnail PNG rejected (rc 6)", "[integration][slice][fail][thumbnail]")
{
    const std::string base = testutil::tmp_base("thumb_no_png");
    const std::string variant = base + "_src.3mf";
    PathCleanup variant_cleanup(variant);
    craft_thumbnail_variant(std::string(ORCA_TEST_FIXTURE_DIR) + "/accuracy/bistable_hinge.3mf",
                            variant, "Metadata/plate_1.png", false);
    auto r = run_full(variant.c_str(), "thumb_no_png");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 6);
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 0, "PLATE_THUMBNAIL_MISSING", IssueLevel::error));

    // The message names the half that failed — the declaration is there, its
    // file is not — and nothing was adopted.
    REQUIRE(first_issue_message(r->run->stats(), "PLATE_THUMBNAIL_MISSING").find(
                "declares thumbnail_file but that file is not in the 3MF archive") != std::string::npos);
    REQUIRE_FALSE(testutil::has_issue_any(r->run->stats(), "PLATE_THUMBNAIL_ADOPTED"));

    // The condemned plate is visible as a fabricated placeholder (success
    // = false) even though slicing never started.
    REQUIRE(r->run->stats().plates.size() == 1);
    REQUIRE_FALSE(r->run->stats().plates.front().success);
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));
}

TEST_CASE("Plate with PNG but no thumbnail_file declaration is rescued by conventional name",
          "[integration][slice][ok][thumbnail]")
{
    // The PNG stays in the archive; only the declaration is stripped. This is
    // the shape a download pipeline produces (Downloads batch 2026-12-04: 2
    // projects, 23 plates), and the transit chain — keyed on the declaration
    // — used to drop the PNG from the delivered package.
    const std::string base = testutil::tmp_base("thumb_no_attr");
    const std::string variant = base + "_src.3mf";
    PathCleanup variant_cleanup(variant);
    craft_thumbnail_variant(std::string(ORCA_TEST_FIXTURE_DIR) + "/accuracy/bistable_hinge.3mf",
                            variant, "", true);
    auto r = run_full(variant.c_str(), "thumb_no_attr");

    REQUIRE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 0);
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 0, "PLATE_THUMBNAIL_ADOPTED", IssueLevel::tip));
    REQUIRE_FALSE(testutil::has_issue_any(r->run->stats(), "PLATE_THUMBNAIL_MISSING"));
    REQUIRE(boost::filesystem::exists(r->output_file));

    const std::string png = testutil::extract_3mf_entry(r->output_file, "Metadata/plate_1.png");
    REQUIRE(png.compare(0, 4, "\x89PNG", 4) == 0);
    REQUIRE(r->run->stats().plates.front().model_thumbnail == "Metadata/plate_1.png");
}

TEST_CASE("Plate with neither declaration nor PNG rejected (rc 6)", "[integration][slice][fail][thumbnail]")
{
    // Adoption has nothing to take once the conventional PNG is gone as well,
    // so the plate must still fail — and the message must name the other
    // half: the two halves call for different repairs (re-export the project
    // vs. open the plate in the slicer first so a thumbnail is generated).
    const std::string base = testutil::tmp_base("thumb_neither");
    const std::string variant = base + "_src.3mf";
    PathCleanup variant_cleanup(variant);
    craft_thumbnail_variant(std::string(ORCA_TEST_FIXTURE_DIR) + "/accuracy/bistable_hinge.3mf",
                            variant, "Metadata/plate_1.png", true);
    auto r = run_full(variant.c_str(), "thumb_neither");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 6);
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 0, "PLATE_THUMBNAIL_MISSING", IssueLevel::error));
    REQUIRE(first_issue_message(r->run->stats(), "PLATE_THUMBNAIL_MISSING").find(
                "does not declare thumbnail_file and Metadata/plate_1.png is not in the 3MF archive")
            != std::string::npos);
    REQUIRE_FALSE(testutil::has_issue_any(r->run->stats(), "PLATE_THUMBNAIL_ADOPTED"));
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));
}

TEST_CASE("Multi-plate project with undeclared thumbnails is rescued plate by plate",
          "[integration][slice][ok][thumbnail]")
{
    // mixed_filament_two_plate.3mf carries plate_1.png and plate_2.png;
    // stripping both declarations leaves two rescuable plates, and both
    // thumbnails must reach the delivered package.
    const std::string base = testutil::tmp_base("thumb_rescue_2p");
    const std::string variant = base + "_src.3mf";
    PathCleanup variant_cleanup(variant);
    craft_thumbnail_variant(std::string(ORCA_TEST_FIXTURE_DIR) + "/mixed_filament_two_plate.3mf",
                            variant, "", true);
    auto r = run_full(variant.c_str(), "thumb_rescue_2p");

    REQUIRE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 0);
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 0, "PLATE_THUMBNAIL_ADOPTED", IssueLevel::tip));
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 1, "PLATE_THUMBNAIL_ADOPTED", IssueLevel::tip));
    REQUIRE_FALSE(testutil::has_issue_any(r->run->stats(), "PLATE_THUMBNAIL_MISSING"));
    REQUIRE(r->run->stats().plates.size() == 2);

    for (const char* plate : {"plate_1", "plate_2"})
    {
        const std::string png = testutil::extract_3mf_entry(
            r->output_file, std::string("Metadata/") + plate + ".png");
        REQUIRE(png.compare(0, 4, "\x89PNG", 4) == 0);
    }
}

TEST_CASE("Rescued plate does not mask a sibling that has no thumbnail", "[integration][slice][fail][thumbnail]")
{
    // Declarations stripped from both plates and plate_2.png removed: plate 1
    // is rescuable, plate 2 has nothing. The run must still fail, and only
    // plate 2 may carry the error.
    const std::string base = testutil::tmp_base("thumb_rescue_mixed");
    const std::string variant = base + "_src.3mf";
    PathCleanup variant_cleanup(variant);
    craft_thumbnail_variant(std::string(ORCA_TEST_FIXTURE_DIR) + "/mixed_filament_two_plate.3mf",
                            variant, "Metadata/plate_2.png", true);
    auto r = run_full(variant.c_str(), "thumb_rescue_mixed");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 6);
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 1, "PLATE_THUMBNAIL_MISSING", IssueLevel::error));
    REQUIRE_FALSE(testutil::has_plate_issue(r->run->stats(), 0, "PLATE_THUMBNAIL_MISSING", IssueLevel::error));
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 0, "PLATE_THUMBNAIL_ADOPTED", IssueLevel::tip));
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));
}

TEST_CASE("Plateless 3MF without plate_1.png rejected at the thumbnail gate", "[integration][slice][fail][thumbnail][plateless]")
{
    // plateless_single.3mf (regenerated 2026-12-04 with the conventional
    // plate_1.png so the P-22 success path stays green) minus that PNG: the
    // synthesized single plate is non-empty by construction, so the station
    // rule applies to it exactly as to a metadata-declared plate.
    const std::string base = testutil::tmp_base("thumb_plateless");
    const std::string variant = base + "_src.3mf";
    PathCleanup variant_cleanup(variant);
    craft_thumbnail_variant(std::string(ORCA_TEST_FIXTURE_DIR) + "/plateless_single.3mf",
                            variant, "Metadata/plate_1.png", false);
    auto r = run_full(variant.c_str(), "thumb_plateless");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 6);
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 0, "PLATE_THUMBNAIL_MISSING", IssueLevel::error));
    REQUIRE(first_issue_message(r->run->stats(), "PLATE_THUMBNAIL_MISSING").find(
                "no plate metadata and no Metadata/plate_1.png") != std::string::npos);
    // The synthesis itself is still reported (P-22 triage marker survives
    // the rejection).
    REQUIRE(testutil::has_issue_level(r->run->stats(), "PLATE_DATA_SYNTHESIZED", IssueLevel::tip));
}

TEST_CASE("Plateless 3MF with conventional plate_1.png: thumbnail transits to output", "[integration][slice][ok][thumbnail][plateless]")
{
    // Positive transit chain for the synthesized plate: read_3mf_model
    // adopts the conventional PNG when it exists and says so with a tip,
    // decode_plate_thumbnails validates it, and the exporter copies it — the
    // delivered package carries the entry the station audit requires.
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/plateless_single.3mf", "thumb_transit");

    REQUIRE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 0);
    REQUIRE(boost::filesystem::exists(r->output_file));
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 0, "PLATE_THUMBNAIL_ADOPTED", IssueLevel::tip));

    const std::string png = testutil::extract_3mf_entry(r->output_file, "Metadata/plate_1.png");
    REQUIRE(png.size() > 100);
    REQUIRE(png.compare(0, 4, "\x89PNG", 4) == 0);

    // model_thumbnail reports honestly for plateless files once the
    // conventional-name adoption filled the synthesized plate's thumbnail_file.
    REQUIRE(r->run->stats().plates.size() == 1);
    REQUIRE(r->run->stats().plates.front().model_thumbnail == "Metadata/plate_1.png");
}

// ============================================================================
// Case 24 — Hand-crafted layer_config_ranges.xml (geom_above_bed_ok.3mf with
// Metadata/layer_config_ranges.xml injected). The 3MF importer validates
// nothing in that block, and libslic3r's layer_height_profile_from_ranges
// (Slicing.cpp) dereferences option("layer_height") without a null check —
// a range without that key used to kill the engine with SIGSEGV rc 139
// inside Print::validate (verified live 2026-10-08). The engine-side
// sanitize_layer_config_ranges() (read_3mf_model) must fix the range by
// falling back to the global default layer height so the slice completes,
// with a CONFIG_INVALID_LAYER_RANGE warning attributing the change.
// ============================================================================
TEST_CASE("Height range without layer_height no longer crashes; sanitized with warning", "[integration][slice][ok][layer_range]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/layer_range_missing_height.3mf", "lr_missing_height");

    // Pre-fix this was a SIGSEGV (rc 139); the whole regression contract is
    // reaching these assertions at all.
    REQUIRE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 0);
    REQUIRE(boost::filesystem::exists(r->output_file));

    REQUIRE(testutil::has_issue_level(r->run->stats(), "CONFIG_INVALID_LAYER_RANGE", IssueLevel::warning));
}

// ============================================================================
// Case 25 — Same injection vector, but the range is complete and instead
// carries wall/sparse_infill_filament=5 (above the 4 physical filaments).
// Height ranges support physical filaments only, and libslic3r silently
// clamps the id to extruder 1 (Print.cpp extruder collection) — the slice
// itself is unaffected, but the engine must surface the remap as a warning.
// Also locks in that such invalid data does NOT count as mixed-filament
// usage (the height-range path is deliberately absent from
// detect_mixed_filament_usage()).
// ============================================================================
TEST_CASE("Height range with out-of-range filament id slices with visible warning", "[integration][slice][ok][layer_range]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/layer_range_oob_filament.3mf", "lr_oob_filament");

    REQUIRE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 0);
    REQUIRE(boost::filesystem::exists(r->output_file));

    REQUIRE(testutil::has_issue_level(r->run->stats(), "CONFIG_INVALID_LAYER_RANGE", IssueLevel::warning));
    REQUIRE_FALSE(r->run->stats().mixed_filament_used);
}

// ============================================================================
// Case 31 — The positive side of the Case 24/25 sanitizer contract (release-
// review blind spot 2026-10-10: "normal ranges not falsely warned" had zero
// assertions — [layerheight]8's fixture carries no ranges.xml, and the
// filcount multicolor fixture only exercises interior ids). The check is
// `id < 0 || id > num_physical` (sanitize_layer_config_ranges), so id ==
// num_physical is the off-by-one magnet: a `>=` typo would false-warn on the
// LAST physical slot and teach issue consumers to ignore the code. Fixture
// parks every legal boundary: wall=1 (first slot), sparse_infill=4 (==
// num_physical), solid_infill=0 (legal "default"), layer_height present.
// ============================================================================
TEST_CASE("Complete height ranges on the filament-id boundary stay warning-free", "[integration][slice][ok][layer_range]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/layer_range_valid_boundary.3mf", "lr_valid_boundary");

    REQUIRE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 0);
    REQUIRE(boost::filesystem::exists(r->output_file));

    REQUIRE_FALSE(testutil::has_issue_level(r->run->stats(), "CONFIG_INVALID_LAYER_RANGE", IssueLevel::warning));

    // The ranges must also take EFFECT — a sanitizer that dropped them would
    // pass the warning check vacuously. wall comes from slot 1 (engine id 0),
    // sparse infill from slot 4 (engine id 3): both must carry real usage.
    REQUIRE(!r->run->stats().plates.empty());
    std::set<int> used;
    for (const auto& kv : r->run->stats().plates[0].filament_used_g)
        used.insert(kv.first);
    REQUIRE(used.count(0) == 1);
    REQUIRE(used.count(3) == 1);
}

// ============================================================================
// Case 26 — Regression (P-23): MakerWorld / BambuStudio-02.06 / OrcaSlicer
// 2.4.2 exports author <plate> metadata but record no membership
// (<model_instance>) anywhere. Production incident 1e9d9919e7955ce4.3mf:
// every obj_inst_map empty -> "Marked 0 instances printable" -> EMPTY_PLATE
// warning -> exit 6 "No plates completed successfully" with a warnings-only
// JSON (invisible to issue-level consumers). Desktop 2.4.0 slices these fine
// because it ALWAYS rebuilds plate membership geometrically
// (PartPlateList::reload_all_objects; the obj_inst_map restore is commented
// out upstream). rebuild_plate_membership() ports that semantic.
//
// Regressions locked in:
//   1. Success path restored: exit 0, one plate, output produced.
//   2. The fallback is visible as a PLATE_MEMBERSHIP_REBUILT tip.
//   3. Weight sanity: loose 5-40 g bracket (the file's own embedded
//      slice_info golden is 21.04 g on the authoring printer; U1 official
//      preset substitution shifts it — same bracket style as Case 20).
// ============================================================================
TEST_CASE("MakerWorld 3MF without membership slices via geometric rebuild", "[integration][slice][ok][membership]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/1e9d9919e7955ce4.3mf", "mw_membership");

    REQUIRE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 0);
    REQUIRE_FALSE(r->run->any_error());

    REQUIRE(r->run->stats().plates.size() == 1);
    REQUIRE(r->run->stats().plates[0].success);
    REQUIRE(r->run->stats().plates[0].total_filament_g > 5.0);
    REQUIRE(r->run->stats().plates[0].total_filament_g < 40.0);

    REQUIRE(testutil::has_issue_level(r->run->stats(), "PLATE_MEMBERSHIP_REBUILT", IssueLevel::tip));
    REQUIRE(boost::filesystem::exists(r->output_file));
    REQUIRE(boost::filesystem::file_size(r->output_file) > 1000);
}

// ============================================================================
// Case 27 — Membership rebuild with a benign empty sibling (P-23): same
// no-membership shape as Case 26 but two-plate, derived from Case 15's
// fixture by deleting the sole <model_instance> record. The printable cube
// (129.19, 183.71) sits in plate 1's grid cell, so the rebuild assigns it
// there; plate 2 legitimately has nothing and must keep the P-19 warning +
// skip semantics — one empty plate must not sink the rebuilt sibling.
// ============================================================================
TEST_CASE("Membership rebuild assigns the cube and skips the genuinely empty sibling", "[integration][slice][ok][membership]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/slice_membership_rebuilt_2plate.3mf", "membership_2plate");

    REQUIRE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 0);

    REQUIRE(r->run->stats().plates.size() == 1);
    REQUIRE(r->run->stats().plates[0].success);

    REQUIRE(testutil::has_issue_level(r->run->stats(), "PLATE_MEMBERSHIP_REBUILT", IssueLevel::tip));
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 1, "EMPTY_PLATE", IssueLevel::warning));

    REQUIRE(boost::filesystem::exists(r->output_file));
}

// ============================================================================
// Case 28 — Production misaligned-membership 8-plate file (P-24
// always-rebuild): 2d986d79661ffb62.3mf carries NON-EMPTY plate maps that
// disagree with geometry by one grid cell (third-party exporter authored on
// a 260 mm bed grid; every object sits exactly on a cell centre, but the
// metadata claims neighbouring plates). P-23 Fix A trusted the maps and
// failed plates 3/5/8 with BUILD_VOLUME_FULLY_OUTSIDE (exit 6, no product —
// all-or-nothing), while desktop Orca 2.4.0 sliced all 8 plates: the desktop
// loader never restores membership from the file and always reassigns
// geometrically (reload_all_objects). rebuild_plate_membership() now ports
// that semantic wholesale (P-24), so this file must go fully green.
// Desktop cross-check: its gcode.3mf output orders the plates
// black/top/side/marcoLamparaAjustado/orangeQuestion/marcoLampara/
// marcoLamparaInferior/marcoLamparaSuperior — 8 plates, one object each.
// ============================================================================
TEST_CASE("Production 8-plate misaligned membership slices via always-rebuild", "[integration][slice][ok][membership]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/2d986d79661ffb62.3mf", "p24_misaligned8");

    REQUIRE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 0);
    REQUIRE_FALSE(r->run->any_error());

    REQUIRE(r->run->stats().plates.size() == 8);
    for (int i = 0; i < 8; ++i)
    {
        const auto& plate = r->run->stats().plates[i];
        REQUIRE(plate.plate_id == i);
        REQUIRE(plate.success);
        REQUIRE(plate.total_filament_g > 0.0);
        REQUIRE(plate.print_time > 0.0f);
    }

    REQUIRE(testutil::has_issue_level(r->run->stats(), "PLATE_MEMBERSHIP_REBUILT", IssueLevel::tip));
    // Every object lands on some plate cell under the geometric assignment —
    // nothing may be dropped, and the old false positive must be gone.
    REQUIRE_FALSE(testutil::has_issue_level(r->run->stats(), "INSTANCE_NOT_ON_ANY_PLATE", IssueLevel::warning));
    REQUIRE_FALSE(testutil::has_issue_level(r->run->stats(), "BUILD_VOLUME_FULLY_OUTSIDE", IssueLevel::error));

    REQUIRE(boost::filesystem::exists(r->output_file));
    REQUIRE(boost::filesystem::file_size(r->output_file) > 1000);
}

// ============================================================================
// Case 29 — Off-grid instance with a healthy sibling plate (P-24
// non-blocking contract). slice_offgrid_sibling_ok.3mf has two
// membership-less plates: one cube instance dragged off every plate cell
// (world bbox X[-66.5,-39.5], entirely negative) and a second instance on
// plate 2's cell centre. The desktop puts the off-grid cube on its
// unprintable plate and slices the rest (fully-outside does not disable
// slicing — GLCanvas3D.cpp:3973); the engine equivalent is an
// INSTANCE_NOT_ON_ANY_PLATE warning that must NOT sink the good plate.
// The tip must also fire: plate 2's map went memberless -> populated, a
// real assignment change under the before/after diff.
// ============================================================================
TEST_CASE("Off-grid instance warns but sibling plate still slices", "[integration][slice][ok][membership]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/slice_offgrid_sibling_ok.3mf", "offgrid_sibling_ok");

    REQUIRE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 0);
    REQUIRE_FALSE(r->run->any_error());

    // Only the sibling produced; the off-grid instance belongs to no plate,
    // and plate 1's cell is empty -> benign skip, not a failure.
    REQUIRE(r->run->stats().plates.size() == 1);
    REQUIRE(r->run->stats().plates[0].plate_id == 1);
    REQUIRE(r->run->stats().plates[0].success);
    REQUIRE(r->run->stats().plates[0].total_filament_g > 0.0);

    REQUIRE(testutil::has_issue_level(r->run->stats(), "INSTANCE_NOT_ON_ANY_PLATE", IssueLevel::warning));
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 0, "EMPTY_PLATE", IssueLevel::warning));
    REQUIRE(testutil::has_issue_level(r->run->stats(), "PLATE_MEMBERSHIP_REBUILT", IssueLevel::tip));

    REQUIRE(boost::filesystem::exists(r->output_file));
    REQUIRE(boost::filesystem::file_size(r->output_file) > 1000);
}

// ============================================================================
// Case 30 — Sole instance off-grid (P-24 attribution contract).
// slice_offgrid_sole_fail.3mf: single plate, no member records, the only
// cube instance is off every plate cell. The drop itself is a warning —
// the exit-6 comes from the zero-product guard (NO_PLATES_PRODUCED,
// P-23 Fix B), NOT from the off-grid instance. This pins the failure
// classification so the warning can never silently harden into a blocker
// (that would re-create the reverse-parity defect P-24 removed).
// ============================================================================
TEST_CASE("Sole off-grid instance: warning plus zero-product exit 6", "[integration][slice][fail][membership]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/slice_offgrid_sole_fail.3mf", "offgrid_sole_fail");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->any_error());
    REQUIRE(r->run->exit_code() == 6);
    REQUIRE(r->run->stats().plates.empty());

    REQUIRE(testutil::has_issue_level(r->run->stats(), "INSTANCE_NOT_ON_ANY_PLATE", IssueLevel::warning));
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 0, "EMPTY_PLATE", IssueLevel::warning));
    REQUIRE(testutil::has_issue_level(r->run->stats(), "NO_PLATES_PRODUCED", IssueLevel::error));

    // Nothing may be packaged for a zero-product run.
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));
}

// ============================================================================
// Case 32 — The sanitizer's own missing-key guard (P-29, external MR !3
// review F1 2026-10-16). The Case 24/25 fixtures carry "layer_height" in
// their config block, so sanitize_layer_config_ranges()'s
// opt_float("layer_height") never saw an absent key — but m_config at that
// point holds only keys the 3MF block actually wrote
// (Model::read_from_file fills it directly; the defaults backfill in
// normalize_loaded_config runs later, in run() after preset substitution),
// and the const opt_float dereferences option() without a null check
// (fork Config.hpp). layer_range_no_global_key.3mf is Case 24's fixture
// with the global layer_height line deleted: the sanitizer must fall back
// to the FullPrintConfig default instead of dying on the very
// hand-crafted-input class it exists to guard.
// ============================================================================
TEST_CASE("Height range sanitize survives missing global layer_height key", "[integration][slice][ok][layer_range]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/layer_range_no_global_key.3mf", "lr_no_global_key");

    // Pre-fix this was a SIGSEGV (rc 139) inside sanitize_layer_config_ranges;
    // the whole regression contract is reaching these assertions at all.
    REQUIRE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 0);
    REQUIRE(boost::filesystem::exists(r->output_file));

    REQUIRE(testutil::has_issue_level(r->run->stats(), "CONFIG_INVALID_LAYER_RANGE", IssueLevel::warning));
}

// ============================================================================
// Case 33/34 — Preprocess validation collect-all (2026-11-03). Contract: the
// JSON must contain EVERY preprocessing validation error, so a fatal error in
// one check may no longer short-circuit the remaining independent checks.
// Both fixtures are pla_abs_mixed_fail.3mf (temp_mode family) with the plate
// block of model_settings.config carrying print_sequence="by object" (the
// plate-level channel that survives process preset substitution — the same
// mechanism as the print_sequence fixtures; the project_settings copy alone
// is reverted by substitution and does NOT reach print.config()).
//
// Two short-circuit layers were removed:
//   1. run_validation's early returns — a blocking Print::validate error
//      (Case 34: OBJECT_COLLISION_SEQ) used to skip check_print_by_object /
//      check_filament_bed_rules / check_filament_temp_mixing entirely.
//   2. process_plate's build-volume abort (Case 33) — a condemned plate used
//      to skip run_validation wholesale. Print::validate itself is still
//      SKIPPED there on purpose (derived-error suppression: out-of-volume
//      geometry is polluted input for the height/collision checks; see
//      process_plate's condemned-branch comment).
// Plus patch_orphan_plate_issues (D3): a failed plate's placeholder entry in
// plates[] used to carry only its FIRST error issue; the rest stayed in the
// global issues[] only. Subsequent same-plate orphans are now appended.
// ============================================================================

TEST_CASE("Build-volume failure still collects config-check errors", "[integration][slice][fail][collect_all]")
{
    // Cube y-scaled x10 (300mm) straddling the whole 270mm bed in Y, x kept
    // inside the plate grid so membership keeps it: every vertex outside the
    // bed polygon -> Partly_Outside -> BUILD_VOLUME_OUTSIDE_XY (blocking, the
    // plate is condemned). Old behaviour: the two config errors below were
    // never produced for this plate.
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/multi_error/build_volume_by_object_temp_mix.3mf", "collect_all_bv");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->any_error());
    REQUIRE(r->run->exit_code() == 6);
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));

    // Triple collection: build volume + by-object + temp mixing.
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 0, "BUILD_VOLUME_OUTSIDE_XY", IssueLevel::error));
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 0, "PRINT_BY_OBJECT_CAUTION", IssueLevel::error));
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 0, "FILAMENT_TEMP_MIXING", IssueLevel::error));

    // D3: the plate has no slice result, so its placeholder entry in plates[]
    // must carry ALL its error issues, not just the first.
    const SliceOutputStats::PlateStats* placeholder = nullptr;
    for (const auto& p : r->run->stats().plates)
        if (p.plate_id == 0) { placeholder = &p; break; }
    REQUIRE(placeholder != nullptr);
    REQUIRE_FALSE(placeholder->success);
    int placeholder_errors = 0;
    for (const auto& iss : placeholder->issues)
        if (iss.level == IssueLevel::error) ++placeholder_errors;
    REQUIRE(placeholder_errors == 3);

    // Condemned before slicing: no toolpath diagnostics may appear.
    for (const auto& iss : r->run->stats().issues) {
        REQUIRE_FALSE(iss.code == "TOOLPATH_OUTSIDE");
        REQUIRE_FALSE(iss.code == "TOOL_HEIGHT_OUTSIDE");
    }
}

TEST_CASE("Validate-path error still collects config-check errors", "[integration][slice][fail][collect_all]")
{
    // Same two objects in-bed: Print::validate fires the blocking
    // by-object clearance error. Old behaviour: run_validation returned at
    // that point — PRINT_BY_OBJECT_CAUTION and FILAMENT_TEMP_MIXING were
    // never produced. All three must now be reported together.
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/multi_error/validate_by_object_temp_mix.3mf", "collect_all_val");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->any_error());
    REQUIRE(r->run->exit_code() == 6);
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));

    REQUIRE(testutil::has_plate_issue(r->run->stats(), 0, "PRINT_VALIDATE_OBJECT_COLLISION_SEQ", IssueLevel::error));
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 0, "PRINT_BY_OBJECT_CAUTION", IssueLevel::error));
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 0, "FILAMENT_TEMP_MIXING", IssueLevel::error));

    // D3 for the normal path: validate errors orphan their plate too (no
    // slice result), so the placeholder must again carry all three errors.
    const SliceOutputStats::PlateStats* placeholder = nullptr;
    for (const auto& p : r->run->stats().plates)
        if (p.plate_id == 0) { placeholder = &p; break; }
    REQUIRE(placeholder != nullptr);
    REQUIRE_FALSE(placeholder->success);
    int placeholder_errors = 0;
    for (const auto& iss : placeholder->issues)
        if (iss.level == IssueLevel::error) ++placeholder_errors;
    REQUIRE(placeholder_errors == 3);
}

// ============================================================================
// Case 35/36 — P-37 Z-bake NaN guards (2026-11-04). Production context: a
// Snapmaker_Orca-2.4.1 export serialized an instance translation as the
// literal "-nan(ind)" (fe47c91147985294.3mf); glibc strtod parses it back to
// NaN, which every magnitude guard and bbox merge in bake_instance_z_into_mesh
// is blind to (NaN compares false), collapsing the object's z range and
// flinging the mesh by ±DBL_MAX. Two guards landed in df0fc2f: Step 0 resets
// non-finite offset components to 0 (INSTANCE_OFFSET_NON_FINITE) and an
// unusable z range skips the sinking rule (OBJECT_Z_RANGE_INVALID).
//
// The two fixtures pin the two distinct outcomes:
//   Case 35 — NaN on a HEALTHY object: the reset rescues the slice entirely
//             (old code: no rc=0 was reachable — the mesh got flung out of
//             the build volume by the collapsed z range).
//   Case 36 — the production ORIGINAL: the guards do NOT flip it green. The
//             residue object (parts=0 after its negative volumes were dropped
//             at load) is Fully_Outside on its own empty bbox; the delivered
//             fix repaired the FILE (object removed in three places), and
//             "delete only the NaN" was proven insufficient. What the guards
//             add here is diagnosis: both warnings must attribute the corrupt
//             object instead of leaving the misleading build-volume error
//             alone (old code reported exactly that, with nothing else).
// ============================================================================

TEST_CASE("NaN instance offset on healthy object is reset and slices", "[integration][slice][ok][nan_guard]")
{
    // geom_nan_offset_reset_ok.3mf = geom_above_bed_ok.3mf with the single
    // build item's transform z replaced by the literal "-nan(ind)".
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/geom_nan_offset_reset_ok.3mf", "nan_offset_ok");

    // The rescue path: offset z reset to 0, cube lands on the bed, full slice.
    REQUIRE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 0);
    REQUIRE(boost::filesystem::exists(r->output_file));

    REQUIRE(testutil::has_issue_level(r->run->stats(), "INSTANCE_OFFSET_NON_FINITE", IssueLevel::warning));

    // Zero error-level issues at all (measured: only warnings, incl. the
    // intentional below-bed note after the reset). Old code could not reach
    // rc=0 on this input — the NaN-blind z range flung the mesh out of the
    // build volume and condemned the plate.
    for (const auto& iss : r->run->stats().issues)
        REQUIRE(iss.level != IssueLevel::error);
}

TEST_CASE("fe47 original: corrupt residue stays failed but diagnosable", "[integration][slice][fail][nan_guard]")
{
    // Production original (14M, md5 c6dd39b5a2c07f41a3a6092979488c01):
    // NaN instance offset AND a negative-volume residue object whose volumes
    // are all dropped at load (parts=0 → empty bbox). The plate legitimately
    // fails — the guards must not mask a genuinely unprintable file — but the
    // failure must carry the two guard warnings naming the corrupt object.
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/fe47c91147985294.3mf", "fe47_original");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->any_error());
    REQUIRE(r->run->exit_code() == 6);
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));

    // The genuinely-outside residue still reports the build-volume error.
    REQUIRE(testutil::has_plate_issue(r->run->stats(), 0, "BUILD_VOLUME_FULLY_OUTSIDE", IssueLevel::error));

    // The diagnostic contract (old code: the error above was the ONLY signal):
    // both guards fire and attribute the corrupt object.
    REQUIRE(testutil::has_issue_level(r->run->stats(), "INSTANCE_OFFSET_NON_FINITE", IssueLevel::warning));
    REQUIRE(testutil::has_issue_level(r->run->stats(), "OBJECT_Z_RANGE_INVALID", IssueLevel::warning));
}

// ============================================================================
// Case 37 — TOOL_HEIGHT_OUTSIDE triggered via a custom G-code marker
// (2026-11-11). Height violations normally never reach the post-processing
// gate: three earlier layers absorb them —
//   1. pre-process build-volume check (model bbox over printable_height ->
//      BUILD_VOLUME_TOO_HIGH, named, plate condemned at exit 6),
//   2. Print::validate (top slicing plane vs printable_height + 1e-4),
//   3. z-hop is capped below the printable height on U1 official presets
//      (retract_lift_below=269 gates every lift: hop tops out at 269.4 vs
//      printable_height 270.05; GCodeWriter.cpp lift gate).
// Config-key injection (z_hop / machine G-code / process keys) is equally
// dead: the 3mf plate block is a 6-key whitelist and printer/process values
// are wholesale-replaced by presets. What DOES reach the gate: model-level
// custom G-code markers (Metadata/custom_gcode_per_layer.xml, type=4
// Custom) — parsed at bbs_3mf.cpp, copied per plate at PrintApply.cpp:1503
// and spliced verbatim into the layer change (GCode.cpp ";CUSTOM_CODE").
//
// tool_height_custom_gcode_above.3mf = geom_above_bed_ok.3mf repacked with
// one marker: top_z=10 executes `G1 Z271.5 F600` -> moves max_z = 271.5 vs
// printable_height 270.05 (1.45mm margin, preset-drift proof). gcode-body
// verified: the move lands under ";CUSTOM_GCODE" right before the next
// object segment.
//
// The attribution contract under test (this commit): the violation is
// carried by a NON-extrusion, erCustom-tagged move — the h1 policy feeds
// only extrusion moves to the attribution core, so object_name must stay
// EMPTY (an honest "no object's extrusion is too tall" instead of naming
// the nearest innocent object). z_height carries the measured max_z. And
// the bed-outside gate must NOT fire: the move is Z-only, XY stays inside
// the bed — locking the move-filter separation between the two checks.
//
// Repack note: python zipfile whole-archive copy (inner mesh path
// 立方体_2.model verbatim — BBS .rels Target chain), one entry ADDED.
// ============================================================================
TEST_CASE("Tool-height outside via custom G-code: unattributable, single issue", "[integration][slice][fail][toolheight]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/tool_height_custom_gcode_above.3mf", "tool_height_custom");

    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 7);
    REQUIRE(r->run->stats().exit_code == 7);
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));

    REQUIRE(r->run->stats().plates.size() == 1);
    const auto& p = r->run->stats().plates[0];
    REQUIRE_FALSE(p.success);

    int height_issues = 0;
    for (const auto& iss : p.issues)
    {
        if (iss.code == "TOOL_HEIGHT_OUTSIDE" && iss.level == IssueLevel::error)
        {
            ++height_issues;
            // Custom-G-code trigger: no object's EXTRUSION is too tall, so
            // the attribution stays empty rather than guessing (h1 policy).
            // One issue per plate is a contract invariant (error_code
            // aggregation counts occurrences).
            REQUIRE(iss.object_name.empty());
            // 271.5 is exactly representable in float (the measured max_z
            // type) and in double, so an exact compare is safe here.
            REQUIRE(iss.z_height == 271.5);
            REQUIRE(iss.message == "A G-code path goes beyond the max print height. "
                                    "The object may not print correctly.");
        }
        // The move is Z-only: the bed-outside gate must not fire — locks the
        // separation between the two post-processing checks.
        REQUIRE(iss.code != "TOOLPATH_OUTSIDE");
    }
    REQUIRE(height_issues == 1);
}

// ============================================================================
// Case 38 — 32-extruder tool-ordering DP overflow guard (2026-11-16).
// Production context: a U1 palette model declaring 32 filament slots
// (32 sample pucks, one color each) crashed the 2.2.1 delivery with SIGSEGV
// during Print::_make_wipe_tower. Root cause (fork ToolOrdering.cpp,
// solve_extruder_order, inherited from the BS 1.9 import): the Hamilton-path
// DP allocates 2^n x n tables and at n == 32 the table-size expression
// `1 << all_extruders.size()` is undefined behavior — on x86 the shl masks
// the shift count to 0, the tables silently shrink to a single row, and the
// very next line `cache[1][0] = 0.` writes through a heap-garbage vector
// header (faulting write to 0x21/0x31 depending on heap state, hence
// run-to-run-varying crash sites). n in 17..31 is equally broken: the 2^31-
// row allocation explodes. Fix: cap the DP at n <= 16 (tables ~8.4 MB) and
// return the natural (start-extruder-first) order above that.
//
// tool_ordering_32_extruders.3mf = the production file (original md5
// dcf53772f7c069a4cd3adf1f46394cb8) plus an injected station-audit
// thumbnail (plate_1.png + thumbnail_file declaration, 2026-12-04): without
// it the file predates the thumbnail gate and would fail rc=6 before ever
// reaching the ordering path this case guards.
//
// Post-fix contract pinned here (stable under both repo resources 02.03.04
// and delivery resources 02.03.06): the slice COMPLETES (no crash, the
// regression this case guards) and reports the honest pre-existing P-08
// family outcome instead — the 32-filament wipe tower pokes outside the
// printable area because the engine does not clamp tower position
// (wipe-tower-position-clamp-gap, decision pending). If that family is ever
// fixed to clamp/relocate the tower, update the expectations below; the
// invariant that must survive any such change is "no SIGSEGV + filament
// count 32 reached the ordering path".
// ============================================================================
TEST_CASE("Tool-ordering DP overflow: 32-extruder palette model completes honestly", "[integration][slice][fail][toolordering]")
{
    auto r = run_full(ORCA_TEST_FIXTURE_DIR "/tool_ordering_32_extruders.3mf", "tool_ordering_32");

    // No crash IS the regression guard; everything below pins the honest
    // failure shape (rc=7 keep-failed semantics: JSON failure, no published
    // output_file even though a debug gcode.3mf may exist).
    REQUIRE_FALSE(r->run->stats().success);
    REQUIRE(r->run->exit_code() == 7);
    REQUIRE(r->run->stats().exit_code == 7);
    REQUIRE_FALSE(boost::filesystem::exists(r->output_file));

    REQUIRE(r->run->stats().plates.size() == 1);
    const auto& p = r->run->stats().plates[0];
    REQUIRE_FALSE(p.success);

    // No runtime filament-count lock here: condemned plates serialize only
    // plate_id/success/issues (filament_details stays default-empty by the
    // failed-plate contract), so the 32-slot content lock is the fixture
    // md5 in the header comment above.

    int tower_issues = 0;
    for (const auto& iss : p.issues)
    {
        if (iss.code == "TOOLPATH_OUTSIDE" && iss.level == IssueLevel::error)
        {
            ++tower_issues;
            // Tower paths ride the erWipeTower attribution channel; one issue
            // per plate is a contract invariant.
            REQUIRE(iss.object_name == "wipe_tower");
        }
    }
    REQUIRE(tower_issues == 1);
}
