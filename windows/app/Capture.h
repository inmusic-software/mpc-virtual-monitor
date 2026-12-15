//==============================================================================
// Capture.h
// Copyright 2026 inMusic Brands
// SPDX-License-Identifier: GPL-3.0-or-later
//==============================================================================
//
// Captures the virtual monitor with DXGI Desktop Duplication and sends it to
// the device, on its own thread:
//
//   AcquireNextFrame -> dirty and move rectangles -> CPU copy of the desktop
//   + the mouse cursor (Desktop Duplication reports it separately)
//   -> irs_device_send_frame(dirty rects) when the device is ready
//
// Changes that arrive while the device is busy are merged and sent as soon as
// it is ready, so the device never shows a backlog.

#pragma once

#include <inmusic/remote_screen.h>

#include <windows.h>

#include <atomic>
#include <functional>
#include <string>
#include <thread>

class Capture
{
public:
    Capture();
    ~Capture();

    /// Starts capturing for `device` (whose screen is width x height). The
    /// device must stay open until stop() returns.
    void start(irs_device *device, int width, int height);
    void stop();

    /// The session (re)connected or disconnected. A full frame is sent after
    /// every connection.
    void setConnected(bool connected);

    /// Called (on the capture thread) with a short description when capture
    /// starts working or runs into trouble.
    std::function<void(const std::wstring &)> statusChanged;

private:
    struct State;

    void run();

    std::thread m_thread;
    HANDLE m_stopEvent;
    irs_device *m_device = nullptr;
    int m_width = 0, m_height = 0;
    std::atomic<bool> m_connected{false};
    std::atomic<bool> m_reconnected{false};
};
