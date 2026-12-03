#include "json_safe.h"

#include <cmath>
#include <limits>

#include <nlohmann/json.hpp>

#include "secure_zero.h"

namespace djson {

namespace {

// Largest nesting in `data`, counted without recursion; stops early once it exceeds `limit`.
bool nestingWithin(const char* data, size_t len, int limit) {
    int depth = 0;
    bool inString = false, escaped = false;
    for (size_t i = 0; i < len; i++) {
        const char c = data[i];
        if (inString) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') inString = false;
            continue;
        }
        if (c == '"') inString = true;
        else if (c == '[' || c == '{') { if (++depth > limit) return false; }
        else if (c == ']' || c == '}') { if (depth > 0) depth--; }
    }
    return true;
}

} // namespace

bool parse(const char* data, size_t len, Json& out, size_t maxBytes, int maxDepth) {
    out = Json();
    if (!data || len == 0 || len > maxBytes) return false;
    if (!nestingWithin(data, len, maxDepth)) return false;
    Json j = Json::parse(data, data + len, nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded()) return false;
    out = std::move(j);
    return true;
}

bool parse(const std::string& raw, Json& out, size_t maxBytes, int maxDepth) {
    out = Json();
    if (raw.empty() || raw.size() > maxBytes) return false;
    if (!nestingWithin(raw.data(), raw.size(), maxDepth)) return false;
    Json j = Json::parse(raw, nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded()) return false;
    out = std::move(j);
    return true;
}

std::string dump(const Json& j) {
    return j.dump(-1, ' ', false, Json::error_handler_t::replace);
}

void wipe(Json& j) {
    if (j.is_string()) {
        std::string& s = j.get_ref<std::string&>();
        dcu::secureZero(&s[0], s.size());
    } else if (j.is_array() || j.is_object()) {
        for (auto& it : j) wipe(it);
    }
    j = Json();
}

std::string truncateUtf8(const std::string& s, size_t maxBytes) {
    if (s.size() <= maxBytes) return s;
    size_t n = maxBytes;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) n--; // s[n] is a continuation byte: back up to its lead
    return s.substr(0, n);
}

bool isSafeId(const std::string& s) {
    if (s.empty() || s.size() > kMaxId) return false;
    for (char c : s) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool View::isObject() const { return p_ && p_->is_object(); }
bool View::isArray() const { return p_ && p_->is_array(); }
bool View::isString() const { return p_ && p_->is_string(); }
bool View::isNumber() const { return p_ && p_->is_number(); }
bool View::isBool() const { return p_ && p_->is_boolean(); }
bool View::isNull() const { return p_ && p_->is_null(); }
bool View::isTrue() const { return p_ && p_->is_boolean() && p_->get<bool>(); }
bool View::isFalse() const { return p_ && p_->is_boolean() && !p_->get<bool>(); }
size_t View::size() const { return (p_ && (p_->is_array() || p_->is_object())) ? p_->size() : 0; }

View View::operator[](const char* key) const {
    if (!p_ || !p_->is_object() || !key) return View();
    const auto it = p_->find(key);
    return it == p_->end() ? View() : View(&*it);
}

View View::at(size_t index) const {
    if (!p_ || !p_->is_array() || index >= p_->size()) return View();
    return View(&(*p_)[index]);
}

std::vector<View> View::items(size_t maxItems) const {
    std::vector<View> out;
    if (!p_ || !p_->is_array()) return out;
    const size_t n = p_->size() < maxItems ? p_->size() : maxItems;
    out.reserve(n);
    for (size_t i = 0; i < n; i++) out.push_back(View(&(*p_)[i]));
    return out;
}

std::string View::asString(size_t maxLen) const {
    if (!p_ || !p_->is_string()) return "";
    return truncateUtf8(p_->get_ref<const std::string&>(), maxLen);
}

int64_t View::asInt64(int64_t def) const {
    if (!p_) return def;
    if (p_->is_number_integer()) {
        if (p_->is_number_unsigned()) {
            const uint64_t u = p_->get<uint64_t>();
            return u > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) ? std::numeric_limits<int64_t>::max() : static_cast<int64_t>(u);
        }
        return p_->get<int64_t>();
    }
    if (p_->is_number_float()) {
        const double d = p_->get<double>();
        if (!std::isfinite(d)) return def;
        if (d >= 9.2e18) return std::numeric_limits<int64_t>::max();
        if (d <= -9.2e18) return std::numeric_limits<int64_t>::min();
        return static_cast<int64_t>(d);
    }
    return def;
}

int View::asInt(int def) const {
    const int64_t v = asInt64(def);
    if (v > std::numeric_limits<int>::max()) return std::numeric_limits<int>::max();
    if (v < std::numeric_limits<int>::min()) return std::numeric_limits<int>::min();
    return static_cast<int>(v);
}

double View::asDouble(double def) const {
    if (!p_ || !p_->is_number()) return def;
    const double d = p_->get<double>();
    return std::isfinite(d) ? d : def;
}

std::string View::str(const char* key, size_t maxLen) const { return (*this)[key].asString(maxLen); }
std::string View::id(const char* key) const {
    const std::string s = (*this)[key].asString(kMaxId + 1);
    return isSafeId(s) ? s : std::string();
}
int View::integer(const char* key, int def) const { return (*this)[key].asInt(def); }
int64_t View::integer64(const char* key, int64_t def) const { return (*this)[key].asInt64(def); }
double View::number(const char* key, double def) const { return (*this)[key].asDouble(def); }
bool View::flag(const char* key) const { return (*this)[key].isTrue(); }

} // namespace djson
