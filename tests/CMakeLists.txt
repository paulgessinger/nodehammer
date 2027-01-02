add_executable(nodehammer_tests
    test_main.cpp
    event/test_event_record.cpp
    event/test_event_recording.cpp
    geometry/test_approximation.cpp
    geometry/test_drift_chamber.cpp
    geometry/test_subtract_daughters.cpp
    tessellation/test_wire_cut.cpp
    ir/test_occurrence_tree.cpp
    ir/test_element_catalog.cpp
    ir/test_shared_flatbuffer.cpp
    ir/test_legacy_shared.cpp
    ir/test_shared_geometry.cpp
    ir/test_semantic_ir.cpp
    ir/test_json_roundtrip.cpp
    ir/test_shape_variant.cpp
    ir/test_flatbuffer_roundtrip.cpp
    ir/test_render_nhr_exporter.cpp
    ir/test_render_flatbuffer_roundtrip.cpp
    config/test_config_loader.cpp
    config/test_config_writer.cpp
    config/test_config_validator.cpp
    config/test_config_fixtures.cpp
    config/test_predicate_parser.cpp
    config/test_lua_config.cpp
    import/test_synthetic_importer.cpp
    import/test_importer_options.cpp
    selection/test_predicate.cpp
    selection/test_selector.cpp
    selection/test_occurrence_selector.cpp
    selection/test_shared_export.cpp
    selection/test_selection_cache.cpp
    tessellation/test_primitive_tessellator.cpp
    tessellation/test_generic_trap.cpp
    tessellation/test_shading.cpp
    tessellation/test_boolean_tessellator.cpp
    tessellation/test_tessellation_pass.cpp
    tessellation/test_wedge_cut.cpp
    tessellation/test_build_pipeline.cpp
    api/test_api_surface.cpp
    api/test_api_equivalence.cpp
    api/test_config_wrapper.cpp
    export/test_export_resolve.cpp
    export/test_gltf_exporter.cpp
    export/test_render_exporter_registry.cpp
    export/test_semantic_exporter_registry.cpp
    viewer/test_bag_project_fs.cpp
    viewer/test_build_session.cpp
    viewer/test_byte_buffer.cpp
    viewer/test_app_state.cpp
    viewer/test_ui_state.cpp
    viewer/test_event_render_data.cpp
    viewer/test_calo_mesh.cpp
    viewer/test_calo_profile.cpp
    viewer/test_calo_projection.cpp
    viewer/test_event_track_path.cpp
    viewer/test_event_source.cpp
    viewer/test_event_session.cpp
    viewer/test_event_step.cpp
    viewer/test_outline_data.cpp
    viewer/test_event_outlines.cpp
    viewer/test_event_pick.cpp
    viewer/test_detector_inspector.cpp
    viewer/test_detector_pick.cpp
    viewer/test_detector_tree.cpp
    viewer/test_event_inspector.cpp
    viewer/test_wire_lod.cpp
    viewer/test_mesh_buffer_batch.cpp
    viewer/test_scene_instances.cpp
    viewer/test_tube_lod.cpp
    viewer/test_tube_occlusion.cpp
    viewer/test_camera.cpp
    viewer/test_touch_navigation.cpp
    viewer/test_camera_json.cpp
    viewer/test_camera_transition.cpp
    viewer/test_lighting.cpp
    viewer/test_viewer_connection.cpp
    viewer/test_viewer_protocol.cpp
    viewer/test_scene_present_gate.cpp
    viewer/test_dynamic_render_scale.cpp
    viewer/test_progressive_aa.cpp
    web/test_runtime_locator.cpp
    test_scene_build.cpp
    test_compute_pipeline.cpp
    test_markup.cpp
    test_timing.cpp
)

