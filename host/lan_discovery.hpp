#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace tabdisplay::host {

constexpr uint16_t kLanDiscoveryPort = 28261;
constexpr uint16_t kLanTlsPort = 28262;

class LanDiscoveryBeacon {
public:
    LanDiscoveryBeacon() = default;
    ~LanDiscoveryBeacon();

    bool Start(const std::string& hostName, const std::string& fingerprintPrefix, uint16_t tlsPort = kLanTlsPort);
    void Stop();

private:
    void RunLoop();

    std::string m_payload;
    std::atomic<bool> m_running{ false };
    std::thread m_thread;
};

} // namespace tabdisplay::host
