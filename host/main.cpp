#include "h264_encoder.hpp"
#include "dxgi_capture.hpp"
#include "driver_broker.hpp"
#include "amyuni_display.hpp"
#include "input_injector.hpp"
#include "named_pipe_server.hpp"
#include "trust_store.hpp"
#include "auth_session.hpp"
#include "session_handler.hpp"
#include "tls_transport.hpp"
#include "lan_discovery.hpp"
#include "audio_capture.hpp"
#include "web_viewer_server.hpp"
#include "usb_aoa.hpp"
#include "window_capture.hpp"
#include "display_topology.hpp"
#include "tabdisplay_protocol.hpp"
#include "ipc_contract.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mmsystem.h>
#include <d3d11.h>
#include <mfapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace tabdisplay::proto;
using namespace tabdisplay::ipc;

namespace {

constexpr uint8_t kSegDigits[10] = {
    0b0111111, 0b0000110, 0b1011011, 0b1001111, 0b1100110,
    0b1101101, 0b1111101, 0b0000111, 0b1111111, 0b1101111
};

void FillRectBgra(std::vector<uint8_t>& buf, uint32_t w, uint32_t h,
                  int32_t x, int32_t y, int32_t rw, int32_t rh,
                  uint8_t b, uint8_t g, uint8_t r) {
    int32_t x0 = std::max<int32_t>(0, x);
    int32_t y0 = std::max<int32_t>(0, y);
    int32_t x1 = std::min<int32_t>(static_cast<int32_t>(w), x + rw);
    int32_t y1 = std::min<int32_t>(static_cast<int32_t>(h), y + rh);
    for (int32_t py = y0; py < y1; ++py) {
        uint8_t* row = buf.data() + (static_cast<size_t>(py) * w + x0) * 4;
        for (int32_t px = x0; px < x1; ++px) {
            row[0] = b; row[1] = g; row[2] = r; row[3] = 255;
            row += 4;
        }
    }
}

void Draw7SegDigit(std::vector<uint8_t>& buf, uint32_t w, uint32_t h,
                   int32_t ox, int32_t oy, int32_t scale, uint8_t digit) {
    uint8_t mask = kSegDigits[digit % 10];
    int32_t t = 6 * scale, len = 28 * scale;
    auto seg = [&](int32_t sx, int32_t sy, int32_t sw, int32_t sh, bool on) {
        if (on) FillRectBgra(buf, w, h, ox + sx, oy + sy, sw, sh, 230, 255, 110);
        else    FillRectBgra(buf, w, h, ox + sx, oy + sy, sw, sh, 40, 40, 48);
    };
    seg(t, 0, len, t, (mask & 1) != 0);
    seg(t + len, t, t, len, (mask & 2) != 0);
    seg(t + len, 2 * t + len, t, len, (mask & 4) != 0);
    seg(t, 2 * t + 2 * len, len, t, (mask & 8) != 0);
    seg(0, 2 * t + len, t, len, (mask & 16) != 0);
    seg(0, t, t, len, (mask & 32) != 0);
    seg(t, t + len, len, t, (mask & 64) != 0);
}

void RenderAnimatedPattern(std::vector<uint8_t>& bgra, uint32_t w, uint32_t h, uint64_t frameIdx) {
    for (size_t i = 0; i < bgra.size(); i += 4) {
        bgra[i + 0] = 28; bgra[i + 1] = 22; bgra[i + 2] = 18; bgra[i + 3] = 255;
    }
    const uint8_t colors[6][3] = {
        {255,255,255}, {0,255,255}, {255,255,0}, {0,255,0}, {255,0,255}, {0,0,255}
    };
    int32_t barW = static_cast<int32_t>(w / 6);
    for (int i = 0; i < 6; ++i) {
        FillRectBgra(bgra, w, h, i * barW, 0, barW, static_cast<int32_t>(h / 12),
                     colors[i][0], colors[i][1], colors[i][2]);
    }
    int32_t sweepW = 48;
    int32_t sweepX = static_cast<int32_t>((frameIdx * 24) % std::max<uint32_t>(1, w - sweepW));
    FillRectBgra(bgra, w, h, sweepX, static_cast<int32_t>(h * 3 / 4), sweepW, 60, 80, 180, 255);

    int32_t scale = std::max<int32_t>(1, static_cast<int32_t>(w / 640));
    int32_t digitW = 48 * scale;
    int32_t startX = (static_cast<int32_t>(w) - 6 * digitW) / 2;
    int32_t startY = static_cast<int32_t>(h) / 3;
    uint64_t val = frameIdx;
    for (int i = 5; i >= 0; --i) {
        Draw7SegDigit(bgra, w, h, startX + i * digitW, startY, scale, static_cast<uint8_t>(val % 10));
        val /= 10;
    }
}

bool RawSendAll(SOCKET s, const uint8_t* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int n = send(s, reinterpret_cast<const char*>(data + sent), static_cast<int>(len - sent), 0);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool RawRecvExact(SOCKET s, uint8_t* data, size_t len) {
    size_t got = 0;
    while (got < len) {
        int n = recv(s, reinterpret_cast<char*>(data + got), static_cast<int>(len - got), 0);
        if (n <= 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

bool IsSocketDisconnected(SOCKET s) {
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(s, &rfds);
    timeval tv{ 0, 0 };
    int r = select(0, &rfds, nullptr, nullptr, &tv);
    if (r > 0) {
        char tmp[1];
        int n = recv(s, tmp, 1, MSG_PEEK);
        if (n == 0) return true;
        if (n < 0 && WSAGetLastError() != WSAEWOULDBLOCK) return true;
    }
    return false;
}

bool IsDesktopLockedOrSecure() {
    HDESK desk = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!desk) {
        return true;
    }
    WCHAR name[64]{};
    DWORD needed = 0;
    bool locked = false;
    if (GetUserObjectInformationW(desk, UOI_NAME, name, sizeof(name), &needed)) {
        if (_wcsicmp(name, L"Default") != 0) {
            locked = true;
        }
    }
    CloseDesktop(desk);
    return locked;
}

uint64_t NowUs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

uint64_t EpochNowSec() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
}

std::string ExtractJsonString(const std::string& json, const std::string& key) {
    std::string pattern = "\"" + key + "\"";
    size_t pos = json.find(pattern);
    if (pos == std::string::npos) return {};
    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return {};
    pos = json.find('"', pos + 1);
    if (pos == std::string::npos) return {};
    size_t end = json.find('"', pos + 1);
    if (end == std::string::npos) return {};
    return json.substr(pos + 1, end - pos - 1);
}

bool ExtractJsonBool(const std::string& json, const std::string& key, bool defaultVal) {
    std::string pattern = "\"" + key + "\"";
    size_t pos = json.find(pattern);
    if (pos == std::string::npos) return defaultVal;
    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return defaultVal;
    size_t valPos = json.find_first_not_of(" \t\r\n", pos + 1);
    if (valPos == std::string::npos) return defaultVal;
    if (json.compare(valPos, 4, "true") == 0) return true;
    if (json.compare(valPos, 5, "false") == 0) return false;
    return defaultVal;
}

uint64_t ExtractJsonUint64(const std::string& json, const std::string& key, uint64_t defaultVal) {
    std::string pattern = "\"" + key + "\"";
    size_t pos = json.find(pattern);
    if (pos == std::string::npos) return defaultVal;
    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return defaultVal;
    size_t valPos = json.find_first_not_of(" \t\r\n", pos + 1);
    if (valPos == std::string::npos || valPos >= json.size() || !std::isdigit(static_cast<unsigned char>(json[valPos]))) {
        return defaultVal;
    }
    return std::stoull(json.substr(valPos));
}

std::string FallbackHostFingerprint() {
    char comp[128] = "DeskWing-PC";
    DWORD sz = sizeof(comp);
    GetComputerNameA(comp, &sz);
    return tabdisplay::host::PersistentTrustStore::ComputeHmacSha256Hex(
        "DeskWingHostIdentitySalt", std::string(comp));
}

void PrintSourcesJson() {
    auto mons = tabdisplay::host::EnumerateMonitorTargets();
    auto wins = tabdisplay::host::EnumerateWindowTargets();
    auto drv = tabdisplay::host::CheckDeskWingIddHealth();
    auto usb = tabdisplay::host::ProbeAndroidUsbAoa();

    std::cout << "{\"extend_available\":" << (drv.active ? "true" : "false")
              << ",\"extend_blocker\":\"" << EscapeJson(drv.message) << "\""
              << ",\"usb_present\":" << (usb.androidDevicePresent ? "true" : "false")
              << ",\"usb_blocked_spacedesk\":" << (usb.blockedBySpacedesk ? "true" : "false")
              << ",\"usb_message\":\"" << EscapeJson(usb.statusMessage) << "\""
              << ",\"monitors\":[";
    for (size_t i = 0; i < mons.size(); ++i) {
        if (i > 0) std::cout << ",";
        std::cout << "{\"id\":\"" << EscapeJson(mons[i].id) << "\",\"index\":" << mons[i].monitorIndex
                  << ",\"primary\":" << (mons[i].isPrimary ? "true" : "false")
                  << ",\"label\":\"" << EscapeJson(mons[i].label) << "\"}";
    }
    std::cout << "],\"windows\":[";
    for (size_t i = 0; i < wins.size(); ++i) {
        if (i > 0) std::cout << ",";
        std::cout << "{\"id\":\"" << EscapeJson(wins[i].id) << "\",\"hwnd\":"
                  << reinterpret_cast<uintptr_t>(wins[i].hwnd)
                  << ",\"label\":\"" << EscapeJson(wins[i].label) << "\"}";
    }
    std::cout << "]}" << std::endl;
}

struct ActiveConnectionControl {
    std::mutex approvalMtx;
    std::condition_variable approvalCv;
    uint64_t sessionId = 0;
    bool approvalPending = false;
    bool approvalDecided = false;
    bool approvalGranted = false;
    bool approvalControl = false;

    std::atomic<bool> initialControlApproved{ false };
    std::atomic<bool> liveControlAllowed{ false };
    std::atomic<bool> revokeThisConnection{ false };
    std::function<bool(bool)> onControlToggled;
    std::function<void()> onWakeAuthWait;
};

} // namespace

int main(int argc, char** argv) {
    uint16_t port = 28260;
    uint16_t webPort = 0; // 0 = auto (port + 1); pass --no-web to disable
    bool webDisabled = false;
    std::string webToken;
    uint32_t width = 2560;
    uint32_t height = 1600;
    uint32_t fps = 60;
    uint32_t bitrate = 30000000;
    uint32_t maxSeconds = 0;
    int outputIdx = 0;
    uintptr_t targetHwndVal = 0;
    ShareMode shareMode = ShareMode::Extend;
    bool lanRequested = false;
    bool audioEnabled = false;
    bool listSourcesOnly = false;
    bool revokeAllOnly = false;
    bool cliAllowControl = false;
    bool cliForceViewOnly = false; // Default input off for all transports

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--port" && i + 1 < argc) port = static_cast<uint16_t>(std::stoi(argv[++i]));
        else if (arg == "--web-port" && i + 1 < argc) webPort = static_cast<uint16_t>(std::stoi(argv[++i]));
        else if (arg == "--web-token" && i + 1 < argc) webToken = argv[++i];
        else if (arg == "--no-web") webDisabled = true;
        else if (arg == "--width" && i + 1 < argc) width = static_cast<uint32_t>(std::stoi(argv[++i]));
        else if (arg == "--height" && i + 1 < argc) height = static_cast<uint32_t>(std::stoi(argv[++i]));
        else if (arg == "--fps" && i + 1 < argc) fps = static_cast<uint32_t>(std::stoi(argv[++i]));
        else if (arg == "--bitrate" && i + 1 < argc) bitrate = static_cast<uint32_t>(std::stoi(argv[++i]));
        else if (arg == "--seconds" && i + 1 < argc) maxSeconds = static_cast<uint32_t>(std::stoi(argv[++i]));
        else if (arg == "--output" && i + 1 < argc) outputIdx = std::stoi(argv[++i]);
        else if (arg == "--hwnd" && i + 1 < argc) targetHwndVal = static_cast<uintptr_t>(std::stoull(argv[++i]));
        else if (arg == "--test-pattern") shareMode = ShareMode::Demo;
        else if (arg == "--lan-tls" || arg == "--allow-lan-auth" || arg == "--lan") lanRequested = true;
        else if (arg == "--audio") audioEnabled = true;
        else if (arg == "--list-sources") listSourcesOnly = true;
        else if (arg == "--revoke-all") revokeAllOnly = true;
        else if (arg == "--allow-control") { cliAllowControl = true; cliForceViewOnly = false; }
        else if (arg == "--view-only") { cliAllowControl = false; cliForceViewOnly = true; }
        else if (arg == "--mode" && i + 1 < argc) {
            std::string m = argv[++i];
            if (m == "extend") shareMode = ShareMode::Extend;
            else if (m == "share-monitor") shareMode = ShareMode::ShareMonitor;
            else if (m == "share-window") shareMode = ShareMode::ShareWindow;
            else if (m == "demo") shareMode = ShareMode::Demo;
        }
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    if (listSourcesOnly) {
        PrintSourcesJson();
        return 0;
    }

    if (revokeAllOnly) {
        tabdisplay::host::PersistentTrustStore trustStore;
        trustStore.Load();
        trustStore.RevokeAll();
        std::cout << "[Host] Revoked all persisted viewer trust entries." << std::endl;
        return 0;
    }

    timeBeginPeriod(1);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::cerr << "WSAStartup failed\n";
        MFShutdown();
        CoUninitialize();
        timeEndPeriod(1);
        return 1;
    }

    tabdisplay::host::PersistentTrustStore trustStore;
    trustStore.Load();

    tabdisplay::host::TlsServerContext localIdCtx;
    std::string hostFingerprint;
    if (localIdCtx.EnsureHostCertificate()) {
        hostFingerprint = localIdCtx.HostFingerprintHex();
    } else {
        hostFingerprint = FallbackHostFingerprint();
    }

    tabdisplay::host::NamedPipeServer pipeServer;
    std::atomic<bool> stopRequested{ false };
    std::atomic<bool> revokeAllRequested{ false };

    HostStatusSnapshot status{};
    status.sessionId = NowUs();
    status.mode = shareMode;
    status.transport = lanRequested ? TransportKind::LanTls : TransportKind::AdbDevTunnel;
    status.requestedMode = std::to_string(width) + "x" + std::to_string(height) + "@" + std::to_string(fps);
    status.hostFingerprint = hostFingerprint;
    if (lanRequested) {
        status.pairingQrUri = "deskwing://pair?fp=" + hostFingerprint.substr(0, 16) + "&port=" + std::to_string(port);
    }

    auto drvHealth = tabdisplay::host::CheckDeskWingIddHealth();
    const bool useAmyuni = shareMode == ShareMode::Extend && drvHealth.amyuni;
    status.extendAvailable = drvHealth.active;
    status.extendBlocker = drvHealth.message;

    std::mutex statusMtx;
    auto emitStatus = [&](SessionState st) {
        std::lock_guard<std::mutex> lk(statusMtx);
        status.state = st;
        status.seq++;
        pipeServer.BroadcastLine(SerializeSnapshotJson(status));
    };

    std::mutex connCtrlMtx;
    ActiveConnectionControl* activeConn = nullptr;

    pipeServer.Start([&](const std::string& cmdLine) {
        std::string cmd = ExtractJsonString(cmdLine, "cmd");
        if (cmd.empty()) {
            // Legacy fallback if plain substring sent
            if (cmdLine.find("\"stop\"") != std::string::npos) cmd = "stop";
            else if (cmdLine.find("\"revoke\"") != std::string::npos) cmd = "revoke";
            else if (cmdLine.find("\"approve\"") != std::string::npos) cmd = "approve";
            else if (cmdLine.find("\"deny\"") != std::string::npos) cmd = "deny";
        }

        if (cmd == "stop") {
            std::lock_guard<std::mutex> lk(connCtrlMtx);
            if (activeConn) {
                activeConn->approvalCv.notify_all();
                if (activeConn->onWakeAuthWait) activeConn->onWakeAuthWait();
            } else {
                stopRequested.store(true);
            }
            return;
        }

        if (cmd == "revoke") {
            trustStore.RevokeAll();
            revokeAllRequested.store(true);
            {
                std::lock_guard<std::mutex> lk(connCtrlMtx);
                if (activeConn) {
                    activeConn->revokeThisConnection.store(true);
                    activeConn->liveControlAllowed.store(false);
                    if (activeConn->onControlToggled) activeConn->onControlToggled(false);
                    activeConn->approvalCv.notify_all();
                    if (activeConn->onWakeAuthWait) activeConn->onWakeAuthWait();
                } else {
                    stopRequested.store(true);
                }
            }
            {
                std::lock_guard<std::mutex> lk(statusMtx);
                status.trustState = "Revoked";
                status.controlAllowed = false;
                status.errorCode = "TRUST_REVOKED";
                status.errorMessage = "Session revoked. Reconnect and approve pairing on PC to resume.";
            }
            emitStatus(SessionState::Stopping);
            return;
        }

        if (cmd == "approve" || cmd == "deny") {
            uint64_t targetSid = ExtractJsonUint64(cmdLine, "session_id", 0);
            bool reqCtrl = ExtractJsonBool(cmdLine, "allow_control", false);
            std::lock_guard<std::mutex> lk(connCtrlMtx);
            if (activeConn && tabdisplay::host::IsExactSessionMatch(targetSid, activeConn->sessionId)) {
                std::lock_guard<std::mutex> alk(activeConn->approvalMtx);
                if (activeConn->approvalPending && !activeConn->approvalDecided) {
                    activeConn->approvalGranted = (cmd == "approve");
                    activeConn->approvalControl = (cmd == "approve") && reqCtrl && !cliForceViewOnly;
                    activeConn->approvalDecided = true;
                    activeConn->approvalCv.notify_all();
                }
            }
            return;
        }

        if (cmd == "set_control") {
            bool allowCtrl = ExtractJsonBool(cmdLine, "allow_control", false) && !cliForceViewOnly;
            std::lock_guard<std::mutex> lk(connCtrlMtx);
            if (activeConn) {
                if (allowCtrl && !activeConn->initialControlApproved.load()) {
                    return;
                }
                if (!activeConn->onControlToggled || !activeConn->onControlToggled(allowCtrl)) {
                    return;
                }
                activeConn->liveControlAllowed.store(allowCtrl);
                std::lock_guard<std::mutex> slk(statusMtx);
                status.controlAllowed = allowCtrl;
                status.trustState = allowCtrl ? "ApprovedControl" : "ApprovedViewOnly";
                status.seq++;
                pipeServer.BroadcastLine(SerializeSnapshotJson(status));
            }
            return;
        }
    });

    auto shutdownHost = [&](int exitCode) {
        Sleep(150);
        pipeServer.Stop();
        WSACleanup();
        MFShutdown();
        CoUninitialize();
        timeEndPeriod(1);
        return exitCode;
    };

    // LAN TLS requires a valid host certificate (localIdCtx) and private-network enforcement.
    if (lanRequested && !localIdCtx.Cert()) {
        {
            std::lock_guard<std::mutex> lk(statusMtx);
            status.errorCode = "TLS_CERT_FAILED";
            status.errorMessage = "Failed to load or create DeskWing-Host TLS certificate.";
        }
        emitStatus(SessionState::Failed);
        std::cerr << "[Host] TLS cert unavailable for LAN mode.\n";
        return shutdownHost(2);
    }

    const bool isViewOnlyDemo = (shareMode == ShareMode::Demo);
    if (isViewOnlyDemo && cliAllowControl) {
        {
            std::lock_guard<std::mutex> lk(statusMtx);
            status.errorCode = "DEMO_VIEW_ONLY";
            status.errorMessage = "Demo mode is strictly view-only (--allow-control is not permitted).";
        }
        emitStatus(SessionState::Failed);
        std::cerr << "[Host] Demo mode is strictly view-only.\n";
        return shutdownHost(2);
    }
    if (isViewOnlyDemo) {
        cliForceViewOnly = true;
        cliAllowControl = false;
    }

    // Pre-flight source validation ONLY (no virtual monitor creation or capture init before PC approval!)
    tabdisplay::host::ShareTargetInfo selectedMonitor{};
    HWND selectedHwnd = nullptr;

    if (shareMode == ShareMode::Extend && !drvHealth.active) {
        {
            std::lock_guard<std::mutex> lk(statusMtx);
            status.errorCode = "DRIVER_MISSING";
            status.errorMessage = drvHealth.message;
        }
        emitStatus(SessionState::Failed);
        std::cerr << "[Host] Extend unavailable: " << drvHealth.message << std::endl;
        return shutdownHost(2);
    } else if (shareMode == ShareMode::ShareMonitor) {
        auto mons = tabdisplay::host::EnumerateMonitorTargets();
        if (outputIdx < 0 || outputIdx >= static_cast<int>(mons.size())) {
            {
                std::lock_guard<std::mutex> lk(statusMtx);
                status.errorCode = "INVALID_MONITOR";
                status.errorMessage = "Selected monitor index does not exist.";
            }
            emitStatus(SessionState::Failed);
            std::cerr << "[Host] Invalid monitor index: " << outputIdx << std::endl;
            return shutdownHost(2);
        }
        selectedMonitor = mons[outputIdx];
        width = static_cast<uint32_t>(std::max(2, selectedMonitor.bounds.width & ~1));
        height = static_cast<uint32_t>(std::max(2, selectedMonitor.bounds.height & ~1));
        std::lock_guard<std::mutex> lk(statusMtx);
        status.displayId = selectedMonitor.id;
    } else if (shareMode == ShareMode::ShareWindow) {
        selectedHwnd = reinterpret_cast<HWND>(targetHwndVal);
        if (!selectedHwnd || !IsWindow(selectedHwnd) || IsIconic(selectedHwnd)) {
            {
                std::lock_guard<std::mutex> lk(statusMtx);
                status.errorCode = "INVALID_WINDOW";
                status.errorMessage = "Selected window handle is no longer valid or is minimized.";
            }
            emitStatus(SessionState::Failed);
            std::cerr << "[Host] Invalid window handle\n";
            return shutdownHost(2);
        }
        RECT rc{};
        GetWindowRect(selectedHwnd, &rc);
        width = static_cast<uint32_t>(std::max<LONG>(2, (rc.right - rc.left) & ~1));
        height = static_cast<uint32_t>(std::max<LONG>(2, (rc.bottom - rc.top) & ~1));
        std::lock_guard<std::mutex> lk(statusMtx);
        status.displayId = "hwnd:" + std::to_string(targetHwndVal);
    } else if (shareMode == ShareMode::Demo) {
        std::lock_guard<std::mutex> lk(statusMtx);
        status.displayId = "Demo (View-Only)";
    } else {
        std::lock_guard<std::mutex> lk(statusMtx);
        status.displayId = useAmyuni ? "Amyuni USBMMIDD" : "DeskWingIdd";
    }

    SOCKET listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listenSock == INVALID_SOCKET) {
        std::lock_guard<std::mutex> lk(statusMtx);
        status.errorCode = "SOCKET_FAILED";
        status.errorMessage = "Failed to create loopback listen socket.";
        emitStatus(SessionState::Failed);
        return shutdownHost(1);
    }

