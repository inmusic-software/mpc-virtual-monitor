//==============================================================================
// ScreenLink.h
// Copyright 2026 inMusic Brands
// SPDX-License-Identifier: GPL-3.0-or-later
//==============================================================================
//
// Presents an MPC (or other Remote Screen SDK device) as an extra Windows
// display:
//
//   Remote Screen SDK      -> finds the device, opens it, receives touches
//   DisplayDriver          -> the IddCx driver plugs in a virtual monitor
//   Capture                -> Desktop Duplication of that monitor, with
//                             changed regions, sent with irs_device_send_frame
//   TouchInjector          -> device touches become Windows touches on it
//
// All methods are for the main (UI) thread. SDK events and capture status
// reach it as window messages, which main.cpp passes to handleMessage().

#pragma once

#include "Capture.h"
#include "DisplayDriver.h"
#include "TouchInjector.h"

#include <inmusic/remote_screen.h>

#include <windows.h>

#include <atomic>
#include <functional>
#include <string>
#include <thread>

class ScreenLink
{
public:
    /// Window messages ScreenLink posts to `window`.
    static constexpr UINT kSdkEventMessage = WM_APP + 1;
    static constexpr UINT kCaptureStatusMessage = WM_APP + 2;
    /// A WM_TIMER id ScreenLink uses on `window`.
    static constexpr UINT_PTR kRetryTimer = 0x4d50;

    explicit ScreenLink(HWND window);
    ~ScreenLink();

    bool start(std::wstring &error);
    void stop();

    /// Handles kSdkEventMessage, kCaptureStatusMessage and kRetryTimer.
    /// Returns false for any other message.
    bool handleMessage(UINT message, WPARAM wParam, LPARAM lParam);

    /// Human-readable state, for the menu and tooltip.
    std::wstring status() const;
    /// Called whenever status() changes.
    std::function<void()> statusChanged;

    /// Whether touches drive Windows (default true).
    bool touchEnabled() const { return m_touchEnabled; }
    void setTouchEnabled(bool enabled);

    /// Re-sends held touches; see TouchInjector::refresh().
    void refreshTouches() { m_touch.refresh(); }
    bool hasTouches() const { return m_touch.hasContacts(); }

    /// The connected device's product name, or empty when none is connected.
    std::wstring connectedDeviceName() const;

    /// Asks the connected device to restart in standalone mode.
    bool restartStandalone(std::wstring &error);

    /// The driver is about to be installed or removed: take the display away
    /// and let go of the driver.
    void releaseDriver();
    /// The driver was installed or removed: try again to show the display.
    void driverChanged();

private:
    void eventLoop();
    void handleEvent(const irs_event &event);
    void openDevice(irs_device_id id);
    void openNextAttachedDevice();
    void deviceConnected();
    void closeDevice();
    void setStatus(const std::wstring &status);
    void drainMessages();

    HWND m_window;
    irs_context *m_context = nullptr;
    std::thread m_eventThread;
    std::atomic<bool> m_running{false};

    irs_device_id m_deviceId = 0;
    irs_device_info m_info = {};
    irs_device *m_device = nullptr;
    bool m_connected = false;
    bool m_monitorAdded = false;
    bool m_touchEnabled = true;

    DisplayDriver m_driver;
    Capture m_capture;
    TouchInjector m_touch;

    std::wstring m_status = L"Starting...";
    std::wstring m_captureStatus; ///< Overrides m_status while not empty
};
