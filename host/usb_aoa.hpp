#pragma once

#include <string>

namespace tabdisplay::host {

struct UsbAoaProbeResult {
    bool androidDevicePresent = false;
    bool accessoryModeActive = false;
    bool blockedBySpacedesk = false;
    std::string devicePath;
    std::string statusMessage;
};

UsbAoaProbeResult ProbeAndroidUsbAoa();

} // namespace tabdisplay::host
