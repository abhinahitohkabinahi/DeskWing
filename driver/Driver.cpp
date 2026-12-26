#include "Driver.h"
#include <avrt.h>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace tabdisplay::driver {

// WDF zeroes context memory before the asynchronous completion can run.
struct AdapterContext { LONG ready; };
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AdapterContext, GetAdapterContext)

static bool AdapterReady(IDDCX_ADAPTER adapter) {
    return adapter && InterlockedCompareExchange(&GetAdapterContext(adapter)->ready, 0, 0) == 1;
}

static void BuildStableEdid(BYTE outEdid[128], UINT32 serialNumber) {
    std::memset(outEdid, 0, 128);
    const BYTE header[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    std::memcpy(outEdid, header, 8);
    outEdid[8] = 0x11; // "DW"
    outEdid[9] = 0x77;
    outEdid[10] = 0x01;
    outEdid[11] = 0x00;
    std::memcpy(&outEdid[12], &serialNumber, sizeof(serialNumber));
    outEdid[16] = 50;
    outEdid[17] = 36;
    outEdid[18] = 1;
    outEdid[19] = 4;
    outEdid[20] = 0xA5;
    outEdid[21] = 24;
    outEdid[22] = 15;
    outEdid[23] = 0x78;
    outEdid[24] = 0x02;

    UINT16 pclk = 26850;
    outEdid[54] = static_cast<BYTE>(pclk & 0xFF);
    outEdid[55] = static_cast<BYTE>((pclk >> 8) & 0xFF);
    outEdid[56] = 0x00;
    outEdid[57] = 0xA0;
    outEdid[58] = 0xA0;
    outEdid[59] = 0x40;
    outEdid[60] = 0x34;
    outEdid[61] = 0x60;

    BYTE sum = 0;
    for (int i = 0; i < 127; ++i) sum = static_cast<BYTE>(sum + outEdid[i]);
    outEdid[127] = static_cast<BYTE>(256 - sum);
}

static DISPLAYCONFIG_VIDEO_SIGNAL_INFO MakeSignalInfo(UINT w, UINT h, UINT hz, bool target = false) {
    DISPLAYCONFIG_VIDEO_SIGNAL_INFO info{};
    UINT totalW = w + 160;
    UINT totalH = h + 52;
    info.pixelRate = static_cast<UINT64>(totalW) * static_cast<UINT64>(totalH) * static_cast<UINT64>(hz);
    info.hSyncFreq.Numerator = totalH * hz;
    info.hSyncFreq.Denominator = 1;
    info.vSyncFreq.Numerator = hz;
    info.vSyncFreq.Denominator = 1;
    info.activeSize.cx = w;
    info.activeSize.cy = h;
    info.totalSize.cx = totalW;
    info.totalSize.cy = totalH;
    info.AdditionalSignalInfo.videoStandard = 255;
    info.AdditionalSignalInfo.vSyncFreqDivider = target ? 1 : 0;
    info.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
    return info;
}

HRESULT Direct3DDevice::Init(LUID adapterLuid) {
    m_adapterLuid = adapterLuid;
    ComPtr<IDXGIFactory5> factory;
    HRESULT hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
    if (FAILED(hr)) return hr;

    ComPtr<IDXGIAdapter1> adapter;
    if (adapterLuid.HighPart != 0 || adapterLuid.LowPart != 0) {
        hr = factory->EnumAdapterByLuid(adapterLuid, IID_PPV_ARGS(&adapter));
        if (FAILED(hr)) return hr;
    }

    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    hr = D3D11CreateDevice(
        adapter.Get(),
        adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        levels,
        ARRAYSIZE(levels),
        D3D11_SDK_VERSION,
        &dev,
        nullptr,
        &ctx);
    if (FAILED(hr)) return hr;

    hr = dev.As(&m_device);
    if (FAILED(hr)) return hr;
    return ctx.As(&m_context);
}

void Direct3DDevice::Shutdown() {
    m_context.Reset();
    m_device.Reset();
}

SwapChainProcessor::SwapChainProcessor(
    IDDCX_SWAPCHAIN swapChain,
    std::shared_ptr<Direct3DDevice> d3d,
    HANDLE availableEvent)
    : m_swapChain(swapChain), m_d3d(std::move(d3d)), m_availableEvent(availableEvent) {
    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

SwapChainProcessor::~SwapChainProcessor() {
    Stop();
    for (auto& slot : m_pool) {
        if (slot.sharedNtHandle) {
            CloseHandle(slot.sharedNtHandle);
            slot.sharedNtHandle = nullptr;
        }
        slot.keyedMutex.Reset();
        slot.texture.Reset();
    }
    if (m_stopEvent) {
        CloseHandle(m_stopEvent);
        m_stopEvent = nullptr;
    }
}

void SwapChainProcessor::Start() {
    if (m_running.exchange(true)) return;
    m_workerThread = CreateThread(nullptr, 0, [](LPVOID param) -> DWORD {
        static_cast<SwapChainProcessor*>(param)->RunLoop();
        return 0;
    }, this, 0, nullptr);
}

void SwapChainProcessor::Stop() {
    if (!m_running.exchange(false)) return;
    if (m_stopEvent) SetEvent(m_stopEvent);
    if (m_workerThread) {
        WaitForSingleObject(m_workerThread, 3000);
        CloseHandle(m_workerThread);
        m_workerThread = nullptr;
    }
}

HRESULT SwapChainProcessor::EnsurePool(const D3D11_TEXTURE2D_DESC& srcDesc) {
    std::lock_guard<std::mutex> lock(m_poolMutex);
    if (m_pool[0].texture) {
        D3D11_TEXTURE2D_DESC cur{};
        m_pool[0].texture->GetDesc(&cur);
        if (cur.Width == srcDesc.Width && cur.Height == srcDesc.Height && cur.Format == srcDesc.Format) {
            return S_OK;
        }
    }

    for (auto& slot : m_pool) {
        if (slot.sharedNtHandle) {
            CloseHandle(slot.sharedNtHandle);
            slot.sharedNtHandle = nullptr;
        }
        slot.keyedMutex.Reset();
        slot.texture.Reset();

        D3D11_TEXTURE2D_DESC desc = srcDesc;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.CPUAccessFlags = 0;
        desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;

        HRESULT hr = m_d3d->Device()->CreateTexture2D(&desc, nullptr, &slot.texture);
        if (FAILED(hr)) return hr;

        hr = slot.texture.As(&slot.keyedMutex);
        if (FAILED(hr)) return hr;

        ComPtr<IDXGIResource1> res1;
        hr = slot.texture.As(&res1);
        if (FAILED(hr)) return hr;

        hr = res1->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ, nullptr, &slot.sharedNtHandle);
        if (FAILED(hr)) return hr;
        slot.width = desc.Width;
        slot.height = desc.Height;
    }
    return S_OK;
}

void SwapChainProcessor::RunLoop() {
    DWORD taskIndex = 0;
    HANDLE avrt = AvSetMmThreadCharacteristicsW(L"Distribution", &taskIndex);
    HANDLE waitHandles[2] = { m_stopEvent, m_availableEvent };

    ComPtr<IDXGIDevice> dxgiDev;
    if (m_d3d && m_d3d->Device() && SUCCEEDED(m_d3d->Device()->QueryInterface(IID_PPV_ARGS(&dxgiDev)))) {
        IDARG_IN_SWAPCHAINSETDEVICE setDev{ dxgiDev.Get() };
        IddCxSwapChainSetDevice(m_swapChain, &setDev);
    }

    for (;;) {
        DWORD wait = WaitForMultipleObjects(2, waitHandles, FALSE, 100);
        if (wait == WAIT_OBJECT_0 || !m_running.load()) break;
        if (wait != WAIT_OBJECT_0 + 1) continue;

        IDARG_OUT_RELEASEANDACQUIREBUFFER buffer{};
        HRESULT hr = IddCxSwapChainReleaseAndAcquireBuffer(m_swapChain, &buffer);
        if (hr == E_PENDING) continue;
        if (FAILED(hr)) break;

        if (buffer.MetaData.PresentDisplayQPCTime != 0 && buffer.MetaData.pSurface) {
            ComPtr<ID3D11Texture2D> srcTex;
            if (SUCCEEDED(buffer.MetaData.pSurface->QueryInterface(IID_PPV_ARGS(&srcTex)))) {
                D3D11_TEXTURE2D_DESC srcDesc{};
                srcTex->GetDesc(&srcDesc);
                if (SUCCEEDED(EnsurePool(srcDesc))) {
                    std::lock_guard<std::mutex> lock(m_poolMutex);
                    auto& slot = m_pool[m_nextSlot];
                    HRESULT syncHr = slot.keyedMutex->AcquireSync(0, 5);
                    if (syncHr == S_OK) {
                        m_d3d->Context()->CopyResource(slot.texture.Get(), srcTex.Get());
                        m_d3d->Context()->Flush();
                        slot.frameNumber = ++m_frameCounter;
                        slot.keyedMutex->ReleaseSync(1);
                        m_latestValidSlot = m_nextSlot;
                        m_nextSlot = (m_nextSlot + 1) % kMaxBoundedTextures;
                    } else if (syncHr == WAIT_ABANDONED || syncHr == DXGI_ERROR_DEVICE_REMOVED || syncHr == DXGI_ERROR_DEVICE_RESET) {
                        if (slot.sharedNtHandle) { CloseHandle(slot.sharedNtHandle); slot.sharedNtHandle = nullptr; }
                        slot.keyedMutex.Reset();
                        slot.texture.Reset();
                    }
                }
            }
        }
        IddCxSwapChainFinishedProcessingFrame(m_swapChain);
    }

    if (avrt) AvRevertMmThreadCharacteristics(avrt);
}

HRESULT SwapChainProcessor::DuplicateLatestHandleForCaller(
    HANDLE callerProcess, HANDLE* outHandle, UINT64* outFrameNumber, UINT* outW, UINT* outH) {
    if (!outHandle || !outFrameNumber || !outW || !outH) return E_INVALIDARG;
    std::lock_guard<std::mutex> lock(m_poolMutex);
    auto& slot = m_pool[m_latestValidSlot];
    if (!slot.sharedNtHandle || slot.frameNumber == 0) return E_NOT_VALID_STATE;
    if (!DuplicateHandle(GetCurrentProcess(), slot.sharedNtHandle, callerProcess, outHandle, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    *outFrameNumber = slot.frameNumber;
    *outW = slot.width;
    *outH = slot.height;
    return S_OK;
}

} // namespace tabdisplay::driver

using namespace tabdisplay::driver;

static void DepartureAllMonitors(IndirectDeviceContext* devCtx) {
    std::lock_guard<std::mutex> lock(devCtx->monitorMutex);
    for (IDDCX_MONITOR mon : devCtx->monitors) {
        if (!mon) continue;
        auto* monCtx = GetIndirectMonitorContext(mon);
        if (monCtx && monCtx->swapChainProcessor) {
            monCtx->swapChainProcessor->Stop();
            monCtx->swapChainProcessor.reset();
        }
        IddCxMonitorDeparture(mon);
    }
    devCtx->monitors.clear();
    devCtx->ownerPid = 0;
}

static void EvtLeaseWatchdogTimer(WDFTIMER timer) {
    WDFDEVICE device = static_cast<WDFDEVICE>(WdfTimerGetParentObject(timer));
    auto* devCtx = GetIndirectDeviceContext(device);
    if (!devCtx) return;

    ULONGLONG now = GetTickCount64();
    if (devCtx->lastLeaseTickMs > 0 && (now - devCtx->lastLeaseTickMs) > 5000) {
        DepartureAllMonitors(devCtx);
        devCtx->lastLeaseTickMs = 0;
    }
}

static void EvtIoDeviceControl(
    WDFQUEUE queue, WDFREQUEST request, size_t outputBufferLength, size_t inputBufferLength, ULONG ioControlCode) {
    UNREFERENCED_PARAMETER(outputBufferLength);
    UNREFERENCED_PARAMETER(inputBufferLength);

    WDFDEVICE device = WdfIoQueueGetDevice(queue);
    auto* devCtx = GetIndirectDeviceContext(device);
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    size_t bytesReturned = 0;
    ULONG requestorPid = WdfRequestGetRequestorProcessId(request);

    if (ioControlCode == IOCTL_DESKWING_ADAPTER_READY) {
        status = AdapterReady(devCtx->adapter) ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
    } else if (ioControlCode == IOCTL_DESKWING_CREATE_MONITOR) {
        if (!AdapterReady(devCtx->adapter)) {
            WdfRequestComplete(request, STATUS_DEVICE_NOT_READY);
            return;
        }
        CreateMonitorRequest* req = nullptr;
        if (requestorPid != 0 &&
            NT_SUCCESS(WdfRequestRetrieveInputBuffer(request, sizeof(CreateMonitorRequest), reinterpret_cast<PVOID*>(&req), nullptr)) &&
            req->contractVersion == kBrokerContractVersion) {
            std::lock_guard<std::mutex> lock(devCtx->monitorMutex);
            if (!devCtx->monitors.empty() && devCtx->ownerPid != 0 && devCtx->ownerPid != requestorPid) {
                status = STATUS_ACCESS_DENIED;
            } else {
                BYTE edid[128]{};
                BuildStableEdid(edid, req->deviceSerialHash);

                IDDCX_MONITOR_INFO monInfo{};
                monInfo.Size = sizeof(monInfo);
                monInfo.MonitorType = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL;
                monInfo.ConnectorIndex = 0;
                monInfo.MonitorDescription.Size = sizeof(monInfo.MonitorDescription);
                monInfo.MonitorDescription.Type = IDDCX_MONITOR_DESCRIPTION_TYPE_EDID;
                monInfo.MonitorDescription.DataSize = sizeof(edid);
                monInfo.MonitorDescription.pData = edid;

                WDF_OBJECT_ATTRIBUTES attrs;
                WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, DeskWingMonitorContext);

                IDARG_IN_MONITORCREATE mc{};
                mc.ObjectAttributes = &attrs;
                mc.pMonitorInfo = &monInfo;

                IDARG_OUT_MONITORCREATE mcOut{};
                status = IddCxMonitorCreate(devCtx->adapter, &mc, &mcOut);
                if (NT_SUCCESS(status)) {
                    auto* monCtx = GetIndirectMonitorContext(mcOut.MonitorObject);
                    new (monCtx) IndirectMonitorContext();
                    monCtx->deviceCtx = devCtx;
                    monCtx->monitor = mcOut.MonitorObject;
                    monCtx->width = req->width ? req->width : kDefaultWidth;
                    monCtx->height = req->height ? req->height : kDefaultHeight;
                    monCtx->refreshHz = req->refreshHz ? req->refreshHz : kDefaultRefreshHz;
                    std::memcpy(monCtx->edid, edid, sizeof(edid));

                    IDARG_OUT_MONITORARRIVAL arrOut{};
                    status = IddCxMonitorArrival(mcOut.MonitorObject, &arrOut);
                    if (NT_SUCCESS(status)) {
                        devCtx->ownerPid = requestorPid;
                        devCtx->lastLeaseTickMs = GetTickCount64();
                        devCtx->monitors.push_back(mcOut.MonitorObject);
                    } else {
                        IddCxMonitorDeparture(mcOut.MonitorObject);
                    }
                }
            }
        }
    } else if (ioControlCode == IOCTL_DESKWING_DESTROY_MONITOR) {
        if (devCtx->ownerPid != 0 && requestorPid != devCtx->ownerPid) {
            status = STATUS_ACCESS_DENIED;
        } else {
            DepartureAllMonitors(devCtx);
            devCtx->lastLeaseTickMs = 0;
            status = STATUS_SUCCESS;
        }
    } else if (ioControlCode == IOCTL_DESKWING_RENEW_LEASE) {
        if (devCtx->ownerPid == 0 || requestorPid != devCtx->ownerPid) {
            status = STATUS_ACCESS_DENIED;
        } else {
            devCtx->lastLeaseTickMs = GetTickCount64();
            status = STATUS_SUCCESS;
        }
    } else if (ioControlCode == IOCTL_DESKWING_ACQUIRE_FRAME) {
        AcquireFrameResponse* resp = nullptr;
        if (requestorPid == 0 || devCtx->ownerPid == 0 || requestorPid != devCtx->ownerPid) {
            status = STATUS_ACCESS_DENIED;
        } else if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(request, sizeof(AcquireFrameResponse), reinterpret_cast<PVOID*>(&resp), nullptr))) {
            HANDLE targetProc = OpenProcess(PROCESS_DUP_HANDLE, FALSE, requestorPid);
            if (!targetProc) {
                status = STATUS_ACCESS_DENIED;
            } else {
                std::lock_guard<std::mutex> lock(devCtx->monitorMutex);
                if (!devCtx->monitors.empty()) {
                    auto* monCtx = GetIndirectMonitorContext(devCtx->monitors[0]);
                    HANDLE outH = nullptr;
                    UINT64 fnum = 0;
                    UINT w = 0, h = 0;
                    if (monCtx && monCtx->swapChainProcessor &&
                        SUCCEEDED(monCtx->swapChainProcessor->DuplicateLatestHandleForCaller(
                            targetProc, &outH, &fnum, &w, &h))) {
                        resp->frameNumber = fnum;
                        resp->ntHandleValue = reinterpret_cast<UINT64>(outH);
                        resp->width = w;
                        resp->height = h;
                        bytesReturned = sizeof(AcquireFrameResponse);
                        status = STATUS_SUCCESS;
                    } else {
                        status = STATUS_DEVICE_NOT_READY;
                    }
                } else {
                    status = STATUS_DEVICE_NOT_READY;
                }
                CloseHandle(targetProc);
            }
        }
    }

    WdfRequestCompleteWithInformation(request, status, bytesReturned);
}

