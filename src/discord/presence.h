// How DiiscordU shows up on your Discord profile: as a console, not as a game.
//
// Discord draws the little console icon next to your status (the one Xbox and PlayStation show) for a gateway session that
// identifies itself as an "embedded" client. That is decided by the `properties` of IDENTIFY: browser "Discord Embedded", and
// the console's name in os / device ("Xbox", "PlayStation 5"). There is no Nintendo value, so you pick which of the two icons
// to borrow. No activity is sent: no "Playing ..." line, nothing but the icon. Turned off, IDENTIFY keeps the plain properties
// from gateway.cpp and the session is shown as an unknown client.
//
// The properties only travel with IDENTIFY, so changing the setting means connecting again (App does that).
#pragma once
#include <string>

namespace discord {

// "xbox" (default) or "playstation": which console icon to borrow. Anything else gives "xbox".
std::string normalizeConsole(const std::string& s);

// Your own status, as the profile fly-out offers it: Online, Invisible (connected, shown to others as offline) and Do Not Disturb
// ("dnd": a red dot for others; this console also stays silent: no notification sound, no ringtone).
enum class MyStatus { Online = 0, Invisible = 1, DoNotDisturb = 2 };
MyStatus normalizeStatus(int v);                    // anything unknown gives Online
const char* gatewayStatus(MyStatus s);              // "online", "invisible" or "dnd"
constexpr size_t kMaxCustomStatus = 128;            // Discord's own limit
std::string cleanCustomStatus(const std::string& s); // trimmed, control characters removed, cut to kMaxCustomStatus (on a UTF-8 boundary)
// The "presence update" frame (gateway op 3): the status plus, when `text` is not empty, a custom status line.
std::string presenceUpdateFrame(MyStatus s, const std::string& text);

// The extra fields of IDENTIFY: capabilities, and our presence (the status and custom line; no "Playing" activity: the icon is
// the whole status); with `consoleIcon` also the console `properties`.
std::string identifyExtra(bool consoleIcon, const std::string& console, MyStatus status = MyStatus::Online, const std::string& customText = std::string());

} // namespace discord
