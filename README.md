# DiiscordU - A Discord client for the Nintendo Wii U

> **DiiscordU v1.1.0-beta** is out: get it from [Releases](https://github.com/antu2010/DiiscordU/releases/latest). It is still a beta, so expect bugs.
>
> **Use a throw-away account.** Signing in with a user token / email is what third-party clients like this do, and it may go against Discord's Terms of Service. Accounts can get flagged. Do not use one you care about.
>
> DiiscordU is an unofficial project. It is not made by, affiliated with, or endorsed by Discord.

A Discord client for the Nintendo Wii U, because why not XD.

DiiscordU has a desktop-style interface on the GamePad and a separate interface on the TV. You can browse servers, DMs and group chats, send messages and pictures, join calls, watch other people's cameras and Go Live streams, and even send the GamePad camera in a call. It can also turn on [voice calls while you play a game](#voice-in-games).

The GamePad is the main interface: server rail, channel list, chat, voice panel and your own account panel. The TV can show the current chat, the call with everybody as cards, or a full-screen Go Live stream. It follows calls and streams automatically, but you can also switch views with **-** or the TV button in the chat header.


## Warning: your account can be banned

DiiscordU is an **unofficial client**, which is against [Discord's Terms of Service](https://discord.com/terms). **Some users have had their account suspended or banned after using it**, in one case seconds after signing in. Using it on a few accounts without trouble does not mean yours is safe.

* **Do not use your main account**, or any account you cannot afford to lose.
* A throw-away account lowers the risk to your main one but may not remove it.
* If Discord says your account was compromised, look for its password reset email, and if that does not restore it, contact Discord Support.

DiiscordU identifies itself to Discord as DiiscordU on a Wii U. **Settings → My Account** has an opt-in to sign in as an Xbox so that a console icon shows on your profile. It is off by default and may raise the risk of a ban.

You use DiiscordU entirely at your own risk.

## AI Usage

DiiscordU was developed with extensive assistance from free tier AI tools, mostly Claude, but also a bit of Gemini and ChatGPT.

here's who made what
- **Code:** most of the codebase was generated with AI assistance.
- **Architecture and direction:** Project architecture, feature planning, design decisions and overall development direction were human-led.
- **Integration and development:** AI-generated code was iterated over multiple months and tourughly tested to ensure mostly correct app bheaviour
- **Testing:** Testing decisions, debugging, real-hardware validation and feature verification were human-directed, with AI assistance where useful(for example having it write tests for itself).
- **Readme and documentation** readme and documentation were sketched out by me and rewritten by chatgpt to have better english, as my english is not the best:(
I'm still learning programming, and AI tools made it possible for me to take an idea that would otherwise have been far beyond my current experience and turn it into a working Wii U application.

AI was a development tool, not a replacement for project ownership. The vision, decisions, responsibility and direction behind DiiscordU remain mine.

I'm sharing this because I believe transparency about AI-assisted development matters, and contributors and users deserve to know how the project was made.

If you want to take this app and improve it please do, it would be a lot better for everyone who uses it

## Install

1. Download `DiiscordU-1.1.0-beta.zip` from [Releases](https://github.com/antu2010/DiiscordU/releases/latest).
2. Unzip it onto the root of your SD card. The app ends up at `sd:/wiiu/apps/DiiscordU/diiscordu.wuhb`, and the [voice plugin](#voice-in-games), switched off, at `sd:/wiiu/environments/aroma/plugins/diiscordu_voice.wps.disabled`.
3. Start your console with Aroma and open DiiscordU from the Wii U Menu.

DiiscordU asks GitHub once per start whether a newer release exists. It only tells you, it never downloads or installs app updates. You can turn this off in **Settings → Advanced**. The one thing DiiscordU does download is the AudioBridge module, and only from **Settings → Voice in Games** (see below).

## Voice in games

[DiiscordU Voice](https://github.com/antu2010/DiiscordU-Voice) is an Aroma plugin for voice calls and message notifications while you play. It is included in the release ZIP **switched off**.

1. Sign in to DiiscordU once (the plugin uses the same account).
2. Open **Settings → Voice in Games → Voice calls in games**, read the warning and confirm.
3. Turn the console off and on. Aroma only reads plugins at start-up.
4. In a game, open the Aroma plugin menu (L + D-pad down + Minus) → **DiiscordU Voice**.

* **AudioBridge:** the plugin plays and records through the [AudioBridge](https://github.com/antu2010/WiiU-AudioBridge) module, which is not in the ZIP. If it is not on your SD card, DiiscordU downloads the latest release from GitHub. The same page can download the latest version again. **AudioBridge is still experimental and might cause problems with other homebrew apps.**
* **Other plugins:** there is not enough plugin memory to run it beside another AudioBridge plugin, so turning it on switches off [Ufin Background Music](https://github.com/antu2010/Ufin-BGM), SD Background Music and the AudioBridge tests. Turning voice off does not switch them back on. If one of them is found switched on when DiiscordU starts, the voice plugin is switched off instead.
* **Popups** also need `NotificationModule.wms`.

The account warning above applies to the voice plugin too.

## Companion projects

* **[DiiscordU-Voice](https://github.com/antu2010/DiiscordU-Voice)**: an Aroma plugin for voice calls and message notifications while you play.
* **[AudioBridge](https://github.com/antu2010/WiiU-AudioBridge)**: the audio module the plugin needs (experimental).

## Current status

### Tested and working

* ✅ Discord login: QR code, token, email + password, and authenticator-app TOTP
* ✅ Multiple saved accounts and account switching
* ✅ Discord REST API and Gateway connection
* ✅ Server, channel, DM and group DM browsing
* ✅ Sending, editing and deleting messages, replies and reactions
* ✅ Image attachments, embeds, screenshots and GamePad camera photos
* ✅ Unread indicators, mention counters, notifications and read acknowledgements
* ✅ DM calls and server voice-channel calls
* ✅ Wii U microphone and speaker audio, mute / deafen, per-person volume and echo cancellation
* ✅ Camera receiving and Go Live stream receiving
* ✅ Sending the Wii U GamePad camera in calls (requires the optional x264 build)
* ✅ Wii U H.264 hardware decoding
* ✅ Call and stream audio, including Go Live audio mixed into the call output
* ✅ Dark, OLED black and Light themes, accent gradients, custom colours, backgrounds and glass panels
* ✅ GamePad and TV interfaces, touch controls and controller navigation

### Not implemented yet

* ❌ Sending a Go Live desktop / screen share. The GamePad camera is supported, but capturing the Wii U screen and broadcasting it as a Go Live stream is a different feature.
* ❌ Full thread and forum-channel navigation
* ❌ Full sticker rendering (stickers you receive are not shown as normal image messages)
* ❌ SMS-based MFA
* ❌ Completing Discord CAPTCHA challenges in the console UI. QR login or a token is the alternative when email/password login gets blocked by a CAPTCHA.

There may still be bugs, especially with different networks, accounts and call setups. Bug reports and testing feedback are very welcome.

## Screens and controls

### GamePad

The GamePad uses a desktop-like Discord layout:

* Server rail on the left.
* Channel and DM list beside it. Voice channels show who is currently in them.
* Chat with message history, quick replies, reactions and the message composer.
* Voice panel with call controls and participants.
* Your profile and account controls at the bottom of the sidebar.

Everything is touch-enabled. Tap a message to select it, double-tap for a quick ❤️, long-press for its action sheet, swipe right to reply, and drag the message list to scroll.

### TV

The TV has three views:

* **Messages:** the currently open channel.
* **Call:** everybody in the call as cards, with the current speaker highlighted and cameras playing in their cards.
* **Stream:** a stage for the selected Go Live stream.

Press **-** or use the TV button in the chat header to switch views. The TV also follows the call and the stream automatically.

### Main controls

| Button | Action |
|---|---|
| D-pad / left stick | Move inside the focused column; Left / Right switch between server rail, channel list and messages |
| A | Open a server/channel; join a voice channel; open the selected message's action sheet |
| B | Back one column or close an overlay, reply/edit box or Settings |
| X | Type a message using the Wii U keyboard |
| Y | During a call, open the per-person volume mixer; outside a call, open the profile fly-out |
| R (channel lists) | During a call, open the call on the GamePad; otherwise jump to the first unread channel |
| R (messages, nothing selected) | Jump to the first unread message |
| L | Mark the open server, or all DMs from Home, as read |
| L / R (message selected) | Quick ❤️ reaction / open the emoji picker |
| Right stick / ZL / ZR | Scroll messages by a page |
| - | Switch the TV between messages, call and stream |
| + | Open Settings |
| L + R together | Answer a ringing call, hang up, or call the open DM |
| Touch | Select servers/channels/messages, open pictures, use reactions, operate the voice panel and interact with overlays |

During a call, the expanded call view on the GamePad shows everybody as cards. Tap a person or stream to focus on them; they fill the screen and the others move into a strip. Tap the big picture or press **B** to return to everybody. **X** mutes, **L** deafens, **Y** opens the mixer, and **R** opens the Watch panel.

## Signing in and accounts

DiiscordU supports a few ways to sign in:

* **QR code:** scan the QR code with Discord's mobile app and approve the login. This is the recommended method and also avoids most of the CAPTCHA problems with email/password login.
* **Token:** enter a token using the Wii U keyboard, or put a `token.txt` file in the app folder before starting. The file is imported and deleted.
* **Email + password:** enter your credentials. If the account uses an authenticator app, DiiscordU also asks for the TOTP code.

The QR login uses an RSA key shipped with the app. You can use your own PKCS#1 DER private key by putting `qr_key.der` in the app folder.

Multiple accounts are supported. Open **Settings → My Account** to switch accounts, add another one or log out of the active account. Your accounts are saved between launches.

Tokens are encrypted by default and stored separately from the normal Wii U homebrew folder. The encryption key is tied to the console's OTP using `libmocha`. If the OTP cannot be read, the token stays in memory for that session unless you explicitly enable plaintext storage in Settings. Plaintext storage is there as an opt-in fallback, not the default.

## Messages, servers and DMs

* Browse servers, channels, DMs and group DMs.
* Load message history and automatically fetch older messages when you reach the top of the list.
* Send messages and replies, edit and delete your own messages.
* Add and remove reactions. The picker has Recent, emoji categories and the current server's custom emoji.
* View image attachments and image embeds full-screen. **ZL / ZR** zoom, while **L / R** or a swipe moves between pictures in the channel.
* View embed cards with their provider, title, description and image where available.
* See typing indicators, user mentions, role mentions and channel mentions.

Messages are shown with Discord Markdown: bold, italic, underline, strikethrough, inline code and code blocks, spoilers, links, headings, small text, quotes and lists. Emoji are drawn as [Twemoji](https://github.com/jdecked/twemoji) pictures. Custom server emoji typed inside a message appear as `:name:`, but the emoji picker and reactions show them as images. GIFs are shown as image previews; animated playback is not supported by the image viewer.

## Built-in plugins

Turn these on in **Settings → Plugins**. All of them are off by default.

| Plugin | What it does |
|---|---|
| Silent typing | Others never see "is typing..." while you write |
| Message logger | Messages deleted by others stay in the chat, marked, and edited ones remember what they said before (until you leave the channel or restart) |
| No reply ping | Replying does not @ping the person you reply to |
| Silent messages | Everything you send causes no notification for the others |
| Markdown preview | Formatted messages are shown rendered before sending |
| Anonymous file names | Pictures are sent under a random file name |
| Clean links | Removes tracking parts from links you send |
| Fake emoji | Sends other servers' emoji as picture links, without Nitro |
| Fake stickers | Adds a Stickers tab and sends stickers as picture links |

These change how your account behaves and may go against Discord's Terms of Service. To write your own, see [`docs/PLUGINS.md`](docs/PLUGINS.md). They are separate from the Aroma plugin [DiiscordU-Voice](https://github.com/antu2010/DiiscordU-Voice).

## Home button LED

**Settings → Home LED** can light the GamePad's Home button LED for new messages and animate it while a call rings. Pick steady, pulse, double blink, fast blink, or draw your own pattern.

## Unread messages and notifications

Server icons show unread activity and mention counters. Channel rows show unread state and mention counts, and muted servers/channels follow the notification settings received from Discord.

Opening a channel puts a **NEW** line above the first message you had not read. Press **R** or tap the jump button to go there. **L** marks the open server (or all DMs from Home) as read.

When **Settings → Notifications → Mark as read on Discord** is enabled, DiiscordU also sends read acknowledgements to Discord, so the badges can clear on your other devices. Turn it off to keep read-state changes local to the Wii U.

A GamePad banner can appear for DMs, mentions and replies in channels that are not currently open. Incoming calls have their own accept/decline banner and ringtone. Notification sounds, ringtone volume and banner behaviour can be changed in Settings. Do Not Disturb silences notification sounds and incoming-call ringtones on the console.

## Voice calls

Calls work in DMs and server voice channels. You can answer incoming calls from the GamePad banner, mute your microphone, deafen the call, hang up, and open the call view on either screen.

The call UI shows participants, speaking state, call duration, connection information and encryption state. The volume mixer lets you set each person's volume from **0–200%** or mute them locally; these preferences are saved. Microphone and output gain, along with echo cancellation, can be changed in **Settings → Voice & Video**.

The voice system includes its own Discord voice-gateway client, UDP media transport, RTP handling, Opus encoding/decoding, a jitter buffer, sample-rate conversion, audio mixing, DAVE end-to-end encryption and echo cancellation.

## Cameras and Go Live

There are two separate video directions in DiiscordU.

### Receiving cameras and Go Live

* Watch up to **three cameras** at once.
* Watch **one Go Live stream** at a time.
* Pick people or streams from the GamePad's **Watch** panel.
* The TV can show the selected cameras in the call view or put a Go Live stream on the stream stage.
* Go Live uses a separate receive-only voice connection.
* Stream audio is mixed into the call output while you are in a call. Deafen silences it.

H.264 video arrives as RTP packets. DiiscordU reconstructs frames, handles packet reordering and loss, uses RTCP NACK/RTX for retransmissions, requests keyframes when needed, decrypts the media through DAVE and passes the frames to the Wii U's `h264.rpl` decoder. The decoded frames are converted for GX2 and displayed in the call UI or stream stage.

### Sending the GamePad camera

The GamePad camera can also be sent to other people in a call. The pipeline captures the DRC camera, scales the image, encodes H.264 with x264, applies DAVE encryption and packetizes the result as RTP. It also handles retransmission and keyframe feedback.

This feature needs the optional x264 Wii U build. CMake looks for `x264` under `$DEVKITPRO/portlibs/ppc`. Without it, the rest of DiiscordU still builds, but the camera-send control is not offered.

**Go Live screen sharing is not implemented yet.** Sending the GamePad camera is not the same as capturing and broadcasting the Wii U screen.

## Pictures and attachments

Press **+** beside the message box to open the attachment menu:

* **Screenshot:** choose a JPEG or PNG from `sd:/wiiu/screenshots/` (normally created by an Aroma screenshot plugin; maximum upload size is 8 MB).
* **Camera photo:** take a picture with the GamePad camera.
* **Caption / reply:** add a caption, or send the picture as a reply when a reply is already open.

Both options show a preview before sending. **A** sends it, **X** adds a caption, and **Y** retakes a camera photo. A camera photo is kept temporarily and removed when sent or cancelled.

## Appearance and settings

Open **Settings → Appearance**:

* **Dark**, **OLED black** and **Light** themes.
* Ten accent presets: Blurple, Aurora, Sunset, Ocean, Neon, Sakura, Ember, Forest, Lavender and Midnight.
* Custom accent and gradient-end colours.
* Optional accent gradients on the selected server, headers, buttons, switches, sliders and unread controls.
* Custom colours for the background, server rail, channel sidebar, chat, cards, fields, text, online state and danger state.
* Background pictures loaded from `sd:/wiiu/apps/DiiscordU/backgrounds/`.
* Picture and panel opacity controls.
* Optional rounded, translucent glass panels. The Wii U does not do desktop-style blur here; the effect is made with transparency, colour and gradients.

### Profile and status

The profile fly-out lets you set **Online**, **Invisible** or **Do Not Disturb**, and add or clear a custom status line. The selected status is remembered and sent on the next connection.

DiiscordU can also identify itself using an Xbox- or PlayStation-style console presence icon, without a "Playing ..." activity line. This uses undocumented Discord client-identification behaviour, not an official Nintendo presence type, so it could stop working if Discord changes it. You can disable it in **Settings → My Account**.

## Files on the SD card

DiiscordU keeps normal app data and authentication data in separate folders.

### App data — `sd:/wiiu/apps/DiiscordU/`

| File / folder | What it does |
|---|---|
| `settings.json` | Appearance, notifications, audio/video preferences and other settings |
| `backgrounds/` | Pictures used by the background setting |
| `token.txt` | Optional one-time token import; deleted after being read |
| `qr_key.der` | Optional custom RSA private key for QR login |
| `diiscordu-log.txt` | Debug log (enabled by default in this build) |
| `nolog` | Empty file that disables SD logging at startup |
| `cjk` | Empty file that enables the console's optional Chinese/Korean fonts |
| `ringtone.wav` / `ringtone.mp3` | Optional incoming-call ringtone (up to 20 seconds) |
| `notification.wav` / `notification.mp3` | Optional notification sound (up to 8 seconds) |

### Voice in games — `sd:/wiiu/environments/aroma/`

| File | What it does |
|---|---|
| `plugins/diiscordu_voice.wps.disabled` | The voice plugin, switched off. It is named `diiscordu_voice.wps` while on |
| `modules/homebrew_audiobridge.wms` | AudioBridge, downloaded by DiiscordU when needed |

DiiscordU keeps the previous module as `audiobridge.wms.bak` and the downloaded version number as `audiobridge.version` in the app folder.

### Authentication — `sd:/diiscordu/`

| File | What it does |
|---|---|
| `auth.dat` | Default encrypted account/token store (AES-256-GCM, with a key derived using the console OTP) |
| `auth.json` | Plaintext account store, only used when plaintext token storage is explicitly enabled |

The encrypted store is outside `sd:/wiiu/`, so casually copying or sharing the usual homebrew folder does not also copy your saved login. This does not protect tokens from other homebrew running on the same console. Do not share `auth.json` or `token.txt`.

## How networking works

DiiscordU has its own networking stack rather than using the Wii U system TLS implementation:

* DNS resolver, with a fallback to the console's resolver for networks that do not allow public DNS queries.
* TCP and TLS 1.2 connections using Mbed TLS.
* HTTPS and multipart image uploads.
* WebSocket client and frame handling for the Discord Gateway.
* Discord Gateway v10 with `zlib-stream` decompression, heartbeat, reconnect/resume handling and event dispatch.
* Discord REST API v10 for account data, channels, message history, messages, reactions, presence and other operations.
* A rate-limit manager that tracks buckets and global limits, handles HTTP 429 responses and waits before retrying requests.

## Logging and troubleshooting

Logging is enabled by default in this build and writes `diiscordu-log.txt` to the app folder. You can turn it off in Settings or create an empty `nolog` file in the app folder before launching.

When something does not work, the log is usually the first place to look. It includes the network, Gateway, authentication and voice paths. Remove tokens, personal information and other private data before sharing a log publicly.

## Development

DiiscordU is built with devkitPro / WUT and CMake. The default build is Release (`-O2`).

### Building

1. Install devkitPro with the Wii U development packages. On Debian / Ubuntu / WSL2:

   ```sh
   sudo dkp-pacman -S wiiu-dev ppc-zlib wiiu-sdl2
   ```

2. Install [libmocha](https://github.com/wiiu-env/libmocha). DiiscordU uses `Mocha_ReadOTP()` to read the console OTP for token encryption. Build and install it following its repository instructions.

3. Set the devkitPro environment variables (change the paths if needed):

   ```sh
   export DEVKITPRO=/opt/devkitpro
   export DEVKITPPC="$DEVKITPRO/devkitPPC"
   ```

4. **Optional — GamePad camera sending:** build [Maschell/x264](https://github.com/Maschell/x264) using its Wii U build script (`wiiu.sh`) and install it under `$DEVKITPRO/portlibs/ppc`. The rest of the app does not need it.

Then, from the repository root:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
./tools/check_wiiu_build.sh
```

The version number comes from the `VERSION` file.

CMake produces `diiscordu.rpx`. If `wuhbtool` is installed (normally with `wiiu-dev`), it also creates `build/diiscordu.wuhb` for launching from the Aroma Wii U Menu. Use `-DCMAKE_BUILD_TYPE=Debug` for a debug build.

`tools/check_wiiu_build.sh` checks the objects for thread-local-storage relocations, which the Wii U RPX format cannot hold.

### Host tests

The host tests can be run on a PC without a Wii U:

```sh
bash tests/host/run_tests.sh
```

To generate UI preview output where supported:

```sh
DCU_UI_PREVIEW=/tmp/diiscordu-preview bash tests/host/run_tests.sh
```

The tests cover the Gateway, network helpers, DNS, HTTP, WebSockets, authentication and crypto, token storage, Discord parsing/state, UI interaction, themes, images, voice, RTP, DAVE/video, sound effects and camera/video sending.

The host tests are useful for the parts that do not need Wii U hardware. The actual console paths have also been tested on hardware; host tests alone are not a replacement for that.

### Source layout

```text
src/main.cpp          startup and main loop
src/app/              app state, sign-in, jobs, settings and image cache
src/auth/             QR login, RSA, token storage and account handling
src/discord/          REST API, Gateway, parsing, state, presence and uploads
src/net/              DNS, TCP, TLS, HTTP, WebSocket and UDP
src/platform/          Wii U audio, camera, video, input, keyboard and GX2 helpers
src/ui/               GamePad UI, TV UI, call UI, settings, themes and graphics
src/voice/            voice connection, RTP, Opus, DAVE, audio engine and video
src/util/             logging, image decoding, threading and shared helpers
tests/host/            host-side tests
```

This project is developed with really heavy AI assistance (Claude, Gemini and ChatGPT Free tiers). Architecture, design, testing and development decisions are human, tho the majority of the code is generated by AI, I am not a programmer yet, and this was my way to make something no one else has yet.

## Credits

Huge credit to the projects and people whose work made DiiscordU possible.

* **[Ufin](https://github.com/antu2010/Ufin-A-Wii-U-Jellyfin-client)** — my Wii U Jellyfin client. DiiscordU reuses parts of my Ufin foundation: GX2 + Dear ImGui setup, input and keyboard handling, texture upload, Mbed TLS / DNS foundations, and parts of the Wii U H.264 decoder path. The Discord client, UI flows, voice system and DAVE / RTP integration are built for DiiscordU.
* **[TriCord](https://github.com/2b-zipper/TriCord)** — the 3DS Discord client. It was a reference for Discord client behaviour, login flows and voice protocol work. I also adapted `dave_session.{h,cpp}` from TriCord; the namespace, logging and includes were changed, but the underlying logic is from TriCord. Some vendored libraries (Opus, WebRTC AECM, libdave and mlspp / HPKE) also came from TriCord's `library/` directory, under their respective upstream licences.
* **[FFmpeg-wiiu](https://github.com/GaryOderNichts/FFmpeg-wiiu)** — a reference for the Wii U `h264.rpl` hardware decoder sequence. DiiscordU does not link FFmpeg-wiiu as a library.
* **[Maschell/x264](https://github.com/Maschell/x264)** — optional Wii U x264 port used for sending the GamePad camera. Without it, camera sending is disabled but the rest of the app still builds.
* **[Dear ImGui](https://github.com/ocornut/imgui)** and its GX2 backend — the UI framework and Wii U renderer.
* **[Clear Vision](https://clearvision.github.io/)** — visual inspiration for the translucent floating panels. The Wii U version is my own implementation using transparency and gradients; it does not use Clear Vision code.
* **Material 3 Expressive** — the colour, shape, focus and motion inspiration behind the UI. The drawing code is my own, with some foundations coming from Ufin.

Other libraries used in the project include [Mbed TLS](https://github.com/Mbed-TLS/mbedtls), [nlohmann/json](https://github.com/nlohmann/json), [stb](https://github.com/nothings/stb), [Opus](https://opus-codec.org/), [WebRTC AECM](https://webrtc.org/), [libdave](https://github.com/discord/libdave), [mlspp](https://github.com/awslabs/mlspp), [minimp3](https://github.com/lieff/minimp3), [SDL2](https://www.libsdl.org/), [zlib](https://zlib.net/) and [Twemoji](https://github.com/jdecked/twemoji). devkitPro / WUT and [libmocha](https://github.com/wiiu-env/libmocha) are used for the Wii U build and system access.

The full third-party list and licence information is in [`docs/THIRD_PARTY.md`](docs/THIRD_PARTY.md). In particular, the adapted TriCord DAVE session code is marked GPL-3.0 there. DiiscordU is licensed under the GNU General Public License v3.0 (see LICENSE).

## Contributing

Contributions and help are welcome!, as i'm not a full programmer yet, i can only maintain and do small features, this project was born as an idea, and it is what it is now thanks to our contributors!

Bug reports, testing feedback, fixes and smaller improvements are all useful. If you don't own real hardware just let me know and i'll try to test as much as possible.

For **large features, major changes, substantial refactors, or anything that would significantly change the project's architecture**, please contact me first at **[ufin.project@gmail.com](mailto:ufin.project@gmail.com)** so we can discuss it before implementation.

When reporting bugs, useful information includes:

* Whether it happened on a real Wii U or in a host test / Cemu
* DiiscordU version or commit, if known
* Which part was involved (login, chat, notifications, voice, camera or Go Live)
* Discord client / server context if relevant, without sharing private account details
* Steps to reproduce the issue
* Relevant `diiscordu-log.txt` output (remove tokens and personal information first)

DiiscordU is a student-built project, so responses and development may not always be immediate.
