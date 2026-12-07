cmake_minimum_required(VERSION 3.25)
project(c360central LANGUAGES C CXX)

if(NOT XSDK)
    message(FATAL_ERROR
        "Configure with -DCMAKE_TOOLCHAIN_FILE=<xsdk>/cmake/xsdk.cmake "
        "(see xbox360-dash/BUILD.md or run xbox360-dash/scripts/build_xsdk.sh).")
endif()

set(C360_XEX_VERSION "0.0.5.0" CACHE STRING "Four-part XEX2 version (major.minor.build.qfe)")
set(MBEDTLS_XENON_DIR "" CACHE PATH "Optional path to xenosworks/mbedtls-xenon for native HTTPS cover downloads")
set(CURL_XENON_DIR "" CACHE PATH "Optional path to xenosworks/curl-xenon for native HTTPS cover downloads")

set(C360_USE_CURL OFF)
if(MBEDTLS_XENON_DIR AND CURL_XENON_DIR AND EXISTS "${MBEDTLS_XENON_DIR}/CMakeLists.txt" AND EXISTS "${CURL_XENON_DIR}/CMakeLists.txt")
    set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
    set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
    add_subdirectory("${MBEDTLS_XENON_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/mbedtls")
    set(MBEDTLS_INCLUDE_DIR "${MBEDTLS_XENON_DIR}/include" CACHE PATH "")
    set(MBEDTLS_LIBRARY mbedtls CACHE STRING "")
    set(MBEDX509_LIBRARY mbedx509 CACHE STRING "")
    set(MBEDCRYPTO_LIBRARY mbedcrypto CACHE STRING "")
    set(CURL_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
    add_subdirectory("${CURL_XENON_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/curl")
    set(C360_USE_CURL ON)
endif()

# Target name must start with a letter so xsdk_add_shaders generates a valid C/C++ #ifndef guard.
add_executable(c360central
    src/main.cpp
    src/core/config.cpp
    src/core/library_db.cpp
    src/launcher/launcher.cpp
    src/launcher/multi_disc.cpp
    src/launcher/salvia_handoff.cpp
    src/parsers/library_scanner.cpp
    src/parsers/stfs_parser.cpp
    src/parsers/xex_xbe_parser.cpp
    src/services/asset_loader.cpp
    src/services/companion_client.cpp
    src/services/direct_download.cpp
    src/services/file_manager.cpp
    src/services/ftp_server.cpp
    src/services/launch_ini.cpp
    src/services/smc_hardware.cpp
    src/services/stream_bridge.cpp
    src/services/system_link.cpp
    src/services/title_updates.cpp
    src/services/trainers_cheats.cpp
    src/ui/bitmap_font.cpp
    src/ui/dashboard_ui.cpp
    src/ui/input.cpp
    src/ui/texture_cache.cpp
    src/ui/theme_engine.cpp
)

set_target_properties(c360central PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS ON
)

target_include_directories(c360central PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
)

target_compile_options(c360central PRIVATE
    -O2
    -Wall
    -Wextra
    -Wno-unused-parameter
    -Wno-sign-compare
)

if(C360_USE_CURL)
    target_link_libraries(c360central PRIVATE CURL::libcurl mbedtls)
    target_compile_definitions(c360central PRIVATE C360_HAS_CURL=1)
endif()

# Compile GLSL 4.50 shaders into ${CMAKE_CURRENT_BINARY_DIR}/c360central_shaders.h
xsdk_add_shaders(c360central
    shaders/ui_quad.vert
    shaders/ui_tex.frag
)

# Pack ELF into retail-kernel XEX2 (c360central.xex) and copy to 360Central.xex
xsdk_add_xex(c360central
    TITLE_ID 0x360C0001
    NAME "360Central"
    VERSION "${C360_XEX_VERSION}"
)

add_custom_command(TARGET c360central POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE_DIR:c360central>/c360central.xex"
        "$<TARGET_FILE_DIR:c360central>/360Central.xex"
    VERBATIM
)

# Clean-room resident DashLaunch system plugin (360CentralPlugin.xex):
# Stays loaded across all games for 5.1 surround/stereo game audio + live video streaming + Guide branding.
# Base 0x91580000 sits in the verified empty gap (0x91429000-0x91680000) on retail kernel 17559.
add_library(c360plugin OBJECT
    "${CMAKE_CURRENT_SOURCE_DIR}/../xbox360-plugin/src/plugin_xsdk.c"
)
target_compile_options(c360plugin PRIVATE
    -O2
    -Wall
    -Wextra
    -fno-builtin
)
xsdk_add_plugin(c360plugin BASE 0x91580000)

add_custom_command(
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/360CentralPlugin.xex"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${CMAKE_CURRENT_BINARY_DIR}/c360plugin.xex"
        "${CMAKE_CURRENT_BINARY_DIR}/360CentralPlugin.xex"
    DEPENDS c360plugin_xex
    VERBATIM
)
add_custom_target(c360central_plugin ALL
    DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/360CentralPlugin.xex"
)
