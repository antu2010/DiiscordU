#!/usr/bin/env bash
# Builds and runs DiiscordU's host-side tests with the system g++ (no Wii U toolchain needed).
# Everything that does not touch wut/GX2 is covered: gateway state machine, WebSocket framing, HTTP parsing, the Discord
# models/state, the M3E maths, and (when openssl + python3 are present) a full TLS + WebSocket round trip.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/../../src" && pwd)"
OUT="${OUT:-$HERE/build}"
mkdir -p "$OUT"
CXX="${CXX:-g++}"
CC="${CC:-gcc}"
INC="-I$HERE -I$SRC -I$SRC/net -I$SRC/vendor -I$SRC/vendor/mbedtls/include -I$SRC/vendor/mbedtls/library"
CXXFLAGS="-std=c++17 -O1 -g -Wall -Wextra -Wno-unused-parameter -pthread $INC -I$SRC/vendor/stb -DDCU_TLS_MBEDTLS"
status=0

# Static libraries, built once: the vendored Mbed TLS (and, below, the JSON layer).
if [ ! -f "$OUT/libvendor.a" ]; then
    echo "== building vendored libraries (once)"
    rm -f "$OUT"/v_*.o
    for f in "$SRC"/vendor/mbedtls/library/*.c; do
        $CC -O2 -w $INC -c "$f" -o "$OUT/v_$(basename "$f" .c).o" || status=1
    done
    ar rcs "$OUT/libvendor.a" "$OUT"/v_*.o
fi
# nlohmann/json is header-only; our non-throwing wrapper around it (util/json_safe) is built once, like the vendored libraries.
if [ ! -f "$OUT/libjson.a" ]; then
    echo "== building the JSON layer (once)"
    $CXX -std=c++17 -O2 -Wall -Wextra -I"$SRC" -I"$SRC/vendor" -I"$SRC/vendor/mbedtls/include" -c "$SRC/util/json_safe.cpp" -o "$OUT/j_json_safe.o" || status=1
    ar rcs "$OUT/libjson.a" "$OUT/j_json_safe.o"
fi
LIBS="$OUT/libjson.a $OUT/libvendor.a -lz"

# Opus (fixed point) and WebRTC's AECM for the voice engine tests: built once, like the others.
if [ ! -f "$OUT/libaudio.a" ]; then
    echo "== building Opus + AECM (once)"
    rm -f "$OUT"/a_*.o
    OP="$SRC/vendor/opus"
    OPINC="-I$OP -I$OP/include -I$OP/celt -I$OP/silk -I$OP/silk/fixed -I$OP/src"
    for d in celt silk silk/fixed src; do
        for f in "$OP"/$d/*.c; do
            $CC -O2 -w -DHAVE_CONFIG_H $OPINC -c "$f" -o "$OUT/a_$(echo "$d" | tr / _)_$(basename "$f" .c).o" || status=1
        done
    done
    AE="$SRC/vendor/webrtc-aecm"
    for f in $(find "$AE" -name '*.c'); do $CC -O2 -w -I"$AE" -c "$f" -o "$OUT/a_c_$(basename "$f" .c).o" || status=1; done
    for f in $(find "$AE" -name '*.cpp'); do $CXX -std=c++17 -O2 -w -I"$AE" -c "$f" -o "$OUT/a_x_$(basename "$f" .cpp).o" || status=1; done
    ar rcs "$OUT/libaudio.a" "$OUT"/a_*.o
fi

# DAVE: libdave + mlspp on Mbed TLS (exceptions and RTTI on, as on the console), for the VoiceClient / DaveSession tests.
if [ ! -f "$OUT/libdave.a" ]; then
    echo "== building DAVE / MLS (once)"
    rm -f "$OUT"/d_*.o
    DV="$SRC/vendor"
    DVINC="-I$DV/libdave/includes -I$DV/libdave/src -I$DV/mlspp/include -I$DV/mlspp/gen -I$DV/mlspp/hpke_src -I$DV/mbedtls/include"
    for f in "$DV"/mlspp/src/*.cpp "$DV"/mlspp/hpke_src/*.cpp "$DV"/libdave/src/*.cpp "$DV"/libdave/src/mls/*.cpp "$DV"/libdave/src/utils/*.cpp; do
        $CXX -std=c++17 -O1 -w -fexceptions -frtti -DWITH_MBEDTLS -DDCU_WIIU_ENTROPY $DVINC -I"$SRC" -c "$f" -o "$OUT/d_$(basename "$(dirname "$f")")_$(basename "$f" .cpp).o" 2>>"$OUT/dave_build.log" || status=1
    done
    ar rcs "$OUT/libdave.a" "$OUT"/d_*.o
fi
DAVE_FLAGS="-I$SRC/vendor/libdave/includes -I$SRC/vendor/libdave/src -I$SRC/vendor/mlspp/include -I$SRC/vendor/mlspp/gen -I$SRC/vendor/mlspp/hpke_src -fexceptions -frtti -DWITH_MBEDTLS"
AUDIO_FLAGS="-I$SRC/vendor/opus/include -I$SRC/vendor/webrtc-aecm"
AUDIO_LIBS="$OUT/libaudio.a"

want() { [ -z "${ONLY:-}" ] || case " $ONLY " in *" $1 "*) return 0 ;; *) return 1 ;; esac; }

run() { # name, sources...
    local name="$1"; shift
    want "$name" || return 0
    echo "== $name"
    if ! $CXX $CXXFLAGS "$@" -o "$OUT/$name" $LIBS 2>"$OUT/$name.build.log"; then
        echo "  BUILD FAILED (see $OUT/$name.build.log)"; head -30 "$OUT/$name.build.log"; status=1; return
    fi
    if ! "$OUT/$name"; then status=1; fi
}

NET="$SRC/net/ws_frame.cpp"
run test_ws_frame   "$HERE/test_ws_frame.cpp" $NET
run test_http       "$HERE/test_http.cpp" "$SRC/util/log.cpp" "$SRC/net/http.cpp" "$SRC/net/secure_conn.cpp" "$SRC/net/tcp.cpp" "$SRC/net/resolver.cpp" "$SRC/net/tls_conn.cpp" "$SRC/net/tls_roots.cpp" "$SRC/net/dns_client.cpp"
run test_resolver   "$HERE/test_resolver.cpp" "$SRC/net/resolver.cpp" "$SRC/net/dns_client.cpp" "$SRC/util/log.cpp"
run test_gateway    "$HERE/test_gateway.cpp" "$SRC/discord/gateway.cpp"
run test_m3e_core   "$HERE/test_m3e_core.cpp"
run test_theme_core "$HERE/test_theme_core.cpp"
run test_dns_client "$HERE/test_dns_client.cpp" "$SRC/net/dns_client.cpp"
run test_udp        "$HERE/test_udp.cpp" "$SRC/net/udp.cpp"
run_audio() { # like run, with the Opus/AECM flags and library
    local name="$1"; shift
    want "$name" || return 0
    echo "== $name"
    if ! $CXX $CXXFLAGS $AUDIO_FLAGS "$@" -o "$OUT/$name" $AUDIO_LIBS $LIBS 2>"$OUT/$name.build.log"; then
        echo "  BUILD FAILED (see $OUT/$name.build.log)"; head -30 "$OUT/$name.build.log"; status=1; return
    fi
    if ! "$OUT/$name"; then status=1; fi
}
run test_video "$HERE/test_video.cpp" "$SRC/voice/video.cpp" "$SRC/util/log.cpp"
run test_video_send "$HERE/test_video_send.cpp" "$SRC/voice/video_send.cpp" "$SRC/voice/video.cpp" "$SRC/voice/rtp.cpp" "$SRC/util/log.cpp"
# Compile the real Wii U camera backend against a tiny WUT API mock. This catches camera.rpl lifecycle/order
# regressions on a PC, without requiring the devkitPro toolchain or actual camera hardware.
if want test_camera_wiiu; then
    echo "== test_camera_wiiu"
    if $CXX $CXXFLAGS -D__WIIU__ -I"$HERE/fake_wut" "$HERE/test_camera_wiiu.cpp" "$SRC/platform/camera_wiiu.cpp" -o "$OUT/test_camera_wiiu" 2>"$OUT/test_camera_wiiu.build.log"; then
        "$OUT/test_camera_wiiu" || status=1
    else
        echo "  BUILD FAILED (see $OUT/test_camera_wiiu.build.log)"; head -30 "$OUT/test_camera_wiiu.build.log"; status=1
    fi
fi
run_audio test_engine "$HERE/test_engine.cpp" "$SRC/voice/engine.cpp" "$SRC/voice/echo_canceller.cpp" "$SRC/voice/rate_converter.cpp" "$SRC/util/log.cpp"
run_audio test_sfx "$HERE/test_sfx.cpp" "$SRC/voice/sfx.cpp" "$SRC/voice/sfx_player.cpp" "$SRC/voice/engine.cpp" "$SRC/voice/echo_canceller.cpp" "$SRC/voice/rate_converter.cpp" "$SRC/app/settings.cpp" "$SRC/util/led_pattern.cpp" "$SRC/discord/presence.cpp" "$SRC/util/log.cpp"
run_dave() { # the VoiceClient tests: Opus, AECM and DAVE on top of the normal flags
    local name="$1"; shift
    want "$name" || return 0
    echo "== $name"
    if ! $CXX $CXXFLAGS $AUDIO_FLAGS $DAVE_FLAGS "$@" -o "$OUT/$name" $OUT/libdave.a $AUDIO_LIBS $LIBS 2>"$OUT/$name.build.log"; then
        echo "  BUILD FAILED (see $OUT/$name.build.log)"; head -30 "$OUT/$name.build.log"; status=1; return
    fi
    if ! "$OUT/$name"; then status=1; fi
}
run_dave test_voice_client "$HERE/test_voice_client.cpp" "$SRC/voice/video.cpp" "$SRC/platform/video_wiiu.cpp" "$SRC/platform/camera_wiiu.cpp" "$SRC/platform/encoder_x264.cpp" "$SRC/voice/video_send.cpp" "$SRC/voice/voice_client.cpp" "$SRC/voice/dave_session.cpp" "$SRC/voice/engine.cpp" "$SRC/voice/echo_canceller.cpp" "$SRC/voice/rate_converter.cpp" "$SRC/voice/rtp.cpp" "$SRC/voice/voice_proto.cpp" "$SRC/util/log.cpp"
run_dave test_dave_video "$HERE/test_dave_video.cpp" "$SRC/voice/video.cpp" "$SRC/util/log.cpp"
run test_voice      "$HERE/test_voice.cpp" "$SRC/voice/rate_converter.cpp" "$SRC/voice/rtp.cpp" "$SRC/voice/voice_proto.cpp"
run test_emoji      "$HERE/test_emoji.cpp" "$SRC/discord/cdn.cpp" "$SRC/discord/presence.cpp"
LOGIC_SRC="$SRC/util/version.cpp $SRC/util/update_check.cpp $SRC/util/voice_plugin.cpp $SRC/ui/markdown.cpp $SRC/util/led_pattern.cpp $SRC/app/home_led.cpp $SRC/plugins/plugins.cpp $SRC/plugins/registry.cpp $SRC/plugins/builtin.cpp $SRC/app/settings.cpp $SRC/util/photo.cpp $SRC/util/shots.cpp $SRC/util/image_decode.cpp $SRC/app/image_cache.cpp $SRC/discord/gateway.cpp $(ls "$SRC"/discord/*.cpp "$SRC"/auth/*.cpp 2>/dev/null | grep -v gateway.cpp | tr '\n' ' ')"
NET_SRC="$SRC/util/log.cpp $SRC/net/http.cpp $SRC/net/ws_client.cpp $SRC/net/ws_frame.cpp $SRC/net/secure_conn.cpp $SRC/net/tcp.cpp $SRC/net/resolver.cpp $SRC/net/tls_conn.cpp $SRC/net/tls_roots.cpp $SRC/net/dns_client.cpp"
for name in test_markdown test_update test_led test_plugins test_model test_auth test_json_safe test_token_storage test_rate_limit; do
    [ -f "$HERE/$name.cpp" ] || continue
    run "$name" "$HERE/$name.cpp" $LOGIC_SRC $NET_SRC
done

if [ -f "$HERE/test_upload.cpp" ]; then
    run test_upload "$HERE/test_upload.cpp" "$SRC/app/photo_capture.cpp" "$SRC/voice/video.cpp" "$SRC/platform/camera_wiiu.cpp" $LOGIC_SRC $NET_SRC
fi

# The RPX format cannot hold thread-local storage (a .tbss/.tdata section fails the link on the console: "Unsupported
# relocation type"). Compile everything portable and make sure none of it has such a section.
if want tlscheck; then
echo "== no thread-local storage"
TLSDIR="$OUT/tlscheck"; rm -rf "$TLSDIR"; mkdir -p "$TLSDIR"
export CXX CC TLSDIR CXXFLAGS INC SRC
{ find "$SRC" -name '*.cpp' -not -path "$SRC/vendor/*" -not -path "$SRC/main.cpp" -not -path "$SRC/ui/gfx.cpp" -not -path "$SRC/platform/*" | sort
  ls "$SRC"/vendor/imgui/imgui.cpp "$SRC"/vendor/imgui/imgui_draw.cpp "$SRC"/vendor/imgui/imgui_tables.cpp "$SRC"/vendor/imgui/imgui_widgets.cpp
  ls "$SRC"/vendor/mbedtls/library/*.c; } > "$TLSDIR/list.txt"
JOBS="$(nproc 2>/dev/null || echo 2)"
xargs -P "$JOBS" -I{} sh -c 'f="{}"; o="$TLSDIR/$(echo "$f" | tr "/" "_").o"; case "$f" in *.c) $CC -O1 -w $INC -c "$f" -o "$o" ;; *) $CXX $CXXFLAGS -I"$SRC/vendor/imgui" -O1 -c "$f" -o "$o" 2>/dev/null ;; esac || echo "  could not compile $f"' < "$TLSDIR/list.txt"
tls_bad=0
for o in "$TLSDIR"/*.o; do
    if readelf -S "$o" 2>/dev/null | grep -q -E '\.tbss|\.tdata'; then echo "  THREAD-LOCAL STORAGE in $o"; tls_bad=1; fi
done
if [ $tls_bad -eq 0 ]; then echo "  none found ($(ls "$TLSDIR"/*.o | wc -l) files checked)"; else status=1; fi
fi

# The Wii U's CPU is 32-bit PowerPC: it has no 64-bit atomic instructions, so a std::atomic wider than 32 bits makes GCC call
# libatomic's __atomic_load_8 / __atomic_store_8, which devkitPPC does not link ("undefined reference" at the very last step of
# the console build, invisible on a PC where such atomics are native). Guard such values with a mutex instead.
if want atomics; then
echo "== no 64-bit atomics"
BAD="$(grep -rnE 'std::atomic<[[:space:]]*(long long|unsigned long long|int64_t|uint64_t|intmax_t|uintmax_t|double|long double|time_t)|std::atomic_(llong|ullong)' "$SRC" --include='*.h' --include='*.cpp' | grep -v "$SRC/vendor/" | grep -vE '^[^:]+:[0-9]+:[[:space:]]*//' || true)"
if [ -n "$BAD" ]; then echo "  64-BIT ATOMIC FOUND (does not link on the console):"; echo "$BAD" | sed 's/^/    /'; status=1; else echo "  none found"; fi
fi