    int yes = 1;
    setsockopt(listenSock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (lanRequested) {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else {
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    }

    if (bind(listenSock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        {
            std::lock_guard<std::mutex> lk(statusMtx);
            status.errorCode = "PORT_BIND_FAILED";
            status.errorMessage = "Port " + std::to_string(port) + " is already in use.";
        }
        emitStatus(SessionState::Failed);
        closesocket(listenSock);
        return shutdownHost(1);
    }
    listen(listenSock, 1);

    tabdisplay::host::LanDiscoveryBeacon lanBeacon;
    if (lanRequested) {
        char comp[128] = "DeskWing-PC";
        DWORD sz = sizeof(comp);
        GetComputerNameA(comp, &sz);
        lanBeacon.Start(comp, hostFingerprint.substr(0, 16), port);
    }

    std::atomic<bool> webKeyframeRequested{ false };
    std::mutex webInputMtx;
    std::function<void(const InputEventPayload&)> webOnInput;
    std::function<void(const KeyEventPayload&)> webOnKey;

    tabdisplay::host::WebViewerServer webServer;
    if (!webDisabled) {
        uint16_t effectiveWebPort = (webPort > 0) ? webPort : static_cast<uint16_t>(port + 1);
        tabdisplay::host::WebViewerCallbacks wcb{};
        wcb.onIdrRequest = [&]() { webKeyframeRequested.store(true); };
        wcb.onInputEvent = [&](const InputEventPayload& ev) {
            std::lock_guard<std::mutex> lk(webInputMtx);
            if (webOnInput) webOnInput(ev);
        };
        wcb.onKeyEvent = [&](const KeyEventPayload& kev) {
            std::lock_guard<std::mutex> lk(webInputMtx);
            if (webOnKey) webOnKey(kev);
        };
        if (webServer.Start(effectiveWebPort, lanRequested, localIdCtx.Cert(), webToken, std::move(wcb))) {
            std::string scheme = localIdCtx.Cert() ? "https://" : "http://";
            std::string hostLabel = lanRequested ? "<your-pc-ip>:" : "127.0.0.1:";
            std::string suffix = webToken.empty() ? "/" : ("/s/" + webToken);
            std::cout << "[Host] Web viewer ready at " << scheme << hostLabel
                      << effectiveWebPort << suffix
                      << (localIdCtx.Cert() ? " (HTTPS/WSS)" : " (HTTP/WS)") << std::endl;
        }
    }

    std::cout << "[Host] Listening on " << (lanRequested ? "0.0.0.0:" : "127.0.0.1:") << port
              << " mode=" << ToString(shareMode)
              << (lanRequested ? " (LAN TLS)" : " (USB ADB)")
              << (isViewOnlyDemo ? " (view-only demo)" : " (PC approval required)") << std::endl;
    emitStatus(SessionState::Discovering);

    while (!stopRequested.load()) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(listenSock, &rfds);
        timeval tv{ 0, 200000 };
        int selRet = select(0, &rfds, nullptr, nullptr, &tv);
        if (selRet < 0) continue;
        if (selRet == 0) {
            // Standalone browser viewer session (no Android TCP client connected yet)
            if (webServer.IsRunning() && webServer.ClientCount() > 0) {
                tabdisplay::host::AmyuniDisplay webDisplay;
                if (useAmyuni) {
                    if (!webDisplay.Start(width, height)) {
                        {
                            std::lock_guard<std::mutex> lk(statusMtx);
                            status.errorCode = "EXTEND_UNAVAILABLE";
                            status.errorMessage = "Windows could not activate an independent display. Close other virtual display sessions and retry.";
                        }
                        emitStatus(SessionState::Failed);
                        break;
                    }
                    selectedMonitor.hmonitor = webDisplay.monitor;
                    selectedMonitor.bounds = webDisplay.bounds;
                }
                uint32_t wWidth = useAmyuni ? webDisplay.bounds.width : width;
                uint32_t wHeight = useAmyuni ? webDisplay.bounds.height : height;
                D3D_FEATURE_LEVEL wLevels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
                ComPtr<ID3D11Device> wDev;
                ComPtr<ID3D11DeviceContext> wCtx;
                ComPtr<IDXGIAdapter1> wAdapter;
                if ((shareMode == ShareMode::ShareMonitor || useAmyuni) && selectedMonitor.hmonitor) {
                    tabdisplay::host::DxgiCapture::FindAdapterForMonitor(selectedMonitor.hmonitor, wAdapter);
                }
                bool wOk = SUCCEEDED(D3D11CreateDevice(
                    wAdapter.Get(),
                    wAdapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                    nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, wLevels, ARRAYSIZE(wLevels),
                    D3D11_SDK_VERSION, &wDev, nullptr, &wCtx));
                if (!wOk && wAdapter) {
                    wOk = SUCCEEDED(D3D11CreateDevice(
                        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                        D3D11_CREATE_DEVICE_BGRA_SUPPORT, wLevels, ARRAYSIZE(wLevels),
                        D3D11_SDK_VERSION, &wDev, nullptr, &wCtx));
                }

                tabdisplay::host::DriverBroker wBroker;
                tabdisplay::host::DxgiCapture wDxgi;
                tabdisplay::host::WindowOrMonitorCapture wWinCap;
                tabdisplay::host::InputInjector wInjector;
                bool wUseBroker = false, wUseDxgi = false, wUseWin = false;
                bool wBoundsOk = false;
                std::atomic<bool> wLeaseLost{ false };

                if (wOk && shareMode == ShareMode::Extend && !useAmyuni) {
                    if (wBroker.Open() && wBroker.CreateMonitor(0xD35C0001u, wWidth, wHeight, fps)) {
                        wUseBroker = true;
                        wBroker.StartLeaseThread([&]() { wLeaseLost.store(true); });
                        auto b = tabdisplay::host::WaitForDeskWingMonitorBounds(4000);
                        if (b.has_value()) {
                            wWidth = static_cast<uint32_t>(std::max(2, b->width & ~1));
                            wHeight = static_cast<uint32_t>(std::max(2, b->height & ~1));
                            wInjector.SetMonitorBounds(*b);
                            wBoundsOk = true;
                        } else {
                            wOk = false;
                        }
                    } else {
                        wOk = false;
                    }
                } else if (wOk && (shareMode == ShareMode::ShareMonitor || useAmyuni)) {
                    wUseDxgi = wDxgi.InitByHmonitor(wDev.Get(), wCtx.Get(), selectedMonitor.hmonitor, selectedMonitor.bounds);
                    if (!wUseDxgi) {
                        wUseWin = wWinCap.InitMonitor(wDev.Get(), wCtx.Get(), selectedMonitor.bounds);
                    }
                    if (!wUseDxgi && !wUseWin) wOk = false;
                    else { wInjector.SetMonitorBounds(selectedMonitor.bounds); wBoundsOk = true; }
                } else if (wOk && shareMode == ShareMode::ShareWindow) {
                    if (wWinCap.InitWindow(wDev.Get(), wCtx.Get(), selectedHwnd)) {
                        auto b = wWinCap.Bounds();
                        wWidth = static_cast<uint32_t>(std::max(2, b.width & ~1));
                        wHeight = static_cast<uint32_t>(std::max(2, b.height & ~1));
                        wInjector.SetMonitorBounds(b);
                        wBoundsOk = true;
                        wUseWin = true;
                    } else {
                        wOk = false;
                    }
                }

                ComPtr<ID3D11Texture2D> wTex;
                tabdisplay::host::H264Encoder wEnc;
                if (wOk) {
                    D3D11_TEXTURE2D_DESC td{};
                    td.Width = wWidth; td.Height = wHeight;
                    td.MipLevels = 1; td.ArraySize = 1;
                    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                    td.SampleDesc.Count = 1;
                    td.Usage = D3D11_USAGE_DEFAULT;
                    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
                    if (FAILED(wDev->CreateTexture2D(&td, nullptr, &wTex))) wOk = false;
                }
                if (wOk && !wEnc.Init(wDev.Get(), wCtx.Get(), wWidth, wHeight, fps, bitrate)) {
                    wOk = false;
                }

                if (wOk) {
                    std::cout << "[WebViewer] Starting standalone browser session ("
                              << wWidth << "x" << wHeight << "@" << fps << ")" << std::endl;
                    {
                        std::lock_guard<std::mutex> lk(statusMtx);
                        status.peerName = "Web Viewer";
                        status.encoder = wEnc.EncoderName();
                        status.activeMode = std::to_string(wWidth) + "x" + std::to_string(wHeight) + "@" + std::to_string(fps);
                        status.errorCode.clear();
                        status.errorMessage.clear();
                    }
                    emitStatus(SessionState::Streaming);

                    if (wBoundsOk && cliAllowControl && !cliForceViewOnly) {
                        std::lock_guard<std::mutex> lk(webInputMtx);
                        webOnInput = [&](const InputEventPayload& ev) { wInjector.Inject(ev); };
                        webOnKey = [&](const KeyEventPayload& kev) { wInjector.InjectKey(kev); };
                    }

                    uint32_t wSeq = 1;
                    uint32_t wGen = 1;
                    ModeSetPayload wm{ static_cast<uint16_t>(wWidth), static_cast<uint16_t>(wHeight), static_cast<uint16_t>(fps), 1 };
                    auto wmBytes = EncodeModeSet(wm);
                    std::vector<uint8_t> wmVec(wmBytes.begin(), wmBytes.end());
                    webServer.UpdateStreamMeta(wmVec, wEnc.AvcConfigAnnexB(), wGen);
                    webServer.BroadcastPacket(MessageType::ModeSet, wSeq++, wGen, NowUs(),
                                              wmVec.data(), static_cast<uint32_t>(wmVec.size()));
                    if (!wEnc.AvcConfigAnnexB().empty()) {
                        const auto& cfg = wEnc.AvcConfigAnnexB();
                        webServer.BroadcastPacket(MessageType::AvcConfig, wSeq++, wGen, NowUs(),
                                                  cfg.data(), static_cast<uint32_t>(cfg.size()));
                    }
                    wEnc.RequestKeyFrame();

                    std::vector<uint8_t> wBgra;
                    if (isViewOnlyDemo) wBgra.resize(static_cast<size_t>(wWidth) * wHeight * 4);
                    uint64_t wFrameIdx = 0;
                    uint64_t wLastBrokerFrame = 0;
                    auto wNextTick = std::chrono::steady_clock::now();
                    const auto wPeriod = std::chrono::microseconds(1000000 / fps);

                    while (!stopRequested.load() && !wLeaseLost.load() && webServer.ClientCount() > 0) {
                        // Yield immediately if a native Android TCP client connects
                        fd_set checkFds;
                        FD_ZERO(&checkFds);
                        FD_SET(listenSock, &checkFds);
                        timeval ztv{ 0, 0 };
                        if (select(0, &checkFds, nullptr, nullptr, &ztv) > 0) {
                            std::cout << "[WebViewer] Native client incoming; handing off session" << std::endl;
                            break;
                        }
                        if (!isViewOnlyDemo && IsDesktopLockedOrSecure()) break;
                        if (useAmyuni && !webDisplay.Current()) break;
                        if (webKeyframeRequested.exchange(false)) wEnc.RequestKeyFrame();

                        bool got = false;
                        if (wUseBroker) {
                            got = wBroker.AcquireFrame(wDev.Get(), wCtx.Get(), wTex, wLastBrokerFrame);
                        } else if (wUseDxgi) {
                            auto st = wDxgi.AcquireFrameEx(wTex, 4);
                            if (st == tabdisplay::host::DxgiAcquireStatus::AccessLost) break;
                            got = (st == tabdisplay::host::DxgiAcquireStatus::NewFrame) ||
                                  (st == tabdisplay::host::DxgiAcquireStatus::Timeout && wDxgi.HasFirstFrame());
                        } else if (wUseWin) {
                            uint32_t cw = 0, ch = 0;
                            got = wWinCap.AcquireFrame(wTex, cw, ch);
                            if (!got && shareMode == ShareMode::ShareWindow && (!IsWindow(selectedHwnd) || IsIconic(selectedHwnd))) {
                                break;
                            }
                        } else {
                            RenderAnimatedPattern(wBgra, wWidth, wHeight, wFrameIdx);
                            wCtx->UpdateSubresource(wTex.Get(), 0, nullptr, wBgra.data(), wWidth * 4, 0);
                            got = true;
                        }

                        if (useAmyuni && !webDisplay.Current()) break;
                        if (got) {
                            tabdisplay::host::EncodedAccessUnit au;
                            uint64_t ts100ns = wFrameIdx * (10000000ULL / fps);
                            if (wEnc.EncodeBgraTexture(wTex.Get(), ts100ns, au)) {
                                std::vector<uint8_t> fp(1 + au.annexB.size());
                                fp[0] = au.isIdr ? static_cast<uint8_t>(VideoFlags::Idr) : 0;
                                std::memcpy(fp.data() + 1, au.annexB.data(), au.annexB.size());
                                uint64_t ptsUs = (wFrameIdx + 1) * (1000000ULL / fps);
                                webServer.BroadcastPacket(MessageType::VideoFrame, wSeq++, wGen, ptsUs,
                                                          fp.data(), static_cast<uint32_t>(fp.size()));
                            }
                        }
                        ++wFrameIdx;
                        auto nowAfter = std::chrono::steady_clock::now();
                        wNextTick += wPeriod;
                        if (wNextTick < nowAfter) wNextTick = nowAfter;
                        else std::this_thread::sleep_until(wNextTick);
                    }

                    {
                        std::lock_guard<std::mutex> lk(webInputMtx);
                        webOnInput = nullptr;
                        webOnKey = nullptr;
                    }
                    wInjector.ReleaseAll();
                    webServer.BroadcastPacket(MessageType::ScreenBlank, wSeq++, wGen, NowUs(), nullptr, 0);
                    wEnc.Shutdown();
                    wBroker.DestroyMonitor();
                    wBroker.Close();
                    wDxgi.Shutdown();
                    wWinCap.Shutdown();
                    emitStatus(SessionState::Discovering);
                    std::cout << "[WebViewer] Standalone browser session ended" << std::endl;
                }
            }
            continue;
        }

        sockaddr_in peerAddr{};
        int peerLen = sizeof(peerAddr);
        SOCKET clientSock = accept(listenSock, reinterpret_cast<sockaddr*>(&peerAddr), &peerLen);
        if (clientSock == INVALID_SOCKET) break;

        uint32_t peerIpHost = ntohl(peerAddr.sin_addr.s_addr);
        if (lanRequested) {
            if (!IsPrivateOrLoopbackIpv4(peerIpHost)) {
                closesocket(clientSock);
                continue;
            }
        } else if ((peerIpHost >> 24) != 127) {
            closesocket(clientSock);
            continue;
        }

        int nodelay = 1;
        setsockopt(clientSock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

        std::unique_ptr<tabdisplay::host::TlsStream> tlsStream;
        if (lanRequested) {
            tlsStream = std::make_unique<tabdisplay::host::TlsStream>(clientSock, localIdCtx.Cert());
            if (!tlsStream->Handshake()) {
                tlsStream.reset();
                closesocket(clientSock);
                continue;
            }
        }

        // Per-connection state (never shared across connections)
        trustStore.Load();
        const uint64_t connSessionId = NowUs();
        ActiveConnectionControl connCtrl{};
        connCtrl.sessionId = connSessionId;

        {
            std::lock_guard<std::mutex> lk(statusMtx);
            status.sessionId = connSessionId;
            status.peerName.clear();
            status.peerId.clear();
            status.verificationCode.clear();
            status.controlRequested = false;
            status.controlAllowed = false;
            status.approvalRemainingSec = 0;
            status.trustState = isViewOnlyDemo ? "DemoViewOnly" : "Untrusted";
            status.framesCaptured = 0;
            status.framesEncoded = 0;
            status.framesSent = 0;
            status.fps = 0.0;
            status.encodeUs = 0;
            status.capOrGenUs = 0;
            status.errorCode.clear();
            status.errorMessage.clear();
        }

        std::mutex sendMtx;
        auto sendPacket = [&](MessageType type, uint32_t seqNum, uint32_t mGen,
                              uint64_t tsUs, const uint8_t* payload, uint32_t payloadLen) -> bool {
            MessageHeader h{};
            h.type = type;
            h.payloadLen = payloadLen;
            h.sequence = seqNum;
            h.modeGen = mGen;
            h.timestampUs = tsUs;

            if (webServer.IsRunning()) {
                if (type == MessageType::ModeSet && payload && payloadLen > 0) {
                    webServer.UpdateStreamMeta(std::vector<uint8_t>(payload, payload + payloadLen), {}, mGen);
                    webServer.BroadcastPacket(type, seqNum, mGen, tsUs, payload, payloadLen);
                } else if (type == MessageType::AvcConfig && payload && payloadLen > 0) {
                    webServer.UpdateStreamMeta({}, std::vector<uint8_t>(payload, payload + payloadLen), mGen);
                    webServer.BroadcastPacket(type, seqNum, mGen, tsUs, payload, payloadLen);
                } else if (type == MessageType::VideoFrame || type == MessageType::ScreenBlank) {
                    webServer.BroadcastPacket(type, seqNum, mGen, tsUs, payload, payloadLen);
                }
            }

            auto hdrBytes = EncodeHeader(h);
            std::lock_guard<std::mutex> lock(sendMtx);
            if (tlsStream) {
                if (!tlsStream->SendAll(hdrBytes.data(), hdrBytes.size())) return false;
                if (payloadLen > 0 && payload && !tlsStream->SendAll(payload, payloadLen)) return false;
                return true;
            }
            if (!RawSendAll(clientSock, hdrBytes.data(), hdrBytes.size())) return false;
            if (payloadLen > 0 && payload && !RawSendAll(clientSock, payload, payloadLen)) return false;
            return true;
        };

        tabdisplay::host::AuthSyncSignal authSync;
        authSync.authComplete.store(isViewOnlyDemo);
        std::atomic<bool> boundsResolved{ false };
        std::atomic<bool> keyframeRequested{ false };
        std::atomic<uint32_t> seq{ 1 };
        std::atomic<uint32_t> curModeGen{ 1 };

        std::unordered_set<uint32_t> pendingFrameSeqs;
        std::deque<uint32_t> pendingFrameOrder;
        uint32_t lastAckedFrameSeq = 0;

        tabdisplay::host::InputInjector injector;
        tabdisplay::host::HostSessionHandler sessionHandler(trustStore, hostFingerprint, isViewOnlyDemo);

        connCtrl.onControlToggled = [&](bool allow) -> bool {
            if (!sessionHandler.SetControlPermission(allow)) return false;
            if (!allow) injector.ReleaseAll();
            return true;
        };
        connCtrl.onWakeAuthWait = [&]() {
            authSync.NotifyStop(stopRequested);
        };
        {
            std::lock_guard<std::mutex> lk(connCtrlMtx);
            activeConn = &connCtrl;
        }

        std::atomic<bool> captureActive{ false };

        tabdisplay::host::SessionCallbacks cbs{};
        cbs.onNowSec = []() { return EpochNowSec(); };
        cbs.onSendPacket = [&](const MessageHeader& h, const std::vector<uint8_t>& p) -> bool {
            uint32_t s = seq++;
            return sendPacket(h.type, s, curModeGen.load(), h.timestampUs ? h.timestampUs : NowUs(),
                              p.data(), static_cast<uint32_t>(p.size()));
        };
        cbs.onApprovalDecision = [&](const std::string& devId, const std::string& devName,
                                     const std::string& code, bool reqCtrl, uint64_t expiresAtSec)
            -> tabdisplay::host::ApprovalResult {
            {
                std::lock_guard<std::mutex> alk(connCtrl.approvalMtx);
                connCtrl.approvalPending = true;
                connCtrl.approvalDecided = false;
                connCtrl.approvalGranted = false;
                connCtrl.approvalControl = false;
            }
            uint64_t nowS = EpochNowSec();
            uint64_t rem = expiresAtSec > nowS ? (expiresAtSec - nowS) : 0;
            {
                std::lock_guard<std::mutex> slk(statusMtx);
                status.peerId = devId;
                status.peerName = devName.empty() ? "Android Viewer" : devName;
                status.verificationCode = code;
                status.controlRequested = reqCtrl && !cliForceViewOnly;
                status.controlAllowed = false;
                status.approvalRemainingSec = rem;
                status.errorCode.clear();
                status.errorMessage.clear();
            }
            emitStatus(SessionState::WaitingForApproval);

            tabdisplay::host::ApprovalResult result{};
            uint64_t lastBroadcastSec = nowS;
            while (true) {
                std::unique_lock<std::mutex> alk(connCtrl.approvalMtx);
                connCtrl.approvalCv.wait_for(alk, std::chrono::milliseconds(250));

                if (connCtrl.approvalDecided) {
                    result.approved = connCtrl.approvalGranted;
                    result.allowControl = connCtrl.approvalControl && !cliForceViewOnly;
                    connCtrl.approvalPending = false;
                    break;
                }
                alk.unlock();

                if (stopRequested.load() || revokeAllRequested.load() || connCtrl.revokeThisConnection.load() ||
                    !authSync.connected.load() || IsSocketDisconnected(clientSock)) {
                    authSync.connected.store(false);
                    std::lock_guard<std::mutex> lk2(connCtrl.approvalMtx);
                    connCtrl.approvalPending = false;
                    break;
                }

                uint64_t curS = EpochNowSec();
                if (curS >= expiresAtSec) {
                    result.approved = false;
                    result.allowControl = false;
                    result.timedOut = true;
                    std::lock_guard<std::mutex> lk2(connCtrl.approvalMtx);
                    connCtrl.approvalPending = false;
                    break;
                }

                if (curS != lastBroadcastSec) {
                    lastBroadcastSec = curS;
                    {
                        std::lock_guard<std::mutex> slk(statusMtx);
                        status.approvalRemainingSec = expiresAtSec - curS;
                    }
                    emitStatus(SessionState::WaitingForApproval);
                }
            }

            {
                std::lock_guard<std::mutex> slk(statusMtx);
                status.approvalRemainingSec = 0;
                if (!result.approved) {
                    status.errorCode = result.timedOut ? "APPROVAL_TIMEOUT" : "APPROVAL_DENIED";
                    status.errorMessage = result.timedOut
                        ? "Viewer approval timed out after 120 seconds."
                        : "Viewer connection was denied on PC.";
                }
            }
            return result;
        };

        cbs.onAuthorizedCreateMonitorAndStart = [&]() {
            const auto& st = sessionHandler.Gate().State();
            bool allowCtrl = !isViewOnlyDemo && !cliForceViewOnly && sessionHandler.IsInputAuthorized();
            connCtrl.initialControlApproved.store(allowCtrl);
            connCtrl.liveControlAllowed.store(allowCtrl);
            {
                std::lock_guard<std::mutex> slk(statusMtx);
                status.peerId = st.deviceId;
                status.peerName = st.deviceName.empty() ? "Android Viewer" : st.deviceName;
                status.verificationCode = st.verificationCode;
                status.controlAllowed = allowCtrl;
                status.trustState = allowCtrl ? "ApprovedControl" : "ApprovedViewOnly";
                status.errorCode.clear();
                status.errorMessage.clear();
            }
            authSync.MarkAuthComplete();
        };

        cbs.onInjectInput = [&](const InputEventPayload& ev) {
            if (isViewOnlyDemo || cliForceViewOnly || !connCtrl.liveControlAllowed.load() ||
                !sessionHandler.IsInputAuthorized() || !boundsResolved.load() ||
                !captureActive.load() || IsDesktopLockedOrSecure()) {
                injector.ReleaseAll();
                return;
            }
            injector.Inject(ev);
        };

        cbs.onInjectKey = [&](const KeyEventPayload& kev) {
            if (isViewOnlyDemo || cliForceViewOnly || !connCtrl.liveControlAllowed.load() ||
                !sessionHandler.IsInputAuthorized() || !captureActive.load() || IsDesktopLockedOrSecure()) {
                injector.ReleaseAll();
                return;
            }
            injector.InjectKey(kev);
        };

        cbs.onClipboardSync = [&](const std::string& utf8) {
            if (isViewOnlyDemo || cliForceViewOnly || !connCtrl.liveControlAllowed.load() ||
                !sessionHandler.IsInputAuthorized() || IsDesktopLockedOrSecure()) {
                return;
            }
            injector.SetClipboardUtf8(utf8);
        };

        cbs.onReleaseAllInputs = [&]() {
            injector.ReleaseAll();
        };

        sessionHandler.StartSession(EpochNowSec(), cbs, connSessionId);

        auto recvExact = [&](uint8_t* dst, size_t n) -> bool {
            return tlsStream ? tlsStream->RecvExact(dst, n) : RawRecvExact(clientSock, dst, n);
        };

        std::thread reader([&]() {
            uint8_t hdrBuf[kHeaderSize];
            std::vector<uint8_t> payload;
            while (authSync.connected.load() && !stopRequested.load()) {
                if (!recvExact(hdrBuf, kHeaderSize)) break;
                auto hdr = DecodeAndValidateHeader(hdrBuf, kHeaderSize);
                if (!hdr.has_value()) break;
                payload.resize(hdr->payloadLen);
                if (hdr->payloadLen > 0 && !recvExact(payload.data(), hdr->payloadLen)) break;

                if (hdr->type == MessageType::PairRequest ||
                    hdr->type == MessageType::AuthProof ||
                    hdr->type == MessageType::Hello ||
                    hdr->type == MessageType::InputEvent ||
                    hdr->type == MessageType::KeyEvent ||
                    hdr->type == MessageType::ClipboardSync ||
                    hdr->type == MessageType::Close) {
                    if (!sessionHandler.HandleIncomingPacket(*hdr, payload, EpochNowSec())) {
                        break;
                    }
                    continue;
                }

                if (!sessionHandler.IsVideoAuthorized()) {
                    sessionHandler.Terminate(false);
                    break;
                }

                if (hdr->type == MessageType::IdrRequest) {
                    keyframeRequested.store(true);
                } else if (hdr->type == MessageType::Feedback) {
                    auto fb = DecodeFeedback(payload.data(), payload.size());
                    uint32_t expectedGen = curModeGen.load();
                    if (fb.has_value() && hdr->modeGen == expectedGen &&
                        fb->modeGen == expectedGen && fb->sessionId == connSessionId) {
                        bool transitioned = false;
                        {
                            std::lock_guard<std::mutex> lk(statusMtx);
                            if (fb->frameSeq > lastAckedFrameSeq && pendingFrameSeqs.count(fb->frameSeq) > 0) {
                                lastAckedFrameSeq = fb->frameSeq;
                                pendingFrameSeqs.erase(fb->frameSeq);
                                if (status.state == SessionState::WaitingForFirstFrame) {
                                    status.errorCode.clear();
                                    status.errorMessage.clear();
                                    transitioned = true;
                                }
                            }
                        }
                        if (transitioned) {
                            emitStatus(SessionState::Streaming);
                        }
                    }
                } else if (hdr->type == MessageType::Heartbeat) {
                    sendPacket(MessageType::Heartbeat, seq++, curModeGen.load(), hdr->timestampUs, nullptr, 0);
                }
            }
            authSync.MarkDisconnected();
        });

        // Wait until authorization completes (or demo mode skips prompt), or connection aborts / Stop pressed
        authSync.WaitUntilResolved(stopRequested);

        if (!authSync.authComplete.load() || !authSync.connected.load() || stopRequested.load() || connCtrl.revokeThisConnection.load()) {
            {
                std::lock_guard<std::mutex> lk(statusMtx);
                if (status.errorCode.empty() && !stopRequested.load()) {
                    status.errorCode = "AUTH_REJECTED";
                    status.errorMessage = "Viewer disconnected before completing PC approval.";
                }
            }
            emitStatus(SessionState::Failed);
            authSync.connected.store(false);
            tlsStream.reset();
            shutdown(clientSock, SD_BOTH);
            closesocket(clientSock);
            if (reader.joinable()) reader.join();
            sessionHandler.Terminate(false);
            {
                std::lock_guard<std::mutex> lk(connCtrlMtx);
                activeConn = nullptr;
            }
            if (maxSeconds > 0 || stopRequested.load()) break;
            emitStatus(SessionState::Discovering);
            continue;
        }

        // Authorization succeeded -> NOW initialize D3D11, virtual monitor / capture, and encoder
        emitStatus(SessionState::PreparingDisplay);

        tabdisplay::host::AmyuniDisplay nativeDisplay;
        const bool displayReady = !useAmyuni || nativeDisplay.Start(width, height);
        if (useAmyuni && displayReady) {
            selectedMonitor.hmonitor = nativeDisplay.monitor;
            selectedMonitor.bounds = nativeDisplay.bounds;
            width = nativeDisplay.bounds.width;
            height = nativeDisplay.bounds.height;
        }
        D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
        ComPtr<ID3D11Device> d3dDev;
        ComPtr<ID3D11DeviceContext> d3dCtx;
        ComPtr<IDXGIAdapter1> targetAdapter;
        if ((shareMode == ShareMode::ShareMonitor || useAmyuni) && selectedMonitor.hmonitor) {
            tabdisplay::host::DxgiCapture::FindAdapterForMonitor(selectedMonitor.hmonitor, targetAdapter);
        }
        bool initOk = SUCCEEDED(D3D11CreateDevice(
            targetAdapter.Get(),
            targetAdapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels),
            D3D11_SDK_VERSION, &d3dDev, nullptr, &d3dCtx));
        if (!initOk && targetAdapter) {
            initOk = SUCCEEDED(D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels),
                D3D11_SDK_VERSION, &d3dDev, nullptr, &d3dCtx));
        }
        if (!initOk) {
            std::lock_guard<std::mutex> lk(statusMtx);
            status.errorCode = "D3D11_INIT_FAILED";
            status.errorMessage = "D3D11CreateDevice failed.";
        }

        tabdisplay::host::DriverBroker broker;
        tabdisplay::host::DxgiCapture dxgiCap;
        tabdisplay::host::WindowOrMonitorCapture winOrMonCap;
        bool useDriverBroker = false;
        bool useDxgi = false;
        bool useWinOrMon = false;
        std::atomic<bool> leaseLost{ false };

        if (!displayReady) {
            initOk = false;
            std::lock_guard<std::mutex> lk(statusMtx);
            status.errorCode = "EXTEND_UNAVAILABLE";
            status.errorMessage = "Windows could not activate an independent display. Close other virtual display sessions and retry.";
        } else if (initOk && shareMode == ShareMode::Extend && !useAmyuni) {
            if (!broker.Open() || !broker.CreateMonitor(0xD35C0001u, width, height, fps)) {
                initOk = false;
                std::lock_guard<std::mutex> lk(statusMtx);
                status.errorCode = "BROKER_CREATE_FAILED";
                status.errorMessage = "Failed to open DeskWingIdd broker or create virtual monitor.";
            } else {
                useDriverBroker = true;
                broker.StartLeaseThread([&]() {
                    leaseLost.store(true);
                    std::lock_guard<std::mutex> lk(statusMtx);
                    status.errorCode = "LEASE_LOST";
                    status.errorMessage = "DeskWingIdd monitor lease renewal failed.";
                });
                auto b = tabdisplay::host::WaitForDeskWingMonitorBounds(4000);
                if (!b.has_value()) {
                    initOk = false;
                    std::lock_guard<std::mutex> lk(statusMtx);
                    status.errorCode = "MONITOR_TOPOLOGY_TIMEOUT";
                    status.errorMessage = "Virtual monitor did not become active in Windows DisplayConfig within 4s.";
                } else {
                    width = static_cast<uint32_t>(std::max(2, b->width & ~1));
                    height = static_cast<uint32_t>(std::max(2, b->height & ~1));
                    injector.SetMonitorBounds(*b);
                    boundsResolved.store(true);
                }
            }
        } else if (initOk && (shareMode == ShareMode::ShareMonitor || useAmyuni)) {
            MONITORINFOEXW mi{};
            mi.cbSize = sizeof(mi);
            bool monValid = GetMonitorInfoW(selectedMonitor.hmonitor, &mi) != FALSE &&
                            mi.rcMonitor.left == selectedMonitor.bounds.originX &&
                            mi.rcMonitor.top == selectedMonitor.bounds.originY &&
                            (mi.rcMonitor.right - mi.rcMonitor.left) == selectedMonitor.bounds.width &&
                            (mi.rcMonitor.bottom - mi.rcMonitor.top) == selectedMonitor.bounds.height;
            if (!monValid) {
                initOk = false;
                std::lock_guard<std::mutex> lk(statusMtx);
                status.errorCode = "SOURCE_LOST";
                status.errorMessage = "Selected monitor changed or disconnected before capture started.";
            } else {
                useDxgi = dxgiCap.InitByHmonitor(d3dDev.Get(), d3dCtx.Get(), selectedMonitor.hmonitor, selectedMonitor.bounds);
                if (!useDxgi) {
                    useWinOrMon = winOrMonCap.InitMonitor(d3dDev.Get(), d3dCtx.Get(), selectedMonitor.bounds);
                }
                if (!useDxgi && !useWinOrMon) {
                    initOk = false;
                    std::lock_guard<std::mutex> lk(statusMtx);
                    status.errorCode = "CAPTURE_INIT_FAILED";
                    status.errorMessage = "Unable to initialize capture for the selected monitor.";
                } else {
                    injector.SetMonitorBounds(selectedMonitor.bounds);
                    boundsResolved.store(true);
                }
            }
        } else if (initOk && shareMode == ShareMode::ShareWindow) {
            if (!winOrMonCap.InitWindow(d3dDev.Get(), d3dCtx.Get(), selectedHwnd)) {
                initOk = false;
                std::lock_guard<std::mutex> lk(statusMtx);
                status.errorCode = "INVALID_WINDOW";
                status.errorMessage = "Selected window handle is no longer valid.";
            } else {
                auto b = winOrMonCap.Bounds();
                width = static_cast<uint32_t>(std::max(2, b.width & ~1));
                height = static_cast<uint32_t>(std::max(2, b.height & ~1));
                injector.SetMonitorBounds(b);
                boundsResolved.store(true);
                useWinOrMon = true;
            }
        }

        ComPtr<ID3D11Texture2D> gpuTex;
        tabdisplay::host::H264Encoder encoder;
        if (initOk) {
            D3D11_TEXTURE2D_DESC texDesc{};
            texDesc.Width = width;
            texDesc.Height = height;
            texDesc.MipLevels = 1;
            texDesc.ArraySize = 1;
            texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            texDesc.SampleDesc.Count = 1;
            texDesc.Usage = D3D11_USAGE_DEFAULT;
            texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            if (FAILED(d3dDev->CreateTexture2D(&texDesc, nullptr, &gpuTex))) {
                initOk = false;
                std::lock_guard<std::mutex> lk(statusMtx);
                status.errorCode = "TEXTURE_INIT_FAILED";
                status.errorMessage = "CreateTexture2D failed.";
            }
        }
        if (initOk && !encoder.Init(d3dDev.Get(), d3dCtx.Get(), width, height, fps, bitrate)) {
            initOk = false;
            std::lock_guard<std::mutex> lk(statusMtx);
            status.errorCode = "ENCODER_INIT_FAILED";
            status.errorMessage = "Media Foundation H.264 encoder failed to initialize.";
        }

        if (!initOk) {
            emitStatus(SessionState::Failed);
            injector.ReleaseAll();
            encoder.Shutdown();
            broker.DestroyMonitor();
            broker.Close();
            dxgiCap.Shutdown();
            winOrMonCap.Shutdown();
            sessionHandler.Terminate(false);
            authSync.connected.store(false);
            tlsStream.reset();
            shutdown(clientSock, SD_BOTH);
            closesocket(clientSock);
            if (reader.joinable()) reader.join();
            {
                std::lock_guard<std::mutex> lk(connCtrlMtx);
                activeConn = nullptr;
            }
            if (maxSeconds > 0 || stopRequested.load()) break;
            emitStatus(SessionState::Discovering);
            continue;
        }

        captureActive.store(true);
        {
            std::lock_guard<std::mutex> lk(webInputMtx);
            webOnInput = [&](const InputEventPayload& ev) {
                if (captureActive.load() && boundsResolved.load() &&
                    (connCtrl.liveControlAllowed.load() || cliAllowControl) && !cliForceViewOnly) {
                    injector.Inject(ev);
                }
            };
            webOnKey = [&](const KeyEventPayload& kev) {
                if (captureActive.load() &&
                    (connCtrl.liveControlAllowed.load() || cliAllowControl) && !cliForceViewOnly) {
                    injector.InjectKey(kev);
                }
            };
        }
        {
            std::lock_guard<std::mutex> lk(statusMtx);
            status.encoder = encoder.EncoderName();
            status.activeMode = std::to_string(width) + "x" + std::to_string(height) + "@" + std::to_string(fps);
        }
        std::string capPath = useDriverBroker ? "DeskWingIdd" : (useDxgi ? "DXGI" : (useWinOrMon ? "GDI" : "Demo"));
        std::cout << "[Host] Mode=" << ToString(shareMode) << " Capture=" << capPath
                  << " Encoder=" << encoder.EncoderName()
                  << " (" << width << "x" << height << "@" << fps << ", " << (bitrate / 1000000) << " Mbps)" << std::endl;

        ModeSetPayload mode{ static_cast<uint16_t>(width), static_cast<uint16_t>(height), static_cast<uint16_t>(fps), 1 };
        auto modeBytes = EncodeModeSet(mode);
        sendPacket(MessageType::ModeSet, seq++, curModeGen.load(), connSessionId,
                   modeBytes.data(), static_cast<uint32_t>(modeBytes.size()));

        if (!encoder.AvcConfigAnnexB().empty()) {
            const auto& cfg = encoder.AvcConfigAnnexB();
            sendPacket(MessageType::AvcConfig, seq++, curModeGen.load(), NowUs(),
                       cfg.data(), static_cast<uint32_t>(cfg.size()));
        }
        encoder.RequestKeyFrame();

        tabdisplay::host::AudioLoopbackCapture audioCap;
        if (audioEnabled) {
            audioCap.Start([&](const uint8_t* pcm, size_t len) {
                if (!authSync.connected.load() || stopRequested.load() || connCtrl.revokeThisConnection.load()) return;
                size_t offset = 0;
                while (offset < len) {
                    size_t chunk = std::min<size_t>(len - offset, kMaxAudioPayload);
                    sendPacket(MessageType::AudioFrame, seq++, curModeGen.load(), NowUs(),
                               pcm + offset, static_cast<uint32_t>(chunk));
                    offset += chunk;
                }
            });
            AudioConfigPayload acfg{ audioCap.SampleRate(), audioCap.Channels(), audioCap.BitsPerSample() };
            auto acfgBytes = EncodeAudioConfig(acfg);
            sendPacket(MessageType::AudioConfig, seq++, curModeGen.load(), NowUs(),
                       acfgBytes.data(), static_cast<uint32_t>(acfgBytes.size()));
        }

        emitStatus(SessionState::WaitingForFirstFrame);

        std::vector<uint8_t> bgraBuf;
        if (isViewOnlyDemo) {
            bgraBuf.resize(static_cast<size_t>(width) * height * 4);
        }

        auto startTime = std::chrono::steady_clock::now();
        auto waitingSince = startTime;
        bool retriedFirstFrame = false;
        auto lastStatTime = startTime;
        auto nextTick = startTime;
        const auto framePeriod = std::chrono::microseconds(1000000 / fps);
        uint64_t frameIdx = 0;
        uint64_t totalEncUs = 0;
        uint64_t totalCapGenUs = 0;
        uint64_t encodedInSec = 0;
        uint64_t lastBrokerFrame = 0;

        while (authSync.connected.load() && !stopRequested.load() && !leaseLost.load() && !connCtrl.revokeThisConnection.load()) {
            if (maxSeconds > 0) {
                auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now() - startTime).count();
                if (elapsed >= maxSeconds) break;
            }

            if (!isViewOnlyDemo && IsDesktopLockedOrSecure()) {
                injector.ReleaseAll();
                std::lock_guard<std::mutex> lk(statusMtx);
                status.errorCode = "DESKTOP_LOCKED";
                status.errorMessage = "Windows desktop locked or secure prompt active; stream stopped.";
                break;
            }

            if (keyframeRequested.exchange(false) || webKeyframeRequested.exchange(false)) {
                encoder.RequestKeyFrame();
            }

            // First-frame acknowledgement deadline & retry
            SessionState curStateCopy;
            {
                std::lock_guard<std::mutex> lk(statusMtx);
                curStateCopy = status.state;
            }
            if (curStateCopy == SessionState::WaitingForFirstFrame) {
                auto waitMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - waitingSince).count();
                if (waitMs >= 5000 && !retriedFirstFrame) {
                    retriedFirstFrame = true;
                    encoder.RequestKeyFrame();
                    if (!encoder.AvcConfigAnnexB().empty()) {
                        const auto& cfg = encoder.AvcConfigAnnexB();
                        sendPacket(MessageType::AvcConfig, seq++, curModeGen.load(), NowUs(),
                                   cfg.data(), static_cast<uint32_t>(cfg.size()));
                    }
                    {
                        std::lock_guard<std::mutex> lk(statusMtx);
                        status.errorCode = "FIRST_FRAME_RETRY";
                        status.errorMessage = "Waiting for viewer first frame; retrying keyframe...";
                    }
                    emitStatus(SessionState::WaitingForFirstFrame);
                } else if (waitMs >= 10000) {
                    {
                        std::lock_guard<std::mutex> lk(statusMtx);
                        status.errorCode = "DECODER_TIMEOUT";
                        status.errorMessage = "Viewer decoder did not acknowledge first rendered frame within 10s.";
                    }
                    emitStatus(SessionState::Failed);
                    break;
                }
            }

