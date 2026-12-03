# ============================================================================
# Unit tests for the cloud slicing engine
# ============================================================================
#
# Catch2 v3.5.2 is vendored as the single-header amalgamation under
# tests/catch2/ (catch_amalgamated.hpp + catch_amalgamated.cpp). The .cpp
# translation unit unconditionally supplies `main()`, so no CATCH_CONFIG_MAIN
# define or separate test_main.cpp is needed — test files just include
# <catch_amalgamated.hpp>.
#
# Build and run:
#   cmake --build <build-dir> --target engine-tests
#   ctest --test-dir <build-dir> -R engine-tests --output-on-failure
#
# These tests only exercise pure helpers that do NOT depend on libslic3r:
#   - Utils.cpp:            format_time_hhmmss(), generate_output_path()
#   - Types.hpp:            Issue factory functions (make_error/warning/tip)
#   - PlateGrid.hpp:        compute_column_count(), plate_grid_cell(),
#                           compute_plate_origin() (extracted from SliceEngine)
#   - SlicingDeadline.hpp:  deadline_expired() (extracted from SliceEngine)
#   - BuildVolumeClassify.hpp: classify_build_volume_issues() (from SliceEngine)
#   - ValidateClassify.hpp: classify_validate_exception() (from SliceEngine)
#   - FlushVolumes.hpp:     normalize_flush_volumes() (from SliceEngine)
#   - OutsideAttribution.hpp: OutsideAttributionCollector (from SliceEngine)
#   - WipeTowerShrink.hpp:  check_tower_footprint() / plan_wipe_tower_shrink()
#                           (WIPE_TOWER_SHRUNK auto-shrink planner)
# Utils.cpp is the only .cpp linked (for format_time_hhmmss/generate_output_path);
# the rest are header-only inline. gc-sections drops Utils.cpp's unused
# libslic3r references so the test binary stays free of libslic3r.
# ============================================================================

add_executable(engine-tests
    catch2/catch_amalgamated.cpp
    test_utils.cpp
    test_types.cpp
    test_plate_grid.cpp
    test_slicing_deadline.cpp
    test_build_volume_classify.cpp
    test_validate_classify.cpp
    test_flush_volumes.cpp
    test_outside_attribution.cpp
    test_wipe_tower_shrink_unit.cpp
    test_archive_safety.cpp
)

# Utils.cpp also contains resize_thumbnail()/format_exception_context() which
# reference libslic3r symbols (ThumbnailData, ModelObject). The tests only
# exercise the pure helpers (format_time_hhmmss, compute_column_count,
# generate_output_path), so drop unreferenced functions at link time via
# --gc-sections instead of dragging in all of libslic3r.
target_compile_options(engine-tests PRIVATE -ffunction-sections -fdata-sections)
target_link_options(engine-tests PRIVATE -Wl,--gc-sections)

# Vendored Catch2 amalgamation: third-party code — compile the .cpp with all
# warnings silenced (last -w wins over the target's -Wall) and take its
# headers via a SYSTEM include dir (B6 P1/P2).
set_source_files_properties(catch2/catch_amalgamated.cpp PROPERTIES COMPILE_OPTIONS "-w")

target_include_directories(engine-tests SYSTEM PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/catch2     # <catch_amalgamated.hpp>
)
target_include_directories(engine-tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}            # test_utils.hpp (if added later)
    ${CMAKE_SOURCE_DIR}/src                # Utils.hpp, Types.hpp
)

# Boost headers + archives (Utils.hpp includes <boost/filesystem.hpp>). On this
# host Boost is built privately under the OrcaSlicer deps tree; reuse the same
# headers and archives the static engine uses (captured in StaticConfig.cmake),
# so the test target never hard-codes absolute paths. The project only supports
# the ORCA_STATIC (single static binary) mode, so the static boost archives are
# always used here.
target_include_directories(engine-tests SYSTEM PRIVATE ${ORCA_STATIC_INCLUDES})
target_link_libraries(engine-tests PRIVATE ${ORCA_STATIC_BOOST_LIBS})

