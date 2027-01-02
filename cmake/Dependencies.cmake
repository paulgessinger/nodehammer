include(FetchContent)
include(${CMAKE_CURRENT_LIST_DIR}/ConnectorDependencies.cmake)

# ── Catch2 v3 ─────────────────────────────────────────────────────────────────
FetchContent_Declare(Catch2
    SYSTEM
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG        v3.16.1
    FIND_PACKAGE_ARGS 3.16.1
)
FetchContent_MakeAvailable(Catch2)

# ── CLI11 ─────────────────────────────────────────────────────────────────────
# 2.7.2 is a floor, not a preference. Up to and including 2.6.2 CLI11's character
# tables were namespace-scope references bound to temporaries, which Emscripten
# cannot run an atexit chain over -- see issue #76.
FetchContent_Declare(CLI11
    SYSTEM
    GIT_REPOSITORY https://github.com/CLIUtils/CLI11.git
    GIT_TAG        v2.7.2
    FIND_PACKAGE_ARGS 2.7.2
)
FetchContent_MakeAvailable(CLI11)

# Upstream httplib checks the requested minor version and Manifold checks
# the major. A single version range cannot cross those boundaries. Prefer
# the existing packages, then let FetchContent try the newer line before
# falling back to the pinned sources. Respect explicit source overrides.
function(nh_find_existing_package name version)
    string(TOUPPER "${name}" upper_name)
    if(NOT TARGET ${name}::${name}
       AND NOT FETCHCONTENT_TRY_FIND_PACKAGE_MODE STREQUAL "NEVER"
       AND NOT FETCHCONTENT_SOURCE_DIR_${upper_name})
        # A rejected version clears <name>_DIR. Keep an explicit directory
        # for the second probe, even if an older system install also exists.
        set(package_dir "${${name}_DIR}")
        if(package_dir)
            find_package(${name} ${version} CONFIG QUIET NO_DEFAULT_PATH)
            if(NOT ${name}_FOUND)
                set(${name}_DIR "${package_dir}" CACHE PATH "Directory containing the ${name} config" FORCE)
            endif()
        else()
            find_package(${name} ${version} CONFIG QUIET)
        endif()
    endif()
endfunction()

# ── cpp-httplib ───────────────────────────────────────────────────────────────
# The static server behind `viewer serve`. Native only: the wasm build has no
# sockets, and the module it would serve is the thing being served.
#
# Chosen over the ~370 hand-rolled lines it replaces because it is *less* code
# for today's behaviour, not only because of what comes next. What comes next
# does matter though: `HttpProjectFs` needs request bodies and routing, and an
# experiment framework pushing events needs a parser that has been attacked. The
# `set_mount_point` + `set_default_headers` + `bind_to_any_port` trio covers the
# static case in a few lines, and WebSocket (since 0.33.0) plus chunked content
# providers cover the rest without a second dependency.
if(NOT EMSCRIPTEN)
    nh_find_existing_package(httplib 0.65.0)
    FetchContent_Declare(httplib
        SYSTEM
        GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git
        GIT_TAG        v0.65.0
        FIND_PACKAGE_ARGS 0.73.0 CONFIG
    )
    if(NOT TARGET httplib::httplib)
        FetchContent_MakeAvailable(httplib)
    endif()
endif()

# ── toml++ ────────────────────────────────────────────────────────────────────
FetchContent_Declare(tomlplusplus
    SYSTEM
    GIT_REPOSITORY https://github.com/marzer/tomlplusplus.git
    GIT_TAG        v3.4.0
    FIND_PACKAGE_ARGS 3.4.0
)
FetchContent_MakeAvailable(tomlplusplus)

