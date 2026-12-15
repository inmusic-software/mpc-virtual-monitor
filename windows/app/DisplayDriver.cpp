//==============================================================================
// DisplayDriver.cpp
// Copyright 2026 inMusic Brands
// SPDX-License-Identifier: GPL-3.0-or-later
//==============================================================================

#include "DisplayDriver.h"

#include "../shared/MpcVirtualDisplayProtocol.h"

#include <cfgmgr32.h>
#include <newdev.h>
#include <setupapi.h>

#include <vector>
#include <wctype.h>

namespace
{

std::wstring lastErrorText(DWORD error = GetLastError())
{
    wchar_t *text = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM
                       | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr,
                   error,
                   0,
                   (LPWSTR) &text,
                   0,
                   nullptr);
    std::wstring result = text ? text : L"Unknown error";
    LocalFree(text);
    while (!result.empty() && (result.back() == L'\n' || result.back() == L'\r'))
        result.pop_back();
    return result + L" (" + std::to_wstring(error) + L")";
}

bool containsNoCase(const std::wstring &haystack, const std::wstring &needle)
{
    if (needle.empty() || haystack.size() < needle.size())
        return false;
    for (size_t i = 0; i + needle.size() <= haystack.size(); ++i)
    {
        size_t j = 0;
        while (j < needle.size() && towupper(haystack[i + j]) == towupper(needle[j]))
            ++j;
        if (j == needle.size())
            return true;
    }
    return false;
}

/// Whether a device's hardware id list contains ours.
bool hasOurHardwareId(HDEVINFO set, SP_DEVINFO_DATA &device)
{
    wchar_t ids[1024] = {};
    if (!SetupDiGetDeviceRegistryPropertyW(set, &device, SPDRP_HARDWAREID, nullptr, (BYTE *) ids,
                                           sizeof(ids) - sizeof(wchar_t), nullptr))
        return false;
    for (const wchar_t *id = ids; *id; id += wcslen(id) + 1)
        if (_wcsicmp(id, MPCVD_HARDWARE_ID) == 0)
            return true;
    return false;
}

/// Calls `fn(set, device)` for each of our root-enumerated devices.
template <typename Fn>
int forEachOurDevice(Fn fn)
{
    HDEVINFO set = SetupDiGetClassDevsW(nullptr, L"ROOT", nullptr, DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE)
        return 0;
    int count = 0;
    SP_DEVINFO_DATA device = {};
    device.cbSize = sizeof(device);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &device); ++i)
        if (hasOurHardwareId(set, device))
        {
            ++count;
            fn(set, device);
        }
    SetupDiDestroyDeviceInfoList(set);
    return count;
}

} // namespace

//------------------------------------------------------------------------------

DisplayDriver::DisplayDriver()
{
    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_pingThread = std::thread([this] { pingLoop(); });
}

DisplayDriver::~DisplayDriver()
{
    SetEvent(m_stopEvent);
    if (m_pingThread.joinable())
        m_pingThread.join();
    CloseHandle(m_stopEvent);

    removeMonitor();
    std::lock_guard<std::mutex> lock(m_lock);
    if (m_handle != INVALID_HANDLE_VALUE)
        CloseHandle(m_handle);
}

bool DisplayDriver::open(std::wstring &error)
{
    if (isOpen())
        return true;

    ULONG size = 0;
    GUID guid = MPCVD_INTERFACE_GUID;
    if (CM_Get_Device_Interface_List_SizeW(&size, &guid, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT)
            != CR_SUCCESS
        || size <= 1)
    {
        error = isInstalled() ? L"The MPC Virtual Display driver is installed but not running. "
                                L"Check it in Device Manager (Display adapters)."
                              : L"The MPC Virtual Display driver is not installed.";
        return false;
    }

    std::vector<wchar_t> list(size);
    if (CM_Get_Device_Interface_ListW(&guid, nullptr, list.data(), size, CM_GET_DEVICE_INTERFACE_LIST_PRESENT)
            != CR_SUCCESS
        || !list[0])
    {
        error = L"The MPC Virtual Display driver could not be found.";
        return false;
    }

    HANDLE handle = CreateFileW(list.data(),
                                GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr,
                                OPEN_EXISTING,
                                0,
                                nullptr);
    if (handle == INVALID_HANDLE_VALUE)
    {
        error = L"Could not open the MPC Virtual Display driver: " + lastErrorText();
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(m_lock);
        m_handle = handle;
    }

    MpcvdVersion version = {};
    if (!ioctl(IOCTL_MPCVD_GET_VERSION, nullptr, 0, &version, sizeof(version), &error))
        return false;
    if (version.protocol_version != MPCVD_PROTOCOL_VERSION)
    {
        error = L"The installed MPC Virtual Display driver is a different version from this app. "
                L"Reinstall the driver from this app's menu.";
        std::lock_guard<std::mutex> lock(m_lock);
        CloseHandle(m_handle);
        m_handle = INVALID_HANDLE_VALUE;
        return false;
    }
    return true;
}

