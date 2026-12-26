#include "../installer/driver_install.hpp"
#include <iostream>
#include <string>

struct FakeWindows {
    bool present = false;
    DWORD trust = 0, lookup = 0, registration = 0, binding = 0, health = 0, removal = 0;
    std::string calls;
    DWORD verify() { calls += 'V'; return trust; }
    DWORD find(bool& exists) { calls += 'F'; exists = present; return lookup; }
    DWORD create() { calls += 'C'; present = !registration; return registration; }
    DWORD bind() { calls += 'B'; return binding; }
    DWORD waitForBroker() { calls += 'W'; return health; }
    DWORD removeDevice() { calls += 'R'; present = removal != 0; return removal; }
};

int main() {
    int failures = 0;
    auto check = [&](FakeWindows& w, DWORD expected, const char* calls, bool present) {
        w.calls.clear();
        auto status = deskwing::Install(w);
        if (status != expected || w.calls != calls || w.present != present) {
            std::cerr << "Expected " << calls << " result " << expected
                      << ", got " << w.calls << " result " << status << '\n';
            ++failures;
        }
    };
    FakeWindows w;
    w.trust = ERROR_INVALID_IMAGE_HASH;
    check(w, ERROR_INVALID_IMAGE_HASH, "V", false);
    w = {};
    w.lookup = ERROR_DUP_NAME;
    check(w, ERROR_DUP_NAME, "VF", false);
    w = {};
    w.registration = ERROR_ACCESS_DENIED;
    check(w, ERROR_ACCESS_DENIED, "VFC", false);
    w = {};
    w.binding = ERROR_INVALID_DATA;
    check(w, ERROR_INVALID_DATA, "VFCBR", false);
    w = {};
    w.health = ERROR_TIMEOUT;
    check(w, ERROR_TIMEOUT, "VFCBWR", false);
    w.removal = ERROR_SUCCESS_REBOOT_REQUIRED;
    check(w, ERROR_TIMEOUT, "VFCBWR", true);
    w = {};
    w.binding = ERROR_SUCCESS_REBOOT_REQUIRED;
    check(w, ERROR_SUCCESS_REBOOT_REQUIRED, "VFCB", true);
    w = {};
    check(w, ERROR_SUCCESS, "VFCBW", true);
    check(w, ERROR_SUCCESS, "VFBW", true);
    w.binding = ERROR_NO_MORE_ITEMS;
    check(w, ERROR_SUCCESS, "VFBW", true);
    w.health = ERROR_TIMEOUT;
    check(w, ERROR_TIMEOUT, "VFBW", true);
    w.binding = ERROR_SUCCESS;
    w.health = ERROR_TIMEOUT;
    check(w, ERROR_TIMEOUT, "VFBW", true);
    w.binding = ERROR_ACCESS_DENIED;
    check(w, ERROR_ACCESS_DENIED, "VFB", true);
    return failures ? 1 : 0;
}
