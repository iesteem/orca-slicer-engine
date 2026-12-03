/**
 * @file test_file_validation.cpp
 * @brief Integration test for input-file / load failure paths.
 *
 * Drives the full run() on deliberately-invalid inputs and asserts the engine
 * rejects each with EXIT_LOAD_ERROR (3) and the correct issue code. Two failure
 * classes are covered:
 *   - FORMAT_REJECTED: wrong file extension (.4mf, .zip) — caught by
 *     validate_input_file before any 3MF parsing.
 *   - LOAD_3MF_ERROR: a .3mf that parses-fails or yields no geometry — caught
 *     inside read_3mf_model (Model::read_from_file throws, or the gcode.3mf
 *     "empty" detection fires).
 *
 * Outcomes measured 2026-08-07; assertions pin exit code + issue code (stable
 * contracts), not exact message text.
 * Tag: [integration][fileval].
 */

#include <catch_amalgamated.hpp>

#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include <boost/filesystem.hpp>

#include "libslic3r/Utils.hpp"

#include "Types.hpp"                   // Issue, IssueLevel, EXIT_LOAD_ERROR
#include "SliceEngine.hpp"
#include "TestEngineRun.hpp"
#include "TestHelpers.hpp"

namespace {

// Assert the common rejection contract: exit 3, any_error, no success, no
// output plates.
void assert_rejected(const SliceEngine& e)
{
    REQUIRE(e.exit_code() == EXIT_LOAD_ERROR);
    REQUIRE(e.any_error());
    REQUIRE_FALSE(e.stats().success);
}

// Whole-archive copy plus one Auxiliaries/ member whose 0x7075 Unicode extra
// path escapes the extraction root. The ordinary member name stays benign, so
// only the extra-field check in validate_archive_safety() can reject it (B5).
// escape_path is test-owned and unique per process. Hop count matters: the
// fork roots Auxiliaries under <temporary_dir>/tmp/snapmaker_orca_model/
// <date>/<time#pid#id>/Auxiliaries (Model.cpp get_backup_path), and the tests
// run with temporary_dir=/tmp — six components below '/'. SIX '..' therefore
// land at '/', and the trailing escape_path.substr(1) resolves to the asserted
// /tmp/<name>. Four hops would land in /tmp/tmp/tmp/<name>, where the
// no-escape assertion could never observe a write (2026-12-02 review).
void make_zip_slip_3mf(const std::string& src, const std::string& dst,
                       const std::string& escape_path)
{
    boost::filesystem::remove(dst);
    const std::string member_escape = "Auxiliaries/../../../../../../" + escape_path.substr(1);
    const std::string cmd =
        "python3 -c \"import zipfile,zlib,struct;"
        "src='" + src + "';dst='" + dst + "';"
        "member=b'Auxiliaries/evil.png';"
        "escape=b'" + member_escape + "';"
        "crc=zlib.crc32(member)&0xffffffff;"
        "extra=struct.pack('<HH',0x7075,5+len(escape))+b'\\x01'+struct.pack('<I',crc)+escape;"
        "zi=zipfile.ZipInfo('Auxiliaries/evil.png');"
        "zi.compress_type=zipfile.ZIP_DEFLATED;zi.extra=extra;"
        "zin=zipfile.ZipFile(src);o=zipfile.ZipFile(dst,'w',zipfile.ZIP_DEFLATED);"
        "[o.writestr(i,zin.read(i.filename)) for i in zin.infolist()];"
        "o.writestr(zi,b'not-a-real-png');o.close()\"";
    REQUIRE(std::system(cmd.c_str()) == 0);
}
} // namespace

// --- FORMAT_REJECTED: extension is not .3mf (case-insensitive). -----------

TEST_CASE("Wrong extension (.4mf) rejected as FORMAT_REJECTED", "[integration][fileval]")
{
    EngineRun e;
    testutil::run_engine_on(
        e, std::string(ORCA_TEST_FIXTURE_DIR) + "/file_validation/wrong_extension.4mf",
        testutil::tmp_base("fileval_wrong_extension"));
    assert_rejected(*e);
    REQUIRE(testutil::has_issue_error(e->stats(), "FORMAT_REJECTED"));
}

