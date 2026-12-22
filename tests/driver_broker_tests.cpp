#include "driver_broker.hpp"
#include "display_topology.hpp"
#include <cstdlib>
#include <iostream>

using namespace tabdisplay::host;
using namespace tabdisplay::driver;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::cerr << "BROKER CHECK FAILED: " #cond " at " << __FILE__ << ":" << __LINE__ << "\n"; \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

int main() {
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
        CHECK(!health.active);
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
