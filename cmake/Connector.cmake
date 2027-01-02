# Common source/target definition for the minimal and full builds. Full
# archives and shared libraries consume these objects, not a second compilation.
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/include/nodehammer/version.hpp.in
    ${CMAKE_CURRENT_BINARY_DIR}/include/nodehammer/version.hpp @ONLY)

# Source and installed consumers see the same public headers. Backend headers
# are selected separately by PublicBackendHeaders.cmake.
set(NH_CONNECTOR_HEADERS
    include/nodehammer/diagnostics.hpp
    include/nodehammer/edm4hep_json.hpp
    include/nodehammer/event_io.hpp
    include/nodehammer/element_identification.hpp
    include/nodehammer/event_builder.hpp
    include/nodehammer/event_scene.hpp
    include/nodehammer/event_record.hpp
    include/nodehammer/event_recording.hpp
    include/nodehammer/phoenix_json.hpp
    include/nodehammer/visibility.hpp
    include/nodehammer/semantic_scene.hpp
    include/nodehammer/nhb.hpp)
foreach(_nh_header IN LISTS NH_CONNECTOR_HEADERS)
    configure_file("${_nh_header}" "${CMAKE_CURRENT_BINARY_DIR}/${_nh_header}" COPYONLY)
endforeach()

# Portable codecs are also compiled for the full library and WebAssembly.
# Keep experiment adapters separate so those dependencies stay opt-in.
set(NH_GEOMETRY_SOURCES
    src/api/semantic_scene.cpp
    src/ir/expanded/scene.cpp
    src/ir/semantic/flatbuffer.cpp
    src/ir/semantic/id_spec.cpp
    src/ir/expanded/adapt.cpp
    src/ir/semantic.cpp
    src/ir/semantic/scene.cpp
    src/ir/expanded/conversion.cpp
    src/ir/legacy/nhs8.cpp
    src/ir/fb/semantic/exporter.cpp
    src/ir/fb/semantic/importer.cpp
)
set(NH_EVENT_SOURCES
    src/event/edm4hep_json.cpp
    src/event/event_io.cpp
    src/event/jivexml.cpp
    src/event/event_builder.cpp
    src/event/event_flatbuffer_reader.cpp
    src/event/event_flatbuffer_writer.cpp
    src/event/event_json.cpp
    src/event/event_record.cpp
    src/event/event_record_validation.cpp
    src/event/event_recording.cpp
    src/event/phoenix_json.cpp)
set(NH_CONNECTOR_SOURCES
    src/version.cpp
    src/api/diagnostics.cpp
    ${NH_EVENT_SOURCES}
    ${NH_GEOMETRY_SOURCES})
set(NH_CONNECTOR_BACKEND_DEPS "")
set(NH_CONNECTOR_DEFINES "")
if(NODEHAMMER_WITH_TGEO)
    if(NOT TARGET ROOT::Geom)
        find_package(ROOT REQUIRED COMPONENTS Geom)
    endif()
    list(APPEND NH_CONNECTOR_SOURCES
        src/ir/tgeo/semantic/shared_importer.cpp
        src/ir/tgeo/semantic/importer.cpp
        src/ir/tgeo/semantic/shape_dispatch.cpp)
    list(APPEND NH_CONNECTOR_BACKEND_DEPS ROOT::Geom)
    list(APPEND NH_CONNECTOR_DEFINES NH_WITH_TGEO=1)
endif()
if(NODEHAMMER_WITH_DD4HEP)
    if(NOT TARGET DD4hep::DDCore)
        find_package(DD4hep REQUIRED)
    endif()
    list(APPEND NH_CONNECTOR_SOURCES src/ir/dd4hep/semantic/importer.cpp
        src/ir/dd4hep/semantic/shared_importer.cpp)
    list(APPEND NH_CONNECTOR_BACKEND_DEPS DD4hep::DDCore)
    list(APPEND NH_CONNECTOR_DEFINES NH_WITH_DD4HEP=1)
endif()

if(NODEHAMMER_WITH_GEOMODEL)
    if(EMSCRIPTEN)
        message(FATAL_ERROR "The GeoModel importer requires native GeoModel libraries")
    endif()
    include(${CMAKE_CURRENT_LIST_DIR}/GeoModel.cmake)
    nh_geomodel_dependency()
    list(APPEND NH_CONNECTOR_SOURCES src/ir/geomodel/semantic/importer.cpp)
    list(APPEND NH_CONNECTOR_BACKEND_DEPS GeoModelCore::GeoModelKernel)
    list(APPEND NH_CONNECTOR_DEFINES NH_WITH_GEOMODEL=1)
