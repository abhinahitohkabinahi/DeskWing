#include "amyuni_display.hpp"
#include "amyuni_device.hpp"
#include <iostream>
#include <algorithm>

namespace tabdisplay::host {
namespace {
// The driver has no remove-by-ID. Only work with an initially empty adapter.
int Children(std::wstring& child) {
    GUID guid = deskwing::amyuni::interfaceId;
    wchar_t paths[1024]{};
    if (CM_Get_Device_Interface_ListW(&guid, nullptr, paths, ARRAYSIZE(paths), 0) != CR_SUCCESS ||
        !paths[0] || paths[wcslen(paths)+1]) return -1;
    std::wstring instance(paths);
    auto suffix = instance.find(L"#{");
    if (suffix == std::wstring::npos || suffix < 5) return -1;
    instance = instance.substr(4, suffix-4);
    std::replace(instance.begin(), instance.end(), L'#', L'\\');
    if (_wcsnicmp(instance.c_str(), deskwing::amyuni::instancePrefix,
                  ARRAYSIZE(deskwing::amyuni::instancePrefix)-1)) return -1;
    DEVINST adapter{}, node{}, sibling{};
    if (CM_Locate_DevNodeW(&adapter, instance.data(), 0) != CR_SUCCESS) return -1;
    auto result = CM_Get_Child(&node, adapter, 0);
    if (result == CR_NO_SUCH_DEVNODE) return 0;
    if (result != CR_SUCCESS) return -1;
    if (CM_Get_Sibling(&sibling, node, 0) != CR_NO_SUCH_DEVNODE) return 2;
    wchar_t id[MAX_DEVICE_ID_LEN]{};
    if (CM_Get_Device_IDW(node, id, ARRAYSIZE(id), 0) != CR_SUCCESS) return -1;
    child = id;
    std::replace(child.begin(), child.end(), L'\\', L'#');
    child = L"\\\\?\\" + child + L"#";
    return 1;
}

bool Plug(bool connect) {
    HANDLE device = deskwing::amyuni::Open();
    if (device == INVALID_HANDLE_VALUE) return false;
    DWORD command = connect ? 0x10 : 0, bytes = 0;
    bool ok = DeviceIoControl(device, 2307084, &command, sizeof(command), nullptr, 0, &bytes, nullptr);
    if (!ok) std::cerr << "USBMMIDD monitor request failed: " << GetLastError() << '\n';
    CloseHandle(device);
    return ok;
}
// Match the actual PnP child. In clone mode even the virtual target can
// appear on the physical GPU and share the physical display's GDI name.
std::wstring SourceFor(const std::wstring& child, bool allowExtend) {
    UINT np=0, nm=0;
    if (GetDisplayConfigBufferSizes(QDC_ALL_PATHS,&np,&nm)) return {};
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ALL_PATHS,&np,paths.data(),&nm,modes.data(),nullptr)) return {};
    std::vector<std::wstring> targets;
    std::wstring source;
    bool found = false;
    for (UINT i=0; i<np; ++i) {
        auto& path = paths[i];
        const auto& t = path.targetInfo;
        if (!t.targetAvailable) continue;
        DISPLAYCONFIG_TARGET_DEVICE_NAME info{};
        info.header={DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME,sizeof(info),t.adapterId,t.id};
        if (DisplayConfigGetDeviceInfo(&info.header) || !info.monitorDevicePath[0]) return {};
        std::wstring target = info.monitorDevicePath;
        if (std::find(targets.begin(),targets.end(),target) == targets.end()) targets.push_back(target);
        if (_wcsnicmp(target.c_str(),child.c_str(),child.size())) continue;
        found = true;
        if (!(path.flags & DISPLAYCONFIG_PATH_ACTIVE)) continue;
        auto& src=path.sourceInfo;
        DISPLAYCONFIG_SOURCE_DEVICE_NAME n{};
        n.header={DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,sizeof(n),src.adapterId,src.id};
        if (DisplayConfigGetDeviceInfo(&n.header)) return {};
        source = n.viewGdiDeviceName;
        for (UINT j=0; j<np; ++j) {
            const auto& other = paths[j].sourceInfo;
            if (j!=i && (paths[j].flags & DISPLAYCONFIG_PATH_ACTIVE) && other.id == src.id &&
                other.adapterId.LowPart == src.adapterId.LowPart &&
                other.adapterId.HighPart == src.adapterId.HighPart) source.clear();
        }
    }
    if (found && source.empty() && allowExtend && targets.size() == 2) {
        // Never globally rearrange a multi-monitor desktop.
        LONG result = SetDisplayConfig(0,nullptr,0,nullptr,SDC_APPLY | SDC_TOPOLOGY_EXTEND);
        std::cerr << "Request extended desktop: " << result << '\n';
    }
    return source;
}
}

