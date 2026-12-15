//==============================================================================
// ScreenLink.cpp
// Copyright 2026 inMusic Brands
// SPDX-License-Identifier: GPL-3.0-or-later
//==============================================================================

#include "ScreenLink.h"

namespace
{

std::wstring widen(const char *text)
{
    if (!text || !*text)
        return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    std::wstring result(n > 0 ? n - 1 : 0, L'\0');
    if (n > 0)
        MultiByteToWideChar(CP_UTF8, 0, text, -1, result.data(), n);
    return result;
}

/// A stable number for a physical device, so that Windows remembers where the
/// user arranged its display.
uint32_t serialHash(const irs_device_info &info)
{
    uint32_t hash = 2166136261u; // FNV-1a
    for (const char *c = info.serial_number; *c; ++c)
        hash = (hash ^ (uint8_t) *c) * 16777619u;
    hash ^= (uint32_t) info.product;
    return hash;
}

} // namespace

ScreenLink::ScreenLink(HWND window) : m_window(window)
{
    m_capture.statusChanged = [window](const std::wstring &status) {
        auto *copy = new std::wstring(status);
        if (!PostMessageW(window, kCaptureStatusMessage, 0, (LPARAM) copy))
            delete copy;
    };
}

ScreenLink::~ScreenLink()
{
    stop();
}

//------------------------------------------------------------------------------
// Lifecycle

bool ScreenLink::start(std::wstring &error)
{
    if (!IRS_LIBRARY_IS_COMPATIBLE())
    {
        error = L"The Remote Screen SDK library (inmusic_remote_screen.dll) is not compatible "
                L"with this app.";
        return false;
    }

    const irs_result result = irs_context_create(&m_context);
    if (result != IRS_OK)
    {
        error = L"Remote Screen SDK: " + widen(irs_result_string(result));
        return false;
    }

    m_running = true;
    m_eventThread = std::thread([this] { eventLoop(); });

    std::wstring driverError;
    if (!m_driver.open(driverError))
        setStatus(driverError);
    else
        setStatus(L"Waiting for a device in controller mode");
    return true;
}

void ScreenLink::stop()
{
    if (!m_context)
        return;

    m_running = false;
    KillTimer(m_window, kRetryTimer);
    irs_context_interrupt_wait(m_context);
    if (m_eventThread.joinable())
        m_eventThread.join();

    closeDevice();
    drainMessages();

    irs_context_destroy(m_context);
    m_context = nullptr;
}

/// Frees the payloads of messages that will never be handled.
void ScreenLink::drainMessages()
{
    MSG msg;
    while (PeekMessageW(&msg, m_window, kSdkEventMessage, kCaptureStatusMessage, PM_REMOVE))
    {
        if (msg.message == kSdkEventMessage)
            delete (irs_event *) msg.lParam;
        else
            delete (std::wstring *) msg.lParam;
    }
}

//------------------------------------------------------------------------------
// Status

std::wstring ScreenLink::status() const
{
    return m_captureStatus.empty() ? m_status : m_captureStatus;
}

void ScreenLink::setStatus(const std::wstring &status)
{
    m_status = status;
    if (statusChanged)
        statusChanged();
}

//------------------------------------------------------------------------------
// Device control

std::wstring ScreenLink::connectedDeviceName() const
{
    return m_device && m_connected ? widen(m_info.product_name) : std::wstring();
}

bool ScreenLink::restartStandalone(std::wstring &error)
{
    const irs_result result =
        m_device && m_connected ? irs_device_restart_standalone(m_device) : IRS_ERROR_NOT_CONNECTED;
    if (result != IRS_OK)
    {
        error = widen(irs_result_string(result));
        return false;
    }
    setStatus(widen(m_info.product_name) + L": switching to standalone mode...");
    return true;
}

void ScreenLink::setTouchEnabled(bool enabled)
{
    m_touchEnabled = enabled;
    if (!enabled)
        m_touch.reset();
}

void ScreenLink::releaseDriver()
{
    m_touch.reset();
    m_capture.stop();
    if (m_monitorAdded)
    {
        m_driver.removeMonitor();
        m_monitorAdded = false;
    }
    m_captureStatus.clear();
    m_driver.close();
}

void ScreenLink::driverChanged()
{
    if (m_device && m_connected && !m_monitorAdded)
        deviceConnected();
    else if (!m_device)
    {
        std::wstring driverError;
        setStatus(m_driver.open(driverError) ? L"Waiting for a device in controller mode" : driverError);
    }
}

//------------------------------------------------------------------------------
// SDK events