            if (useAmyuni && !nativeDisplay.Current()) break;
            auto capT0 = std::chrono::steady_clock::now();
            bool hasFrame = false;
            if (useDriverBroker) {
                hasFrame = broker.AcquireFrame(d3dDev.Get(), d3dCtx.Get(), gpuTex, lastBrokerFrame);
            } else if (useDxgi) {
                auto dxSt = dxgiCap.AcquireFrameEx(gpuTex, 4);
                if (dxSt == tabdisplay::host::DxgiAcquireStatus::AccessLost) {
                    std::lock_guard<std::mutex> lk(statusMtx);
                    status.errorCode = "SOURCE_LOST";
                    status.errorMessage = "Selected monitor DXGI capture lost.";
                    break;
                }
                hasFrame = (dxSt == tabdisplay::host::DxgiAcquireStatus::NewFrame) ||
                           (dxSt == tabdisplay::host::DxgiAcquireStatus::Timeout && dxgiCap.HasFirstFrame());
            } else if (useWinOrMon) {
                uint32_t cw = 0, ch = 0;
                hasFrame = winOrMonCap.AcquireFrame(gpuTex, cw, ch);
                if (!hasFrame && shareMode == ShareMode::ShareWindow && (!IsWindow(selectedHwnd) || IsIconic(selectedHwnd))) {
                    std::lock_guard<std::mutex> lk(statusMtx);
                    status.errorCode = "SOURCE_LOST";
                    status.errorMessage = "Selected window was closed or minimized.";
                    break;
                }
                if (hasFrame && (cw != width || ch != height)) {
                    width = cw;
                    height = ch;
                    injector.SetMonitorBounds(winOrMonCap.Bounds());
                    encoder.Shutdown();
                    if (!encoder.Init(d3dDev.Get(), d3dCtx.Get(), width, height, fps, bitrate)) {
                        std::lock_guard<std::mutex> lk(statusMtx);
                        status.errorCode = "ENCODER_INIT_FAILED";
                        status.errorMessage = "Encoder re-initialization failed after window resize.";
                        break;
                    }
                    uint32_t newGen = curModeGen.fetch_add(1) + 1;
                    {
                        std::lock_guard<std::mutex> lk(statusMtx);
                        pendingFrameSeqs.clear();
                        pendingFrameOrder.clear();
                        lastAckedFrameSeq = 0;
                        status.activeMode = std::to_string(width) + "x" + std::to_string(height) + "@" + std::to_string(fps);
                        status.state = SessionState::WaitingForFirstFrame;
                    }
                    waitingSince = std::chrono::steady_clock::now();
                    retriedFirstFrame = false;
                    ModeSetPayload newMode{ static_cast<uint16_t>(width), static_cast<uint16_t>(height), static_cast<uint16_t>(fps), 1 };
                    auto nm = EncodeModeSet(newMode);
                    sendPacket(MessageType::ModeSet, seq++, newGen, connSessionId, nm.data(), static_cast<uint32_t>(nm.size()));
                    if (!encoder.AvcConfigAnnexB().empty()) {
                        const auto& cfg = encoder.AvcConfigAnnexB();
                        sendPacket(MessageType::AvcConfig, seq++, newGen, NowUs(), cfg.data(), static_cast<uint32_t>(cfg.size()));
                    }
                    encoder.RequestKeyFrame();
                }
            } else {
                RenderAnimatedPattern(bgraBuf, width, height, frameIdx);
                d3dCtx->UpdateSubresource(gpuTex.Get(), 0, nullptr, bgraBuf.data(), width * 4, 0);
                hasFrame = true;
            }
            auto capT1 = std::chrono::steady_clock::now();
            totalCapGenUs += static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(capT1 - capT0).count());

            if (useAmyuni && !nativeDisplay.Current()) break;
            if (hasFrame) {
                {
                    std::lock_guard<std::mutex> lk(statusMtx);
                    status.framesCaptured++;
                }
                tabdisplay::host::EncodedAccessUnit au;
                uint64_t ts100ns = frameIdx * (10000000ULL / fps);
                if (encoder.EncodeBgraTexture(gpuTex.Get(), ts100ns, au)) {
                    totalEncUs += au.encodeTimeUs;
                    ++encodedInSec;

                    uint32_t frameSeq = seq++;
                    uint32_t mGen = curModeGen.load();
                    uint64_t framePtsUs = (frameIdx + 1) * (1000000ULL / fps);
                    {
                        std::lock_guard<std::mutex> lk(statusMtx);
                        status.framesEncoded++;
                        pendingFrameSeqs.insert(frameSeq);
                        pendingFrameOrder.push_back(frameSeq);
                        while (pendingFrameOrder.size() > 300) {
                            pendingFrameSeqs.erase(pendingFrameOrder.front());
                            pendingFrameOrder.pop_front();
                        }
                    }

                    std::vector<uint8_t> framePayload(1 + au.annexB.size());
                    framePayload[0] = au.isIdr ? static_cast<uint8_t>(VideoFlags::Idr) : 0;
                    std::memcpy(framePayload.data() + 1, au.annexB.data(), au.annexB.size());

                    if (!sendPacket(MessageType::VideoFrame, frameSeq, mGen, framePtsUs,
                                    framePayload.data(), static_cast<uint32_t>(framePayload.size()))) {
                        break;
                    }
                    std::lock_guard<std::mutex> lk(statusMtx);
                    status.framesSent++;
                }
            }

            ++frameIdx;
            auto nowStat = std::chrono::steady_clock::now();
            auto statUs = std::chrono::duration_cast<std::chrono::microseconds>(nowStat - lastStatTime).count();
            if (statUs >= 1000000) {
                double realFps = (static_cast<double>(encodedInSec) * 1000000.0) / static_cast<double>(statUs);
                uint64_t avgEnc = encodedInSec > 0 ? (totalEncUs / encodedInSec) : 0;
                uint64_t avgCap = encodedInSec > 0 ? (totalCapGenUs / encodedInSec) : 0;
                SessionState stSnap;
                {
                    std::lock_guard<std::mutex> lk(statusMtx);
                    status.fps = realFps;
                    status.encodeUs = avgEnc;
                    status.capOrGenUs = avgCap;
                    stSnap = status.state;
                }
                emitStatus(stSnap);
                std::cout << "[Host] frame=" << frameIdx
                          << " encFps=" << std::fixed << std::setprecision(1) << realFps
                          << (isViewOnlyDemo ? " demoGenUs=" : " capUs=") << avgCap
                          << " avgEncUs=" << avgEnc << std::endl;
                encodedInSec = 0;
                totalEncUs = 0;
                totalCapGenUs = 0;
                lastStatTime = nowStat;
            }

            auto nowAfter = std::chrono::steady_clock::now();
            nextTick += framePeriod;
            if (nextTick < nowAfter) {
                nextTick = nowAfter;
            } else {
                std::this_thread::sleep_until(nextTick);
            }
        }

        captureActive.store(false);
        {
            std::lock_guard<std::mutex> lk(webInputMtx);
            webOnInput = nullptr;
            webOnKey = nullptr;
        }
        audioCap.Stop();
        injector.ReleaseAll();
        sendPacket(MessageType::ScreenBlank, seq++, curModeGen.load(), NowUs(), nullptr, 0);
        sendPacket(MessageType::Close, seq++, curModeGen.load(), NowUs(), nullptr, 0);
        authSync.connected.store(false);

        encoder.Shutdown();
        broker.DestroyMonitor();
        broker.Close();
        dxgiCap.Shutdown();
        winOrMonCap.Shutdown();

        tlsStream.reset();
        shutdown(clientSock, SD_BOTH);
        closesocket(clientSock);
        if (reader.joinable()) reader.join();

        {
            std::lock_guard<std::mutex> lk(connCtrlMtx);
            activeConn = nullptr;
        }

        bool hasErr = false;
        {
            std::lock_guard<std::mutex> lk(statusMtx);
            hasErr = !status.errorCode.empty() && status.errorCode != "FIRST_FRAME_RETRY";
        }
        if (hasErr) {
            emitStatus(SessionState::Failed);
        }

        std::cout << "[Host] Viewer disconnected" << std::endl;
        if (maxSeconds > 0 || stopRequested.load()) break;
        emitStatus(SessionState::Discovering);
    }

    webServer.Stop();
    lanBeacon.Stop();
    closesocket(listenSock);
    {
        std::lock_guard<std::mutex> lk(statusMtx);
        status.stopAck = true;
    }
    emitStatus(SessionState::Idle);
    return shutdownHost(0);
}
