#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace tabdisplay::proto {

constexpr uint16_t kMagic = 0x5444; // "TD"
constexpr uint8_t kProtocolVersion = 1;
constexpr size_t kHeaderSize = 24;
constexpr uint32_t kMaxControlPayload = 4096;
constexpr uint32_t kMaxAudioPayload = 65536;
constexpr uint32_t kMaxVideoPayload = 16u * 1024u * 1024u;

enum class MessageType : uint8_t {
    Hello = 0x01,
    PairRequest = 0x02,
    PairResponse = 0x03,
    ModeSet = 0x04,
    AvcConfig = 0x05,
    VideoFrame = 0x06,
    IdrRequest = 0x07,
    Heartbeat = 0x08,
    InputEvent = 0x09,
    Feedback = 0x0A,
    Close = 0x0B,
    ScreenBlank = 0x0C,
    AuthChallenge = 0x0D,
    AuthProof = 0x0E,
    KeyEvent = 0x0F,
    ClipboardSync = 0x10,
    AudioConfig = 0x11,
    AudioFrame = 0x12,
};

enum class VideoFlags : uint8_t {
    None = 0,
    Idr = 1 << 0,
    ConfigIncluded = 1 << 1,
};

enum class InputAction : uint8_t {
    Move = 0,
    Down = 1,
    Up = 2,
    RightClick = 3,
    Scroll = 4,
    CancelAll = 5,
};

struct MessageHeader {
    uint16_t magic = kMagic;
    uint8_t version = kProtocolVersion;
    MessageType type = MessageType::Heartbeat;
    uint32_t payloadLen = 0;
    uint32_t sequence = 0;
    uint32_t modeGen = 0;
    uint64_t timestampUs = 0;
};

struct ModeSetPayload {
    uint16_t width = 2560;
    uint16_t height = 1600;
    uint16_t refreshHz = 60;
    uint16_t codec = 1; // 1 = H.264 Annex-B
};

struct InputEventPayload {
    InputAction action = InputAction::Move;
    uint8_t pointerId = 0;
    uint16_t normX = 0; // [0..65535] within rendered video rect
    uint16_t normY = 0; // [0..65535] within rendered video rect
    int16_t scrollDeltaX = 0;
    int16_t scrollDeltaY = 0;
};

enum class KeyAction : uint8_t {
    Up = 0,
    Down = 1,
    Unicode = 2,
};

struct KeyEventPayload {
    KeyAction action = KeyAction::Down;
    uint8_t modifiers = 0; // bit0=Ctrl, bit1=Shift, bit2=Alt, bit3=Win
    uint16_t vkCode = 0;
    uint32_t unicodeChar = 0;
};

struct AudioConfigPayload {
    uint32_t sampleRate = 48000;
    uint16_t channels = 2;
    uint16_t bitsPerSample = 16;
};

struct FeedbackPayload {
    uint32_t frameSeq = 0;
    uint32_t modeGen = 0;
    uint64_t sessionId = 0;
};

inline void WriteBe16(uint8_t* dst, uint16_t v) {
    dst[0] = static_cast<uint8_t>((v >> 8) & 0xFF);
    dst[1] = static_cast<uint8_t>(v & 0xFF);
}

inline void WriteBe32(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    dst[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    dst[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    dst[3] = static_cast<uint8_t>(v & 0xFF);
}

inline void WriteBe64(uint8_t* dst, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        dst[i] = static_cast<uint8_t>((v >> (56 - i * 8)) & 0xFF);
    }
}

inline uint16_t ReadBe16(const uint8_t* src) {
    return static_cast<uint16_t>((uint16_t(src[0]) << 8) | uint16_t(src[1]));
}

inline uint32_t ReadBe32(const uint8_t* src) {
    return (uint32_t(src[0]) << 24) | (uint32_t(src[1]) << 16) |
           (uint32_t(src[2]) << 8) | uint32_t(src[3]);
}

inline uint64_t ReadBe64(const uint8_t* src) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v = (v << 8) | uint64_t(src[i]);
    }
    return v;
}

