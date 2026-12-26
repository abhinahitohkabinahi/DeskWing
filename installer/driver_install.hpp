#pragma once
#include <windows.h>

namespace deskwing {
// Keep Windows calls behind a small interface so failure handling can run without elevation.
template<class System>
DWORD Install(System& sys) {
    if (auto error = sys.verify()) return error;
    bool exists = false;
    if (auto error = sys.find(exists)) return error;
    if (!exists) {
        if (auto error = sys.create()) return error;
    }
    DWORD result = sys.bind();
    // DiInstallDriver can report no better match when Windows has already
    // bound the package. Require a working device before accepting that case.
    if (result == ERROR_SUCCESS || result == ERROR_NO_MORE_ITEMS) result = sys.waitForBroker();
    if (!exists && result != ERROR_SUCCESS && result != ERROR_SUCCESS_REBOOT_REQUIRED) {
        // A repair must never delete a previously installed device.
        auto cleanup = sys.removeDevice();
        if (cleanup && cleanup != ERROR_SUCCESS_REBOOT_REQUIRED) return cleanup;
    }
    return result;
}
}
