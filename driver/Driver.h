#pragma once

#include "DriverIoctl.h"
#ifndef WIN32_NO_STATUS
#define WIN32_NO_STATUS
#endif
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <wdf.h>
#include <IddCx.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

namespace tabdisplay::driver {

constexpr UINT kMaxBoundedTextures = 3;
constexpr UINT kDefaultWidth = 2560;
constexpr UINT kDefaultHeight = 1600;
constexpr UINT kDefaultRefreshHz = 60;
constexpr UINT kFallbackWidth = 1920;
constexpr UINT kFallbackHeight = 1200;

struct SharedFrameSlot {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<IDXGIKeyedMutex> keyedMutex;
    HANDLE sharedNtHandle = nullptr;
    UINT64 frameNumber = 0;
    UINT width = 0;
    UINT height = 0;
};

class Direct3DDevice {
public:
    HRESULT Init(LUID adapterLuid);
    void Shutdown();

    ID3D11Device5* Device() const { return m_device.Get(); }
    ID3D11DeviceContext4* Context() const { return m_context.Get(); }
    LUID AdapterLuid() const { return m_adapterLuid; }

private:
    LUID m_adapterLuid{};
    Microsoft::WRL::ComPtr<ID3D11Device5> m_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext4> m_context;
};

class SwapChainProcessor {
public:
    SwapChainProcessor(IDDCX_SWAPCHAIN swapChain, std::shared_ptr<Direct3DDevice> d3d, HANDLE availableEvent);
    ~SwapChainProcessor();

    void Start();
    void Stop();

    HRESULT DuplicateLatestHandleForCaller(HANDLE callerProcess, HANDLE* outHandle, UINT64* outFrameNumber, UINT* outW, UINT* outH);

private:
    void RunLoop();
    HRESULT EnsurePool(const D3D11_TEXTURE2D_DESC& srcDesc);

    IDDCX_SWAPCHAIN m_swapChain;
    std::shared_ptr<Direct3DDevice> m_d3d;
    HANDLE m_availableEvent;
    HANDLE m_stopEvent = nullptr;
    HANDLE m_workerThread = nullptr;
    std::atomic<bool> m_running{ false };

    std::mutex m_poolMutex;
    std::array<SharedFrameSlot, kMaxBoundedTextures> m_pool{};
    UINT m_nextSlot = 0;
    UINT m_latestValidSlot = 0;
    UINT64 m_frameCounter = 0;
};

struct IndirectDeviceContext;

struct IndirectMonitorContext {
    IndirectDeviceContext* deviceCtx = nullptr;
    IDDCX_MONITOR monitor = nullptr;
    std::unique_ptr<SwapChainProcessor> swapChainProcessor;
    UINT width = kDefaultWidth;
    UINT height = kDefaultHeight;
    UINT refreshHz = kDefaultRefreshHz;
    BYTE edid[128]{};
};

struct IndirectDeviceContext {
    WDFDEVICE wdfDevice = nullptr;
    IDDCX_ADAPTER adapter = nullptr;
    WDFTIMER leaseTimer = nullptr;
    ULONGLONG lastLeaseTickMs = 0;
    ULONG ownerPid = 0;
    std::shared_ptr<Direct3DDevice> d3dDevice;
    std::mutex monitorMutex;
    std::vector<IDDCX_MONITOR> monitors;
};

} // namespace tabdisplay::driver

using DeskWingDeviceContext = tabdisplay::driver::IndirectDeviceContext;
using DeskWingMonitorContext = tabdisplay::driver::IndirectMonitorContext;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DeskWingDeviceContext, GetIndirectDeviceContext)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DeskWingMonitorContext, GetIndirectMonitorContext)