orca_target_warnings(engine-tests)

target_sources(engine-tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src/Utils.cpp
)

target_link_libraries(engine-tests PRIVATE pthread)

# Dual reporter: console to stdout (ctest --output-on-failure keeps working
# unchanged) plus a JUnit XML written to the build tree, recording EVERY test
# case name and status — after a red run the failed cases are read from the
# XML instead of re-running the 30-minute suite to recover them.
#   python3 tests/run_tests.py --report-only <build-dir>   # summarize
add_test(NAME engine-tests COMMAND engine-tests
    -r console
    -r "junit::out=${CMAKE_CURRENT_BINARY_DIR}/engine-tests.junit.xml")

# ============================================================================
# Integration test target — links the FULL libslic3r (unlike the lightweight
# engine-tests above). Exercises SliceEngine stages that need PresetBundle /
# real 3MF input / resources. Only built in ORCA_STATIC mode (needs libslic3r.a).
# Sources mirror the orca-slice-engine target (CMakeLists.txt:45-54) MINUS
# main.c / slic3r_c_api.cpp — the test drives SliceEngine directly in C++.
# ============================================================================
if(ORCA_STATIC)
    add_executable(engine-integration
        catch2/catch_amalgamated.cpp
        test_preset_substitution.cpp
        test_geometry_preprocess.cpp
        test_slice_e2e.cpp
        test_file_validation.cpp
        test_printer_reject.cpp
        test_filament_rollback.cpp
        test_layer_height.cpp
        test_path_conflict.cpp
        test_temp_mode.cpp
        test_boundary.cpp
        test_gcode_security.cpp
        test_filament_count.cpp
        test_unsupported.cpp
        test_need_support_on.cpp
        test_wipe_tower_shrink.cpp
        test_accuracy.cpp
        test_high_flow.cpp
        test_filament_is_support.cpp
        test_print_sequence.cpp
        test_c_api.cpp
        test_cli.cpp
        # Shared helpers (D3/D6, 2026-12-02): run_on, issue predicates and 3MF
        # extraction used to be copy-pasted per test file with drifting
        # semantics; the fixed /tmp paths likewise collided across processes.
        TestHelpers.cpp
        ${CMAKE_SOURCE_DIR}/src/SliceEngine.cpp
        ${CMAKE_SOURCE_DIR}/src/SliceEngineLoad.cpp
        ${CMAKE_SOURCE_DIR}/src/SliceEnginePresets.cpp
        ${CMAKE_SOURCE_DIR}/src/SliceEngineGeometry.cpp
        ${CMAKE_SOURCE_DIR}/src/SliceEnginePlate.cpp
        ${CMAKE_SOURCE_DIR}/src/SliceEngineOutput.cpp
        ${CMAKE_SOURCE_DIR}/src/slic3r_c_api.cpp
        ${CMAKE_SOURCE_DIR}/src/PresetRollback.cpp
        ${CMAKE_SOURCE_DIR}/src/JsonReport.cpp
        ${CMAKE_SOURCE_DIR}/src/GeometryCheck.cpp
        ${CMAKE_SOURCE_DIR}/src/Utils.cpp
        # src/nanosvg.cpp removed — same duplicate-symbol reason as the main
        # engine target (libslic3r/Format/svg.cpp now embeds nanosvg).
    )

    # Reuse the exact include dirs / defines / flags / link list of the static
    # engine (see CMakeLists.txt:56-77). Drop non-existent include dirs.
    # Own dirs (tests/, src/) stay non-SYSTEM; vendored catch2 and every
    # dependency header dir are SYSTEM (B6 P1) so their warnings stay out.
    set_source_files_properties(catch2/catch_amalgamated.cpp PROPERTIES COMPILE_OPTIONS "-w")
    set(_int_ext_inc_dirs "")
    foreach(_d IN LISTS ORCA_STATIC_INCLUDES)
        if(EXISTS "${_d}")
            list(APPEND _int_ext_inc_dirs "${_d}")
        endif()
    endforeach()
    target_include_directories(engine-integration SYSTEM PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/catch2"
        ${_int_ext_inc_dirs})
    target_include_directories(engine-integration PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_SOURCE_DIR}/src")

    # test_cli.cpp shells out to the real executable; make sure it is built
    # first and pass its path in.
    add_dependencies(engine-integration orca-slice-engine)

    # Test resources root (B4, 2026-11-06): the integration tests drive
    # slic3r_create()/CLI -r against real presets under <root>/profiles.
    # Default = the repo's resources/profiles submodule (snapmaker-profiles);
    # an SDK layout (CI) or out-of-tree resources can point elsewhere with
    # -DORCA_TEST_RESOURCES_ROOT=<path> instead of editing this file;
    # configure fails fast with guidance when wrong — a missing-resources
    # failure otherwise surfaces only mid-suite as PRESETS_MISSING test errors.
    set(ORCA_TEST_RESOURCES_ROOT "${CMAKE_SOURCE_DIR}/resources"
        CACHE PATH "Resources root containing profiles/ for engine-integration tests")
    if(NOT EXISTS "${ORCA_TEST_RESOURCES_ROOT}"
       OR NOT EXISTS "${ORCA_TEST_RESOURCES_ROOT}/profiles")
        message(FATAL_ERROR
            "ORCA_TEST_RESOURCES_ROOT='${ORCA_TEST_RESOURCES_ROOT}' does not contain profiles/.\n"
            "The integration tests consume real presets via slic3r_create()/CLI -r.\n"
            "Fix: git submodule update --init   (default layout <repo>/resources)\n"
            "or:  -DORCA_TEST_RESOURCES_ROOT=<resources root containing profiles/>")
    endif()

    target_compile_definitions(engine-integration PRIVATE
        ${ORCA_STATIC_DEFINES}
        ENGINE_VERSION="${ENGINE_VERSION}"
        ORCA_ENGINE_EXE="$<TARGET_FILE:orca-slice-engine>"
        ORCA_TEST_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/u1_preset_test.3mf"
        ORCA_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
        ORCA_TEST_RESOURCES="${ORCA_TEST_RESOURCES_ROOT}/profiles"
        # Root containing profiles/ — what slic3r_create() and CLI -r expect
        # (the C API appends "/profiles" itself; see slic3r_c_api.cpp).
        ORCA_TEST_RESOURCES_ROOT="${ORCA_TEST_RESOURCES_ROOT}"
    )

    target_compile_options(engine-integration PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-fext-numeric-literals;-fsigned-char>)
    orca_target_warnings(engine-integration)
    set_target_properties(engine-integration PROPERTIES
        CXX_STANDARD 17 CXX_EXTENSIONS ON
        POSITION_INDEPENDENT_CODE ON)

    target_link_libraries(engine-integration PRIVATE ${ORCA_STATIC_LIBS})
    # LTO -Wodr suppression, same as the engine target. Re-verified 2026-11-13:
    # with this flag removed the link emits exactly one fork-side warning
    # (dep_TBB tbbmalloc/Customize.h:95 tbb::detail::d1::notify_type [-Wodr])
    # from inside the prebuilt .a — not from this repo's own headers, which
    # are ODR-clean since BuildVolumeClassify.hpp got its missing `inline`.
    target_link_options(engine-integration PRIVATE -Wno-odr)

    add_test(NAME engine-integration COMMAND engine-integration
        -r console
        -r "junit::out=${CMAKE_CURRENT_BINARY_DIR}/engine-integration.junit.xml")

    # Wrapped ctest: the script runs ctest, then ALWAYS parses the JUnit XML
    # written above and prints the failed case names (a plain COMMAND sequence
    # here would stop at ctest's non-zero exit and never reach the summary).
    add_custom_target(run-tests
        COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/run_tests.py ${CMAKE_BINARY_DIR}
        DEPENDS engine-tests engine-integration
        COMMENT "Running engine-tests + engine-integration via CTest (JUnit report + failure summary)"
    )
endif()
