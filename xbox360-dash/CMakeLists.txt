cmake_minimum_required(VERSION 3.25)
project(360Central LANGUAGES C CXX)

if(NOT XSDK)
    message(FATAL_ERROR
        "Configure with -DCMAKE_TOOLCHAIN_FILE=<xsdk>/cmake/xsdk.cmake "
        "(see xbox360-dash/BUILD.md or run xbox360-dash/scripts/build_xsdk.sh).")
endif()

set(C360_XEX_VERSION "0.0.4.0" CACHE STRING "Four-part XEX2 version (major.minor.build.qfe)")

add_executable(360Central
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

set_target_properties(360Central PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS ON
)

target_include_directories(360Central PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
)

target_compile_options(360Central PRIVATE
    -O2
    -Wall
    -Wextra
    -Wno-unused-parameter
    -Wno-sign-compare
)

# Compile GLSL 4.50 shaders into ${CMAKE_CURRENT_BINARY_DIR}/360Central_shaders.h
xsdk_add_shaders(360Central
    shaders/ui_quad.vert
    shaders/ui_tex.frag
)

# Pack ELF into retail-kernel XEX2 (360Central.xex)
xsdk_add_xex(360Central
    TITLE_ID 0x360C0001
    NAME "360Central"
    VERSION "${C360_XEX_VERSION}"
)
