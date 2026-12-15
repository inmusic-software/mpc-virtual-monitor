//==============================================================================
// DisplayDriver.h
// Copyright 2026 inMusic Brands
// SPDX-License-Identifier: GPL-3.0-or-later
//==============================================================================
//
// The app's side of the MPC Virtual Display driver (see
// shared/MpcVirtualDisplayProtocol.h): plugs the virtual monitor in and out,
// keeps it alive with pings, finds it among the system's displays, and
// installs or uninstalls the driver.

#pragma once

#include <windows.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

/// Where the virtual monitor is on the desktop.
struct VirtualMonitor
{
    std::wstring gdiName; ///< "\\.\DISPLAY5": matches DXGI_OUTPUT_DESC::DeviceName
    RECT desktopRect;     ///< In physical pixels (the app is per-monitor DPI aware)
};

class DisplayDriver
{
public:
    DisplayDriver();
    ~DisplayDriver();

    /// Opens the driver's device interface. Fails if the driver is not installed.
    bool open(std::wstring &error);
    bool isOpen() const;
    /// Closes the device interface (so that the driver can be replaced or removed).
    void close();

    /// Plugs in a width x height monitor (replacing any previous one).
    bool addMonitor(int width, int height, uint32_t serial, const char *name, std::wstring &error);
    /// Unplugs the monitor, if any.
    void removeMonitor();

    /// Finds the virtual monitor, if Windows has it on the desktop.
    static bool findMonitor(VirtualMonitor &monitor);

    /// Whether the driver package's device exists (installed, whether or not
    /// it is working).
    static bool isInstalled();

    /// Installs or uninstalls the driver. Must run elevated: main.cpp relaunches
    /// the app as administrator with --install-driver / --uninstall-driver.
    /// `infPath` is the driver's MpcVirtualDisplay.inf. Returns a process exit code:
    /// 0, ERROR_SUCCESS_REBOOT_REQUIRED (3010; done, but Windows must restart), or 1.
    static int install(const std::wstring &infPath, std::wstring &message);
    static int uninstall(std::wstring &message);

private:
    bool ioctl(DWORD code, const void *in, DWORD inSize, void *out, DWORD outSize, std::wstring *error);
    void pingLoop();

    mutable std::mutex m_lock; ///< Guards m_handle
    HANDLE m_handle = INVALID_HANDLE_VALUE;

    HANDLE m_stopEvent;
    std::thread m_pingThread;
};
