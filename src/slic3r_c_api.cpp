/**
 * slic3r_c_api.cpp — Production C API boundary for libslic3r shared library.
 *
 * Internally uses the full SliceEngine pipeline. Externally exposes only C.
 * All C++ exceptions are caught at the boundary and converted to error codes.
 */

#include "slic3r_c_api.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// Internal C++ includes (hidden from API consumers)
#include "libslic3r/Utils.hpp"
#include "libslic3r/libslic3r.h"
#include "nlohmann/json.hpp"
#include <boost/filesystem.hpp>
#include "Utils.hpp"

#include <boost/log/expressions.hpp>
#include <boost/log/trivial.hpp>
#include <boost/log/utility/setup/console.hpp>

#include "JsonReport.hpp"
#include "SliceEngine.hpp"
#include "Types.hpp"

using json = nlohmann::json;

// ====================================================================
// Internal context
// ====================================================================

struct slic3r_ctx_s
{
    std::string resources_dir;
    std::string last_error;
    bool initialized = false;

    // Complete statistics report from the last slic3r_slice() call, served
    // whole by slic3r_get_last_stats (E3, 2026-11-06) — the stats_out
    // buffer parameter truncates silently.
    std::string last_stats_json;

    // Cancellation flag (checked by run loop, set by slic3r_cancel)
    std::atomic<bool> cancel_requested{false};
};

// ====================================================================
// Helpers
// ====================================================================

// Nothrow error reporting (harness cpp-exception-safety, Item 4/8/9):
// set_error runs inside the API-boundary catch handlers. If this logging
// threw — e.g. a broken file sink, observed 2026-11-16 as a double-throw
// during exception handling → std::terminate → exit 134 — the process would
// abort before the exit code is ever returned. Logging failures fall back to
// raw stderr (cannot throw); the fallback is traced, never silent.
static void set_error(slic3r_ctx_t* ctx, const std::string& msg) noexcept
{
    try
    {
        if (ctx)
            ctx->last_error = msg; // string assignment may throw bad_alloc
        BOOST_LOG_TRIVIAL(error) << msg;
    }
    catch (...)
    {
        std::fprintf(stderr, "[error] %s\n", msg.c_str());
    }
}

// Parse CLI params JSON into EngineConfig. On rejection, err_out carries a
// human-readable reason naming the offending field.
static bool parse_params(const char* json_str, EngineConfig& cfg, std::string& err_out)
{
    if (!json_str || !json_str[0])
        return true; // empty = defaults

    try
    {
        json j = json::parse(json_str);
        if (j.contains("plate_id"))
        {
            // Plate selection removed (2026-11-11): the engine always slices
            // all plates, mirroring the CLI's removed -p/--plate. Rejecting
            // the request outright — rather than honoring-by-ignoring —
            // avoids silently widening a single-plate request to all plates
            // (10x work, different artifacts and exit code). 0 stays valid
            // (explicit all-plates, the historical default value).
            int pid = j["plate_id"].get<int>();
            if (pid < 0)
            {
                err_out = "plate_id must be >= 0 (0 = all plates)";
                return false;
            }
            if (pid > 0)
            {
                err_out = "plate_id plate selection has been removed; "
                          "the engine always slices all plates (plate_id must be 0)";
                return false;
            }
        }
        if (j.contains("timeout_seconds"))
        {
            int t = j["timeout_seconds"].get<int>();
            if (t < 0)
            {
                err_out = "timeout_seconds must be >= 0";
                return false;
            }
            cfg.timeout_seconds = t;
        }
        if (j.contains("max_size_mb"))
        {
            int m = j["max_size_mb"].get<int>();
            if (m < 0)
            {
                err_out = "max_size_mb must be >= 0";
                return false;
            }
            cfg.max_size_mb = m;
        }
        if (j.contains("format"))
        {
            std::string fmt = j["format"].get<std::string>();
            if (fmt == "gcode")
            {
                // Rejected, not ignored (mirrors the removed CLI -p/--plate):
                // plate selection was the only mode that ever produced a bare
                // .gcode; the engine now always delivers the multi-plate
                // .gcode.3mf package. Silently accepting "gcode" would promise
                // an artifact the engine cannot produce (2026-12-02).
                err_out = "format \"gcode\" has been removed; the engine always "
                          "delivers a .gcode.3mf package (use \"gcode.3mf\" or omit the key)";
                return false;
            }
            if (fmt != "gcode.3mf")
            {
                err_out = "format must be \"gcode.3mf\" (\"gcode\" was removed; "
                          "unknown values are rejected)";
                return false;
            }
        }
        if (j.contains("cancel_file"))
            cfg.cancel_file = j["cancel_file"].get<std::string>();
        if (j.contains("log_path"))
            cfg.log_path = j["log_path"].get<std::string>();
        if (j.contains("json_output_path"))
            cfg.json_output_path = j["json_output_path"].get<std::string>();
        // Debug-only escape hatch (CLI --keep-failed-gcode3mf): package the
        // gcode.3mf on rc=7 runs for inspection. Contract-neutral — see
        // EngineConfig::keep_failed_gcode3mf.
        if (j.contains("keep_failed_gcode3mf"))
            cfg.keep_failed_gcode3mf = j["keep_failed_gcode3mf"].get<bool>();

        return true;
    }
    catch (const std::exception& e)
    {
        BOOST_LOG_TRIVIAL(error) << "params parse error: " << e.what();
        err_out = std::string("invalid params JSON: ") + e.what();
        return false;
    }
}