void ScreenLink::eventLoop()
{
    irs_event event;
    while (m_running)
    {
        if (!irs_context_wait_event(m_context, &event, 500))
            continue;

        auto *copy = new irs_event(event);
        if (!PostMessageW(m_window, kSdkEventMessage, 0, (LPARAM) copy))
            delete copy;
    }
}

bool ScreenLink::handleMessage(UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == kSdkEventMessage)
    {
        auto *event = (irs_event *) lParam;
        handleEvent(*event);
        delete event;
        return true;
    }

    if (message == WM_TIMER && wParam == kRetryTimer)
    {
        KillTimer(m_window, kRetryTimer);
        if (m_device && m_connected && !m_monitorAdded)
            deviceConnected();
        return true;
    }

    if (message == kCaptureStatusMessage)
    {
        auto *status = (std::wstring *) lParam;
        // Only while the display is meant to be showing; otherwise the device
        // status says more.
        m_captureStatus = m_monitorAdded ? *status : std::wstring();
        delete status;
        if (statusChanged)
            statusChanged();
        return true;
    }

    return false;
}

void ScreenLink::handleEvent(const irs_event &event)
{
    switch (event.type)
    {
        case IRS_EVENT_DEVICE_ATTACHED:
            if (!m_deviceId)
                openDevice(event.device_id);
            break;

        case IRS_EVENT_DEVICE_CONNECTED:
            if (event.device_id == m_deviceId)
                deviceConnected();
            break;

        case IRS_EVENT_DEVICE_DISCONNECTED:
            if (event.device_id == m_deviceId)
            {
                m_connected = false;
                m_capture.setConnected(false);
                m_touch.reset();
                setStatus(widen(m_info.product_name) + L": reconnecting...");
            }
            break;

        case IRS_EVENT_DEVICE_DETACHED:
            if (event.device_id == m_deviceId)
            {
                closeDevice();
                std::wstring driverError;
                setStatus(m_driver.open(driverError) ? L"Waiting for a device in controller mode"
                                                     : driverError);
                openNextAttachedDevice();
            }
            break;

        case IRS_EVENT_TOUCH:
            if (event.device_id == m_deviceId && m_touchEnabled && m_monitorAdded)
                m_touch.handleTouch(event.touch);
            break;

        default:
            break;
    }
}

void ScreenLink::openNextAttachedDevice()
{
    irs_device_id ids[8];
    const size_t n = irs_context_get_attached_devices(m_context, ids, 8);
    for (size_t i = 0; i < n && i < 8 && !m_deviceId; ++i)
        openDevice(ids[i]);
}

void ScreenLink::openDevice(irs_device_id id)
{
    m_info = {};
    m_info.struct_size = sizeof(m_info);
    if (irs_context_get_device_info(m_context, id, &m_info) != IRS_OK)
        return;

    irs_device *device = nullptr;
    const irs_result result = irs_device_open(m_context, id, &device);
    if (result != IRS_OK)
    {
        setStatus(widen(m_info.product_name) + L": " + widen(irs_result_string(result))
                  + L" (is the MPC software running?)");
        return;
    }

    m_deviceId = id;
    m_device = device;
    setStatus(widen(m_info.product_name) + L": connecting...");
}

void ScreenLink::deviceConnected()
{
    m_connected = true;
    const std::wstring name = widen(m_info.product_name);

    if (!m_monitorAdded)
    {
        std::wstring error;
        if (!m_driver.open(error)
            || !m_driver.addMonitor(m_info.screen_width, m_info.screen_height, serialHash(m_info),
                                    m_info.product_name, error))
        {
            setStatus(name + L": " + error);
            // Try again shortly: the driver may be starting, or about to be installed.
            SetTimer(m_window, kRetryTimer, 2000, nullptr);
            return;
        }

        m_monitorAdded = true;
        m_touch.setScreenSize(m_info.screen_width, m_info.screen_height);
        m_capture.start(m_device, m_info.screen_width, m_info.screen_height);
    }

    m_capture.setConnected(true); // The device needs a full frame after every (re)connection
    setStatus(L"Showing a display on " + name);
}

void ScreenLink::closeDevice()
{
    m_touch.reset();
    m_capture.stop(); // Before closing: the capture thread sends to the device
    m_capture.setConnected(false);

    irs_device_close(m_device);
    m_device = nullptr;
    m_deviceId = 0;
    m_connected = false;

    if (m_monitorAdded)
    {
        m_driver.removeMonitor();
        m_monitorAdded = false;
    }
    m_captureStatus.clear();
}
