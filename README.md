# DiiscordU

A Discord client for the Nintendo Wii U.

* **GamePad** is a desktop-style Discord: server rail, channel list (voice channels show who is in them), the chat with quick replies and the composer, your voice panel and your own panel at the bottom left. Calls and message banners appear on it.
* **TV** has three modes: the open channel's **messages**, the **call** (everybody as cards, the speaker lit, cameras playing inside their cards) and the **stream** stage (somebody's shared screen). The - button, or the TV chip in the chat header, switches; the TV also follows the call and the stream by itself.
* Dear ImGui on GX2, drawn in Material 3 Expressive (palette, cookie shapes, springs and the focus pill come from Ufin).
* Its own TLS 1.2 (Mbed TLS, vendored) and DNS, its own HTTPS and WebSocket clients: nothing from the console's system TLS.

> **Use a throw-away account.** Signing in with a user token / email is what third-party clients like this do, and it is
> against Discord's Terms of Service. Accounts can get flagged. Do not use one you care about.

## Build (WSL2, the same environment as Ufin)

```
sudo dkp-pacman -S wiiu-dev ppc-zlib wiiu-sdl2   # wut, wuhbtool, zlib, SDL2 (call audio)
export DEVKITPRO=/opt/devkitpro DEVKITPPC=/opt/devkitpro/devkitPPC
mkdir build && cd build
cmake ..          # the toolchain file is set inside CMakeLists.txt, like Ufin's
make -j4          # Release (-O2) by default: -DCMAKE_BUILD_TYPE=Debug for an unoptimised build
../tools/check_wiiu_build.sh   # no thread_local anywhere (the RPX format cannot hold it)
```

You get `diiscordu.rpx` and, if `wuhbtool` is found, `diiscordu.wuhb` (Aroma menu).
The first build is where I most expect small compile errors: **the Wii U half (`main.cpp`, `ui/gfx.cpp`,
`util/thread.h`, `platform/*`) was written from Ufin's working code but could not be compiled in the sandbox I wrote it in.**
Paste me the first errors and I will fix them.

## First run

