#include "display_topology.hpp"
#include "amyuni_device.hpp"
#include "driver_broker.hpp"
#include <windows.h>
#include <vector>

namespace tabdisplay::host {

DriverHealth CheckDeskWingIddHealth() {
    DriverHealth h{};
    if (deskwing::amyuni::Available()) {
        h.active = h.installed = h.amyuni = true;
        h.message = "Amyuni USB Mobile Monitor is ready for Extend.";
        return h;
    }
    std::wstring devPath = DriverBroker::FindBrokerDevicePath();
    if (devPath.empty()) {
        h.installed = false;
        h.active = false;
        h.message = "Run DeskWing setup and choose the optional Extend Display driver.";
        return h;
    }

    DriverBroker broker;
    if (!broker.Open()) {
        h.installed = true;
        h.active = false;
        h.message = "DeskWingIdd interface found but broker handle failed to open (check driver state/permissions).";
        return h;
    }

    h.installed = true;
    h.active = true;
    h.message = "DeskWingIdd broker interface is operational.";
    return h;
}

std::optional<tabdisplay::proto::MonitorBounds> FindDeskWingMonitorBounds() {
    UINT32 pathCount = 0;
    UINT32 modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS) {
        return std::nullopt;
    }
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS) {
        return std::nullopt;
    }

    for (UINT32 i = 0; i < pathCount; ++i) {
        DISPLAYCONFIG_TARGET_DEVICE_NAME targetName{};
        targetName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        targetName.header.size = sizeof(targetName);
        targetName.header.adapterId = paths[i].targetInfo.adapterId;
        targetName.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&targetName.header) != ERROR_SUCCESS) continue;

        // Match ONLY our DeskWingIdd monitor device path or EDID manufacturer ("DW" = 0x1177)
        bool isDeskWing = (wcsstr(targetName.monitorDevicePath, L"DeskWingIdd") != nullptr) ||
                          (targetName.edidManufactureId == 0x1177);
        if (!isDeskWing) continue;

        UINT32 srcIdx = paths[i].sourceInfo.modeInfoIdx;
        if (srcIdx < modeCount && modes[srcIdx].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
            const auto& sm = modes[srcIdx].sourceMode;
            if (sm.width > 0 && sm.height > 0) {
                return tabdisplay::proto::MonitorBounds{
                    sm.position.x, sm.position.y,
                    static_cast<int32_t>(sm.width), static_cast<int32_t>(sm.height)
                };
            }
        }
    }
    return std::nullopt;
}

std::optional<tabdisplay::proto::MonitorBounds> WaitForDeskWingMonitorBounds(uint32_t timeoutMs) {
    ULONGLONG start = GetTickCount64();
    while (true) {
        if (auto b = FindDeskWingMonitorBounds()) {
            return b;
        }
        if (GetTickCount64() - start >= timeoutMs) {
            return std::nullopt;
        }
        Sleep(50);
    }
}

} // namespace tabdisplay::host
