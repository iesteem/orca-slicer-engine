/**
 * orca-slice-engine — pure C consumer of slic3r.dll
 *
 * This file contains NO C++ and NO libslic3r types.
 * All slicing logic lives inside slic3r.dll, accessed via slic3r_c_api.h.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <limits.h>

#include "slic3r_c_api.h"

/* Parse a non-negative decimal integer option value. Returns 0 and stores
 * the value on success; prints an error naming the option and returns -1 on
 * garbage input (empty string, non-digits, trailing junk, negative values,
 * overflow). Replaces raw atoi(), which silently maps "-t 10x" to 0. */
static int parse_int_opt(const char* opt, const char* val, int* out)
{
    char* end = NULL;
    if (!val || !val[0] || val[0] == ' ' || val[0] == '\t')
        goto bad;
    long v = strtol(val, &end, 10);
    if (end == val || *end != '\0' || v < 0 || v > INT_MAX)
        goto bad;
    *out = (int)v;
    return 0;
bad:
    fprintf(stderr, "Error: invalid value for %s: '%s'\n", opt, val ? val : "");
    return -1;
}

/* Required-value options ending the command line bare are a caller bug and
 * exit 1 — not a silently-ignored default (2026-10-20, external MR !3 review
 * F4; aligns with -p's explicit-rejection precedent). --log/-j keep their
 * documented optional-value (bare-flag) semantics and don't use this. */
static int missing_value(const char* opt)
{
    fprintf(stderr, "Error: option %s requires a value\n", opt);
    return 1;
}

/* Append formatted text to buf at pos. Returns the new position, or -1 if
 * the result would not fit in cap bytes (including the NUL). Never lets pos
 * pass the end of the buffer — the accumulation idiom it replaces kept
 * adding snprintf's would-have-written length and wrote past the array. */
static int appendf(char* buf, int pos, size_t cap, const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + pos, cap - (size_t)pos, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - (size_t)pos)
        return -1;
    return pos + n;
}

/* Append a JSON string literal (with surrounding quotes and escaping) for
 * value. Returns the new position, or -1 if it does not fit. Paths may
 * contain backslashes (Windows) or quotes — unescaped they produce invalid
 * JSON that the engine then rejects. */
static int append_json_str(char* buf, int pos, size_t cap, const char* value)
{
    if (pos < 0)
        return -1;
    pos = appendf(buf, pos, cap, "\"");
    if (pos < 0)
        return -1;
    for (const char* p = value ? value : ""; *p; ++p)
    {
        char tmp[8];
        const char* rep = NULL;
        switch (*p)
        {
        case '"':  rep = "\\\""; break;
        case '\\': rep = "\\\\"; break;
        case '\n': rep = "\\n"; break;
        case '\r': rep = "\\r"; break;
        case '\t': rep = "\\t"; break;
        default:
            if ((unsigned char)*p < 0x20)
            {
                snprintf(tmp, sizeof(tmp), "\\u%04x", (unsigned char)*p);
                rep = tmp;
            }
            break;
        }
        if (rep)
        {
            pos = appendf(buf, pos, cap, "%s", rep);
            if (pos < 0)
                return -1;
        }
        else
        {
            pos = appendf(buf, pos, cap, "%c", *p);
            if (pos < 0)
                return -1;
        }
    }
    return appendf(buf, pos, cap, "\"");
}