inline uint32_t MaxPayloadForType(MessageType t) {
    switch (t) {
        case MessageType::VideoFrame:
        case MessageType::AvcConfig:
            return kMaxVideoPayload;
        case MessageType::AudioFrame:
            return kMaxAudioPayload;
        case MessageType::Hello:
        case MessageType::PairRequest:
        case MessageType::PairResponse:
        case MessageType::ModeSet:
        case MessageType::IdrRequest:
        case MessageType::Heartbeat:
        case MessageType::InputEvent:
        case MessageType::Feedback:
        case MessageType::Close:
        case MessageType::ScreenBlank:
        case MessageType::AuthChallenge:
        case MessageType::AuthProof:
        case MessageType::KeyEvent:
        case MessageType::ClipboardSync:
        case MessageType::AudioConfig:
            return kMaxControlPayload;
    }
    return 0; // Unknown message type rejected
}

inline std::array<uint8_t, kHeaderSize> EncodeHeader(const MessageHeader& h) {
    std::array<uint8_t, kHeaderSize> buf{};
    WriteBe16(buf.data() + 0, h.magic);
    buf[2] = h.version;
    buf[3] = static_cast<uint8_t>(h.type);
    WriteBe32(buf.data() + 4, h.payloadLen);
    WriteBe32(buf.data() + 8, h.sequence);
    WriteBe32(buf.data() + 12, h.modeGen);
    WriteBe64(buf.data() + 16, h.timestampUs);
    return buf;
}

inline std::optional<MessageHeader> DecodeAndValidateHeader(const uint8_t* data, size_t len) {
    if (!data || len < kHeaderSize) return std::nullopt;
    MessageHeader h{};
    h.magic = ReadBe16(data + 0);
    h.version = data[2];
    h.type = static_cast<MessageType>(data[3]);
    h.payloadLen = ReadBe32(data + 4);
    h.sequence = ReadBe32(data + 8);
    h.modeGen = ReadBe32(data + 12);
    h.timestampUs = ReadBe64(data + 16);

    if (h.magic != kMagic) return std::nullopt;
    if (h.version != kProtocolVersion) return std::nullopt;
    uint32_t maxAllowed = MaxPayloadForType(h.type);
    if (maxAllowed == 0 || h.payloadLen > maxAllowed) return std::nullopt;
    return h;
}

inline std::array<uint8_t, 8> EncodeModeSet(const ModeSetPayload& m) {
    std::array<uint8_t, 8> buf{};
    WriteBe16(buf.data() + 0, m.width);
    WriteBe16(buf.data() + 2, m.height);
    WriteBe16(buf.data() + 4, m.refreshHz);
    WriteBe16(buf.data() + 6, m.codec);
    return buf;
}

inline std::optional<ModeSetPayload> DecodeModeSet(const uint8_t* data, size_t len) {
    if (!data || len != 8) return std::nullopt;
    ModeSetPayload m{};
    m.width = ReadBe16(data + 0);
    m.height = ReadBe16(data + 2);
    m.refreshHz = ReadBe16(data + 4);
    m.codec = ReadBe16(data + 6);
    if (m.width == 0 || m.height == 0 || m.refreshHz == 0) return std::nullopt;
    return m;
}

inline std::array<uint8_t, 10> EncodeInputEvent(const InputEventPayload& ev) {
    std::array<uint8_t, 10> buf{};
    buf[0] = static_cast<uint8_t>(ev.action);
    buf[1] = ev.pointerId;
    WriteBe16(buf.data() + 2, ev.normX);
    WriteBe16(buf.data() + 4, ev.normY);
    WriteBe16(buf.data() + 6, static_cast<uint16_t>(ev.scrollDeltaX));
    WriteBe16(buf.data() + 8, static_cast<uint16_t>(ev.scrollDeltaY));
    return buf;
}

inline std::optional<InputEventPayload> DecodeInputEvent(const uint8_t* data, size_t len) {
    if (!data || len != 10) return std::nullopt;
    if (data[0] > static_cast<uint8_t>(InputAction::CancelAll)) return std::nullopt;
    InputEventPayload ev{};
    ev.action = static_cast<InputAction>(data[0]);
    ev.pointerId = data[1];
    ev.normX = ReadBe16(data + 2);
    ev.normY = ReadBe16(data + 4);
    ev.scrollDeltaX = static_cast<int16_t>(ReadBe16(data + 6));
    ev.scrollDeltaY = static_cast<int16_t>(ReadBe16(data + 8));
    return ev;
}