# FilesystemProjectFs and NativeBagProjectFs are native-only; the
# sources are gated the same way in nodehammer_lib. Tests follow.
if(NOT EMSCRIPTEN)
    # The static server and its tests: no sockets in the wasm sandbox, and the
    # module the server exists to serve is the thing being served. httplib is
    # PRIVATE to the core, so this suite declares it rather than inheriting it
    # by accident -- the same rule tinygltf follows below.
    target_sources(nodehammer_tests PRIVATE web/test_static_server.cpp web/test_stage.cpp)
    target_link_libraries(nodehammer_tests PRIVATE nodehammer_event_http)

    # Exercise the real Connector and loopback server without a browser or
    # a second, Emscripten build. The headless controller fetches no assets.
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        set(probe_assets "${CMAKE_CURRENT_BINARY_DIR}/live-probe-assets")
        foreach(asset IN ITEMS index.html compute_worker.js nodehammer-gles3.js nodehammer-gles3.wasm
                nodehammer-wgpu.js nodehammer-wgpu.wasm nodehammer-compute.js nodehammer-compute.wasm)
            file(WRITE "${probe_assets}/${asset}" "unused")
        endforeach()
        file(WRITE "${probe_assets}/nh_runtime.json"
            "{\"schema\": ${NH_WEB_RUNTIME_SCHEMA}, \"version\": \"test\"}")
        add_test(NAME connector_live_events
            COMMAND Python3::Interpreter
                "${PROJECT_SOURCE_DIR}/examples/event_display/live_probe/check.py"
                "$<TARGET_FILE:nodehammer_live_probe>" "$<TARGET_FILE:nodehammer>"
                --web-assets "${probe_assets}")
        set_tests_properties(connector_live_events PROPERTIES TIMEOUT 90)
    else()
        message(STATUS "Skipping connector_live_events because Python 3 was not found")
    endif()

    target_sources(nodehammer_tests PRIVATE
        cli/test_cli_events.cpp
        viewer/test_event_load_job.cpp
        viewer/test_event_producer.cpp
        web/test_event_server.cpp
        web/test_event_routes.cpp
        web/test_event_client.cpp
        viewer/test_filesystem_project_fs.cpp
        viewer/test_native_bag_project_fs.cpp
    )
else()
    target_sources(nodehammer_tests PRIVATE viewer/test_event_load_job_web.cpp)
endif()

# ── The command line ──────────────────────────────────────────────────────────
#
# `cli::run` in process, which is the only way these cases could exist: while
# every command ended in `std::exit` a failing one took the test binary with it,
# so there was nothing to assert afterwards and consequently no CLI tests at all.
#
# Linked here rather than as a target of its own because the suite it belongs to
# is this one -- the cases are about behaviour, not about linkage. The *linkage*
# question (is `cli::run` reachable through the installed shared library?) is
# tests/public/'s, and is asked there.
#
# No link line of its own: the command sources are part of the core now, so
# nodehammer_lib carries them like everything else this binary tests.
#
# Emscripten included, deliberately. This is the only binary that links the CLI
# into a wasm module -- the wasm build has the viewer on, so it emits the runtime
# bundles and the compute worker and never the headless `nodehammer` exe -- which
# made it the first thing ever to meet issue #76: CLI11 up to 2.6.2 wrote its
# character tables as namespace-scope references bound to temporaries, and a
# module that links one traps in `__funcs_on_exit` with "function signature
# mismatch" on the way out, after every test has passed. The fix is the CLI11
# floor in cmake/Dependencies.cmake and conanfile.py; this line is what would
# notice it slipping, so it is a regression test and not merely a suite member.
target_sources(nodehammer_tests PRIVATE
    cli/test_cli_run.cpp
    cli/test_import_log_guard.cpp
    cli/test_cli_shared.cpp
    cli/test_cli_inspect_json.cpp
    cli/test_cli_config.cpp
    cli/test_cli_convert_stages.cpp
)

# `skills` is registered only where it is compiled, and it is native-only: it
# writes into directories the user keeps, which under Emscripten is a virtual
# filesystem that vanishes with the tab. Adding the suite unconditionally would
# assert on an unknown subcommand over there.
if(NOT EMSCRIPTEN)
    target_sources(nodehammer_tests PRIVATE cli/test_cli_skills.cpp)

    # The generator, over a fixture rather than over `skills/`.
    #
    # Everything above tests the skill this build happens to carry. This tests
    # the *next* one: the fixture holds a name that is not a valid C++
    # identifier and a file nested below the skill directory, which is where the
    # generator broke -- `kFiles_${name}` emitted `kFiles_with-dash`, and one
    # skill with a plain name hid it completely.
    add_test(NAME cmake_generate_skills_data
             COMMAND ${CMAKE_COMMAND}
                 -DNH_GENERATOR=${CMAKE_SOURCE_DIR}/cmake/GenerateSkillsData.cmake
                 -DNH_FIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/skills
                 -DNH_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/skills_fixture
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/generate_skills_data_test.cmake)
endif()

