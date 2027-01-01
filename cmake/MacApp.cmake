# The binary release contains the matching sign_update tool for local publication.
# Keep both the download and the framework link exclusive to the app target.
set(_nh_sparkle_pin "${CMAKE_CURRENT_SOURCE_DIR}/packaging/macos/sparkle.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_nh_sparkle_pin}")
file(READ "${_nh_sparkle_pin}" _nh_sparkle_json)
string(JSON NH_SPARKLE_VERSION GET "${_nh_sparkle_json}" version)
string(JSON _nh_sparkle_hash GET "${_nh_sparkle_json}" sha256)
FetchContent_Declare(nh_sparkle
    URL "https://github.com/sparkle-project/Sparkle/releases/download/${NH_SPARKLE_VERSION}/Sparkle-${NH_SPARKLE_VERSION}.tar.xz"
    URL_HASH SHA256=${_nh_sparkle_hash}
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(nh_sparkle)
set(_nh_sparkle_framework "${nh_sparkle_SOURCE_DIR}/Sparkle.framework")

# Keep the GUI entry point and Finder resources out of the CLI and SDK.
add_executable(nodehammer_app MACOSX_BUNDLE
    src/desktop/main_macos.mm
    src/desktop/updates_macos.mm
    src/desktop/launch.cpp
)
target_link_libraries(nodehammer_app PRIVATE nodehammer_viewer "${_nh_sparkle_framework}")
nh_set_compiler_options(nodehammer_app)

# Keep the source identity and web contract with the binary when it moves.
# A development build from a source archive has no Git information.
set(NH_APP_REVISION "")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git")
    execute_process(COMMAND git rev-parse HEAD
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE NH_APP_REVISION OUTPUT_STRIP_TRAILING_WHITESPACE
        COMMAND_ERROR_IS_FATAL ANY)
endif()

# When no deployment target is set, Apple Clang defaults to the selected SDK.
set(NH_APP_MINIMUM_OS "${CMAKE_OSX_DEPLOYMENT_TARGET}")
if(NOT NH_APP_MINIMUM_OS)
    execute_process(COMMAND xcrun --sdk macosx --show-sdk-version
        OUTPUT_VARIABLE NH_APP_MINIMUM_OS OUTPUT_STRIP_TRAILING_WHITESPACE
        COMMAND_ERROR_IS_FATAL ANY)
endif()

set(_nh_app_plist "${CMAKE_CURRENT_SOURCE_DIR}/packaging/macos/Info.plist.in")
set(_nh_icon_name nodehammer)
set(_nh_icon "${CMAKE_CURRENT_SOURCE_DIR}/branding/${_nh_icon_name}.icon")
set(_nh_icon_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/app-icon")
set(_nh_icon_files "${_nh_icon_dir}/Assets.car" "${_nh_icon_dir}/${_nh_icon_name}.icns")
file(GLOB_RECURSE _nh_icon_inputs CONFIGURE_DEPENDS "${_nh_icon}/*")
add_custom_command(
    OUTPUT ${_nh_icon_files}
    BYPRODUCTS "${_nh_icon_dir}/icon.plist"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_nh_icon_dir}"
    COMMAND xcrun actool --platform macosx --target-device mac
        --minimum-deployment-target "${NH_APP_MINIMUM_OS}"
        --app-icon "${_nh_icon_name}" --output-partial-info-plist "${_nh_icon_dir}/icon.plist"
        --compile "${_nh_icon_dir}" "${_nh_icon}"
    DEPENDS ${_nh_icon_inputs}
    COMMENT "Compiling the Nodehammer app icon"
    VERBATIM
)

set(_nh_app_resources ${_nh_icon_files} "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
target_sources(nodehammer_app PRIVATE ${_nh_app_resources})
set_source_files_properties(${_nh_app_resources} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
set_target_properties(nodehammer_app PROPERTIES
    OUTPUT_NAME Nodehammer
    MACOSX_BUNDLE_INFO_PLIST "${_nh_app_plist}"
    MACOSX_BUNDLE_GUI_IDENTIFIER com.paulgessinger.nodehammer
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    MACOSX_BUNDLE_BUNDLE_VERSION 1
    MACOSX_BUNDLE_ICON_FILE "${_nh_icon_name}"
    BUILD_WITH_INSTALL_RPATH ON
    INSTALL_RPATH_USE_LINK_PATH OFF
    INSTALL_RPATH "@executable_path/../Frameworks"
)

# The signature covers resources and metadata too. Re-sign after icon-only
# and plist-only changes, even when the C++ objects have not changed.
set_property(TARGET nodehammer_app APPEND PROPERTY LINK_DEPENDS
    "${_nh_sparkle_framework}/Sparkle" "${nh_sparkle_SOURCE_DIR}/LICENSE"
    ${_nh_app_resources} "$<TARGET_BUNDLE_CONTENT_DIR:nodehammer_app>/Info.plist")
# Preserve the versioned symlinks and the upstream signatures of the nested
# helpers. Start fresh so a framework upgrade cannot leave stale files behind.
set(_nh_embedded_sparkle "$<TARGET_BUNDLE_CONTENT_DIR:nodehammer_app>/Frameworks/Sparkle.framework")
add_custom_command(TARGET nodehammer_app POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_nh_embedded_sparkle}"
    COMMAND ditto "${_nh_sparkle_framework}" "${_nh_embedded_sparkle}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${nh_sparkle_SOURCE_DIR}/LICENSE"
        "$<TARGET_BUNDLE_CONTENT_DIR:nodehammer_app>/Resources/Sparkle-LICENSE"
    COMMAND codesign --force --sign - "$<TARGET_BUNDLE_DIR:nodehammer_app>"
    VERBATIM
)
install(TARGETS nodehammer_app BUNDLE DESTINATION . COMPONENT Desktop EXCLUDE_FROM_ALL)
