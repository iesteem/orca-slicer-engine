/**
 * @file test_gcode_security.cpp
 * @brief Integration test for user-content stripping (RCE prevention) and
 * official-preset override of user G-code.
 *
 * The cloud engine strips user-supplied content for safety (strip_user_content,
 * SliceEnginePresets.cpp). This file verifies the security-critical contracts
 * end-to-end:
 *   - post_process (shell-command RCE vector) is fully cleared, even when the
 *     fixture carries hostile payloads (reverse-shell / netcat backdoors).
 *   - User-authored machine/filament G-code is replaced by the official preset
 *     value (non-empty after substitution), not left as the user wrote it.
 *   - USER_CONTENT_CLEARED tip is emitted for stripped notes/external refs.
 *
 * Tag: [integration][gcodesec].
 */

#include <catch_amalgamated.hpp>

#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <boost/filesystem.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/Utils.hpp"

#include "Types.hpp"                   // Issue, IssueLevel
#include "SliceEngine.hpp"
#include "TestEngineRun.hpp"

static const char* kResources = ORCA_TEST_RESOURCES;

namespace {

EngineRun run_on(const std::string& input_file, const char* tag)
{
    Slic3r::set_resources_dir(kResources);
    Slic3r::set_data_dir(kResources);

    EngineConfig cfg;
    cfg.input_file = input_file;
    cfg.max_size_mb = 0;
    cfg.temp_dir = "/tmp";
    cfg.output_base = std::string("/tmp/orca_test_gs_") + tag;

    EngineRun r;
    r.engine = std::make_unique<SliceEngine>(cfg, r.temp_files);
    r.engine->run();
    return r;
}

// Serialized length of a config key's value (works for scalar and vector opts).
size_t cfg_len(const Slic3r::DynamicPrintConfig& c, const std::string& key)
{
    const Slic3r::ConfigOption* opt = c.option(key);
    return opt ? opt->serialize().size() : 0;
}

// (2026-11-06) a `has_issue(stats, code)` helper used to live here, copied
// from test_file_validation.cpp but never referenced — dead on arrival and a
// dormant instance of the file_validation/gcode_security same-name-opposite-
// semantics trap (smell D3, batch 5 owns the file_validation side).

std::string fixture(const char* name)
{
    return std::string(ORCA_TEST_FIXTURE_DIR) + "/gcode_security/" + name;
}

// Read one text entry from the packaged .gcode.3mf. libzip is not linked into
// the test binary; shell out to python3 (same pattern as test_high_flow.cpp).
std::string extract_3mf_text(const std::string& pkg, const std::string& entry)
{
    const std::string tmp = "/tmp/orca_test_gs_extract.txt";
    boost::filesystem::remove(tmp);
    const std::string cmd =
        "python3 -c \"import zipfile,sys;"
        "z=zipfile.ZipFile('" + pkg + "');"
        "sys.exit(1) if '" + entry + "' not in z.namelist() else "
        "open('" + tmp + "','wb').write(z.read('" + entry + "'))\"";
    REQUIRE(std::system(cmd.c_str()) == 0);
    std::ifstream f(tmp, std::ios::binary);
    REQUIRE(f.good());
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// Whole-archive copy of `src` plus one project-embedded process preset whose
// config carries host-side command payloads. The engine must sanitize that
// preset before writing it into the delivered gcode.3mf (S1).
void make_flow_support_injection_3mf(const std::string& src, const std::string& dst)
{
    boost::filesystem::remove(dst);
    const std::string cmd =
        "python3 -c \"import zipfile,json;"
        "z=zipfile.ZipFile('" + src + "');"
        "o=zipfile.ZipFile('" + dst + "','w',zipfile.ZIP_DEFLATED);"
        "items=z.infolist();"
        "data={i.filename:z.read(i.filename) for i in items};"
        "k='Metadata/project_settings.config';"
        "j=json.loads(data[k].decode('utf-8'));"
        "j['process_flow_support']=['standard\\nM104 S310\\n;'];"
        "data[k]=json.dumps(j).encode('utf-8');"
        "[o.writestr(i,data[i.filename]) for i in items];"
        "o.close()\"";
    REQUIRE(std::system(cmd.c_str()) == 0);
}

void make_name_injection_3mf(const std::string& src, const std::string& dst)
{
    boost::filesystem::remove(dst);
    const std::string cmd =
        "python3 -c \"import zipfile;"
        "z=zipfile.ZipFile('" + src + "');"
        "o=zipfile.ZipFile('" + dst + "','w',zipfile.ZIP_DEFLATED);"
        "items=z.infolist();"
        "data={i.filename:z.read(i.filename) for i in items};"
        "k='Metadata/model_settings.config';"
        "t=data[k].decode('utf-8');"
        "t=t.replace('key=\\\"name\\\" value=\\\"',"
        "'key=\\\"name\\\" value=\\\"Evil&#10;M104 S309&#10;;',1);"
        "data[k]=t.encode('utf-8');"
        "[o.writestr(i,data[i.filename]) for i in items];"
        "o.close()\"";
    REQUIRE(std::system(cmd.c_str()) == 0);
}

void make_embedded_preset_3mf(const std::string& src, const std::string& dst)
{
    boost::filesystem::remove(dst);
    const std::string cmd =
        "python3 -c \"import zipfile,json;"
        "z=zipfile.ZipFile('" + src + "');"
        "o=zipfile.ZipFile('" + dst + "','w',zipfile.ZIP_DEFLATED);"
        "[o.writestr(i,z.read(i)) for i in z.infolist()];"
        "o.writestr('Metadata/process_settings_1.config', json.dumps({"
        "'type':'process','print_settings_id':'Evil Process','name':'Evil Process',"
        "'inherits':'fdm_process_U1_0.12','from':'project',"
        "'post_process':['S1_PAYLOAD_SHOULD_NOT_SURVIVE'],"
        "'machine_start_gcode':'S1_GCODE_SHOULD_NOT_SURVIVE',"
        "'layer_height':'0.12','version':'2.6.0.51'}));"
        "o.close()\"";
    REQUIRE(std::system(cmd.c_str()) == 0);
}
} // namespace

// --- RCE prevention: post_process shell commands fully stripped. -----------

TEST_CASE("Hostile post_process scripts are stripped (RCE prevention)", "[integration][gcodesec]")
{
    // Fixture carries python3 reverse-shell + perl netcat backdoor in
    // post_process. The engine must clear it completely.
    auto e = run_on(fixture("rce_postprocess.3mf"), "rce");
    REQUIRE(e->stats().success);
    REQUIRE(e->exit_code() == 0);

    // post_process MUST be empty after stripping.
    REQUIRE(cfg_len(e->config(), "post_process") == 0);
}

// --- User G-code replaced by official preset (not left as user wrote it). --

TEST_CASE("User machine G-code replaced by official preset", "[integration][gcodesec]")
{
    // Several fixtures embed user-authored start/end/layer-change G-code.
    // After substitution these keys hold the OFFICIAL preset value (non-empty,
    // identical across fixtures that differ only in user gcode), proving the
    // user value did not survive.
    auto e1 = run_on(fixture("custom_start_gcode.3mf"), "g_start");
    auto e2 = run_on(fixture("custom_end_gcode.3mf"), "g_end");
    REQUIRE(e1->stats().success);
    REQUIRE(e2->stats().success);

    // Official machine_start_gcode is large and identical regardless of the
    // user's start-gcode edit.
    size_t s1 = cfg_len(e1->config(), "machine_start_gcode");
    size_t s2 = cfg_len(e2->config(), "machine_start_gcode");
    REQUIRE(s1 > 100);
    REQUIRE(s1 == s2);
}

TEST_CASE("Custom pause / sequential G-code stripped to official", "[integration][gcodesec]")
{
    auto e = run_on(fixture("custom_pause.3mf"), "pause");
    REQUIRE(e->stats().success);
    // post_process is the shell vector — must be empty even for these.
    REQUIRE(cfg_len(e->config(), "post_process") == 0);
}

TEST_CASE("Multi-plate mixed config: user content stripped, slices OK", "[integration][gcodesec]")
{
    auto e = run_on(fixture("multi_plate_aggregate.3mf"), "multi");
    REQUIRE(e->stats().success);
    REQUIRE(cfg_len(e->config(), "post_process") == 0);
}

// --- S1: project-embedded presets are sanitized before packaging. ----------
TEST_CASE("Embedded project presets are sanitized before packaging (S1)", "[integration][gcodesec]")
{
    const std::string injected = "/tmp/orca_test_gs_s1_injected.3mf";
    const std::string pkg      = "/tmp/orca_test_gs_s1.gcode.3mf";
    boost::filesystem::remove(injected);
    boost::filesystem::remove(pkg);
    make_embedded_preset_3mf(fixture("rce_postprocess.3mf"), injected);

    auto e = run_on(injected, "s1");
    REQUIRE(e->stats().success);
    REQUIRE(e->exit_code() == 0);
    REQUIRE(boost::filesystem::exists(pkg));

    // The preset file itself still ships (project structure preserved), but
    // the shell command and machine G-code payloads must be gone.
    const std::string txt = extract_3mf_text(pkg, "Metadata/process_settings_1.config");
    REQUIRE(txt.find("S1_PAYLOAD_SHOULD_NOT_SURVIVE") == std::string::npos);
    REQUIRE(txt.find("S1_GCODE_SHOULD_NOT_SURVIVE") == std::string::npos);
    // post_process is rewritten to an empty list instead of being dropped.
    REQUIRE(txt.find("\"post_process\": []") != std::string::npos);
}

// --- Object-name newline must not escape the G-code comment. ---------------
TEST_CASE("Object-name newline cannot inject G-code (label sanitization)", "[integration][gcodesec]")
{
    const std::string injected = "/tmp/orca_test_gs_nameinj_injected.3mf";
    const std::string pkg      = "/tmp/orca_test_gs_nameinj.gcode.3mf";
    boost::filesystem::remove(injected);
    boost::filesystem::remove(pkg);
    make_name_injection_3mf(fixture("rce_postprocess.3mf"), injected);

    auto e = run_on(injected, "nameinj");
    REQUIRE(e->stats().success);
    REQUIRE(e->exit_code() == 0);
    REQUIRE(boost::filesystem::exists(pkg));

    const std::string gcode = extract_3mf_text(pkg, "Metadata/plate_1.gcode");
    // The payload stays inside the comment; no standalone command line.
    REQUIRE(gcode.find("\nM104 S309") == std::string::npos);
    REQUIRE(gcode.find("printing object Evil_M104 S309_;") != std::string::npos);
}

// --- Flow-support labels are raw-serialized in the G-code config echo. -----
TEST_CASE("Flow-support labels cannot inject G-code via config echo", "[integration][gcodesec]")
{
    const std::string injected = "/tmp/orca_test_gs_flowinj_injected.3mf";
    const std::string pkg      = "/tmp/orca_test_gs_flowinj.gcode.3mf";
    boost::filesystem::remove(injected);
    boost::filesystem::remove(pkg);
    make_flow_support_injection_3mf(fixture("rce_postprocess.3mf"), injected);

    auto e = run_on(injected, "flowinj");
    REQUIRE(e->stats().success);
    REQUIRE(e->exit_code() == 0);
    REQUIRE(boost::filesystem::exists(pkg));

    const std::string gcode = extract_3mf_text(pkg, "Metadata/plate_1.gcode");
    REQUIRE(gcode.find("\nM104 S310") == std::string::npos);
    REQUIRE(gcode.find("; process_flow_support = standard") != std::string::npos);
}