# ── A bare invocation, over the built executable ──────────────────────────────
#
# The assertion neither in-process suite can make. `cli::run({})` has always
# printed the help, so tests/cli/ cannot see the difference; what changed is the
# *executable*, which used to turn no arguments into `viewer` before calling in.
# Only running the real binary distinguishes those, and only in a build where the
# viewer exists to be defaulted to -- which is exactly the configuration where
# the old behaviour lived.
#
# It asserts the usage line rather than merely a zero exit, because opening a
# window would also exit 0 eventually; the help text is the part that a viewer
# launch would not produce.
if(NODEHAMMER_WITH_VIEWER AND NOT EMSCRIPTEN)
    add_test(NAME cli_bare_invocation_prints_help COMMAND $<TARGET_FILE:nodehammer>)
    set_tests_properties(cli_bare_invocation_prints_help PROPERTIES
        PASS_REGULAR_EXPRESSION "nodehammer \\[OPTIONS\\]")
endif()

if(TARGET nodehammer_app AND Python3_Interpreter_FOUND)
    add_test(NAME macos_app_bundle
        COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/viewer/check_macos_bundle.py"
                "$<TARGET_BUNDLE_DIR:nodehammer_app>" "${PROJECT_VERSION}"
                --sparkle-version "${NH_SPARKLE_VERSION}")
    add_test(NAME macos_sparkle_signing
        COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/viewer/check_sparkle_signing.py"
                "${nh_sparkle_SOURCE_DIR}")
    if(Python3_VERSION VERSION_GREATER_EQUAL 3.11)
        add_test(NAME macos_app_candidate_inputs
            COMMAND Python3::Interpreter -m unittest discover
                    -s "${CMAKE_CURRENT_SOURCE_DIR}/viewer" -p "test_macos_*.py")
    endif()
endif()

