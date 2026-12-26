#include "driver_install.hpp"
#include "../host/driver_broker.hpp"
#include <setupapi.h>
#include <cfgmgr32.h>
#include <newdev.h>
#include <devguid.h>
#include <filesystem>
#include <cstdio>
#include "../host/amyuni_device.hpp"

namespace {
#ifdef DESKWING_AMYUNI
constexpr wchar_t hardwareId[] = L"usbmmIdd\0";
constexpr wchar_t deviceName[] = L"DeskWingAmyuni";
constexpr wchar_t infName[] = L"usbmmIdd.inf";
constexpr auto files = {infName, L"x64\\usbmmIdd.dll", L"usbmmidd.cat", L"License.txt"};
#else
constexpr wchar_t hardwareId[] = L"ROOT\\DeskWingIdd\0"; // REG_MULTI_SZ
constexpr wchar_t deviceName[] = L"DeskWingIdd";
constexpr wchar_t infName[] = L"DeskWingIdd.inf";
constexpr auto files = {infName, L"DeskWingIdd.dll", L"deskwingidd.cat"};
#endif
struct Driver {
    std::filesystem::path inf;
    HDEVINFO devices = INVALID_HANDLE_VALUE;
    SP_DEVINFO_DATA device{sizeof(SP_DEVINFO_DATA)};

    ~Driver() {
        if (devices != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(devices);
    }

    DWORD verify() {
        for (auto name : files) {
            if (GetFileAttributesW((inf.parent_path() / name).c_str()) == INVALID_FILE_ATTRIBUTES)
                return ERROR_FILE_NOT_FOUND;
        }
        GUID cls{};
        wchar_t className[MAX_CLASS_NAME_LEN]{};
        if (!SetupDiGetINFClassW(inf.c_str(), &cls, className, MAX_CLASS_NAME_LEN, nullptr)
            || cls != GUID_DEVCLASS_DISPLAY) return ERROR_INVALID_DATA;
        SP_INF_SIGNER_INFO_W signer{sizeof(SP_INF_SIGNER_INFO_W)};
        if (!SetupVerifyInfFileW(inf.c_str(), nullptr, &signer)) return ERROR_INVALID_IMAGE_HASH;
        return ERROR_SUCCESS;
    }

    DWORD find(bool& exists) {
        // Include previously registered, currently absent devices during repairs.
        devices = SetupDiGetClassDevsW(nullptr, L"ROOT", nullptr, DIGCF_ALLCLASSES);
        if (devices == INVALID_HANDLE_VALUE) return GetLastError();
        SP_DEVINFO_DATA item{sizeof(SP_DEVINFO_DATA)};
        for (DWORD i = 0; ; ++i) {
            if (!SetupDiEnumDeviceInfo(devices, i, &item)) {
                DWORD error = GetLastError();
                return error == ERROR_NO_MORE_ITEMS ? ERROR_SUCCESS : error;
            }
            wchar_t ids[4096]{};
            DWORD type = 0;
            if (!SetupDiGetDeviceRegistryPropertyW(devices, &item, SPDRP_HARDWAREID, &type,
                    reinterpret_cast<PBYTE>(ids), sizeof(ids) - sizeof(wchar_t), nullptr)) {
                DWORD error = GetLastError();
                if (error == ERROR_INVALID_DATA || error == ERROR_INSUFFICIENT_BUFFER) continue;
                return error;
            }
            if (type != REG_MULTI_SZ || _wcsicmp(ids, hardwareId) != 0) continue;
#ifdef DESKWING_AMYUNI
            wchar_t instance[MAX_DEVICE_ID_LEN]{};
            if (!SetupDiGetDeviceInstanceIdW(devices, &item, instance, ARRAYSIZE(instance), nullptr))
                return GetLastError();
            if (_wcsnicmp(instance, deskwing::amyuni::instancePrefix,
                          ARRAYSIZE(deskwing::amyuni::instancePrefix)-1)) return ERROR_ALREADY_EXISTS;
#endif
            if (exists) return ERROR_DUP_NAME;
            device = item;
            exists = true;
        }
    }

    DWORD create() {
        if (!SetupDiCreateDeviceInfoW(devices, deviceName, &GUID_DEVCLASS_DISPLAY,
                nullptr, nullptr, DICD_GENERATE_ID, &device) ||
            !SetupDiSetDeviceRegistryPropertyW(devices, &device, SPDRP_HARDWAREID,
                reinterpret_cast<const BYTE*>(hardwareId), sizeof(hardwareId)) ||
            !SetupDiCallClassInstaller(DIF_REGISTERDEVICE, devices, &device)) return GetLastError();
        return ERROR_SUCCESS;
    }

    DWORD bind() {
        BOOL reboot = FALSE;
        // Let Windows validate the complete package and keep a better-ranked driver.
        if (!DiInstallDriverW(nullptr, inf.c_str(), 0, &reboot)) return GetLastError();
        return reboot ? ERROR_SUCCESS_REBOOT_REQUIRED : ERROR_SUCCESS;
    }

    DWORD waitForBroker() {
#ifdef DESKWING_AMYUNI
        for (int i = 0; i < 80; ++i) {
            if (deskwing::amyuni::Available()) return ERROR_SUCCESS;
            Sleep(250);
        }
#else
        tabdisplay::host::DriverBroker broker;
        for (int i = 0; i < 80; ++i) {
            if (broker.Open()) return ERROR_SUCCESS;
            Sleep(250);
        }
#endif
        return ERROR_TIMEOUT;
    }

    DWORD removeDevice() {
        BOOL reboot = FALSE;
        if (!DiUninstallDevice(nullptr, devices, &device, 0, &reboot)) return GetLastError();
        return reboot ? ERROR_SUCCESS_REBOOT_REQUIRED : ERROR_SUCCESS;
    }

    DWORD uninstall() {
        bool exists = false;
        if (auto error = find(exists)) return error;
        if (!exists) return ERROR_SUCCESS;
        DWORD result = removeDevice();
        if (result && result != ERROR_SUCCESS_REBOOT_REQUIRED) return result;
        BOOL reboot = FALSE;
        if (!DiUninstallDriverW(nullptr, inf.c_str(), 0, &reboot)) return GetLastError();
        return reboot ? ERROR_SUCCESS_REBOOT_REQUIRED : result;
    }
};
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return ERROR_INVALID_PARAMETER;
    wchar_t exe[MAX_PATH]{};
    DWORD size = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!size || size >= MAX_PATH) return ERROR_BAD_PATHNAME;
    auto dir = std::filesystem::path(exe).parent_path();
    std::wstring action = argv[1];
    if (argc == 3 && action == L"verify") dir = argv[2];
    else if (argc != 2) return ERROR_INVALID_PARAMETER;
    Driver driver{dir / infName};
    DWORD result = ERROR_INVALID_PARAMETER;
    if (action == L"verify") result = driver.verify();
    if (action == L"install") result = deskwing::Install(driver);
    if (action == L"uninstall") result = driver.uninstall();
    if (action == L"status") {
        bool exists = false;
        result = driver.find(exists);
        if (!result && !exists) result = ERROR_NOT_FOUND;
        if (!result) result = driver.waitForBroker();
    }
    wprintf(L"%ls %ls returned %lu (0x%08lX)\n", deviceName, action.c_str(), result, result);
    return static_cast<int>(result);
}
