#include "version.h"

#if defined(__has_include)
#if __has_include("buildinfo.h")
#include "buildinfo.h"
#endif
#endif

// Without the generated header (the host tests) the version is a placeholder and the time is the compiler's.
#ifndef DCU_VERSION
#define DCU_VERSION "0.0.0-dev"
#endif
#ifndef DCU_BUILD_TIME
#define DCU_BUILD_TIME __DATE__ " " __TIME__
#endif

namespace dcu {

const char* version() { return DCU_VERSION; }
const char* buildTime() { return DCU_BUILD_TIME; }
std::string userAgent() { return std::string("DiiscordU/") + DCU_VERSION + " (Nintendo Wii U)"; }
std::string versionLine() { return std::string("DiiscordU ") + DCU_VERSION + ", built " + DCU_BUILD_TIME; }

} // namespace dcu
