#include "lan_discovery.hpp"
#include <winsock2.h>
#include <ws2tcpip.h>

namespace tabdisplay::host {

LanDiscoveryBeacon::~LanDiscoveryBeacon() {
    Stop();
}

bool LanDiscoveryBeacon::Start(const std::string& hostName, const std::string& fingerprintPrefix, uint16_t tlsPort) {
    if (m_running.exchange(true)) return true;
    m_payload = "DESKWING1|" + hostName + "|" + std::to_string(tlsPort) + "|" + fingerprintPrefix;
    m_thread = std::thread(&LanDiscoveryBeacon::RunLoop, this);
    return true;
}

void LanDiscoveryBeacon::Stop() {
    if (!m_running.exchange(false)) return;
    if (m_thread.joinable()) m_thread.join();
}

void LanDiscoveryBeacon::RunLoop() {
    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) return;

    BOOL bcast = TRUE;
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&bcast), sizeof(bcast));

    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(kLanDiscoveryPort);
    dst.sin_addr.s_addr = INADDR_BROADCAST;

    while (m_running.load()) {
        sendto(sock, m_payload.data(), static_cast<int>(m_payload.size()), 0,
               reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
        for (int i = 0; i < 10 && m_running.load(); ++i) {
            Sleep(100);
        }
    }
    closesocket(sock);
}

} // namespace tabdisplay::host
