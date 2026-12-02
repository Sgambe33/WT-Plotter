cmake_minimum_required(VERSION 3.28)
project(wtplotter)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ==========================================
# 0. STATIC LINKING CONFIGURATION
# ==========================================
# Force everything to be static. No DLLs allowed.
if (WIN32)
    set(CMAKE_EXE_LINKER_FLAGS "-static")
endif ()
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

# Add cmake modules directory
list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")

# Include modular configs (these files are in cmake/)
include("${CMAKE_SOURCE_DIR}/cmake/CurlConfig.cmake")
include("${CMAKE_SOURCE_DIR}/cmake/SDLConfig.cmake")
include("${CMAKE_SOURCE_DIR}/cmake/ImGuiConfig.cmake")
include("${CMAKE_SOURCE_DIR}/cmake/DiscordSdkConfig.cmake")

include(FetchContent)

# ==========================================
# NLOHMANN JSON
# ==========================================
message(STATUS "Fetching nlohmann/json...")
FetchContent_Declare(json URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz)
FetchContent_MakeAvailable(json)

# ==========================================
# TRAY (https://github.com/dmikushin/tray)
# ==========================================
if (WIN32)
    message(STATUS "Fetching tray library...")
    FetchContent_Declare(
            tray_lib
            GIT_REPOSITORY https://github.com/dmikushin/tray.git
            GIT_TAG 9db55bd7a8130b931025b8485c7887e1a989dd56
            EXCLUDE_FROM_ALL # the example target is broken
    )
    FetchContent_MakeAvailable(tray_lib)
endif ()