bool DisplayDriver::isOpen() const
{
    std::lock_guard<std::mutex> lock(m_lock);
    return m_handle != INVALID_HANDLE_VALUE;
}

void DisplayDriver::close()
{
    std::lock_guard<std::mutex> lock(m_lock);
    if (m_handle != INVALID_HANDLE_VALUE)
        CloseHandle(m_handle);
    m_handle = INVALID_HANDLE_VALUE;
}

bool DisplayDriver::ioctl(DWORD code, const void *in, DWORD inSize, void *out, DWORD outSize, std::wstring *error)
{
    std::lock_guard<std::mutex> lock(m_lock);
    if (m_handle == INVALID_HANDLE_VALUE)
    {
        if (error)
            *error = L"The MPC Virtual Display driver is not open.";
        return false;
    }

    DWORD returned = 0;
    if (DeviceIoControl(m_handle, code, const_cast<void *>(in), inSize, out, outSize, &returned, nullptr))
        return true;

    const DWORD lastError = GetLastError();
    if (error)
        *error = L"MPC Virtual Display driver: " + lastErrorText(lastError);

    // The device went away (driver disabled, updated or uninstalled): forget
    // it, so that the next open() finds it again.
    if (lastError == ERROR_DEVICE_REMOVED || lastError == ERROR_INVALID_HANDLE
        || lastError == ERROR_FILE_NOT_FOUND || lastError == ERROR_DEV_NOT_EXIST)
    {
        CloseHandle(m_handle);
        m_handle = INVALID_HANDLE_VALUE;
    }
    return false;
}

bool DisplayDriver::addMonitor(int width, int height, uint32_t serial, const char *name, std::wstring &error)
{
    MpcvdAddMonitor request = {};
    request.struct_size = sizeof(request);
    request.width = (uint32_t) width;
    request.height = (uint32_t) height;
    request.serial = serial;
    if (name)
        strncpy_s(request.name, sizeof(request.name), name, _TRUNCATE);
    return ioctl(IOCTL_MPCVD_ADD_MONITOR, &request, sizeof(request), nullptr, 0, &error);
}

void DisplayDriver::removeMonitor()
{
    ioctl(IOCTL_MPCVD_REMOVE_MONITOR, nullptr, 0, nullptr, 0, nullptr);
}

void DisplayDriver::pingLoop()
{
    while (WaitForSingleObject(m_stopEvent, MPCVD_PING_INTERVAL_MS) == WAIT_TIMEOUT)
        if (isOpen())
            ioctl(IOCTL_MPCVD_PING, nullptr, 0, nullptr, 0, nullptr);
}

//------------------------------------------------------------------------------

bool DisplayDriver::findMonitor(VirtualMonitor &monitor)
{
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    LONG result;
    do
    {
        UINT32 numPaths = 0, numModes = 0;
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &numPaths, &numModes) != ERROR_SUCCESS)
            return false;
        paths.resize(numPaths);
        modes.resize(numModes);
        result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &numPaths, paths.data(), &numModes, modes.data(), nullptr);
        paths.resize(numPaths);
        modes.resize(numModes);
    } while (result == ERROR_INSUFFICIENT_BUFFER);

    if (result != ERROR_SUCCESS)
        return false;

    for (const DISPLAYCONFIG_PATH_INFO &path : paths)
    {
        DISPLAYCONFIG_TARGET_DEVICE_NAME target = {};
        target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        target.header.size = sizeof(target);
        target.header.adapterId = path.targetInfo.adapterId;
        target.header.id = path.targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&target.header) != ERROR_SUCCESS)
            continue;

        // "\\?\DISPLAY#MPC5644#..." : the PnP id comes from our EDID.
        if (!containsNoCase(target.monitorDevicePath, MPCVD_MONITOR_PNP_ID))
            continue;

        DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
        source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source.header.size = sizeof(source);
        source.header.adapterId = path.sourceInfo.adapterId;
        source.header.id = path.sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS)
            continue;

        const UINT32 modeIndex = path.sourceInfo.modeInfoIdx;
        if (modeIndex == DISPLAYCONFIG_PATH_MODE_IDX_INVALID || modeIndex >= modes.size()
            || modes[modeIndex].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)
            continue;

        const DISPLAYCONFIG_SOURCE_MODE &mode = modes[modeIndex].sourceMode;
        monitor.gdiName = source.viewGdiDeviceName;
        monitor.desktopRect = {mode.position.x,
                               mode.position.y,
                               mode.position.x + (LONG) mode.width,
                               mode.position.y + (LONG) mode.height};
        return true;
    }
    return false;
}

