#include "../util/version.h"
#include "api.h"
#include "../plugins/send_options.h"
#include "upload.h"
#include "../util/shots.h"

#include <cstdio>
#include <cstdlib>

#include <nlohmann/json.hpp>

#include "net/http.h"
#include "net/net_time.h"
#include "parse.h"
#include "rate_limit.h"
#include "../util/json_safe.h"
#include "../util/secure_zero.h"

namespace discord {

namespace {

using djson::Json;
using djson::View;

// Error bodies are small; anything bigger than this is not Discord talking.
constexpr size_t kMaxErrorBody = 64 * 1024;

// The first "message" string anywhere in an error body ({"message":..} or {"errors":{"login":{"_errors":[{"message":..}]}}}).
// `depth` is bounded by djson::parse's own nesting limit; the extra guard just keeps this obviously finite.
std::string findMessage(const Json& j, int depth = 0) {
    if (depth > djson::kMaxDepth) return "";
    if (j.is_object()) {
        const auto m = j.find("message");
        if (m != j.end() && m->is_string() && !m->get_ref<const std::string&>().empty())
            return djson::truncateUtf8(m->get_ref<const std::string&>(), 512);
    }
    if (j.is_object() || j.is_array()) {
        for (const auto& child : j) {
            const std::string s = findMessage(child, depth + 1);
            if (!s.empty()) return s;
        }
    }
    return "";
}

// A whole JSON body from Discord that must be an array / object, parsed defensively. false = unusable.
bool parseBody(const std::string& body, Json& out) { return djson::parse(body, out, djson::kMaxPayload); }

} // namespace

std::string apiErrorText(const std::string& body, int status) {
    Json j;
    std::string m;
    if (djson::parse(body, j, kMaxErrorBody)) m = findMessage(j);
    if (!m.empty()) return m;
    if (status == 401) return "Not signed in (the token was refused)";
    if (status == 403) return "Missing access";
    if (status == 429) return "Rate limited";
    if (status >= 500) return "Discord had a problem (HTTP " + std::to_string(status) + ")";
    return "HTTP " + std::to_string(status);
}

std::string apiErrorDetail(const std::string& body, int status) {
    std::string out = "HTTP " + std::to_string(status);
    Json j;
    if (!djson::parse(body, j, kMaxErrorBody) || !j.is_object()) return out;
    const View v(j);
    if (v["code"].isNumber()) out += ", code " + std::to_string(v.integer("code", 0));
    if (v["message"].isString()) out += ", " + v.str("message", 200);
    const auto errors = j.find("errors");
    if (errors != j.end() && errors->is_object()) {
        for (auto it = errors->begin(); it != errors->end(); ++it) {
            const std::string why = findMessage(it.value());
            if (!why.empty()) out += "; " + it.key() + ": " + why;
        }
    }
    const auto captcha = j.find("captcha_key");
    if (captcha != j.end() && captcha->is_array())
        for (const auto& k : *captcha)
            if (k.is_string()) out += ", " + k.get<std::string>();
    return djson::truncateUtf8(out, 220);
}

LoginResult parseLoginResponse(int status, const std::string& body) {
    LoginResult r;
    Json j;
    if (!djson::parse(body, j, kMaxErrorBody) || !j.is_object()) {
        r.error = apiErrorText(body, status);
        r.detail = apiErrorDetail(body, status);
        return r;
    }
    const View v(j);
    const std::string token = v.str("token", djson::kMaxToken);
    const std::string ticket = v["ticket"].isString() ? v.str("ticket", djson::kMaxToken) : "";
    if (!token.empty()) {
        r.ok = true;
        r.token = token;
    } else if (v["mfa"].isTrue() && v["ticket"].isString()) {
        r.mfaRequired = true;
        r.ticket = ticket;
        r.totp = v["totp"].isTrue();
        r.sms = v["sms"].isTrue();
    } else if (v["captcha_key"].valid()) {
        r.captcha = true;
        r.error = "Discord asked for a captcha, which a Wii U cannot show. Use QR code sign-in (or a token) instead.";
    } else {
        r.error = apiErrorText(body, status);
    }
    if (!r.ok && !r.mfaRequired) r.detail = apiErrorDetail(body, status);
    djson::wipe(j); // the token was in there
    return r;
}

std::string urlEncode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char ch : s) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~') out += (char)ch;
        else { out += '%'; out += hex[ch >> 4]; out += hex[ch & 15]; }
    }
    return out;
}

