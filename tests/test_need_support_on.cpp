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
#include "TestHelpers.hpp"

namespace {

// EngineRun plus the artifact path derived from the same base string. The
// base is process-unique, so a cross-process leftover cannot exist; the
// pre-clean only keeps the path clean if the case is re-executed in-process
// (an occupied path would silently relocate the output, P-17 trap).
struct NeedSupportRun
{
    EngineRun run;      // destruction order: engine before temp_files
    std::string output_file;
};

NeedSupportRun run_on(const std::string& input_file, const char* tag)
{
    const std::string base = testutil::tmp_base(std::string("needsupport_") + tag);
    boost::system::error_code ec;
    boost::filesystem::remove(base + ".gcode.3mf", ec);
    boost::filesystem::remove(base + ".json", ec);
    boost::filesystem::remove(base + ".log", ec);

    NeedSupportRun r;
    testutil::run_engine_on(r.run, input_file, base);
    r.output_file = base + ".gcode.3mf";
    return r;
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
    REQUIRE_FALSE(testutil::has_plate_issue(e.run->stats(), 0, "PRINT_NEED_SUPPORT_ON",
                                            IssueLevel::warning));
    REQUIRE_FALSE(testutil::has_plate_issue(e.run->stats(), 0, "PRINT_WARNING",
                                            IssueLevel::warning));
}
