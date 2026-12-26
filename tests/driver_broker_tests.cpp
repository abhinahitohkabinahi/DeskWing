#include "driver_broker.hpp"
#include "amyuni_display.hpp"
#include "dxgi_capture.hpp"
#include "display_topology.hpp"
#include <cstdlib>
#include <iostream>

using namespace tabdisplay::host;
using namespace tabdisplay::driver;

static int TestAmyuni() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    auto before = EnumerateMonitorTargets().size();
    AmyuniDisplay display;
    if (!display.Start()) return 10;
    auto b = display.bounds;
    std::cout << "Extended display " << b.width << "x" << b.height << " at "
              << b.originX << "," << b.originY << '\n';
    if (EnumerateMonitorTargets().size() != before + 1) return 11;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    DxgiCapture::FindAdapterForMonitor(display.monitor, adapter);
    Microsoft::WRL::ComPtr<ID3D11Device> dev;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
    if (FAILED(D3D11CreateDevice(adapter.Get(), adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
        nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) return 12;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> frame;
    DxgiCapture dxgi;
    WindowOrMonitorCapture gdi;
    bool useDxgi = dxgi.InitByHmonitor(dev.Get(), ctx.Get(), display.monitor, b);
    if (!useDxgi && !gdi.InitMonitor(dev.Get(), ctx.Get(), b)) return 13;
    bool got = false;
    uint32_t w = 0, h = 0;
    for (int i = 0; !got && i < 60 && display.Current(); ++i) {
        got = useDxgi ? dxgi.AcquireFrameEx(frame, 50) == DxgiAcquireStatus::NewFrame
                      : gdi.AcquireFrame(frame, w, h);
    }
    if (!got || !frame || !display.Current()) return 14;
    D3D11_TEXTURE2D_DESC desc{};
    frame->GetDesc(&desc);
    if (desc.Width != b.width || desc.Height != b.height) return 15;
    std::cout << (useDxgi ? "DXGI" : "GDI") << " frame captured\n";
    dxgi.Shutdown();
    gdi.Shutdown();
    if (!display.Stop()) return 16;
    for (int i = 0; i < 80 && EnumerateMonitorTargets().size() != before; ++i) Sleep(100);
    if (EnumerateMonitorTargets().size() != before) return 17;
    std::cout << "LIVE_EXTEND_PASSED\n";
    return 0;
}

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::cerr << "BROKER CHECK FAILED: " #cond " at " << __FILE__ << ":" << __LINE__ << "\n"; \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

// Opt in on a test machine only. A real display must appear and disappear.
static int TestLiveExtend() {
    if (CheckDeskWingIddHealth().amyuni) return TestAmyuni();
    DriverBroker broker;
    if (!broker.Open()) {
        std::cerr << "Live Extend blocked: no ready DeskWingIdd adapter.\n";
        return 2;
    }
    if (FindDeskWingMonitorBounds() || !broker.CreateMonitor(0xD35C0001u, 2560, 1600, 60))
        return 3;
    std::atomic<bool> lost{false};
    broker.StartLeaseThread([&] { lost = true; });
    auto bounds = WaitForDeskWingMonitorBounds(8000);
    broker.StopLeaseThread();
    if (!broker.DestroyMonitor()) return 4;
    for (int i = 0; i < 80 && FindDeskWingMonitorBounds(); ++i) Sleep(100);
    if (!bounds || lost || FindDeskWingMonitorBounds()) return 5;
    std::cout << "LIVE_EXTEND_PASSED\n";
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--live") return TestLiveExtend();
    // Verify shared contract version and struct layout
    CHECK(kBrokerContractVersion == 1);
    CHECK(sizeof(CreateMonitorRequest) == 20);
    CHECK(sizeof(AcquireFrameResponse) == 24);

    // On a host without DeskWingIdd installed, DriverBroker::Open must fail cleanly
    // and CheckDeskWingIddHealth must report active=false without mistaking any physical HDMI/DP monitor.
    DriverBroker broker;
    if (DriverBroker::FindBrokerDevicePath().empty()) {
        CHECK(!broker.Open());
        CHECK(!broker.IsOpen());
        CHECK(!broker.CreateMonitor(0x1234, 2560, 1600, 60));
        CHECK(!broker.RenewLease());
        CHECK(!broker.DestroyMonitor());

        auto health = CheckDeskWingIddHealth();
        CHECK(health.active == health.amyuni);
        CHECK(!FindDeskWingMonitorBounds().has_value());
        CHECK(!WaitForDeskWingMonitorBounds(60).has_value());
    }

    // Cross-process DuplicateHandle verification (simulating UMDF -> Host transfer)
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CHECK(ev != nullptr);
    HANDLE targetProc = OpenProcess(PROCESS_DUP_HANDLE, FALSE, GetCurrentProcessId());
    CHECK(targetProc != nullptr);
    HANDLE dup = nullptr;
    CHECK(DuplicateHandle(GetCurrentProcess(), ev, targetProc, &dup, 0, FALSE, DUPLICATE_SAME_ACCESS));
    CHECK(dup != nullptr && dup != ev);
    SetEvent(ev);
    CHECK(WaitForSingleObject(dup, 0) == WAIT_OBJECT_0);
    CloseHandle(dup);
    CloseHandle(targetProc);
    CloseHandle(ev);

    // Verify independent lease thread stops cleanly even without driver
    broker.StartLeaseThread([]() {});
    broker.StopLeaseThread();

    std::cout << "ALL_DRIVER_BROKER_TESTS_PASSED\n";
    return 0;
}
