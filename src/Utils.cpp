#include "Utils.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <iostream>

#include <boost/log/core.hpp>
#include <boost/log/expressions.hpp>
#include <boost/log/trivial.hpp>
#include <boost/log/utility/setup/common_attributes.hpp>
#include <boost/log/utility/setup/file.hpp>
#include <boost/log/attributes.hpp>
#include <boost/log/support/date_time.hpp>

#include "libslic3r/libslic3r.h"

void log_plate_message(const char* stage, const char* level, int plate_index, const std::string& msg)
{
    std::string full = std::string(stage) + " " + level + ": Plate " + std::to_string(plate_number(plate_index)) + ": " + msg;
    if (std::strcmp(level, "ERROR") == 0)
        BOOST_LOG_TRIVIAL(error) << full;
    else if (std::strcmp(level, "WARNING") == 0)
        BOOST_LOG_TRIVIAL(warning) << full;
    else
        BOOST_LOG_TRIVIAL(info) << full;
}

std::pair<std::string, std::string> format_exception_context(const Slic3r::StringObjectException& ex)
{
    std::string obj_name;
    if (ex.object)
    {
        auto mo = dynamic_cast<Slic3r::ModelObject const*>(ex.object);
        if (!mo)
        {
            if (auto po = dynamic_cast<Slic3r::PrintObjectBase const*>(ex.object))
                mo = po->model_object();
        }
        if (mo)
            obj_name = " [object: " + mo->name + "]";
    }
    std::string opt_hint = ex.opt_key.empty() ? "" : " (config: " + ex.opt_key + ")";
    return {obj_name, opt_hint};
}

void default_status_callback(const Slic3r::PrintBase::SlicingStatus& status, Slic3r::PrintBase* print,
                             const std::string* cancel_file, const std::atomic<bool>* cancel_flag)
{
    // Check for cancellation: external watchdog file OR programmatic request.
    if (print)
    {
        bool cancelled = false;
        if (cancel_file && !cancel_file->empty() && boost::filesystem::exists(*cancel_file))
        {
            BOOST_LOG_TRIVIAL(info) << "[Status] Cancellation requested via " << *cancel_file;
            cancelled = true;
        }
        else if (cancel_flag && cancel_flag->load())
        {
            BOOST_LOG_TRIVIAL(info) << "[Status] Cancellation requested programmatically (slic3r_cancel)";
            cancelled = true;
        }
        if (cancelled)
        {
            print->cancel();
            return;
        }
    }

    // Heartbeats go to the LOG only (2026-11-06, smell E5): stdout is
    // reserved for the [anchor]-level slice-statistics summary
    // (JsonReport::output_slice_statistics). Per-layer [Progress] lines on
    // stdout polluted every pipeline that captures that summary. The Boost
    // console sink (stderr) plus the info-level file sink keep full
    // visibility for humans and log consumers; the [Progress]/[Status]
    // prefixes are kept in the message for grep continuity.
    if (status.percent >= 0)
    {
        BOOST_LOG_TRIVIAL(info) << "[Progress] " << status.percent << "% - " << status.text;
    }
    else
    {
        BOOST_LOG_TRIVIAL(info) << "[Status] " << status.text;
    }
}

std::string format_time_hhmmss(float seconds)
{
    if (!std::isfinite(seconds) || seconds < 0)
        return "00:00:00";
    int total_secs = static_cast<int>(seconds);
    int hours = total_secs / 3600;
    int mins = (total_secs % 3600) / 60;
    int secs = total_secs % 60;
    char buf[32];
    snprintf(buf, sizeof(buf), "%02d:%02d:%02d", hours, mins, secs);
    return std::string(buf);
}

std::string ensure_extension(const std::string& path, const std::string& ext)
{
    if (path.empty())
    {
        return path;
    }
    boost::filesystem::path p(path);
    if (p.extension() == ext)
    {
        return path;
    }
    return path + ext;
}