# ── The viewer command, over the built executable ─────────────────────────────
#
# The only place its fifteen converted `std::exit` sites can be reached. The
# `viewer` subcommand is registered by src/cli/main.cpp, not by `cli::run` --
# it constructs a window, so it cannot live in a shared library that must
# resolve every symbol it names -- which means neither the in-process cases
# above nor tests/python/test_cli.py can see it. Both of those skipped it
# silently before this existed, which is a worse kind of gap than no test.
#
# Two entries per case because CTest reads them separately:
# PASS_REGULAR_EXPRESSION supersedes the exit code, so the code needs a WILL_FAIL
# test of its own. Both are cheap -- these fail during argument validation,
# before any window or GPU context is touched, so they run on a headless CI
# machine exactly as they do on a desktop.
if(NODEHAMMER_WITH_VIEWER AND NOT EMSCRIPTEN)
    function(nh_add_viewer_usage_test name code)
        add_test(NAME cli_viewer_${name}_reports
                 COMMAND $<TARGET_FILE:nodehammer> ${ARGN})
        set_tests_properties(cli_viewer_${name}_reports PROPERTIES
            PASS_REGULAR_EXPRESSION "${code}")

        add_test(NAME cli_viewer_${name}_fails
                 COMMAND $<TARGET_FILE:nodehammer> ${ARGN})
        set_tests_properties(cli_viewer_${name}_fails PROPERTIES WILL_FAIL TRUE)
    endfunction()

    nh_add_viewer_usage_test(missing_event_file NH0901 viewer open --event-file no-such-events.json)
    nh_add_viewer_usage_test(conflicting_tube_occlusion "excludes --.*tube-occlusion"
                             viewer open --tube-occlusion --no-tube-occlusion
                             --event-file no-such-events.json)
    nh_add_viewer_usage_test(tube_motion_options NH0901 viewer open --motion-tube-lod
                             --tube-occlusion --event-file no-such-events.json)
    nh_add_viewer_usage_test(live_non_loopback NH0900 viewer serve --host 0.0.0.0 --live-events)
    nh_add_viewer_usage_test(negative_event_cut NH0900 viewer open --event-demo --event-cut -1)
    nh_add_viewer_usage_test(invalid_event_xray "--event-xray: invalid"
                             viewer open --event-xray invalid --event-file no-such-events.json)
    nh_add_viewer_usage_test(conflicting_event_xray "excludes --event-"
                             viewer open --event-xray all --event-outline-xray
                             --event-file no-such-events.json)
    nh_add_viewer_usage_test(selected_event_xray NH0901
                             viewer open --event-xray selected --event-file no-such-events.json)
    nh_add_viewer_usage_test(outline_xray NH0901
                             viewer open --event-outline-xray --event-file no-such-events.json)
    nh_add_viewer_usage_test(unknown_event_key NH0900 viewer open --event-demo --event-key absent)
    # Reject corrupt archives before treating them as ordinary detector-only
    # projects, and check malformed bundled defaults before starting graphics.
    set(event_project_dir "${CMAKE_CURRENT_BINARY_DIR}/startup-project")
    file(MAKE_DIRECTORY "${event_project_dir}")
    file(WRITE "${event_project_dir}/corrupt.nhproj" "not a zip")
    file(WRITE "${event_project_dir}/nodehammer.toml"
        "[project]\nconfig='a.toml'\ngeometry='b.nhb'\n[events]\nsource='example.nhe'\ninitial_index=-1\n")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf invalid.nhproj --format=zip nodehammer.toml
                    WORKING_DIRECTORY "${event_project_dir}" COMMAND_ERROR_IS_FATAL ANY)
    nh_add_viewer_usage_test(corrupt_event_project NH1100
        viewer "${event_project_dir}/corrupt.nhproj" open --event-index 1)
    nh_add_viewer_usage_test(invalid_event_project NH1413
        viewer "${event_project_dir}/invalid.nhproj" shot -o shot.png)
    nh_add_viewer_usage_test(invalid_event_project_selector NH1413
        viewer "${event_project_dir}/invalid.nhproj" open --event-key example)
    foreach(case corrupt_event_project invalid_event_project invalid_event_project_selector)
        set_tests_properties(cli_viewer_${case}_reports cli_viewer_${case}_fails PROPERTIES TIMEOUT 15)
    endforeach()
    # A worker error must reach the CLI before the platform opens a window.
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/startup-event.json" [=[{"one":{}}]=])
    nh_add_viewer_usage_test(unknown_event_index "No matching event ordinal" viewer open
        --event-file "${CMAKE_CURRENT_BINARY_DIR}/startup-event.json" --event-format phoenix
        --event-index 1)
    set_tests_properties(cli_viewer_unknown_event_index_reports cli_viewer_unknown_event_index_fails
        PROPERTIES TIMEOUT 15)
    nh_add_viewer_usage_test(partial_camera NH0900 viewer open --camera-distance 5)
    nh_add_viewer_usage_test(event_shot_incomplete_detector NH0900
                             viewer --input odd.nhb.zst shot --event-demo -o shot.png)
    nh_add_viewer_usage_test(event_bench_incomplete_detector NH0900
                             viewer --config tracker.toml bench --event-demo -o bench.json)
    nh_add_viewer_usage_test(shot_without_input NH0900 viewer shot -o shot.png)

    # Opt in on machines with a GPU and a window server. A display link that
    # never delivers its first frame otherwise leaves the CLI waiting forever.
    option(NODEHAMMER_TEST_VIEWER_SHOT "Run a real native viewer screenshot" OFF)
    if(NODEHAMMER_TEST_VIEWER_SHOT)
        add_test(NAME cli_viewer_shot COMMAND ${CMAKE_COMMAND}
            -DVIEWER=$<TARGET_FILE:nodehammer>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cli/viewer_shot.cmake)
        set_tests_properties(cli_viewer_shot PROPERTIES TIMEOUT 30)
    endif()
    nh_add_viewer_usage_test(bench_without_input NH0900 viewer bench -o bench.json)
    nh_add_viewer_usage_test(missing_project_path NH0901
                             viewer no-such-directory-anywhere open)
    nh_add_viewer_usage_test(missing_input NH0901
                             viewer --input no-such-file.gdml open)

    # The boundary the split exists to enforce. A window option under `serve`
    # used to be caught by `refuseNativeOnlyOptions`, a hand-maintained
    # allowlist inside the command; now `serve` simply never declares one, so
    # CLI11 refuses it and the list cannot fall out of step with reality.
    # `--screenshot` was the case that motivated the check, because it would
    # otherwise have looked like it worked.
    add_test(NAME cli_viewer_serve_refuses_window_options
             COMMAND $<TARGET_FILE:nodehammer> viewer serve --width 100)
    set_tests_properties(cli_viewer_serve_refuses_window_options PROPERTIES
        WILL_FAIL TRUE)

    # A bare `viewer` still opens a window: a .desktop `Exec=` or an installer
    # shortcut invokes exactly that (#74). It cannot be run headless, so what is
    # asserted is that the parser accepts it and reaches the window rather than
    # answering "a subcommand is required" -- which is what `require_subcommand(1)`
    # would have done.
    add_test(NAME cli_viewer_bare_is_not_a_usage_error
             COMMAND $<TARGET_FILE:nodehammer> viewer no-such-directory-anywhere)
    set_tests_properties(cli_viewer_bare_is_not_a_usage_error PROPERTIES
        PASS_REGULAR_EXPRESSION "NH0901")

    # `--help` explicitly, alongside the bare invocation above. They reach the
    # text by different routes -- `run` prints it directly when there are no
    # arguments, while this one goes through CLI11's own help path -- and the
    # program name is set in a third place again, so the two together are what
    # pin all three to the same answer.
    add_test(NAME cli_help_names_the_program
             COMMAND $<TARGET_FILE:nodehammer> --help)
    set_tests_properties(cli_help_names_the_program PROPERTIES
        PASS_REGULAR_EXPRESSION "nodehammer \\[OPTIONS\\]")
