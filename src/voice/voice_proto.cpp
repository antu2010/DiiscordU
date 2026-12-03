#include "voice_proto.h"

#include <cstdlib>
#include <cstring>

#include <nlohmann/json.hpp>

#include "../util/json_safe.h"

namespace voice {
namespace proto {

using djson::Json;
using djson::View;

namespace {
// {"op": N, "d": <d>} serialised.
std::string envelope(int opcode, Json d) {
    Json o = Json::object();
    o["op"] = opcode;
    o["d"] = std::move(d);
    return djson::dump(o);
}
int clamp100(int v) { return v < 0 ? 0 : v > 100 ? 100 : v; }
// Discord sends snowflakes as strings, SSRCs as numbers. Non-positive or out-of-range -> 0.
uint32_t ssrcOf(const View& o, const char* k) {
    const double v = o.number(k, 0);
    return v > 0 && v < 4294967296.0 ? (uint32_t)v : 0;
}
} // namespace

std::string voiceStateUpdate(const std::string& guildId, const std::string& channelId, bool selfMute, bool selfDeaf, bool selfVideo) {
    Json d = Json::object();
    if (guildId.empty() || guildId == "DM") d["guild_id"] = nullptr; else d["guild_id"] = guildId;
    if (channelId.empty()) d["channel_id"] = nullptr; else d["channel_id"] = channelId;
    d["self_mute"] = selfMute;
    d["self_deaf"] = selfDeaf;
    d["self_video"] = selfVideo;
    return envelope(4, std::move(d));
}

std::string gatewayUrl(const std::string& endpoint, int version) {
    if (endpoint.empty() || version <= 0) return {};
    return "wss://" + endpoint + "/?v=" + std::to_string(version);
}

std::string identify(const std::string& serverId, const std::string& channelId, const std::string& userId,
                     const std::string& sessionId, const std::string& token, bool video, bool stream) {
    Json d = Json::object();
    d["server_id"] = serverId;
    d["channel_id"] = channelId;
    d["user_id"] = userId;
    d["session_id"] = sessionId;
    d["token"] = token;
    d["video"] = video;
    if (video) {
        // Identify advertises the local simulcast layers. A normal call offers the camera;
        // a separate Go Live connection offers a screen stream. Ready assigns the actual SSRCs.
        Json st = Json::object();
        st["type"] = stream ? "screen" : "video";
        st["rid"] = "100";
        st["quality"] = 100;
        d["streams"] = Json::array({st});
    }
    d["max_dave_protocol_version"] = kDaveProtocolVersion;
    return envelope(op::Identify, std::move(d));
}

std::string streamKey(const std::string& guildId, const std::string& channelId, const std::string& userId) {
    return guildId.empty() ? "call:" + channelId + ":" + userId : "guild:" + guildId + ":" + channelId + ":" + userId;
}

static std::string streamOp(int opcode, const std::string& key) {
    Json d = Json::object();
    d["stream_key"] = key;
    return envelope(opcode, std::move(d));
}
std::string streamWatch(const std::string& key) { return streamOp(20, key); }
std::string streamDelete(const std::string& key) { return streamOp(19, key); }

std::string heartbeat(int64_t nonce, int64_t seqAck) {
    Json d = Json::object();
    d["t"] = nonce;
    if (seqAck >= 0) d["seq_ack"] = seqAck;
    return envelope(op::Heartbeat, std::move(d));
}

std::string selectProtocol(const std::string& address, int port, const std::string& mode, bool video, bool encode) {
    Json d = Json::object();
    d["protocol"] = "udp";
    Json data = Json::object();
    data["address"] = address;
    data["port"] = port;
    data["mode"] = mode;
    d["data"] = std::move(data);
    Json codecs = Json::array();
    Json c = Json::object();
    c["name"] = "opus";
    c["type"] = "audio";
    c["priority"] = 1000;
    c["payload_type"] = 120;
    codecs.push_back(std::move(c));
    if (video) {   // we decode H.264 with the console's hardware decoder, and encode it in software when the build has an encoder
        Json v = Json::object();
        v["name"] = "H264";
        v["type"] = "video";
        v["priority"] = 1000;
        v["payload_type"] = 103;
        v["rtx_payload_type"] = 104;
        v["encode"] = encode;
        v["decode"] = true;
        codecs.push_back(std::move(v));
    }
    d["codecs"] = std::move(codecs);
    return envelope(op::SelectProtocol, std::move(d));
}

std::string speaking(bool on, uint32_t ssrc) {
    Json d = Json::object();
    d["speaking"] = on ? 1 : 0;
    d["delay"] = 0;
    d["ssrc"] = ssrc;
    return envelope(op::Speaking, std::move(d));
}

std::string mediaSinkWants(int anyQuality) {
    Json d = Json::object();
    d["any"] = clamp100(anyQuality);
    return envelope(op::MediaSinkWants, std::move(d));
}

std::string mediaSinkWantsFor(int anyQuality, const std::vector<std::pair<uint32_t, int>>& perSsrc, const std::vector<std::pair<uint32_t, int>>& pixelCounts) {
    Json d = Json::object();
    d["any"] = clamp100(anyQuality);
    for (const auto& kv : perSsrc) d[std::to_string(kv.first)] = clamp100(kv.second);
    if (!pixelCounts.empty()) {
        Json pc = Json::object();
        for (const auto& kv : pixelCounts) pc[std::to_string(kv.first)] = kv.second;
        d["pixelCounts"] = std::move(pc);
    }
    return envelope(op::MediaSinkWants, std::move(d));
}

std::string videoDeclaration(uint32_t audioSsrc, uint32_t videoSsrc, uint32_t rtxSsrc, bool active, int width, int height, int fps, int bitrateBps) {
    Json d = Json::object();
    d["audio_ssrc"] = audioSsrc;
    // A paused camera keeps its negotiated SSRC mapping and marks the stream inactive.
    // Zero SSRCs are reserved for clearing the video state entirely.
    d["video_ssrc"] = videoSsrc;
    d["rtx_ssrc"] = rtxSsrc;
    Json st = Json::object();
    st["type"] = "video";
    st["rid"] = "100";
    st["quality"] = 100;
    st["active"] = active;
    st["ssrc"] = videoSsrc;
    st["rtx_ssrc"] = rtxSsrc;
    if (active) {
        st["max_bitrate"] = bitrateBps;
        st["max_framerate"] = fps;
        Json res = Json::object();
        res["type"] = "fixed";
        res["width"] = width;
        res["height"] = height;
        st["max_resolution"] = std::move(res);
    }
    d["streams"] = Json::array({st});
    return envelope(op::Video, std::move(d));
}

bool parseVideo(View d, VideoSsrcs& out) {
    out = VideoSsrcs();
    if (!d.isObject()) return false;
    const std::string uid = d.id("user_id");
    if (uid.empty()) return false;
    out.userId = uid;
    out.audioSsrc = ssrcOf(d, "audio_ssrc");
    out.videoSsrc = ssrcOf(d, "video_ssrc");
    out.rtxSsrc = ssrcOf(d, "rtx_ssrc");
    bool anyActive = false, anyStream = false;
    for (const View& st : d["streams"].items(16)) {
        if (!st.isObject()) continue;
        anyStream = true;
        const View a = st["active"];
        if (!a.isBool() || a.isTrue()) anyActive = true;
        if (out.videoSsrc == 0) out.videoSsrc = ssrcOf(st, "ssrc");
        if (out.rtxSsrc == 0) out.rtxSsrc = ssrcOf(st, "rtx_ssrc");
    }
    out.active = out.videoSsrc != 0 && (!anyStream || anyActive);
    out.ok = true;
    return true;
}

std::string transitionReady(int id) {
    Json d = Json::object();
    d["transition_id"] = id;
    return envelope(op::DaveTransitionReady, std::move(d));
}

std::string invalidCommitWelcome(int id) {
    Json d = Json::object();
    d["transition_id"] = id;
    return envelope(op::MlsInvalidCommitWelcome, std::move(d));
}

bool parseReady(View d, Ready& out) {
    if (!d.isObject()) return false;
    out.ssrc = ssrcOf(d, "ssrc");
    out.ip = d.str("ip", djson::kMaxName);
    out.port = d.integer("port");
    out.modes.clear();
    out.streams.clear();
    for (const View& m : d["modes"].items(32))
        if (m.isString()) out.modes.push_back(m.asString(djson::kMaxName));

    // Modern voice servers allocate outbound video SSRCs in Ready. They are not
    // guaranteed to be audio_ssrc + 1/+2, so preserve the negotiated values.
    for (const View& item : d["streams"].items(16)) {
        if (!item.isObject()) continue;
        ReadyStream st;
        st.type = item.str("type", djson::kMaxName);
        st.rid = item.str("rid", djson::kMaxName);
        st.ssrc = ssrcOf(item, "ssrc");
        st.rtxSsrc = ssrcOf(item, "rtx_ssrc");
        st.quality = item.integer("quality");
        if (st.type != "video" || st.ssrc == 0) continue;
        // Discord documents this fallback for negotiated video streams whose RTX SSRC is omitted.
        if (st.rtxSsrc == 0) st.rtxSsrc = st.ssrc + 1;
        out.streams.push_back(std::move(st));
    }
    return out.ssrc != 0 && !out.ip.empty() && out.port > 0;
}

bool parseSessionDescription(View d, SessionDescription& out) {
    out.ok = false;
    if (!d.isObject()) return false;
    out.mode = d.str("mode", djson::kMaxName);
    out.daveVersion = d.integer("dave_protocol_version", 0);
    const View key = d["secret_key"];
    if (!key.isArray() || key.size() != 32) return false;
    for (size_t i = 0; i < 32; i++) {
        const View b = key.at(i);
        if (!b.isNumber()) return false;
        const int v = b.asInt(-1);
        if (v < 0 || v > 255) return false;
        out.key[i] = (uint8_t)v;
    }
    out.ok = true;
    return true;
}

uint64_t parseHello(View d) {
    if (!d.isObject()) return 0;
    const double v = d.number("heartbeat_interval");
    return v > 0 && v < 1.8e19 ? (uint64_t)v : 0;
}

void buildIpDiscovery(uint32_t ssrc, uint8_t out[kIpDiscoverySize]) {
    memset(out, 0, kIpDiscoverySize);
    out[1] = 0x01;                // type: request
    out[3] = 70;                  // length of what follows
    out[4] = (uint8_t)(ssrc >> 24); out[5] = (uint8_t)(ssrc >> 16); out[6] = (uint8_t)(ssrc >> 8); out[7] = (uint8_t)ssrc;
}

bool parseIpDiscovery(const uint8_t* b, size_t len, std::string& ip, int& port) {
    if (len < kIpDiscoverySize || b[0] != 0x00 || b[1] != 0x02) return false;
    char addr[65];
    memcpy(addr, b + 8, 64);
    addr[64] = 0;
    ip = addr;
    port = (b[72] << 8) | b[73];
    return !ip.empty() && port > 0;
}

} // namespace proto
} // namespace voice