TEST_CASE("Zip file (.zip) rejected as FORMAT_REJECTED", "[integration][fileval]")
{
    EngineRun e;
    testutil::run_engine_on(
        e, std::string(ORCA_TEST_FIXTURE_DIR) + "/file_validation/actually_zip.zip",
        testutil::tmp_base("fileval_actually_zip"));
    assert_rejected(*e);
    REQUIRE(testutil::has_issue_error(e->stats(), "FORMAT_REJECTED"));
}

// --- LOAD_3MF_ERROR: .3mf that fails to parse or has no geometry. ---------

TEST_CASE("Empty 3mf rejected as LOAD_3MF_ERROR", "[integration][fileval]")
{
    EngineRun e;
    testutil::run_engine_on(
        e, std::string(ORCA_TEST_FIXTURE_DIR) + "/file_validation/empty_3mf.3mf",
        testutil::tmp_base("fileval_empty_3mf"));
    assert_rejected(*e);
    REQUIRE(testutil::has_issue_error(e->stats(), "LOAD_3MF_ERROR"));
}

TEST_CASE("3mf with no model objects rejected as LOAD_3MF_ERROR", "[integration][fileval]")
{
    // Fixture name says "no model objects" but the engine actually fails inside
    // read_from_file (parse throws) before reaching the objects.empty() check,
    // so the code is LOAD_3MF_ERROR, not MODEL_EMPTY. Pinned to measured behavior.
    EngineRun e;
    testutil::run_engine_on(
        e, std::string(ORCA_TEST_FIXTURE_DIR) + "/file_validation/no_model_objects.3mf",
        testutil::tmp_base("fileval_no_model_objects"));
    assert_rejected(*e);
    REQUIRE(testutil::has_issue_error(e->stats(), "LOAD_3MF_ERROR"));
}

TEST_CASE("3mf with no model data rejected as LOAD_3MF_ERROR", "[integration][fileval]")
{
    EngineRun e;
    testutil::run_engine_on(
        e, std::string(ORCA_TEST_FIXTURE_DIR) + "/file_validation/no_model_data.3mf",
        testutil::tmp_base("fileval_no_model_data"));
    assert_rejected(*e);
    REQUIRE(testutil::has_issue_error(e->stats(), "LOAD_3MF_ERROR"));
}

// --- gcode.3mf mistaken as input: in-repo fixture (was external + SKIP). ----

TEST_CASE("gcode.3mf as input rejected as LOAD_3MF_ERROR", "[integration][fileval]")
{
    // Small in-repo slice-output artifact (72KB, replaces the former ~37MB
    // external-pool fixture). A real slicing output carries no model objects —
    // the loader must reject it with the dedicated guidance message.
    EngineRun e;
    testutil::run_engine_on(
        e, std::string(ORCA_TEST_FIXTURE_DIR) + "/file_validation/gcode_output_as_input.3mf",
        testutil::tmp_base("fileval_gcode_output_as_input"));
    assert_rejected(*e);
    REQUIRE(testutil::has_issue_error(e->stats(), "LOAD_3MF_ERROR"));
}

// --- Archive preflight: B5 zip-slip via Unicode extra path. ----------------

TEST_CASE("Zip-slip via Unicode extra path rejected before extraction", "[integration][fileval]")
{
    const std::string base     = testutil::tmp_base("fileval_zipslip");
    const std::string injected = base + ".3mf";
    const std::string escaped  = testutil::tmp_base("fileval_b5_escape");
    boost::system::error_code ec;
    boost::filesystem::remove(injected, ec);
    boost::filesystem::remove(escaped, ec);
    make_zip_slip_3mf(std::string(ORCA_TEST_FIXTURE_DIR) + "/gcode_security/rce_postprocess.3mf",
                      injected, escaped);

    EngineRun e;
    testutil::run_engine_on(e, injected, base);
    assert_rejected(*e);
    REQUIRE(testutil::has_issue_error(e->stats(), "LOAD_3MF_ERROR"));
    REQUIRE_FALSE(boost::filesystem::exists(escaped));
}