# ── tinygltf ──────────────────────────────────────────────────────────────────
# ConanCenter compiles the C runtime. Upstream installs the source files
# without creating a library target, so build that same runtime when fetched.
FetchContent_Declare(TinyGLTF
    SYSTEM
    GIT_REPOSITORY https://github.com/syoyo/tinygltf.git
    GIT_TAG        v3.1.0
    FIND_PACKAGE_ARGS 3.1.0 CONFIG
)
set(TINYGLTF3_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(TINYGLTF3_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(TinyGLTF)
if(NOT TARGET tinygltf::tinygltf)
    add_library(nh_tinygltf STATIC "${tinygltf_SOURCE_DIR}/tiny_gltf_v3.c")
    target_compile_features(nh_tinygltf PRIVATE c_std_11)
    target_include_directories(nh_tinygltf SYSTEM PUBLIC "${tinygltf_SOURCE_DIR}")
    add_library(tinygltf::tinygltf ALIAS nh_tinygltf)
endif()

# ── Manifold (boolean mesh operations) ─────────────────────────────────────────
nh_find_existing_package(manifold 3.5)
FetchContent_Declare(manifold
        SYSTEM
        GIT_REPOSITORY https://github.com/elalish/manifold.git
        GIT_TAG        v3.5.1
        FIND_PACKAGE_ARGS 4.0 CONFIG
    )
    set(MANIFOLD_TEST OFF CACHE BOOL "" FORCE)
    set(MANIFOLD_PYBIND OFF CACHE BOOL "" FORCE)
    set(MANIFOLD_CBIND OFF CACHE BOOL "" FORCE)
    set(MANIFOLD_JSBIND OFF CACHE BOOL "" FORCE)
    set(MANIFOLD_EXPORT OFF CACHE BOOL "" FORCE)
    # Single-threaded under cross-compile (emscripten has no system TBB/OpenMP).
    # MANIFOLD_PAR is a plain bool — any non-empty value is truthy, so we must
    # set it to OFF explicitly (not "NONE"). Belt-and-suspenders: also disable
    # the builtin TBB fetch so manifold can't pull it in another way.
    # Also use manifold's bundled clipper2 fetch: the CCI manifold recipe
    # applies a target-name rename (clipper2::clipper2 -> Clipper2) that
    # manifold's own CMake depends on, and we can't replicate that via
    # FetchContent. Letting manifold own its clipper2 sidesteps the mismatch.
    if(CMAKE_CROSSCOMPILING OR EMSCRIPTEN)
        set(MANIFOLD_PAR OFF CACHE BOOL "" FORCE)
        set(MANIFOLD_USE_BUILTIN_TBB OFF CACHE BOOL "" FORCE)
        set(MANIFOLD_USE_BUILTIN_CLIPPER2 ON CACHE BOOL "" FORCE)
    endif()
    if(NOT TARGET manifold::manifold)
        FetchContent_MakeAvailable(manifold)
    endif()

    # Global CMAKE_CXX_FLAGS / toolchain warnings apply to subprojects too; keep third-party
    # builds quiet so nodehammer's warning level does not flood Manifold/Clipper2.
    if(TARGET manifold)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            target_compile_options(manifold PRIVATE -w)
        elseif(MSVC)
            target_compile_options(manifold PRIVATE /W0)
        endif()
    endif()
    if(TARGET Clipper2)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            target_compile_options(Clipper2 PRIVATE -w)
        elseif(MSVC)
            target_compile_options(Clipper2 PRIVATE /W0)
        endif()
    endif()

# ── Lua config front-end (lua + sol2) ────────────────────────────────────────
# Powers the `config flatten` CLI command and `Config::read`'s `.lua` branch — an
# unconditional source in nodehammer_lib on every platform, Emscripten included.
# Both come from Conan (lua has no clean upstream CMake — it ships a Makefile —
# so, like imgui/implot below, we resolve via find_package rather than a git
# FetchContent fallback).
# Targets: lua::lua, sol2::sol2 (sol2 links lua transitively).
find_package(lua REQUIRED CONFIG)
find_package(sol2 REQUIRED CONFIG)

# ── Viewer dependencies (sokol_gfx + Dear ImGui) ─────────────────────────────
# Only set up when NODEHAMMER_WITH_VIEWER is ON. sokol is single-header so we
# fetch the repo and let cmake/Sokol.cmake build per-backend STATIC libs from
# the small impl TUs in src/sokol/. No SDL3 — sokol_app owns the window/event
# loop on every platform, including Emscripten.
if(NODEHAMMER_WITH_VIEWER)
    # Dear ImGui. Pinned and packaged by the local recipe under recipes/imgui.
    # No SDL3 backend; input + rendering are wired through util/sokol_imgui.h.
    find_package(imgui REQUIRED CONFIG)

    # ── ImPlot ───────────────────────────────────────────────────────────────
    # Plotting widgets for Dear ImGui (live perf graphs in the Debug panel).
    # Packaged by the local recipe under recipes/implot against the pinned
    # Dear ImGui snapshot above.
    find_package(implot REQUIRED CONFIG)

    # Icon names and the compressed Free Solid font from recipes/fontawesome.
    find_package(fontawesome REQUIRED CONFIG)
    find_package(inter REQUIRED CONFIG)

    # Vendored stb_image_write for screenshot/PNG export.
    # INTERFACE-only target — consumers include <stb_image_write.h>.
    # Exactly one viewer TU (stb_image_write_impl.cpp) defines the implementation.
    if(NOT TARGET nh_stb)
        add_library(nh_stb INTERFACE)
        target_include_directories(nh_stb SYSTEM INTERFACE
            ${CMAKE_SOURCE_DIR}/third_party/stb
        )
    endif()

    # sokol headers + sokol-shdc resolver + nh_add_sokol_lib + nh_compile_shader.
    include(${CMAKE_SOURCE_DIR}/cmake/Sokol.cmake)

    # ── nativefiledialog-extended ───────────────────────────────────────────
    # Native-only file picker (NFD::nfd target). The web build uses an
    # HTML <input type=file> + FileSystemAccess API instead; skip the dep
    # entirely under emscripten so the wasm binary doesn't grow a useless
    # AppKit/GTK/win32 stub. The local recipe defaults Linux to
    # xdg-desktop-portal instead of bundling GTK.
    # NODEHAMMER_VIEWER_NATIVE_DIALOG=OFF skips the dep entirely: the viewer
    # compiles a no-op picker (drag-and-drop and CLI --input still work) so it
    # can build on headless hosts / minimal containers without GTK or DBus.
    if(NOT EMSCRIPTEN AND NODEHAMMER_VIEWER_NATIVE_DIALOG)
        find_package(nfd REQUIRED CONFIG)
    endif()
endif()
