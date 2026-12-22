// Discord's REST API, as far as DiiscordU needs it: sign in (with two-factor), read messages, send a message.
// Blocking calls: run them on the REST worker thread, never on the UI thread. Rate limits are handled by
// discord::RateLimiter inside the session: requests are held back before a bucket runs dry, and an HTTP 429 is waited out
// (or refused with "try again in N s" when the wait would be long) and retried a couple of times.
#pragma once
#include <functional>
#include <string>
#include <vector>

#include <atomic>

#include "../net/http.h"
#include "../plugins/plugin.h"
#include "model.h"

namespace discord {

struct ApiResult {
    bool ok = false;          // an answer arrived and its status was 2xx
    int status = 0;
    std::string body;
    std::string error;        // human readable, when !ok
};

struct LoginResult {
    bool ok = false;          // `token` is valid
    std::string token;
    bool mfaRequired = false; // answer with mfaTotp(ticket, code)
    std::string ticket;
    bool totp = false;
    bool sms = false;
    bool captcha = false;     // Discord wants a captcha: cannot be solved on a console
    std::string detail;       // on failure: apiErrorDetail() of the answer
    std::string error;
};

class Api {
public:
    Api();   // hooks the process-wide rate limiter (discord/rate_limit.h) into this object's HTTPS session
    void setBase(const std::string& base) { base_ = base; }   // default https://discord.com/api/v10
    void setToken(const std::string& token) { token_ = token; }
    const std::string& token() const { return token_; }
    void setCancel(std::function<bool()> c) { cancel_ = std::move(c); }
    // The plugins (not owned): they add the sending options and may rename an upload.
    void setPlugins(const plugins::Registry* r) { plugins_ = r; }

    ApiResult request(const std::string& method, const std::string& path, const std::string& jsonBody = "");
    // Same, with another body type (multipart uploads) and a longer time limit for a big body.
    ApiResult requestBody(const std::string& method, const std::string& path, const std::string& body, const std::string& contentType, int timeoutSeconds);

    LoginResult login(const std::string& email, const std::string& password);
    LoginResult mfaTotp(const std::string& ticket, const std::string& code);

    // Newest `limit` messages (or the `limit` before `beforeId`), returned oldest first.
    bool fetchMessages(const std::string& channelId, int limit, const std::string& beforeId, std::vector<Message>& out, std::string& error);
    bool sendMessage(const std::string& channelId, const std::string& content, const std::string& replyToId, Message* created, std::string& error);
    // A message with one JPEG / PNG attached (`fileName` decides the type). `bytes` is the file as it is on the card.
    bool sendMessageWithFile(const std::string& channelId, const std::string& caption, const std::string& replyToId, const std::string& fileName,
                             const std::string& bytes, Message* created, std::string& error);
    bool fetchDms(std::vector<Channel>& out, std::string& error);

    // Reactions (add / remove OUR reaction), editing and deleting our own messages, and the "is typing" signal.
    bool addReaction(const std::string& channelId, const std::string& messageId, const Emoji& e, std::string& error);
    bool removeReaction(const std::string& channelId, const std::string& messageId, const Emoji& e, std::string& error);
    bool editMessage(const std::string& channelId, const std::string& messageId, const std::string& content, Message* out, std::string& error);
    bool deleteMessage(const std::string& channelId, const std::string& messageId, std::string& error);
    void sendTyping(const std::string& channelId);
    // "I have read this channel up to here": what a real client sends when you open a channel or press "mark as read". Best effort
    // (the local unread state has already changed); false only tells the caller the request did not go through.
    bool ackMessage(const std::string& channelId, const std::string& messageId);
    void ringCall(const std::string& channelId);        // make a DM / group call ring for the others (best effort)
    void stopRinging(const std::string& channelId);     // decline: stop it ringing for us (best effort)     // best effort, no answer needed

private:
    const plugins::Registry* plugins_ = nullptr;
    plugins::SendOptions sendOptions(const std::string& channelId, bool reply) const {
        plugins::OutgoingContext c;
        c.channelId = channelId;
        c.isReply = reply;
        return plugins_ ? plugins_->sendOptions(c) : plugins::SendOptions();
    }
    std::string base_ = "https://discord.com/api/v10";
    net::HttpSession session_;   // REST calls share one connection: one TLS handshake, not one per call
    std::string token_;
    std::function<bool()> cancel_;
};

// Pure helpers (host-tested).
std::string apiErrorText(const std::string& body, int status);          // "Missing Access", "Login or password is invalid." ...
LoginResult parseLoginResponse(int status, const std::string& body);
// Everything an error answer says, for the sign-in screen and the log: "HTTP 400, code 50035, login: ... (INVALID_LOGIN)".
std::string apiErrorDetail(const std::string& body, int status);
// Percent-encodes everything except A-Z a-z 0-9 - _ . ~ (what an emoji needs to sit in a URL path).
std::string urlEncode(const std::string& s);
std::string buildMessageBody(const std::string& content, const std::string& replyToId, const std::string& nonce, const plugins::SendOptions& opt = plugins::SendOptions());

} // namespace discord
