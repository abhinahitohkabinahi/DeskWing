#include "web_viewer_server.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>

using namespace tabdisplay::proto;

namespace tabdisplay::host {

namespace {

bool SendAllRaw(SOCKET s, const uint8_t* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int n = send(s, reinterpret_cast<const char*>(data + sent),
                     static_cast<int>(std::min<size_t>(len - sent, 65536)), 0);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool RecvExactRaw(SOCKET s, uint8_t* data, size_t len) {
    size_t got = 0;
    while (got < len) {
        int n = recv(s, reinterpret_cast<char*>(data + got),
                     static_cast<int>(std::min<size_t>(len - got, 65536)), 0);
        if (n <= 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

std::string ComputeWsAcceptKey(const std::string& clientKey) {
    static const char* kWsGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::string input = clientKey + kWsGuid;

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    std::vector<uint8_t> digest(20, 0);

    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA1_ALGORITHM, nullptr, 0) != 0) return {};
    if (BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0) == 0) {
        BCryptHashData(hHash, reinterpret_cast<PUCHAR>(input.data()),
                       static_cast<ULONG>(input.size()), 0);
        BCryptFinishHash(hHash, digest.data(), static_cast<ULONG>(digest.size()), 0);
        BCryptDestroyHash(hHash);
    }
    BCryptCloseAlgorithmProvider(hAlg, 0);

    DWORD b64Len = 0;
    if (!CryptBinaryToStringA(digest.data(), static_cast<DWORD>(digest.size()),
                              CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &b64Len)) {
        return {};
    }
    std::string b64(b64Len, '\0');
    if (!CryptBinaryToStringA(digest.data(), static_cast<DWORD>(digest.size()),
                              CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, b64.data(), &b64Len)) {
        return {};
    }
    while (!b64.empty() && b64.back() == '\0') b64.pop_back();
    return b64;
}

std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::string ToLower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string ExtractQueryParam(const std::string& query, const std::string& key) {
    std::string prefix = key + "=";
    size_t pos = 0;
    while (pos < query.size()) {
        size_t amp = query.find('&', pos);
        std::string part = (amp == std::string::npos) ? query.substr(pos) : query.substr(pos, amp - pos);
        if (part.compare(0, prefix.size(), prefix) == 0) {
            return part.substr(prefix.size());
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return {};
}

bool ConstantTimeEqual(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    uint8_t diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0;
}

uint64_t SteadyNowUs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

const char* kFallbackHtml =
    "<!doctype html><html lang='en'><head><meta charset='utf-8'/>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'/>"
    "<title>DeskWing Web Viewer</title>"
    "<style>body{margin:0;background:#111113;color:#f5f5f7;font-family:system-ui,sans-serif;"
    "display:grid;place-items:center;height:100vh;text-align:center}"
    "p{color:#98989f;max-width:420px;line-height:1.5}</style></head>"
    "<body><div><h2>DeskWing Web Viewer</h2>"
    "<p>viewer-web/index.html was not found next to deskwing-host.exe. "
    "Copy the viewer-web folder beside the host executable and reload.</p></div></body></html>";

const char* kForbiddenHtml =
    "<!doctype html><html lang='en'><head><meta charset='utf-8'/>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'/>"
    "<title>DeskWing — Link Expired</title>"
    "<style>body{margin:0;background:#0b0b0d;color:#f5f5f7;font-family:system-ui,sans-serif;"
    "display:grid;place-items:center;height:100vh;text-align:center;padding:24px}"
    "p{color:#98989f;max-width:420px;line-height:1.5}</style></head>"
    "<body><div><h2>Scan the latest QR code</h2>"
    "<p>This DeskWing link is missing or expired. Open DeskWing on your PC and scan the current QR code to connect.</p></div></body></html>";

} // namespace

struct WebViewerServer::ConnIo {
    SOCKET sock = INVALID_SOCKET;
    std::unique_ptr<TlsStream> tls;
    std::mutex sendMtx;

    explicit ConnIo(SOCKET s) : sock(s) {}

    bool SendAll(const uint8_t* data, size_t len) {
        if (tls) return tls->SendAll(data, len);
        return SendAllRaw(sock, data, len);
    }

    bool RecvExact(uint8_t* data, size_t len) {
        if (tls) return tls->RecvExact(data, len);
        return RecvExactRaw(sock, data, len);
    }

    void CloseSocket() {
        if (sock != INVALID_SOCKET) {
            shutdown(sock, SD_BOTH);
            closesocket(sock);
            sock = INVALID_SOCKET;
        }
    }
};

struct WebViewerServer::WsClient {
    std::shared_ptr<ConnIo> io;
    std::atomic<bool> alive{ true };
    explicit WsClient(std::shared_ptr<ConnIo> c) : io(std::move(c)) {}
};

WebViewerServer::~WebViewerServer() {
    Stop();
}

bool WebViewerServer::Start(uint16_t port, bool allowLan, PCCERT_CONTEXT tlsCert,
                            std::string authToken, WebViewerCallbacks callbacks) {
    if (m_running.load()) return true;
    if (port == 0) return false;

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;

    BOOL yes = TRUE;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(allowLan ? INADDR_ANY : INADDR_LOOPBACK);

    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        listen(s, SOMAXCONN) != 0) {
        closesocket(s);
        return false;
    }

    m_port = port;
    m_listenSock = static_cast<uint64_t>(s);
    m_tlsCert = tlsCert;
    {
        std::lock_guard<std::mutex> lk(m_tokenMtx);
        m_authToken = std::move(authToken);
    }
    m_callbacks = std::move(callbacks);
    m_running.store(true);
    m_acceptThread = std::thread([this]() { AcceptLoop(); });
    return true;
}

void WebViewerServer::Stop() {
    if (!m_running.exchange(false)) return;

    SOCKET ls = static_cast<SOCKET>(m_listenSock);
    if (ls != INVALID_SOCKET) {
        closesocket(ls);
        m_listenSock = static_cast<uint64_t>(INVALID_SOCKET);
    }

    {
        std::lock_guard<std::mutex> lk(m_clientsMtx);
        for (auto& c : m_clients) {
            c->alive.store(false);
            c->io->CloseSocket();
        }
        m_clients.clear();
    }

    if (m_acceptThread.joinable()) {
        m_acceptThread.join();
    }
}

void WebViewerServer::SetAuthToken(std::string authToken) {
    std::lock_guard<std::mutex> lk(m_tokenMtx);
    m_authToken = std::move(authToken);
}

std::string WebViewerServer::AuthToken() const {
    std::lock_guard<std::mutex> lk(m_tokenMtx);
    return m_authToken;
}

bool WebViewerServer::ValidateToken(const std::string& candidate) const {
    std::lock_guard<std::mutex> lk(m_tokenMtx);
    if (m_authToken.empty()) return true;
    return ConstantTimeEqual(candidate, m_authToken);
}

size_t WebViewerServer::ClientCount() const {
    std::lock_guard<std::mutex> lk(m_clientsMtx);
    return m_clients.size();
}

void WebViewerServer::UpdateStreamMeta(const std::vector<uint8_t>& modeSetPayload,
                                       const std::vector<uint8_t>& avcConfigAnnexB,
                                       uint32_t modeGen) {
    std::lock_guard<std::mutex> lk(m_metaMtx);
    if (!modeSetPayload.empty()) m_lastModeSet = modeSetPayload;
    if (!avcConfigAnnexB.empty()) m_lastAvcConfig = avcConfigAnnexB;
    m_lastModeGen = modeGen;
}

void WebViewerServer::BroadcastPacket(MessageType type,
                                      uint32_t sequence,
                                      uint32_t modeGen,
                                      uint64_t timestampUs,
                                      const uint8_t* payload,
                                      uint32_t payloadLen) {
    std::vector<std::shared_ptr<WsClient>> snapshot;
    {
        std::lock_guard<std::mutex> lk(m_clientsMtx);
        if (m_clients.empty()) return;
        snapshot = m_clients;
    }

    MessageHeader hdr{};
    hdr.magic = kMagic;
    hdr.version = kProtocolVersion;
    hdr.type = type;
    hdr.payloadLen = payloadLen;
    hdr.sequence = sequence;
    hdr.modeGen = modeGen;
    hdr.timestampUs = timestampUs;
    auto hdrBytes = EncodeHeader(hdr);

    std::vector<uint8_t> packet(kHeaderSize + payloadLen);
    std::memcpy(packet.data(), hdrBytes.data(), kHeaderSize);
    if (payload && payloadLen > 0) {
        std::memcpy(packet.data() + kHeaderSize, payload, payloadLen);
    }

    for (auto& c : snapshot) {
        if (!c->alive.load()) continue;
        if (!SendWsFrame(*c, 0x2, packet.data(), packet.size())) {
            c->alive.store(false);
        }
    }
}

void WebViewerServer::AcceptLoop() {
    SOCKET ls = static_cast<SOCKET>(m_listenSock);
    while (m_running.load()) {
        sockaddr_in peer{};
        int peerLen = sizeof(peer);
        SOCKET client = accept(ls, reinterpret_cast<sockaddr*>(&peer), &peerLen);
        if (client == INVALID_SOCKET) {
            if (!m_running.load()) break;
            continue;
        }
        BOOL nodelay = TRUE;
        setsockopt(client, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

        std::thread([this, sockHandle = static_cast<uint64_t>(client)]() {
            HandleConnection(sockHandle);
        }).detach();
    }
}

void WebViewerServer::HandleConnection(uint64_t sockHandle) {
    SOCKET s = static_cast<SOCKET>(sockHandle);
    auto io = std::make_shared<ConnIo>(s);

    // Give idle/scanner connections a short receive timeout so threads never hang
    DWORD rcvTimeoutMs = 15000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcvTimeoutMs), sizeof(rcvTimeoutMs));

    // Transparently upgrade TLS ClientHello (0x16) to HTTPS/WSS while keeping local HTTP working
    if (m_tlsCert != nullptr) {
        uint8_t firstByte = 0;
        int pn = recv(s, reinterpret_cast<char*>(&firstByte), 1, MSG_PEEK);
        if (pn <= 0) {
            io->CloseSocket();
            return;
        }
        if (firstByte == 0x16) {
            auto tls = std::make_unique<TlsStream>(s, m_tlsCert);
            if (!tls->Handshake()) {
                io->CloseSocket();
                return;
            }
            io->tls = std::move(tls);
        }
    }

    std::string req;
    req.reserve(2048);
    uint8_t ch = 0;
    while (req.size() < 16384) {
        if (!io->RecvExact(&ch, 1)) {
            io->CloseSocket();
            return;
        }
        req.push_back(static_cast<char>(ch));
        if (req.size() >= 4 && req.compare(req.size() - 4, 4, "\r\n\r\n") == 0) {
            break;
        }
    }

    // Clear receive timeout for long-lived WebSocket streams
    DWORD noTimeout = 0;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&noTimeout), sizeof(noTimeout));