endif()

# ZipWorkingSet and the project manifest are unconditional in the core and
# cross-platform, so these run everywhere.
#
# miniz is PRIVATE to the core — no internal header names it — but these tests
# open the produced archives with miniz directly, so they declare it themselves.
target_sources(nodehammer_tests PRIVATE
    viewer/test_zip_working_set.cpp
    viewer/test_project_manifest.cpp
    viewer/test_publish_dialog.cpp
)
target_link_libraries(nodehammer_tests PRIVATE miniz::miniz)

# The archive tests exercise the native save-to-path internals (saveTo /
# writeBytesAtomic), so they stay gated native even though ArchiveProjectFs
# itself is cross-platform — but no longer gated on the viewer, since the
# archive stack is unconditional in the core.
if(NOT EMSCRIPTEN)
    target_sources(nodehammer_tests PRIVATE
        viewer/test_archive_project_fs.cpp
        viewer/test_archive_export.cpp
    )

    # Packing mounts a FilesystemProjectFs, so it is native-only for the same
    # reason src/project/pack.cpp is.
    target_sources(nodehammer_tests PRIVATE project/test_pack.cpp)
endif()

# WatchedFilesystemProjectFs, SceneBuildJob and the desktop launcher need the native viewer.
if(NOT EMSCRIPTEN AND NODEHAMMER_WITH_VIEWER)
    target_sources(nodehammer_tests PRIVATE
        ${PROJECT_SOURCE_DIR}/src/desktop/launch.cpp
        viewer/test_build_controller.cpp
        viewer/test_cloud_chamber.cpp
        viewer/test_launch_hooks.cpp
        viewer/test_project_storage.cpp
        viewer/test_scene_build_job.cpp
        viewer/test_watched_filesystem_project_fs.cpp
    )
    # Exercise the real worker without exposing backend defines to the test suite.
    target_link_libraries(nodehammer_tests PRIVATE $<LINK_ONLY:nodehammer_viewer>)
endif()

target_compile_definitions(nodehammer_tests PRIVATE
    NODEHAMMER_FIXTURES_DIR="${CMAKE_SOURCE_DIR}/fixtures"
    $<$<CXX_COMPILER_ID:MSVC>:_CRT_SECURE_NO_WARNINGS>
)

target_link_libraries(nodehammer_tests PRIVATE
    nodehammer_lib
    Catch2::Catch2WithMain
    # export/test_gltf_exporter.cpp includes <tiny_gltf_v3.h> directly, to read back
    # what the exporter produced. tinygltf is PRIVATE to the core (nothing in an
    # internal header names it), so the test declares it rather than inheriting
    # it by accident.
    tinygltf::tinygltf
)

if(NODEHAMMER_WITH_TGEO OR NODEHAMMER_WITH_DD4HEP)
    target_compile_definitions(nodehammer_tests PRIVATE NH_WITH_TGEO=1)
endif()

if(NODEHAMMER_WITH_GEANT4)
    target_sources(nodehammer_tests PRIVATE import/test_gdml_importer.cpp)
    target_include_directories(nodehammer_tests SYSTEM PRIVATE ${Geant4_INCLUDE_DIRS})
endif()

set(_nh_backend_tests "")
if(NODEHAMMER_WITH_TGEO)
    list(APPEND _nh_backend_tests import/test_tgeo_importer.cpp)
    list(APPEND _nh_backend_tests tessellation/test_tgeo_tessellation.cpp)
endif()

if(NODEHAMMER_WITH_DD4HEP)
    list(APPEND _nh_backend_tests import/test_shared_dd4hep.cpp)
    list(APPEND _nh_backend_tests import/test_dd4hep_importer.cpp)
    target_compile_definitions(nodehammer_tests PRIVATE NH_WITH_DD4HEP=1)
endif()

