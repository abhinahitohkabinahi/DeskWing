#pragma once

#include "tabdisplay_protocol.hpp"
#include "tls_transport.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace tabdisplay::host {

struct WebViewerCallbacks {
    std::function<void()> onClientConnected;
    std::function<void()> onIdrRequest;
    std::function<void(const tabdisplay::proto::InputEventPayload&)> onInputEvent;
    std::function<void(const tabdisplay::proto::KeyEventPayload&)> onKeyEvent;
};

class WebViewerServer {
public:
    WebViewerServer() = default;
    ~WebViewerServer();

    WebViewerServer(const WebViewerServer&) = delete;
    WebViewerServer& operator=(const WebViewerServer&) = delete;

    // Starts HTTP/HTTPS + WS/WSS server on port (e.g. 28261).
    // When tlsCert is non-null, TLS ClientHello connections are upgraded transparently
    // so both https://<ip>:port/s/<token> and http://localhost:port/ work seamlessly.
    bool Start(uint16_t port, bool allowLan, PCCERT_CONTEXT tlsCert,
               std::string authToken, WebViewerCallbacks callbacks);
    void Stop();

    void SetAuthToken(std::string authToken);
    std::string AuthToken() const;

    bool IsRunning() const { return m_running.load(); }
    bool TlsEnabled() const { return m_tlsCert != nullptr; }
    uint16_t Port() const { return m_port; }
    size_t ClientCount() const;

    // Broadcasts a framed TabDisplay packet (24-byte header + payload) to all connected WS clients.
    void BroadcastPacket(tabdisplay::proto::MessageType type,
                         uint32_t sequence,
                         uint32_t modeGen,
                         uint64_t timestampUs,
                         const uint8_t* payload,
                         uint32_t payloadLen);

    // Stores latest ModeSet & AvcConfig so newly connecting browsers can initialize immediately.
    void UpdateStreamMeta(const std::vector<uint8_t>& modeSetPayload,
                          const std::vector<uint8_t>& avcConfigAnnexB,
                          uint32_t modeGen);

private:
    struct ConnIo;
    struct WsClient;

    void AcceptLoop();
    void HandleConnection(uint64_t sockHandle);
    void ServeHttpResponse(ConnIo& io, const std::string& path, const std::string& query);
    void ServeWebSocket(std::shared_ptr<ConnIo> io, const std::string& wsKey);

    bool ValidateToken(const std::string& candidate) const;
    bool SendWsFrame(WsClient& client, uint8_t opcode, const uint8_t* data, size_t len);
    bool ReadWsFrame(ConnIo& io, uint8_t& outOpcode, std::vector<uint8_t>& outPayload);
    std::string LoadHtmlPage() const;

    std::atomic<bool> m_running{ false };
    uint16_t m_port = 0;
    uint64_t m_listenSock = ~0ULL;
    PCCERT_CONTEXT m_tlsCert = nullptr;
    std::thread m_acceptThread;
    WebViewerCallbacks m_callbacks;

    mutable std::mutex m_tokenMtx;
    std::string m_authToken;

    mutable std::mutex m_clientsMtx;
    std::vector<std::shared_ptr<WsClient>> m_clients;

    mutable std::mutex m_metaMtx;
    std::vector<uint8_t> m_lastModeSet;
    std::vector<uint8_t> m_lastAvcConfig;
    uint32_t m_lastModeGen = 1;
};

} // namespace tabdisplay::host
