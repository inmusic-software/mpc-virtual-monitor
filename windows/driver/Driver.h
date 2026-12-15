//==============================================================================
// Driver.h
// Copyright 2026 inMusic Brands
// SPDX-License-Identifier: GPL-3.0-or-later
//==============================================================================
//
// MPC Virtual Display driver: an IddCx (Indirect Display) UMDF driver that
// gives Windows one virtual monitor while the MPC Virtual Display app asks for
// it. The driver does not do anything with the pixels: it drains the swap
// chain so that the desktop keeps composing, and the app captures the monitor
// with DXGI Desktop Duplication.
//
// Structure follows Microsoft's IddCx sample driver (Windows-driver-samples,
// video/IndirectDisplay, MIT licence).

#pragma once

#define NOMINMAX
#include <windows.h>

#include <bugcodes.h>
#include <wudfwdm.h> // NTSTATUS codes and DriverEntry types for UMDF

#include <wdf.h>

#include <iddcx.h>

#include <avrt.h>
#include <d3d11_2.h>
#include <dxgi1_5.h>
#include <wrl.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

#include "../shared/MpcVirtualDisplayProtocol.h"

namespace mpcvd
{

/// A Direct3D device on the adapter that renders the virtual monitor.
struct Direct3DDevice
{
    explicit Direct3DDevice(LUID adapterLuid);
    HRESULT init();

    LUID adapterLuid;
    Microsoft::WRL::ComPtr<IDXGIFactory5> dxgiFactory;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> deviceContext;
};

/// Takes frames from a monitor's swap chain (and releases them) on its own
/// thread, so that the OS keeps presenting.
class SwapChainProcessor
{
public:
    SwapChainProcessor(IDDCX_SWAPCHAIN swapChain,
                       std::shared_ptr<Direct3DDevice> device,
                       HANDLE newFrameEvent);
    ~SwapChainProcessor();

private:
    static DWORD CALLBACK threadProc(LPVOID argument);
    void run();
    void runCore();

    IDDCX_SWAPCHAIN m_swapChain;
    std::shared_ptr<Direct3DDevice> m_device;
    HANDLE m_newFrameEvent;
    HANDLE m_terminateEvent;
    HANDLE m_thread;
};

/// Per-monitor state.
class MonitorContext
{
public:
    MonitorContext(IDDCX_MONITOR monitor, uint32_t width, uint32_t height);
    ~MonitorContext();

    void assignSwapChain(IDDCX_SWAPCHAIN swapChain, LUID renderAdapter, HANDLE newFrameEvent);
    void unassignSwapChain();

    const IDDCX_MONITOR monitor;
    const uint32_t width;
    const uint32_t height;

private:
    std::unique_ptr<SwapChainProcessor> m_processor;
};

/// Per-device (adapter) state: the adapter, at most one monitor, and the
/// keepalive watchdog.
class DeviceContext
{
public:
    explicit DeviceContext(WDFDEVICE device);
    ~DeviceContext();

    void initAdapter();
    void adapterInitFinished(IDDCX_ADAPTER adapter);

    NTSTATUS addMonitor(const MpcvdAddMonitor &request);
    void removeMonitor();
    void ping();

private:
    void watchdog();

    WDFDEVICE m_device;
    IDDCX_ADAPTER m_adapter = nullptr;
    bool m_adapterReady = false;

    std::mutex m_lock; ///< Guards m_adapter, m_adapterReady, m_monitor
    IDDCX_MONITOR m_monitor = nullptr;

    std::atomic<ULONGLONG> m_lastPing{0};
    std::atomic<bool> m_stopWatchdog{false};
    std::thread m_watchdog;
};

} // namespace mpcvd
