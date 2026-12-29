cmake_minimum_required(VERSION 3.13)

if(NOT DEFINED ENV{DEVKITPRO})
    message(FATAL_ERROR "DEVKITPRO env var not set -- did the devkitPro installer add it? Restart your terminal after installing.")
endif()

set(CMAKE_TOOLCHAIN_FILE "$ENV{DEVKITPRO}/wut/share/wut.toolchain.cmake")

project(diiscordu CXX C)
set(CMAKE_CXX_STANDARD 17)

# Optimised by default. Without this the toolchain file leaves the optimisation level unset, i.e. -O0, and everything
# heavy (the TLS handshake, RSA key generation for QR sign-in, PNG decoding, ImGui) runs several times slower than it
# should on the Wii U's 1.2 GHz CPU. Use -DCMAKE_BUILD_TYPE=Debug to turn it off for debugging.
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
set(CMAKE_C_FLAGS_RELEASE "-O2 -DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE "-O2 -DNDEBUG")

# zlib (the gateway's compress=zlib-stream): `sudo dkp-pacman -S ppc-zlib`, installed under portlibs/ppc.
include_directories("$ENV{DEVKITPRO}/portlibs/ppc/include")
link_directories("$ENV{DEVKITPRO}/portlibs/ppc/lib")
include_directories("$ENV{DEVKITPRO}/portlibs/wiiu/include")
link_directories("$ENV{DEVKITPRO}/portlibs/wiiu/lib")

# Our own TLS client: Mbed TLS vendored in src/vendor/mbedtls (Apache-2.0, trimmed to a TLS 1.2 client, from Ufin).
file(GLOB DCU_MBEDTLS_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/vendor/mbedtls/library/*.c)

# ---- voice calls: Opus (fixed point), WebRTC's AECM echo canceller, and DAVE (libdave + mlspp on the same Mbed TLS), all vendored.
set(DCU_V ${CMAKE_CURRENT_SOURCE_DIR}/src/vendor)
file(GLOB DCU_OPUS_SOURCES ${DCU_V}/opus/celt/*.c ${DCU_V}/opus/silk/*.c ${DCU_V}/opus/silk/fixed/*.c ${DCU_V}/opus/src/*.c)
file(GLOB_RECURSE DCU_AECM_SOURCES ${DCU_V}/webrtc-aecm/*.c ${DCU_V}/webrtc-aecm/*.cpp)
file(GLOB DCU_DAVE_SOURCES ${DCU_V}/mlspp/src/*.cpp ${DCU_V}/mlspp/hpke_src/*.cpp ${DCU_V}/libdave/src/*.cpp
     ${DCU_V}/libdave/src/mls/*.cpp ${DCU_V}/libdave/src/utils/*.cpp)
set(DCU_DAVE_INCLUDES "-I${DCU_V}/libdave/includes -I${DCU_V}/libdave/src -I${DCU_V}/mlspp/include -I${DCU_V}/mlspp/gen -I${DCU_V}/mlspp/hpke_src")
set_source_files_properties(${DCU_OPUS_SOURCES} PROPERTIES COMPILE_FLAGS
    "-w -DHAVE_CONFIG_H -I${DCU_V}/opus -I${DCU_V}/opus/include -I${DCU_V}/opus/celt -I${DCU_V}/opus/silk -I${DCU_V}/opus/silk/fixed -I${DCU_V}/opus/src")
set_source_files_properties(${DCU_AECM_SOURCES} PROPERTIES COMPILE_FLAGS "-w -I${DCU_V}/webrtc-aecm")
# MLS needs C++ exceptions and RTTI; everything that includes libdave's headers is built with them.
set_source_files_properties(${DCU_DAVE_SOURCES} ${CMAKE_CURRENT_SOURCE_DIR}/src/voice/dave_session.cpp PROPERTIES COMPILE_FLAGS
    "-w -fexceptions -frtti -DWITH_MBEDTLS -DDCU_WIIU_ENTROPY ${DCU_DAVE_INCLUDES}")

# ---- version: the VERSION file is the one place to change it. gen/buildinfo.h (version + build time) is rewritten before every build.
set(DCU_GEN_DIR ${CMAKE_BINARY_DIR}/gen)
execute_process(COMMAND ${CMAKE_COMMAND} -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR} -DBIN_DIR=${CMAKE_BINARY_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/stamp.cmake
                RESULT_VARIABLE DCU_STAMP_RESULT)
if(NOT DCU_STAMP_RESULT EQUAL 0)
    message(FATAL_ERROR "cmake/stamp.cmake failed: check the VERSION file")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/VERSION)
add_custom_target(dcu_buildinfo ALL
    COMMAND ${CMAKE_COMMAND} -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR} -DBIN_DIR=${CMAKE_BINARY_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/stamp.cmake
    BYPRODUCTS ${DCU_GEN_DIR}/buildinfo.h
    COMMENT "Version stamp")
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/src/util/version.cpp PROPERTIES OBJECT_DEPENDS ${DCU_GEN_DIR}/buildinfo.h)

add_executable(diiscordu
    src/main.cpp
    src/util/version.cpp
    src/util/update_check.cpp
    src/util/voice_plugin.cpp
    src/ui/markdown.cpp
    src/ui/led_ui.cpp
    src/util/led_pattern.cpp
    src/app/home_led.cpp
    src/plugins/plugins.cpp
    src/plugins/registry.cpp
    src/plugins/builtin.cpp
    src/app/app.cpp
    src/app/image_cache.cpp
    src/app/settings.cpp
    src/auth/qr_code.cpp
    src/auth/qr_default_key.cpp
    src/auth/remote_auth.cpp
    src/auth/rsa_oaep.cpp
    src/auth/token_store.cpp
    src/auth/token_storage.cpp
    src/discord/api.cpp
    src/discord/cdn.cpp
    src/discord/emoji_data.cpp
    src/discord/gateway.cpp
    src/discord/parse.cpp
    src/discord/rate_limit.cpp
    src/discord/presence.cpp
    src/discord/state.cpp
    src/net/dns_client.cpp
    src/net/http.cpp
    src/net/resolver.cpp
    src/net/secure_conn.cpp
    src/net/tcp.cpp
    src/net/tls_conn.cpp
    src/net/tls_roots.cpp
    src/net/ws_client.cpp
    src/net/udp.cpp
    src/net/ws_frame.cpp
    src/platform/audio_wiiu.cpp
    src/platform/sfx_wiiu.cpp
    src/platform/led_wiiu.cpp
    src/platform/video_wiiu.cpp
    src/platform/camera_wiiu.cpp
    src/platform/encoder_x264.cpp
    src/platform/dcu_log.cpp
    src/platform/gpu_image.cpp
    src/platform/input.cpp
    src/platform/keyboard.cpp
    src/ui/app_ui.cpp
    src/ui/desktop_ui.cpp
    src/ui/settings_ui.cpp
    src/ui/tv_ui.cpp
    src/ui/call_ui.cpp
    src/ui/theme_ui.cpp
    src/ui/profile_ui.cpp
    src/ui/attach_ui.cpp
    src/ui/dsn.cpp
    src/ui/fonts.cpp
    src/ui/gfx.cpp
    src/util/image_decode.cpp
    src/util/photo.cpp
    src/util/shots.cpp
    src/discord/upload.cpp
    src/app/photo_capture.cpp
    src/util/json_safe.cpp
    src/util/log.cpp
    src/voice/dave_session.cpp
    src/voice/echo_canceller.cpp
    src/voice/engine.cpp
    src/voice/sfx.cpp
    src/voice/sfx_player.cpp
    src/voice/rate_converter.cpp
    src/voice/rtp.cpp
    src/voice/video.cpp
    src/voice/video_send.cpp
    src/voice/voice_client.cpp
    src/voice/voice_proto.cpp
    ${DCU_OPUS_SOURCES}
    ${DCU_AECM_SOURCES}
    ${DCU_DAVE_SOURCES}
    ${DCU_MBEDTLS_SOURCES}
    src/vendor/imgui/imgui.cpp
    src/vendor/imgui/imgui_draw.cpp
    src/vendor/imgui/imgui_tables.cpp
    src/vendor/imgui/imgui_widgets.cpp
    src/vendor/imgui/backends/imgui_impl_gx2.cpp
)

target_include_directories(diiscordu PRIVATE src src/vendor src/vendor/imgui src/vendor/stb src/vendor/opus/include src/vendor/webrtc-aecm)
# ImGui's default "open URL in shell" helper uses fork/execvp/waitpid, which the Wii U doesn't have (link error).
target_compile_definitions(diiscordu PRIVATE IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS DCU_TLS_MBEDTLS DCU_LOG_ASSERTS)
# The vendored Mbed TLS headers must come BEFORE anything in portlibs, so a system copy can never shadow them.
target_include_directories(diiscordu BEFORE PRIVATE src/vendor/mbedtls/include src/vendor/mbedtls/library)

# libmocha: Mocha_ReadOTP() gives auth/token_storage.cpp the console's OTP, the hardware-bound secret the saved login is
# encrypted with. Get it from https://github.com/wiiu-env/libmocha (installed into $DEVKITPRO/wut/usr). The AES-GCM,
# SHA-256 and CTR-DRBG it uses are the vendored Mbed TLS above (the "mbedcrypto" part of it), so nothing else is linked for that.
# wiiu-env libraries (libmocha ...) install into $DEVKITPRO/wut/usr (their Makefiles use WUT_ROOT); some setups use portlibs.
find_library(DCU_MOCHA_LIB mocha
    PATHS "$ENV{DEVKITPRO}/wut/usr/lib" "$ENV{DEVKITPRO}/wut/lib" "$ENV{DEVKITPRO}/portlibs/wiiu/lib" "$ENV{DEVKITPRO}/portlibs/ppc/lib"
    NO_DEFAULT_PATH)
if(NOT DCU_MOCHA_LIB)
    message(FATAL_ERROR "libmocha not found (looked in $ENV{DEVKITPRO}/wut/usr/lib and portlibs). Build and install https://github.com/wiiu-env/libmocha (make install), then delete the build folder.")
endif()
get_filename_component(DCU_MOCHA_LIBDIR "${DCU_MOCHA_LIB}" DIRECTORY)
get_filename_component(DCU_MOCHA_ROOT "${DCU_MOCHA_LIBDIR}/.." ABSOLUTE)
target_include_directories(diiscordu PRIVATE "${DCU_MOCHA_ROOT}/include")
message(STATUS "libmocha found: ${DCU_MOCHA_LIB}")

# whb = "Wii U Homebrew Bootstrap", merged into libwut in current wut releases. z = zlib.
# SDL2 (`sudo dkp-pacman -S wiiu-sdl2`, under portlibs/wiiu) is only used for the speakers during a call, like in Ufin.
# Sending the GamePad camera needs an H.264 encoder, and the console only has a decoder: x264 in software. Optional: build Maschell's port
# (https://github.com/Maschell/x264, wiiu.sh) and copy its output into $DEVKITPRO/portlibs/ppc. Without it everything else still builds
# and the camera button is simply not offered. (x264 is GPL-2.0+, see docs/THIRD_PARTY.md.)
find_library(DCU_X264_LIB x264 PATHS "$ENV{DEVKITPRO}/portlibs/ppc/lib" NO_DEFAULT_PATH)
if(DCU_X264_LIB)
    message(STATUS "x264 found: ${DCU_X264_LIB} -- the camera can be sent")
    target_compile_definitions(diiscordu PRIVATE DCU_HAVE_X264)
    target_link_libraries(diiscordu ${DCU_X264_LIB})
else()
    message(STATUS "x264 not found under portlibs/ppc -- building without camera sending")
endif()
target_link_libraries(diiscordu wut SDL2 z ${DCU_MOCHA_LIB})

add_dependencies(diiscordu dcu_buildinfo)
target_include_directories(diiscordu PRIVATE ${DCU_GEN_DIR})

wut_create_rpx(diiscordu)

# Package into a .wuhb so it shows up directly on the Wii U menu under Aroma.
find_program(WUHBTOOL wuhbtool)
if(WUHBTOOL)
    add_custom_command(TARGET diiscordu POST_BUILD
        COMMAND ${WUHBTOOL} "$<TARGET_FILE_DIR:diiscordu>/diiscordu.rpx" "${CMAKE_BINARY_DIR}/diiscordu.wuhb"
            --name="DiiscordU"
            --short-name="DiiscordU"
            --author="DiiscordU"
            --icon="${CMAKE_CURRENT_SOURCE_DIR}/icon.png"
        COMMENT "Packing diiscordu.wuhb"
    )
else()
    message(WARNING "wuhbtool not found -- you'll get diiscordu.rpx but no .wuhb. Install the wiiu-dev group with pacman.")
endif()