# QR encoder (decoded back with OpenCV when it is installed) and the RSA used by QR login (checked against `cryptography`).
run test_qr "$HERE/test_qr.cpp" "$SRC/auth/qr_code.cpp" 
if [ -x "$OUT/test_qr" ] && python3 -c "import cv2, numpy" 2>/dev/null; then
    "$OUT/test_qr" "$OUT/qr_cases.txt" >/dev/null && python3 "$HERE/qr_verify.py" "$OUT/qr_cases.txt" || status=1
else
    echo "== qr_verify: skipped (needs python3 with opencv-python and numpy)"
fi
run_rsa_sources="$HERE/test_rsa.cpp $SRC/auth/rsa_oaep.cpp $SRC/auth/qr_default_key.cpp $SRC/net/ws_frame.cpp $SRC/net/tls_conn.cpp $SRC/net/tls_roots.cpp"
echo "== test_rsa"
if $CXX $CXXFLAGS $run_rsa_sources -o "$OUT/test_rsa" $LIBS 2>"$OUT/test_rsa.build.log"; then
    if python3 -c "import cryptography" 2>/dev/null; then
        RW="$OUT/rsawork"; rm -rf "$RW"; mkdir -p "$RW"
        "$OUT/test_rsa" gen "$RW" && python3 "$HERE/rsa_check.py" "$RW" && "$OUT/test_rsa" check "$RW" || status=1
    else
        echo "  skipped (needs python3 with cryptography)"
    fi
