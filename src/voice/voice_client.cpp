#include "voice_client.h"

#include <algorithm>

#include <cstdlib>
#include <cstring>

#include "../net/net_time.h"
#include "../util/json_safe.h"
#include <nlohmann/json.hpp>
#include "voice_proto.h"

namespace voice {

namespace { constexpr int kPlayoutMs = 60, kPlayoutBadMs = 250;   // video held back so it plays at the sender's rhythm (normal / bad connection mode)
constexpr int kMediaPriority = 14;   // above the UI (16) and the workers (20): the call's audio must not wait for a frame
constexpr uint32_t kStreamSsrcSalt = 0x57E4A11Bu; }

namespace {
constexpr int kJoinTimeoutMs = 20000;
constexpr int kMaxInvalidRetries = 3;
// Thread stacks. The Wii U plugin (-DDCU_VOICE_LEAN) runs inside a game, where RAM is scarce, so it asks for smaller ones; override with
// -DDCU_VOICE_MEDIA_STACK_KB=.. / -DDCU_VOICE_CONTROL_STACK_KB=.. (raise them if a call crashes right after joining).
#ifndef DCU_VOICE_MEDIA_STACK_KB
#ifdef DCU_VOICE_LEAN
#define DCU_VOICE_MEDIA_STACK_KB 256
#else
#define DCU_VOICE_MEDIA_STACK_KB 512
#endif
#endif
#ifndef DCU_VOICE_CONTROL_STACK_KB
#ifdef DCU_VOICE_LEAN
#define DCU_VOICE_CONTROL_STACK_KB 512
#else
#define DCU_VOICE_CONTROL_STACK_KB 768
#endif
#endif
constexpr uint32_t kMediaStackBytes = DCU_VOICE_MEDIA_STACK_KB * 1024;    // Opus encode + decode use a lot of stack
constexpr uint8_t kVideoPayloadType = 103, kVideoRtxPayloadType = 104;   // what selectProtocol announces for H.264 and its retransmissions
constexpr uint32_t kControlStackBytes = DCU_VOICE_CONTROL_STACK_KB * 1024;

// Native Discord UDP RTP extension IDs (voice protocol v8). Video packets need a
// playout-delay element and the RID that was offered in Identify.
size_t makeVideoExtensions(uint16_t transportSeq, bool rtx, uint8_t out[12]) {
    // RFC 8285 one-byte extension elements, padded to three 32-bit words:
    //   ID 5: transport-wide sequence number (2 bytes)
    //   ID 6: playout delay (min=0 ms, max=200 ms; 10 ms units, 12 bits each)
    //   ID 11/12: primary/repaired RID "100"
    out[0] = 0x51; out[1] = (uint8_t)(transportSeq >> 8); out[2] = (uint8_t)transportSeq;
    out[3] = 0x62; out[4] = 0x00; out[5] = 0x00; out[6] = 0x14;
    out[7] = (uint8_t)(((rtx ? 12 : 11) << 4) | 2);
    out[8] = '1'; out[9] = '0'; out[10] = '0'; out[11] = 0;
    return 12;
}
   // TLS + the MLS key exchange (mlspp recurses and allocates generously)

uint64_t toU64(const std::string& s) { return strtoull(s.c_str(), nullptr, 10); }
} // namespace

VoiceClient::VoiceClient(VoiceHooks hooks) : hooks_(std::move(hooks)) {
    if (!hooks_.nowMs) hooks_.nowMs = [] { return nettime::nowMs(); };
}

VoiceClient::~VoiceClient() { leave(); }

void VoiceClient::log(const std::string& s) {
    if (hooks_.log) hooks_.log(s);
}

// ------------------------------------------------------------------------------------------------ UI side

void VoiceClient::join(const std::string& guildId, const std::string& channelId) {
    if (channelId.empty()) return;
    leave();
    streamMode_ = false;
    {
        std::lock_guard<std::mutex> l(mu_);
        guildId_ = guildId;
        channelId_ = channelId;
        sessionId_.clear(); token_.clear(); endpoint_.clear(); serverId_.clear(); error_.clear();
        haveState_ = haveServer_ = false;
        serverMuted_ = serverDeafened_ = false;
        ssrcUsers_.clear();
        roster_.clear();
        videoUsers_.clear();
        watch_.clear();
        activeSince_ = 0;
        ping_ = 0;
        ssrc_ = videoSsrc_ = rtxSsrc_ = 0;
    }
    Engine& e = Engine::instance();
    e.setMuted(false);
    e.setDeafened(false);
    stop_ = false;
    state_ = CallState::Joining;
    log("[Voice] joining " + channelId);
    if (hooks_.sendGateway) hooks_.sendGateway(proto::voiceStateUpdate(guildId, channelId, false, false));
    control_.start(&VoiceClient::controlEntry, this, kControlStackBytes);
}

void VoiceClient::leave() {
    if (streamMode_) {   // the stream's sound stops with the stream
        const uint32_t k = streamAudioSsrc_.exchange(0);
        if (k != 0) Engine::instance().dropExternal(k);
    }
    std::string guild, channel;
    const bool wasIn = state_.load() != CallState::Idle;
    {
        std::lock_guard<std::mutex> l(mu_);
        guild = guildId_;
        channel = channelId_;
    }
    stop_ = true;
    stopThreads();
    if (wasIn && !streamMode_ && !channel.empty() && hooks_.sendGateway) hooks_.sendGateway(proto::voiceStateUpdate(guild, "", false, false));
    state_ = CallState::Idle;
    std::lock_guard<std::mutex> l(mu_);
    channelId_.clear();
}

void VoiceClient::stopThreads() {
    mediaStop_ = true;
    stop_ = true;
    cameraWant_ = false;
    stopCamera(true);
    control_.join();     // the control thread stops the media thread itself on its way out, but be sure
    media_.join();
    mediaReady_ = false;
    {
        std::lock_guard<std::mutex> vl(videoMu_);
        receivers_.clear();   // joins their decode threads
    }
    if (!streamMode_) {
        if (device_) device_->stop();
        Engine::instance().end();
    }
    udp_.reset();
    ws_.reset();
    crypto_.clear();
    dave_.reset();
    daveVersion_ = 0;
    davePending_ = false;
    externalSender_.clear();
    wantSpeaking_ = false;
    speakingAnnounced_ = false;
    sentSpeaking_ = false;
    txFrames_ = txUdpFailures_ = txDaveFailures_ = 0;
    rxDatagrams_ = rxRtpPackets_ = rxTransportFailures_ = 0;
    rxUnknownSsrc_ = rxDaveFailures_ = rxQueued_ = rxOtherPackets_ = rxSocketErrors_ = 0;
    rxVideoPackets_ = rxVideoIgnored_ = txKeyRequests_ = txNacks_ = 0;
}


void VoiceClient::setCameraOn(bool on) {
    const bool previous = cameraWant_.exchange(on);
    if (previous != on) log(std::string("[Camera] local UI requested ") + (on ? "on" : "off"));
}

void VoiceClient::sendGatewayVoiceState(bool selfVideo) {
    std::string g, c;
    { std::lock_guard<std::mutex> l(mu_); g = guildId_; c = channelId_; }
    if (c.empty() || !hooks_.sendGateway) return;
    Engine& e = Engine::instance();
    hooks_.sendGateway(proto::voiceStateUpdate(g, c, e.muted() || e.deafened(), e.deafened(), selfVideo));
    log(std::string("[Camera] Gateway self_video=") + (selfVideo ? "true" : "false"));
}

void VoiceClient::setMuted(bool m) {
    Engine::instance().setMuted(m);
    if (!m && Engine::instance().deafened()) Engine::instance().setDeafened(false);   // unmuting while deafened undeafens, as Discord does
    std::string g, c;
    { std::lock_guard<std::mutex> l(mu_); g = guildId_; c = channelId_; }
    if (!c.empty() && hooks_.sendGateway) hooks_.sendGateway(proto::voiceStateUpdate(g, c, Engine::instance().muted() || Engine::instance().deafened(), Engine::instance().deafened(), cameraOn_.load()));
}

void VoiceClient::setDeafened(bool d) {
    Engine& e = Engine::instance();
    e.setDeafened(d);
    std::string g, c;
    { std::lock_guard<std::mutex> l(mu_); g = guildId_; c = channelId_; }
    if (!c.empty() && hooks_.sendGateway) hooks_.sendGateway(proto::voiceStateUpdate(g, c, e.muted() || d, d, cameraOn_.load()));
}

CallInfo VoiceClient::info() {
    CallInfo ci;
    Engine& e = Engine::instance();
    ci.state = state_.load();
    ci.muted = e.muted();
    ci.deafened = e.deafened();
    ci.micLevel = e.micLevel();
    ci.selfSpeaking = e.transmitting();
    ci.encrypted = daveVersion_ != 0 && dave_.hasGroup();
    if (device_) { ci.micWorking = device_->micWorking(); ci.speakerWorking = device_->speakerWorking(); }
    const uint32_t now = (uint32_t)hooks_.nowMs();
    std::lock_guard<std::mutex> l(mu_);
    ci.channelId = channelId_;
    ci.guildId = guildId_;
    ci.error = error_;
    ci.serverMuted = serverMuted_;
    ci.serverDeafened = serverDeafened_;
    ci.ping = ping_;
    if (activeSince_ > 0) ci.seconds = (uint32_t)((hooks_.nowMs() - activeSince_) / 1000);
    Participant me;
    me.userId = hooks_.selfUserId ? hooks_.selfUserId() : "";
    me.self = true;
    me.ssrc = ssrc_;
    me.speaking = ci.selfSpeaking;
    ci.participants.push_back(me);
    for (const std::string& u : roster_) {
        Participant p;
        p.userId = u;
        for (const VideoUser& v : videoUsers_)
            if (v.user == u && v.active) { p.camera = true; p.watching = watch_.count(u) > 0; }
        for (const SsrcUser& s : ssrcUsers_)
            if (s.user == u) { p.ssrc = s.ssrc; p.speaking = e.isSpeaking(s.ssrc, now); break; }
        ci.participants.push_back(p);
    }
    return ci;
}

void VoiceClient::setUserGain(const std::string& userId, int percent, bool muted) {
    if (userId.empty()) return;
    const int q8 = muted ? 0 : (percent < 0 ? 0 : percent > 200 ? 200 : percent) * 256 / 100;
    std::lock_guard<std::mutex> l(mu_);
    userGainQ8_[userId] = q8;
    for (SsrcUser& s : ssrcUsers_) if (s.user == userId) s.gainQ8 = q8;
}

void VoiceClient::fail(const std::string& why) {
    log("[Voice] failed: " + why);
    {
        std::lock_guard<std::mutex> l(mu_);
        error_ = why;
    }
    state_ = CallState::Failed;
    stop_ = true;
}

// ------------------------------------------------------------------------------------------------ main gateway events

void VoiceClient::onVoiceState(const std::string& userId, const std::string& sessionId, const std::string& channelId, bool serverMute, bool serverDeaf) {
    const std::string self = hooks_.selfUserId ? hooks_.selfUserId() : "";
    std::lock_guard<std::mutex> l(mu_);
    if (userId != self) return;
    if (channelId.empty()) return;                 // we left (or were moved out): leave() handles our own side
    // Gateway dispatches can be delayed across a leave/join. Never let a self
    // voice-state update for a different channel seed this connection.
    if (channelId != channelId_ || sessionId.empty()) return;
    sessionId_ = sessionId;
    haveState_ = true;
    serverMuted_ = serverMute;
    serverDeafened_ = serverDeaf;
    if (serverMute) Engine::instance().setMuted(true);
}

void VoiceClient::onVoiceServer(const std::string& token, const std::string& endpoint, const std::string& id) {
    std::lock_guard<std::mutex> l(mu_);
    if (token.empty() || endpoint.empty()) return;
    // Ignore server updates belonging to another guild/call. For DMs the
    // gateway normally omits guild_id; if it supplies an id, accept only the
    // current channel id.
    if (!guildId_.empty() && id != guildId_) return;
    if (guildId_.empty() && !id.empty() && id != channelId_) return;
    token_ = token;
    endpoint_ = endpoint;
    serverId_ = id;
    haveServer_ = true;
}

// ------------------------------------------------------------------------------------------------ control thread

bool VoiceClient::sendJson(const std::string& s) { return ws_ && ws_->send_text(s); }

void VoiceClient::controlMain() {
    const int64_t started = hooks_.nowMs();
    std::string token, endpoint, session, serverId, channel, user;
    while (!stop_) {
        {
            std::lock_guard<std::mutex> l(mu_);
            if (haveState_ && haveServer_) {
                token = token_; endpoint = endpoint_; session = sessionId_; serverId = serverId_; channel = channelId_;
                break;
            }
        }
        if (hooks_.nowMs() - started > kJoinTimeoutMs) { fail("Discord did not answer the join request"); return; }
        nettime::sleepMs(20);
    }
    if (stop_) return;
    user = hooks_.selfUserId ? hooks_.selfUserId() : "";
    if (serverId.empty()) serverId = channel;     // a DM / group call has no guild: the channel is the "server"

    state_ = CallState::Connecting;
    ws_ = hooks_.makeTransport ? hooks_.makeTransport() : nullptr;
    if (!ws_) { fail("no network transport"); return; }
    // Discord's endpoint is an authority, not just a hostname: some regions
    // assign a non-default port (for example, voice.example.discord.media:2048).
    // Preserve it verbatim; dropping it can route the WebSocket to the wrong
    // listener and produce close code 4006 before the voice handshake starts.
    const std::string url = proto::gatewayUrl(endpoint);
    if (url.empty()) { fail("Discord supplied an invalid voice endpoint"); return; }
    log("[Voice] connecting to " + url);
    if (!ws_->open(url)) { fail("could not reach the voice server"); return; }
    if (!sendJson(proto::identify(serverId, channel, user, session, token, videoEnabled_ || streamMode_, streamMode_))) {
        fail("could not send voice Identify");
        return;
    }

    std::vector<uint8_t> msg;
    while (!stop_) {
        bool text = true;
        const net::RecvResult r = ws_->recv(msg, text);
        if (r == net::RecvResult::Closed) {
            const int code = ws_->close_code();
            if (!stop_) {
                if (code == proto::kCloseDaveRequired) fail("Discord requires a newer voice protocol (close code 4017)");
                else if (code == 4014 || code == 4021 || code == 1000) { log("[Voice] disconnected by the server"); state_ = CallState::Idle; stop_ = true; }
                else fail("the voice connection closed (code " + std::to_string(code) + ")");
            }
            break;
        }
        if (r == net::RecvResult::Message) {
            if (text) handleText(std::string(msg.begin(), msg.end()));
            else handleBinary(msg.data(), msg.size());
            continue;
        }
        const int64_t now = hooks_.nowMs();
        if (heartbeatMs_ > 0 && now >= nextHeartbeat_) {
            sendJson(proto::heartbeat(now, lastSeq_));
            lastHeartbeatSent_ = now;
            nextHeartbeat_ = now + (int64_t)heartbeatMs_;
        }
        if (mediaReady_ && sinkDirty_.exchange(false)) sendSinkWants();
        if (mediaReady_ && !streamMode_ && videoEnabled_ && cameraWant_.load() != cameraOn_.load()) {
            const bool requested = cameraWant_.load();
            log(std::string("[Camera] control applying requested state: ") + (requested ? "on" : "off") +
                " (active=" + (cameraOn_.load() ? "true" : "false") + ")");
            if (requested) startCamera(); else stopCamera(false);
        }
        const bool want = wantSpeaking_.load();
        if (want != sentSpeaking_ && ssrc_ != 0 && mediaReady_) {
            if (sendJson(proto::speaking(want, ssrc_))) {
                sentSpeaking_ = want;
                speakingAnnounced_ = want;
                log(std::string("[Voice] speaking state ") + (want ? "announced" : "cleared"));
            } else {
                log("[Voice] could not send speaking state; media remains gated");
            }
        }
        nettime::sleepMs(5);
    }

    // On the way out: the media thread first, so nothing sends while the sockets close.
    mediaStop_ = true;
    media_.join();
    if (ws_) ws_->close(1000);
}

void VoiceClient::handleText(const std::string& text) {
    djson::Json j;
    if (!djson::parse(text, j, djson::kMaxSmallPayload)) return;
    const djson::View msg(j);
    if (msg["seq"].isNumber()) lastSeq_ = msg.integer64("seq");
    const djson::View d = msg["d"];
    const int op = msg["op"].isNumber() ? msg.integer("op", -1) : -1;
    switch (op) {
    case proto::op::Hello:
        heartbeatMs_ = proto::parseHello(d);
        nextHeartbeat_ = hooks_.nowMs() + (int64_t)(heartbeatMs_ ? heartbeatMs_ / 2 : 10000);
        break;
    case proto::op::Ready:
        onReady(text);
        break;
    case proto::op::SessionDescription:
        onSessionDescription(text);
        break;
    case proto::op::HeartbeatAck: {
        std::lock_guard<std::mutex> l(mu_);
        ping_ = (uint32_t)(hooks_.nowMs() - lastHeartbeatSent_);
        break;
    }
    case proto::op::Speaking: {
        const double sv = d.number("ssrc", -1);
        const std::string uid = d.id("user_id");
        if (d["ssrc"].isNumber() && sv >= 0 && sv < 4294967296.0 && !uid.empty()) {
            const uint32_t ssrcV = (uint32_t)sv;
            std::lock_guard<std::mutex> l(mu_);
            bool found = false;
            for (SsrcUser& e : ssrcUsers_) if (e.ssrc == ssrcV) { e.user = uid; found = true; }
            if (!found && ssrcUsers_.size() < 64) {
                const auto g = userGainQ8_.find(uid);
                ssrcUsers_.push_back({ssrcV, uid, g == userGainQ8_.end() ? 256 : g->second});
            }
            roster_.insert(uid);
        }
        break;
    }
    case proto::op::Video:
        onVideoOp(d);
        break;
    case proto::op::ClientsConnect: {
        std::lock_guard<std::mutex> l(mu_);
        for (const djson::View& idv : d["user_ids"].items(1024)) {
            const std::string uid = idv.asString(djson::kMaxId);
            if (djson::isSafeId(uid)) roster_.insert(uid);
        }
        break;
    }
    case proto::op::ClientDisconnect: {
        const std::string uid = d.id("user_id");
        if (!uid.empty()) {
            std::lock_guard<std::mutex> l(mu_);
            roster_.erase(uid);
            for (size_t i = 0; i < ssrcUsers_.size();)
                if (ssrcUsers_[i].user == uid) { if (!streamMode_) Engine::instance().dropSpeaker(ssrcUsers_[i].ssrc); ssrcUsers_.erase(ssrcUsers_.begin() + i); }
                else i++;
        }
        break;
    }
    case proto::op::DavePrepareTransition:
    case proto::op::DavePrepareEpoch: {
        transitionId_ = d.integer("transition_id", 0);
        if (op == proto::op::DavePrepareEpoch && d["epoch"].isNumber() && d.integer("epoch") == 1) daveReinit();   // a brand new group
        if (op == proto::op::DavePrepareTransition) {
            pendingTransition_.id = transitionId_;
            pendingTransition_.version = d["protocol_version"].isNumber() ? d.integer("protocol_version") : -1;
            if (pendingTransition_.version == 0) dave_.setPassthrough(true);   // downgrade: stop requiring encryption before the switch
        }
        if (op == proto::op::DavePrepareTransition) sendJson(proto::transitionReady(transitionId_));
        break;
    }
    case proto::op::DaveExecuteTransition:
        if (daveVersion_ != 0) {
            if (pendingTransition_.version == 0) dave_.setPassthrough(true);
            else { dave_.refreshKeyRatchets(recognized()); dave_.setPassthrough(false); }
        }
        break;
    default:
        break;
    }
}

void VoiceClient::onReady(const std::string& json) {
    djson::Json j;
    proto::Ready r;
    const bool ok = djson::parse(json, j, djson::kMaxSmallPayload) && proto::parseReady(djson::View(j)["d"], r);
    if (!ok) { fail("the voice server sent an unreadable Ready"); return; }
    ssrc_ = r.ssrc;
    videoSsrc_ = rtxSsrc_ = 0;
    if (videoEnabled_ && !streamMode_) {
        const proto::ReadyStream* selected = nullptr;
        for (const auto& st : r.streams) {
            if (st.type != "video" || st.ssrc == 0) continue;
            const bool preferred = st.rid == "100";
            const bool selectedPreferred = selected && selected->rid == "100";
            if (!selected || (preferred && !selectedPreferred) ||
                (preferred == selectedPreferred && st.quality > selected->quality))
                selected = &st;
        }
        if (selected) {
            videoSsrc_ = selected->ssrc;
            rtxSsrc_ = selected->rtxSsrc;
            log("[Video] Ready assigned local stream rid=" + selected->rid + " quality=" + std::to_string(selected->quality) +
                " ssrc=" + std::to_string(videoSsrc_) + " rtx=" + std::to_string(rtxSsrc_));
        } else {
            log("[Video] Ready did not assign a local video stream; camera sending will be unavailable for this call");
        }
    }
    bool offered = false;
    for (const std::string& m : r.modes) if (m == proto::kTransportMode) offered = true;
    if (!offered) { fail("the voice server does not offer the encryption mode this client speaks"); return; }

    udp_ = hooks_.makeUdp ? hooks_.makeUdp() : nullptr;
    std::string err;
    if (!udp_ || !udp_->open(r.ip, r.port, err)) { fail(err.empty() ? "could not open the media socket" : err); return; }
    std::string myIp;
    int myPort = 0;
    if (!discoverAddress(r.ip, r.port, myIp, myPort)) { fail("the voice server did not answer (UDP may be blocked on this network)"); return; }
    log("[Voice] UDP discovery mapped " + myIp + ":" + std::to_string(myPort) +
        "; SFU target " + r.ip + ":" + std::to_string(r.port));
    if (!sendJson(proto::selectProtocol(myIp, myPort, proto::kTransportMode, videoEnabled_ || streamMode_, !streamMode_ && cameraAvailable()))) {
        fail("could not select the UDP voice protocol");
        return;
    }
    // Voice Gateway v5+: explicitly request all audio sources. Discord currently
    // defaults to all sources, but the explicit subscription makes receive intent
    // unambiguous and avoids inheriting a zero-quality sink state.
    if (streamMode_) { sinkDirty_ = true; log("[Stream] connected, waiting for the stream's video"); }
    else if (!sendJson(proto::mediaSinkWants(100))) log("[Voice] could not request incoming audio sources");
    else log("[Voice] requested all incoming audio sources");
}

bool VoiceClient::discoverAddress(const std::string&, int, std::string& myIp, int& myPort) {
    uint8_t req[proto::kIpDiscoverySize], resp[128];
    proto::buildIpDiscovery(ssrc_, req);
    for (int attempt = 0; attempt < 5 && !stop_; attempt++) {
        if (!udp_->send(req, sizeof(req))) return false;
        const int64_t until = hooks_.nowMs() + 1000;
        while (hooks_.nowMs() < until && !stop_) {
            const int n = udp_->recv(resp, sizeof(resp), 50);
            if (n > 0 && proto::parseIpDiscovery(resp, (size_t)n, myIp, myPort)) return true;
            if (n < 0) return false;
        }
    }
    return false;
}

void VoiceClient::onSessionDescription(const std::string& json) {
    djson::Json j;
    proto::SessionDescription sd;
    const bool ok = djson::parse(json, j, djson::kMaxSmallPayload) && proto::parseSessionDescription(djson::View(j)["d"], sd);
    djson::wipe(j);   // the session key was in there
    if (!ok) { fail("the voice server sent an unreadable session key"); return; }
    log("[Voice] transport mode selected: " + sd.mode);
    if (sd.mode != proto::kTransportMode) {
        fail("the voice server selected unsupported transport mode " + sd.mode);
        return;
    }
    if (!crypto_.setKey(sd.key)) { fail("could not set up the voice encryption"); return; }
    daveVersion_ = sd.daveVersion;
    Engine& e = Engine::instance();
    if (!streamMode_ && !e.begin()) { fail("the audio engine could not start"); return; }
    if (daveVersion_ != 0) daveStart();
    if (!streamMode_ && device_ && !device_->start(e)) log("[Voice] audio device could not be started fully (mic or speaker missing)");
    sendSeq_ = 0;
    sendTs_ = 0;
    mediaStop_ = false;
    speakingAnnounced_ = false;
    sentSpeaking_ = false;
    wantSpeaking_ = false;
    mediaReady_ = true;
    if (!media_.start(&VoiceClient::mediaEntry, this, kMediaStackBytes, kMediaPriority)) { fail("could not start the audio thread"); return; }
    {
        std::lock_guard<std::mutex> l(mu_);
        activeSince_ = hooks_.nowMs();
    }
    state_ = CallState::Active;
    if (!streamMode_) {
        // The state we announced at join said "not muted": say it again with the real flags now that we are connected.
        std::string g, c;
        { std::lock_guard<std::mutex> l(mu_); g = guildId_; c = channelId_; }
        if (hooks_.sendGateway) hooks_.sendGateway(proto::voiceStateUpdate(g, c, e.muted() || e.deafened(), e.deafened(), cameraOn_.load()));
    }
    if (videoEnabled_ && !streamMode_ && ssrc_ != 0 && videoSsrc_ != 0 && rtxSsrc_ != 0)
        sendJson(proto::videoDeclaration(ssrc_, videoSsrc_, rtxSsrc_));
    if (streamMode_) sinkDirty_ = true;
    log(std::string(streamMode_ ? "[Stream] connected" : "[Voice] call is up") + " (DAVE " + std::to_string(daveVersion_) + ", video " + (videoEnabled_ || streamMode_ ? "on" : "off") + ")");
}

// ---- DAVE (end-to-end encryption): the MLS group is built through binary opcodes 25-31

std::set<std::string> VoiceClient::recognized() {
    std::set<std::string> ids;
    {
        std::lock_guard<std::mutex> l(mu_);
        ids = roster_;
    }
    ids.insert(hooks_.selfUserId ? hooks_.selfUserId() : "");
    return ids;
}

void VoiceClient::daveStart() {
    std::string channel;
    { std::lock_guard<std::mutex> l(mu_); channel = channelId_; }
    if (!dave_.init((uint16_t)daveVersion_, toU64(channel), hooks_.selfUserId ? hooks_.selfUserId() : "")) {
        fail("end-to-end encryption could not start: " + dave_.lastError());
        return;
    }
    davePending_ = true;
    invalidRetries_ = 0;
}

void VoiceClient::daveReinit() {
    std::string channel;
    { std::lock_guard<std::mutex> l(mu_); channel = channelId_; }
    if (!dave_.init((uint16_t)(daveVersion_ ? daveVersion_ : 1), toU64(channel), hooks_.selfUserId ? hooks_.selfUserId() : "")) return;
    if (!externalSender_.empty()) {
        dave_.setExternalSender(externalSender_);
        const auto kp = dave_.keyPackage();
        if (!kp.empty()) sendBinary(proto::bin::KeyPackage, kp);
    }
}

void VoiceClient::sendBinary(uint8_t op, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> frame;
    frame.reserve(1 + payload.size());
    frame.push_back(op);
    frame.insert(frame.end(), payload.begin(), payload.end());
    if (!ws_ || !ws_->send_binary(frame.data(), frame.size())) log("[Voice] could not send binary op " + std::to_string(op));
}

void VoiceClient::handleBinary(const uint8_t* data, size_t len) {
    if (len < 3) return;
    lastSeq_ = ((int64_t)data[0] << 8) | data[1];
    const uint8_t op = data[2];
    const std::vector<uint8_t> payload(data + 3, data + len);
    switch (op) {
    case proto::bin::ExternalSender:
        externalSender_ = payload;
        dave_.setExternalSender(payload);
        if (davePending_) {
            const auto kp = dave_.keyPackage();
            if (!kp.empty()) sendBinary(proto::bin::KeyPackage, kp);
        }
        break;
    case proto::bin::Proposals: {
        std::vector<uint8_t> cw;
        if (dave_.processProposals(payload, recognized(), cw) && !cw.empty()) sendBinary(proto::bin::CommitWelcome, cw);
        break;
    }
    case proto::bin::Welcome:
    case proto::bin::AnnounceCommit: {
        if (payload.size() < 2) break;
        transitionId_ = ((int)payload[0] << 8) | payload[1];   // these two carry a transition id ahead of the MLS data
        const std::vector<uint8_t> body(payload.begin() + 2, payload.end());
        const bool ok = op == proto::bin::Welcome ? dave_.processWelcome(body, recognized()) : dave_.processCommit(body);
        if (ok) {
            dave_.refreshKeyRatchets(recognized());
            davePending_ = false;
            if (transitionId_ != 0) sendJson(proto::transitionReady(transitionId_));   // tell the server we are ready for the switch
            log("[Voice] end-to-end encryption established (transition " + std::to_string(transitionId_) + ")");
        } else if (invalidRetries_ < kMaxInvalidRetries) {
            invalidRetries_++;
            sendJson(proto::invalidCommitWelcome(transitionId_));
            daveReinit();
        }
        break;
    }
    default:
        break;
    }
}

// ------------------------------------------------------------------------------------------------ media thread

bool VoiceClient::sendFrame(const uint8_t* opus, size_t len) {
    if (!udp_) return false;
    if (daveVersion_ != 0) {
        size_t written = 0;
        if (!dave_.encryptOpus(ssrc_, opus, len, daveBuf_, sizeof(daveBuf_), &written) || written == 0) {
            ++txDaveFailures_;
            return false;   // DAVE has not produced a usable frame/key yet
        }
        opus = daveBuf_;
        len = written;
    }
    const size_t n = crypto_.seal((uint8_t)kOpusPayloadType, sendSeq_, sendTs_, ssrc_, opus, len, txBuf_, sizeof(txBuf_));
    if (!n) {
        ++txUdpFailures_;
        return false;
    }
    // Advance the RTP sequence/timestamp only for a packet we actually handed to UDP.
    if (!udp_->send(txBuf_, n)) {
        ++txUdpFailures_;
        return false;
    }
    ++txFrames_;
    ++sendSeq_;
    sendTs_ += kRtpTicksPerFrame;
    return true;
}

void VoiceClient::handleRtp(const uint8_t* pkt, size_t len, uint32_t nowMs) {
    RtpHeader h;
    if (len >= 8 + kGcmTag + kNonceSuffix && (pkt[0] >> 6) == 2 && (pkt[1] & 0x7F) >= 72 && (pkt[1] & 0x7F) <= 79) { handleRtcp(pkt, len); return; }
    if (!parseRtp(pkt, len, h)) { ++rxOtherPackets_; return; }
    if (h.ssrc == ssrc_) { ++rxOtherPackets_; return; }
    if (h.payloadType != kOpusPayloadType) { handleVideoRtp(pkt, len, h); return; }
    if (streamMode_) {
        // The streamer's game sound: decrypt like a call's audio (the streamer is the one person we know), then hand it to the
        // call's mixer through the Engine's queue (this connection has no audio engine of its own).
        if (!Engine::instance().active()) { ++rxOtherPackets_; return; }
        const uint8_t* smedia = nullptr;
        size_t slen = 0;
        if (!crypto_.open(pkt, len, h, plain_, &smedia, &slen)) { ++rxTransportFailures_; return; }
        if (daveVersion_ != 0) {
            std::string streamer;
            { std::lock_guard<std::mutex> l(mu_); if (!watch_.empty()) streamer = *watch_.begin(); }
            size_t written = 0;
            if (streamer.empty() || !dave_.decryptOpus(streamer, smedia, slen, daveBuf_, sizeof(daveBuf_), &written) || written == 0) { ++rxDaveFailures_; return; }
            smedia = daveBuf_;
            slen = written;
        }
        const uint32_t key = h.ssrc ^ kStreamSsrcSalt;    // never the same slot as somebody in the call
        streamAudioSsrc_ = key;
        ++rxRtpPackets_;
        Engine::instance().pushExternal(key, h.seq, smedia, slen);
        return;
    }
    ++rxRtpPackets_;
    int gainQ8 = 256;
    {
        std::lock_guard<std::mutex> l(mu_);
        for (const SsrcUser& s : ssrcUsers_) if (s.ssrc == h.ssrc) { gainQ8 = s.gainQ8; break; }
    }
    const uint8_t* media = nullptr;
    size_t mlen = 0;
    if (!crypto_.open(pkt, len, h, plain_, &media, &mlen)) { ++rxTransportFailures_; return; }
    if (daveVersion_ != 0) {
        size_t written = 0;
        bool mapped = false;
        bool ok = false;
        {
            std::lock_guard<std::mutex> l(mu_);
            for (const SsrcUser& s : ssrcUsers_) {
                if (s.ssrc == h.ssrc) {
                    mapped = true;
                    ok = dave_.decryptOpus(s.user, media, mlen, daveBuf_, sizeof(daveBuf_), &written);
                    break;
                }
            }
        }
        if (!mapped) { ++rxUnknownSsrc_; return; }
        if (!ok || written == 0) { ++rxDaveFailures_; return; }
        media = daveBuf_;
        mlen = written;
    }
    Engine::instance().pushPacket(h.ssrc, h.seq, media, mlen, nowMs);
    Engine::instance().setSpeakerGain(h.ssrc, gainQ8);   // after the push: that is what creates the speaker the first time
    ++rxQueued_;
}

void VoiceClient::setBadNetwork(bool on) {
    badNet_ = on;
    Engine::instance().setBadNetwork(on);
    std::lock_guard<std::mutex> vl(videoMu_);
    for (auto& kv : receivers_) kv.second.rx->setPlayoutMs(on ? kPlayoutBadMs : kPlayoutMs);
}

void VoiceClient::mediaMain() {
    Engine& e = Engine::instance();
    int64_t nextTick = hooks_.nowMs();
    int64_t nextStats = nextTick + 5000;
    int64_t nextVideoSync = nextTick;
    int64_t nextVideoFeedback = nextTick;
    bool mediaWasTalking = false;
    static const uint8_t kOpusSilence[3] = {0xF8, 0xFF, 0xFE};
    while (!mediaStop_ && !stop_) {
        const int64_t now = hooks_.nowMs();
        // Network in: drain what has arrived (bounded, so one burst cannot starve the tick).
        for (int i = 0; i < 16; i++) {
            const int n = udp_->recv(rxBuf_, sizeof(rxBuf_), 0);
            if (n < 0) {
                if (++rxSocketErrors_ == 1) log("[Voice] UDP recv failed, errno " + std::to_string(udp_->lastErrno()));
                break;
            }
            if (n == 0) break;
            ++rxDatagrams_;
            handleRtp(rxBuf_, (size_t)n, (uint32_t)now);
        }
        // Video: keep one decoder per watched camera, and send what the senders need to hear back: retransmission requests for
        // packets that did not arrive, a keyframe request when a picture cannot go on without one.
        if (now >= nextVideoSync) {
            nextVideoSync = now + 250;
            syncReceivers(now);
        }
        if (now >= nextVideoFeedback) {
            nextVideoFeedback = now + 20;
            std::vector<std::pair<uint32_t, std::shared_ptr<video::Receiver>>> rxs;
            {
                std::lock_guard<std::mutex> vl(videoMu_);
                for (auto& kv : receivers_) rxs.push_back({kv.first, kv.second.rx});
            }
            for (auto& kv : rxs) {
                std::vector<uint16_t> nk;
                kv.second->takeNacks(nk);
                if (!nk.empty()) sendNack(kv.first, nk);
                if (kv.second->wantsKeyframe(now)) sendKeyframeRequest(kv.first);
            }
        }
        if (!streamMode_) pumpVideoTx(now);
        // Mic -> network. Discord requires Opcode 5 to arrive before the first RTP packet.
        // The first captured frame is deliberately held/dropped while the control thread
        // announces speaking; subsequent frames can then flow normally.
        bool talking = false;
        for (int i = 0; i < 3 && !streamMode_; i++) {
            size_t len = 0;
            const Engine::Capture c = e.nextCapture(opusBuf_, sizeof(opusBuf_), &len);
            if (c == Engine::Capture::None) break;
            if (c == Engine::Capture::Voice) {
                talking = true;
                if (!speakingAnnounced_.load()) {
                    wantSpeaking_ = true;
                    continue;
                }
                sendFrame(opusBuf_, len);
            }
        }
        if (talking) {
            mediaWasTalking = true;
            wantSpeaking_ = true;
        } else if (!streamMode_ && !e.transmitting()) {
            if (mediaWasTalking) {
                // Send the five Opus comfort-noise/silence packets Discord specifies before
                // clearing speaking, so the far end can flush/interpolate the final frame.
                for (int i = 0; i < 5; ++i) sendFrame(kOpusSilence, sizeof(kOpusSilence));
                mediaWasTalking = false;
            }
            wantSpeaking_ = false;
        }

        // Network -> speakers, every 20 ms of wall time (catching up if we were late, but never more than 3 in a row).
        int ticks = 0;
        while (now >= nextTick && ticks < 3) { if (!streamMode_) e.playbackTick((uint32_t)nextTick); nextTick += kFrameMs; ticks++; }
        if (now - nextTick > 200) nextTick = now;   // far behind: do not replay history

        if (now >= nextStats) {
            const Engine::Stats st = streamMode_ ? Engine::Stats() : e.stats();
            log(std::string(streamMode_ ? "[Stream]" : "[Voice]") + " media stats: tx=" + std::to_string(txFrames_) +
                " tx_fail=" + std::to_string(txUdpFailures_) +
                " tx_dave_wait=" + std::to_string(txDaveFailures_) +
                " rx_udp=" + std::to_string(rxDatagrams_) +
                " rx_rtp=" + std::to_string(rxRtpPackets_) +
                " rx_crypto_fail=" + std::to_string(rxTransportFailures_) +
                " rx_ssrc_unknown=" + std::to_string(rxUnknownSsrc_) +
                " rx_other=" + std::to_string(rxOtherPackets_) +
                " rx_dave_fail=" + std::to_string(rxDaveFailures_) +
                " rx_queued=" + std::to_string(rxQueued_) +
                " rx_video=" + std::to_string(rxVideoPackets_) +
                " video_ignored=" + std::to_string(rxVideoIgnored_) +
                " key_req=" + std::to_string(txKeyRequests_) +
                " nack_tx=" + std::to_string(txNacks_) +
                " rcvbuf=" + std::to_string(udp_ ? udp_->recvBufferBytes() : 0) +
                " rx_socket_err=" + std::to_string(rxSocketErrors_) +
                " rx_cap=" + std::to_string(udp_->recvCap()) +
                " rx_peer=" + (udp_ ? udp_->lastPeer() : std::string("")) +
                " engine_in=" + std::to_string(st.packetsIn) +
                " opus_err=" + std::to_string(st.decodeErrors) +
                " spk_underrun=" + std::to_string(st.spkUnderruns) +
                " mic_raw=" + std::to_string(streamMode_ ? 0 : e.micRawLevel()) +
                " mic_level=" + std::to_string(streamMode_ ? 0 : e.micLevel()));
            nextStats = now + 5000;
            std::shared_ptr<video::VideoSender> vs;
            { std::lock_guard<std::mutex> tl(txMu_); vs = sender_; }
            if (vs) {
                const video::VideoSender::Stats ss = vs->stats();
                log("[Camera] in=" + std::to_string(ss.framesIn) + " encoded=" + std::to_string(ss.framesEncoded) + " skipped=" + std::to_string(ss.framesDropped) +
                    " keyframes=" + std::to_string(ss.keyframes) + " enc_err=" + std::to_string(ss.encodeErrors) + " dave_wait=" + std::to_string(ss.encryptFailures) +
                    " enc_ms=" + std::to_string(ss.lastEncodeMs) + " packets=" + std::to_string(ss.packets) + " bytes=" + std::to_string(ss.bytes) +
                    " sent=" + std::to_string(txVideoPackets_) + " rtx_sent=" + std::to_string(txVideoRtx_) + " send_fail=" + std::to_string(txVideoFail_) +
                    " feedback=" + std::to_string(rxRtcpFeedback_) + " nack_missed=" + std::to_string(ss.nacksUnanswered) + " queue_overflow=" + std::to_string(ss.queueOverflows));
            }
            std::lock_guard<std::mutex> vl(videoMu_);
            for (auto& kv : receivers_) {
                const video::Receiver::Stats vs = kv.second.rx->stats();
                log("[Video] " + kv.second.user + " ssrc " + std::to_string(kv.first) + ": rtp=" + std::to_string(vs.rtp.packets) +
                    " frames=" + std::to_string(vs.rtp.frames) + " keyframes=" + std::to_string(vs.rtp.keyframes) +
                    " lost=" + std::to_string(vs.rtp.lostPackets) + " dropped=" + std::to_string(vs.rtp.droppedFrames) +
                    " reorder=" + std::to_string(vs.rtp.reordered) + " late=" + std::to_string(vs.rtp.late) + " nack=" + std::to_string(vs.rtp.nacked) +
                    " recovered=" + std::to_string(vs.rtp.recovered) + " rtx=" + std::to_string(vs.rtxPackets) +
                    " decoded=" + std::to_string(vs.decoded) + " dec_err=" + std::to_string(vs.decodeErrors) +
                    " dave_fail=" + std::to_string(vs.decryptFailures) + " backlog=" + std::to_string(vs.droppedBacklog) +
                    " size=" + std::to_string(vs.width) + "x" + std::to_string(vs.height) + " dec_ms=" + std::to_string(vs.lastDecodeMs) +
                    (kv.second.rx->status().empty() ? "" : " status=" + kv.second.rx->status()));
            }
        }
        nettime::sleepMs(2);
    }
}

// ---- video (webcams) -----------------------------------------------------------------------------------------------------

// Opcode 12: somebody's camera went on or off (or was already on when we joined).
void VoiceClient::onVideoOp(djson::View d) {
    proto::VideoSsrcs v;
    if (!proto::parseVideo(d, v)) return;
    {
        std::lock_guard<std::mutex> l(mu_);
        roster_.insert(v.userId);
        bool found = false;
        for (VideoUser& u : videoUsers_)
            if (u.user == v.userId) { u.videoSsrc = v.videoSsrc; u.rtxSsrc = v.rtxSsrc; u.active = v.active; found = true; }
        if (!found && videoUsers_.size() < 64) videoUsers_.push_back({v.userId, v.videoSsrc, v.rtxSsrc, v.active});
        if (v.audioSsrc != 0) {   // the same message tells which audio ssrc is theirs
            bool known = false;
            for (const SsrcUser& s : ssrcUsers_) if (s.ssrc == v.audioSsrc) known = true;
            if (!known && ssrcUsers_.size() < 64) {
                const auto g = userGainQ8_.find(v.userId);
                ssrcUsers_.push_back({v.audioSsrc, v.userId, g == userGainQ8_.end() ? 256 : g->second});
            }
        }
    }
    log(std::string("[Video] ") + v.userId + (v.active ? " camera on, ssrc " + std::to_string(v.videoSsrc) : " camera off"));
    sinkDirty_ = true;
}

void VoiceClient::sendSinkWants() {
    std::vector<std::pair<uint32_t, int>> per, pixels;
    {
        std::lock_guard<std::mutex> l(mu_);
        const int wanted = videoMaxWidth_ * (videoMaxWidth_ * 9 / 16);   // 16:9 at the widest picture we show
        for (const VideoUser& u : videoUsers_) {
            if (u.videoSsrc == 0) continue;
            const bool watched = u.active && watch_.count(u.user);
            per.push_back({u.videoSsrc, watched ? 100 : 0});
            if (watched) pixels.push_back({u.videoSsrc, wanted});
        }
    }
    sendJson(proto::mediaSinkWantsFor(100, per, pixels));
}

void VoiceClient::setWatchedCameras(const std::vector<std::string>& userIds) {
    {
        std::lock_guard<std::mutex> l(mu_);
        std::set<std::string> now(userIds.begin(), userIds.end());
        if (now == watch_) return;
        watch_ = now;
    }
    sinkDirty_ = true;
}

std::vector<VoiceClient::VideoSource> VoiceClient::videoSources() {
    std::vector<std::pair<std::string, uint32_t>> cams;
    std::set<std::string> watch;
    {
        std::lock_guard<std::mutex> l(mu_);
        for (const VideoUser& u : videoUsers_) if (u.active) cams.push_back({u.user, u.videoSsrc});
        watch = watch_;
    }
    std::vector<VideoSource> out;
    std::lock_guard<std::mutex> vl(videoMu_);
    for (const auto& c : cams) {
        VideoSource s;
        s.userId = c.first;
        s.watching = watch.count(c.first) > 0;
        const auto it = receivers_.find(c.second);
        if (it != receivers_.end()) {
            const video::Receiver::Stats st = it->second.rx->stats();
            s.width = st.width;
            s.height = st.height;
            s.frames = st.decoded;
            s.errors = st.decodeErrors;
            s.rtpFrames = st.rtp.frames;
            s.lost = st.rtp.lostPackets;
            s.recovered = st.rtp.recovered;
            s.status = it->second.rx->status();
        }
        out.push_back(s);
    }
    return out;
}

bool VoiceClient::takeCameraPicture(const std::string& userId, video::Picture& out) {
    std::shared_ptr<video::Receiver> rx;
    {
        std::lock_guard<std::mutex> vl(videoMu_);
        for (auto& kv : receivers_) if (kv.second.user == userId) rx = kv.second.rx;
    }
    return rx && rx->takePicture(out);
}

// Media thread: one receiver (decoder thread and all) per camera that is on AND watched, at most a handful.
void VoiceClient::syncReceivers(int64_t now) {
    (void)now;
    if (!videoEnabled_) return;
    struct Want { uint32_t ssrc; std::string user; uint32_t rtx; };
    std::vector<Want> want;
    {
        std::lock_guard<std::mutex> l(mu_);
        for (const VideoUser& u : videoUsers_)
            if (u.active && u.videoSsrc != 0 && watch_.count(u.user) && want.size() < 4) want.push_back({u.videoSsrc, u.user, u.rtxSsrc});
    }
    std::lock_guard<std::mutex> vl(videoMu_);
    for (auto it = receivers_.begin(); it != receivers_.end();) {
        bool keep = false;
        for (const auto& w : want) if (w.ssrc == it->first && w.user == it->second.user) keep = true;
        if (keep) ++it;
        else { log("[Video] stopped decoding " + it->second.user); it = receivers_.erase(it); }
    }
    for (const auto& w : want) {
        if (receivers_.count(w.ssrc)) continue;
        video::Receiver::Config cfg;
        cfg.decoder = &video::makePlatformDecoder;
        cfg.maxWidth = videoMaxWidth_;
        cfg.playoutMs = badNet_.load() ? kPlayoutBadMs : kPlayoutMs;
        cfg.log = [this](const std::string& s) { log(s); };
        if (daveVersion_ != 0) {
            const std::string user = w.user;
            cfg.decrypt = [this, user](const uint8_t* in, size_t n, std::vector<uint8_t>& out) { return dave_.decryptVideo(user, in, n, out); };
        }
        std::shared_ptr<video::Receiver> rx(new video::Receiver(cfg));
        if (!rx->start()) { log("[Video] could not start a decoder thread for " + w.user); continue; }
        receivers_[w.ssrc] = RxSlot{rx, w.user, w.rtx};
        log("[Video] decoding " + w.user + " (ssrc " + std::to_string(w.ssrc) + ", rtx " + std::to_string(w.rtx) + ")");
    }
}

void VoiceClient::handleVideoRtp(const uint8_t* pkt, size_t len, const RtpHeader& h) {
    std::shared_ptr<video::Receiver> rx;
    bool retransmission = false;
    {
        std::lock_guard<std::mutex> vl(videoMu_);
        const auto it = receivers_.find(h.ssrc);
        if (it != receivers_.end()) rx = it->second.rx;
        else for (auto& kv : receivers_) if (kv.second.rtxSsrc != 0 && kv.second.rtxSsrc == h.ssrc) { rx = kv.second.rx; retransmission = true; }
    }
    if (!rx) { ++rxVideoIgnored_; return; }     // not watched, or something we do not know
    const uint8_t* media = nullptr;
    size_t mlen = 0;
    if (!crypto_.open(pkt, len, h, plain_, &media, &mlen)) { ++rxTransportFailures_; return; }
    ++rxVideoPackets_;
    if (retransmission) rx->onRtx(h.timestamp, h.marker, media, mlen);
    else rx->onRtp(h.seq, h.timestamp, h.marker, media, mlen);
}

// RTCP generic NACK (RFC 4585): "I did not get these", as (first sequence number, bitmask of the 16 after it) pairs.
void VoiceClient::sendNack(uint32_t mediaSsrc, std::vector<uint16_t> seqs) {
    if (!udp_ || seqs.empty()) return;
    std::sort(seqs.begin(), seqs.end(), [&](uint16_t a, uint16_t b) { return (int16_t)(uint16_t)(a - seqs[0]) < (int16_t)(uint16_t)(b - seqs[0]); });
    seqs.erase(std::unique(seqs.begin(), seqs.end()), seqs.end());
    std::vector<uint8_t> r = {0x81, 205, 0, 0};
    auto put32 = [&](uint32_t v) { for (int i = 0; i < 4; i++) r.push_back((uint8_t)(v >> (24 - 8 * i))); };
    put32(ssrc_);
    put32(mediaSsrc);
    size_t fci = 0;
    for (size_t i = 0; i < seqs.size() && fci < 16;) {
        const uint16_t pid = seqs[i];
        uint16_t blp = 0;
        size_t j = i + 1;
        for (; j < seqs.size(); j++) {
            const int d = (int16_t)(uint16_t)(seqs[j] - pid);
            if (d < 1 || d > 16) break;
            blp |= (uint16_t)(1u << (d - 1));
        }
        r.push_back((uint8_t)(pid >> 8)); r.push_back((uint8_t)pid);
        r.push_back((uint8_t)(blp >> 8)); r.push_back((uint8_t)blp);
        fci++;
        i = j;
    }
    const size_t words = r.size() / 4;
    r[2] = (uint8_t)((words - 1) >> 8);
    r[3] = (uint8_t)(words - 1);
    uint8_t out[160];
    const size_t n = crypto_.sealRtcp(r.data(), r.size(), out, sizeof(out));
    if (n && udp_->send(out, n)) ++txNacks_;
}

// RTCP "picture loss indication" (RFC 4585): the sender should send a keyframe now.
void VoiceClient::sendKeyframeRequest(uint32_t mediaSsrc) {
    if (!udp_) return;
    uint8_t r[12] = {0x81, 206, 0, 2};
    for (int i = 0; i < 4; i++) { r[4 + i] = (uint8_t)(ssrc_ >> (24 - 8 * i)); r[8 + i] = (uint8_t)(mediaSsrc >> (24 - 8 * i)); }
    uint8_t out[64];
    const size_t n = crypto_.sealRtcp(r, sizeof(r), out, sizeof(out));
    if (n && udp_->send(out, n)) ++txKeyRequests_;
}

// ---- Go Live streams -----------------------------------------------------------------------------------------------------------

std::string VoiceClient::sessionId() {
    std::lock_guard<std::mutex> l(mu_);
    return sessionId_;
}

// A second connection, to the stream's own voice server, that only receives the streamer's video. The server, token and endpoint
// come from the main gateway (STREAM_CREATE / STREAM_SERVER_UPDATE); the session id is the call's.
// ---- our camera -----------------------------------------------------------------------------------------------------------------

bool VoiceClient::cameraAvailable() {
    static const bool yes = video::makePlatformEncoder() != nullptr && video::makePlatformCamera() != nullptr;   // asked on every UI frame
    return yes;
}

std::string VoiceClient::cameraStatus() {
    std::lock_guard<std::mutex> l(txMu_);
    return cameraError_;
}

// Control thread. Order matters: the sender has to exist before the camera feeds it, and Discord has to hear opcode 12 (active) before the
// first packet leaves, or it closes the connection with "invalid SSRC".
void VoiceClient::startCamera() {
    if (cameraOn_.load()) return;
    const uint32_t videoSsrc = videoSsrc_, rtxSsrc = rtxSsrc_;
    if (ssrc_ == 0 || videoSsrc == 0 || rtxSsrc == 0) {
        std::lock_guard<std::mutex> l(txMu_);
        cameraError_ = "Discord did not assign a local camera video stream in Ready";
        cameraWant_ = false;
        log("[Camera] could not start: " + cameraError_);
        return;
    }
    video::VideoSender::Config vc;
    vc.encoder = [] { return video::makePlatformEncoder(); };
    vc.width = camCfg_.width; vc.height = camCfg_.height; vc.fps = badNet_.load() ? std::min(camCfg_.fps, 15) : camCfg_.fps; vc.bitrateKbps = badNet_.load() ? std::min(camCfg_.bitrateKbps, 150) : camCfg_.bitrateKbps;
    vc.log = [this](const std::string& m) { log(m); };
    if (daveVersion_ != 0) vc.encrypt = [this, videoSsrc](const uint8_t* in, size_t n, std::vector<uint8_t>& out) { return dave_.encryptVideo(videoSsrc, in, n, out); };
    auto sender = std::make_shared<video::VideoSender>(vc);
    std::string err;
    std::unique_ptr<video::ICamera> cam = video::makePlatformCamera();
    if (!cam) err = "this build has no camera";
    else if (!sender->start(&err)) {}
    else {
        std::weak_ptr<video::VideoSender> weak = sender;
        const auto nowFn = hooks_.nowMs;
        {   std::lock_guard<std::mutex> sl(selfMu_); selfSeq_ = selfTaken_ = 0; selfLastMs_ = 0; selfPic_ = video::Picture(); }
        if (!cam->start([this, weak, nowFn](const video::Nv12& f) {
                if (auto s = weak.lock()) s->submit(f, nowFn());
                // the self-view: about 10 pictures a second, half size, mirrored like a mirror (what people expect of their own tile)
                const int64_t now = nowFn();
                {
                    std::lock_guard<std::mutex> sl(selfMu_);
                    if (now - selfLastMs_ < 100) return;
                    selfLastMs_ = now;
                }
                video::Picture p;
                video::nv12ToRgba(f, 2, p);
                for (int y = 0; y < p.height; y++) {
                    uint32_t* row = reinterpret_cast<uint32_t*>(p.rgba.data()) + (size_t)y * (size_t)p.width;
                    std::reverse(row, row + p.width);
                }
                std::lock_guard<std::mutex> sl(selfMu_);
                selfPic_ = std::move(p);
                selfSeq_++;
            }, &err)) sender->stop();
        else err.clear();
    }
    if (!err.empty()) {
        std::lock_guard<std::mutex> l(txMu_);
        cameraError_ = err;
        cameraWant_ = false;
        log("[Camera] could not start: " + err);
        return;
    }
    rtxSeq_ = 0;
    videoTransportSeq_ = 0;
    nextSenderReport_ = 0;
    // Discord tracks the camera in two places: Gateway VOICE_STATE_UPDATE.self_video and Voice op 12.
    // Publish both before exposing sender_ to the media thread, so no RTP video can outrun its declaration.
    sendGatewayVoiceState(true);
    if (!sendJson(proto::videoDeclaration(ssrc_, videoSsrc, rtxSsrc, true, camCfg_.width, camCfg_.height, badNet_.load() ? std::min(camCfg_.fps, 15) : camCfg_.fps, (badNet_.load() ? std::min(camCfg_.bitrateKbps, 150) : camCfg_.bitrateKbps) * 1000))) {
        cam->stop();
        sender->stop();
        cameraWant_ = false;
        std::lock_guard<std::mutex> l(txMu_);
        cameraError_ = "Discord did not accept the camera video declaration";
        log("[Camera] could not announce video on the voice connection");
        sendGatewayVoiceState(false);
        return;
    }
    {
        std::lock_guard<std::mutex> l(txMu_);
        cameraError_.clear();
        camera_ = std::move(cam);
        sender_ = sender;
    }
    cameraOn_ = true;
    log("[Camera] on");
}

bool VoiceClient::takeSelfPicture(video::Picture& out) {
    std::lock_guard<std::mutex> l(selfMu_);
    if (selfSeq_ == selfTaken_ || selfPic_.rgba.empty()) return false;
    out = selfPic_;
    selfTaken_ = selfSeq_;
    return true;
}

void VoiceClient::stopCamera(bool sessionEnding) {
    std::unique_ptr<video::ICamera> cam;
    std::shared_ptr<video::VideoSender> sender;
    {
        std::lock_guard<std::mutex> l(txMu_);
        cam = std::move(camera_);
        sender = std::move(sender_);
    }
    if (cameraOn_.load()) {
        log(std::string("[Camera] stopping (") + (sessionEnding ? "voice session ending" : "camera-off requested") + ")");
    }
    if (cam) cam->stop();                // the camera first: its callback holds only a weak reference
    if (sender) sender->stop();
    cam.reset();
    if (!cameraOn_.exchange(false)) return;
    if (ws_ && ssrc_ != 0 && mediaReady_ && !stop_) {
        sendJson(proto::videoDeclaration(ssrc_, videoSsrc_, rtxSsrc_));   // active = false
        sendGatewayVoiceState(false);
    }
    log("[Camera] off");
}

// Media thread: seal and send what the sender has ready (a few packets per pass, so a keyframe's burst does not starve the audio), and a
// sender report now and then so the receivers can tell what we have sent.
void VoiceClient::pumpVideoTx(int64_t now) {
    std::shared_ptr<video::VideoSender> vs;
    { std::lock_guard<std::mutex> l(txMu_); vs = sender_; }
    if (!vs || !udp_) return;
    const uint32_t videoSsrc = videoSsrc_, rtxSsrc = rtxSsrc_;
    video::SendPacket p;
    for (int i = 0; i < 8 && vs->pop(p); i++) {
        uint8_t ext[12];
        const size_t extLen = makeVideoExtensions(videoTransportSeq_++, p.rtx, ext);
        size_t n;
        if (p.rtx) n = crypto_.sealWithExtensions(kVideoRtxPayloadType, rtxSeq_, p.timestamp, rtxSsrc,
                                                  ext, extLen, p.payload.data(), p.payload.size(), txBuf_, sizeof(txBuf_), p.marker);
        else n = crypto_.sealWithExtensions(kVideoPayloadType, p.seq, p.timestamp, videoSsrc,
                                             ext, extLen, p.payload.data(), p.payload.size(), txBuf_, sizeof(txBuf_), p.marker);
        if (!n || !udp_->send(txBuf_, n)) { ++txVideoFail_; continue; }
        if (p.rtx) { ++rtxSeq_; ++txVideoRtx_; } else ++txVideoPackets_;
    }
    if (now >= nextSenderReport_ && vs->packetCount() > 0) {
        nextSenderReport_ = now + 5000;
        uint8_t sr[28], out[64];
        video::buildSenderReport(videoSsrc, (uint64_t)now * 1000, vs->lastTimestamp(), vs->packetCount(), vs->octetCount(), sr);
        const size_t n = crypto_.sealRtcp(sr, sizeof(sr), out, sizeof(out));
        if (n) udp_->send(out, n);
    }
}

void VoiceClient::handleRtcp(const uint8_t* pkt, size_t len) {
    std::shared_ptr<video::VideoSender> vs;
    { std::lock_guard<std::mutex> l(txMu_); vs = sender_; }
    if (!vs) return;
    const size_t n = crypto_.openRtcp(pkt, len, plain_);
    if (!n) { ++rxTransportFailures_; return; }
    video::RtcpFeedback fb;
    video::parseRtcpFeedback(plain_, n, videoSsrc_, fb);
    if (!fb.any()) return;
    ++rxRtcpFeedback_;
    if (fb.pli) vs->requestKeyframe();
    if (!fb.nacks.empty()) vs->onNack(fb.nacks);
}

void VoiceClient::joinStream(const StreamTarget& t) {
    if (t.endpoint.empty() || t.token.empty() || t.serverId.empty() || t.streamerId.empty()) return;
    leave();
    streamMode_ = true;
    {
        std::lock_guard<std::mutex> l(mu_);
        guildId_.clear();
        channelId_ = t.channelId.empty() ? t.serverId : t.channelId;
        sessionId_ = t.sessionId;
        token_ = t.token;
        endpoint_ = t.endpoint;
        serverId_ = t.serverId;
        error_.clear();
        haveState_ = haveServer_ = true;
        serverMuted_ = serverDeafened_ = false;
        ssrcUsers_.clear();
        roster_.clear();
        roster_.insert(t.streamerId);
        videoUsers_.clear();
        watch_.clear();
        watch_.insert(t.streamerId);
        activeSince_ = 0;
        ping_ = 0;
        ssrc_ = videoSsrc_ = rtxSsrc_ = 0;
    }
    stop_ = false;
    state_ = CallState::Joining;
    log("[Stream] watching " + t.streamerId + " (server " + t.serverId + ", channel " + (t.channelId.empty() ? t.serverId : t.channelId) + ")");
    control_.start(&VoiceClient::controlEntry, this, kControlStackBytes);
}

} // namespace voice
