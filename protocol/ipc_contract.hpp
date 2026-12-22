#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace tabdisplay::ipc {

constexpr uint32_t kIpcVersion = 1;

enum class SessionState : uint8_t {
    Unavailable = 0,
    Idle = 1,
    Discovering = 2,
    WaitingForApproval = 3,
    Negotiating = 4,
    PreparingDisplay = 5,
    WaitingForFirstFrame = 6,
    Streaming = 7,
    Reconnecting = 8,
    Stopping = 9,
    Failed = 10
};

inline const char* ToString(SessionState s) {
    switch (s) {
        case SessionState::Unavailable: return "Unavailable";
        case SessionState::Idle: return "Idle";
        case SessionState::Discovering: return "Discovering";
        case SessionState::WaitingForApproval: return "WaitingForApproval";
        case SessionState::Negotiating: return "Negotiating";
        case SessionState::PreparingDisplay: return "PreparingDisplay";
        case SessionState::WaitingForFirstFrame: return "WaitingForFirstFrame";
        case SessionState::Streaming: return "Streaming";
        case SessionState::Reconnecting: return "Reconnecting";
        case SessionState::Stopping: return "Stopping";
        case SessionState::Failed: return "Failed";
    }
    return "Unknown";
}

enum class ShareMode : uint8_t {
    Extend = 0,
    ShareMonitor = 1,
    ShareWindow = 2,
    Demo = 3
};

inline const char* ToString(ShareMode m) {
    switch (m) {
        case ShareMode::Extend: return "Extend";
        case ShareMode::ShareMonitor: return "ShareMonitor";
        case ShareMode::ShareWindow: return "ShareWindow";
        case ShareMode::Demo: return "Demo";
    }
    return "Unknown";
}

enum class TransportKind : uint8_t {
    None = 0,
    LanTls = 1,
    UsbAoa = 2,
    AdbDevTunnel = 3
};

inline const char* ToString(TransportKind t) {
    switch (t) {
        case TransportKind::None: return "None";
        case TransportKind::LanTls: return "LanTls";
        case TransportKind::UsbAoa: return "UsbAoa";
        case TransportKind::AdbDevTunnel: return "AdbDevTunnel";
    }
    return "None";
}

struct HostStatusSnapshot {
    uint32_t ipcVersion = kIpcVersion;
    uint64_t sessionId = 0;
    uint64_t seq = 0;
    SessionState state = SessionState::Idle;
    TransportKind transport = TransportKind::None;
    ShareMode mode = ShareMode::Extend;
    std::string peerName;
    std::string peerId;
    std::string trustState = "Untrusted";
    std::string displayId;
    std::string requestedMode = "2560x1600@60";
    std::string activeMode;
    std::string encoder;
    bool extendAvailable = false;
    std::string extendBlocker;
    uint64_t framesCaptured = 0;
    uint64_t framesEncoded = 0;
    uint64_t framesSent = 0;
    double fps = 0.0;
    uint64_t encodeUs = 0;
    std::string errorCode;
    std::string errorMessage;
    bool stopAck = false;
    std::string pairingPin;
    std::string pairingQrUri;
    std::string verificationCode;
    bool controlRequested = false;
    bool controlAllowed = false;
    uint64_t approvalRemainingSec = 0;
    std::string hostFingerprint;
    uint64_t capOrGenUs = 0;
};

inline std::string EscapeJson(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else out += c;
    }
    return out;
}

inline std::string SerializeSnapshotJson(const HostStatusSnapshot& s) {
    std::string j = "{";
    j += "\"ipc_version\":" + std::to_string(s.ipcVersion);
    j += ",\"session_id\":" + std::to_string(s.sessionId);
    j += ",\"seq\":" + std::to_string(s.seq);
    j += ",\"state\":\"" + std::string(ToString(s.state)) + "\"";
    j += ",\"transport\":\"" + std::string(ToString(s.transport)) + "\"";
    j += ",\"mode\":\"" + std::string(ToString(s.mode)) + "\"";
    j += ",\"peer\":\"" + EscapeJson(s.peerName) + "\"";
    j += ",\"peer_id\":\"" + EscapeJson(s.peerId) + "\"";
    j += ",\"trust_state\":\"" + EscapeJson(s.trustState) + "\"";
    j += ",\"display_id\":\"" + EscapeJson(s.displayId) + "\"";
    j += ",\"requested_mode\":\"" + EscapeJson(s.requestedMode) + "\"";
    j += ",\"active_mode\":\"" + EscapeJson(s.activeMode) + "\"";
    j += ",\"encoder\":\"" + EscapeJson(s.encoder) + "\"";
    j += ",\"extend_available\":" + std::string(s.extendAvailable ? "true" : "false");
    j += ",\"extend_blocker\":\"" + EscapeJson(s.extendBlocker) + "\"";
    j += ",\"frames_captured\":" + std::to_string(s.framesCaptured);
    j += ",\"frames_encoded\":" + std::to_string(s.framesEncoded);
    j += ",\"frames_sent\":" + std::to_string(s.framesSent);
    j += ",\"fps\":" + std::to_string(s.fps);
    j += ",\"encode_us\":" + std::to_string(s.encodeUs);
    j += ",\"error_code\":\"" + EscapeJson(s.errorCode) + "\"";
    j += ",\"error_message\":\"" + EscapeJson(s.errorMessage) + "\"";
    j += ",\"stop_ack\":" + std::string(s.stopAck ? "true" : "false");
    j += ",\"pairing_pin\":\"" + EscapeJson(s.pairingPin) + "\"";
    j += ",\"pairing_qr_uri\":\"" + EscapeJson(s.pairingQrUri) + "\"";
    j += ",\"verification_code\":\"" + EscapeJson(s.verificationCode) + "\"";
    j += ",\"control_requested\":" + std::string(s.controlRequested ? "true" : "false");
    j += ",\"control_allowed\":" + std::string(s.controlAllowed ? "true" : "false");
    j += ",\"approval_remaining_sec\":" + std::to_string(s.approvalRemainingSec);
    j += ",\"host_fingerprint\":\"" + EscapeJson(s.hostFingerprint) + "\"";
    j += ",\"cap_or_gen_us\":" + std::to_string(s.capOrGenUs);
    j += "}";
    return j;
}

} // namespace tabdisplay::ipc