else
    echo "  BUILD FAILED (see $OUT/test_rsa.build.log)"; grep -E "error|undefined" "$OUT/test_rsa.build.log" | head; status=1
fi

# The screens, rendered through Dear ImGui and a software rasteriser. DCU_UI_PREVIEW=<dir> also writes PPM images.
# Settings > Voice in Games: plugin renames and the AudioBridge download, on a temporary folder
run test_voice_plugin "$HERE/test_voice_plugin.cpp" "$SRC/util/voice_plugin.cpp"

if [ -f "$HERE/test_ui.cpp" ] && want test_ui; then
    echo "== test_ui"
    IMGUI="$SRC/vendor/imgui"
    FONT="$(ls /usr/share/fonts/truetype/dejavu/DejaVuSans.ttf /usr/share/fonts/opentype/inter/Inter-Regular.otf 2>/dev/null | head -1)"
    if [ ! -f "$OUT/libimgui.a" ]; then
        for f in "$IMGUI"/imgui.cpp "$IMGUI"/imgui_draw.cpp "$IMGUI"/imgui_tables.cpp "$IMGUI"/imgui_widgets.cpp; do
            $CXX -std=c++17 -O1 -w -I"$IMGUI" -c "$f" -o "$OUT/i_$(basename "$f" .cpp).o" || status=1
        done
        ar rcs "$OUT/libimgui.a" "$OUT"/i_*.o
    fi
    if $CXX $CXXFLAGS -I"$IMGUI" "$HERE/test_ui.cpp" "$SRC"/ui/app_ui.cpp "$SRC"/ui/desktop_ui.cpp "$SRC"/ui/settings_ui.cpp "$SRC"/ui/tv_ui.cpp "$SRC"/ui/call_ui.cpp "$SRC"/ui/theme_ui.cpp "$SRC"/ui/led_ui.cpp "$SRC"/util/version.cpp "$SRC"/util/led_pattern.cpp "$SRC"/app/home_led.cpp  "$SRC"/ui/profile_ui.cpp "$SRC"/ui/attach_ui.cpp "$SRC"/ui/dsn.cpp "$SRC"/ui/markdown.cpp "$SRC"/ui/fonts.cpp "$SRC"/auth/qr_code.cpp "$SRC"/util/log.cpp "$SRC"/discord/state.cpp "$SRC"/discord/parse.cpp "$SRC"/discord/cdn.cpp "$SRC"/discord/emoji_data.cpp "$SRC"/discord/presence.cpp "$SRC"/plugins/plugins.cpp "$SRC"/plugins/registry.cpp "$SRC"/plugins/builtin.cpp "$SRC"/app/settings.cpp \
            -o "$OUT/test_ui" "$OUT/libimgui.a" $LIBS 2>"$OUT/test_ui.build.log"; then
        mkdir -p "${DCU_UI_PREVIEW:-/dev/null}" 2>/dev/null
        "$OUT/test_ui" $FONT || status=1
    else
        echo "  BUILD FAILED (see $OUT/test_ui.build.log)"; grep -E "error" "$OUT/test_ui.build.log" | head -20; status=1
    fi