if(_nh_backend_tests)
    nh_backend_objects(nodehammer_backend_test_objs ${_nh_backend_tests})
    target_compile_definitions(nodehammer_backend_test_objs PRIVATE NH_STATIC NH_WITH_TGEO=1
        NODEHAMMER_FIXTURES_DIR="${CMAKE_SOURCE_DIR}/fixtures"
        NODEHAMMER_TESS_OBJ_DIR="${CMAKE_BINARY_DIR}/tessellation_obj")
    target_link_libraries(nodehammer_backend_test_objs PRIVATE Catch2::Catch2 manifold::manifold)
    target_sources(nodehammer_tests PRIVATE $<TARGET_OBJECTS:nodehammer_backend_test_objs>)
endif()

nh_set_compiler_options(nodehammer_tests)
nh_apply_emscripten_exe_options(nodehammer_tests)

# Tiny benchmark harness — `nodehammer_bench <cfg> <in> <out>`. Lives next to
# the test binary because it shares the same dependency surface and the same
# build/install expectations (NODERAWFS under emscripten so Node can read
# fixtures from the host filesystem). Driven by ci/bench.sh.
#
# It links nodehammer_lib, which now *contains* the CLI and therefore CLI11 —
# and still pulls in neither, because a static archive is linked per object and
# this binary names no registrar. That used to be guaranteed by the source list;
# it is now guaranteed by the linker, which is weaker only in the sense that it
# is invisible. Hence this note rather than the previous "no CLI11", which read
# as a property of the dependency and was one.
add_executable(nodehammer_bench bench_main.cpp)
target_link_libraries(nodehammer_bench PRIVATE nodehammer_lib)
nh_set_compiler_options(nodehammer_bench)
nh_apply_emscripten_exe_options(nodehammer_bench)

if(NOT EMSCRIPTEN)
    # Local-only benchmark: build explicitly; excluded from default builds and CTest.
    add_executable(nodehammer_cms_bench EXCLUDE_FROM_ALL cms_bench.cpp)
    target_link_libraries(nodehammer_cms_bench PRIVATE nodehammer_lib manifold::manifold)
    nh_set_compiler_options(nodehammer_cms_bench)

    add_executable(nodehammer_selection_bench EXCLUDE_FROM_ALL selection_bench.cpp)
    target_link_libraries(nodehammer_selection_bench PRIVATE nodehammer_lib)
    nh_set_compiler_options(nodehammer_selection_bench)
endif()

if(UNIX AND NOT EMSCRIPTEN)
    add_executable(nodehammer_tessellation_bench EXCLUDE_FROM_ALL tessellation_bench.cpp)
    target_link_libraries(nodehammer_tessellation_bench PRIVATE nodehammer_lib)
    nh_set_compiler_options(nodehammer_tessellation_bench)
endif()

include(CTest)
# catch_discover_tests runs the test binary to enumerate cases. Under
# cross-compile the binary is a .js file that needs `node` as emulator, and
# Catch2's discovery script doesn't thread CMAKE_CROSSCOMPILING_EMULATOR
# through every path — it tries to execve the .js and gets EACCES. Register a
# single ctest entry invoking node directly. Catch2's own runner still prints
# per-case results on stdout.
if(CMAKE_CROSSCOMPILING)
    find_program(NODEHAMMER_NODE_EXECUTABLE node REQUIRED)
    add_test(
        NAME nodehammer_tests
        COMMAND "${NODEHAMMER_NODE_EXECUTABLE}" "$<TARGET_FILE:nodehammer_tests>"
    )
    add_test(
        NAME nodehammer_bench_smoke
        COMMAND "${NODEHAMMER_NODE_EXECUTABLE}" "$<TARGET_FILE:nodehammer_bench>"
                "${CMAKE_SOURCE_DIR}/fixtures/configs/odd.toml"
                "${CMAKE_SOURCE_DIR}/odd.nhb.zst"
                "${CMAKE_CURRENT_BINARY_DIR}/bench_smoke.glb"
    )
else()
    include(Catch)
    catch_discover_tests(nodehammer_tests)
    add_test(
        NAME nodehammer_bench_smoke
        COMMAND nodehammer_bench
                "${CMAKE_SOURCE_DIR}/fixtures/configs/odd.toml"
                "${CMAKE_SOURCE_DIR}/odd.nhb.zst"
                "${CMAKE_CURRENT_BINARY_DIR}/bench_smoke.glb"
    )
endif()

