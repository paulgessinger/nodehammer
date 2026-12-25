cmake_minimum_required(VERSION 3.25)
project(nodehammer_geant4_example LANGUAGES CXX)

find_package(Geant4 11 CONFIG REQUIRED COMPONENTS gdml)
set(NODEHAMMER_BUILD_DIR "" CACHE PATH "Optional native nodehammer build tree")
set(NODEHAMMER_GEANT4_CLI "" CACHE FILEPATH "Optional nodehammer executable with GDML import")
if(NODEHAMMER_BUILD_DIR)
    # A default native build has the connector in the build tree but no
    # installed SDK. Reuse its CMakeDeps packages for the example HTTP client.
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

add_executable(nodehammer_geant4 producer.cpp)
target_compile_features(nodehammer_geant4 PRIVATE cxx_std_20)
target_link_libraries(nodehammer_geant4 PRIVATE
    nodehammer::connector nodehammer_event_http nlohmann_json::nlohmann_json
    Geant4::G4run Geant4::G4physicslists Geant4::G4gdml)
target_compile_definitions(nodehammer_geant4 PRIVATE
    TRACKER_DIR="${CMAKE_CURRENT_BINARY_DIR}")
configure_file(tracker.gdml tracker.gdml COPYONLY)
configure_file(tracker.toml tracker.toml COPYONLY)
if(NODEHAMMER_GEANT4_CLI)
    target_compile_definitions(nodehammer_geant4 PRIVATE TRACKER_WITH_NHB=1)
    # Use one GDML for transport and display. Only the CLI needs a GDML
    # importer. The application adds its readout map with the portable SDK.
    add_custom_command(OUTPUT tracker.nhb
        COMMAND "${NODEHAMMER_GEANT4_CLI}" convert -i tracker.gdml -o bare.nhb
        COMMAND nodehammer_geant4 --prepare
        DEPENDS nodehammer_geant4 "${NODEHAMMER_GEANT4_CLI}"
                "${CMAKE_CURRENT_BINARY_DIR}/tracker.gdml"
        BYPRODUCTS bare.nhb
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
    add_custom_target(tracker ALL DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/tracker.nhb")
endif()

enable_testing()
add_test(NAME geant4_record_and_replay COMMAND nodehammer_geant4
    "${CMAKE_CURRENT_BINARY_DIR}/smoke.nhe")
set_tests_properties(geant4_record_and_replay PROPERTIES TIMEOUT 60)
