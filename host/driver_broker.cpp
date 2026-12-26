#include "driver_broker.hpp"
#include <initguid.h>
#include <setupapi.h>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace tabdisplay::host {

struct ScopedHandle {
    HANDLE h = nullptr;
    ~ScopedHandle() {
        if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
};

std::wstring DriverBroker::FindBrokerDevicePath() {
    HDEVINFO devs = SetupDiGetClassDevsW(
        &tabdisplay::driver::GUID_DEVINTERFACE_DESKWING_BROKER,
        nullptr, nullptr, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    if (devs == INVALID_HANDLE_VALUE) return {};

    SP_DEVICE_INTERFACE_DATA ifData{};
    ifData.cbSize = sizeof(ifData);
    std::wstring result;
    if (SetupDiEnumDeviceInterfaces(devs, nullptr, &tabdisplay::driver::GUID_DEVINTERFACE_DESKWING_BROKER, 0, &ifData)) {
        DWORD needed = 0;
        SetupDiGetDeviceInterfaceDetailW(devs, &ifData, nullptr, 0, &needed, nullptr);
        if (needed > 0) {
            std::vector<BYTE> buf(needed);
            auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
            detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            if (SetupDiGetDeviceInterfaceDetailW(devs, &ifData, detail, needed, nullptr, nullptr)) {
                result = detail->DevicePath;
            }
        }
    }
    SetupDiDestroyDeviceInfoList(devs);
    return result;
}

DriverBroker::~DriverBroker() {
    Close();
}

bool DriverBroker::Open() {
    Close();
    std::wstring path = FindBrokerDevicePath();
    if (path.empty()) return false;

    m_devHandle = CreateFileW(
        path.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (m_devHandle == INVALID_HANDLE_VALUE) return false;
    DWORD bytes = 0;
    if (DeviceIoControl(m_devHandle, tabdisplay::driver::IOCTL_DESKWING_ADAPTER_READY,
                        nullptr, 0, nullptr, 0, &bytes, nullptr)) return true;
    Close();
    return false;
}

void DriverBroker::Close() {
    StopLeaseThread();
    if (m_devHandle != INVALID_HANDLE_VALUE) {
        if (m_monitorCreated) {
            DestroyMonitor();
        }
        CloseHandle(m_devHandle);
        m_devHandle = INVALID_HANDLE_VALUE;
    }
}

void DriverBroker::StartLeaseThread(std::function<void()> onLeaseLost) {
    StopLeaseThread();
    m_leaseRunning.store(true);
    m_leaseThread = std::thread([this, cb = std::move(onLeaseLost)]() {
        while (m_leaseRunning.load()) {
            for (int i = 0; i < 15 && m_leaseRunning.load(); ++i) {
                Sleep(100);
            }
            if (!m_leaseRunning.load()) break;
            if (!RenewLease()) {
                if (cb) cb();
                break;
            }
        }
    });
}

void DriverBroker::StopLeaseThread() {
    if (!m_leaseRunning.exchange(false)) return;
    if (m_leaseThread.joinable()) m_leaseThread.join();
}

bool DriverBroker::CreateMonitor(uint32_t serialHash, uint32_t width, uint32_t height, uint32_t refreshHz) {
    if (!IsOpen()) return false;
    tabdisplay::driver::CreateMonitorRequest req{
        tabdisplay::driver::kBrokerContractVersion, serialHash, width, height, refreshHz
    };
    DWORD bytes = 0;
    BOOL ok = DeviceIoControl(
        m_devHandle,
        tabdisplay::driver::IOCTL_DESKWING_CREATE_MONITOR,
        &req, sizeof(req),
        nullptr, 0, &bytes, nullptr);
    if (ok) m_monitorCreated = true;
    return ok != FALSE;
}

bool DriverBroker::RenewLease() {
    if (!IsOpen() || !m_monitorCreated) return false;
    DWORD bytes = 0;
    return DeviceIoControl(
        m_devHandle,
        tabdisplay::driver::IOCTL_DESKWING_RENEW_LEASE,
        nullptr, 0, nullptr, 0, &bytes, nullptr) != FALSE;
}

bool DriverBroker::DestroyMonitor() {
    if (!IsOpen()) return false;
    DWORD bytes = 0;
    BOOL ok = DeviceIoControl(
        m_devHandle,
        tabdisplay::driver::IOCTL_DESKWING_DESTROY_MONITOR,
        nullptr, 0, nullptr, 0, &bytes, nullptr);
    m_monitorCreated = false;
    return ok != FALSE;
}

bool DriverBroker::AcquireFrame(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    ComPtr<ID3D11Texture2D>& outBgraTex,
    uint64_t& inOutLastFrameNum) {
    if (!IsOpen() || !m_monitorCreated || !device || !context) return false;

    tabdisplay::driver::AcquireFrameResponse resp{};
    DWORD bytes = 0;
    if (!DeviceIoControl(
            m_devHandle,
            tabdisplay::driver::IOCTL_DESKWING_ACQUIRE_FRAME,
            nullptr, 0, &resp, sizeof(resp), &bytes, nullptr)) {
        return false;
    }

    ScopedHandle sharedH{ reinterpret_cast<HANDLE>(static_cast<uintptr_t>(resp.ntHandleValue)) };
    if (!sharedH.h || resp.frameNumber == 0 || resp.frameNumber == inOutLastFrameNum) {
        return false;
    }

    ComPtr<ID3D11Device1> dev1;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dev1)))) return false;

    ComPtr<ID3D11Texture2D> sharedTex;
    if (FAILED(dev1->OpenSharedResource1(sharedH.h, IID_PPV_ARGS(&sharedTex)))) return false;

    ComPtr<IDXGIKeyedMutex> mutex;
    if (FAILED(sharedTex.As(&mutex))) return false;
    HRESULT syncHr = mutex->AcquireSync(1, 5);
    if (syncHr != S_OK) {
        // Never release an unowned mutex; drop on timeout or recreate on abandonment
        if (syncHr == WAIT_ABANDONED) outBgraTex.Reset();
        return false;
    }

    D3D11_TEXTURE2D_DESC srcDesc{};
    sharedTex->GetDesc(&srcDesc);
    bool needCreate = !outBgraTex;
    if (outBgraTex) {
        D3D11_TEXTURE2D_DESC cur{};
        outBgraTex->GetDesc(&cur);
        if (cur.Width != srcDesc.Width || cur.Height != srcDesc.Height) needCreate = true;
    }
    if (needCreate) {
        D3D11_TEXTURE2D_DESC dstDesc = srcDesc;
        dstDesc.MiscFlags = 0;
        dstDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        dstDesc.Usage = D3D11_USAGE_DEFAULT;
        if (FAILED(device->CreateTexture2D(&dstDesc, nullptr, &outBgraTex))) {
            outBgraTex.Reset();
        }
    }
    if (outBgraTex) {
        context->CopyResource(outBgraTex.Get(), sharedTex.Get());
        inOutLastFrameNum = resp.frameNumber;
    }
    mutex->ReleaseSync(0);
    return outBgraTex != nullptr;
}

} // namespace tabdisplay::host