    std::istringstream iss(req);
    std::string method, rawTarget, httpVer;
    iss >> method >> rawTarget >> httpVer;

    std::string path = rawTarget;
    std::string query;
    size_t qpos = rawTarget.find('?');
    if (qpos != std::string::npos) {
        path = rawTarget.substr(0, qpos);
        query = rawTarget.substr(qpos + 1);
    }

    std::string upgradeHeader;
    std::string wsKey;
    std::string line;
    std::getline(iss, line); // consume remainder of request line
    while (std::getline(iss, line)) {
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string name = ToLower(Trim(line.substr(0, colon)));
        std::string val = Trim(line.substr(colon + 1));
        if (name == "upgrade") upgradeHeader = ToLower(val);
        else if (name == "sec-websocket-key") wsKey = val;
    }

    if (method == "GET" && path == "/ws" && upgradeHeader == "websocket" && !wsKey.empty()) {
        std::string tok = ExtractQueryParam(query, "t");
        if (!ValidateToken(tok)) {
            const char* resp403 = "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            io->SendAll(reinterpret_cast<const uint8_t*>(resp403), std::strlen(resp403));
            io->CloseSocket();
            return;
        }
        ServeWebSocket(io, wsKey);
        return;
    }

    if (method == "GET") {
        ServeHttpResponse(*io, path, query);
    }
    io->CloseSocket();
}

