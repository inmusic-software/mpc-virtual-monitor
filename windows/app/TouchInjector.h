//==============================================================================
// TouchInjector.h
// Copyright 2026 inMusic Brands
// SPDX-License-Identifier: GPL-3.0-or-later
//==============================================================================
//
// Turns MPC touches into real Windows touch input on the virtual monitor
// (InjectSyntheticPointerInput, Windows 10 1809 or later). Windows itself then
// provides the gestures: tap, drag, two-finger scroll and pinch, and
// press-and-hold for a right-click.
//
// Windows does not let a normal app inject input into an elevated
// (administrator) window, so touches do nothing over one.

#pragma once

#include <inmusic/remote_screen.h>

#include <windows.h>

#include <map>

class TouchInjector
{
public:
    TouchInjector();
    ~TouchInjector();

    /// The device screen size that touch coordinates are in.
    void setScreenSize(int width, int height);

    /// Feeds one touch event. Main thread.
    void handleTouch(const irs_touch &touch);

    /// Re-sends the current contacts. Windows cancels touch contacts that are
    /// not refreshed, so call this regularly while hasContacts() (main.cpp
    /// uses a 50 ms timer).
    void refresh();
    bool hasContacts() const { return !m_contacts.empty(); }

    /// Lifts every finger (e.g. when the device disconnects).
    void reset();

private:
    struct Contact
    {
        POINT point;    ///< Desktop pixels
        UINT32 flags;   ///< Pointer flags for the next frame
    };

    POINT toDesktop(int x, int y) const;
    void inject();

    HSYNTHETICPOINTERDEVICE m_device = nullptr;
    int m_screenWidth = 1280, m_screenHeight = 800;
    RECT m_monitor = {}; ///< Looked up when the first finger lands
    std::map<int, Contact> m_contacts; ///< By pointer id
};
