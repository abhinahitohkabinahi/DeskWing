#pragma once

#include "tabdisplay_protocol.hpp"
#include <d3d11.h>
#include <windows.h>
#include <wrl/client.h>

#include <string>
#include <vector>

namespace tabdisplay::host {

struct ShareTargetInfo {
    std::string id;
    std::string label;
    bool isWindow = false;
    bool isPrimary = false;
    HMONITOR hmonitor = nullptr;
    HWND hwnd = nullptr;
    int monitorIndex = -1;
    tabdisplay::proto::MonitorBounds bounds{};
};

std::vector<ShareTargetInfo> EnumerateMonitorTargets();
std::vector<ShareTargetInfo> EnumerateWindowTargets();

class WindowOrMonitorCapture {
public:
    bool InitMonitor(ID3D11Device* device, ID3D11DeviceContext* context, const tabdisplay::proto::MonitorBounds& bounds);
    bool InitWindow(ID3D11Device* device, ID3D11DeviceContext* context, HWND hwnd);
    void Shutdown();

    bool AcquireFrame(Microsoft::WRL::ComPtr<ID3D11Texture2D>& outBgraTex, uint32_t& outW, uint32_t& outH);
    tabdisplay::proto::MonitorBounds Bounds() const { return m_bounds; }

private:
    bool EnsureTex(uint32_t w, uint32_t h, Microsoft::WRL::ComPtr<ID3D11Texture2D>& tex);

    Microsoft::WRL::ComPtr<ID3D11Device> m_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
    bool m_isWindow = false;
    HWND m_hwnd = nullptr;
    tabdisplay::proto::MonitorBounds m_bounds{};
    std::vector<uint8_t> m_dibPixels;
};

} // namespace tabdisplay::host