fi

# Full TLS + WebSocket round trip (needs openssl and python3).
if [ -f "$HERE/test_tls_ws.cpp" ] && { want test_tls_ws || want test_images || want test_app || want test_remote_auth; }; then
    if command -v openssl >/dev/null && command -v python3 >/dev/null; then
        echo "== test_tls_ws"
        W="$OUT/tlswork"; rm -rf "$W"; mkdir -p "$W"
        if { want test_tls_ws && $CXX $CXXFLAGS "$HERE/test_tls_ws.cpp" $LOGIC_SRC $NET_SRC -o "$OUT/test_tls_ws" $LIBS 2>"$OUT/test_tls_ws.build.log"; } || ! want test_tls_ws; then
            python3 "$HERE/tls_ws_server.py" "$W" 2>"$W/server.log" & SPID=$!
            for _ in $(seq 1 100); do [ -s "$W/port" ] && break; sleep 0.1; done
            if [ -s "$W/port" ]; then
                want test_tls_ws && { "$OUT/test_tls_ws" "$W" || status=1; }
                if [ -f "$HERE/test_remote_auth.cpp" ] && want test_remote_auth && python3 -c "import cryptography" 2>/dev/null; then
                    echo "== test_remote_auth"
                    if $CXX $CXXFLAGS "$HERE/test_remote_auth.cpp" $LOGIC_SRC $NET_SRC -o "$OUT/test_remote_auth" $LIBS 2>"$OUT/test_remote_auth.build.log"; then
                        "$OUT/test_remote_auth" "$W" || status=1
                    else
                        echo "  BUILD FAILED (see $OUT/test_remote_auth.build.log)"; grep -E "error|undefined" "$OUT/test_remote_auth.build.log" | head -20; status=1
                    fi
                fi
                if [ -f "$HERE/test_images.cpp" ] && want test_images; then
                    echo "== test_images"
                    if $CXX $CXXFLAGS "$HERE/test_images.cpp" "$SRC/app/image_cache.cpp" "$SRC/util/version.cpp" "$SRC/util/image_decode.cpp" $NET_SRC -o "$OUT/test_images" $LIBS 2>"$OUT/test_images.build.log"; then
                        "$OUT/test_images" "$W" || status=1
                    else
                        echo "  BUILD FAILED (see $OUT/test_images.build.log)"; grep -E "error|undefined" "$OUT/test_images.build.log" | head -20; status=1
                    fi
                fi
                if [ -f "$HERE/test_app.cpp" ] && want test_app; then
                    echo "== test_app"
                    if $CXX $CXXFLAGS $AUDIO_FLAGS $DAVE_FLAGS "$HERE/test_app.cpp" "$SRC/app/app.cpp" "$SRC/app/photo_capture.cpp" $LOGIC_SRC $NET_SRC "$SRC/net/udp.cpp" "$SRC/platform/audio_wiiu.cpp" "$SRC/platform/sfx_wiiu.cpp" "$SRC/platform/video_wiiu.cpp" "$SRC/platform/camera_wiiu.cpp" "$SRC/platform/encoder_x264.cpp" "$SRC"/voice/{sfx,sfx_player,video,video_send}.cpp "$SRC"/voice/{voice_client,dave_session,engine,echo_canceller,rate_converter,rtp,voice_proto}.cpp -o "$OUT/test_app" "$OUT/libdave.a" $AUDIO_LIBS $LIBS 2>"$OUT/test_app.build.log"; then
                        "$OUT/test_app" "$W" || status=1
                    else
                        echo "  BUILD FAILED (see $OUT/test_app.build.log)"; grep -E "error|undefined" "$OUT/test_app.build.log" | head -20; status=1
                    fi
                fi
            else echo "  server did not start"; cat "$W/server.log"; status=1; fi
            kill $SPID 2>/dev/null; wait $SPID 2>/dev/null
        else
            echo "  BUILD FAILED (see $OUT/test_tls_ws.build.log)"; head -30 "$OUT/test_tls_ws.build.log"; status=1
        fi
    else
        echo "== test_tls_ws: skipped (needs openssl and python3)"
    fi
fi
exit $status