endif()

set(NH_FBS_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated/flatbuffers)
if(CMAKE_CROSSCOMPILING AND NH_CONNECTOR_FLATC_EXE)
    set(NH_CONNECTOR_FLATC "${NH_CONNECTOR_FLATC_EXE}")
elseif(TARGET flatbuffers::flatc AND (NOT CMAKE_CROSSCOMPILING OR NH_PARENT_FLATC_IMPORTED))
    set(NH_CONNECTOR_FLATC flatbuffers::flatc)
elseif(TARGET flatc AND NOT CMAKE_CROSSCOMPILING)
    set(NH_CONNECTOR_FLATC flatc)
else()
    find_program(NH_CONNECTOR_FLATC_EXE flatc REQUIRED NO_CMAKE_FIND_ROOT_PATH)
    set(NH_CONNECTOR_FLATC "${NH_CONNECTOR_FLATC_EXE}")
endif()

# Installed packages and PATH can supply different releases, especially
# when the schema compiler runs on the host of a cross build. In-tree flatc
# is built alongside its headers. Generated headers also assert the version.
if(NH_FLATBUFFERS_VERSION)
    if(TARGET "${NH_CONNECTOR_FLATC}")
        get_target_property(_nh_flatc_imported "${NH_CONNECTOR_FLATC}" IMPORTED)
        if(_nh_flatc_imported)
            get_target_property(_nh_flatc_path "${NH_CONNECTOR_FLATC}" LOCATION)
        endif()
    else()
        set(_nh_flatc_path "${NH_CONNECTOR_FLATC}")
    endif()
    if(_nh_flatc_path)
        execute_process(COMMAND "${_nh_flatc_path}" --version
            OUTPUT_VARIABLE _nh_flatc_version OUTPUT_STRIP_TRAILING_WHITESPACE
            COMMAND_ERROR_IS_FATAL ANY)
        if(NOT _nh_flatc_version STREQUAL "flatc version ${NH_FLATBUFFERS_VERSION}")
            message(FATAL_ERROR
                "FlatBuffers ${NH_FLATBUFFERS_VERSION} requires matching flatc. "
                "Found '${_nh_flatc_version}' at ${_nh_flatc_path}.")
        endif()
    endif()
endif()

set(NH_CONNECTOR_GENERATED "")
foreach(_nh_schema IN ITEMS semantic shared event)
    set(_nh_input ${CMAKE_CURRENT_SOURCE_DIR}/schemas/${_nh_schema}.fbs)
    set(_nh_output ${NH_FBS_GENERATED_DIR}/${_nh_schema}_generated.h)
    add_custom_command(OUTPUT ${_nh_output}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${NH_FBS_GENERATED_DIR}
        COMMAND ${NH_CONNECTOR_FLATC} --cpp -o ${NH_FBS_GENERATED_DIR} ${_nh_input}
        DEPENDS ${_nh_input} ${NH_CONNECTOR_FLATC}
        VERBATIM)
    list(APPEND NH_CONNECTOR_GENERATED ${_nh_output})
endforeach()
add_custom_target(nodehammer_semantic_generate DEPENDS ${NH_CONNECTOR_GENERATED})

