#include "tabdisplay_protocol.hpp"
#include "ipc_contract.hpp"
#include <cmath>
#include <cstdlib>
#include <iostream>

using namespace tabdisplay::proto;
using namespace tabdisplay::ipc;

// Non-elidable check (runs in Release builds where NDEBUG disables assert)
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::cerr << "CHECK FAILED: " #cond " at " << __FILE__ << ":" << __LINE__ << "\n"; \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

static void TestHeaderRoundTrip() {
    MessageHeader h{};
    h.type = MessageType::VideoFrame;
    h.payloadLen = 123456;
    h.sequence = 42;
    h.modeGen = 3;
    h.timestampUs = 9876543210ULL;

    auto wire = EncodeHeader(h);
    CHECK(wire[0] == 0x54 && wire[1] == 0x44);
    auto decoded = DecodeAndValidateHeader(wire.data(), wire.size());
    CHECK(decoded.has_value());
    CHECK(decoded->type == h.type);
    CHECK(decoded->payloadLen == h.payloadLen);
    CHECK(decoded->sequence == h.sequence);
    CHECK(decoded->modeGen == h.modeGen);
    CHECK(decoded->timestampUs == h.timestampUs);
}

static void TestMalformedInputs() {
    MessageHeader h{};
    h.type = MessageType::Heartbeat;
    h.payloadLen = 16;
    auto wire = EncodeHeader(h);

    auto badMagic = wire;
    badMagic[0] = 0x00;
    CHECK(!DecodeAndValidateHeader(badMagic.data(), badMagic.size()).has_value());

    auto badVer = wire;
    badVer[2] = 99;
    CHECK(!DecodeAndValidateHeader(badVer.data(), badVer.size()).has_value());

    auto oversizedCtrl = wire;
    WriteBe32(oversizedCtrl.data() + 4, 4097);
    CHECK(!DecodeAndValidateHeader(oversizedCtrl.data(), oversizedCtrl.size()).has_value());

    MessageHeader vh{};
    vh.type = MessageType::VideoFrame;
    vh.payloadLen = kMaxVideoPayload + 1;
    auto oversizedVid = EncodeHeader(vh);
    CHECK(!DecodeAndValidateHeader(oversizedVid.data(), oversizedVid.size()).has_value());

    uint8_t badInput[10] = { 99, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    CHECK(!DecodeInputEvent(badInput, 10).has_value());

    FeedbackPayload fb{ 42, 3, 987654321ULL };
    auto fbBytes = EncodeFeedback(fb);
    auto fbDec = DecodeFeedback(fbBytes.data(), fbBytes.size());
    CHECK(fbDec.has_value());
    CHECK(fbDec->frameSeq == 42 && fbDec->modeGen == 3 && fbDec->sessionId == 987654321ULL);
    CHECK(!DecodeFeedback(fbBytes.data(), 8).has_value());
    FeedbackPayload zeroSeq{ 0, 1, 123 };
    auto zeroBytes = EncodeFeedback(zeroSeq);
    CHECK(!DecodeFeedback(zeroBytes.data(), zeroBytes.size()).has_value());

    KeyEventPayload kev{ KeyAction::Unicode, 0x01, 0x41, U'Z' };
    auto kBytes = EncodeKeyEvent(kev);
    auto kDec = DecodeKeyEvent(kBytes.data(), kBytes.size());
    CHECK(kDec.has_value() && kDec->action == KeyAction::Unicode && kDec->modifiers == 0x01 && kDec->unicodeChar == U'Z');
    uint8_t badKev[8] = { 9, 0, 0, 0, 0, 0, 0, 0 };
    CHECK(!DecodeKeyEvent(badKev, 8).has_value());

    AudioConfigPayload acfg{ 48000, 2, 16 };
    auto acBytes = EncodeAudioConfig(acfg);
    auto acDec = DecodeAudioConfig(acBytes.data(), acBytes.size());
    CHECK(acDec.has_value() && acDec->sampleRate == 48000 && acDec->channels == 2 && acDec->bitsPerSample == 16);

    MessageHeader ah{};
    ah.type = MessageType::AudioFrame;
    ah.payloadLen = 4096;
    auto ahWire = EncodeHeader(ah);
    CHECK(DecodeAndValidateHeader(ahWire.data(), ahWire.size()).has_value());
}

static void TestPairingExpiryAndRevocation() {
    TrustStore store;
    store.IssueToken("tok-123", "482910", 1000);

    CHECK(!store.TryEnroll("tok-123", "000000", "fp-tab-s9", 500, true));
    CHECK(!store.IsAuthorized("fp-tab-s9"));
    CHECK(!store.TryEnroll("tok-123", "482910", "fp-tab-s9", 500, false));
    CHECK(!store.TryEnroll("tok-123", "482910", "fp-tab-s9", 1001, true));

    store.IssueToken("tok-456", "482910", 2000);
    CHECK(store.TryEnroll("tok-456", "482910", "fp-tab-s9", 1500, true));
    CHECK(store.IsAuthorized("fp-tab-s9"));
    CHECK(!store.TryEnroll("tok-456", "482910", "fp-other", 1600, true));

    store.Revoke("fp-tab-s9");
    CHECK(!store.IsAuthorized("fp-tab-s9"));
}

static void TestCoordinateTransformAndBounds() {
    CHECK(!NormalizeTouchToVideo(50.0, 540.0, 1920.0, 1080.0, 2560.0, 1600.0).has_value());
    CHECK(!NormalizeTouchToVideo(1850.0, 540.0, 1920.0, 1080.0, 2560.0, 1600.0).has_value());

    auto center = NormalizeTouchToVideo(960.0, 540.0, 1920.0, 1080.0, 2560.0, 1600.0);
    CHECK(center.has_value());

    MonitorBounds leftTablet{ -2560, 0, 2560, 1600 };
    auto physCenter = MapNormalizedToMonitor(center->first, center->second, leftTablet);
    CHECK(std::abs(physCenter.x - (-1280)) <= 1);
    CHECK(std::abs(physCenter.y - 800) <= 1);

    auto tl = NormalizeTouchToVideo(96.0, 0.0, 1920.0, 1080.0, 2560.0, 1600.0);
    auto br = NormalizeTouchToVideo(96.0 + 1728.0, 1080.0, 1920.0, 1080.0, 2560.0, 1600.0);
    CHECK(tl.has_value() && br.has_value());
    auto physTl = MapNormalizedToMonitor(tl->first, tl->second, leftTablet);
    auto physBr = MapNormalizedToMonitor(br->first, br->second, leftTablet);
    CHECK(physTl.x == -2560 && physTl.y == 0);
    CHECK(physBr.x == -1 && physBr.y == 1599);
}

static void TestSecurityAndIpcContract() {
    // Verification code determinism
    std::string c1 = DeriveVerificationCode("hostfp1", "peerkey1", "chal1");
    std::string c2 = DeriveVerificationCode("hostfp1", "peerkey1", "chal1");
    std::string c3 = DeriveVerificationCode("hostfp1", "peerkey2", "chal1");
    CHECK(c1.size() == 6 && c1 == c2 && c1 != c3);

    // Private IPv4 enforcement
    CHECK(IsPrivateOrLoopbackIpv4(0x7F000001));  // 127.0.0.1
    CHECK(IsPrivateOrLoopbackIpv4(0xC0A80132));  // 192.168.1.50
    CHECK(IsPrivateOrLoopbackIpv4(0x0A000001));  // 10.0.0.1
    CHECK(IsPrivateOrLoopbackIpv4(0xAC100001));  // 172.16.0.1
    CHECK(!IsPrivateOrLoopbackIpv4(0x08080808)); // 8.8.8.8
    CHECK(!IsPrivateOrLoopbackIpv4(0xAC200001)); // 172.32.0.1

    // IPC contract serialization
    HostStatusSnapshot snap{};
    snap.sessionId = 99;
    snap.seq = 5;
    snap.state = SessionState::Streaming;
    snap.mode = ShareMode::ShareMonitor;
    snap.transport = TransportKind::LanTls;
    snap.fps = 60.0;
    std::string json = SerializeSnapshotJson(snap);
    CHECK(json.find("\"state\":\"Streaming\"") != std::string::npos);
    CHECK(json.find("\"mode\":\"ShareMonitor\"") != std::string::npos);
    CHECK(json.find("\"transport\":\"LanTls\"") != std::string::npos);
}

int main() {
    TestHeaderRoundTrip();
    TestMalformedInputs();
    TestPairingExpiryAndRevocation();
    TestCoordinateTransformAndBounds();
    TestSecurityAndIpcContract();
    std::cout << "ALL_PROTOCOL_TESTS_PASSED\n";
    return 0;
}
