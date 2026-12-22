#include "session_handler.hpp"
#include "tabdisplay_protocol.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace tabdisplay::host;
using namespace tabdisplay::proto;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::cerr << "INTEGRATION CHECK FAILED: " #cond " at " << __FILE__ << ":" << __LINE__ << "\n"; \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

static bool SendFrameRaw(SOCKET s, MessageType t, uint32_t seq, const std::vector<uint8_t>& payload) {
    MessageHeader h{};
    h.type = t;
    h.payloadLen = static_cast<uint32_t>(payload.size());
    h.sequence = seq;
    auto hb = EncodeHeader(h);
    if (send(s, reinterpret_cast<const char*>(hb.data()), static_cast<int>(hb.size()), 0) != static_cast<int>(hb.size()))
        return false;
    if (!payload.empty()) {
        if (send(s, reinterpret_cast<const char*>(payload.data()), static_cast<int>(payload.size()), 0) != static_cast<int>(payload.size()))
            return false;
    }
    return true;
}

static bool RecvFrameRaw(SOCKET s, MessageHeader& outHdr, std::vector<uint8_t>& outPayload,
                         int* outWsaError = nullptr, bool* outSawEof = nullptr) {
    if (outWsaError) *outWsaError = 0;
    if (outSawEof) *outSawEof = false;
    uint8_t hb[kHeaderSize];
    size_t got = 0;
    while (got < kHeaderSize) {
        int n = recv(s, reinterpret_cast<char*>(hb + got), static_cast<int>(kHeaderSize - got), 0);
        if (n == 0) {
            if (outSawEof) *outSawEof = true;
            return false;
        }
        if (n < 0) {
            if (outWsaError) *outWsaError = WSAGetLastError();
            return false;
        }
        got += static_cast<size_t>(n);
    }
    auto dec = DecodeAndValidateHeader(hb, kHeaderSize);
    if (!dec.has_value()) return false;
    outHdr = *dec;
    outPayload.resize(outHdr.payloadLen);
    got = 0;
    while (got < outHdr.payloadLen) {
        int n = recv(s, reinterpret_cast<char*>(outPayload.data() + got), static_cast<int>(outHdr.payloadLen - got), 0);
        if (n == 0) {
            if (outSawEof) *outSawEof = true;
            return false;
        }
        if (n < 0) {
            if (outWsaError) *outWsaError = WSAGetLastError();
            return false;
        }
        got += static_cast<size_t>(n);
    }
    return true;
}

struct ClientDrainStats {
    int shutdownWsaError = 0;
    size_t drainedBytes = 0;
    bool sawEof = false;
    bool timedOut = false;
    int recvWsaError = 0;
    long long elapsedMs = 0;
};

static ClientDrainStats GracefulHalfCloseAndDrain(SOCKET s, int timeoutMs = 2000) {
    ClientDrainStats stats{};
    auto start = std::chrono::steady_clock::now();

    if (shutdown(s, SD_SEND) == SOCKET_ERROR) {
        stats.shutdownWsaError = WSAGetLastError();
    }

    char buf[4096];
    auto deadline = start + std::chrono::milliseconds(timeoutMs);
    while (true) {
        auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            stats.timedOut = true;
            break;
        }
        auto remainingUs = std::chrono::duration_cast<std::chrono::microseconds>(deadline - now).count();
        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(s, &readSet);
        timeval tv{};
        tv.tv_sec = static_cast<long>(remainingUs / 1000000);
        tv.tv_usec = static_cast<long>(remainingUs % 1000000);

        int ready = select(0, &readSet, nullptr, nullptr, &tv);
        if (ready == 0) {
            stats.timedOut = true;
            break;
        }
        if (ready == SOCKET_ERROR) {
            stats.recvWsaError = WSAGetLastError();
            break;
        }

        int n = recv(s, buf, sizeof(buf), 0);
        if (n > 0) {
            stats.drainedBytes += static_cast<size_t>(n);
            continue;
        }
        if (n == 0) {
            stats.sawEof = true;
            break;
        }
        stats.recvWsaError = WSAGetLastError();
        break;
    }

    stats.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    return stats;
}

