// Defensive JSON for everything that arrives from the network (REST bodies, gateway frames, QR-login frames).
//
// Built on nlohmann/json (src/vendor/nlohmann), used only through this header:
//   * parse() never throws: it uses nlohmann::json::parse(raw, nullptr, false) and checks is_discarded(). Before that it
//     rejects payloads over a byte limit and nested deeper than a depth limit (a scan, no recursion), so a hostile frame
//     cannot exhaust memory or the thread's stack.
//   * View is a read-only, null-safe cursor over a parsed document. Every accessor checks the JSON type first and returns
//     a default instead of throwing, and every string comes back length-bounded (cut on a UTF-8 boundary).
//   * dump() never throws either (invalid UTF-8 is replaced, not an exception).
// Nothing in here uses sscanf / strtok / strcpy / sprintf. Code that touches nlohmann::json directly must stay on the
// non-throwing API (find / contains / is_*), never at() or a bare get<T>(): the console build may have exceptions off.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace djson {

using Json = nlohmann::json;

// ---- bounds ------------------------------------------------------------------------------------------------------
constexpr size_t kMaxPayload = 16u * 1024u * 1024u;   // one REST body / gateway frame (a user-account READY is big)
constexpr size_t kMaxSmallPayload = 256u * 1024u;     // local files and small control frames
constexpr int kMaxDepth = 48;                          // Discord's deepest legitimate nesting is about 10
constexpr size_t kMaxId = 64;                          // snowflakes are <= 20 digits
constexpr size_t kMaxName = 256;                       // usernames, channel / guild / emoji / file names
constexpr size_t kMaxUrl = 2048;
constexpr size_t kMaxText = 20000;                     // message content, embed text (bytes)
constexpr size_t kMaxToken = 512;
constexpr size_t kMaxItems = 5000;                     // default cap when walking an array

// Parses `raw` into `out`. false (and `out` null) when it is too big, too deep, or not valid JSON. Never throws.
bool parse(const std::string& raw, Json& out, size_t maxBytes = kMaxPayload, int maxDepth = kMaxDepth);
bool parse(const char* data, size_t len, Json& out, size_t maxBytes = kMaxPayload, int maxDepth = kMaxDepth);
// Compact serialisation; invalid UTF-8 is replaced with U+FFFD. Never throws.
std::string dump(const Json& j);
// Overwrites every string inside `j` with zeros and clears it (for documents that held secrets).
void wipe(Json& j);

// `s` cut to at most `maxBytes`, never in the middle of a UTF-8 sequence.
std::string truncateUtf8(const std::string& s, size_t maxBytes);
// [A-Za-z0-9_-]{1,kMaxId}: what an id must look like before it is allowed into a URL path.
bool isSafeId(const std::string& s);

class View {
public:
    View() = default;
    View(const Json* p) : p_(p) {}   // NOLINT: implicit on purpose
    View(const Json& j) : p_(&j) {}  // NOLINT

    bool valid() const { return p_ != nullptr; }
    bool isObject() const;
    bool isArray() const;
    bool isString() const;
    bool isNumber() const;
    bool isBool() const;
    bool isNull() const;
    bool isTrue() const;
    bool isFalse() const;
    size_t size() const;                       // elements of an array / members of an object, else 0
    const Json* raw() const { return p_; }

    // Member lookup: an invalid View when this is not an object or the key is missing.
    View operator[](const char* key) const;
    // Array element: invalid when out of range / not an array.
    View at(size_t index) const;
    // At most `maxItems` elements of an array (empty for anything else).
    std::vector<View> items(size_t maxItems = kMaxItems) const;

    // This value itself.
    std::string asString(size_t maxLen = kMaxText) const;
    int asInt(int def = 0) const;
    int64_t asInt64(int64_t def = 0) const;
    double asDouble(double def = 0) const;

    // Member shortcuts: the member's value, or the default on a missing key / wrong type.
    std::string str(const char* key, size_t maxLen = kMaxText) const;
    std::string id(const char* key) const;     // str(), but "" unless isSafeId()
    int integer(const char* key, int def = 0) const;
    int64_t integer64(const char* key, int64_t def = 0) const;
    double number(const char* key, double def = 0) const;
    bool flag(const char* key) const;          // true only for a JSON true

private:
    const Json* p_ = nullptr;
};

} // namespace djson
