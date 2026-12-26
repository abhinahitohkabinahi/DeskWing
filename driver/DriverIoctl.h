#pragma once

#include <windows.h>
#include <winioctl.h>

namespace tabdisplay::driver {

constexpr UINT32 kBrokerContractVersion = 1;

// {A4F3E210-7B8C-4D9E-9A1B-2C3D4E5F6071}
inline constexpr GUID GUID_DEVINTERFACE_DESKWING_BROKER = {
    0xa4f3e210, 0x7b8c, 0x4d9e, { 0x9a, 0x1b, 0x2c, 0x3d, 0x4e, 0x5f, 0x60, 0x71 }
};

constexpr ULONG IOCTL_DESKWING_CREATE_MONITOR  = CTL_CODE(FILE_DEVICE_VIDEO, 0x801, METHOD_BUFFERED, FILE_WRITE_DATA);
constexpr ULONG IOCTL_DESKWING_DESTROY_MONITOR = CTL_CODE(FILE_DEVICE_VIDEO, 0x802, METHOD_BUFFERED, FILE_WRITE_DATA);
constexpr ULONG IOCTL_DESKWING_RENEW_LEASE     = CTL_CODE(FILE_DEVICE_VIDEO, 0x803, METHOD_BUFFERED, FILE_WRITE_DATA);
constexpr ULONG IOCTL_DESKWING_ACQUIRE_FRAME   = CTL_CODE(FILE_DEVICE_VIDEO, 0x804, METHOD_BUFFERED, FILE_READ_DATA);
constexpr ULONG IOCTL_DESKWING_ADAPTER_READY   = CTL_CODE(FILE_DEVICE_VIDEO, 0x805, METHOD_BUFFERED, FILE_READ_DATA);

struct CreateMonitorRequest {
    UINT32 contractVersion;
    UINT32 deviceSerialHash;
    UINT32 width;
    UINT32 height;
    UINT32 refreshHz;
};

struct AcquireFrameResponse {
    UINT64 frameNumber;
    UINT64 ntHandleValue;
    UINT32 width;
    UINT32 height;
};

} // namespace tabdisplay::driver
