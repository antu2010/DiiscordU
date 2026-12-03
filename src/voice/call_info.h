// What the UI needs to know about the current call, without pulling in the whole voice engine.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace voice {

enum class CallState { Idle, Joining, Connecting, Active, Failed };

struct Participant {
    std::string userId;
    uint32_t ssrc = 0;
    bool speaking = false;
    bool self = false;
    bool camera = false;     // their camera is on (we know their video ssrc)
    bool watching = false;   // ... and we are decoding it
};

struct CallInfo {
    CallState state = CallState::Idle;
    std::string channelId, guildId;
    std::string error;               // Failed: what went wrong, in words
    bool muted = false, deafened = false, serverMuted = false, serverDeafened = false;
    bool micWorking = true, speakerWorking = true, encrypted = false;
    int micLevel = 0;                // 0..100
    bool selfSpeaking = false;
    uint32_t ping = 0;
    std::vector<Participant> participants;   // self first, then everyone else in the call
    std::string streamerId, streamTitle;     // somebody sharing their screen (the stage view); nothing sets these yet
    uint32_t seconds = 0;            // how long the call has been Active
};

// Someone is calling us (a DM or group call that rings).
struct IncomingCall {
    std::string channelId, callerName, callerId;   // callerId: the person to show the picture of (a DM: the other one; a group: the first member)
    bool group = false;
    bool ringing() const { return !channelId.empty(); }
};

} // namespace voice