# =========================================
# WRPL LIBRARY
# =========================================
set(PARSER_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(PARSER_ENABLE_PYTHON_BINDINGS OFF CACHE BOOL "" FORCE)
set(PARSER_ENABLE_INSPECTOR OFF CACHE BOOL "" FORCE)
# The parser reads CMAKE_BUILD_TYPE unquoted, which breaks multi-config generators
if (NOT DEFINED LDAG_DBGLEVEL_TO_SET)
    if (CMAKE_BUILD_TYPE STREQUAL "Debug")
        set(LDAG_DBGLEVEL_TO_SET 1)
    else ()
        set(LDAG_DBGLEVEL_TO_SET 0)
    endif ()
endif ()
# Local fixes to the parser, kept as patches; each is applied once
find_package(Git REQUIRED)
file(GLOB WRPL_PARSER_PATCHES "${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/wrplreplayparser-*.patch")
foreach (patch IN LISTS WRPL_PARSER_PATCHES)
    execute_process(COMMAND "${GIT_EXECUTABLE}" apply --reverse --check "${patch}"
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/libs/WrplReplayParser"
            RESULT_VARIABLE patch_present OUTPUT_QUIET ERROR_QUIET)
    if (NOT patch_present EQUAL 0)
        execute_process(COMMAND "${GIT_EXECUTABLE}" apply "${patch}"
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/libs/WrplReplayParser"
                RESULT_VARIABLE patch_result ERROR_VARIABLE patch_error)
        if (NOT patch_result EQUAL 0)
            message(FATAL_ERROR "Could not apply ${patch} to libs/WrplReplayParser (did upstream change?):\n${patch_error}")
        endif ()
        message(STATUS "Applied parser patch ${patch}")
    endif ()
endforeach ()

set(ENABLE_LTO OFF CACHE BOOL "Link-time optimization in the replay parser (slow links)" FORCE)
add_subdirectory(libs/WrplReplayParser EXCLUDE_FROM_ALL)

# Mirror the parser's layout-affecting directory definitions (not propagated to consumers)
get_directory_property(WRPL_PARSER_DEFINITIONS DIRECTORY libs/WrplReplayParser COMPILE_DEFINITIONS)

# App-side wrapper around the parser
add_library(wtp_replay_parser STATIC src/replay_parser.cpp src/replay_parser.h)
target_compile_features(wtp_replay_parser PRIVATE cxx_std_23)
target_compile_definitions(wtp_replay_parser PRIVATE ${WRPL_PARSER_DEFINITIONS})
target_include_directories(wtp_replay_parser
        INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/src" # not PRIVATE: src/logger.h would shadow the parser's Logger.h
        PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/WrplReplayParser/replay/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/WrplReplayParser/src/include"
)
target_link_libraries(wtp_replay_parser PRIVATE
        LOGGER::LOGGER fmt::fmt BS::BS dagBlk::dagBlk dagIoSys::dagIoSys FS::FS VROMFS::VROMFS
        FieldSerializer::FieldSerializer NET::NET dagECS::dagECS INIT::INIT
        Replay::Replay ParserState::ParserState Translate::Translate nlohmann_json::nlohmann_json
)

option(WTPLOTTER_BUILD_TOOLS "Build developer command-line tools (parse_replay, check_assets)" OFF)
if (WTPLOTTER_BUILD_TOOLS)
    add_executable(parse_replay tools/parse_replay.cpp)
    target_link_libraries(parse_replay PRIVATE wtp_replay_parser)

    # check_assets: loads every map image (CI)
    add_executable(check_assets tools/check_assets.cpp)
    target_link_libraries(check_assets PRIVATE SDL3::SDL3 SDL3_image::SDL3_image)
    if (WIN32)
        target_link_libraries(check_assets PRIVATE ws2_32 crypt32 wldap32 normaliz)
    endif ()

    # build_map_index <game dir> [assets dir]: writes assets/map_index.json
    add_executable(build_map_index tools/build_map_index.cpp)
    target_include_directories(build_map_index PRIVATE src)
    target_link_libraries(build_map_index PRIVATE wtp_replay_parser SDL3::SDL3 SDL3_image::SDL3_image nlohmann_json::nlohmann_json)
    if (WIN32)
        target_link_libraries(build_map_index PRIVATE ws2_32 crypt32 wldap32 normaliz)
    endif ()

    # map_index_check [assets/map_index.json]
    add_executable(map_index_check tools/map_index_check.cpp src/map_index.cpp src/logger.cpp)
    target_include_directories(map_index_check PRIVATE src)
    target_link_libraries(map_index_check PRIVATE nlohmann_json::nlohmann_json SDL3::SDL3)

    # cache_check <game dir> <scratch.sqlite3>
    add_executable(cache_check tools/cache_check.cpp src/replay_db.cpp src/logger.cpp libs/sqlite3/sqlite3.c)
    target_include_directories(cache_check PRIVATE src)
    target_link_libraries(cache_check PRIVATE wtp_replay_parser ZSTD::ZSTD nlohmann_json::nlohmann_json)

    # export_replays <game dir> <dataset.sqlite> <input>...
    add_executable(export_replays tools/export_replays.cpp libs/sqlite3/sqlite3.c)
    target_include_directories(export_replays PRIVATE src)
    target_link_libraries(export_replays PRIVATE wtp_replay_parser)

    # fetch_server_replay <session id>
    add_executable(fetch_server_replay tools/fetch_server_replay.cpp src/server_replay.cpp src/logger.cpp)
    target_include_directories(fetch_server_replay PRIVATE src)
    target_link_libraries(fetch_server_replay PRIVATE SDL3::SDL3 libcurl_static)
    if (WIN32)
        target_link_libraries(fetch_server_replay PRIVATE ws2_32 crypt32 wldap32 normaliz)
    endif ()
endif ()

# ==========================================
# 4. BUILD YOUR APP
# ==========================================
add_executable(wtplotter
        main.cpp
        libs/sqlite3/sqlite3.c
        libs/sqlite3/sqlite3.h
        src/logger.cpp
        src/logger.h
        src/telemetry_thread.cpp
        src/telemetry_thread.h
        src/app_state.cpp
        src/app_state.h
        src/preferences.cpp
        src/preferences.h
        src/replay_manager.cpp
        src/replay_manager.h
        src/replay_db.cpp
        src/replay_db.h
        src/server_replay.cpp
        src/server_replay.h
        src/map_index.cpp
        src/i18n.cpp
        src/data_update.cpp
        src/data_update.h
        src/i18n.h
        src/map_index.h
        src/rpc_manager.cpp
        src/rpc_manager.h
        src/tray_support.cpp
        src/tray_support.h
        src/gui_windows.cpp
        src/gui_replays.cpp
        src/gui_playback.cpp
        src/gui_playback3d.cpp
        src/terrain.cpp
        src/terrain.h
        src/gui_replay_common.h
        src/gui_windows.h
        src/constants.h
        src/image_utils.h
        src/stb_image.h
)

if (WIN32)
    if (EXISTS "${tray_lib_SOURCE_DIR}/tray_windows.c")
        target_sources(wtplotter PRIVATE "${tray_lib_SOURCE_DIR}/tray_windows.c")
        target_include_directories(wtplotter PRIVATE "${tray_lib_SOURCE_DIR}")
        target_compile_definitions(wtplotter PRIVATE TRAY_EXPORTS)
    else ()
        message(FATAL_ERROR "Could not locate tray_windows.c in fetched tray repository")
    endif ()
endif ()

# Define CURL_STATICLIB so your code knows to link statically
target_compile_definitions(wtplotter PRIVATE CURL_STATICLIB)

# Link against the static libraries
target_link_libraries(wtplotter PRIVATE
        imgui
        libcurl_static
        SDL3::SDL3
        SDL3_image::SDL3_image
        nlohmann_json::nlohmann_json
        wtp_replay_parser
        ZSTD::ZSTD
)

if (WTPLOTTER_HAS_DISCORD)
    target_compile_definitions(wtplotter PRIVATE WTPLOTTER_HAS_DISCORD)
    target_include_directories(wtplotter PRIVATE ${DISCORD_SDK_INCLUDE_DIR})
    target_link_libraries(wtplotter PRIVATE ${DISCORD_LIB_PATH})
endif ()

# No console window on Windows (SDL_main.h provides WinMain)
if (WIN32)
    set_target_properties(wtplotter PROPERTIES WIN32_EXECUTABLE TRUE)
endif ()

# Set RPATH for Unix systems
if (UNIX)
    set_target_properties(wtplotter PROPERTIES
            BUILD_WITH_INSTALL_RPATH TRUE
            INSTALL_RPATH "$ORIGIN"
    )
    if (APPLE)
        set_target_properties(wtplotter PROPERTIES
                INSTALL_RPATH "@executable_path"
        )
    endif ()
endif ()

# Copy Discord DLL/SO to output directory (if variable available)
if (DEFINED DISCORD_SHARED_LIB)
    add_custom_command(TARGET wtplotter POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${DISCORD_SHARED_LIB}"
            $<TARGET_FILE_DIR:wtplotter>
    )
endif ()

# Link Windows Native Libraries required by Static Curl/SDL2
if (WIN32)
    target_link_libraries(wtplotter PRIVATE ws2_32 crypt32 wldap32 normaliz)
endif ()

# Link required libraries for Unix systems
if (UNIX AND NOT APPLE)
    target_link_libraries(wtplotter PRIVATE pthread dl m)
endif ()

set(SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets")
set(DEST_DIR "${CMAKE_CURRENT_BINARY_DIR}/assets")

# Copied on every build, so updated data files reach the build directory
if (CMAKE_VERSION VERSION_GREATER_EQUAL 3.26)
    set(ASSET_COPY_COMMAND copy_directory_if_different)
else ()
    set(ASSET_COPY_COMMAND copy_directory)
endif ()
add_custom_target(copy_assets ALL
        COMMAND ${CMAKE_COMMAND} -E ${ASSET_COPY_COMMAND} "${SOURCE_DIR}" "${DEST_DIR}"
        COMMENT "Copying assets to build directory..."
)
add_dependencies(wtplotter copy_assets)
