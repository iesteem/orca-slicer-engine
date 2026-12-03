# orca-slice-engine

Static slicing engine. Compiles `main.c` (C CLI frontend) together with the engine C++ sources into a single `orca-slice-engine` binary that **statically links libslic3r + all bundled dependencies** (CGAL, OCCT, Boost, OpenCV, TBB). At runtime only the standard system libraries remain dynamic (`readelf -d` → libstdc++, libexpat, libfontconfig, libz, libm, libgcc_s, libc, ld-linux); no project-specific `.so`/`.dll`. Linux only.

## Project documents

- [CHARTER.md](CHARTER.md) — 为何存在、边界、宪法级设计决策
- [METHODOLOGY.md](METHODOLOGY.md) — 工作方法论原则
- [docs/requirements/](docs/requirements/) — 需求与验收（版本变更见 fix-requirements-*.md，版本以 `ENGINE_VERSION` 为准）
- [docs/precedents/](docs/precedents/) — 行为判例库（已实测确认的行为契约与根因）

**Architecture:**

```
orca-slice-engine (single static binary, Linux)
  ├── main.c                 ← C CLI frontend (pure C, #include "slic3r_c_api.h")
  ├── slic3r_c_api.{h,cpp}   ← ABI boundary: 8 pure-C exports, zero C++ type leakage
  ├── SliceEngine*.cpp + engine sources (JsonReport / GeometryCheck / Utils / PresetRollback)
  │     (class split per domain: core / Load / Presets / Geometry / Plate / Output)
  └── statically linked: libslic3r.a + CGAL + OCCT + Boost + OpenCV + TBB
```

## Prerequisites

- CMake ≥ 3.13
- A C11 + C++17 toolchain (GCC or Clang) on **Linux**
- A fully built **OrcaSlicer** tree (`ORCA_ROOT`). This project does not vendor
  libslic3r; it links `libslic3r.a` and the other static archives extracted from
  an OrcaSlicer build. The `resources/` preset directory is also taken from there.

## Obtaining the static libraries

`scripts/gen_static_libs.sh` inspects an existing OrcaSlicer build and writes
`cmake/StaticConfig.cmake`, which defines the authoritative library list
(`ORCA_STATIC_LIBS`), include directories (`ORCA_STATIC_INCLUDES`) and compile
defines (`ORCA_STATIC_DEFINES`):

```bash
ORCA_ROOT=/path/to/OrcaSlicer scripts/gen_static_libs.sh
```

You also need the preset `resources/` directory — a git submodule
(`snapmaker-profiles`, checked out at `resources/profiles`) — available at
runtime (set via `ORCA_RESOURCES` or `-r`). The repo tree already has the
runtime layout, so you can point `ORCA_RESOURCES` at the repo's `resources/`
directly; the packaging step copies it to `package/resources`.

## Build (ORCA_STATIC — the only mode)

```bash
git clone https://github.com/iesteem/orca-slice-engine.git
cd orca-slice-engine
git submodule update --init

# 1. Generate cmake/StaticConfig.cmake from a built OrcaSlicer tree
ORCA_ROOT=/path/to/OrcaSlicer scripts/gen_static_libs.sh

# 2. Configure + build the single static binary
cmake -S . -B build-static -DORCA_STATIC=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-static -j
```

Output: `build-static/orca-slice-engine` — a single static executable. All engine
and third-party libraries are baked in; the only runtime `.so` dependencies are
the standard system libraries (libstdc++, libgcc_s, libc, libm, libz, libexpat,
libfontconfig, ld-linux — 8 `NEEDED` entries per `readelf -d`).

## Run

```bash
export ORCA_RESOURCES="$(pwd)/resources"   # repo tree works as-is; or package/resources after packaging
./build-static/orca-slice-engine model.3mf -v
```

The preset `resources/` directory must be available at runtime (via
`ORCA_RESOURCES` or `-r`).

## Updating the presets submodule

The parent repo pins `resources/profiles` to a specific commit of
`snapmaker-profiles`. To advance the pin to a newer version:

```bash
cd resources/profiles
git fetch origin
git checkout origin/main        # or a specific commit / tag
cd ../..
git add resources/profiles      # stages the new gitlink (pinned commit)
git commit -m "chore: bump snapmaker-profiles to <version>"
```

The new preset version takes effect for everyone once that parent-repo
commit lands; fresh clones pick it up automatically via
`git submodule update --init`.

## CLI Reference