std::string buildMessageBody(const std::string& content, const std::string& replyToId, const std::string& nonce, const plugins::SendOptions& opt) {
    Json o = Json::object();
    o["content"] = content;
    if (!nonce.empty()) o["nonce"] = nonce;
    o["tts"] = false;
    if (!replyToId.empty()) {
        Json ref = Json::object();
        ref["message_id"] = replyToId;
        o["message_reference"] = std::move(ref);
    }
    plugins::applySendOptions(o, opt);
    return djson::dump(o);
}

Api::Api() { session_.setGate(&rateLimiter()); }

ApiResult Api::request(const std::string& method, const std::string& path, const std::string& jsonBody) {
    const bool hasBody = !jsonBody.empty() || method == "POST" || method == "PUT" || method == "PATCH";
    return requestBody(method, path, hasBody ? (jsonBody.empty() ? "{}" : jsonBody) : std::string(), hasBody ? "application/json" : "", 25);
}

ApiResult Api::requestBody(const std::string& method, const std::string& path, const std::string& body, const std::string& contentType, int timeoutSeconds) {
    ApiResult out;
    for (int attempt = 0;; attempt++) {
        net::HttpRequest req;
        req.method = method;
        req.url = base_ + path;
        req.timeoutSeconds = timeoutSeconds;
        req.cancelled = cancel_;
        req.headers = {{"User-Agent", dcu::userAgent()}, {"Accept", "application/json"}, {"Accept-Language", "en-US"}};
        if (!token_.empty()) req.headers.emplace_back("Authorization", token_);
        if (!contentType.empty()) {
            req.headers.emplace_back("Content-Type", contentType);
            req.body = body;
        }
        // The session's rate limiter (discord/rate_limit.h) runs inside this call: it waits for the bucket before sending
        // and records the limit headers of the answer. It also refuses (!ok, "Rate limited, try again in N s") instead of
        // waiting for longer than a UI job should.
        const net::HttpResponse r = session_.request(req);
        if (!r.ok) {
            out.error = r.error.empty() ? "network error" : r.error;
            return out;
        }
        out.status = r.status;
        out.body = r.body;
        // A 429 has been recorded by the limiter; the retry below waits out exactly what Discord asked for (or is refused).
        if (r.status == 429 && attempt < 2) continue;
        out.ok = r.status >= 200 && r.status < 300;
        if (!out.ok) out.error = apiErrorText(r.body, r.status);
        return out;
    }
}

LoginResult Api::login(const std::string& email, const std::string& password) {
    Json o = Json::object();
    o["login"] = email;
    o["password"] = password;
    o["undelete"] = false;
    o["login_source"] = nullptr;
    o["gift_code_sku_id"] = nullptr;
    std::string body = djson::dump(o);
    djson::wipe(o);
    const std::string saved = token_;
    token_.clear(); // no Authorization header while signing in
    const ApiResult r = request("POST", "/auth/login", body);
    token_ = saved;
    dcu::secureZero(body);   // it carried the password
    if (r.status == 0) {
        LoginResult f;
        f.error = r.error;
        return f;
    }
    return parseLoginResponse(r.status, r.body);
}

LoginResult Api::mfaTotp(const std::string& ticket, const std::string& code) {
    Json o = Json::object();
    o["code"] = code;
    o["ticket"] = ticket;
    o["login_source"] = nullptr;
    o["gift_code_sku_id"] = nullptr;
    const std::string saved = token_;
    token_.clear();
    const ApiResult r = request("POST", "/auth/mfa/totp", djson::dump(o));
    token_ = saved;
    if (r.status == 0) {
        LoginResult f;
        f.error = r.error;
        return f;
    }
    return parseLoginResponse(r.status, r.body);
}

bool Api::fetchMessages(const std::string& channelId, int limit, const std::string& beforeId, std::vector<Message>& out, std::string& error) {
    std::string path = "/channels/" + channelId + "/messages?limit=" + std::to_string(limit);
    if (!beforeId.empty()) path += "&before=" + beforeId;
    const ApiResult r = request("GET", path);
    if (!r.ok) { error = r.error; return false; }
    Json j;
    if (!parseBody(r.body, j) || !j.is_array()) {
        error = "unexpected answer from Discord";
        return false;
    }
    out.clear();
    for (const View& it : View(j).items(200)) out.push_back(parseMessage(it));
    // Discord answers newest first; the UI wants oldest first.
    for (size_t a = 0, b = out.size(); a + 1 < b; a++, b--) std::swap(out[a], out[b - 1]);
    return true;
}

