/**
 * @file test_cli.cpp
 * @brief Integration tests driving the BUILT orca-slice-engine executable
 * (main.c consumer layer), covering CLI-layer defects from the 2026-09-16
 * review that unit tests cannot reach:
 *   - (N1) params snprintf accumulation overflow (stack OOB write) — long
 *          paths produced invalid/underminated params JSON
 *   - (C)  no JSON string escaping — Windows-style backslash paths
 *          ("\o" etc.) made the params JSON unparseable
 *   - (C)  atoi() accepted garbage silently ("-t abc" == 0) and negatives
 *   - (C)  "-f bogus" silently mapped to gcode.3mf
 *   - #18  "-p" plate selection was ignored end-to-end (C API wiring);
 *          the flag itself was removed 2026-09-30 (CLI always slices all
 *          plates; single-plate coverage lives at C API/engine level, and
 *          the removed flag must be rejected — see the deprecated test below)
 *
 * The exe path is injected via ORCA_ENGINE_EXE at build time.
 * Tag: [integration][cli].
 */

#include <catch_amalgamated.hpp>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <sys/wait.h>

#include <boost/filesystem.hpp>
#include <nlohmann/json.hpp>

#include "TestHelpers.hpp"

namespace {

struct CliResult
{
    int status = -1;   // raw wait status from system()
    bool exited = false;
    int exit_code = -1;
    std::string out;   // combined stdout+stderr
};

// Per-process capture file for run_cli(). Function-local static: run_cli()
// writes it and every test's cleanup rm() must reference the SAME string; a
// fixed literal collided across concurrent test processes (parallel-session
// false red, smell D6).
const std::string& cli_capture_path()
{
    static const std::string path = testutil::tmp_base("cli_capture");
    return path;
}

CliResult run_cli(const std::string& args)
{
    CliResult r;
    const std::string cmd = std::string("\"" ORCA_ENGINE_EXE "\" ") + args + " > " + cli_capture_path() + " 2>&1";
    r.status = std::system(cmd.c_str());
    if (WIFEXITED(r.status))
    {
        r.exited = true;
        r.exit_code = WEXITSTATUS(r.status);
    }
    std::ifstream f(cli_capture_path());
    r.out = std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return r;
}

void rm(const std::string& p)
{
    boost::system::error_code ec;
    boost::filesystem::remove(p, ec);
}

std::string read_file(const std::string& p)
{
    std::ifstream f(p);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

} // namespace

// ============================================================================
// (C) JSON escaping — a log path containing backslashes (typical Windows
// absolute path) must not corrupt the params JSON. Pre-fix: "\o" is an
// illegal JSON escape → parse_params fails → "Failed to parse params JSON"
// and exit 1. Post-fix the slice proceeds and succeeds.
// ============================================================================

TEST_CASE("CLI: backslash log path survives params JSON (escaping)", "[integration][cli][escaping]")
{
    // Literal backslash in the file name — legal on Linux, fatal to JSON.
    const std::string base = testutil::tmp_base("cli_esc");
    CliResult r = run_cli(std::string("\"") + ORCA_TEST_FIXTURE + "\" -r \"" ORCA_TEST_RESOURCES_ROOT
                          + "\" -o " + base + " --log '" + base + "\\o1'");

    INFO(r.out);
    REQUIRE(r.exited);
    REQUIRE(r.out.find("Failed to parse params JSON") == std::string::npos);
    REQUIRE(r.exit_code == 0);

    rm(base + ".gcode.3mf");
    rm(base + ".json");
    rm(base + ".log");
    rm(base + "\\o1.log");
}

// ============================================================================
// (N1) snprintf accumulation overflow — combined log/json paths longer than
// the params buffer used to push pos past its end, producing an unterminated
// (out-of-bounds-written) buffer and unparseable JSON. Post-fix the params
// JSON is always well-formed; the slice then fails later for honest reasons
// (output dir does not exist), never with a params parse error or a signal.
// ============================================================================

TEST_CASE("CLI: overflowing path lengths keep params JSON well-formed", "[integration][cli][overflow]")
{
    // ~2400 chars of <255-char components: valid shape, but log+json
    // derivations far exceed the 2048-byte params buffer.
    std::string long_path = testutil::tmp_base("cli_long") + "/";
    for (int i = 0; i < 14; ++i)
        long_path += std::string(180, 'a') + "/";
    long_path += "out";

    CliResult r = run_cli(std::string("\"") + ORCA_TEST_FIXTURE + "\" -r \"" ORCA_TEST_RESOURCES_ROOT
                          + "\" -o '" + long_path + "'");

    INFO(r.out);
    REQUIRE(r.exited);                                        // no stack-smash crash
    REQUIRE(r.out.find("Failed to parse params JSON") == std::string::npos);
    REQUIRE(r.exit_code != 1);                                // honest later failure, not args
}

// ============================================================================
// (C) atoi validation — non-numeric and negative values must be rejected
// with a clear message, not silently coerced to 0 / accepted.
// ============================================================================

TEST_CASE("CLI: non-numeric timeout rejected", "[integration][cli][validation]")
{
    const std::string base = testutil::tmp_base("cli_v_timeout_nan");
    CliResult r = run_cli(std::string("\"") + ORCA_TEST_FIXTURE + "\" -r \"" ORCA_TEST_RESOURCES_ROOT
                          + "\" -o " + base + " -t 10x");
    INFO(r.out);
    REQUIRE(r.exited);
    REQUIRE(r.exit_code == 1);
    REQUIRE(r.out.find("nvalid") != std::string::npos);
}

TEST_CASE("CLI: negative timeout rejected", "[integration][cli][validation]")
{
    const std::string base = testutil::tmp_base("cli_v_timeout_neg");
    CliResult r = run_cli(std::string("\"") + ORCA_TEST_FIXTURE + "\" -r \"" ORCA_TEST_RESOURCES_ROOT
                          + "\" -o " + base + " -t -5");
    INFO(r.out);
    REQUIRE(r.exited);
    REQUIRE(r.exit_code == 1);
    REQUIRE(r.out.find("nvalid") != std::string::npos);
}

TEST_CASE("CLI: negative max-size rejected", "[integration][cli][validation]")
{
    const std::string base = testutil::tmp_base("cli_v_maxsize_neg");
    CliResult r = run_cli(std::string("\"") + ORCA_TEST_FIXTURE + "\" -r \"" ORCA_TEST_RESOURCES_ROOT
                          + "\" -o " + base + " --max-size -3");
    INFO(r.out);
    REQUIRE(r.exited);
    REQUIRE(r.exit_code == 1);
    REQUIRE(r.out.find("nvalid") != std::string::npos);
}

TEST_CASE("CLI: unknown -f format rejected", "[integration][cli][validation]")
{
    const std::string base = testutil::tmp_base("cli_v_fmt_bogus");
    CliResult r = run_cli(std::string("\"") + ORCA_TEST_FIXTURE + "\" -r \"" ORCA_TEST_RESOURCES_ROOT
                          + "\" -o " + base + " -f bogus");
    INFO(r.out);
    REQUIRE(r.exited);
    REQUIRE(r.exit_code == 1);
    REQUIRE(r.out.find("format") != std::string::npos);
}

// "gcode" (bare G-code artifact) was removed 2026-12-02 with the already-dead
// OutputFormat field: plate selection was the only mode that produced a bare
// .gcode, and it was removed 2026-11-11. The CLI now rejects the value
// explicitly instead of accepting it as a no-op — the artifact is always the
// .gcode.3mf package.
TEST_CASE("CLI: removed -f gcode rejected at parse time", "[integration][cli][validation]")
{
    const std::string base = testutil::tmp_base("cli_fmt");
    rm(base + ".gcode.3mf");
    rm(base + ".json");
    rm(base + ".log");

    CliResult r = run_cli(std::string("\"") + ORCA_TEST_FIXTURE + "\" -r \"" ORCA_TEST_RESOURCES_ROOT
                          + "\" -o " + base + " -f gcode");
    INFO(r.out);
    REQUIRE(r.exited);
    REQUIRE(r.exit_code == 1);
    REQUIRE(r.out.find("removed") != std::string::npos);
    REQUIRE(r.out.find("gcode.3mf") != std::string::npos);
    // Rejection is at parse time: no artifact may be produced.
    REQUIRE_FALSE(boost::filesystem::exists(base + ".gcode.3mf"));
}

// ============================================================================
// (external MR !3 review F4, fixed 2026-10-20) A required-value option ending
// the command line bare used to be silently swallowed by the "++i < argc"
// guard — the call sliced on defaults instead of erroring, contradicting the
// strict-validation posture (-p explicitly rejected, garbage integers
// rejected). All six option groups now exit 1 naming the exact flag form.
// GENERATE runs each flag as an independent case: one regression must not
// mask the other nine. --log/-j keep their documented optional-value
// semantics — bare --log is pinned below, bare -j by the P-28 json test.
// ============================================================================

TEST_CASE("CLI: value-taking option ending command line bare is rejected", "[integration][cli][validation]")
{
    const char* flag = GENERATE("-t", "--timeout", "--max-size", "--cancel-file",
                                "-o", "--output", "-f", "--format", "-r", "--resources");

    // Pre-clean: GENERATE re-runs this body with the same process-unique base,
    // so a prior iteration's artifact must not turn the no-product assertion
    // below into a false failure (test-artifact-stale-trap).
    const std::string base = testutil::tmp_base("cli_v_bare");
    rm(base + ".gcode.3mf");

    // Full valid context with the bare flag last — the exact caller bug shape.
    CliResult r = run_cli(std::string("\"") + ORCA_TEST_FIXTURE + "\" -r \"" ORCA_TEST_RESOURCES_ROOT
                          + "\" -o " + base + " " + flag);
    INFO(r.out);
    REQUIRE(r.exited);
    REQUIRE(r.exit_code == 1);
    REQUIRE(r.out.find(std::string("option ") + flag + " requires a value") != std::string::npos);
    // The rejection must happen at parse time — never a silent default slice.
    REQUIRE_FALSE(boost::filesystem::exists(base + ".gcode.3mf"));

    rm(cli_capture_path());
}

TEST_CASE("CLI: bare --log keeps optional-value semantics and proceeds", "[integration][cli][validation]")
{
    // --log's value is optional by contract: a bare flag must NOT trip the
    // missing-value rejection the six groups above rely on — it proceeds
    // until an honest later failure (no input file in this invocation).
    CliResult r = run_cli("--log");
    INFO(r.out);
    REQUIRE(r.exited);
    REQUIRE(r.exit_code == 1);
    REQUIRE(r.out.find("requires a value") == std::string::npos);
    REQUIRE(r.out.find("input file required") != std::string::npos);

    rm(cli_capture_path());
}

// ============================================================================
// Removed -p/--plate flag — removed 2026-09-30. The CLI always slices all
// plates. Unlike other unknown options (silently ignored, see the deprecated
// flag test below), -p is REJECTED: honoring-by-ignoring would silently widen
// a single-plate request to all plates (N x work, different artifact name
// "-p<N>" suffix gone, different exit-code semantics). This is the one
// documented exception to ignore-unknown-options. Plate selection followed
// on the C API side on 2026-11-11: params_json "plate_id" > 0 is likewise
// rejected (test_c_api.cpp); it no longer exists on any entry point.
// ============================================================================

TEST_CASE("CLI: removed -p/--plate rejected with exit 1", "[integration][cli][deprecated]")
{
    const std::string base = testutil::tmp_base("cli_rm");
    rm(base + ".gcode.3mf");  // pre-clean: stale leftovers must not satisfy assertions
    CliResult r = run_cli(std::string("\"") + ORCA_TEST_FIXTURE + "\" -r \"" ORCA_TEST_RESOURCES_ROOT
                          + "\" -o " + base + " -p 2");
    INFO(r.out);
    REQUIRE(r.exited);
    REQUIRE(r.exit_code == 1);
    REQUIRE(r.out.find("removed") != std::string::npos);
    REQUIRE(r.out.find("all plates") != std::string::npos);
    REQUIRE_FALSE(boost::filesystem::exists(base + ".gcode.3mf"));

    rm(base + ".json");
    rm(base + ".log");
    rm(cli_capture_path());
}

// ============================================================================
// Unknown options are rejected with exit 1 (2026-11-06, smell batch 2 A3).
// Until now main.c silently ignored unknown dash-options, so callers passing
// removed flags (e.g. --skip-preset-substitution, removed 2026-09-29) or
// typos got a normal all-plates slice with exit 0 and never noticed. Every
// option must now be known — breaking for callers relying on silent
// tolerance. (Pre-A3 this test pinned the opposite contract: silent ignore,
// exit 0, artifact produced.)
// ============================================================================

TEST_CASE("CLI: unknown option rejected with exit 1 (no silent ignore)", "[integration][cli]")
{
    const std::string base = testutil::tmp_base("cli_dep");
    CliResult r = run_cli(std::string("\"") + ORCA_TEST_FIXTURE + "\" -r \"" ORCA_TEST_RESOURCES_ROOT
                          + "\" -o " + base + " --skip-preset-substitution");
    INFO(r.out);
    REQUIRE(r.exited);
    REQUIRE(r.exit_code == 1);
    REQUIRE(r.out.find("unknown option") != std::string::npos);
    REQUIRE(r.out.find("--skip-preset-substitution") != std::string::npos);
    // Rejected at parse time, before any slicing or output
    REQUIRE_FALSE(boost::filesystem::exists(base + ".gcode.3mf"));

    rm(cli_capture_path());
}

// ============================================================================
// --keep-failed-gcode3mf debug hatch (2026-10-20). Opt-in forensics in the
// spirit of ORCA_KEEP_FAILED_GCODE (P-27): on a run ending rc=7
// (postprocess-flagged unusable, per-plate G-code exists — here
// toolpath_outside_mixed_7855, plate 1 TOOLPATH_OUTSIDE) the gcode.3mf is
// written for toolpath inspection. Contract-neutral by design: rc stays 7
// and the JSON keeps success=false / output_file="" — the flag-off run
// suppresses the artifact entirely (pinned in test_c_api's exit_code cases;
// e2e Case 7 pins rc=6 suppression). End-to-end plumbing: main.c flag →
// params key keep_failed_gcode3mf → EngineConfig → finalize_output gate.
// ============================================================================
// ============================================================================
// Unwritable output directory (2026-11-16, rc=134 defect). Vector: a regular
// FILE sitting where the output DIRECTORY would go — ENOTDIR fails for every
// uid, so the test stays valid even when the suite runs as root (a chmod-555
// vector would not). Pre-fix chain: boost.log's file backend threw
// filesystem_error from consume() on every record (log file under the
// blocking file), which (a) was miscaught by domain handlers as a 3MF load
// error and (b) rethrew inside set_error() during API-boundary exception
// handling → std::terminate → exit 134 with no JSON. Post-fix: the log sink
// is probe-validated and degrades to console-only, slicing completes, and the
// packaging failure surfaces honestly as rc=5 PACKAGE_EXPORT_ERROR. A second
// guard (finalize sweep) keeps that 5 from being ratcheted to 6.
// ============================================================================
TEST_CASE("CLI: unwritable output dir exits 5, not abort 134", "[integration][cli][export-error]")
{
    const std::string blocker = testutil::tmp_base("cli_blockdir"); // regular FILE, not a dir
    rm(blocker);
    rm(blocker + "/out.gcode.3mf");
    rm(blocker + "/out.json");
    rm(blocker + "/out.log");
    { std::ofstream f(blocker); } // create empty regular file as the path blocker

    CliResult r = run_cli(std::string("\"" ORCA_TEST_FIXTURE "\" -r \"") + ORCA_TEST_RESOURCES_ROOT
                          + "\" -o " + blocker + "/out");

    INFO(r.out);
    REQUIRE(r.exited);
    // Honest export-failure exit — never a signal death (pre-fix: 134/SIGABRT)
    REQUIRE(r.exit_code == 5);
    REQUIRE(r.out.find("terminate called") == std::string::npos);
    REQUIRE(r.out.find("PACKAGE_EXPORT_ERROR") != std::string::npos);
    // Log path rejected up front, engine continued on console-only logging
    REQUIRE(r.out.find("log file not writable") != std::string::npos);

    rm(blocker);
    rm(cli_capture_path());
}

TEST_CASE("CLI: --keep-failed-gcode3mf keeps rc-7 artifact, verdict unchanged", "[integration][cli][debug]")
{
    const std::string base = testutil::tmp_base("cli_keep");
    rm(base + ".gcode.3mf"); // pre-clean: stale artifacts must not satisfy assertions
    rm(base + ".json");

    CliResult r = run_cli(std::string(ORCA_TEST_FIXTURE_DIR "/toolpath_outside_mixed_7855.3mf -r \"")
                          + ORCA_TEST_RESOURCES_ROOT + "\" -o " + base + " --keep-failed-gcode3mf");
    INFO(r.out);
    REQUIRE(r.exited);
    REQUIRE(r.exit_code == 7); // rc unchanged — the hatch is forensics, not delivery

    // The debug artifact is on disk for inspection...
    REQUIRE(boost::filesystem::exists(base + ".gcode.3mf"));
    // ...and the JSON verdict is byte-for-byte the flag-off contract.
    REQUIRE(boost::filesystem::exists(base + ".json"));
    auto j = nlohmann::json::parse(read_file(base + ".json"));
    REQUIRE_FALSE(j["success"].get<bool>());
    REQUIRE(j["exit_code"].get<int>() == 7);
    REQUIRE(j["error_code"].get<std::string>() == "TOOLPATH_OUTSIDE");
    REQUIRE(j["print_info_total"]["output_file"].get<std::string>().empty());

    rm(base + ".gcode.3mf");
    rm(base + ".json");
    rm(base + ".log");
    rm(cli_capture_path());
}

// ============================================================================
// (P-28, 2026-10-19) JSON stats file on early failure — main.c always passes
// a json_output_path (explicit -j value, or the <output>.json prefill), so
// EVERY CLI run whose engine executed must land the JSON file, including
// early-failure exits (rc=6 PRESETS_MISSING below, via an empty resources
// dir). Pre-P-28 the write was guarded on engine.output_path() alone and the
// file was silently skipped on all pre-resolve failures. Also pins the bare
// `-j` alignment: the flag without a value now pre-fills <output>.json like
// an omitted flag (it used to send an empty path — dump printed, no file).
// ============================================================================

TEST_CASE("CLI: json stats file written on early failure; bare -j pre-fills (P-28)", "[integration][cli][json]")
{
    const std::string empty_res = testutil::tmp_base("cli_empty_res");
    boost::system::error_code ec;
    boost::filesystem::create_directories(empty_res, ec); // stays empty: no vendor JSONs

    const std::string p28 = testutil::tmp_base("cli_p28");
    const std::string p28b = testutil::tmp_base("cli_p28b");
    // Defensive pre-clean: the base is process-unique, so no cross-run file
    // can exist; this keeps exists() judging this run if it is re-executed.
    rm(p28 + ".json");
    rm(p28b + ".json");
    rm(p28 + ".log");
    rm(p28b + ".log");

    // Explicit -j value: file at the requested path even though rc=6.
    CliResult r = run_cli(std::string("\"") + ORCA_TEST_FIXTURE + "\" -r \"" + empty_res
                          + "\" -o " + p28 + " -j " + p28);
    INFO(r.out);
    REQUIRE(r.exited);
    REQUIRE(r.exit_code == 6);
    REQUIRE(boost::filesystem::exists(p28 + ".json"));
    {
        std::ifstream ifs(p28 + ".json");
        auto jf = nlohmann::json::parse(ifs);
        REQUIRE(jf["exit_code"].get<int>() == 6);
        REQUIRE(jf["error_code"].get<std::string>() == "PRESETS_MISSING");
    }

    // Bare -j (no value): pre-fills <output>.json, same unconditional write.
    CliResult rb = run_cli(std::string("\"") + ORCA_TEST_FIXTURE + "\" -r \"" + empty_res
                           + "\" -o " + p28b + " -j");
    INFO(rb.out);
    REQUIRE(rb.exited);
    REQUIRE(rb.exit_code == 6);
    REQUIRE(boost::filesystem::exists(p28b + ".json"));
    {
        std::ifstream ifs(p28b + ".json");
        auto jf = nlohmann::json::parse(ifs);
        REQUIRE(jf["exit_code"].get<int>() == 6);
    }

    rm(p28 + ".json");
    rm(p28b + ".json");
    rm(p28 + ".log");
    rm(p28b + ".log");
    rm(cli_capture_path());
    boost::filesystem::remove_all(empty_res, ec);
}

// ============================================================================
// Station thumbnail gate logging (2026-12-07). validate_plate_thumbnails
// writes one error line per rejected plate. The aggregate error_message that
// set_error() logs at exit carries only the FIRST rejected plate, so a
// multi-plate rejection used to look like a single-plate one in the log
// (Downloads batch 2026-12-04: Oilzum logged one line for 21 rejected
// plates). The in-process e2e tests see console logging only, so the log
// file contract is pinned here at the CLI layer.
// ============================================================================
namespace {

size_t count_occurrences(const std::string& text, const std::string& needle)
{
    size_t n = 0;
    for (size_t pos = text.find(needle); pos != std::string::npos;
         pos = text.find(needle, pos + needle.size()))
        ++n;
    return n;
}

// Copy src to dst without its two plate PNG members: both plates keep their
// thumbnail_file declarations, so both fail the gate on the file half.
void craft_declared_but_absent(const std::string& src, const std::string& dst)
{
    rm(dst);
    const std::string cmd =
        "python3 -c \"import zipfile;"
        "zin=zipfile.ZipFile('" + src + "');"
        "o=zipfile.ZipFile('" + dst + "','w',zipfile.ZIP_DEFLATED);"
        "[o.writestr(i.filename,zin.read(i.filename)) for i in zin.infolist() "
        "if i.filename not in ('Metadata/plate_1.png','Metadata/plate_2.png')];o.close()\"";
    REQUIRE(std::system(cmd.c_str()) == 0);
}

} // namespace

TEST_CASE("CLI: thumbnail gate logs one error line per rejected plate", "[integration][cli][thumbnail]")
{
    const std::string base = testutil::tmp_base("cli_thumb_log");
    const std::string variant = base + "_src.3mf";
    rm(base + ".log");
    rm(base + ".json");
    craft_declared_but_absent(std::string(ORCA_TEST_FIXTURE_DIR) + "/mixed_filament_two_plate.3mf", variant);

    CliResult r = run_cli(std::string("\"") + variant + "\" -r \"" + ORCA_TEST_RESOURCES_ROOT + "\" -o " + base);
    INFO(r.out);
    REQUIRE(r.exited);
    REQUIRE(r.exit_code == 6);

    const std::string log = read_file(base + ".log");
    // Exactly one line per rejected plate, and no duplicate for either.
    REQUIRE(count_occurrences(log, "PLATE_THUMBNAIL_MISSING: plate 1:") == 1);
    REQUIRE(count_occurrences(log, "PLATE_THUMBNAIL_MISSING: plate 2:") == 1);
    REQUIRE(count_occurrences(log, "PLATE_THUMBNAIL_MISSING:") == 2);

    rm(variant);
    rm(base + ".log");
    rm(base + ".json");
    rm(cli_capture_path());
}

// ============================================================================
// Plate numbering in the engine log (2026-12-07). Engine log lines used to
// mix two bases for the same plate — "Starting slicing process for plate 0"
// directly followed by "Slicing completed for plate 1" — because most sites
// streamed the raw 0-based index while a few added one. Every engine log
// line now goes through plate_number() and is 1-based like the JSON
// plate_id. Pinned here at the CLI layer (the in-process tests see console
// logging only). File names inside fork lines (plate_0.gcode) keep the
// internal index on purpose and are out of scope.
// ============================================================================
TEST_CASE("CLI: engine log lines number plates from 1", "[integration][cli][log]")
{
    const std::string base = testutil::tmp_base("cli_plate_numbering");
    rm(base + ".log");
    rm(base + ".json");
    rm(base + ".gcode.3mf");

    CliResult r = run_cli(std::string(ORCA_TEST_FIXTURE) + " -r \"" ORCA_TEST_RESOURCES_ROOT "\" -o " + base);
    INFO(r.out);
    REQUIRE(r.exited);
    REQUIRE(r.exit_code == 0);

    const std::string log = read_file(base + ".log");
    // The project's single plate is "plate 1" on every engine line.
    REQUIRE(log.find("decode_plate_thumbnails: success plate 1 ") != std::string::npos);
    REQUIRE(log.find("Starting slicing process for plate 1...") != std::string::npos);
    REQUIRE(log.find("Slicing completed for plate 1") != std::string::npos);
    REQUIRE(log.find("Exporting G-code for plate 1...") != std::string::npos);
    // ...and the old 0-based label form is gone from the WHOLE log: no
    // "plate 0"/"Plate 0" with a space anywhere, which also covers the
    // lines this run does not reach (skip, mismatch, timeout, error
    // prefixes). Temporary file names keep the internal index but are
    // spelled plate_0.gcode, with an underscore.
    REQUIRE(count_occurrences(log, "plate 0") == 0);
    REQUIRE(count_occurrences(log, "Plate 0") == 0);

    rm(base + ".log");
    rm(base + ".json");
    rm(base + ".gcode.3mf");
    rm(cli_capture_path());
}
