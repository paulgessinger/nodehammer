# Common dependencies for geometry and event ingestion. Experiment backends are resolved
# separately; GeoModel has an explicit opt-in source build in GeoModel.cmake.
include_guard(GLOBAL)
include(FetchContent)

# Set warning flags only on dependencies built in this directory's subtree.
# A FetchContent parent may provide these targets with its own compiler policy.
function(nh_quiet_dependency target)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(${target} PRIVATE -w)
    elseif(MSVC)
        # FlatBuffers adds /W4 through an interface target after private
        # options. Disable inherited /WX without conflicting warning levels.
        target_compile_options(${target} PRIVATE /WX-)
    endif()
endfunction()

function(nh_connector_dependencies)
    include(GNUInstallDirs)
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    if(NODEHAMMER_CONNECTOR_ONLY)
        set(GLM_BUILD_LIBRARY OFF)
        set(GLM_BUILD_INSTALL OFF)
        set(FLATBUFFERS_INSTALL OFF)
        set(FLATBUFFERS_BUILD_FLATLIB OFF)
    endif()
    if(NOT EMSCRIPTEN)
        set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    endif()
    if(NOT TARGET nlohmann_json::nlohmann_json)
        FetchContent_Declare(nlohmann_json
            SYSTEM
            GIT_REPOSITORY https://github.com/nlohmann/json.git
            GIT_TAG        v3.12.0
            FIND_PACKAGE_ARGS 3.12.0
        )
        set(JSON_Install OFF)
        FetchContent_MakeAvailable(nlohmann_json)
        if(nlohmann_json_SOURCE_DIR)
            install(FILES "${nlohmann_json_SOURCE_DIR}/LICENSE.MIT"
                DESTINATION ${CMAKE_INSTALL_DATADIR}/nodehammer/licenses/nlohmann_json
                COMPONENT Runtime)
        endif()
    endif()

    if(NOT TARGET pugixml::pugixml)
        set(PUGIXML_INSTALL OFF)
        set(PUGIXML_NO_XPATH ON)
        set(BUILD_SHARED_LIBS OFF)
        FetchContent_Declare(pugixml
            SYSTEM
            GIT_REPOSITORY https://github.com/zeux/pugixml.git
            GIT_TAG v1.16
            FIND_PACKAGE_ARGS 1.16 CONFIG)
        FetchContent_MakeAvailable(pugixml)
        if(TARGET pugixml-static)
            set_target_properties(pugixml-static PROPERTIES CXX_SCAN_FOR_MODULES OFF
                CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
            install(FILES "${pugixml_SOURCE_DIR}/LICENSE.md"
                DESTINATION ${CMAKE_INSTALL_DATADIR}/nodehammer/licenses/pugixml
                COMPONENT Runtime)
        endif()
    endif()

    # ── zstd ──────────────────────────────────────────────────────────────────────
    FetchContent_Declare(zstd
        SYSTEM
        GIT_REPOSITORY https://github.com/facebook/zstd.git
        GIT_TAG        v1.6.0
        SOURCE_SUBDIR  build/cmake
        FIND_PACKAGE_ARGS 1.6.0
    )
    set(ZSTD_BUILD_SHARED OFF)
    set(ZSTD_BUILD_CONTRIB OFF)
    set(ZSTD_BUILD_STATIC ON)
    set(ZSTD_BUILD_PROGRAMS OFF)
    set(ZSTD_BUILD_TESTS OFF)
    if(NOT TARGET zstd::libzstd_static AND NOT TARGET libzstd_static)
        FetchContent_MakeAvailable(zstd)
        if(zstd_SOURCE_DIR)
            nh_quiet_dependency(libzstd_static)
            # zstd has no install-off option. Keep its subdirectory out of our
            # install; the required static target still builds through linking.
            set_property(DIRECTORY "${zstd_SOURCE_DIR}/build/cmake"
                PROPERTY EXCLUDE_FROM_ALL TRUE)
            install(FILES "${zstd_SOURCE_DIR}/LICENSE"
                DESTINATION ${CMAKE_INSTALL_DATADIR}/nodehammer/licenses/zstd
                COMPONENT Runtime)
        endif()
    endif()

    # FetchContent creates libzstd_static; normalize to the namespaced target
    # that find_package provides.
    if(TARGET libzstd_static AND NOT TARGET zstd::libzstd_static)
        add_library(zstd::libzstd_static ALIAS libzstd_static)
    endif()

    # ── GLM ───────────────────────────────────────────────────────────────────────
    FetchContent_Declare(glm
        SYSTEM
        GIT_REPOSITORY https://github.com/g-truc/glm.git
        GIT_TAG        1.0.3
        FIND_PACKAGE_ARGS 1.0.3
    )
    # GLM 1.x uses the global BUILD_SHARED_LIBS to decide shared vs static.
    # Keep the setting local to this dependency helper.
    set(BUILD_SHARED_LIBS OFF)
    if(NOT TARGET glm::glm)
        FetchContent_MakeAvailable(glm)
    endif()

    # ── ankerl::unordered_dense ───────────────────────────────────────────────────
    # Open-addressed hash map — drop-in faster replacement for std::unordered_map
    # on the hot scene lookups (scene.nodes etc.). Header-only.
    FetchContent_Declare(unordered_dense
        SYSTEM
        GIT_REPOSITORY https://github.com/martinus/unordered_dense.git
        GIT_TAG        v5.5.0
        FIND_PACKAGE_ARGS 5.5.0
    )
    if(NOT TARGET unordered_dense::unordered_dense)
        FetchContent_MakeAvailable(unordered_dense)
    endif()

    # ── FlatBuffers ──────────────────────────────────────────────────────────────
    # A parent may import a host tool before we resolve the target runtime.
    # A compiler exported by the target package itself may not run on the host.
    if(TARGET flatbuffers::flatc)
        get_target_property(parent_flatc_imported flatbuffers::flatc IMPORTED)
        set(NH_PARENT_FLATC_IMPORTED "${parent_flatc_imported}" PARENT_SCOPE)
    endif()
    FetchContent_Declare(flatbuffers
        SYSTEM
        GIT_REPOSITORY https://github.com/google/flatbuffers.git
        GIT_TAG        v25.12.19
        FIND_PACKAGE_ARGS 25.12.19
    )
    set(FLATBUFFERS_BUILD_TESTS OFF)
    # Build the host compiler only when a native parent hasn't provided one.
    if(CMAKE_CROSSCOMPILING OR TARGET flatc OR TARGET flatbuffers::flatc)
        set(FLATBUFFERS_BUILD_FLATC OFF)
    else()
        set(FLATBUFFERS_BUILD_FLATC ON)
    endif()
    set(FLATBUFFERS_BUILD_FLATHASH OFF)
    if(NOT TARGET flatbuffers::flatbuffers AND NOT TARGET flatbuffers AND NOT TARGET FlatBuffers)
        FetchContent_MakeAvailable(flatbuffers)
        if(flatbuffers_SOURCE_DIR)
            if(TARGET flatbuffers)
                nh_quiet_dependency(flatbuffers)
            endif()
            if(FLATBUFFERS_BUILD_FLATC AND TARGET flatc)
                nh_quiet_dependency(flatc)
            endif()
        endif()
    endif()

    # Keep the installed package version available for the host flatc check.
    set(NH_FLATBUFFERS_VERSION "${flatbuffers_VERSION}" PARENT_SCOPE)

    # Canonical target is flatbuffers::flatbuffers (provided by Conan).
    # FetchContent creates flatbuffers or the header-only FlatBuffers target.
    if(NOT TARGET flatbuffers::flatbuffers)
        if(TARGET flatbuffers)
            add_library(flatbuffers::flatbuffers ALIAS flatbuffers)
        elseif(TARGET FlatBuffers)
            add_library(flatbuffers::flatbuffers ALIAS FlatBuffers)
        endif()
    endif()
endfunction()
nh_connector_dependencies()
