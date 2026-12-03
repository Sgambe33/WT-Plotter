# DiscordSdkConfig.cmake
# The Discord Social SDK is not redistributable: place it in libs/discord_social_sdk by hand.
# Without it the app builds without Rich Presence.
option(WTPLOTTER_DISCORD "Build with Discord Rich Presence (needs the Discord Social SDK)" ON)
set(DISCORD_SDK_ROOT "${CMAKE_SOURCE_DIR}/libs/discord_social_sdk" CACHE PATH "Path to local Discord Social SDK root")

set(WTPLOTTER_HAS_DISCORD OFF)
if (WTPLOTTER_DISCORD)
    if (EXISTS "${DISCORD_SDK_ROOT}/include/discordpp.h")
        set(WTPLOTTER_HAS_DISCORD ON)
    else ()
        message(WARNING "Discord Social SDK not found at ${DISCORD_SDK_ROOT}: building without Rich Presence. "
                "Place the SDK there (or set DISCORD_SDK_ROOT), or pass -DWTPLOTTER_DISCORD=OFF to silence this.")
    endif ()
endif ()

if (WTPLOTTER_HAS_DISCORD)
    message(STATUS "Using Discord Social SDK from ${DISCORD_SDK_ROOT}")
    set(DISCORD_SDK_LIB_DIR "${DISCORD_SDK_ROOT}/lib/release")
    set(DISCORD_SDK_BIN_DIR "${DISCORD_SDK_ROOT}/bin/release")
    set(DISCORD_SDK_INCLUDE_DIR "${DISCORD_SDK_ROOT}/include")
    if (WIN32)
        set(DISCORD_LIB_PATH "${DISCORD_SDK_LIB_DIR}/discord_partner_sdk.lib")
        set(DISCORD_SHARED_LIB "${DISCORD_SDK_BIN_DIR}/discord_partner_sdk.dll")
    elseif (APPLE)
        set(DISCORD_LIB_PATH "${DISCORD_SDK_LIB_DIR}/libdiscord_partner_sdk.dylib")
        set(DISCORD_SHARED_LIB "${DISCORD_SDK_LIB_DIR}/libdiscord_partner_sdk.dylib")
    else ()
        set(DISCORD_LIB_PATH "${DISCORD_SDK_LIB_DIR}/libdiscord_partner_sdk.so")
        set(DISCORD_SHARED_LIB "${DISCORD_SDK_LIB_DIR}/libdiscord_partner_sdk.so")
    endif ()
endif ()