//------------------------------------------------------------------------------
// Installation (elevated)

bool DisplayDriver::isInstalled()
{
    return forEachOurDevice([](HDEVINFO, SP_DEVINFO_DATA &) {}) > 0;
}

int DisplayDriver::install(const std::wstring &infPath, std::wstring &message)
{
    if (GetFileAttributesW(infPath.c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        message = L"The driver package is missing: " + infPath;
        return 1;
    }

    // Like "devcon install": create the root-enumerated device (once), then
    // install the driver on it.
    bool created = false;
    if (!isInstalled())
    {
        GUID classGuid;
        wchar_t className[MAX_CLASS_NAME_LEN];
        if (!SetupDiGetINFClassW(infPath.c_str(), &classGuid, className, MAX_CLASS_NAME_LEN, nullptr))
        {
            message = L"Could not read the driver package: " + lastErrorText();
            return 1;
        }

        HDEVINFO set = SetupDiCreateDeviceInfoList(&classGuid, nullptr);
        if (set == INVALID_HANDLE_VALUE)
        {
            message = L"Could not create the device: " + lastErrorText();
            return 1;
        }

        SP_DEVINFO_DATA device = {};
        device.cbSize = sizeof(device);
        static const wchar_t hardwareIds[] = MPCVD_HARDWARE_ID L"\0";
        const bool ok =
            SetupDiCreateDeviceInfoW(set, className, &classGuid, nullptr, nullptr, DICD_GENERATE_ID, &device)
            && SetupDiSetDeviceRegistryPropertyW(set, &device, SPDRP_HARDWAREID, (const BYTE *) hardwareIds,
                                                 sizeof(hardwareIds))
            && SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set, &device);
        const DWORD error = GetLastError();
        SetupDiDestroyDeviceInfoList(set);
        if (!ok)
        {
            message = L"Could not create the device: " + lastErrorText(error);
            return 1;
        }
        created = true;
    }

    BOOL rebootRequired = FALSE;
    if (!UpdateDriverForPlugAndPlayDevicesW(nullptr, MPCVD_HARDWARE_ID, infPath.c_str(), INSTALLFLAG_FORCE,
                                            &rebootRequired))
    {
        const DWORD error = GetLastError();
        if (created)
        {
            std::wstring ignored;
            uninstall(ignored);
        }
        message = L"Could not install the driver: " + lastErrorText(error)
                + L"\n\nIf this is a test-signed build, Windows must be in test-signing mode and "
                  L"trust the test certificate; see the README.";
        return 1;
    }

    message = rebootRequired ? L"The display driver is installed. Restart Windows to finish."
                             : L"The display driver is installed.";
    return rebootRequired ? ERROR_SUCCESS_REBOOT_REQUIRED : 0;
}

int DisplayDriver::uninstall(std::wstring &message)
{
    std::vector<std::wstring> infNames;
    bool rebootRequired = false;
    bool failed = false;
    DWORD removeError = ERROR_SUCCESS;

    const int count = forEachOurDevice([&](HDEVINFO set, SP_DEVINFO_DATA &device) {
        // The driver store name ("oem12.inf"), so the package can be removed too.
        HKEY key = SetupDiOpenDevRegKey(set, &device, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_READ);
        if (key != INVALID_HANDLE_VALUE)
        {
            wchar_t inf[MAX_PATH] = {};
            DWORD size = sizeof(inf) - sizeof(wchar_t);
            if (RegQueryValueExW(key, L"InfPath", nullptr, nullptr, (BYTE *) inf, &size) == ERROR_SUCCESS)
                infNames.push_back(inf);
            RegCloseKey(key);
        }

        // As "devcon remove" does.
        if (!SetupDiCallClassInstaller(DIF_REMOVE, set, &device))
        {
            failed = true;
            removeError = GetLastError();
            return;
        }
        SP_DEVINSTALL_PARAMS_W params = {};
        params.cbSize = sizeof(params);
        if (SetupDiGetDeviceInstallParamsW(set, &device, &params)
            && (params.Flags & (DI_NEEDREBOOT | DI_NEEDRESTART)))
            rebootRequired = true;
    });

    for (const std::wstring &inf : infNames)
        SetupUninstallOEMInfW(inf.c_str(), SUOI_FORCEDELETE, nullptr);

    if (count == 0)
        message = L"The display driver is not installed.";
    else if (failed)
        message = L"The display driver could not be fully removed: " + lastErrorText(removeError);
    else
        message = rebootRequired ? L"The display driver is removed. Restart Windows to finish."
                                 : L"The display driver is removed.";
    if (failed)
        return 1;
    return rebootRequired ? ERROR_SUCCESS_REBOOT_REQUIRED : 0;
}
