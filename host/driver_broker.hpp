#pragma once

#include "../driver/DriverIoctl.h"
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

namespace tabdisplay::host {

class DriverBroker {
public:
    DriverBroker() = default;
    ~DriverBroker();

    DriverBroker(const DriverBroker&) = delete;
    DriverBroker& operator=(const DriverBroker&) = delete;

    bool Open();
    void Close();
    bool IsOpen() const { return m_devHandle != INVALID_HANDLE_VALUE; }

    bool CreateMonitor(uint32_t serialHash, uint32_t width, uint32_t height, uint32_t refreshHz);
    bool RenewLease();
    void StartLeaseThread(std::function<void()> onLeaseLost);
    void StopLeaseThread();
    bool DestroyMonitor();
    bool AcquireFrame(ID3D11Device* device, ID3D11DeviceContext* context,
                      Microsoft::WRL::ComPtr<ID3D11Texture2D>& outBgraTex,
                      uint64_t& inOutLastFrameNum);

    static std::wstring FindBrokerDevicePath();

private:
    HANDLE m_devHandle = INVALID_HANDLE_VALUE;
    bool m_monitorCreated = false;
    std::atomic<bool> m_leaseRunning{ false };
    std::thread m_leaseThread;
};

} // namespace tabdisplay::host