// ====================================================================
// API Implementation
// ====================================================================

SLIC3R_API slic3r_ctx_t* slic3r_create(const char* resources_dir)
{
    auto* ctx = new (std::nothrow) slic3r_ctx_t();
    if (!ctx)
        return nullptr;

    // Exception barrier: the header promises all C++ exceptions are caught
    // at this boundary, including construction-time ones.
    try
    {
        ctx->resources_dir = resources_dir ? resources_dir : "";

        // Initialize Slic3r global state
        Slic3r::set_resources_dir(ctx->resources_dir);
        Slic3r::set_data_dir(ctx->resources_dir + "/profiles");

        // 3MF loading lazily creates a per-model backup dir under temporary_dir()
        // (Model::get_backup_path). Without this the empty default resolves to
        // "/snapmaker_orca_model" at filesystem root and every load fails.
        Slic3r::set_temporary_dir(boost::filesystem::temp_directory_path().string());

        ctx->initialized = true;

        // Console sink so BOOST_LOG_TRIVIAL messages reach stderr even
        // without --log. Format matches the file sink for consistency.
        // Registered once per process: add_console_log appends a new sink to
        // the global core on every call, and multiple contexts in one process
        // would duplicate every log line. call_once (not a plain bool): two
        // threads calling slic3r_create() concurrently would otherwise race on
        // the flag and both register a sink (smell E4, 2026-12-02).
        static std::once_flag console_sink_once;
        std::call_once(console_sink_once, [] {
            boost::log::add_console_log(std::cerr,
                                        boost::log::keywords::format =
                                            (boost::log::expressions::stream << "[" << boost::log::trivial::severity << "]\t"
                                                                             << boost::log::expressions::smessage));
        });
    }
    catch (...)
    {
        delete ctx;
        return nullptr;
    }

    return ctx;
}

SLIC3R_API void slic3r_destroy(slic3r_ctx_t* ctx)
{
    delete ctx;
}