int main(int argc, char* argv[])
{
    const char* input_3mf   = NULL;
    const char* output      = NULL;
    const char* resources   = NULL;
    const char* log_file    = NULL;
    const char* json_output = NULL;
    const char* format      = "gcode.3mf";
    int         verbose     = 0;
    /* -1 = flag absent (key omitted from params_json, engine applies its
     * defaults: 200 MB cap / no timeout). 0 = flag explicitly passed
     * ("no limit" per -h) and MUST reach the engine — the old 0-init +
     * "> 0" emit gates dropped an explicit --max-size 0, silently turning
     * the documented "no limit" into the engine's 200 MB default cap
     * (smell A1, 2026-11-06). parse_int_opt rejects negatives, so -1 can
     * only mean "absent". */
    int         timeout_sec = -1;
    int         max_size_mb = -1;
    const char* cancel_file = NULL;
    int         keep_failed_gcode3mf = 0;

    /* Parse CLI arguments */
    for (int i = 1; i < argc; i++)
    {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help"))
        {
            printf("orca-slice-engine v%s\n", slic3r_version());
            printf("Usage: %s <input.3mf> [options]\n", argv[0]);
            printf("  -o, --output <path>   Output path (without extension)\n");
            printf("  -f, --format <fmt>    gcode.3mf (default). \"gcode\" was removed:\n");
            printf("                        the engine always delivers a .gcode.3mf package\n");
            printf("  -r, --resources <dir> Resources directory\n");
            printf("  --log [file]         Log file path (without .log extension)\n");
            printf("                        Default: auto-derived from output path\n");
            printf("  -j, --json [file]    JSON statistics output path (without .json extension)\n");
            printf("                        Default: auto-derived from output path\n");
            printf("  -t, --timeout <sec>   Slicing timeout in seconds (0 = no limit)\n");
            printf("  --max-size <mb>       Max input file size in MB (0 = no limit)\n");
            printf("  --cancel-file <file>  Watchdog file for external cancellation\n");
            printf("  --keep-failed-gcode3mf  Debug: on exit code 7, still write the\n");
            printf("                          gcode.3mf for inspection (contract unchanged:\n");
            printf("                          rc and JSON report stay as-is)\n");
            printf("  -v, --verbose         Verbose output\n");
            return 0;
        }
        else if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--verbose"))
        {
            verbose = 1;
        }
        else if (!strcmp(argv[i], "-t") || !strcmp(argv[i], "--timeout"))
        {
            if (i + 1 >= argc) return missing_value(argv[i]);
            ++i;
            if (parse_int_opt(argv[i - 1], argv[i], &timeout_sec) != 0)
                return 1;
        }
        else if (!strcmp(argv[i], "--max-size"))
        {
            if (i + 1 >= argc) return missing_value(argv[i]);
            ++i;
            if (parse_int_opt(argv[i - 1], argv[i], &max_size_mb) != 0)
                return 1;
        }
        else if (!strcmp(argv[i], "--cancel-file"))
        {
            if (i + 1 >= argc) return missing_value(argv[i]);
            cancel_file = argv[++i];
        }
        else if (!strcmp(argv[i], "--keep-failed-gcode3mf"))
        {
            /* Debug-only escape hatch (2026-10-20): keep the gcode.3mf when
             * the run ends at exit 7 (postprocess-flagged unusable, G-code
             * exists) so a human can inspect the toolpaths. Default runs and
             * every other exit class are untouched — all-or-nothing output
             * suppression (P-05) stands. */
            keep_failed_gcode3mf = 1;
        }
        else if (!strcmp(argv[i], "-o") || !strcmp(argv[i], "--output"))
        {
            if (i + 1 >= argc) return missing_value(argv[i]);
            output = argv[++i];
        }
        else if (!strcmp(argv[i], "-p") || !strcmp(argv[i], "--plate"))
        {
            /* Removed 2026-09-30: the CLI always slices all plates. Rejected
             * explicitly (as every unknown option has been since 2026-11-06,
             * smell batch 2 A3): honoring-by-ignoring would silently widen a
             * single-plate request to all plates (10x work, different
             * artifact name and exit code). The C API params_json "plate_id"
             * key followed suit on 2026-11-11 (values > 0 rejected) — plate
             * selection no longer exists on any entry point. */
            fprintf(stderr, "Error: option -p/--plate has been removed; "
                            "the engine always slices all plates "
                            "(the C API params_json \"plate_id\" key is "
                            "likewise restricted to 0 = all plates)\n");
            return 1;
        }
        else if (!strcmp(argv[i], "-f") || !strcmp(argv[i], "--format"))
        {
            if (i + 1 >= argc) return missing_value(argv[i]);
            format = argv[++i];
        }
        else if (!strcmp(argv[i], "-r") || !strcmp(argv[i], "--resources"))
        {
            if (i + 1 >= argc) return missing_value(argv[i]);
            resources = argv[++i];
        }
        else if (!strcmp(argv[i], "--log"))
        {
            /* --log [path]: optional custom log path (without .log) */
            if (i + 1 < argc && argv[i+1][0] != '-')
                log_file = argv[++i];
        }
        else if (!strcmp(argv[i], "-j") || !strcmp(argv[i], "--json"))
        {
            /* Bare flag (no value) behaves like an omitted flag: left NULL,
             * the <output>.json prefill below fills it in. The old "" value
             * reached the engine as an empty path, which printed the stats
             * dump but never wrote the file — contradicting the help text
             * "Default: auto-derived" (aligned 2026-10-19, P-28). */
            if (i + 1 < argc && argv[i+1][0] != '-')
                json_output = argv[++i];
        }
        else if (argv[i][0] == '-')
        {
            /* Unknown option: reject (2026-11-06, smell batch 2 A3). The old
             * fall-through silently ignored unknown flags, so callers passing
             * removed options (e.g. --skip-preset-substitution, removed
             * 2026-09-29) or typos got a normal all-plates slice with exit 0
             * and never noticed. Breaking change for callers that relied on
             * silent tolerance — every option must now be known. Non-dash
             * arguments without a .3mf extension are still ignored; input
             * selection is unchanged. */
            fprintf(stderr, "Error: unknown option '%s'. Use -h for help.\n", argv[i]);
            return 1;
        }
        else if (argv[i][0] != '-')
        {
            /* Only accept as input file if it has a .3mf extension */
            const char* dot = strrchr(argv[i], '.');
            if (dot && dot[1] == '3'
                && (dot[2] == 'm' || dot[2] == 'M')
                && (dot[3] == 'f' || dot[3] == 'F')
                && dot[4] == '\0')
                input_3mf = argv[i];
        }
    }

    if (!input_3mf)
    {
        fprintf(stderr, "Error: input file required. Use -h for help.\n");
        return 1;
    }

    /* Reject unknown formats here instead of letting the engine silently
     * map them to gcode.3mf (param-validation: never silently coerce).
     * "gcode" (bare G-code artifact) was removed 2026-12-02 alongside the
     * already-dead OutputFormat field: plate selection — the only mode that
     * produced a bare .gcode — was removed 2026-11-11, so accepting the value
     * promised an artifact the engine cannot produce. Reject explicitly,
     * mirroring the removed -p/--plate, rather than silently ignore. */
    if (strcmp(format, "gcode") == 0)
    {
        fprintf(stderr, "Error: -f/--format gcode has been removed; the engine "
                        "always delivers a .gcode.3mf package (use -f gcode.3mf "
                        "or omit the option)\n");
        return 1;
    }
    if (strcmp(format, "gcode.3mf") != 0)
    {
        fprintf(stderr, "Error: invalid value for -f/--format: '%s' (expected \"gcode.3mf\")\n", format);
        return 1;
    }

    /* Default output path from input filename */
    char output_default[1024];
    if (!output)
    {
        const char* base = strrchr(input_3mf, '/');
        if (!base) base = strrchr(input_3mf, '\\');
        base = base ? base + 1 : input_3mf;
        snprintf(output_default, sizeof(output_default), "%s", base);
        char* dot = strrchr(output_default, '.');
        if (dot) *dot = '\0';
        output = output_default;
    }

    /* Log and JSON files are always generated.
     * Paths default to <output>.log and <output>.json when not specified.
     * The slic3r_slice engine also auto-derives these internally, but we
     * pass them explicitly so the caller (main.c) retains control. */
    char log_auto_path[1060] = {0};
    if (!log_file)
    {
        int n = snprintf(log_auto_path, sizeof(log_auto_path), "%s.log", output);
        if (n < 0 || (size_t)n >= sizeof(log_auto_path))
            log_auto_path[sizeof(log_auto_path) - 1] = '\0';
        log_file = log_auto_path;
    }

    char json_auto_path[1060] = {0};
    if (!json_output)
    {
        int n = snprintf(json_auto_path, sizeof(json_auto_path), "%s.json", output);
        if (n < 0 || (size_t)n >= sizeof(json_auto_path))
            json_auto_path[sizeof(json_auto_path) - 1] = '\0';
        json_output = json_auto_path;
    }

    /* Default resources from environment */
    if (!resources)
    {
        resources = getenv("ORCA_RESOURCES");
        if (!resources)
        {
            fprintf(stderr, "Error: --resources required (or set ORCA_RESOURCES)\n");
            return 1;
        }
    }

    if (verbose) printf("orca-slice-engine v%s\n", slic3r_version());

    /* Create slicer context */
    slic3r_ctx_t* ctx = slic3r_create(resources);
    if (!ctx)
    {
        fprintf(stderr, "FATAL: Failed to initialize slicer\n");
        return 99;
    }

    /* Build params JSON incrementally. Every append is bounds-checked and
     * every string is JSON-escaped: overflowing paths used to push the
     * write offset past the end of this buffer (stack OOB write, review
     * N1) and unescaped Windows-style paths produced unparseable JSON. */
    char params[8192];
    int pos = appendf(params, 0, sizeof(params),
        "{\"format\":\"%s\"", format);
    if (pos >= 0) pos = appendf(params, pos, sizeof(params), ",\"log_path\":");
    if (pos >= 0) pos = append_json_str(params, pos, sizeof(params), log_file);
    if (pos >= 0) pos = appendf(params, pos, sizeof(params), ",\"json_output_path\":");
    if (pos >= 0) pos = append_json_str(params, pos, sizeof(params), json_output);
    /* >= 0: an explicit 0 ("no limit") is a real value and must be emitted
     * (see the sentinel comment above); absent flags stay -1 and omit the
     * key so the engine defaults apply. */
    if (pos >= 0 && timeout_sec >= 0)
        pos = appendf(params, pos, sizeof(params), ",\"timeout_seconds\":%d", timeout_sec);
    if (pos >= 0 && max_size_mb >= 0)
        pos = appendf(params, pos, sizeof(params), ",\"max_size_mb\":%d", max_size_mb);
    if (pos >= 0 && cancel_file && cancel_file[0])
    {
        pos = appendf(params, pos, sizeof(params), ",\"cancel_file\":");
        if (pos >= 0) pos = append_json_str(params, pos, sizeof(params), cancel_file);
    }
    if (pos >= 0 && keep_failed_gcode3mf)
        pos = appendf(params, pos, sizeof(params), ",\"keep_failed_gcode3mf\":true");
    if (pos >= 0) pos = appendf(params, pos, sizeof(params), "}");
    if (pos < 0)
    {
        fprintf(stderr, "Error: arguments too long for params buffer\n");
        slic3r_destroy(ctx);
        return 1;
    }

    /* Slice. stats_out is NULL: the report is fetched whole below via the
     * two-call slic3r_get_last_stats() accessor (smell batch 2 E3,
     * 2026-11-06). The old fixed 32 KiB stack buffer was silently truncated
     * by the C API (memcpy at stats_size-1, no marker) — multi-plate
     * reports outgrow it. */
    int rc = slic3r_slice(ctx, input_3mf, output, params, NULL, 0);

    /* Exact-size heap buffer: probe, allocate, fetch. Empty report before
     * the first slice yields need==1; malloc failure just skips the echo. */
    size_t stats_need = slic3r_get_last_stats(ctx, NULL, 0);
    char* stats = stats_need ? (char*)malloc(stats_need) : NULL;
    if (stats)
        slic3r_get_last_stats(ctx, stats, stats_need);

    if (rc != SLIC3R_OK)
    {
        fprintf(stderr, "Slice failed (code %d): %s\n", rc, slic3r_get_error(ctx));
        free(stats);
        slic3r_destroy(ctx);
        return rc;
    }

    if (verbose && stats && stats[0])
    {
        printf("Stats: %s\n", stats);
    }

    free(stats);
    slic3r_destroy(ctx);
    return 0;
}
