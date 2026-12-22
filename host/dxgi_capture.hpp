#pragma once

#include "tabdisplay_protocol.hpp"
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>

namespace tabdisplay::host {

enum class DxgiAcquireStatus {
    NewFrame,
    Timeout,
    AccessLost,
    Error
};

class DxgiCapture {
public:
    DxgiCapture() = default;
    ~DxgiCapture();

    // Finds a non-primary extended output (or explicit outputIndex >= 0).
    bool Init(ID3D11Device* device, ID3D11DeviceContext* context, int outputIndex = -1);
    bool InitByHmonitor(ID3D11Device* device, ID3D11DeviceContext* context,
                        HMONITOR targetHmonitor, const tabdisplay::proto::MonitorBounds& expectedBounds);
    void Shutdown();

    DxgiAcquireStatus AcquireFrameEx(Microsoft::WRL::ComPtr<ID3D11Texture2D>& outBgraTex, uint32_t timeoutMs = 4);
    bool AcquireFrame(Microsoft::WRL::ComPtr<ID3D11Texture2D>& outBgraTex, bool& outAccessLost);

    tabdisplay::proto::MonitorBounds Bounds() const { return m_bounds; }
    std::wstring OutputName() const { return m_outputName; }
    bool HasFirstFrame() const { return m_hasFirstFrame; }

    // Finds the DXGI adapter LUID that owns the given HMONITOR (essential on hybrid iGPU/dGPU laptops).
    static bool FindAdapterForMonitor(HMONITOR targetHmonitor, Microsoft::WRL::ComPtr<IDXGIAdapter1>& outAdapter);

private:
    Microsoft::WRL::ComPtr<ID3D11Device> m_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> m_dupl;
    tabdisplay::proto::MonitorBounds m_bounds{};
    std::wstring m_outputName;
    bool m_hasFirstFrame = false;
};

} // namespace tabdisplay::host