```
orca-slice-engine <input.3mf> [options]

  -o, --output <path>   Output path (without extension, default: derived from input)
  -f, --format <fmt>    Must be "gcode.3mf" (the default). "gcode" was removed:
                        the engine always delivers a .gcode.3mf package
  -r, --resources <dir> Resources directory (or set ORCA_RESOURCES env var)
  -t, --timeout <sec>   Slicing timeout in seconds (0 = no limit). Note: enforced
                        BETWEEN plates — the current plate always finishes so its
                        diagnostics are preserved; skipped plates report
                        SLICING_TIMEOUT.
  --max-size <mb>       Max input file size in MB (0 = no limit)
  --cancel-file <file>  Watchdog file for external cancellation
  --log [file]          Log file path (default: auto-derived from output)
  -j, --json [file]     JSON statistics output path (default: auto-derived)
  -v, --verbose         Verbose output
  -h, --help            Show this help
```

## Updating when OrcaSlicer changes

This project **statically links** libslic3r, so any OrcaSlicer change requires
regenerating the static library config and rebuilding from source — there is no
runtime DLL to "swap":

```
┌────────────────────────────────────────────┐
│  your repo (main.c + engine C++ sources)    │
│  depends on: slic3r_c_api.h (8 C functions) │
├────────────────────────────────────────────┤
│  slic3r_c_api.h   ← ABI boundary           │  ← if stable, no recompile needed
├────────────────────────────────────────────┤
│  libslic3r.a + CGAL + OCCT + Boost (static) │  ← extracted from OrcaSlicer
└────────────────────────────────────────────┘
```

### What changes and what to do

| Upstream change | Impact | Action |
|----------------|--------|--------|
| libslic3r internal implementation | Rebuild needed | Regenerate StaticConfig, rebuild |
| libslic3r header API changes | SliceEngine.cpp may break | Update engine source, rebuild |
| `slic3r_c_api.h` signature changes | Callers need recompile | Update header, rebuild |
| `resources/` format changes | Runtime may fail | Replace resources directory |

### Update workflow

```
1. Rebuild OrcaSlicer -> new libslic3r.a + deps
2. ORCA_ROOT=<new OrcaSlicer> scripts/gen_static_libs.sh
3. cmake --build build-static -j
4. slic3r_c_api.h changed?
   - Yes -> cp new header to src/, rebuild
   - No  -> engine is fine, just relink
```

The C API is designed to be ABI-stable, so most minor updates only need steps 1–3.

## C API

| Function | Purpose |
|----------|---------|
| `slic3r_create(resources_dir)` | Init presets, return opaque handle |
| `slic3r_slice(ctx, 3mf, output, params, stats)` | Full slice pipeline |
| `slic3r_destroy(ctx)` | Cleanup |
| `slic3r_get_error(ctx)` | Last error string |
| `slic3r_version()` | Version string |
| `slic3r_cancel(ctx)` | Async cancellation |
| `slic3r_is_cancelled(ctx)` | Check cancellation flag |
| `slic3r_get_last_stats(ctx, out, size)` | Full (never-truncating) JSON stats from the last slice |

See `src/slic3r_c_api.h` for full documentation.

## Security notes (untrusted input)

Risk decisions from the 2026-11-13 external review (triaged at `5ca414b`):

- **Per-layer custom G-code passes through by design (accepted risk).**
  `strip_user_content()` clears config-level custom-G-code keys, but the
  model-level channel (`Metadata/custom_gcode_per_layer.xml` in the 3MF) is
  deliberately preserved: height-range colour change — a product feature —
  rides the same storage, and the TOOL_HEIGHT_OUTSIDE attribution pipeline
  (Case 37) depends on it. If the engine is fed untrusted uploads, the
  cloud front end MUST strip or whitelist per-layer custom G-code before
  slicing; the engine does not do it.
- **Thumbnail decode is pixel-budgeted** (`SliceEngineGeometry.cpp`): PNG
  files are rejected before decode when IHDR dimensions exceed 4096 per
  axis / 4M pixels per image / 16M pixels cumulative per run — a compressed
  bomb that passes the 4 MB file-size guard cannot amplify into
  hundred-MB decode buffers.
- **Timeout is plate-granular by design**: `--timeout` is checked at plate
  boundaries only; a single pathological plate runs to completion. Cloud
  workers must enforce a total wall-clock limit externally (watchdog).
- **The per-task temp dir is RAII-owned** (`TaskTempDirGuard`): created
  only after caller params validate, removed on every exit path.
- **C API contexts share process-global libslic3r state** (documented
  2026-12-02, smell E4): resources/data/temp directories and the log core are
  process-wide; each successful `slic3r_create()` rebinds them for the whole
  process. Use one resources root per process — a second context with a
  different root silently changes the first context's runtime environment.
- Output path collision checking is not atomic (check-then-write): callers
  running concurrent tasks must give each task its own output directory.

## Build modes

This project has a **single build mode: ORCA_STATIC** — a single static
executable that statically links libslic3r and all dependencies. See
[Build](#build-orca_static--the-only-mode) above for the exact commands. The
previous Consumer mode (linking a prebuilt `slic3r.dll`) has been removed.