static NTSTATUS EvtAdapterInitFinished(IDDCX_ADAPTER adapterObject, const IDARG_IN_ADAPTER_INIT_FINISHED* pInArgs) {
    auto* ctx = GetAdapterContext(adapterObject);
    if (!NT_SUCCESS(pInArgs->AdapterInitStatus)) {
        return pInArgs->AdapterInitStatus;
    }
    InterlockedExchange(&ctx->ready, 1);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtCommitModes(IDDCX_ADAPTER, const IDARG_IN_COMMITMODES*) {
    // The swap-chain callbacks handle the entire virtual display pipeline.
    return STATUS_SUCCESS;
}

static NTSTATUS EvtParseDescription(const IDARG_IN_PARSEMONITORDESCRIPTION* in,
                                    IDARG_OUT_PARSEMONITORDESCRIPTION* out) {
    // The virtual display always supplies our own fixed EDID.
    out->MonitorModeBufferOutputCount = 2;
    out->PreferredMonitorModeIdx = 0;
    if (in->MonitorModeBufferInputCount == 0) return STATUS_SUCCESS;
    if (in->MonitorModeBufferInputCount < 2 || !in->pMonitorModes) return STATUS_BUFFER_TOO_SMALL;
    in->pMonitorModes[0] = { sizeof(IDDCX_MONITOR_MODE), IDDCX_MONITOR_MODE_ORIGIN_MONITORDESCRIPTOR, MakeSignalInfo(2560, 1600, 60) };
    in->pMonitorModes[1] = { sizeof(IDDCX_MONITOR_MODE), IDDCX_MONITOR_MODE_ORIGIN_DRIVER, MakeSignalInfo(1920, 1200, 60) };
    return STATUS_SUCCESS;
}

static NTSTATUS EvtMonitorGetDefaultModes(
    IDDCX_MONITOR monitorObject,
    const IDARG_IN_GETDEFAULTDESCRIPTIONMODES* pInArgs,
    IDARG_OUT_GETDEFAULTDESCRIPTIONMODES* pOutArgs) {
    UNREFERENCED_PARAMETER(monitorObject);
    static const IDDCX_MONITOR_MODE kModes[] = {
        { sizeof(IDDCX_MONITOR_MODE), IDDCX_MONITOR_MODE_ORIGIN_DRIVER, MakeSignalInfo(2560, 1600, 60) },
        { sizeof(IDDCX_MONITOR_MODE), IDDCX_MONITOR_MODE_ORIGIN_DRIVER, MakeSignalInfo(1920, 1200, 60) }
    };
    pOutArgs->DefaultMonitorModeBufferOutputCount = ARRAYSIZE(kModes);
    pOutArgs->PreferredMonitorModeIdx = 0;
    if (pInArgs->DefaultMonitorModeBufferInputCount >= ARRAYSIZE(kModes) && pInArgs->pDefaultMonitorModes) {
        std::memcpy(pInArgs->pDefaultMonitorModes, kModes, sizeof(kModes));
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtMonitorQueryTargetModes(
    IDDCX_MONITOR monitorObject,
    const IDARG_IN_QUERYTARGETMODES* pInArgs,
    IDARG_OUT_QUERYTARGETMODES* pOutArgs) {
    UNREFERENCED_PARAMETER(monitorObject);
    static const IDDCX_TARGET_MODE kTargetModes[] = {
        { sizeof(IDDCX_TARGET_MODE), { MakeSignalInfo(2560, 1600, 60, true) }, 0 },
        { sizeof(IDDCX_TARGET_MODE), { MakeSignalInfo(1920, 1200, 60, true) }, 0 }
    };
    pOutArgs->TargetModeBufferOutputCount = ARRAYSIZE(kTargetModes);
    if (pInArgs->TargetModeBufferInputCount >= ARRAYSIZE(kTargetModes) && pInArgs->pTargetModes) {
        std::memcpy(pInArgs->pTargetModes, kTargetModes, sizeof(kTargetModes));
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtMonitorAssignSwapChain(IDDCX_MONITOR monitorObject, const IDARG_IN_SETSWAPCHAIN* pInArgs) {
    auto* monCtx = GetIndirectMonitorContext(monitorObject);
    if (!monCtx || !monCtx->deviceCtx) return STATUS_INVALID_PARAMETER;
    auto* devCtx = monCtx->deviceCtx;
    std::lock_guard<std::mutex> lock(devCtx->monitorMutex);
    monCtx->swapChainProcessor = std::make_unique<SwapChainProcessor>(
        pInArgs->hSwapChain, devCtx->d3dDevice, pInArgs->hNextSurfaceAvailable);
    monCtx->swapChainProcessor->Start();
    return STATUS_SUCCESS;
}

static NTSTATUS EvtMonitorUnassignSwapChain(IDDCX_MONITOR monitorObject) {
    auto* monCtx = GetIndirectMonitorContext(monitorObject);
    if (!monCtx || !monCtx->deviceCtx) return STATUS_SUCCESS;
    auto* devCtx = monCtx->deviceCtx;
    std::lock_guard<std::mutex> lock(devCtx->monitorMutex);
    if (monCtx->swapChainProcessor) {
        monCtx->swapChainProcessor->Stop();
        monCtx->swapChainProcessor.reset();
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Entry(WDFDEVICE device, WDF_POWER_DEVICE_STATE previousState) {
    UNREFERENCED_PARAMETER(previousState);
    auto* devCtx = GetIndirectDeviceContext(device);

    if (devCtx->adapter) return STATUS_SUCCESS;
    IDDCX_ENDPOINT_VERSION version{};
    version.Size = sizeof(version);
    version.MajorVer = 1;
    IDDCX_ADAPTER_CAPS caps{};
    caps.Size = sizeof(caps);
    caps.MaxMonitorsSupported = 1;
    auto& diag = caps.EndPointDiagnostics;
    diag.Size = sizeof(diag);
    diag.TransmissionType = IDDCX_TRANSMISSION_TYPE_OTHER;
    diag.GammaSupport = IDDCX_FEATURE_IMPLEMENTATION_NONE;
    diag.pEndPointFriendlyName = L"DeskWing Display";
    diag.pEndPointModelName = L"DeskWingIdd";
    diag.pEndPointManufacturerName = L"DeskWing";
    diag.pHardwareVersion = &version;
    diag.pFirmwareVersion = &version;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, AdapterContext);
    IDARG_IN_ADAPTER_INIT adapterInit{};
    adapterInit.WdfDevice = device;
    adapterInit.pCaps = &caps;
    adapterInit.ObjectAttributes = &attrs;

    IDARG_OUT_ADAPTER_INIT adapterOut{};
    NTSTATUS status = IddCxAdapterInitAsync(&adapterInit, &adapterOut);
    if (NT_SUCCESS(status)) {
        devCtx->adapter = adapterOut.AdapterObject;
    }
    return status;
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER driver, PWDFDEVICE_INIT deviceInit) {
    UNREFERENCED_PARAMETER(driver);

    WDF_PNPPOWER_EVENT_CALLBACKS pnpCallbacks;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCallbacks);
    pnpCallbacks.EvtDeviceD0Entry = EvtDeviceD0Entry;
    WdfDeviceInitSetPnpPowerEventCallbacks(deviceInit, &pnpCallbacks);

    IDD_CX_CLIENT_CONFIG iddConfig{};
    IDD_CX_CLIENT_CONFIG_INIT(&iddConfig);
    iddConfig.EvtIddCxAdapterInitFinished = EvtAdapterInitFinished;
    iddConfig.EvtIddCxParseMonitorDescription = EvtParseDescription;
    iddConfig.EvtIddCxAdapterCommitModes = EvtCommitModes;
    iddConfig.EvtIddCxMonitorGetDefaultDescriptionModes = EvtMonitorGetDefaultModes;
    iddConfig.EvtIddCxMonitorQueryTargetModes = EvtMonitorQueryTargetModes;
    iddConfig.EvtIddCxMonitorAssignSwapChain = EvtMonitorAssignSwapChain;
    iddConfig.EvtIddCxMonitorUnassignSwapChain = EvtMonitorUnassignSwapChain;

    NTSTATUS status = IddCxDeviceInitConfig(deviceInit, &iddConfig);
    if (!NT_SUCCESS(status)) return status;

    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, DeskWingDeviceContext);

    WDFDEVICE device = nullptr;
    status = WdfDeviceCreate(&deviceInit, &attrs, &device);
    if (!NT_SUCCESS(status)) return status;

    auto* devCtx = GetIndirectDeviceContext(device);
    new (devCtx) IndirectDeviceContext();
    devCtx->wdfDevice = device;
    devCtx->d3dDevice = std::make_shared<Direct3DDevice>();
    LUID defaultLuid{};
    devCtx->d3dDevice->Init(defaultLuid);

    status = WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_DESKWING_BROKER, nullptr);
    if (!NT_SUCCESS(status)) return status;

    WDF_IO_QUEUE_CONFIG queueConfig;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.EvtIoDeviceControl = EvtIoDeviceControl;
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, nullptr);
    if (!NT_SUCCESS(status)) return status;

    WDF_TIMER_CONFIG timerCfg;
    WDF_TIMER_CONFIG_INIT_PERIODIC(&timerCfg, EvtLeaseWatchdogTimer, 1000);
    WDF_OBJECT_ATTRIBUTES timerAttrs;
    WDF_OBJECT_ATTRIBUTES_INIT(&timerAttrs);
    timerAttrs.ParentObject = device;
    status = WdfTimerCreate(&timerCfg, &timerAttrs, &devCtx->leaseTimer);
    if (!NT_SUCCESS(status)) return status;
    WdfTimerStart(devCtx->leaseTimer, WDF_REL_TIMEOUT_IN_MS(1000));

    return IddCxDeviceInitialize(device);
}

extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT driverObject, PUNICODE_STRING registryPath) {
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, EvtDeviceAdd);
    return WdfDriverCreate(driverObject, registryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