void WebViewerServer::ServeHttpResponse(ConnIo& io, const std::string& path, const std::string& query) {
    std::string body;
    std::string statusLine;
    std::string contentType = "text/html; charset=utf-8";

    if (path == "/health") {
        statusLine = "HTTP/1.1 200 OK\r\n";
        contentType = "application/json";
        body = std::string("{\"ok\":true,\"clients\":") + std::to_string(ClientCount()) +
               ",\"tls\":" + (m_tlsCert ? "true" : "false") + "}";
    } else {
        std::string pathTok;
        if (path.compare(0, 3, "/s/") == 0) {
            pathTok = path.substr(3);
        } else if (path == "/" || path == "/index.html") {
            pathTok = ExtractQueryParam(query, "t");
        }

        if (ValidateToken(pathTok) && (path == "/" || path == "/index.html" || path.compare(0, 3, "/s/") == 0)) {
            statusLine = "HTTP/1.1 200 OK\r\n";
            body = LoadHtmlPage();
        } else if (path == "/" || path == "/index.html" || path.compare(0, 3, "/s/") == 0) {
            statusLine = "HTTP/1.1 403 Forbidden\r\n";
            body = kForbiddenHtml;
        } else {
            statusLine = "HTTP/1.1 404 Not Found\r\n";
            contentType = "text/plain";
            body = "Not found";
        }
    }

    std::ostringstream resp;
    resp << statusLine
         << "Content-Type: " << contentType << "\r\n"
         << "Content-Length: " << body.size() << "\r\n"
         << "Cache-Control: no-store\r\n"
         << "Connection: close\r\n\r\n"
         << body;
    std::string out = resp.str();
    io.SendAll(reinterpret_cast<const uint8_t*>(out.data()), out.size());
}

