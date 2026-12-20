include_guard(GLOBAL)
include(FetchContent)

function(nh_geomodel_dependency)
    # Keep the minimum supported version in sync with the source pin below.
    set(geomodel_release 6.29.0)
    # Reuse the embedding application's targets, even when fetching is enabled.
    # Never introduce a second GeoModel into an experiment process.
    if(TARGET GeoModelCore::GeoModelKernel AND
            (NODEHAMMER_CONNECTOR_ONLY OR TARGET GeoModelIO::GeoModelRead))
        return()
    endif()
    if(NOT NODEHAMMER_FETCH_GEOMODEL)
        if(NOT TARGET GeoModelCore::GeoModelKernel)
            find_package(GeoModelCore ${geomodel_release} CONFIG REQUIRED)
        endif()
        if(NOT NODEHAMMER_CONNECTOR_ONLY)
            find_package(GeoModelIO ${geomodel_release} CONFIG REQUIRED)
        endif()
        return()
    endif()
    if(TARGET GeoModelCore::GeoModelKernel OR TARGET GeoModelIO::GeoModelRead)
        message(FATAL_ERROR "Cannot fetch a second GeoModel. Provide all required GeoModel targets from the same installation.")
    endif()

    # Scope upstream options to this dependency, without changing the parent's
    # build/test settings. The pinned release builds Core and IO by default.
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    foreach(feature ALL TOOLS EXAMPLES EXAMPLES_W_GEANT4 VISUALIZATION
            GEOMODELG4 FULLSIMLIGHT FULLSIMLIGHT_PROFILING FSL ATLASEXTENSIONS TESTING)
        set(GEOMODEL_BUILD_${feature} OFF)
    endforeach()
    foreach(dependency EIGEN3 XERCESC JSON)
        set(GEOMODEL_USE_BUILTIN_${dependency} OFF)
    endforeach()
    set(BUILD_TESTING OFF)
    # Keep the separate GeoModel install predictable on lib/lib64 platforms.
    set(CMAKE_INSTALL_LIBDIR lib)
    set(geomodel_subdir ".")
    if(NODEHAMMER_CONNECTOR_ONLY)
        # The top-level project always configures IO. Supply the two inputs
        # normally set by that project and build the Core subproject directly.
        set(geomodel_subdir GeoModelCore)
        set(GeoModel_VERSION ${geomodel_release})
        if(NOT TARGET Eigen3::Eigen)
            find_package(Eigen3 3.4.0 CONFIG REQUIRED)
        endif()
    endif()
    FetchContent_Declare(geomodel
        SYSTEM
        SOURCE_SUBDIR "${geomodel_subdir}"
        GIT_REPOSITORY https://gitlab.cern.ch/GeoModelDev/GeoModel.git
        GIT_TAG 961bfb7d3af556d875d1b416796fb07266b2bb9d
        GIT_SUBMODULES ""
        # Large LFS detector examples are not needed for Core/IO.
        GIT_CONFIG filter.lfs.smudge= filter.lfs.process= filter.lfs.required=false
    )
    # GeoModel 6.29 Core/IO uses no C++ modules. Scanning adds GCC module
    # flags that prevent ccache from reusing these objects between builds.
    set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
    FetchContent_MakeAvailable(geomodel)
    # CMake 3.25-compatible equivalent of FetchContent's EXCLUDE_FROM_ALL.
    # GeoModel remains a separately installed runtime dependency, as on the
    # find_package path; its headers and exports do not enter the nodehammer SDK.
    set_property(DIRECTORY "${geomodel_BINARY_DIR}" PROPERTY EXCLUDE_FROM_ALL TRUE)
endfunction()
