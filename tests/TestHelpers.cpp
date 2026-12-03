#include "TestHelpers.hpp"

#include <atomic>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>

#include <boost/filesystem.hpp>
#include <catch_amalgamated.hpp>

#include "libslic3r/Utils.hpp"

namespace testutil {

std::string run_tag()
{
    // One random token per process. boost::filesystem::unique_path matches
    // the temporary-dir convention the engine itself uses.
    static const std::string tag = boost::filesystem::unique_path("%%%%-%%%%").string();
    return tag;
}

std::string tmp_base(const std::string& name)
{
    return "/tmp/orca_test_" + name + "_" + run_tag();
}

void run_engine_on(EngineRun& out, const std::string& input_file,
                   const std::string& output_base, int max_size_mb)
{
    Slic3r::set_resources_dir(ORCA_TEST_RESOURCES);
    Slic3r::set_data_dir(ORCA_TEST_RESOURCES);

    EngineConfig cfg;
    cfg.input_file = input_file;
    cfg.max_size_mb = max_size_mb;
    cfg.temp_dir = "/tmp";
    cfg.output_base = output_base;

    out.engine = std::make_unique<SliceEngine>(cfg, out.temp_files);
    out.engine->run();
}

bool has_issue_any(const SliceOutputStats& s, const std::string& code)
{
    for (const auto& iss : s.issues)
        if (iss.code == code)
            return true;
    return false;
}

bool has_issue_level(const SliceOutputStats& s, const std::string& code, IssueLevel level)
{
    for (const auto& iss : s.issues)
        if (iss.code == code && iss.level == level)
            return true;
    return false;
}

bool has_issue_error(const SliceOutputStats& s, const std::string& code)
{
    return has_issue_level(s, code, IssueLevel::error);
}

bool has_issue_prefix(const SliceOutputStats& s, const std::string& prefix)
{
    for (const auto& iss : s.issues)
        if (iss.code.rfind(prefix, 0) == 0)
            return true;
    return false;
}

bool has_plate_issue(const SliceOutputStats& s, int plate_id, const std::string& code,
                     IssueLevel level)
{
    for (const auto& iss : s.issues)
        if (iss.plate_id == plate_id && iss.code == code && iss.level == level)
            return true;
    return false;
}

std::string extract_3mf_entry(const std::string& package, const std::string& entry)
{
    static std::atomic<unsigned> sequence{0};
    const std::string tmp = tmp_base("extract") + "_" + std::to_string(sequence.fetch_add(1));

    boost::system::error_code ec;
    boost::filesystem::remove(tmp, ec);

    const std::string cmd =
        "python3 -c \"import zipfile,sys;"
        "z=zipfile.ZipFile('" + package + "');"
        "sys.exit(1) if '" + entry + "' not in z.namelist() else "
        "open('" + tmp + "','wb').write(z.read('" + entry + "'))\"";
    REQUIRE(std::system(cmd.c_str()) == 0);

    std::ifstream f(tmp, std::ios::binary);
    REQUIRE(f.good());
    std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    // Remove the scratch copy before returning: the per-call unique name makes
    // leftovers unreachable to later runs, so a missed delete would accumulate
    // multi-MB files in /tmp forever (review 2026-12-02). The old per-file
    // copies left this to their callers; centralizing the read owns the
    // cleanup too.
    boost::system::error_code cleanup_ec;
    boost::filesystem::remove(tmp, cleanup_ec);
    return content;
}

} // namespace testutil
