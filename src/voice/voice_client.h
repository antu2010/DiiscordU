// One call: the voice gateway (WebSocket), the media socket (UDP), DAVE end-to-end encryption, and the Engine in the middle.
//
// Flow (as Discord's own clients do it):
//   join()  -> main gateway op 4 "I want to be in channel X"  ->  Discord answers with VOICE_STATE_UPDATE (our session id) and
//   VOICE_SERVER_UPDATE (a voice server + token)  ->  voice gateway: Identify -> Ready (our SSRC, the UDP address)  ->  UDP IP
//   discovery  ->  Select Protocol  ->  Session Description (the transport key, the DAVE version)  ->  media flows. With DAVE
//   (always, since March 2026) the MLS group is built through the binary opcodes 25-31 before frames can be read or sent.
//
// THREADS: a control thread (voice WebSocket, heartbeats, DAVE) and a media thread (UDP in/out, Engine ticks, every 5 ms). Only the
// control thread touches the WebSocket (TLS is not thread-safe): the media thread asks it to send "speaking" through a flag.
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../net/transport.h"
#include "../net/udp.h"
#include "../util/thread.h"
#include "audio_device.h"
#include "call_info.h"
#include "config.h"
#include "dave_session.h"
#include "engine.h"
#include "rtp.h"
#include "video.h"
#include "video_send.h"

#include "../util/json_safe.h"

namespace voice {

struct VoiceHooks {
    std::function<void(const std::string&)> sendGateway;            // a JSON frame for the MAIN gateway (op 4)
    std::function<std::string()> selfUserId;
    std::function<std::unique_ptr<net::ITransport>()> makeTransport;   // the voice WebSocket
    std::function<std::unique_ptr<net::IUdp>()> makeUdp;
    std::function<int64_t()> nowMs;
    std::function<void(const std::string&)> log;
};

class VoiceClient {
public:
    explicit VoiceClient(VoiceHooks hooks);
    ~VoiceClient();

    void setDevice(AudioDevice* d) { device_ = d; }

    // Called from the UI / app thread.
    void join(const std::string& guildId, const std::string& channelId);   // guildId empty: a DM or group call
    void leave();
    void setMuted(bool m);
    void setDeafened(bool d);
    CallInfo info();
    // How loud a participant is for us: percent (100 = as sent, up to 200) and a local mute. Remembered for the whole call, whether or
    // not that person has spoken yet. Safe from any thread.
    void setUserGain(const std::string& userId, int percent, bool muted);
    bool inCall() const { return state_.load() != CallState::Idle; }

    // ---- video: webcams on this connection (streams have their own connection, see stream_client.h)
    struct VideoSource {
        std::string userId;
        bool watching = false;               // we are decoding it
        int width = 0, height = 0;           // of the pictures that arrive (0 until the first)
        uint64_t frames = 0, errors = 0;     // decoded pictures / frames the decoder refused
        uint64_t rtpFrames = 0, lost = 0, recovered = 0;   // whole frames rebuilt from RTP / packets given up on / packets that came back by retransmission
        std::string status;                  // "" or why there is no picture (no decoder, decoder busy ...)
    };
    // ---- Go Live streams: a second VoiceClient, receive only, connected to the stream's own voice server. Everything the main
    // connection does (DAVE, UDP, RTP, the video receivers) is shared; only the audio engine and the main gateway are left alone.
    struct StreamTarget {
        std::string streamerId;       // whose screen
        std::string serverId;         // the stream's rtc server id (what Identify calls server_id)
        std::string channelId;        // what Identify calls channel_id, and the DAVE group id (the stream's rtc channel, else its server id)
        std::string endpoint, token;  // from STREAM_SERVER_UPDATE
        std::string sessionId;        // the main gateway's voice session id (the call's)
    };
    void joinStream(const StreamTarget& t);
    bool streamMode() const { return streamMode_; }
    std::string sessionId();          // the voice session id the call got (what a stream connection must present)
    void setVideoEnabled(bool on) { videoEnabled_ = on; }                  // before join(): ask the server for video at all
    // Bad connection mode (any thread): deeper sound buffers, video held a moment so it plays evenly, a lighter camera and mic stream.
    void setBadNetwork(bool on);
    bool badNetwork() const { return badNet_.load(); }
    void setVideoMaxWidth(int px) { videoMaxWidth_ = px < 160 ? 160 : px; }
    std::vector<VideoSource> videoSources();                                // everybody whose camera is on
    void setWatchedCameras(const std::vector<std::string>& userIds);        // UI thread: whose cameras to decode (a few at most)
    bool takeCameraPicture(const std::string& userId, video::Picture& out); // UI thread: a newer picture of this person, if any