1. Start the app. With nothing saved you land on the sign-in screen.
2. **QR code** (recommended, and the way around Discord's captcha): a QR code appears on both screens. On your phone:
   Discord, Settings, *Scan QR Code*, scan it, confirm. A code that nobody scans is renewed by itself. Discord's QR login
   needs an RSA key; the app ships with one (generating a 2048-bit key on the console was the step that crashed it, and the key
   only protects exchanges inside Discord's own TLS connection, see `tools/make_qr_key.py`). To use a key of your own, put a
   PKCS#1 DER private key at `sd:/wiiu/apps/DiiscordU/qr_key.der`.
3. **Token**: opens the Wii U keyboard. Or drop a file called `token.txt` into `sd:/wiiu/apps/DiiscordU/` before
   starting: it is picked up and deleted (the same trick as TriCord).
4. **Email and password**: also asks for the 6-digit code if the account has an authenticator app. Discord often answers
   with a captcha for this method, which a console cannot show: DiiscordU then tells you to use the QR code instead.
5. The account is saved to `sd:/wiiu/apps/DiiscordU/accounts.json` and used automatically next time.

## Controls

| | |
|---|---|
| D-pad / left stick | up / down move inside the focused column; left / right move between the server rail, the channel list and the messages |
| A | rail: into the channels; channel list: open a text channel, **join** a voice channel; messages: with a message selected, its action sheet (reply, react, edit, delete, view picture) |
| B | back one column, or close whatever is open (an overlay, a reply/edit in progress, Settings) |
| X | type a message (Wii U keyboard); replying or editing changes what it sends |
| Y | during a call: the **volume mixer** (volume and mute for each person, only for you) |
| R (in the channel lists) | during a call: the **call on the GamePad** (see below; its **Watch** button opens the panel where you choose whose camera and which stream the TV shows). Outside a call: **jump to the first unread** channel of this server and its first unread message |
| L (lists, or messages with nothing selected) | **mark as read**: the open server (or all your DMs on Home) |
| R (messages with nothing selected) | **jump to the first unread message** of the open channel |
| L / R | with a message selected: quick ❤️ reaction / emoji picker |
| right stick, ZL / ZR | scroll messages (a page) |
| - | switch the TV between messages, the call and the stream stage |
| + | Settings |
| L + R together | answer a ringing call, hang up, or call the open DM |
| touch | everything on screen: servers, channels, the quick-reply chips, the voice panel (hang up, Go Live, mixer), mic / headphones / settings in your panel, the banners. In the chat: tap a message (select), a picture (open it), a reaction (toggle it); double-tap for a quick ❤️; long-press for the action sheet; swipe a message right to reply; drag to scroll |

Reaching the top of the loaded messages loads older ones automatically. Typing indicators and small unread dots (on channels, DMs and server icons) reflect what the server reports; DiiscordU can only signal "is typing" once when the keyboard opens, since it has no way to see individual keystrokes.

### Unread badges, mentions, jump to unread

Server icons show a red **mention counter** when somebody pinged you there (a mention, @everyone / @here, or any DM message) and a small white mark when there is only unread chatter; Home counts your unread DMs. In the channel list an unread channel is bold with an accent tick, a channel with pings carries a red pill with the number, and muted channels (or channels in a muted category or server, taken from your Discord notification settings) stay quiet unless they ping you. Opening a channel puts a red **NEW** line above the first message you had not read, and a *Jump to first unread* pill appears when that line is off screen (tap it, or press R). L marks the whole server read. Reading is also told to Discord, so the badges clear on your other devices; **Settings > Notifications > Mark as read on Discord** turns that off (the badges then only clear on the console).

### The call on the GamePad

During a call, the expand button in the voice panel (or R in the channel lists) shows the same people-as-cards view the TV has, full screen on the GamePad, with mic, headphones, camera, mixer and hang-up under it. **Tap a person or a stream to focus on them**, like Discord's spotlight: they fill the screen and the others become a strip you can tap to switch (or D-pad + A); tap the big picture, or press B, to go back to everybody. Focusing a camera starts watching it and focusing a stream connects to it; both stop again when you leave them (unless you had chosen them in Watch). X mutes, L deafens, Y opens the mixer, R the Watch panel, B closes the view (the call goes on).

### Appearance (Settings > Appearance)

* **Theme**: Dark, **OLED black** (true black for the screen and the rail) or **Light**. All of the rest works in each of them.
* **Accent gradient**: ten presets (Blurple, Aurora, Sunset, Ocean, Neon, Sakura, Ember, Forest, Lavender, Midnight), or pick your own **accent colour** and **gradient end colour** with the colour picker (hue / saturation / brightness sliders, quick colours, or type a `#RRGGBB`). *Use the gradient* off gives a flat accent. The gradient shows on the selected server, the header lines, the send button, switches and sliders, the *Jump to first unread* pill and more.
* **Background picture**: put png / jpg / bmp files in `sd:/wiiu/apps/DiiscordU/backgrounds/` and choose one (left / right). *Picture opacity* sets how strongly it shows; *Panel opacity* how solid the rail, sidebar and chat stay over it. **Glass panels** turns the three columns into rounded, translucent cards with a thin light edge floating over the picture (inspired by the Clear Vision look on desktop Discord; the console has no blur, so it is transparency and gradients).
* **Interface colours**: background, server rail, channel sidebar, chat area, cards and fields, text, secondary text, online green and danger red can each be changed (or put back to the default). Everything is saved in `settings.json` and applies at once.

### Pictures, reactions and the emoji picker

Tap, or press A with a message selected, to open its action sheet: **Reply**, **Add a reaction**, **View picture** (if it has one), and, for your own messages, **Edit** and **Delete** (with a confirmation step). The emoji picker has a *Recent* tab, the usual categories, and the current server's own emoji when applicable. Unicode emoji are pictures fetched from a [Twemoji](https://github.com/jdecked/twemoji) mirror (there is no colour-emoji font for the console); custom server emoji come straight from Discord's CDN. Tapping a picture — an attachment, an embed's image, or a GIF — opens it full-screen, with ZL/ZR to zoom and L/R (or a swipe) to move between every picture in the channel.

## Files DiiscordU uses on the SD card (`sd:/wiiu/apps/DiiscordU/`)

| file | what it does |
|---|---|
| `accounts.json` | saved sign-ins (plain text, see the gaps list) |
| `backgrounds/` | pictures you can use as the background (Settings > Appearance) |
| `token.txt` | drop a token in here, it is imported and deleted |
| `diiscordu-log.txt` | the log (on by default; **Settings > Advanced > SD log** or a `nolog` file turns it off) |
| `ringtone.wav` / `ringtone.mp3` | optional: the incoming-call ringtone (WAV or MP3, up to 20 s, loops). Without it a built-in melody is used |
| `notification.wav` / `notification.mp3` | optional: the message "ding" (up to 8 s). Without it a built-in ding is used |
| `nolog` | empty file: no SD log |
| `cjk` | empty file: also load the console's Chinese and Korean fonts (off by default, see below) |
| `dns_system` | written by the app: this network drops public DNS, so the console's own resolver goes first |
| `qr_key.der` | optional: your own RSA key for QR sign-in instead of the built-in one |

## Pictures and text

* **Avatars and server icons** are real pictures (Discord's PNGs at the size they are drawn; users without one get Discord's default
  avatar). Until a picture arrives the coloured initial is shown.
* **Attachments** that are images are shown inline (scaled to fit); **embeds** are drawn as cards (colour bar, provider, title,
  description, fields, thumbnail or picture, footer), and a GIF or image link is shown as the picture alone (GIFs show their first
  frame with a "GIF" badge, they do not animate). A picture that cannot load shows a placeholder with its file name.
* Only what is on screen is downloaded, newest first, over **one kept-alive connection** (one TLS handshake, not one per picture),
  decoded on a worker thread, and kept in a capped cache (160 pictures / 24 MB; the oldest unused go first).
* **Characters**: the console's own font first, then an embedded symbols font (accents, Greek, Cyrillic, arrows, stars, hearts,
  dingbats), then (only if you create the `cjk` file) the console's Chinese / Korean shared fonts. Colour emoji are not in any of those, so **emoji are drawn as pictures** (Twemoji, fetched like avatars) wherever they appear: messages, names, reactions, the picker, embeds; the slot stays empty for a moment until the picture has arrived.

## When something does not work: the log

DiiscordU writes a log to `sd:/wiiu/apps/DiiscordU/diiscordu-log.txt` (on by default for now; **Settings > Advanced > SD log** switches it
off, which creates an empty `nolog` file next to it). Every line has the seconds since start, so a hang shows up as the
stage that took forever. It records the console clock first (a wrong date is the classic reason TLS fails), then every
stage: DNS lookup and the address it gave, TCP connect, the TLS handshake (with the exact error when it fails), each HTTPS
request with status and time, the websocket upgrade, gateway state changes, sign-in steps, the QR steps, and every error
the app shows you. Send me that file when something misbehaves on the console.

Lines worth knowing when the console freezes (the log flushes every line, so the last one is the answer):

* `gfx tick N: ...` before and after every GX2 call for the first 8 frames: the last one names the call that never returned.
* `ImGui ASSERT FAILED: ...` or `gx2 backend: ...`: ImGui or the GX2 backend caught a problem (a missing texture, a failed
  allocation) that would otherwise have been a silent GPU hang. The console build keeps these checks on even though it is optimised.
* `alive: main loop` / `alive: gateway thread`: still running (so a stopped log with these still coming is not a freeze).
* `dns:`, `tcp:`, `tls:`, `http:`, `image: fetching`: each is written *before* the step, so a stall shows what it was waiting for.

## Tests (run on a PC, no console needed)

```
bash tests/host/run_tests.sh                 # ~3,600 checks
DCU_UI_PREVIEW=/tmp/shots bash tests/host/run_tests.sh   # also writes every screen as a .ppm image
```

They cover the gateway state machine, WebSocket framing (RFC 6455 vectors), HTTP parsing, the Discord models and state,
the QR encoder (every code decoded back with OpenCV, versions 1-10, both levels), the RSA used by QR login (checked against
Python's `cryptography`: our hand-written key encodings are accepted and OAEP interoperates),
the account store, the M3E maths, the screens (rendered through ImGui and a software rasteriser, with navigation and
touch), and, if `openssl` and `python3` exist, **full round trips over real TLS 1.2** against a throw-away server that
speaks HTTPS, a Discord-style zlib-stream gateway and a fake QR-login service (sign-in with 2FA, QR sign-in from key
generation to a working session, a 1,500-guild READY, messages, sending with a rate limit, the whole `App` with its threads). What they cannot cover: anything that needs a console or Discord itself.

## Discord presence: the console icon

DiiscordU shows up on your Discord profile the way an Xbox or a PlayStation does: **just the little console icon next to your
status**, no "Playing ..." line. Discord draws that icon for a session that identifies itself as an "embedded" client, so
DiiscordU sends `browser: "Discord Embedded"` with `os` / `device` set to `Xbox` in IDENTIFY (nothing is sent as an activity).
Discord has no Nintendo value, so you borrow Xbox's or PlayStation's icon: put `"console": "playstation"` in
`sd:/wiiu/apps/DiiscordU/settings.json` for the PlayStation one (default `"xbox"`). **Settings > My Account > console icon** turns it off; the
icon is part of the connection handshake, so flipping it connects again. (`presence_app_id` from older versions is ignored.)
This is not a documented feature: it relies on how Discord's own console apps identify themselves, so it can stop working.

## Voice calls

DM, group and server voice calls, voice only. **While a call runs, the TV shows the call** (who is in it, who is speaking, the timer,
whether the end-to-end encryption is up) **and the GamePad keeps the Discord screen with a "Voice Connected" panel** under the channel
list: hang up, Go Live (not possible on the console yet: the button says so), and the volume mixer.

* Start a call: open a DM and touch **Call** in its header, or press **L + R** together. Join a server's voice channel by selecting it
  in the channel list (voice channels list who is in them). L + R also answers a ringing call and hangs up the current one.
* Someone calls you: a banner with **A Accept / B Decline** appears on the GamePad and the ringtone plays.
* A message that is for you (a DM, a mention or a reply, in a channel you are not looking at) shows a banner with **A Open / B Dismiss**
  and plays the notification sound. **Settings > Notifications** turns each of these off and sets the sound volume.
* The mixer (Y, or the button in the voice panel) sets the volume of each person from 0 to 200 % and can mute them for you. It is
  remembered per person. **Settings > Voice & Video** has the microphone level, the output level and echo cancellation.
* **Video.** Cameras and Go Live streams are received (never sent: the console has no camera or encoder for it). The TV plays a camera inside
  that person's card and a stream on the stage; the GamePad's **Watch** panel (the TV button in the voice panel, or R) lists who has a
  camera on and who is streaming. Tap a person to watch their camera (up to three at once), tap a stream to watch it (one at a time: the
  console decodes H.264 in hardware and has one decoder to spare per picture). Pictures are shrunk by a whole factor to at most 640
  wide before they are drawn (the CPU converts them). **Settings > Voice & Video > Show video in calls** turns all of it off.
  **How it works:** a camera comes over the call's own connection (voice opcode 12 says who has one, opcode 15 asks for it). A stream
  needs a second voice connection to the stream's own server (gateway opcode 20, then STREAM_CREATE and STREAM_SERVER_UPDATE tell
  where), which `VoiceClient` runs in a receive-only "stream mode". The video is H.264 in RTP, rebuilt into whole frames, decrypted
  (DAVE), decoded by the console's `h264.rpl` the way Ufin does it, and shown through a texture that is updated every frame.
  Lost packets are asked for again (RTCP NACK) and come back as RTX retransmissions; a frame that cannot be completed in 300 ms is
  given up on and a keyframe is requested. Frame rebuilding and DAVE decryption run on each camera's own thread, not on the thread that
  reads the UDP socket, and the socket asks for a 256 KB receive buffer: video arrives in bursts and the Wii U's Wi-Fi is the weak link.
  **Not verified against a real Discord server or on a console**: the stream connection (its ids and DAVE group) follows what is known
  of the protocol and may need a log from a real stream to get right, and the decoder is Ufin's working sequence but untried here.
  Both write `[Video]` / `[Stream]` lines to the log. Everything around them (frame rebuilding from real x264 streams, loss and
  reordering, the YUV conversion against ffmpeg, DAVE video frames, the messages) is tested.
* Server voice channels are new and have not been tried against a real server yet; DM calls have.

How it is built (all in `src/voice/`):

| Part | What it does |
|---|---|
| `voice_client.*` | the call: voice WebSocket, UDP, heartbeats, DAVE messages; two threads (control, media) |
| `engine.*` | the audio engine: mic to Opus frames, received frames to mixed stereo PCM. No sockets, no threads |
| `rtp.*`, `voice_proto.*` | Discord's wire formats (AES-256-GCM RTP, IP discovery, the JSON opcodes), pure functions |
| `dave_session.*`, `src/vendor/{libdave,mlspp}` | end-to-end encryption (DAVE/MLS), required by Discord for all calls since March 2026 |
| `jitter.h`, `rate_converter.*`, `ring.h`, `echo_canceller.*` | per-speaker reordering buffer, sample-rate conversion, lock-free rings, WebRTC's AECM |
| `platform/audio_wiiu.cpp` | the GamePad microphone (`mic.rpl`) and the speakers (SDL2 audio on AX), as in Ufin |
| `video.*`, `platform/video_wiiu.cpp` | video: H.264 over RTP (RFC 6184) rebuilt into frames with loss / reorder handling, SPS parsing, NV12 to RGBA, the `Receiver` with its decode thread; the Wii U decoder is `h264.rpl` driven as in Ufin's patched `h264_wiiu` |
| `sfx.*`, `sfx_player.*`, `platform/sfx_wiiu.cpp` | the ringtone and the notification ding: WAV and MP3 decoders (minimp3, public domain), built-in fallback sounds, a mixer; outside a call they play on their own SDL device, during a call they are mixed into the call's speakers (`Engine::setExtraMix`) |

**Memory.** The engine is one object allocated once for the life of the app; inside it are fixed arrays for the rings, the Opus
encoder and 8 decoders (Opus runs on caller-supplied memory, so it never mallocs), the jitter buffers and every scratch buffer. Nothing
on the audio path allocates, so a call of any length cannot leak or fragment. `tests/host/test_engine.cpp` runs five simulated minutes
and checks that heap use does not move by a single byte. (The DAVE key exchange does allocate, but only when someone joins or leaves,
and it frees what it takes.)

**Audio format.** The mic is converted to 16 kHz mono, echo-cancelled and encoded with Opus at 16 kHz (wideband voice); Discord's RTP
clock still counts 48 kHz, so every packet advances the timestamp by 960. Playback is decoded at 48 kHz and mixed to stereo. The mic's
real sample rate is **measured at the start of a call** (1.2 s, logged as `[Audio] mic rate measured`), not assumed.

**Things that could not be checked off the console** (the first call will tell; the log says `[Audio] ...` / `[Voice] ...`):
* `mic.rpl`'s `MICStatus` fields: whether `bufferPos` is where the unread data starts or where the hardware writes. If the first call
  stutters or sounds old, flip `kBufferPosIsWriteHead` in `platform/audio_wiiu.cpp`.
* The echo canceller only works when told roughly how long speaker output takes to reach the mic (`setDeviceLatencyMs`, currently a
  guess of ~85 ms plus the live buffer). With a wrong value it does nothing (tested: right value 12.4 -> 0.6 on the mic meter, wrong value no change).
* SDL2 audio next to the GX2 renderer (Ufin does the same), and the default thread stack sizes for Opus and MLS (512 / 768 KB are requested).
* Whether a session identified as "console" (see the previous section) is allowed to start DM calls; if calls misbehave, turn the console icon off.

## Where things are

```
src/main.cpp          start-up and the main loop
src/app/              App: threads, sign-in flows, session, REST jobs; implements ui::Host
src/discord/          gateway (state machine), api (REST), parse (JSON -> model), state (what we know), model
src/net/              tcp, tls_conn (Mbed TLS), dns_client, http, ws_frame + ws_client, transport (interface)
src/auth/             account file, token.txt import
src/ui/               dsn (the M3E draw layer), app_ui (input + the message list), desktop_ui (the GamePad), tv_ui (the TV's three modes), settings_ui (Settings, the mixer), call_ui (the call on the GamePad), theme / theme_ui (the look and Settings > Appearance), gfx (GX2 + ImGui), m3e_core / theme_core (maths)
src/platform/         input, keyboard (swkbd), gpu_image, log   (lifted from Ufin)
src/util/             thread (OSCreateThread on the console, std::thread on a PC)
tests/host/           everything above, runnable on a PC
```

## Known gaps (honest list)

* **QR login is not confirmed against the real service yet.** The first version was refused by Discord (close code 4002):
  the nonce proof must be the decrypted nonce in base64url, not a hash of it (fixed, and the app now also checks that the
  fingerprint Discord returns matches our key's). It has since only run against my fake of the service, which now follows
  the behaviour seen in TriCord's working code. If the real service still refuses, the log shows the code and the stage.
* **Host names**: on a real console the app learns which way of resolving names works on your network. The built-in public-DNS
  client is the only one that works on Cemu, but many home networks drop those queries (each lookup then waited 6 s); the app
  tries it once, switches to the console's own resolver, remembers that (`dns_system`), and caches answers for ten minutes.
* **Not tried on a real console or against real Discord yet.** Things only that can tell: TLS to `discord.com`,
  `gateway.discord.gg` and `cdn.discordapp.com` (Cloudflare certificate chains; the roots are Ufin's list, extend with
  `tools/make_roots.py` if a handshake reports an unknown issuer), whether Discord accepts the identify / headers this sends,
  memory use with a very large READY.
* Tokens are stored encrypted (AES-256-GCM, key = SHA-256 of salt + the console OTP via libmocha) in `sd:/diiscordu/auth.dat`, outside `sd:/wiiu/`. This stops a shared/zipped SD card from leaking them, not other homebrew running on the same console. If the OTP cannot be read, the token stays in RAM for the session unless you opt in to plain text in Settings. Keep `sd:/otp.bin` off the SD card (a boot warning tells you if it is there). An old plain `accounts.json` is migrated and wiped.
* REST calls go through a client-side rate-limit manager (per-bucket queue, global limit, strict 429 handling); long waits are reported as "try again in N s".
* No markdown formatting. Custom server emoji typed inside message text still show as `:name:` (only reactions and the picker draw them as pictures).
* Channel permissions are not computed: channels you cannot read may be listed (opening one shows "Missing Access").
* Threads, forums and voice are not shown. SMS two-factor is not implemented (use QR or a token for those accounts).
* A READY with many servers is parsed in one go (nlohmann/json): fine for a normal account, heavy for one in hundreds of servers.

## Credits and licences

* UI / networking foundation lifted from **Ufin** (the author's own Wii U Jellyfin client): GX2 + ImGui frame loop,
  vendored Mbed TLS, DNS client, input, keyboard, texture upload, Material 3 Expressive maths.
* **Dear ImGui** (MIT) with the GX2 backend, **Mbed TLS** (Apache-2.0), **nlohmann/json** (MIT, `src/vendor/nlohmann/LICENSE.MIT`), **stb** (public domain / MIT) are vendored in `src/vendor/`.
* **TriCord** (the 3DS client) was the reference for *what* to build: feature set, login flows, how user-account
  clients talk to Discord. TriCord is GPL-3.0 and **no TriCord code is copied here**: this is an independent implementation
  from the protocol. If you ever copy code from it, DiiscordU becomes GPL-3.0 too.
* **wut / devkitPro** for the toolchain and system libraries.

## Accounts and status

* **Settings > My Account** lists every saved account: A on one switches to it (no log-out needed), **Add account** opens the sign-in screen and adds the new login to the list (B there goes back to your account). Log Out removes only the active account.
* **Profile fly-out:** tap your avatar/name at the bottom of the sidebar, or press **Y** outside a call. Choose **Online**, **Invisible** (connected, but others see you offline) or **Do Not Disturb** (red dot for others; this console plays no notification sound or ringtone), and set or clear a custom status line. Both are remembered and sent with the next connection.

## Pictures and sound

* **Send a picture:** the **+** next to the message box offers **Screenshot** (the newest JPEG/PNG files in `sd:/wiiu/screenshots`, where the Aroma screenshot plugin saves; set its output format to JPEG or PNG, up to 8 MB) or **Camera photo** (one picture from the GamePad camera, not available while your call camera is on). Both show a preview: **A** sends it (as a reply if one is open), **X** adds a caption, **Y** retakes a photo. A camera photo is kept on the SD card only until it is sent or cancelled.
* **Do Not Disturb** shows a red dot to others and silences the notification sound and ringtone on this console.
* The console's audio is taken (silently) when the app starts, so the Wii U menu's loading music stops right away instead of playing until the first sound.

### Go Live sound
While you are in a call and watching a Go Live stream, its audio is mixed into the call output (deafen silences it). It is not played when you are not in a call.