bool Api::sendMessage(const std::string& channelId, const std::string& content, const std::string& replyToId, Message* created, std::string& error) {
    static unsigned long counter = 0;
    const std::string nonce = std::to_string((unsigned long long)nettime::nowMs() * 1000ull + (++counter % 1000));
    const ApiResult r = request("POST", "/channels/" + channelId + "/messages", buildMessageBody(content, replyToId, nonce, sendOptions(channelId, !replyToId.empty())));
    if (!r.ok) { error = r.error; return false; }
    if (created) {
        Json j;
        if (parseBody(r.body, j)) *created = parseMessage(View(j));
    }
    return true;
}

bool Api::sendMessageWithFile(const std::string& channelId, const std::string& caption, const std::string& replyToId, const std::string& fileName,
                              const std::string& bytes, Message* created, std::string& error) {
    std::string name = sanitizeUploadName(fileName);
    const std::string mime = uploadMime(name);
    if (mime.empty()) { error = "Only JPEG and PNG pictures can be sent"; return false; }
    if (bytes.empty() || bytes.size() > (size_t)util::kMaxUploadBytes) { error = bytes.empty() ? "The picture is empty" : "The picture is too big (8 MB at most)"; return false; }
    static unsigned long counter = 0;
    const unsigned long long stamp = (unsigned long long)nettime::nowMs() * 1000ull + (++counter % 1000);
    if (plugins_) name = sanitizeUploadName(plugins_->uploadName(name, stamp));
    const std::string payload = uploadPayloadJson(caption, replyToId, std::to_string(stamp), name, sendOptions(channelId, !replyToId.empty()));
    const std::string boundary = uploadBoundary(bytes, stamp);
    const ApiResult r = requestBody("POST", "/channels/" + channelId + "/messages", buildUploadBody(boundary, payload, name, mime, bytes),
                                    "multipart/form-data; boundary=" + boundary, 90);
    if (!r.ok) { error = r.error; return false; }
    if (created) {
        Json j;
        if (parseBody(r.body, j)) *created = parseMessage(View(j));
    }
    return true;
}

bool Api::addReaction(const std::string& channelId, const std::string& messageId, const Emoji& e, std::string& error) {
    const ApiResult r = request("PUT", "/channels/" + channelId + "/messages/" + messageId + "/reactions/" + urlEncode(e.apiKey()) + "/@me");
    if (!r.ok) error = r.error;
    return r.ok;
}

bool Api::removeReaction(const std::string& channelId, const std::string& messageId, const Emoji& e, std::string& error) {
    const ApiResult r = request("DELETE", "/channels/" + channelId + "/messages/" + messageId + "/reactions/" + urlEncode(e.apiKey()) + "/@me");
    if (!r.ok) error = r.error;
    return r.ok;
}

bool Api::editMessage(const std::string& channelId, const std::string& messageId, const std::string& content, Message* out, std::string& error) {
    const ApiResult r = request("PATCH", "/channels/" + channelId + "/messages/" + messageId, buildMessageBody(content, "", ""));
    if (!r.ok) { error = r.error; return false; }
    if (out) {
        Json j;
        if (parseBody(r.body, j)) *out = parseMessage(View(j));
    }
    return true;
}

bool Api::deleteMessage(const std::string& channelId, const std::string& messageId, std::string& error) {
    const ApiResult r = request("DELETE", "/channels/" + channelId + "/messages/" + messageId);
    if (!r.ok) error = r.error;
    return r.ok;
}

void Api::sendTyping(const std::string& channelId) { request("POST", "/channels/" + channelId + "/typing"); }

bool Api::ackMessage(const std::string& channelId, const std::string& messageId) {
    if (channelId.empty() || messageId.empty()) return false;
    return request("POST", "/channels/" + channelId + "/messages/" + messageId + "/ack", "{\"token\":null}").ok;
}

void Api::ringCall(const std::string& channelId) { request("POST", "/channels/" + channelId + "/call/ring", "{}"); }
void Api::stopRinging(const std::string& channelId) { request("POST", "/channels/" + channelId + "/call/stop-ringing", "{}"); }

bool Api::fetchDms(std::vector<Channel>& out, std::string& error) {
    const ApiResult r = request("GET", "/users/@me/channels");
    if (!r.ok) { error = r.error; return false; }
    Json j;
    if (!parseBody(r.body, j) || !j.is_array()) {
        error = "unexpected answer from Discord";
        return false;
    }
    out.clear();
    for (const View& it : View(j).items(5000)) out.push_back(parseChannel(it));
    return true;
}

} // namespace discord