struct HarnessMetrics {
    int approvalPrompts = 0;
    int monitorCreations = 0;
    int transmittedVideoFrames = 0;
    int injectedInputs = 0;
    int releasedInputs = 0;
    int destroyedMonitors = 0;
    int serverPacketsHandled = 0;
    bool serverSawEof = false;
    bool serverStoppedByHandler = false;
    int serverLastWsaError = 0;
    int clientShutdownWsaError = 0;
    size_t clientDrainedBytes = 0;
    bool clientDrainSawEof = false;
    bool clientDrainTimedOut = false;
    int clientDrainWsaError = 0;
    long long clientDrainElapsedMs = 0;
};

static void DumpMetrics(std::ostream& os, const char* scenario, const HarnessMetrics& m) {
    os << "  scenario=" << scenario
       << " approvalPrompts=" << m.approvalPrompts
       << " monitorCreations=" << m.monitorCreations
       << " transmittedVideoFrames=" << m.transmittedVideoFrames
       << " injectedInputs=" << m.injectedInputs
       << " releasedInputs=" << m.releasedInputs
       << " destroyedMonitors=" << m.destroyedMonitors
       << " serverPacketsHandled=" << m.serverPacketsHandled
       << " serverSawEof=" << m.serverSawEof
       << " serverStoppedByHandler=" << m.serverStoppedByHandler
       << " serverLastWsaError=" << m.serverLastWsaError
       << " clientShutdownWsaError=" << m.clientShutdownWsaError
       << " clientDrainedBytes=" << m.clientDrainedBytes
       << " clientDrainSawEof=" << m.clientDrainSawEof
       << " clientDrainTimedOut=" << m.clientDrainTimedOut
       << " clientDrainWsaError=" << m.clientDrainWsaError
       << " clientDrainElapsedMs=" << m.clientDrainElapsedMs
       << "\n";
}

#define CHECK_METRICS(cond, scenario, metrics)                                   \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::cerr << "INTEGRATION CHECK FAILED: " #cond " at " << __FILE__ << ":" << __LINE__ << "\n"; \
            DumpMetrics(std::cerr, (scenario), (metrics));                       \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