void WebViewerServer::ServeWebSocket(std::shared_ptr<ConnIo> io, const std::string& wsKey) {
    std::string acceptKey = ComputeWsAcceptKey(wsKey);
    if (acceptKey.empty()) {
        io->CloseSocket();
        return;
    }

    std::ostringstream hs;
    hs << "HTTP/1.1 101 Switching Protocols\r\n"
       << "Upgrade: websocket\r\n"
       << "Connection: Upgrade\r\n"
       << "Sec-WebSocket-Accept: " << acceptKey << "\r\n\r\n";
    std::string hsStr = hs.str();
    if (!io->SendAll(reinterpret_cast<const uint8_t*>(hsStr.data()), hsStr.size())) {
        io->CloseSocket();
        return;
    }

    auto client = std::make_shared<WsClient>(io);
    {
        std::lock_guard<std::mutex> lk(m_clientsMtx);
        m_clients.push_back(client);
    }

    std::cout << "[WebViewer] Browser client connected (" << ClientCount() << " total)" << std::endl;

    {
        std::vector<uint8_t> modeSet, avcCfg;
        uint32_t mGen = 1;
        {
            std::lock_guard<std::mutex> lk(m_metaMtx);
            modeSet = m_lastModeSet;
            avcCfg = m_lastAvcConfig;
            mGen = m_lastModeGen;
        }
        auto sendInitPacket = [&](MessageType t, const std::vector<uint8_t>& p) {
            if (p.empty()) return;
            MessageHeader hdr{ kMagic, kProtocolVersion, t, static_cast<uint32_t>(p.size()), 0, mGen, SteadyNowUs() };
            auto hb = EncodeHeader(hdr);
            std::vector<uint8_t> pkt(kHeaderSize + p.size());
            std::memcpy(pkt.data(), hb.data(), kHeaderSize);
            std::memcpy(pkt.data() + kHeaderSize, p.data(), p.size());
            SendWsFrame(*client, 0x2, pkt.data(), pkt.size());
        };
        sendInitPacket(MessageType::ModeSet, modeSet);
        sendInitPacket(MessageType::AvcConfig, avcCfg);
    }

    if (m_callbacks.onClientConnected) m_callbacks.onClientConnected();
    if (m_callbacks.onIdrRequest) m_callbacks.onIdrRequest();

    while (m_running.load() && client->alive.load()) {
        uint8_t opcode = 0;
        std::vector<uint8_t> payload;
        if (!ReadWsFrame(*io, opcode, payload)) {
            break;
        }

        if (opcode == 0x8) { // Close
            break;
        } else if (opcode == 0x9) { // Ping -> Pong
            SendWsFrame(*client, 0xA, payload.data(), payload.size());
        } else if (opcode == 0x2) { // Binary TabDisplay packet
            auto hdr = DecodeAndValidateHeader(payload.data(), payload.size());
            if (!hdr.has_value()) continue;
            if (payload.size() != kHeaderSize + hdr->payloadLen) continue;
            const uint8_t* body = payload.data() + kHeaderSize;

            if (hdr->type == MessageType::IdrRequest) {
                if (m_callbacks.onIdrRequest) m_callbacks.onIdrRequest();
            } else if (hdr->type == MessageType::Heartbeat) {
                SendWsFrame(*client, 0x2, payload.data(), payload.size());
            } else if (hdr->type == MessageType::InputEvent) {
                auto ev = DecodeInputEvent(body, hdr->payloadLen);
                if (ev.has_value() && m_callbacks.onInputEvent) {
                    m_callbacks.onInputEvent(*ev);
                }
            } else if (hdr->type == MessageType::KeyEvent) {
                auto kev = DecodeKeyEvent(body, hdr->payloadLen);
                if (kev.has_value() && m_callbacks.onKeyEvent) {
                    m_callbacks.onKeyEvent(*kev);
                }
            }
        }
    }

    client->alive.store(false);
    {
        std::lock_guard<std::mutex> lk(m_clientsMtx);
        m_clients.erase(std::remove(m_clients.begin(), m_clients.end(), client), m_clients.end());
    }
    io->CloseSocket();
    std::cout << "[WebViewer] Browser client disconnected (" << ClientCount() << " remaining)" << std::endl;
}

