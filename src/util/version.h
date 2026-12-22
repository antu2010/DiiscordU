// The app's version and when it was built. The version comes from the VERSION file at the project root (see cmake/stamp.cmake): that
// one line is every version string in the app.
#pragma once
#include <string>

namespace dcu {

const char* version();            // "1.0.0-beta"
const char* buildTime();          // "2026-12-11 09:45 UTC"
std::string userAgent();          // "DiiscordU/1.0.0-beta (Nintendo Wii U)": what every request and websocket sends
std::string versionLine();        // "DiiscordU 1.0.0-beta, built 2026-12-11 09:45 UTC": the log's first line

} // namespace dcu
