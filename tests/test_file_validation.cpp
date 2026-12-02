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

static const char* kResources = ORCA_TEST_RESOURCES;

namespace {

// Run the full pipeline on an input; return the engine for inspection.
EngineRun run_on(const std::string& input_file)
{
    Slic3r::set_resources_dir(kResources);
    Slic3r::set_data_dir(kResources);

    EngineConfig cfg;
    cfg.input_file = input_file;
    cfg.max_size_mb = 0;
    cfg.temp_dir = "/tmp";

    EngineRun r;
    r.engine = std::make_unique<SliceEngine>(cfg, r.temp_files);
    r.engine->run();
    return r;
}

bool has_issue(const SliceOutputStats& s, const std::string& code)
{
    for (const auto& iss : s.issues)
        if (iss.code == code && iss.level == IssueLevel::error)
            return true;
    return false;
}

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
void make_zip_slip_3mf(const std::string& src, const std::string& dst)
{
    boost::filesystem::remove(dst);
    const std::string cmd =
        "python3 -c \"import zipfile,zlib,struct;"
        "src='" + src + "';dst='" + dst + "';"
        "member=b'Auxiliaries/evil.png';"
        "escape=b'Auxiliaries/../../../../tmp/orca_b5_escape.png';"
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
    auto e = run_on(std::string(ORCA_TEST_FIXTURE_DIR) + "/file_validation/wrong_extension.4mf");
    assert_rejected(*e);
    REQUIRE(has_issue(e->stats(), "FORMAT_REJECTED"));
}

TEST_CASE("Zip file (.zip) rejected as FORMAT_REJECTED", "[integration][fileval]")
{
    auto e = run_on(std::string(ORCA_TEST_FIXTURE_DIR) + "/file_validation/actually_zip.zip");
    assert_rejected(*e);
    REQUIRE(has_issue(e->stats(), "FORMAT_REJECTED"));
}

// --- LOAD_3MF_ERROR: .3mf that fails to parse or has no geometry. ---------

TEST_CASE("Empty 3mf rejected as LOAD_3MF_ERROR", "[integration][fileval]")
{
    auto e = run_on(std::string(ORCA_TEST_FIXTURE_DIR) + "/file_validation/empty_3mf.3mf");
    assert_rejected(*e);
    REQUIRE(has_issue(e->stats(), "LOAD_3MF_ERROR"));
}

TEST_CASE("3mf with no model objects rejected as LOAD_3MF_ERROR", "[integration][fileval]")
{
    // Fixture name says "no model objects" but the engine actually fails inside
    // read_from_file (parse throws) before reaching the objects.empty() check,
    // so the code is LOAD_3MF_ERROR, not MODEL_EMPTY. Pinned to measured behavior.
    auto e = run_on(std::string(ORCA_TEST_FIXTURE_DIR) + "/file_validation/no_model_objects.3mf");
    assert_rejected(*e);
    REQUIRE(has_issue(e->stats(), "LOAD_3MF_ERROR"));
}

TEST_CASE("3mf with no model data rejected as LOAD_3MF_ERROR", "[integration][fileval]")
{
    auto e = run_on(std::string(ORCA_TEST_FIXTURE_DIR) + "/file_validation/no_model_data.3mf");
    assert_rejected(*e);
    REQUIRE(has_issue(e->stats(), "LOAD_3MF_ERROR"));
}

// --- gcode.3mf mistaken as input: in-repo fixture (was external + SKIP). ----

TEST_CASE("gcode.3mf as input rejected as LOAD_3MF_ERROR", "[integration][fileval]")
{
    // Small in-repo slice-output artifact (72KB, replaces the former ~37MB
    // external-pool fixture). A real slicing output carries no model objects —
    // the loader must reject it with the dedicated guidance message.
    auto e = run_on(std::string(ORCA_TEST_FIXTURE_DIR) + "/file_validation/gcode_output_as_input.3mf");
    assert_rejected(*e);
    REQUIRE(has_issue(e->stats(), "LOAD_3MF_ERROR"));
}

// --- Archive preflight: B5 zip-slip via Unicode extra path. ----------------

TEST_CASE("Zip-slip via Unicode extra path rejected before extraction", "[integration][fileval]")
{
    const std::string injected = "/tmp/orca_test_fileval_zipslip.3mf";
    const std::string escaped  = "/tmp/orca_b5_escape.png";
    boost::filesystem::remove(escaped);
    make_zip_slip_3mf(std::string(ORCA_TEST_FIXTURE_DIR) + "/gcode_security/rce_postprocess.3mf",
                      injected);

    auto e = run_on(injected);
    assert_rejected(*e);
    REQUIRE(has_issue(e->stats(), "LOAD_3MF_ERROR"));
    REQUIRE_FALSE(boost::filesystem::exists(escaped));
}
