#pragma once

// Umbrella / forwarding header — the historical single include for engine
// sources and tests. Definitions live in focused headers:
//   ExitCodes.hpp   — EXIT_* aliases of the C ABI SLIC3R_* codes
//   Issue.hpp       — IssueLevel / Issue / make_* factories / GLOBAL_ISSUE
//   SliceStats.hpp  — SliceOutputStats (FilamentDetail / PlateStats)
//   TempFileGuard.hpp — RAII temp-file cleanup guard
// Existing #include "Types.hpp" lines keep working unchanged; new code may
// include the focused header directly.

#include "ExitCodes.hpp"
#include "Issue.hpp"
#include "SliceStats.hpp"
#include "TempFileGuard.hpp"

// Preset gate constant — the ONLY printer model this engine slices. Consumed
// by the Stage 1.1 gate (SliceEngine::validate_printer_model) and, as a
// provably-redundant fallback, by PresetRollback (see the invariant note
// there). Do NOT extend into a generic default for other printer families.
inline constexpr const char* DEFAULT_PRINTER_MODEL = "Snapmaker U1";

// (OutputFormat removed 2026-12-02.) It distinguished a bare .gcode artifact
// from the .gcode.3mf package, but plate selection — the only mode that ever
// produced a bare .gcode — was removed 2026-11-11 and generate_output_path
// now always emits .gcode.3mf. The enum had one assignment and zero readers;
// keeping it let the CLI/API advertise a format choice that did nothing.