std::string generate_output_path(const std::string& input_file, const std::string& output_base, bool* relocated)
{
    boost::filesystem::path input_path(input_file);
    std::string base_name;

    if (!output_base.empty())
    {
        base_name = output_base;
    }
    else
    {
        boost::filesystem::path parent = input_path.parent_path();
        if (parent.empty())
            parent = boost::filesystem::current_path();
        base_name = (parent / input_path.stem()).string();
    }

    // All-plates mode only (single-plate selection removed 2026-11-11): the
    // artifact is always the multi-plate .gcode.3mf package — packaging
    // embeds per-plate gcode regardless of the format hint.
    std::string path = base_name + ".gcode.3mf";

    // Prevent multi-process collision: append unique suffix if output file already exists
    if (boost::filesystem::exists(path))
    {
        if (relocated)
            *relocated = true;
        auto ts = std::chrono::system_clock::now().time_since_epoch().count();
        boost::filesystem::path p(path);
        path = (p.parent_path() / (p.stem().string() + "_" + std::to_string(ts))).string() + p.extension().string();
    }

    return path;
}

Slic3r::ThumbnailData resize_thumbnail(const Slic3r::ThumbnailData& src, unsigned int target_width,
                                       unsigned int target_height)
{
    Slic3r::ThumbnailData dst;
    dst.set(target_width, target_height);

    // Guard against zero-dimension inputs: empty thumbnails produce no output
    if (src.width == 0 || src.height == 0 || target_width == 0 || target_height == 0)
        return dst;

    if (src.width == target_width && src.height == target_height)
    {
        std::copy(src.pixels.begin(), src.pixels.end(), dst.pixels.begin());
        return dst;
    }

    const double scale_x = static_cast<double>(src.width) / target_width;
    const double scale_y = static_cast<double>(src.height) / target_height;

    for (unsigned int dy = 0; dy < target_height; ++dy)
    {
        for (unsigned int dx = 0; dx < target_width; ++dx)
        {
            double sx = (dx + 0.5) * scale_x - 0.5;
            double sy = (dy + 0.5) * scale_y - 0.5;

            if (sx < 0)
                sx = 0;
            if (sy < 0)
                sy = 0;
            if (sx >= src.width - 1)
                sx = src.width - 1.001;
            if (sy >= src.height - 1)
                sy = src.height - 1.001;

            unsigned int x0 = static_cast<unsigned int>(sx);
            unsigned int y0 = static_cast<unsigned int>(sy);
            unsigned int x1 = x0 + 1;
            unsigned int y1 = y0 + 1;
            if (x1 >= src.width)
                x1 = src.width - 1;
            if (y1 >= src.height)
                y1 = src.height - 1;

            double fx = sx - x0;
            double fy = sy - y0;

            for (int c = 0; c < 4; ++c)
            {
                double v00 = src.pixels[(y0 * src.width + x0) * 4 + c];
                double v10 = src.pixels[(y0 * src.width + x1) * 4 + c];
                double v01 = src.pixels[(y1 * src.width + x0) * 4 + c];
                double v11 = src.pixels[(y1 * src.width + x1) * 4 + c];

                double val =
                    v00 * (1 - fx) * (1 - fy) + v10 * fx * (1 - fy) + v01 * (1 - fx) * fy + v11 * fx * fy;

                dst.pixels[(dy * target_width + dx) * 4 + c] =
                    static_cast<unsigned char>(std::min(255.0, std::max(0.0, val)));
            }
        }
    }
    return dst;
}

