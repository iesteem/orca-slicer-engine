#pragma once

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include <boost/filesystem.hpp>

// RAII guard that removes a list of temp files on destruction
struct TempFileGuard
{
    std::vector<std::string>& mFiles;
    explicit TempFileGuard(std::vector<std::string>& f) : mFiles(f)
    {
    }
    ~TempFileGuard()
    {
        cleanup();
    }
    void cleanup()
    {
        // Forensics escape hatch (precedent P-27): when a run fails, the
        // per-plate plate_N.gcode files are the primary evidence for diffing
        // conflict/outside footprints against a desktop reference, but this
        // guard deletes them on unwind. ORCA_KEEP_FAILED_GCODE=1 keeps every
        // tracked temp file and prints its path to stderr. Debug aid only —
        // callers must not depend on it: kept files sit in the per-run temp
        // dir, which the OS/next cleanup pass may still sweep.
        if (std::getenv("ORCA_KEEP_FAILED_GCODE") != nullptr)
        {
            for (const auto& file : mFiles)
                std::fprintf(stderr, "[ORCA_KEEP_FAILED_GCODE] kept: %s\n", file.c_str());
            return;
        }
        for (const auto& file : mFiles)
        {
            try
            {
                if (boost::filesystem::exists(file))
                    boost::filesystem::remove(file);
            }
            catch (...)
            {
            }
        }
    }
    // Prevent copy
    TempFileGuard(const TempFileGuard&) = delete;
    TempFileGuard& operator=(const TempFileGuard&) = delete;
};

// RAII owner of the WHOLE per-task temp directory (R04, 2026-11-13 review).
// slic3r_slice() used to create a unique orca_slice_* dir before validating
// caller params and never removed it: error returns leaked an empty dir and
// successful runs left the dir shell behind (460 dirs / ~578 MB accumulated
// under /tmp across three full-suite runs in one day). Construct only after
// params validate; removal then covers every exit path (early return,
// exception unwind, success). Shares the ORCA_KEEP_FAILED_GCODE forensics
// escape hatch with TempFileGuard above.
struct TaskTempDirGuard
{
    boost::filesystem::path mDir;

    TaskTempDirGuard()
    {
        // Acquire in construction (RAII): a throw here aborts the task with
        // nothing owned; no half-created state to clean up.
        mDir = boost::filesystem::temp_directory_path() /
               boost::filesystem::unique_path("orca_slice_%%%%-%%%%-%%%%-%%%%");
        boost::filesystem::create_directories(mDir);
    }

    ~TaskTempDirGuard()
    {
        if (std::getenv("ORCA_KEEP_FAILED_GCODE") != nullptr)
        {
            std::fprintf(stderr, "[ORCA_KEEP_FAILED_GCODE] kept dir: %s\n", mDir.string().c_str());
            return;
        }
        // Release must not throw (destructor): error_code overload, log and
        // suppress failures.
        boost::system::error_code ec;
        boost::filesystem::remove_all(mDir, ec);
        if (ec)
            std::fprintf(stderr, "TaskTempDirGuard: remove_all(%s) failed: %s\n",
                         mDir.string().c_str(), ec.message().c_str());
    }

    const boost::filesystem::path& path() const { return mDir; }

    // Prevent copy: unique ownership of a filesystem path.
    TaskTempDirGuard(const TaskTempDirGuard&) = delete;
    TaskTempDirGuard& operator=(const TaskTempDirGuard&) = delete;
};
