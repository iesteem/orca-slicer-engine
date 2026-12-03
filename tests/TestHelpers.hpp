#pragma once

// Shared test helpers (smell D3/D6, 2026-12-02). Before this header the suite
// carried `run_on` in 14 files, five same-name / opposite-semantics issue
// predicates, four copies of the 3MF text extractor, and fixed /tmp paths
// that collided across concurrent test processes — the documented
// "parallel-session false red" source.
//
// Issue-predicate contract: every predicate scans the AGGREGATED
// SliceOutputStats::issues list, which is what all the local copies scanned.
// `has_plate_issue` additionally filters by plate_id. `has_issue_level`
// deliberately does NOT filter by plate — the old `has_global_issue` name was
// a misnomer, it matched plate-specific issues too. The names here state the
// semantics so the file_validation (error-only) vs gcode_security
// (any-level) trap cannot be reintroduced by copy-paste.

#include <string>

#include "SliceEngine.hpp"    // SliceOutputStats, EngineConfig
#include "TestEngineRun.hpp"  // EngineRun

namespace testutil {

// Unique per-process token. Random (not PID): PID reuse across runs must not
// resurrect a stale artifact left by an earlier process. Derive every /tmp
// path a test owns from tmp_base() so two test processes never share one.
std::string run_tag();

// "/tmp/orca_test_<name>_<run_tag()>". Pass the SAME string to the engine's
// output_base and to the artifact assertions (the stale-artifact relocation
// trap: a pre-existing file at the requested path silently renames output).
std::string tmp_base(const std::string& name);

// Build + run an engine exactly like the duplicated per-file run_on helpers:
// resources/data dirs from ORCA_TEST_RESOURCES, temp_dir=/tmp, the given
// output_base, then run(). Fills `out` in place rather than returning by
// value: SliceEngine stores a reference to out.temp_files, so moving the
// EngineRun would dangle that reference. Callers own artifact cleanup.
void run_engine_on(EngineRun& out, const std::string& input_file,
                   const std::string& output_base, int max_size_mb = 0);

// Aggregated-list predicates (see contract above).
bool has_issue_any(const SliceOutputStats& s, const std::string& code);
bool has_issue_level(const SliceOutputStats& s, const std::string& code, IssueLevel level);
bool has_issue_error(const SliceOutputStats& s, const std::string& code);
bool has_issue_prefix(const SliceOutputStats& s, const std::string& prefix);
bool has_plate_issue(const SliceOutputStats& s, int plate_id, const std::string& code,
                     IssueLevel level);

// Read one text entry from a packaged gcode.3mf. libzip is not linked into
// the test binary, so this shells out to python3 (the pattern the four
// duplicated copies used). The scratch file is per-process unique.
std::string extract_3mf_entry(const std::string& package, const std::string& entry);

} // namespace testutil