inline std::array<uint8_t, 8> EncodeKeyEvent(const KeyEventPayload& kev) {
    std::array<uint8_t, 8> buf{};
    buf[0] = static_cast<uint8_t>(kev.action);
    buf[1] = kev.modifiers;
    WriteBe16(buf.data() + 2, kev.vkCode);
    WriteBe32(buf.data() + 4, kev.unicodeChar);
    return buf;
}

inline std::optional<KeyEventPayload> DecodeKeyEvent(const uint8_t* data, size_t len) {
    if (!data || len != 8) return std::nullopt;
    if (data[0] > static_cast<uint8_t>(KeyAction::Unicode)) return std::nullopt;
    KeyEventPayload kev{};
    kev.action = static_cast<KeyAction>(data[0]);
    kev.modifiers = data[1];
    kev.vkCode = ReadBe16(data + 2);
    kev.unicodeChar = ReadBe32(data + 4);
    return kev;
}

inline std::array<uint8_t, 8> EncodeAudioConfig(const AudioConfigPayload& cfg) {
    std::array<uint8_t, 8> buf{};
    WriteBe32(buf.data() + 0, cfg.sampleRate);
    WriteBe16(buf.data() + 4, cfg.channels);
    WriteBe16(buf.data() + 6, cfg.bitsPerSample);
    return buf;
}

inline std::optional<AudioConfigPayload> DecodeAudioConfig(const uint8_t* data, size_t len) {
    if (!data || len != 8) return std::nullopt;
    AudioConfigPayload cfg{};
    cfg.sampleRate = ReadBe32(data + 0);
    cfg.channels = ReadBe16(data + 4);
    cfg.bitsPerSample = ReadBe16(data + 6);
    if (cfg.sampleRate == 0 || cfg.channels == 0 || cfg.bitsPerSample == 0) return std::nullopt;
    return cfg;
}

inline std::array<uint8_t, 16> EncodeFeedback(const FeedbackPayload& fb) {
    std::array<uint8_t, 16> buf{};
    WriteBe32(buf.data() + 0, fb.frameSeq);
    WriteBe32(buf.data() + 4, fb.modeGen);
    WriteBe64(buf.data() + 8, fb.sessionId);
    return buf;
}

inline std::optional<FeedbackPayload> DecodeFeedback(const uint8_t* data, size_t len) {
    if (!data || len != 16) return std::nullopt;
    FeedbackPayload fb{};
    fb.frameSeq = ReadBe32(data + 0);
    fb.modeGen = ReadBe32(data + 4);
    fb.sessionId = ReadBe64(data + 8);
    if (fb.frameSeq == 0 || fb.modeGen == 0) return std::nullopt;
    return fb;
}

// --- Coordinate Normalization & Physical Monitor Mapping ---

struct MonitorBounds {
    int32_t originX = 0;
    int32_t originY = 0;
    int32_t width = 2560;
    int32_t height = 1600;
};

struct PhysicalPoint {
    int32_t x = 0;
    int32_t y = 0;
};

// Maps touch (touchX, touchY) in a surface of (surfaceW, surfaceH) displaying a
// centered aspect-preserving video of (videoW, videoH) to normalized [0..65535].
// Returns std::nullopt if the touch lands in letterbox/pillarbox black bars.
inline std::optional<std::pair<uint16_t, uint16_t>> NormalizeTouchToVideo(
    double touchX, double touchY,
    double surfaceW, double surfaceH,
    double videoW, double videoH) {
    if (surfaceW <= 0 || surfaceH <= 0 || videoW <= 0 || videoH <= 0) return std::nullopt;

    double scale = (std::min)(surfaceW / videoW, surfaceH / videoH);
    double rectW = videoW * scale;
    double rectH = videoH * scale;
    double rectX = (surfaceW - rectW) * 0.5;
    double rectY = (surfaceH - rectH) * 0.5;

    if (touchX < rectX || touchX > rectX + rectW || touchY < rectY || touchY > rectY + rectH) {
        return std::nullopt; // Black bar rejected
    }

    double u = (touchX - rectX) / rectW;
    double v = (touchY - rectY) / rectH;
    uint16_t nx = static_cast<uint16_t>(u * 65535.0 + 0.5);
    uint16_t ny = static_cast<uint16_t>(v * 65535.0 + 0.5);
    return std::make_pair(nx, ny);
}

