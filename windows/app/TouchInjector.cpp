//==============================================================================
// TouchInjector.cpp
// Copyright 2026 inMusic Brands
// SPDX-License-Identifier: GPL-3.0-or-later
//==============================================================================

#include "TouchInjector.h"

#include "DisplayDriver.h"

#include <algorithm>
#include <vector>

namespace
{

/// The SDK reports finger indexes 1 to 10.
constexpr int kMaxContacts = 10;

constexpr UINT32 kDownFlags = POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
constexpr UINT32 kUpdateFlags = POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
constexpr UINT32 kUpFlags = POINTER_FLAG_UP;

} // namespace

TouchInjector::TouchInjector()
{
    m_device = CreateSyntheticPointerDevice(PT_TOUCH, kMaxContacts, POINTER_FEEDBACK_DEFAULT);
}

TouchInjector::~TouchInjector()
{
    reset();
    if (m_device)
        DestroySyntheticPointerDevice(m_device);
}

void TouchInjector::setScreenSize(int width, int height)
{
    reset();
    m_screenWidth = width > 0 ? width : 1280;
    m_screenHeight = height > 0 ? height : 800;
}

POINT TouchInjector::toDesktop(int x, int y) const
{
    const LONG w = m_monitor.right - m_monitor.left, h = m_monitor.bottom - m_monitor.top;
    POINT p;
    p.x = m_monitor.left + (LONG) ((long long) x * w / m_screenWidth);
    p.y = m_monitor.top + (LONG) ((long long) y * h / m_screenHeight);
    p.x = std::clamp(p.x, m_monitor.left, m_monitor.right - 1);
    p.y = std::clamp(p.y, m_monitor.top, m_monitor.bottom - 1);
    return p;
}

void TouchInjector::handleTouch(const irs_touch &touch)
{
    if (!m_device)
        return;

    const int id = std::clamp(touch.index - 1, 0, kMaxContacts - 1);
    auto it = m_contacts.find(id);

    switch (touch.phase)
    {
        case IRS_TOUCH_BEGAN:
        {
            if (m_contacts.empty())
            {
                // The monitor may have moved since the last touch (the user can
                // rearrange displays at any time).
                VirtualMonitor monitor;
                if (!DisplayDriver::findMonitor(monitor))
                    return;
                m_monitor = monitor.desktopRect;
            }
            const POINT p = toDesktop(touch.x, touch.y);
            if (it == m_contacts.end())
                m_contacts[id] = Contact{p, kDownFlags};
            else
                it->second.point = p; // A missed "ended": treat as a move
            break;
        }

        case IRS_TOUCH_MOVED:
            if (it == m_contacts.end())
                return;
            it->second.point = toDesktop(touch.x, touch.y);
            break;

        case IRS_TOUCH_ENDED:
            if (it == m_contacts.end())
                return;
            it->second.point = toDesktop(touch.x, touch.y);
            it->second.flags = kUpFlags;
            break;
    }

    inject();
}

void TouchInjector::refresh()
{
    if (!m_contacts.empty())
        inject();
}

void TouchInjector::reset()
{
    if (m_contacts.empty())
        return;
    for (auto &entry : m_contacts)
        entry.second.flags = kUpFlags;
    inject();
    m_contacts.clear();
}

void TouchInjector::inject()
{
    // Every frame lists every finger that is down.
    std::vector<POINTER_TYPE_INFO> frame;
    frame.reserve(m_contacts.size());

    for (const auto &entry : m_contacts)
    {
        const POINT p = entry.second.point;

        POINTER_TYPE_INFO info = {};
        info.type = PT_TOUCH;
        POINTER_TOUCH_INFO &t = info.touchInfo;
        t.pointerInfo.pointerType = PT_TOUCH;
        t.pointerInfo.pointerId = (UINT32) entry.first;
        t.pointerInfo.ptPixelLocation = p;
        t.pointerInfo.pointerFlags = entry.second.flags;
        t.touchFlags = TOUCH_FLAG_NONE;
        t.touchMask = TOUCH_MASK_CONTACTAREA | TOUCH_MASK_ORIENTATION | TOUCH_MASK_PRESSURE;
        t.rcContact = {p.x - 2, p.y - 2, p.x + 2, p.y + 2};
        t.orientation = 90;
        t.pressure = 32000;
        frame.push_back(info);
    }

    if (!frame.empty())
        // Fails over elevated windows and secure desktops; nothing to do then.
        InjectSyntheticPointerInput(m_device, frame.data(), (UINT32) frame.size());

    // Lifted fingers are gone; the rest carry on as updates.
    for (auto it = m_contacts.begin(); it != m_contacts.end();)
    {
        if (it->second.flags & POINTER_FLAG_UP)
            it = m_contacts.erase(it);
        else
        {
            it->second.flags = kUpdateFlags;
            ++it;
        }
    }
}
