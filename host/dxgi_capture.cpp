#include "dxgi_capture.hpp"
#include <iostream>

using Microsoft::WRL::ComPtr;

namespace tabdisplay::host {

DxgiCapture::~DxgiCapture() {
    Shutdown();
}

bool DxgiCapture::FindAdapterForMonitor(HMONITOR targetHmonitor, ComPtr<IDXGIAdapter1>& outAdapter) {
    if (!targetHmonitor) return false;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;

    for (UINT a = 0;; ++a) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> out;
            if (adapter->EnumOutputs(o, &out) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC desc{};
            if (SUCCEEDED(out->GetDesc(&desc)) && desc.AttachedToDesktop && desc.Monitor == targetHmonitor) {
                outAdapter = adapter;
                return true;
            }
        }
    }
    return false;
}

bool DxgiCapture::Init(ID3D11Device* device, ID3D11DeviceContext* context, int outputIndex) {
    Shutdown();
    m_device = device;
    m_context = context;

    ComPtr<IDXGIDevice> dxgiDev;
    if (FAILED(m_device.As(&dxgiDev))) return false;

    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgiDev->GetAdapter(&adapter))) return false;

    ComPtr<IDXGIOutput> chosenOutput;
    DXGI_OUTPUT_DESC chosenDesc{};

    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIOutput> out;
        if (adapter->EnumOutputs(i, &out) == DXGI_ERROR_NOT_FOUND) break;

        DXGI_OUTPUT_DESC desc{};
        if (FAILED(out->GetDesc(&desc)) || !desc.AttachedToDesktop) continue;

        if (outputIndex >= 0) {
            if (static_cast<int>(i) == outputIndex) {
                chosenOutput = out;
                chosenDesc = desc;
                break;
            }
        } else {
            MONITORINFOEXW mi{};
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(desc.Monitor, &mi) && (mi.dwFlags & MONITORINFOF_PRIMARY) == 0) {
                chosenOutput = out;
                chosenDesc = desc;
                break;
            }
        }
    }

    if (!chosenOutput) return false;

    ComPtr<IDXGIOutput1> out1;
    if (FAILED(chosenOutput.As(&out1))) return false;

    HRESULT hr = out1->DuplicateOutput(m_device.Get(), &m_dupl);
    if (FAILED(hr)) {
        std::cerr << "[DxgiCapture] DuplicateOutput failed hr=0x" << std::hex << hr << std::dec << "\n";
        return false;
    }

    m_outputName = chosenDesc.DeviceName;
    m_bounds.originX = chosenDesc.DesktopCoordinates.left;
    m_bounds.originY = chosenDesc.DesktopCoordinates.top;
    m_bounds.width = chosenDesc.DesktopCoordinates.right - chosenDesc.DesktopCoordinates.left;
    m_bounds.height = chosenDesc.DesktopCoordinates.bottom - chosenDesc.DesktopCoordinates.top;
    m_hasFirstFrame = false;
    return true;
}

bool DxgiCapture::InitByHmonitor(ID3D11Device* device, ID3D11DeviceContext* context,
                                 HMONITOR targetHmonitor, const tabdisplay::proto::MonitorBounds& expectedBounds) {
    Shutdown();
    if (!targetHmonitor || !device || !context) return false;
    m_device = device;
    m_context = context;

    ComPtr<IDXGIDevice> dxgiDev;
    if (FAILED(m_device.As(&dxgiDev))) return false;
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgiDev->GetAdapter(&adapter))) return false;

    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIOutput> out;
        if (adapter->EnumOutputs(i, &out) == DXGI_ERROR_NOT_FOUND) break;

        DXGI_OUTPUT_DESC desc{};
        if (FAILED(out->GetDesc(&desc)) || !desc.AttachedToDesktop) continue;
        if (desc.Monitor != targetHmonitor) continue;

        int32_t w = desc.DesktopCoordinates.right - desc.DesktopCoordinates.left;
        int32_t h = desc.DesktopCoordinates.bottom - desc.DesktopCoordinates.top;
        if (desc.DesktopCoordinates.left != expectedBounds.originX ||
            desc.DesktopCoordinates.top != expectedBounds.originY ||
            w != expectedBounds.width || h != expectedBounds.height) {
            std::cerr << "[DxgiCapture] Monitor bounds mismatch; cancelling capture\n";
            return false;
        }

        ComPtr<IDXGIOutput1> out1;
        if (FAILED(out.As(&out1))) return false;
        HRESULT hr = out1->DuplicateOutput(m_device.Get(), &m_dupl);
        if (FAILED(hr)) {
            std::cerr << "[DxgiCapture] DuplicateOutput failed hr=0x" << std::hex << hr << std::dec << "\n";
            return false;
        }

        m_outputName = desc.DeviceName;
        m_bounds = expectedBounds;
        m_hasFirstFrame = false;
        return true;
    }
    return false;
}

void DxgiCapture::Shutdown() {
    m_dupl.Reset();
    m_context.Reset();
    m_device.Reset();
    m_hasFirstFrame = false;
}

DxgiAcquireStatus DxgiCapture::AcquireFrameEx(ComPtr<ID3D11Texture2D>& outBgraTex, uint32_t timeoutMs) {
    if (!m_dupl) return DxgiAcquireStatus::Error;

    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> res;
    HRESULT hr = m_dupl->AcquireNextFrame(timeoutMs, &info, &res);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        return DxgiAcquireStatus::Timeout;
    }
    if (hr == DXGI_ERROR_ACCESS_LOST) {
        return DxgiAcquireStatus::AccessLost;
    }
    if (FAILED(hr)) {
        return DxgiAcquireStatus::Error;
    }

    ComPtr<ID3D11Texture2D> frameTex;
    bool gotFrame = false;
    if (SUCCEEDED(res.As(&frameTex))) {
        D3D11_TEXTURE2D_DESC srcDesc{};
        frameTex->GetDesc(&srcDesc);

        bool needCreate = !outBgraTex;
        if (outBgraTex) {
            D3D11_TEXTURE2D_DESC cur{};
            outBgraTex->GetDesc(&cur);
            if (cur.Width != srcDesc.Width || cur.Height != srcDesc.Height) {
                needCreate = true;
            }
        }
        if (needCreate) {
            D3D11_TEXTURE2D_DESC dstDesc{};
            dstDesc.Width = srcDesc.Width;
            dstDesc.Height = srcDesc.Height;
            dstDesc.MipLevels = 1;
            dstDesc.ArraySize = 1;
            dstDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            dstDesc.SampleDesc.Count = 1;
            dstDesc.Usage = D3D11_USAGE_DEFAULT;
            dstDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            m_device->CreateTexture2D(&dstDesc, nullptr, &outBgraTex);
        }

        if (outBgraTex) {
            m_context->CopyResource(outBgraTex.Get(), frameTex.Get());
            gotFrame = true;
            m_hasFirstFrame = true;
        }
    }

    m_dupl->ReleaseFrame();
    return gotFrame ? DxgiAcquireStatus::NewFrame : DxgiAcquireStatus::Timeout;
}

bool DxgiCapture::AcquireFrame(ComPtr<ID3D11Texture2D>& outBgraTex, bool& outAccessLost) {
    outAccessLost = false;
    auto st = AcquireFrameEx(outBgraTex, 4);
    if (st == DxgiAcquireStatus::AccessLost) {
        outAccessLost = true;
        return false;
    }
    return st == DxgiAcquireStatus::NewFrame;
}

} // namespace tabdisplay::host
