// The JSON and the few binary datagrams of Discord's voice protocol (voice gateway v8 + UDP), kept free of sockets and threads
// so they can be tested on a PC. The DAVE binary frames travel through voice_client.cpp (they are opaque MLS blobs).
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "../util/json_safe.h"

namespace voice {
namespace proto {

constexpr int kGatewayVersion = 8;
constexpr int kDaveProtocolVersion = 1;
constexpr const char* kTransportMode = "aead_aes256_gcm_rtpsize";

namespace op {   // voice gateway opcodes
constexpr int Identify = 0, SelectProtocol = 1, Ready = 2, Heartbeat = 3, SessionDescription = 4, Speaking = 5, HeartbeatAck = 6,
              Hello = 8, Video = 12, ClientsConnect = 11, ClientDisconnect = 13, MediaSinkWants = 15, DavePrepareTransition = 21, DaveExecuteTransition = 22,
              DaveTransitionReady = 23, DavePrepareEpoch = 24, MlsInvalidCommitWelcome = 31;
}
namespace bin {  // binary (DAVE / MLS) opcodes: the first byte after the 2-byte sequence number going down, the first byte going up
constexpr uint8_t ExternalSender = 25, KeyPackage = 26, Proposals = 27, CommitWelcome = 28, AnnounceCommit = 29, Welcome = 30;
}
constexpr int kCloseDaveRequired = 4017;

// ---- main gateway (op 4): join / leave / change mute and deafen. channelId empty = leave. guildId empty = a DM or group call.
std::string voiceStateUpdate(const std::string& guildId, const std::string& channelId, bool selfMute, bool selfDeaf, bool selfVideo = false);

// ---- main gateway: watching somebody's Go Live stream (opcodes 20 Watch / 19 Delete, keyed by stream_key)
std::string streamKey(const std::string& guildId, const std::string& channelId, const std::string& userId);   // "guild:G:C:U" or "call:C:U"
std::string streamWatch(const std::string& streamKey);
std::string streamDelete(const std::string& streamKey);

// ---- voice gateway, outgoing
// `video`: we want to receive video (webcams) on this connection. `stream`: this is a Go Live stream connection (watching somebody's
// screen): receive only, and the server id / channel id are the stream's.
std::string identify(const std::string& serverId, const std::string& channelId, const std::string& userId,
                     const std::string& sessionId, const std::string& token, bool video = false, bool stream = false);
// Build the voice websocket URL from the endpoint authority supplied by Discord.
// The endpoint may contain a non-default port, which must be preserved.
std::string gatewayUrl(const std::string& endpoint, int version = kGatewayVersion);
std::string heartbeat(int64_t nonce, int64_t seqAck);    // seqAck < 0: leave it out
// `video`: also announce that we can decode H.264 (not encode), so people send us that.
// `encode`: we can also SEND H.264 (the GamePad camera through a software encoder).
std::string selectProtocol(const std::string& address, int port, const std::string& mode, bool video = false, bool encode = false);
std::string speaking(bool on, uint32_t ssrc);
// Explicitly request all audio SSRCs from the SFU (Voice Gateway v5+).
std::string mediaSinkWants(int anyQuality = 100);
// Per-source choices on top of the default: a video ssrc mapped to 0 is not sent to us, 100 is the best quality.
// `pixelCounts`: how many pixels (width x height) we want per video ssrc, so the sender or the server can pick a smaller picture:
// the console shows at most 640 pixels across, and its Wi-Fi is the bottleneck.
std::string mediaSinkWantsFor(int anyQuality, const std::vector<std::pair<uint32_t, int>>& perSsrc,
                              const std::vector<std::pair<uint32_t, int>>& pixelCounts = std::vector<std::pair<uint32_t, int>>());
// What we say about our own streams on joining: we send no video (receive-only), but a client that never says anything about
// video is treated differently by the server from one that does.
// `active`: our camera is on and about to send (video_ssrc is then the real one and the stream says how big / fast / heavy it is); false is
// the "I exist but send nothing" state, which is also how a camera is switched off again.
std::string videoDeclaration(uint32_t audioSsrc, uint32_t videoSsrc, uint32_t rtxSsrc, bool active = false, int width = 0, int height = 0, int fps = 0, int bitrateBps = 0);
std::string transitionReady(int transitionId);
std::string invalidCommitWelcome(int transitionId);

// ---- voice gateway, incoming
struct ReadyStream {
    std::string type, rid;
    uint32_t ssrc = 0, rtxSsrc = 0;
    int quality = 0;
};
struct Ready {
    uint32_t ssrc = 0;
    std::string ip;
    int port = 0;
    std::vector<std::string> modes;
    std::vector<ReadyStream> streams;   // SSRCs assigned by the voice server for our offered send streams
};
bool parseReady(djson::View d, Ready& out);
struct SessionDescription { std::string mode; uint8_t key[32] = {0}; int daveVersion = 0; bool ok = false; };
bool parseSessionDescription(djson::View d, SessionDescription& out);
// Opcode 12 from the server: somebody's video ssrcs (video_ssrc 0 = their camera / screen is off).
struct VideoSsrcs { std::string userId; uint32_t audioSsrc = 0, videoSsrc = 0, rtxSsrc = 0; bool active = false; bool ok = false; };
bool parseVideo(djson::View d, VideoSsrcs& out);
// Hello's heartbeat interval in ms (0 if absent).
uint64_t parseHello(djson::View d);

// ---- UDP IP discovery: 74-byte request (type 1, length 70, our SSRC) and its answer (type 2: our address and port as the server sees them)
constexpr size_t kIpDiscoverySize = 74;
void buildIpDiscovery(uint32_t ssrc, uint8_t out[kIpDiscoverySize]);
bool parseIpDiscovery(const uint8_t* buf, size_t len, std::string& ip, int& port);

// ---- speaking / media bookkeeping
// True for the 3-byte Opus "silence" frame Discord clients send when someone stops talking.
inline bool isOpusSilence(const uint8_t* d, size_t n) { return n == 3 && d[0] == 0xF8 && d[1] == 0xFF && d[2] == 0xFE; }

} // namespace proto
} // namespace voice
