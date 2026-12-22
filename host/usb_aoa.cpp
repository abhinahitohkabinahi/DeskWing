#include "usb_aoa.hpp"
#include <windows.h>
#include <setupapi.h>
#include <vector>

namespace tabdisplay::host {

UsbAoaProbeResult ProbeAndroidUsbAoa() {
    UsbAoaProbeResult res{};
    HDEVINFO devs = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (devs == INVALID_HANDLE_VALUE) {
        res.statusMessage = "Unable to enumerate USB devices.";
        return res;
    }

    SP_DEVINFO_DATA devData{};
    devData.cbSize = sizeof(devData);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(devs, i, &devData); ++i) {
        WCHAR instanceId[512]{};
        if (!SetupDiGetDeviceInstanceIdW(devs, &devData, instanceId, ARRAYSIZE(instanceId), nullptr)) continue;

        WCHAR friendly[256]{};
        SetupDiGetDeviceRegistryPropertyW(devs, &devData, SPDRP_FRIENDLYNAME, nullptr,
                                          reinterpret_cast<PBYTE>(friendly), sizeof(friendly), nullptr);
        WCHAR service[256]{};
        SetupDiGetDeviceRegistryPropertyW(devs, &devData, SPDRP_SERVICE, nullptr,
                                          reinterpret_cast<PBYTE>(service), sizeof(service), nullptr);

        if (wcsstr(instanceId, L"VID_18D1&PID_2D00") || wcsstr(instanceId, L"VID_18D1&PID_2D01")) {
            res.androidDevicePresent = true;
            res.accessoryModeActive = true;
            if (wcsstr(friendly, L"spacedesk") || _wcsicmp(service, L"WinUSB") != 0) {
                if (wcsstr(friendly, L"spacedesk")) {
                    res.blockedBySpacedesk = true;
                    res.statusMessage = "USB AOA interface is currently bound to spacedesk Android USB Device. Keep spacedesk intact or use ADB dev tunnel / paused test window.";
                }
            }
        } else if (wcsstr(instanceId, L"VID_04E8")) {
            res.androidDevicePresent = true;
        }
    }
    SetupDiDestroyDeviceInfoList(devs);

    if (!res.androidDevicePresent) {
        res.statusMessage = "No Android USB device detected. Check cable (avoid charge-only cables).";
    } else if (!res.blockedBySpacedesk && res.accessoryModeActive) {
        res.statusMessage = "Android USB Accessory interface ready.";
    } else if (!res.blockedBySpacedesk) {
        res.statusMessage = "Android USB device detected (not in AOA mode yet).";
    }
    return res;
}

} // namespace tabdisplay::host
