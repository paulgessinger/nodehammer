cmake_minimum_required(VERSION 3.25)
project(connector_consumer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(CONSUMER_WITH_TGEO "Use the experiment's ROOT installation" OFF)
option(CONSUMER_WITH_DD4HEP "Use the experiment's DD4hep installation" OFF)
option(CONSUMER_WITH_GEOMODEL "Use the experiment's GeoModel installation" OFF)
option(CONSUMER_FETCH "Build the connector from source with FetchContent" OFF)
if(CONSUMER_WITH_GEOMODEL)
    # Live geometry must work in an experiment with only GeoModelCore installed.
    set(CMAKE_DISABLE_FIND_PACKAGE_GeoModelIO ON)
    if(NOT (CONSUMER_FETCH AND NODEHAMMER_FETCH_GEOMODEL))
        find_package(GeoModelCore 6.29.0 CONFIG REQUIRED)
    endif()
endif()
if(CONSUMER_WITH_DD4HEP)
    set(CONSUMER_WITH_TGEO ON)
    find_package(DD4hep REQUIRED)
endif()
if(CONSUMER_WITH_TGEO)
    find_package(ROOT REQUIRED COMPONENTS Geom)
endif()

if(CONSUMER_FETCH)
    # The parent resolves experiment backends before bringing in the SDK.
    include(FetchContent)
    # The connector builds its private dependencies statically. The parent
    # must still be able to build its own libraries shared by default.
    set(BUILD_SHARED_LIBS ON)
    # Simulate a Python package embedding nodehammer via scikit-build-core.
    set(SKBUILD_PROJECT_VERSION "98.76.54")
    set(NODEHAMMER_CONNECTOR_ONLY ON)
    set(NODEHAMMER_BUILD_TESTS OFF)
    set(NODEHAMMER_WITH_TGEO ${CONSUMER_WITH_TGEO})
    set(NODEHAMMER_WITH_DD4HEP ${CONSUMER_WITH_DD4HEP})
    set(NODEHAMMER_WITH_GEOMODEL ${CONSUMER_WITH_GEOMODEL})
    if(NOT FETCHCONTENT_SOURCE_DIR_NODEHAMMER AND NOT (CONNECTOR_REPOSITORY AND CONNECTOR_REVISION))
        message(FATAL_ERROR "Supply a source override or a pinned nodehammer repository and revision")
    endif()
    FetchContent_Declare(nodehammer
        GIT_REPOSITORY "${CONNECTOR_REPOSITORY}"
        GIT_TAG "${CONNECTOR_REVISION}")
    FetchContent_MakeAvailable(nodehammer)
    if(NOT BUILD_SHARED_LIBS)
        message(FATAL_ERROR "Embedding nodehammer changed the parent's BUILD_SHARED_LIBS")
    endif()
    get_target_property(connector_version nodehammer::connector VERSION)
    if(connector_version STREQUAL SKBUILD_PROJECT_VERSION)
        message(FATAL_ERROR "The connector inherited its parent's package version")
    endif()
else()
    find_package(nodehammer CONFIG REQUIRED COMPONENTS Connector)
endif()

# DD4hep may itself expose nlohmann_json (through EDM4HEP/podio). Check
# nodehammer's downstream processing targets, not the backend's dependencies.
foreach(forbidden nodehammer nodehammer_lib nodehammer_shared manifold manifold::manifold
        CLI11::CLI11 lua::lua nodehammer_python)
    if(TARGET ${forbidden})
        message(FATAL_ERROR "Connector configured a downstream target: ${forbidden}")
    endif()
endforeach()
if(NOT CMAKE_CXX_STANDARD EQUAL 20 OR CMAKE_CXX_EXTENSIONS OR NOT CMAKE_CXX_STANDARD_REQUIRED)
    message(FATAL_ERROR "Embedding nodehammer changed the parent's language settings")
endif()
get_target_property(leaked nodehammer::connector INTERFACE_LINK_LIBRARIES)
if(leaked)
    message(FATAL_ERROR "Connector exposed implementation dependencies: ${leaked}")
endif()

add_executable(consumer main.cpp)
add_library(consumer_plugin MODULE plugin.cpp)
# Verify the current SDK even when CI's ccache skips system-header changes.
# Imported targets otherwise make the installed headers system includes, so
# a cached consumer can retain an older VERSION after the SDK is rebuilt.
set_target_properties(consumer consumer_plugin PROPERTIES NO_SYSTEM_FROM_IMPORTED ON)
target_link_libraries(consumer PRIVATE nodehammer::connector)
target_link_libraries(consumer_plugin PRIVATE nodehammer::connector)
if(CONSUMER_FETCH)
    target_compile_definitions(consumer PRIVATE CONSUMER_MINIMAL_HEADERS)
endif()
if(CONSUMER_WITH_TGEO)
    target_compile_definitions(consumer PRIVATE CONSUMER_WITH_TGEO)
    target_link_libraries(consumer PRIVATE ROOT::Geom)
endif()
if(CONSUMER_WITH_GEOMODEL)
    target_sources(consumer PRIVATE geomodel.cpp)
    target_compile_definitions(consumer PRIVATE CONSUMER_WITH_GEOMODEL)
    target_link_libraries(consumer PRIVATE GeoModelCore::GeoModelKernel)
endif()
enable_testing()
add_test(NAME external_connector COMMAND consumer)

# Only the plugin links the SDK. This catches failures that appear when the
# experiment loads a component into an already running process.
add_executable(plugin_host host.cpp)
target_link_libraries(plugin_host PRIVATE ${CMAKE_DL_LIBS})
add_dependencies(plugin_host consumer_plugin)
add_test(NAME load_connector_plugin COMMAND plugin_host
    "$<TARGET_FILE:consumer_plugin>" "${CMAKE_CURRENT_SOURCE_DIR}/../../odd.nhb.zst")
if(WIN32)
    set_tests_properties(external_connector load_connector_plugin PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:nodehammer::connector>")
endif()