# ── Lua under a browser's filesystem ─────────────────────────────────────────
#
# nodehammer_tests links -sNODERAWFS (nh_apply_emscripten_exe_options), which
# gives the wasm module the host's real filesystem so fixture paths resolve. No
# browser has that, so the Lua cases passing there establish less than they
# appear to: `include()` reads files, and reading files is exactly the part that
# differs between node and a tab.
#
# This target is the same library linked without NODERAWFS — MEMFS only, which
# is what a browser has — with a main() that stages its own inputs. Separate
# executable rather than a case in the suite because it is a *link*
# configuration, and one binary cannot have two.
if(EMSCRIPTEN)
    if(NODEHAMMER_WITH_VIEWER)
        add_test(NAME nodehammer_web_shell
            COMMAND "${NODEHAMMER_NODE_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/viewer/test_web_shell.js")
        add_test(NAME nodehammer_compute_worker
            COMMAND "${NODEHAMMER_NODE_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/viewer/test_compute_worker.js")
    endif()
    add_executable(nodehammer_wasm_lua_smoke wasm_lua_smoke.cpp)
    target_link_libraries(nodehammer_wasm_lua_smoke PRIVATE nodehammer_lib)
    # Deliberately not nh_apply_emscripten_exe_options: that is the helper that
    # adds NODERAWFS, and its absence is the entire point of this target.
    target_link_options(nodehammer_wasm_lua_smoke PRIVATE
        "-sEXIT_RUNTIME=1"
        "-sALLOW_MEMORY_GROWTH=1"
    )
    nh_set_compiler_options(nodehammer_wasm_lua_smoke)
    add_test(
        NAME nodehammer_wasm_lua_smoke
        COMMAND "${NODEHAMMER_NODE_EXECUTABLE}" "$<TARGET_FILE:nodehammer_wasm_lua_smoke>"
    )
endif()

