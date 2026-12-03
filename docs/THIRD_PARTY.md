# Third-party code and data in DiiscordU

| What | Where | Licence |
|---|---|---|
| Dear ImGui + GX2 backend | `src/vendor/imgui` | MIT |
| Mbed TLS (trimmed TLS 1.2 client; RSA key generation + OAEP enabled for QR sign-in) | `src/vendor/mbedtls` | Apache-2.0 |
| nlohmann/json 3.11.3 | `src/vendor/nlohmann` | MIT |
| stb_image | `src/vendor/stb` | public domain / MIT |
| DejaVu Sans, **subset and renamed "DiiscordU Symbols"** (fallback glyphs: accents, Greek, Cyrillic, arrows, symbols, dingbats) | `assets/DiiscordU-Symbols.ttf`, embedded as `src/ui/font_symbols.inc` | Bitstream Vera / DejaVu licence: free to use, embed and redistribute; a modified font must not keep the "Bitstream" or "Vera" names, hence the rename. Full text: `docs/DejaVu-LICENSE.txt`. Rebuild with `tools/make_font.py`. |
| Ufin (UI / network foundation, same author) | throughout | the author's own |
| Opus 1.4 (fixed-point build) | `src/vendor/opus` (copied from TriCord's `library/`, ARM asm switches removed) | BSD-3-Clause, see `src/vendor/opus/COPYING` |
| WebRTC AECM (echo canceller) | `src/vendor/webrtc-aecm` (from TriCord's `library/`) | BSD-3-Clause (WebRTC), see its `LICENSE` |
| libdave (Discord's DAVE end-to-end encryption) | `src/vendor/libdave` (from TriCord's `library/`) | MIT, see its `LICENSE` |
| mlspp (MLS) with its bundled HPKE | `src/vendor/mlspp` (from TriCord's `library/`; ChaCha20-Poly1305 paths switched off, entropy hooked to the TLS generator) | BSD-2-Clause, see its `LICENSE` |
| **TriCord: `src/voice/dave_session.{h,cpp}`** | adapted from TriCord's `dave_session` (namespace, logging and includes changed; the logic is TriCord's) | **GPL-3.0. This is the one place TriCord's own code is in DiiscordU: it has to be rewritten from scratch or DiiscordU has to be distributed under GPL-3.0-compatible terms. Decide before publishing.** |
| x264 (optional: software H.264 encoder for sending the GamePad camera) | not vendored: `$DEVKITPRO/portlibs/ppc`, built from [Maschell/x264](https://github.com/Maschell/x264) with its `wiiu.sh`; used by `src/platform/encoder_x264.cpp` only when CMake finds it | **GPL-2.0-or-later.** A binary linked with it has to be distributed under GPL terms (DiiscordU already carries GPL-3.0 code, see the TriCord row, so GPL-3.0 covers both). Leave x264 out and the camera button is simply not offered. |
| TriCord (everything else) | read as a reference for Discord's voice protocol; the rest of `src/voice` is new code | GPL-3.0 |
