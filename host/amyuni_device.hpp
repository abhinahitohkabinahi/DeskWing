#pragma once
#include <windows.h>
#include <cfgmgr32.h>
#include <vector>

namespace deskwing::amyuni {
// Only use a device created by DeskWing, never one belonging to another app.
inline constexpr wchar_t instancePrefix[] = L"ROOT\\DESKWINGAMYUNI\\";
inline constexpr GUID interfaceId{0xb5ffd75f,0xda40,0x4353,{0x8f,0xf8,0xb6,0xda,0xf6,0xf1,0xd8,0xca}};

inline HANDLE Open() {
    GUID guid = interfaceId;
    ULONG length = 0;
    if (CM_Get_Device_Interface_List_SizeW(&length, &guid, nullptr, 0) != CR_SUCCESS ||
        length < 2) return INVALID_HANDLE_VALUE;
    std::vector<wchar_t> paths(length + 1);
    if (CM_Get_Device_Interface_ListW(&guid, nullptr, paths.data(), length, 0) != CR_SUCCESS)
        return INVALID_HANDLE_VALUE;
    const auto* path = paths.data();
    constexpr wchar_t prefix[] = L"\\\\?\\ROOT#DESKWINGAMYUNI#";
    if (_wcsnicmp(path, prefix, ARRAYSIZE(prefix)-1) || path[wcslen(path)+1])
        return INVALID_HANDLE_VALUE;
    return CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       nullptr, OPEN_EXISTING, 0, nullptr);
}
inline bool Available() {
    auto h = Open();
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}
}