bool AmyuniDisplay::Start(UINT width, UINT height) {
    if (guard) return false;
    guard = CreateMutexW(nullptr, FALSE, L"Local\\DeskWing.Amyuni.Display");
    if (!guard || GetLastError() == ERROR_ALREADY_EXISTS || Children(child) != 0) return false;
    const bool single = EnumerateMonitorTargets().size() == 1;
    if (!Plug(true)) return false;
    added = true;
    bool modeChecked = false;
    for (int i = 0; i < 80; ++i) {
        Sleep(100);
        if (Children(child) != 1) continue;
        name = SourceFor(child, single && (i == 16 || i == 48));
        if (name.empty()) continue;
        if (!modeChecked) {
            modeChecked = true;
            DEVMODEW mode{};
            mode.dmSize = sizeof(mode);
            if (EnumDisplaySettingsW(name.c_str(), ENUM_CURRENT_SETTINGS, &mode) &&
                (mode.dmPelsWidth != width || mode.dmPelsHeight != height)) {
                // Temporary mode only. The driver has no 2560x1600 preset.
                mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
                mode.dmPelsWidth = width;
                mode.dmPelsHeight = height;
                if (ChangeDisplaySettingsExW(name.c_str(), &mode, nullptr, CDS_TEST, nullptr) != DISP_CHANGE_SUCCESSFUL) {
                    mode.dmPelsWidth = 1920;
                    mode.dmPelsHeight = 1200;
                }
                if (ChangeDisplaySettingsExW(name.c_str(), &mode, nullptr, 0, nullptr) == DISP_CHANGE_SUCCESSFUL)
                    continue;
            }
        }
        for (const auto& target : EnumerateMonitorTargets()) {
            MONITORINFOEXW info{};
            info.cbSize = sizeof(info);
            if (!target.isPrimary && GetMonitorInfoW(target.hmonitor, &info) &&
                name == info.szDevice) {
                monitor = target.hmonitor;
                bounds = target.bounds;
                if (Current()) return true;
            }
        }
    }
    std::wcerr << L"No independent desktop for " << child << L" on " << name << L"\n";
    return false;
}

bool AmyuniDisplay::Current() const {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!monitor || !GetMonitorInfoW(monitor, &mi) || name != mi.szDevice ||
        (mi.dwFlags & MONITORINFOF_PRIMARY)) return false;
    auto& r = mi.rcMonitor;
    return r.left == bounds.originX && r.top == bounds.originY &&
           r.right-r.left == bounds.width && r.bottom-r.top == bounds.height;
}

bool AmyuniDisplay::Stop() {
    bool ok = true;
    if (added) {
        std::wstring active;
        const int count = Children(active);
        ok = count == 0 || (count == 1 && (child.empty() || active == child) && Plug(false));
        for (int i=0; ok && i<40 && Children(active)==1; ++i) Sleep(50);
        if (Children(active)!=0) ok = false;
        if (!ok) std::cerr << "Could not safely disconnect the USBMMIDD monitor.\n";
        added = false;
    }
    if (guard) CloseHandle(guard);
    guard = nullptr;
    monitor = nullptr;
    child.clear();
    name.clear();
    return ok;
}
}
