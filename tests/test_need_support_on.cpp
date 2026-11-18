/**
 * @file test_need_support_on.cpp
 * @brief Integration test: floating geometry with effective support OFF is a
 * delivery error (PRINT_NEED_SUPPORT_ON, rc=7), not a dismissable warning.
 *
 * Background (2026-11-18): PrintObject::generate_support_material emits a
 * SlicingNeedSupportOn warning (NON_CRITICAL; desktop shows a popup) when
 * TreeSupport detection finds sharp tails / cantilevers / large overhangs AND
 * effective support is off. The engine escalates it in collect_print_warnings
 * to an error in the post-slice bucket — same mechanics as
 * PRINT_EMPTY_GCODE_LAYERS: rc=7, JSON failure, no gcode.3mf packaged.
 *
 * The "effective" part matters: floating_regions_support_off.3mf (production
 * file verbatim, md5 b95c441c8dcb1464d7ef02dbde782e59) declares
 * enable_support=1 in BOTH project_settings.config and per-plate
 * process_settings_1.config, but different_settings_to_system[0] does not
 * list enable_support — official-preset substitution therefore applies the
 * preset's enable_support=0, the support-necessity check runs, the warning
 * fires. That chain (declared=1, effective=0) is pinned here; if preset
 * substitution ever starts honouring per-plate settings or the [0]
 * recording, this fixture slices green and the case must be re-pointed,
 * not deleted.
 *
 * Tag: [integration][support].
 */

#include <catch_amalgamated.hpp>

#include <memory>
#include <string>
#include <vector>

#include <boost/filesystem.hpp>

#include "libslic3r/Utils.hpp"

#include "Types.hpp"                   // IssueLevel, EXIT_POSTPROCESS_ERROR
#include "SliceEngine.hpp"
#include "TestEngineRun.hpp"

static const char* kResources = ORCA_TEST_RESOURCES;

namespace {

// Same shape as test_unsupported.cpp's run_on, with the stale-artifact
// pre-clean from test_slice_e2e.cpp: a leftover gcode.3mf from a killed
// previous run must not satisfy the non-existence assertions below.
struct NeedSupportRun
{
    EngineRun run;      // destruction order: engine before temp_files
    std::string output_file;
};

NeedSupportRun run_on(const std::string& input_file, const char* tag)
{
    Slic3r::set_resources_dir(kResources);
    Slic3r::set_data_dir(kResources);

    std::string base = std::string("/tmp/orca_test_needsupport_") + tag;
    boost::system::error_code ec;
    boost::filesystem::remove(base + ".gcode.3mf", ec);

    EngineConfig cfg;
    cfg.input_file = input_file;
    cfg.max_size_mb = 0;
    cfg.temp_dir = "/tmp";
    cfg.output_base = base;

    NeedSupportRun r;
    r.run.engine = std::make_unique<SliceEngine>(cfg, r.run.temp_files);
    r.run.engine->run();
    r.output_file = base + ".gcode.3mf";
    return r;
}

bool has_plate_issue(const SliceOutputStats& s, int plate_id, const std::string& code, IssueLevel level)
{
    for (const auto& iss : s.issues)
        if (iss.plate_id == plate_id && iss.code == code && iss.level == level)
            return true;
    return false;
}

} // namespace

TEST_CASE("Floating regions with support off: rc=7 error, not a dismissable warning",
          "[integration][support][fail]")
{
    auto e = run_on(std::string(ORCA_TEST_FIXTURE_DIR) + "/floating_regions_support_off.3mf", "float_off");

    // Delivery-failure shape: rc=7, JSON-level failure, no packaged output.
    REQUIRE_FALSE(e.run->stats().success);
    REQUIRE(e.run->exit_code() == EXIT_POSTPROCESS_ERROR);
    REQUIRE(e.run->exit_code() == 7);
    REQUIRE(e.run->stats().exit_code == 7);
    REQUIRE_FALSE(boost::filesystem::exists(e.output_file));

    REQUIRE(e.run->stats().plates.size() == 1);
    const auto& p = e.run->stats().plates[0];
    REQUIRE_FALSE(p.success);

    // Exactly one PRINT_NEED_SUPPORT_ON error on the plate (single object →
    // single warning; duplicates would mean double-grading).
    int need_support_errors = 0;
    for (const auto& iss : p.issues)
    {
        if (iss.code == "PRINT_NEED_SUPPORT_ON")
        {
            ++need_support_errors;
            REQUIRE(iss.level == IssueLevel::error);
            // The upstream message names the object and the reason family
            // ("floating regions" / "floating cantilever" / "large
            // overhangs"); the escalation prefix is engine-added.
            REQUIRE(iss.message.find("Support required but not enabled: ") == 0);
        }
    }
    REQUIRE(need_support_errors == 1);

    // The generic sinks must NOT have swallowed a copy: before the
    // escalation this exact warning landed in PRINT_WARNING as level=warning.
    REQUIRE_FALSE(has_plate_issue(e.run->stats(), 0, "PRINT_NEED_SUPPORT_ON", IssueLevel::warning));
    REQUIRE_FALSE(has_plate_issue(e.run->stats(), 0, "PRINT_WARNING", IssueLevel::warning));
}