bool WebViewerServer::SendWsFrame(WsClient& client, uint8_t opcode, const uint8_t* data, size_t len) {
    uint8_t header[10];
    size_t hdrLen = 0;
    header[0] = static_cast<uint8_t>(0x80 | (opcode & 0x0F));
    if (len < 126) {
        header[1] = static_cast<uint8_t>(len);
        hdrLen = 2;
    } else if (len <= 0xFFFF) {
        header[1] = 126;
        header[2] = static_cast<uint8_t>((len >> 8) & 0xFF);
        header[3] = static_cast<uint8_t>(len & 0xFF);
        hdrLen = 4;
    } else {
        header[1] = 127;
        for (int i = 0; i < 8; ++i) {
            header[2 + i] = static_cast<uint8_t>((static_cast<uint64_t>(len) >> (56 - i * 8)) & 0xFF);
        }
        hdrLen = 10;
    }

    std::lock_guard<std::mutex> lk(client.io->sendMtx);
    if (!client.io->SendAll(header, hdrLen)) return false;
    if (len > 0 && data && !client.io->SendAll(data, len)) return false;
    return true;
}

bool WebViewerServer::ReadWsFrame(ConnIo& io, uint8_t& outOpcode, std::vector<uint8_t>& outPayload) {
    uint8_t hdr[2];
    if (!io.RecvExact(hdr, 2)) return false;

    outOpcode = static_cast<uint8_t>(hdr[0] & 0x0F);
    bool masked = (hdr[1] & 0x80) != 0;
    uint64_t payloadLen = static_cast<uint64_t>(hdr[1] & 0x7F);

    if (payloadLen == 126) {
        uint8_t ext[2];
        if (!io.RecvExact(ext, 2)) return false;
        payloadLen = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
    } else if (payloadLen == 127) {
        uint8_t ext[8];
        if (!io.RecvExact(ext, 8)) return false;
        payloadLen = 0;
        for (int i = 0; i < 8; ++i) {
            payloadLen = (payloadLen << 8) | ext[i];
        }
    }

    if (payloadLen > kMaxControlPayload + kHeaderSize) {
        return false;
    }

    uint8_t maskKey[4]{};
    if (masked && !io.RecvExact(maskKey, 4)) return false;

    outPayload.resize(static_cast<size_t>(payloadLen));
    if (payloadLen > 0 && !io.RecvExact(outPayload.data(), static_cast<size_t>(payloadLen))) {
        return false;
    }
    if (masked) {
        for (size_t i = 0; i < outPayload.size(); ++i) {
            outPayload[i] ^= maskKey[i & 3];
        }
    }
    return true;
}

std::string WebViewerServer::LoadHtmlPage() const {
    wchar_t exePath[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring dir(exePath, len);
    size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) dir = dir.substr(0, slash);

    const std::wstring candidates[] = {
        dir + L"\\viewer-web\\index.html",
        dir + L"\\..\\..\\..\\viewer-web\\index.html",
        L"viewer-web\\index.html"
    };

    for (const auto& path : candidates) {
        std::ifstream f(path, std::ios::binary);
        if (f) {
            std::ostringstream ss;
            ss << f.rdbuf();
            return ss.str();
        }
    }
    return std::string(kFallbackHtml);
}

} // namespace tabdisplay::host