# ROOT-facing adapters and tests share the connector language boundary. Do not
# link nodehammer_lib here: its C++23 interface requirement would raise the floor.
function(nh_backend_objects target)
    add_library(${target} OBJECT EXCLUDE_FROM_ALL ${ARGN})
    set_target_properties(${target} PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    if(NOT EMSCRIPTEN)
        set_property(TARGET ${target} PROPERTY POSITION_INDEPENDENT_CODE ON)
    endif()
    add_dependencies(${target} nodehammer_semantic_generate)
    target_include_directories(${target} PRIVATE
        ${PROJECT_SOURCE_DIR}/include
        ${PROJECT_BINARY_DIR}/include
        ${PROJECT_SOURCE_DIR}/src)
    target_include_directories(${target} SYSTEM PRIVATE ${NH_FBS_GENERATED_DIR})
    # Retain header packages' transitive compile requirements (including any
    # definitions supplied by the embedding project). The object consumers
    # declare their own link dependencies, so these stay implementation-only.
    target_link_libraries(${target} PRIVATE glm::glm
        unordered_dense::unordered_dense zstd::libzstd_static ${NH_CONNECTOR_BACKEND_DEPS})
    # Generated codecs only need FlatBuffers headers, not its parser archive.
    target_include_directories(${target} SYSTEM PRIVATE
        "$<TARGET_PROPERTY:flatbuffers::flatbuffers,INTERFACE_INCLUDE_DIRECTORIES>")
    target_compile_definitions(${target} PRIVATE
        "$<TARGET_PROPERTY:flatbuffers::flatbuffers,INTERFACE_COMPILE_DEFINITIONS>")
    target_compile_definitions(${target} PRIVATE ${NH_CONNECTOR_DEFINES})
    nh_set_compiler_options(${target})
    nh_set_visibility(${target})
endfunction()

function(nh_connector_objects target)
    nh_backend_objects(${target} ${NH_CONNECTOR_SOURCES})
    target_link_libraries(${target} PRIVATE pugixml::pugixml nlohmann_json::nlohmann_json)
endfunction()

nh_connector_objects(nodehammer_connector_objs)
if(WIN32 OR EMSCRIPTEN)
    target_compile_definitions(nodehammer_connector_objs PRIVATE NH_STATIC)
endif()
set(NH_CONNECTOR_SHARED_OBJECTS nodehammer_connector_objs)
if(WIN32 AND NOT EMSCRIPTEN)
    nh_connector_objects(nodehammer_connector_shared_objs)
    target_compile_definitions(nodehammer_connector_shared_objs PRIVATE NH_EXPORTS)
    set(NH_CONNECTOR_SHARED_OBJECTS nodehammer_connector_shared_objs)
endif()

# The full libraries consume the objects directly; none depends on this DSO.
# Emscripten only uses those objects in its statically linked modules.
if(NOT EMSCRIPTEN)
    add_library(nodehammer_connector SHARED EXCLUDE_FROM_ALL
        $<TARGET_OBJECTS:${NH_CONNECTOR_SHARED_OBJECTS}>)
    add_library(nodehammer::connector ALIAS nodehammer_connector)
    nh_set_compiler_options(nodehammer_connector)
    nh_set_visibility(nodehammer_connector)
    if(NODEHAMMER_CONNECTOR_ONLY OR NODEHAMMER_BUILD_SHARED)
        set_property(TARGET nodehammer_connector PROPERTY EXCLUDE_FROM_ALL OFF)
    endif()
    set_target_properties(nodehammer_connector PROPERTIES
        EXPORT_NAME connector VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR}
        INSTALL_RPATH_USE_LINK_PATH ON)
    target_compile_features(nodehammer_connector INTERFACE cxx_std_20)
    target_include_directories(nodehammer_connector INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    # Absorb static zstd; experiment backends remain shared runtime dependencies.
    target_link_libraries(nodehammer_connector PRIVATE pugixml::pugixml zstd::libzstd_static ${NH_CONNECTOR_BACKEND_DEPS})
    if(UNIX AND NOT APPLE)
        target_link_options(nodehammer_connector PRIVATE
            "LINKER:--exclude-libs,ALL" "LINKER:--no-undefined" "LINKER:--enable-new-dtags")
    endif()
endif()

# Wheel builds select only the Python target and component, so they do not
# build or package the standalone connector DSO or the SDK.
if(NODEHAMMER_CONNECTOR_ONLY OR NODEHAMMER_BUILD_SHARED)
    install(TARGETS nodehammer_connector EXPORT nodehammer-connector-targets
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT Runtime NAMELINK_COMPONENT Development
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT Runtime
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT Development)
    install(FILES ${NH_CONNECTOR_HEADERS} ${CMAKE_CURRENT_BINARY_DIR}/include/nodehammer/version.hpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/nodehammer COMPONENT Development)
    install(EXPORT nodehammer-connector-targets NAMESPACE nodehammer::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/nodehammer COMPONENT Development)
    include(${CMAKE_CURRENT_LIST_DIR}/InstallPackage.cmake)
endif()
if(NODEHAMMER_CONNECTOR_ONLY)
    install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE
        DESTINATION ${CMAKE_INSTALL_DATADIR}/nodehammer COMPONENT Runtime)
endif()