# ── The public-API suite ──────────────────────────────────────────────────────
#
# The same code as everything above, linked the other way: against
# nodehammer_shared rather than the archive. That single difference is the
# target's whole reason to exist.
#
# nodehammer_lib carries NH_STATIC as PUBLIC — which collapses NH_API to nothing
# — and nodehammer_shared carries NH_EXPORTS as PRIVATE, so a target linking the
# shared library inherits *neither*. It therefore sees the same NH_API spelling
# an installed consumer does (dllimport on Windows, default visibility
# elsewhere) and resolves against the same export table. A member that is
# missing its NH_API links fine everywhere else in this tree and fails here.
#
# ci/shared_consumer answers the neighbouring question — can somebody outside
# the build tree use an *installed* nodehammer, with no dependency hints and no
# source access — and it stays the authority on that. What it cannot be is a
# test suite: it is one `main()` with an exit code, so a broken entry point
# hides every entry point after it, and adding a case means adding another `if`
# and another error message. This is where the assertions go.
#
# Gated because there is nothing to link against otherwise. NODEHAMMER_BUILD_SHARED
# is a hard CMake error under Emscripten, so this is native-only by construction
# and ci/build.sh turns it on for every native leg.
if(NODEHAMMER_BUILD_SHARED)
    add_executable(nodehammer_public_tests
        public/test_public_build.cpp
        public/test_public_cli.cpp
        public/test_public_config.cpp
        public/test_public_diagnostics.cpp
        public/test_public_render_scene.cpp
        public/test_public_semantic_scene.cpp
    )

    set_target_properties(nodehammer_public_tests PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

    # No nodehammer_lib, no fixtures directory, no TinyGLTF: this suite reaches
    # the library only through <nodehammer/*.hpp>, and it builds every input it
    # needs through the API itself. The include path still *reaches* src/ —
    # nodehammer_shared propagates it in-tree via nh_core_common — but an
    # internal header would not link, because internals are hidden in the shared
    # object. The rule is enforced by the linker rather than by review.
    target_link_libraries(nodehammer_public_tests PRIVATE
        nodehammer_shared
        Catch2::Catch2WithMain
    )

    # The one entry point in the public surface whose *export* is conditional:
    # `SemanticScene::read(TGeoManager &)` is declared in every build and defined
    # only where ROOT is present. Reaching it needs ROOT here too — a consumer
    # holding a TGeoManager necessarily has it, so linking it is what the real
    # call site looks like rather than a concession to the test.
    #
    # ROOT::Geom is already found at the top level under the same option, and
    # nodehammer_shared carries it PRIVATE, so this is the declaration that makes
    # the ROOT headers reachable from tests/public/ rather than a second lookup.
    if(NODEHAMMER_WITH_TGEO)
        target_sources(nodehammer_public_tests PRIVATE public/test_public_tgeo.cpp)
        target_link_libraries(nodehammer_public_tests PRIVATE ROOT::Geom)
    endif()

    # Exercise both compact-file ingestion and caller-owned DD4hep geometry.
    if(NODEHAMMER_WITH_DD4HEP)
        target_sources(nodehammer_public_tests PRIVATE public/test_public_dd4hep.cpp)
        target_link_libraries(nodehammer_public_tests PRIVATE DD4hep::DDCore)
        target_compile_definitions(nodehammer_public_tests PRIVATE
            NODEHAMMER_FIXTURES_DIR="${CMAKE_SOURCE_DIR}/fixtures"
        )
    endif()

    nh_set_compiler_options(nodehammer_public_tests)

    include(Catch)
    # DL_PATHS puts the shared library on the loader's path for both the
    # discovery run and the tests themselves. Only Windows needs it — the DLL
    # sits in the runtime output directory with no rpath to record where it went
    # — but stating it unconditionally costs nothing and keeps the reason in one
    # place instead of behind an if(WIN32).
    catch_discover_tests(nodehammer_public_tests
        DL_PATHS $<TARGET_FILE_DIR:nodehammer_shared>
    )
endif()

# Link the test factory into the real native CLI; no external k4geo is needed.
if(NODEHAMMER_WITH_DD4HEP AND NOT EMSCRIPTEN)
    nh_backend_objects(nodehammer_dd4hep_plugin_objs cli/dd4hep_global_plugin.cpp)
    # DD4hep's plugin registry compares RTTI across the executable/DSO boundary.
    # Preserve the plugin's default visibility, unlike internal importer objects.
    set_target_properties(nodehammer_dd4hep_plugin_objs PROPERTIES
        CXX_VISIBILITY_PRESET default VISIBILITY_INLINES_HIDDEN OFF)
    add_executable(nodehammer_dd4hep_probe
        ${PROJECT_SOURCE_DIR}/src/cli/main.cpp
        $<TARGET_OBJECTS:nodehammer_dd4hep_native_objs>
        $<TARGET_OBJECTS:nodehammer_dd4hep_plugin_objs>)
    target_link_libraries(nodehammer_dd4hep_probe PRIVATE nodehammer_lib DD4hep::DDCore)
    if(NODEHAMMER_WITH_GEOMODEL)
        # The probe uses the real main(), including all enabled native adapters.
        target_sources(nodehammer_dd4hep_probe PRIVATE
            $<TARGET_OBJECTS:nodehammer_geomodel_native_objs>)
    endif()
    target_compile_options(nodehammer_dd4hep_probe PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/UNH_WITH_VIEWER>
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-UNH_WITH_VIEWER>)
    nh_set_compiler_options(nodehammer_dd4hep_probe)
    nh_backend_objects(nodehammer_dd4hep_host_objs cli/dd4hep_native_host.cpp)
    target_compile_definitions(nodehammer_dd4hep_host_objs PRIVATE NH_STATIC)
    add_executable(nodehammer_dd4hep_native_host
        $<TARGET_OBJECTS:nodehammer_dd4hep_host_objs>
        $<TARGET_OBJECTS:nodehammer_dd4hep_native_objs>)
    target_link_libraries(nodehammer_dd4hep_native_host PRIVATE nodehammer_lib DD4hep::DDCore)
    nh_set_compiler_options(nodehammer_dd4hep_native_host)
    add_test(NAME dd4hep_native_import COMMAND ${CMAKE_COMMAND}
        -DNODEHAMMER=$<TARGET_FILE:nodehammer>
        -DPROBE=$<TARGET_FILE:nodehammer_dd4hep_probe>
        -DHOST=$<TARGET_FILE:nodehammer_dd4hep_native_host>
        -DFIXTURES=${PROJECT_SOURCE_DIR}/fixtures/dd4hep
        -DWORKDIR=${CMAKE_CURRENT_BINARY_DIR}/dd4hep_native
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cli/dd4hep_native.cmake)
endif()

if(NOT EMSCRIPTEN)
    add_test(NAME shared_geometry_legacy_upgrade
        COMMAND ${CMAKE_COMMAND}
            -DCLI=$<TARGET_FILE:nodehammer>
            -DINPUT=${PROJECT_SOURCE_DIR}/fixtures/nhb/legacy-nhs8-mdi.nhb.zst
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/shared-upgrade-check
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/test_shared_upgrade.cmake)
endif()