void add_log_file_sink(const std::string& file_path, unsigned int level)
{
    namespace logging = boost::log;
    namespace keywords = boost::log::keywords;
    namespace expr = boost::log::expressions;
    namespace attrs = boost::log::attributes;

    // add_file_log appends a NEW sink to the global core on every call. In a
    // long-lived process that slices repeatedly (slic3r_slice installs a sink
    // per call), every previous sink stays attached: log lines get written to
    // stale files and file handles leak. Remove the previous file sink before
    // registering the new one so exactly one file sink is ever attached.
    static boost::shared_ptr<logging::sinks::sink> s_previous_file_sink;
    if (s_previous_file_sink)
    {
        // remove_sink does NOT flush: the file backend's internal buffer can
        // still hold records that get written out later (observed as a stale
        // log "growing" during the next slice). Flush before detaching.
        s_previous_file_sink->flush();
        logging::core::get()->remove_sink(s_previous_file_sink);
        s_previous_file_sink.reset();
    }

    // Pre-flight writability probe (2026-11-16, rc=134 defect): boost.log's
    // text_file_backend lazily creates parent dirs and opens the file on the
    // FIRST consumed record, and THROWS boost::filesystem::filesystem_error
    // from consume() when that fails (e.g. read-only parent). That throw
    // escapes through every BOOST_LOG_TRIVIAL call site into unrelated domain
    // catch handlers — observed as misdiagnosed rc=3 load errors, and as
    // std::terminate (exit 134) when set_error()'s own logging rethrew inside
    // the API-boundary catch handler. Probe with the same operations the
    // backend would perform; on failure skip the file sink and degrade to
    // console-only logging so the real failure (e.g. unwritable output dir)
    // surfaces later with its honest exit code instead of an abort.
    {
        boost::system::error_code ec;
        const boost::filesystem::path log_parent =
            boost::filesystem::path(file_path).parent_path();
        // Error-code overload: this probe exists to degrade to console-only,
        // so a stat failure (e.g. EACCES on an ancestor) must not throw out of
        // it. On error parent_exists is false; create_directories (also ec)
        // then fails quietly and the fopen probe below reports the warning.
        const bool parent_exists = boost::filesystem::exists(log_parent, ec);
        if (!log_parent.empty() && !parent_exists)
            boost::filesystem::create_directories(log_parent, ec); // ec overload: never throws
        if (std::FILE* probe = std::fopen(file_path.c_str(), "a"))
        {
            std::fclose(probe); // backend re-opens in append mode
        }
        else
        {
            std::fprintf(stderr,
                         "[warning] log file not writable: %s — continuing with "
                         "console-only logging\n",
                         file_path.c_str());
            return;
        }
    }

    s_previous_file_sink = logging::add_file_log(
        keywords::file_name = file_path,
        // Without auto_flush the backend buffers records; a size snapshot
        // taken right after a slice returns misses the tail, which then
        // lands on disk during the next slice (looks like cross-slice leak).
        keywords::auto_flush = true,
        keywords::format =
            (expr::stream << "[" << expr::attr<logging::trivial::severity_level>("Severity") << "]\t"
                          << expr::format_date_time<boost::posix_time::ptime>("TimeStamp", "%Y-%m-%d %H:%M:%S.%f")
                          << "[Thread " << expr::attr<attrs::current_thread_id::value_type>("ThreadID") << "]"
                          << ":" << expr::smessage));

    static bool common_attributes_added = false;
    if (!common_attributes_added)
    {
        logging::add_common_attributes();
        common_attributes_added = true;
    }

    // Map libslic3r integer level (0=fatal..5=trace) to Boost severity enum.
    // Boost.Log enum values: trace=0, debug=1, info=2, warning=3, error=4, fatal=5.
    // libslic3r mapping: 0=fatal, 1=error, 2=warning, 3=info, 4=debug, 5=trace.
    boost::log::trivial::severity_level sev;
    switch (level)
    {
    case 0: sev = boost::log::trivial::fatal;   break;
    case 1: sev = boost::log::trivial::error;   break;
    case 2: sev = boost::log::trivial::warning; break;
    case 3: sev = boost::log::trivial::info;    break;
    case 4: sev = boost::log::trivial::debug;   break;
    case 5: sev = boost::log::trivial::trace;   break;
    default: sev = boost::log::trivial::info;   break;
    }
    logging::core::get()->set_filter(logging::trivial::severity >= sev);
}