inline PhysicalPoint MapNormalizedToMonitor(uint16_t normX, uint16_t normY, const MonitorBounds& bounds) {
    double u = static_cast<double>(normX) / 65535.0;
    double v = static_cast<double>(normY) / 65535.0;
    int32_t px = bounds.originX + static_cast<int32_t>(u * static_cast<double>(bounds.width - 1) + 0.5);
    int32_t py = bounds.originY + static_cast<int32_t>(v * static_cast<double>(bounds.height - 1) + 0.5);
    return { px, py };
}

// --- Pairing & Key Revocation State Machine ---

struct PairingToken {
    std::string token;
    std::string pin;
    uint64_t expiresAtMs = 0;
    bool consumed = false;
};

class TrustStore {
public:
    void IssueToken(std::string token, std::string pin, uint64_t expiresAtMs) {
        m_pending = PairingToken{ std::move(token), std::move(pin), expiresAtMs, false };
    }

    bool TryEnroll(const std::string& token, const std::string& pin, const std::string& deviceKeyFingerprint,
                   uint64_t nowMs, bool userApproved) {
        if (!m_pending.has_value()) return false;
        if (m_pending->consumed || nowMs > m_pending->expiresAtMs) return false;
        if (m_pending->token != token || m_pending->pin != pin) return false;
        if (!userApproved) return false;

        m_pending->consumed = true;
        m_revokedKeys.erase(deviceKeyFingerprint);
        m_trustedKeys.insert(deviceKeyFingerprint);
        return true;
    }

    bool IsAuthorized(const std::string& deviceKeyFingerprint) const {
        return m_trustedKeys.count(deviceKeyFingerprint) > 0 &&
               m_revokedKeys.count(deviceKeyFingerprint) == 0;
    }

    void Revoke(const std::string& deviceKeyFingerprint) {
        m_trustedKeys.erase(deviceKeyFingerprint);
        m_revokedKeys.insert(deviceKeyFingerprint);
    }

private:
    std::optional<PairingToken> m_pending;
    std::unordered_set<std::string> m_trustedKeys;
    std::unordered_set<std::string> m_revokedKeys;
};

// Deterministic 6-digit camera-free comparison code derived from authenticated handshake
// inputs (host fingerprint + peer public key + challenge). Never used as an encryption key.
inline std::string DeriveVerificationCode(
    const std::string& hostFingerprint,
    const std::string& peerKey,
    const std::string& challenge) {
    uint64_t h = 14695981039346656037ULL;
    auto mix = [&](const std::string& s) {
        for (unsigned char c : s) {
            h ^= c;
            h *= 1099511628211ULL;
        }
        h ^= 0xFF;
        h *= 1099511628211ULL;
    };
    mix(hostFingerprint);
    mix(peerKey);
    mix(challenge);
    uint32_t code = static_cast<uint32_t>(h % 1000000ULL);
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%06u", code);
    return std::string(buf);
}

inline bool IsPrivateOrLoopbackIpv4(uint32_t ipv4HostOrder) {
    uint8_t a = static_cast<uint8_t>((ipv4HostOrder >> 24) & 0xFF);
    uint8_t b = static_cast<uint8_t>((ipv4HostOrder >> 16) & 0xFF);
    if (a == 127) return true;                          // 127.0.0.0/8 loopback
    if (a == 10) return true;                           // 10.0.0.0/8 RFC1918
    if (a == 172 && b >= 16 && b <= 31) return true;    // 172.16.0.0/12 RFC1918
    if (a == 192 && b == 168) return true;              // 192.168.0.0/16 RFC1918
    if (a == 169 && b == 254) return true;              // 169.254.0.0/16 link-local
    return false;
}

// Shared Annex-B H.264 test vector (Baseline 2560x1600 SPS + PPS)
inline const std::vector<uint8_t>& TestAvcConfigVector() {
    static const std::vector<uint8_t> vec = {
        0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xC0, 0x33, 0xDA, 0x02, 0x80, 0x2D, 0x88,
        0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x3C, 0x80
    };
    return vec;
}

} // namespace tabdisplay::proto