SLIC3R_API int slic3r_slice(slic3r_ctx_t* ctx, const char* input_3mf, const char* output_base, const char* params_json,
                            char* stats_out, size_t stats_size)
{
    if (!ctx || !input_3mf || !output_base)
    {
        set_error(ctx, "NULL argument");
        return SLIC3R_ERR_ARGS;
    }

    // Reset cancellation
    ctx->cancel_requested = false;

    try
    {
        // Build EngineConfig
        EngineConfig cfg;
        cfg.input_file = input_3mf;
        cfg.output_base = output_base;
        cfg.cancel_file = ""; // could be passed via params_json

        // Validate caller params BEFORE creating any filesystem state (R04,
        // 2026-11-13 review): the old order created the task temp dir first
        // and leaked it on this early return.
        std::string params_err;
        if (!parse_params(params_json, cfg, params_err))
        {
            set_error(ctx, "Failed to parse params JSON: " + params_err);
            return SLIC3R_ERR_ARGS;
        }

        // Per-task temp dir, RAII-owned for the whole call: removed on every
        // exit path below (early return, exception unwind, success). Shares
        // the ORCA_KEEP_FAILED_GCODE forensics hatch with TempFileGuard.
        TaskTempDirGuard task_dir;
        cfg.temp_dir = task_dir.path().string();

        // Wire the programmatic cancel flag so slic3r_cancel() takes effect
        // inside the slicing loop (not just the cancel_file watchdog).
        cfg.cancel_requested = &ctx->cancel_requested;

        // Wire up Boost.Log file sink (always enabled, auto-derive if path empty)
        {
            std::string log_path = cfg.log_path;
            if (log_path.empty())
            {
                // Auto-derive from output: <output_stem>.log
                std::string out = generate_output_path(cfg.input_file, cfg.output_base);
                boost::filesystem::path out_p(out);
                log_path = (out_p.parent_path() / out_p.stem().stem()).string() + ".log";
            }
            else
            {
                log_path = ensure_extension(log_path, ".log");
            }
            add_log_file_sink(log_path, 3); // level 3 = info
        }

        // Run the full pipeline
        std::vector<std::string> temp_files;
        TempFileGuard temp_guard(temp_files);

        SliceEngine engine(cfg, temp_files);
        bool ran = engine.run();

        // Serialize stats (unified JsonReport schema: base-1 plate/filament ids)
        const auto& stats = engine.stats();
        std::string json_str = build_statistics_json(stats, engine.output_path());
        // Stash the complete report for slic3r_get_last_stats (E3): emitted
        // on every engine-executed exit, failures included.
        ctx->last_stats_json = json_str;

        // Write JSON statistics to file. A caller-supplied json_output_path
        // is honoured unconditionally — including early-failure exits (e.g.
        // rc=6 preprocess) where the engine never resolved an output path
        // (P-28, 2026-10-19). Only the auto-derivation branch needs the
        // output-path guard: deriving from an empty path would produce the
        // literal ".json" in the CWD — a hidden litter file that ctest's
        // build-dir CWD masked until a repo-root run (2026-10-13). Callers
        // that omit json_output_path on a failed run therefore still get no
        // file; the JSON itself always returns via stats_out.
        std::string json_path;
        if (!cfg.json_output_path.empty())
            json_path = ensure_extension(cfg.json_output_path, ".json");
        else if (!engine.output_path().empty())
        {
            boost::filesystem::path out_p(engine.output_path());
            json_path = (out_p.parent_path() / out_p.stem().stem()).string() + ".json";
        }
        if (!json_path.empty())
            output_slice_statistics(stats, json_path, engine.output_path());

        if (stats_out && stats_size > 0)
        {
            size_t n = (json_str.size() < stats_size - 1) ? json_str.size() : stats_size - 1;
            memcpy(stats_out, json_str.c_str(), n);
            stats_out[n] = '\0';
        }

        if (!ran)
        {
            set_error(ctx, stats.error_message.empty() ? "Slicing produced no output" : stats.error_message);
        }

        // Flush log before returning (avoid lost entries on abnormal exit)
        Slic3r::flush_logs();

        return engine.exit_code();
    }
    catch (const std::exception& e)
    {
        set_error(ctx, std::string("C++ exception: ") + e.what());
        return SLIC3R_ERR_INTERNAL;
    }
    catch (...)
    {
        set_error(ctx, "Unknown C++ exception");
        return SLIC3R_ERR_INTERNAL;
    }
}

SLIC3R_API const char* slic3r_get_error(slic3r_ctx_t* ctx)
{
    return ctx ? ctx->last_error.c_str() : "NULL context";
}

// Two-call accessor over ctx->last_stats_json (E3, 2026-11-06). See header
// for the exact contract: probe => required size incl. NUL; sufficient
// buffer => full copy; insufficient => required size, nothing copied.
SLIC3R_API size_t slic3r_get_last_stats(slic3r_ctx_t* ctx, char* out, size_t size)
{
    if (!ctx)
        return 0;
    const std::string& s = ctx->last_stats_json;
    const size_t need = s.size() + 1;
    if (!out || size < need)
        return need;
    memcpy(out, s.c_str(), need);
    return need;
}

SLIC3R_API const char* slic3r_version(void)
{
    return ENGINE_VERSION;
}

SLIC3R_API void slic3r_cancel(slic3r_ctx_t* ctx)
{
    if (ctx)
        ctx->cancel_requested = true;
}

SLIC3R_API int slic3r_is_cancelled(slic3r_ctx_t* ctx)
{
    return ctx ? ctx->cancel_requested.load() : 0;
}
