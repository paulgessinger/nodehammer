cmake_minimum_required(VERSION 3.25)
project(nodehammer_live_probe LANGUAGES CXX)

set(NODEHAMMER_BUILD_DIR "" CACHE PATH "Optional native nodehammer build tree")
if(NODEHAMMER_BUILD_DIR)
    list(PREPEND CMAKE_PREFIX_PATH "${NODEHAMMER_BUILD_DIR}/generators")
    find_library(CONNECTOR_LIBRARY nodehammer_connector
        PATHS "${NODEHAMMER_BUILD_DIR}" NO_DEFAULT_PATH REQUIRED)
    add_library(nodehammer::connector UNKNOWN IMPORTED)
    set_target_properties(nodehammer::connector PROPERTIES
        IMPORTED_LOCATION "${CONNECTOR_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${NODEHAMMER_BUILD_DIR}/include")
else()
    find_package(nodehammer CONFIG REQUIRED COMPONENTS Connector)
endif()

find_package(httplib CONFIG REQUIRED)
include(../../../cmake/EventHttp.cmake)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(Threads REQUIRED)

add_executable(nodehammer_live_probe producer.cpp)
set_target_properties(nodehammer_live_probe PROPERTIES
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_link_libraries(nodehammer_live_probe PRIVATE
    nodehammer::connector nodehammer_event_http nlohmann_json::nlohmann_json Threads::Threads)