    // ---- our own camera (the GamePad's), sent as H.264 on this connection
    struct CameraSettings { int width = 320, height = 240, fps = 24, bitrateKbps = 300; };
    static bool cameraAvailable();                       // this build has a camera and an encoder
    void setCameraSettings(const CameraSettings& c) { camCfg_ = c; }   // before the camera goes on
    void setCameraOn(bool on);                       // UI thread: the control thread does the work
    bool cameraOn() const { return cameraWant_.load(); } // switched on (it starts a moment later, or says why not in cameraStatus())
    std::string cameraStatus();                          // "" or why it is not
    // The self-view: what our own camera sees (mirrored, a fraction of the size we send), for our tile. A newer picture than the last
    // one taken, or false. UI thread.
    bool takeSelfPicture(video::Picture& out);

    // Fed from the main gateway's dispatches (any thread).
    void onVoiceState(const std::string& userId, const std::string& sessionId, const std::string& channelId, bool serverMute, bool serverDeaf);
    void onVoiceServer(const std::string& token, const std::string& endpoint, const std::string& guildOrChannelId);

    // For tests.
    Engine& engine() { return Engine::instance(); }

private:
    static void controlEntry(void* self) { static_cast<VoiceClient*>(self)->controlMain(); }
    static void mediaEntry(void* self) { static_cast<VoiceClient*>(self)->mediaMain(); }
    void controlMain();
    void mediaMain();
    void fail(const std::string& why);
    void stopThreads();
    void log(const std::string& s);

    bool sendJson(const std::string& s);
    void handleText(const std::string& text);
    void handleBinary(const uint8_t* data, size_t len);
    void onReady(const std::string& json);
    void onSessionDescription(const std::string& json);
    bool discoverAddress(const std::string& ip, int port, std::string& myIp, int& myPort);
    void daveStart();
    void daveReinit();
    void sendBinary(uint8_t op, const std::vector<uint8_t>& payload);
    std::set<std::string> recognized();
    void handleRtp(const uint8_t* pkt, size_t len, uint32_t nowMs);
    bool sendFrame(const uint8_t* opus, size_t len);
    void onVideoOp(djson::View d);
    void sendSinkWants();
    void syncReceivers(int64_t now);
    void handleVideoRtp(const uint8_t* pkt, size_t len, const RtpHeader& h);
    void sendKeyframeRequest(uint32_t mediaSsrc);
    void handleRtcp(const uint8_t* pkt, size_t len);
    void pumpVideoTx(int64_t now);
    void startCamera();
    void stopCamera(bool sessionEnding = false);
    void sendGatewayVoiceState(bool selfVideo);
    void sendNack(uint32_t mediaSsrc, std::vector<uint16_t> seqs);

    VoiceHooks hooks_;
    AudioDevice* device_ = nullptr;
    std::atomic<CallState> state_{CallState::Idle};
    std::atomic<bool> stop_{false}, mediaStop_{false};
    util::Thread control_, media_;