static HarnessMetrics RunServerClientScenario(
    const std::wstring& trustPath,
    const std::string& hostFp,
    uint64_t serverStartSec,
    uint64_t packetNowSec,
    std::function<ApprovalResult(const std::string&, const std::string&, bool)> decisionFn,
    std::function<void(SOCKET, const std::string& challenge)> clientFn,
    bool revokeAfterFirstInput = false,
    bool disableControlAfterFirstInput = false,
    bool verifyCannotEscalateViewOnly = false) {

    HarnessMetrics metrics{};
    SOCKET listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = 0; // Ephemeral loopback port only
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    CHECK(bind(listenSock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    int addrLen = sizeof(addr);
    CHECK(getsockname(listenSock, reinterpret_cast<sockaddr*>(&addr), &addrLen) == 0);
    CHECK(listen(listenSock, 1) == 0);

    std::thread serverThread([&]() {
        SOCKET cli = accept(listenSock, nullptr, nullptr);
        CHECK(cli != INVALID_SOCKET);

        PersistentTrustStore store(trustPath);
        CHECK(store.Load());
        HostSessionHandler handler(store, hostFp, /*allowUnauthViewOnlyDemo=*/false);

        SessionCallbacks cbs{};
        cbs.onNowSec = [&]() { return packetNowSec; };
        cbs.onApprovalDecision = [&](const std::string& devId, const std::string& devName,
                                     const std::string&, bool reqCtrl, uint64_t) {
            metrics.approvalPrompts++;
            return decisionFn(devId, devName, reqCtrl);
        };
        cbs.onSendPacket = [&](const MessageHeader& h, const std::vector<uint8_t>& p) {
            return SendFrameRaw(cli, h.type, h.sequence, p);
        };
        cbs.onAuthorizedCreateMonitorAndStart = [&]() {
            metrics.monitorCreations++;
            if (verifyCannotEscalateViewOnly) {
                CHECK(!handler.SetControlPermission(true));
                CHECK(!handler.IsInputAuthorized());
            }
            if (handler.IsVideoAuthorized()) {
                std::vector<uint8_t> fakeAu = { 0x01, 0x00, 0x00, 0x00, 0x01, 0x65 };
                SendFrameRaw(cli, MessageType::VideoFrame, 99, fakeAu);
                metrics.transmittedVideoFrames++;
            }
        };
        cbs.onInjectInput = [&](const InputEventPayload&) {
            metrics.injectedInputs++;
            if (disableControlAfterFirstInput && metrics.injectedInputs == 1) {
                handler.SetControlPermission(false);
            }
            if (revokeAfterFirstInput && metrics.injectedInputs == 1) {
                handler.RevokeAndTerminate();
            }
        };
        cbs.onReleaseAllInputs = [&]() { metrics.releasedInputs++; };
        cbs.onDestroyMonitor = [&]() { metrics.destroyedMonitors++; };

        handler.StartSession(serverStartSec, cbs, 777);

        MessageHeader h{};
        std::vector<uint8_t> p;
        while (RecvFrameRaw(cli, h, p, &metrics.serverLastWsaError, &metrics.serverSawEof)) {
            metrics.serverPacketsHandled++;
            if (!handler.HandleIncomingPacket(h, p, packetNowSec)) {
                metrics.serverStoppedByHandler = true;
                break;
            }
        }
        closesocket(cli);
    });

    SOCKET cSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(connect(cSock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);

    MessageHeader chHdr{};
    std::vector<uint8_t> chBuf;
    CHECK(RecvFrameRaw(cSock, chHdr, chBuf) && chHdr.type == MessageType::AuthChallenge);
    std::string challenge(chBuf.begin(), chBuf.end());

    clientFn(cSock, challenge);

    // Half-close write direction and drain server replies so closesocket() does not emit TCP RST
    auto drain = GracefulHalfCloseAndDrain(cSock, 2000);
    closesocket(cSock);
    serverThread.join();
    closesocket(listenSock);

    metrics.clientShutdownWsaError = drain.shutdownWsaError;
    metrics.clientDrainedBytes = drain.drainedBytes;
    metrics.clientDrainSawEof = drain.sawEof;
    metrics.clientDrainTimedOut = drain.timedOut;
    metrics.clientDrainWsaError = drain.recvWsaError;
    metrics.clientDrainElapsedMs = drain.elapsedMs;
    return metrics;
}

int main() {
    WSADATA wsa{};
    CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);

    std::wstring trustPath = L"integ_test_trust.dat";
    std::filesystem::remove(trustPath);

    const std::string hostFp = "00112233445566778899aabbccddeeff";
    const std::string devId = "tab-s9-integ";
    const std::string devKey = "deadbeefcafebabe0123456789abcdef";

    // 1. Denied pairing -> 0 monitors, 0 frames, 0 inputs
    {
        auto m = RunServerClientScenario(
            trustPath, hostFp, 1000, 1000,
            [](const std::string&, const std::string&, bool) { return ApprovalResult{ false, false, false }; },
            [&](SOCKET s, const std::string& ch) {
                std::string req = ch + "|" + devId + "|TabS9|" + devKey + "|1";
                SendFrameRaw(s, MessageType::PairRequest, 1, std::vector<uint8_t>(req.begin(), req.end()));
                auto inp = EncodeInputEvent(InputEventPayload{ InputAction::Down, 0, 1000, 1000, 0, 0 });
                SendFrameRaw(s, MessageType::InputEvent, 2, std::vector<uint8_t>(inp.begin(), inp.end()));
            });
        CHECK_METRICS(m.monitorCreations == 0 && m.transmittedVideoFrames == 0 && m.injectedInputs == 0,
                      "1.denied_pairing", m);
        CHECK_METRICS(!m.clientDrainTimedOut, "1.denied_pairing_drain", m);
    }

    // 2. Unauthorized packet before pairing -> 0 monitors, 0 frames, 0 inputs
    {
        auto m = RunServerClientScenario(
            trustPath, hostFp, 1100, 1100,
            [](const std::string&, const std::string&, bool) { return ApprovalResult{ true, true, false }; },
            [&](SOCKET s, const std::string&) {
                auto inp = EncodeInputEvent(InputEventPayload{ InputAction::Down, 0, 1000, 1000, 0, 0 });
                SendFrameRaw(s, MessageType::InputEvent, 1, std::vector<uint8_t>(inp.begin(), inp.end()));
            });
        CHECK_METRICS(m.approvalPrompts == 0 && m.monitorCreations == 0 && m.transmittedVideoFrames == 0 && m.injectedInputs == 0,
                      "2.unauth_packet", m);
        CHECK_METRICS(!m.clientDrainTimedOut, "2.unauth_packet_drain", m);
    }

    // 3. Expired challenge (> 120s) -> 0 approval prompts, 0 monitors, 0 frames, 0 inputs
    {
        auto m = RunServerClientScenario(
            trustPath, hostFp, 1200, 1325,
            [](const std::string&, const std::string&, bool) { return ApprovalResult{ true, true, false }; },
            [&](SOCKET s, const std::string& ch) {
                std::string req = ch + "|" + devId + "|TabS9|" + devKey + "|1";
                SendFrameRaw(s, MessageType::PairRequest, 1, std::vector<uint8_t>(req.begin(), req.end()));
            });
        CHECK_METRICS(m.approvalPrompts == 0 && m.monitorCreations == 0 && m.transmittedVideoFrames == 0 && m.injectedInputs == 0,
                      "3.expired_challenge", m);
        CHECK_METRICS(!m.clientDrainTimedOut, "3.expired_challenge_drain", m);
    }

    // 4. Viewer requests control, PC approves View-Only -> 1 monitor, 1 frame, 0 inputs, no escalation, no persisted trust
    {
        auto m = RunServerClientScenario(
            trustPath, hostFp, 2000, 2000,
            [](const std::string&, const std::string&, bool) { return ApprovalResult{ true, false, false }; },
            [&](SOCKET s, const std::string& ch) {
                std::string req = ch + "|" + devId + "|TabS9|" + devKey + "|1";
                SendFrameRaw(s, MessageType::PairRequest, 1, std::vector<uint8_t>(req.begin(), req.end()));
                auto inp = EncodeInputEvent(InputEventPayload{ InputAction::Down, 0, 1000, 1000, 0, 0 });
                SendFrameRaw(s, MessageType::InputEvent, 2, std::vector<uint8_t>(inp.begin(), inp.end()));
                SendFrameRaw(s, MessageType::Close, 3, {});
            },
            /*revokeAfterFirstInput=*/false,
            /*disableControlAfterFirstInput=*/false,
            /*verifyCannotEscalateViewOnly=*/true);
        CHECK_METRICS(m.monitorCreations == 1 && m.transmittedVideoFrames == 1 && m.injectedInputs == 0,
                      "4.view_only", m);
        CHECK_METRICS(!m.clientDrainTimedOut, "4.view_only_drain", m);
        PersistentTrustStore verifyStore(trustPath);
        CHECK(verifyStore.Load());
        CHECK(verifyStore.ListDevices().empty());
    }

    // 5. AuthProof is always rejected even if TrustStore has an entry -> 0 monitors, 0 frames, 0 inputs
    {
        PersistentTrustStore store(trustPath);
        CHECK(store.Load());
        TrustedDeviceRecord legacyRec{};
        legacyRec.deviceId = devId;
        legacyRec.deviceName = "TabS9";
        legacyRec.publicKeyHex = devKey;
        legacyRec.controlAllowed = true;
        legacyRec.revoked = false;
        legacyRec.enrolledAtEpochSec = 2500;
        CHECK(store.EnrollDevice(legacyRec));

        auto m = RunServerClientScenario(
            trustPath, hostFp, 3000, 3000,
            [](const std::string&, const std::string&, bool) { return ApprovalResult{ true, true, false }; },
            [&](SOCKET s, const std::string& ch) {
                std::string proof = PersistentTrustStore::ComputeHmacSha256Hex(devKey, ch + "|" + hostFp + "|" + devId);
                std::string auth = devId + "|" + devKey + "|" + hostFp + "|" + proof;
                SendFrameRaw(s, MessageType::AuthProof, 1, std::vector<uint8_t>(auth.begin(), auth.end()));
                MessageHeader respHdr{};
                std::vector<uint8_t> respPayload;
                CHECK(RecvFrameRaw(s, respHdr, respPayload) && respHdr.type == MessageType::PairResponse);
                std::string resp(respPayload.begin(), respPayload.end());
                CHECK(resp == "DENIED|PAIRING_REQUIRED");
            });
        CHECK_METRICS(m.approvalPrompts == 0 && m.monitorCreations == 0 && m.transmittedVideoFrames == 0 && m.injectedInputs == 0,
                      "5.auth_proof_rejected", m);
        CHECK_METRICS(!m.clientDrainTimedOut, "5.auth_proof_rejected_drain", m);
        std::filesystem::remove(trustPath);
    }

    // 6. Approved with control + live view-only toggle
    {
        auto m = RunServerClientScenario(
            trustPath, hostFp, 4000, 4000,
            [](const std::string&, const std::string&, bool reqCtrl) { return ApprovalResult{ true, reqCtrl, false }; },
            [&](SOCKET s, const std::string& ch) {
                std::string req = ch + "|" + devId + "|TabS9|" + devKey + "|1";
                SendFrameRaw(s, MessageType::PairRequest, 1, std::vector<uint8_t>(req.begin(), req.end()));
                auto inp = EncodeInputEvent(InputEventPayload{ InputAction::Down, 0, 1000, 1000, 0, 0 });
                SendFrameRaw(s, MessageType::InputEvent, 2, std::vector<uint8_t>(inp.begin(), inp.end()));
                // Second input arrives after control is toggled off -> must be dropped
                SendFrameRaw(s, MessageType::InputEvent, 3, std::vector<uint8_t>(inp.begin(), inp.end()));
                SendFrameRaw(s, MessageType::Close, 4, {});
            },
            /*revokeAfterFirstInput=*/false,
            /*disableControlAfterFirstInput=*/true);
        CHECK_METRICS(m.monitorCreations == 1 && m.transmittedVideoFrames == 1,
                      "6.live_view_only_toggle_setup", m);
        CHECK_METRICS(m.injectedInputs == 1 && m.releasedInputs >= 1,
                      "6.live_view_only_toggle_inputs", m);
        CHECK_METRICS(!m.clientDrainTimedOut, "6.live_view_only_toggle_drain", m);
    }

    // 7. Fresh PC approval with control -> input authorized -> live revoke tears down monitor and releases inputs
    {
        auto m = RunServerClientScenario(
            trustPath, hostFp, 4500, 4500,
            [](const std::string&, const std::string&, bool reqCtrl) { return ApprovalResult{ true, reqCtrl, false }; },
            [&](SOCKET s, const std::string& ch) {
                std::string req = ch + "|" + "ephemeral-dev-4500" + "|TabS9|" + "nonce-4500" + "|1";
                SendFrameRaw(s, MessageType::PairRequest, 1, std::vector<uint8_t>(req.begin(), req.end()));
                auto inp = EncodeInputEvent(InputEventPayload{ InputAction::Down, 0, 1000, 1000, 0, 0 });
                SendFrameRaw(s, MessageType::InputEvent, 2, std::vector<uint8_t>(inp.begin(), inp.end()));
                SendFrameRaw(s, MessageType::InputEvent, 3, std::vector<uint8_t>(inp.begin(), inp.end()));
            },
            /*revokeAfterFirstInput=*/true,
            /*disableControlAfterFirstInput=*/false);
        CHECK_METRICS(m.approvalPrompts == 1 && m.monitorCreations == 1 && m.transmittedVideoFrames == 1,
                      "7.live_revoke_setup", m);
        CHECK_METRICS(m.injectedInputs == 1 && m.releasedInputs >= 1 && m.destroyedMonitors == 1,
                      "7.live_revoke_teardown", m);
        CHECK_METRICS(!m.clientDrainTimedOut, "7.live_revoke_drain", m);
    }

    // 8. Exact session_id required for approval / denial commands
    {
        CHECK(!IsExactSessionMatch(0, 777));
        CHECK(!IsExactSessionMatch(776, 777));
        CHECK(!IsExactSessionMatch(777, 0));
        CHECK(IsExactSessionMatch(777, 777));
    }

    // 9. Idle unauthenticated client + Stop wakes authSyncCv immediately (no indefinite wait)
    {
        SOCKET listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = 0;
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        CHECK(bind(listenSock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        int addrLen = sizeof(addr);
        CHECK(getsockname(listenSock, reinterpret_cast<sockaddr*>(&addr), &addrLen) == 0);
        CHECK(listen(listenSock, 1) == 0);

        AuthSyncSignal authSync;
        std::atomic<bool> stopRequested{ false };
        std::atomic<bool> serverFinished{ false };
        HarnessMetrics metrics{};

        std::thread serverThread([&]() {
            SOCKET cli = accept(listenSock, nullptr, nullptr);
            CHECK(cli != INVALID_SOCKET);

            PersistentTrustStore store(trustPath);
            CHECK(store.Load());
            HostSessionHandler handler(store, hostFp, /*allowUnauthViewOnlyDemo=*/false);

            SessionCallbacks cbs{};
            cbs.onNowSec = []() { return 6000ULL; };
            cbs.onApprovalDecision = [&](const std::string&, const std::string&, const std::string&, bool, uint64_t) {
                metrics.approvalPrompts++;
                return ApprovalResult{ false, false, false };
            };
            cbs.onSendPacket = [&](const MessageHeader& h, const std::vector<uint8_t>& p) {
                return SendFrameRaw(cli, h.type, h.sequence, p);
            };
            cbs.onAuthorizedCreateMonitorAndStart = [&]() {
                metrics.monitorCreations++;
                authSync.MarkAuthComplete();
            };

            handler.StartSession(6000, cbs, 888);

            std::thread reader([&]() {
                MessageHeader h{};
                std::vector<uint8_t> p;
                while (!stopRequested.load() && RecvFrameRaw(cli, h, p)) {
                    if (!handler.HandleIncomingPacket(h, p, 6000)) break;
                }
                authSync.MarkDisconnected();
            });

            authSync.WaitUntilResolved(stopRequested);
            shutdown(cli, SD_BOTH);
            closesocket(cli);
            if (reader.joinable()) reader.join();
            handler.Terminate(false);
            serverFinished.store(true);
        });

        SOCKET cSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        CHECK(connect(cSock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);

        MessageHeader chHdr{};
        std::vector<uint8_t> chBuf;
        CHECK(RecvFrameRaw(cSock, chHdr, chBuf) && chHdr.type == MessageType::AuthChallenge);

        // Client stays idle without pairing; simulate user pressing Stop
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        auto t0 = std::chrono::steady_clock::now();
        authSync.NotifyStop(stopRequested);

        serverThread.join();
        auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        CHECK_METRICS(serverFinished.load(), "9.idle_stop_finished", metrics);
        CHECK_METRICS(elapsedMs < 2000, "9.idle_stop_elapsed", metrics);
        CHECK_METRICS(metrics.approvalPrompts == 0 && metrics.monitorCreations == 0,
                      "9.idle_stop_counts", metrics);

        closesocket(cSock);
        closesocket(listenSock);
    }

    std::filesystem::remove(trustPath);
    WSACleanup();
    std::cout << "ALL_SESSION_INTEGRATION_TESTS_PASSED\n";
    return 0;
}
