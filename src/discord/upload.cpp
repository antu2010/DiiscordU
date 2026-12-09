#include "upload.h"

#include <nlohmann/json.hpp>

#include "../util/json_safe.h"
#include "../plugins/send_options.h"

namespace discord {

std::string sanitizeUploadName(const std::string& in) {
    size_t cut = in.find_last_of("/\\");
    std::string n = cut == std::string::npos ? in : in.substr(cut + 1);
    std::string out;
    for (unsigned char c : n) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        out.push_back(ok ? (char)c : '_');
        if (out.size() >= 80) break;
    }
    size_t b = 0;
    while (b < out.size() && out[b] == '.') b++;
    out = out.substr(b);
    return out.empty() ? "picture.jpg" : out;
}

std::string uploadMime(const std::string& name) {
    const size_t dot = name.rfind('.');
    if (dot == std::string::npos) return "";
    std::string e = name.substr(dot + 1);
    for (char& c : e) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if (e == "jpg" || e == "jpeg") return "image/jpeg";
    if (e == "png") return "image/png";
    return "";
}

std::string uploadPayloadJson(const std::string& caption, const std::string& replyToId, const std::string& nonce, const std::string& filename, const plugins::SendOptions& opt) {
    using djson::Json;
    Json o = Json::object();
    o["content"] = caption;
    if (!nonce.empty()) { o["nonce"] = nonce; o["enforce_nonce"] = true; }
    if (!replyToId.empty()) {
        Json r = Json::object();
        r["message_id"] = replyToId;
        r["fail_if_not_exists"] = false;
        o["message_reference"] = std::move(r);
    }
    Json a = Json::object();
    a["id"] = 0;
    a["filename"] = filename;
    Json arr = Json::array();
    arr.push_back(std::move(a));
    o["attachments"] = std::move(arr);
    plugins::applySendOptions(o, opt);
    return djson::dump(o);
}

std::string uploadBoundary(const std::string& bytes, unsigned long long seed) {
    for (int i = 0; i < 16; i++, seed += 0x9E3779B97F4A7C15ull) {
        char buf[48];
        snprintf(buf, sizeof(buf), "----DiiscordU%016llx", seed);
        if (bytes.find(buf) == std::string::npos) return buf;
    }
    return "----DiiscordU-fallback-boundary-0000000000000000";
}

std::string buildUploadBody(const std::string& boundary, const std::string& payloadJson, const std::string& filename, const std::string& mime, const std::string& bytes) {
    std::string b;
    b.reserve(bytes.size() + payloadJson.size() + 512);
    b += "--" + boundary + "\r\n";
    b += "Content-Disposition: form-data; name=\"payload_json\"\r\nContent-Type: application/json\r\n\r\n";
    b += payloadJson;
    b += "\r\n--" + boundary + "\r\n";
    b += "Content-Disposition: form-data; name=\"files[0]\"; filename=\"" + filename + "\"\r\nContent-Type: " + mime + "\r\n\r\n";
    b += bytes;
    b += "\r\n--" + boundary + "--\r\n";
    return b;
}

} // namespace discord