    std::mutex mu_;   // everything below that is shared between threads
    std::string guildId_, channelId_, sessionId_, token_, endpoint_, serverId_, error_;
    bool haveState_ = false, haveServer_ = false;
    bool serverMuted_ = false, serverDeafened_ = false;
    int64_t activeSince_ = 0;
    uint32_t ping_ = 0;
    struct SsrcUser { uint32_t ssrc = 0; std::string user; int gainQ8 = 256; };
    std::vector<SsrcUser> ssrcUsers_;      // control thread writes, media thread reads: under mu_
    std::set<std::string> roster_;         // other participants (user ids), under mu_
    std::map<std::string, int> userGainQ8_;   // user id -> gain for us (0 = muted for us), under mu_
    struct VideoUser { std::string user; uint32_t videoSsrc = 0, rtxSsrc = 0; bool active = false; };
    std::vector<VideoUser> videoUsers_;       // from opcode 12, under mu_
    std::set<std::string> watch_;             // cameras the UI wants decoded, under mu_
    std::atomic<bool> sinkDirty_{false};      // the control thread re-sends the sink wants
    bool videoEnabled_ = true;
    std::atomic<uint32_t> streamAudioSsrc_{0};   // the salted key of the stream sound in the Engine (0 = none yet)
    bool streamMode_ = false;                 // receive-only stream connection (see joinStream)
    int videoMaxWidth_ = 640;
    std::atomic<bool> badNet_{false};
    std::mutex videoMu_;                      // receivers_ (taken after mu_ when both are needed, never before it)
    struct RxSlot { std::shared_ptr<video::Receiver> rx; std::string user; uint32_t rtxSsrc = 0; };
    std::map<uint32_t, RxSlot> receivers_;    // video ssrc -> receiver

    // our camera: the control thread starts and stops it, the media thread sends what the sender produced
    CameraSettings camCfg_;
    std::atomic<bool> cameraWant_{false}, cameraOn_{false};
    std::mutex txMu_;                                     // sender_, camera_, cameraError_
    std::shared_ptr<video::VideoSender> sender_;
    std::unique_ptr<video::ICamera> camera_;
    std::mutex selfMu_;                                   // the self-view picture (camera thread writes, UI thread takes)
    video::Picture selfPic_;
    uint64_t selfSeq_ = 0, selfTaken_ = 0;
    int64_t selfLastMs_ = 0;
    std::string cameraError_;
    uint16_t rtxSeq_ = 0;                                 // media thread
    int64_t nextSenderReport_ = 0;                        // media thread
    uint32_t txVideoPackets_ = 0, txVideoRtx_ = 0, txVideoFail_ = 0, rxRtcpFeedback_ = 0;   // media thread
    uint16_t videoTransportSeq_ = 0;                                                   // media thread, RTP extension ID 5

    // voice gateway state (control thread)
    std::unique_ptr<net::ITransport> ws_;
    uint64_t heartbeatMs_ = 0;
    int64_t nextHeartbeat_ = 0, lastHeartbeatSent_ = 0;
    int64_t lastSeq_ = -1;
    uint32_t ssrc_ = 0;             // audio SSRC from Ready
    uint32_t videoSsrc_ = 0;        // selected local RID=100 SSRC from Ready
    uint32_t rtxSsrc_ = 0;          // matching retransmission SSRC from Ready
    int daveVersion_ = 0;
    bool davePending_ = false;
    std::vector<uint8_t> externalSender_;
    int transitionId_ = 0, invalidRetries_ = 0;
    struct Pending { int id = 0; int version = -1; } pendingTransition_;
    std::atomic<bool> wantSpeaking_{false};
    // The first RTP packet must not leave until Opcode 5 has been accepted by the
    // voice WebSocket. The control thread owns sentSpeaking_; this flag gates media.
    std::atomic<bool> speakingAnnounced_{false};
    bool sentSpeaking_ = false;

    // Media-thread-only counters, periodically emitted to the Wii U log.
    uint32_t txFrames_ = 0, txUdpFailures_ = 0, txDaveFailures_ = 0;
    uint32_t rxDatagrams_ = 0, rxRtpPackets_ = 0, rxTransportFailures_ = 0;
    uint32_t rxUnknownSsrc_ = 0, rxDaveFailures_ = 0, rxQueued_ = 0, rxOtherPackets_ = 0, rxSocketErrors_ = 0;
    uint32_t rxVideoPackets_ = 0, rxVideoIgnored_ = 0, txKeyRequests_ = 0, txNacks_ = 0;

    // media (media thread, after SessionDescription)
    std::unique_ptr<net::IUdp> udp_;
    RtpCrypto crypto_;
    DaveSession dave_;
    std::atomic<bool> mediaReady_{false};
    uint16_t sendSeq_ = 0;
    uint32_t sendTs_ = 0;
    uint8_t rxBuf_[kPacketMax];
    uint8_t plain_[kPacketMax];
    uint8_t daveBuf_[kPacketMax];
    uint8_t opusBuf_[400];
    uint8_t txBuf_[kPacketMax];
};

} // namespace voice
