//==============================================================================
// Driver.cpp
// Copyright 2026 inMusic Brands
// SPDX-License-Identifier: GPL-3.0-or-later
//==============================================================================

#include "Driver.h"

using Microsoft::WRL::ComPtr;

//------------------------------------------------------------------------------
// WDF object contexts. At global scope: the macros declare __declspec(selectany)
// data, which needs external linkage.

struct DeviceContextWrapper
{
    mpcvd::DeviceContext *context; ///< Owned; deleted when the WDFDEVICE is
};
WDF_DECLARE_OBJECT_CONTEXT_TYPE(DeviceContextWrapper);

struct AdapterContextWrapper
{
    mpcvd::DeviceContext *context; ///< Not owned
};
WDF_DECLARE_OBJECT_CONTEXT_TYPE(AdapterContextWrapper);

struct MonitorContextWrapper
{
    mpcvd::MonitorContext *context; ///< Owned; deleted when the monitor is
};
WDF_DECLARE_OBJECT_CONTEXT_TYPE(MonitorContextWrapper);

namespace
{

/// The refresh rate the virtual monitor offers.
const DWORD kRefreshRate = 60;

//------------------------------------------------------------------------------
// Modes

void fillSignalInfo(DISPLAYCONFIG_VIDEO_SIGNAL_INFO &info, DWORD width, DWORD height)
{
    info.totalSize.cx = info.activeSize.cx = width;
    info.totalSize.cy = info.activeSize.cy = height;
    info.AdditionalSignalInfo.vSyncFreqDivider = 1;
    info.AdditionalSignalInfo.videoStandard = 255;
    info.vSyncFreq.Numerator = kRefreshRate;
    info.vSyncFreq.Denominator = 1;
    info.hSyncFreq.Numerator = kRefreshRate * height;
    info.hSyncFreq.Denominator = 1;
    info.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
    info.pixelRate = (UINT64) kRefreshRate * width * height;
}

IDDCX_MONITOR_MODE monitorMode(DWORD width, DWORD height, IDDCX_MONITOR_MODE_ORIGIN origin)
{
    IDDCX_MONITOR_MODE mode = {};
    mode.Size = sizeof(mode);
    mode.Origin = origin;
    fillSignalInfo(mode.MonitorVideoSignalInfo, width, height);
    return mode;
}

IDDCX_TARGET_MODE targetMode(DWORD width, DWORD height)
{
    IDDCX_TARGET_MODE mode = {};
    mode.Size = sizeof(mode);
    fillSignalInfo(mode.TargetVideoSignalInfo.targetVideoSignalInfo, width, height);
    return mode;
}

//------------------------------------------------------------------------------
// IddCx callbacks

NTSTATUS deviceD0Entry(WDFDEVICE device, WDF_POWER_DEVICE_STATE previousState)
{
    UNREFERENCED_PARAMETER(previousState);
    WdfObjectGet_DeviceContextWrapper(device)->context->initAdapter();
    return STATUS_SUCCESS;
}

NTSTATUS adapterInitFinished(IDDCX_ADAPTER adapter, const IDARG_IN_ADAPTER_INIT_FINISHED *args)
{
    // The context is set just after IddCxAdapterInitAsync returns (as in
    // Microsoft's sample); it is normally there before this is called.
    mpcvd::DeviceContext *context = WdfObjectGet_AdapterContextWrapper(adapter)->context;
    if (context && NT_SUCCESS(args->AdapterInitStatus))
        context->adapterInitFinished(adapter);
    return STATUS_SUCCESS;
}

NTSTATUS adapterCommitModes(IDDCX_ADAPTER adapter, const IDARG_IN_COMMITMODES *args)
{
    UNREFERENCED_PARAMETER(adapter);
    UNREFERENCED_PARAMETER(args);
    // Nothing to program: the monitor is virtual.
    return STATUS_SUCCESS;
}

/// Our monitors always have an EDID (built by mpcvd_build_edid); offer the
/// single mode it describes.
NTSTATUS parseMonitorDescription(const IDARG_IN_PARSEMONITORDESCRIPTION *in,
                                 IDARG_OUT_PARSEMONITORDESCRIPTION *out)
{
    uint32_t width = 0, height = 0;
    if (in->MonitorDescription.Type != IDDCX_MONITOR_DESCRIPTION_TYPE_EDID
        || !mpcvd_parse_edid_size((const uint8_t *) in->MonitorDescription.pData,
                                  in->MonitorDescription.DataSize,
                                  &width,
                                  &height))
        return STATUS_INVALID_PARAMETER;

    out->MonitorModeBufferOutputCount = 1;
    if (in->MonitorModeBufferInputCount == 0)
        return STATUS_SUCCESS; // The OS is asking how many modes there are
    if (in->MonitorModeBufferInputCount < 1)
        return STATUS_BUFFER_TOO_SMALL;

    in->pMonitorModes[0] = monitorMode(width, height, IDDCX_MONITOR_MODE_ORIGIN_MONITORDESCRIPTOR);
    out->PreferredMonitorModeIdx = 0;
    return STATUS_SUCCESS;
}

/// Only called for monitors without a description, which we never create.
NTSTATUS monitorGetDefaultModes(IDDCX_MONITOR monitor,
                                const IDARG_IN_GETDEFAULTDESCRIPTIONMODES *in,
                                IDARG_OUT_GETDEFAULTDESCRIPTIONMODES *out)
{
    UNREFERENCED_PARAMETER(monitor);
    UNREFERENCED_PARAMETER(in);
    UNREFERENCED_PARAMETER(out);
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS monitorQueryModes(IDDCX_MONITOR monitor,
                           const IDARG_IN_QUERYTARGETMODES *in,
                           IDARG_OUT_QUERYTARGETMODES *out)
{
    const mpcvd::MonitorContext *context = WdfObjectGet_MonitorContextWrapper(monitor)->context;
    if (!context)
        return STATUS_INVALID_DEVICE_STATE;

    out->TargetModeBufferOutputCount = 1;
    if (in->TargetModeBufferInputCount >= 1)
        in->pTargetModes[0] = targetMode(context->width, context->height);
    return STATUS_SUCCESS;
}

NTSTATUS monitorAssignSwapChain(IDDCX_MONITOR monitor, const IDARG_IN_SETSWAPCHAIN *in)
{
    mpcvd::MonitorContext *context = WdfObjectGet_MonitorContextWrapper(monitor)->context;
    if (!context)
        return STATUS_INVALID_DEVICE_STATE;
    context->assignSwapChain(in->hSwapChain, in->RenderAdapterLuid, in->hNextSurfaceAvailable);
    return STATUS_SUCCESS;
}

NTSTATUS monitorUnassignSwapChain(IDDCX_MONITOR monitor)
{
    mpcvd::MonitorContext *context = WdfObjectGet_MonitorContextWrapper(monitor)->context;
    if (context)
        context->unassignSwapChain();
    return STATUS_SUCCESS;
}

void deviceIoControl(WDFDEVICE device,
                     WDFREQUEST request,
                     size_t outputLength,
                     size_t inputLength,
                     ULONG code)
{
    UNREFERENCED_PARAMETER(outputLength);
    UNREFERENCED_PARAMETER(inputLength);

    mpcvd::DeviceContext *context = WdfObjectGet_DeviceContextWrapper(device)->context;
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR information = 0;

    switch (code)
    {
        case IOCTL_MPCVD_GET_VERSION:
        {
            MpcvdVersion *version = nullptr;
            status = WdfRequestRetrieveOutputBuffer(request, sizeof(*version), (PVOID *) &version, nullptr);
            if (NT_SUCCESS(status))
            {
                version->protocol_version = MPCVD_PROTOCOL_VERSION;
                information = sizeof(*version);
            }
            break;
        }

        case IOCTL_MPCVD_ADD_MONITOR:
        {
            MpcvdAddMonitor *add = nullptr;
            status = WdfRequestRetrieveInputBuffer(request, sizeof(*add), (PVOID *) &add, nullptr);
            if (NT_SUCCESS(status))
                status = context->addMonitor(*add);
            break;
        }

        case IOCTL_MPCVD_REMOVE_MONITOR:
            context->removeMonitor();
            status = STATUS_SUCCESS;
            break;

        case IOCTL_MPCVD_PING:
            context->ping();
            status = STATUS_SUCCESS;
            break;

        default:
            break;
    }

    WdfRequestCompleteWithInformation(request, status, information);
}

NTSTATUS deviceAdd(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNREFERENCED_PARAMETER(driver);

    WDF_PNPPOWER_EVENT_CALLBACKS pnpPower;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpPower);
    pnpPower.EvtDeviceD0Entry = deviceD0Entry;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnpPower);

    IDD_CX_CLIENT_CONFIG config;
    IDD_CX_CLIENT_CONFIG_INIT(&config);
    config.EvtIddCxDeviceIoControl = deviceIoControl;
    config.EvtIddCxAdapterInitFinished = adapterInitFinished;
    config.EvtIddCxParseMonitorDescription = parseMonitorDescription;
    config.EvtIddCxMonitorGetDefaultDescriptionModes = monitorGetDefaultModes;
    config.EvtIddCxMonitorQueryTargetModes = monitorQueryModes;
    config.EvtIddCxAdapterCommitModes = adapterCommitModes;
    config.EvtIddCxMonitorAssignSwapChain = monitorAssignSwapChain;
    config.EvtIddCxMonitorUnassignSwapChain = monitorUnassignSwapChain;

    NTSTATUS status = IddCxDeviceInitConfig(init, &config);
    if (!NT_SUCCESS(status))
        return status;

    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, DeviceContextWrapper);
    attributes.EvtCleanupCallback = [](WDFOBJECT object) {
        DeviceContextWrapper *wrapper = WdfObjectGet_DeviceContextWrapper(object);
        delete wrapper->context;
        wrapper->context = nullptr;
    };

    WDFDEVICE device = nullptr;
    status = WdfDeviceCreate(&init, &attributes, &device);
    if (!NT_SUCCESS(status))
        return status;

    status = IddCxDeviceInitialize(device);
    if (!NT_SUCCESS(status))
        return status;

    status = WdfDeviceCreateDeviceInterface(device, &MPCVD_INTERFACE_GUID, nullptr);
    if (!NT_SUCCESS(status))
        return status;

    WdfObjectGet_DeviceContextWrapper(device)->context = new mpcvd::DeviceContext(device);
    return STATUS_SUCCESS;
}

} // namespace

extern "C" DRIVER_INITIALIZE DriverEntry;

extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT driverObject, PUNICODE_STRING registryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, deviceAdd);

    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);

    return WdfDriverCreate(driverObject, registryPath, &attributes, &config, WDF_NO_HANDLE);
}

namespace mpcvd
{

//------------------------------------------------------------------------------
// Direct3DDevice

Direct3DDevice::Direct3DDevice(LUID luid) : adapterLuid(luid) {}

HRESULT Direct3DDevice::init()
{
    HRESULT hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&dxgiFactory));
    if (FAILED(hr))
        return hr;

    hr = dxgiFactory->EnumAdapterByLuid(adapterLuid, IID_PPV_ARGS(&adapter));
    if (FAILED(hr))
        return hr;

    return D3D11CreateDevice(adapter.Get(),
                             D3D_DRIVER_TYPE_UNKNOWN,
                             nullptr,
                             D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                             nullptr,
                             0,
                             D3D11_SDK_VERSION,
                             &device,
                             nullptr,
                             &deviceContext);
}

//------------------------------------------------------------------------------
// SwapChainProcessor

SwapChainProcessor::SwapChainProcessor(IDDCX_SWAPCHAIN swapChain,
                                       std::shared_ptr<Direct3DDevice> device,
                                       HANDLE newFrameEvent)
    : m_swapChain(swapChain), m_device(std::move(device)), m_newFrameEvent(newFrameEvent)
{
    m_terminateEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    m_thread = CreateThread(nullptr, 0, threadProc, this, 0, nullptr);
}

SwapChainProcessor::~SwapChainProcessor()
{
    SetEvent(m_terminateEvent);
    if (m_thread)
    {
        WaitForSingleObject(m_thread, INFINITE);
        CloseHandle(m_thread);
    }
    CloseHandle(m_terminateEvent);
}

DWORD CALLBACK SwapChainProcessor::threadProc(LPVOID argument)
{
    static_cast<SwapChainProcessor *>(argument)->run();
    return 0;
}

void SwapChainProcessor::run()
{
    // Tell the scheduler that this is a display-pipeline thread.
    DWORD taskIndex = 0;
    HANDLE task = AvSetMmThreadCharacteristicsW(L"Distribution", &taskIndex);

    runCore();

    // The swap chain must be deleted when processing ends, so that the OS
    // creates a new one if it wants to keep presenting.
    WdfObjectDelete((WDFOBJECT) m_swapChain);
    m_swapChain = nullptr;

    if (task)
        AvRevertMmThreadCharacteristics(task);
}

void SwapChainProcessor::runCore()
{
    ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(m_device->device.As(&dxgiDevice)))
        return;

    IDARG_IN_SWAPCHAINSETDEVICE setDevice = {};
    setDevice.pDevice = dxgiDevice.Get();
    if (FAILED(IddCxSwapChainSetDevice(m_swapChain, &setDevice)))
        return;

    for (;;)
    {
        IDARG_OUT_RELEASEANDACQUIREBUFFER buffer = {};
        const HRESULT hr = IddCxSwapChainReleaseAndAcquireBuffer(m_swapChain, &buffer);

        if (hr == E_PENDING)
        {
            HANDLE handles[] = {m_newFrameEvent, m_terminateEvent};
            const DWORD wait = WaitForMultipleObjects(ARRAYSIZE(handles), handles, FALSE, 16);
            if (wait == WAIT_OBJECT_0 || wait == WAIT_TIMEOUT)
                continue;
            break; // Terminated, or the wait failed
        }

        if (FAILED(hr))
            break; // The swap chain was abandoned (e.g. a mode change)

        // We do not need the pixels: the app captures the monitor with Desktop
        // Duplication. Release the surface reference IddCx gave us.
        ComPtr<IDXGIResource> surface;
        surface.Attach(buffer.MetaData.pSurface);
        surface.Reset();

        if (FAILED(IddCxSwapChainFinishedProcessingFrame(m_swapChain)))
            break;
    }
}

//------------------------------------------------------------------------------
// MonitorContext

MonitorContext::MonitorContext(IDDCX_MONITOR monitorObject, uint32_t w, uint32_t h)
    : monitor(monitorObject), width(w), height(h)
{
}

MonitorContext::~MonitorContext()
{
    m_processor.reset();
}

void MonitorContext::assignSwapChain(IDDCX_SWAPCHAIN swapChain, LUID renderAdapter, HANDLE newFrameEvent)
{
    m_processor.reset();

    auto device = std::make_shared<Direct3DDevice>(renderAdapter);
    if (FAILED(device->init()))
    {
        // Deleting the swap chain makes the OS try again, possibly on another adapter.
        WdfObjectDelete((WDFOBJECT) swapChain);
        return;
    }

    m_processor = std::make_unique<SwapChainProcessor>(swapChain, std::move(device), newFrameEvent);
}

void MonitorContext::unassignSwapChain()
{
    m_processor.reset();
}

//------------------------------------------------------------------------------
// DeviceContext

DeviceContext::DeviceContext(WDFDEVICE device) : m_device(device)
{
    m_watchdog = std::thread([this] { watchdog(); });
}

DeviceContext::~DeviceContext()
{
    m_stopWatchdog = true;
    if (m_watchdog.joinable())
        m_watchdog.join();
}

void DeviceContext::initAdapter()
{
    IDDCX_ADAPTER_CAPS caps = {};
    caps.Size = sizeof(caps);
    caps.MaxMonitorsSupported = 1;

    IDDCX_ENDPOINT_VERSION version = {};
    version.Size = sizeof(version);
    version.MajorVer = 1;

    caps.EndPointDiagnostics.Size = sizeof(caps.EndPointDiagnostics);
    caps.EndPointDiagnostics.GammaSupport = IDDCX_FEATURE_IMPLEMENTATION_NONE;
    caps.EndPointDiagnostics.TransmissionType = IDDCX_TRANSMISSION_TYPE_WIRED_OTHER;
    caps.EndPointDiagnostics.pEndPointFriendlyName = L"MPC Virtual Display";
    caps.EndPointDiagnostics.pEndPointManufacturerName = L"inMusic Brands";
    caps.EndPointDiagnostics.pEndPointModelName = L"MPC Virtual Display";
    caps.EndPointDiagnostics.pFirmwareVersion = &version;
    caps.EndPointDiagnostics.pHardwareVersion = &version;

    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, AdapterContextWrapper);

    IDARG_IN_ADAPTER_INIT in = {};
    in.WdfDevice = m_device;
    in.pCaps = &caps;
    in.ObjectAttributes = &attributes;

    IDARG_OUT_ADAPTER_INIT out = {};
    if (NT_SUCCESS(IddCxAdapterInitAsync(&in, &out)))
    {
        std::lock_guard<std::mutex> lock(m_lock);
        m_adapter = out.AdapterObject;
        WdfObjectGet_AdapterContextWrapper(out.AdapterObject)->context = this;
    }
}

void DeviceContext::adapterInitFinished(IDDCX_ADAPTER adapter)
{
    std::lock_guard<std::mutex> lock(m_lock);
    m_adapter = adapter;
    m_adapterReady = true;
}

NTSTATUS DeviceContext::addMonitor(const MpcvdAddMonitor &request)
{
    if (request.struct_size < sizeof(MpcvdAddMonitor) || request.width < 320 || request.height < 200
        || request.width > 7680 || request.height > 4320)
        return STATUS_INVALID_PARAMETER;

    removeMonitor();

    std::lock_guard<std::mutex> lock(m_lock);
    if (!m_adapterReady)
        return STATUS_DEVICE_NOT_READY;

    char name[14] = {};
    memcpy(name, request.name, sizeof(name) - 1);

    uint8_t edid[MPCVD_EDID_SIZE];
    mpcvd_build_edid(edid, request.width, request.height, request.serial, name);

    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, MonitorContextWrapper);
    attributes.EvtCleanupCallback = [](WDFOBJECT object) {
        MonitorContextWrapper *wrapper = WdfObjectGet_MonitorContextWrapper(object);
        delete wrapper->context;
        wrapper->context = nullptr;
    };

    IDDCX_MONITOR_INFO info = {};
    info.Size = sizeof(info);
    info.MonitorType = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_WIRED;
    info.ConnectorIndex = 0;
    info.MonitorDescription.Size = sizeof(info.MonitorDescription);
    info.MonitorDescription.Type = IDDCX_MONITOR_DESCRIPTION_TYPE_EDID;
    info.MonitorDescription.DataSize = sizeof(edid);
    info.MonitorDescription.pData = edid;
    // A stable container id per device serial, so Windows treats a reconnected
    // MPC as the same monitor.
    info.MonitorContainerId = MPCVD_INTERFACE_GUID;
    info.MonitorContainerId.Data1 ^= request.serial;

    IDARG_IN_MONITORCREATE in = {};
    in.ObjectAttributes = &attributes;
    in.pMonitorInfo = &info;

    IDARG_OUT_MONITORCREATE out = {};
    NTSTATUS status = IddCxMonitorCreate(m_adapter, &in, &out);
    if (!NT_SUCCESS(status))
        return status;

    // The context must exist before arrival: arrival queries the modes.
    WdfObjectGet_MonitorContextWrapper(out.MonitorObject)->context =
        new MonitorContext(out.MonitorObject, request.width, request.height);

    IDARG_OUT_MONITORARRIVAL arrival = {};
    status = IddCxMonitorArrival(out.MonitorObject, &arrival);
    if (!NT_SUCCESS(status))
    {
        WdfObjectDelete((WDFOBJECT) out.MonitorObject);
        return status;
    }

    m_monitor = out.MonitorObject;
    m_lastPing = GetTickCount64();
    return STATUS_SUCCESS;
}

void DeviceContext::removeMonitor()
{
    std::lock_guard<std::mutex> lock(m_lock);
    if (!m_monitor)
        return;
    IddCxMonitorDeparture(m_monitor);
    m_monitor = nullptr;
}

void DeviceContext::ping()
{
    m_lastPing = GetTickCount64();
}

void DeviceContext::watchdog()
{
    while (!m_stopWatchdog)
    {
        Sleep(250);

        bool hasMonitor;
        {
            std::lock_guard<std::mutex> lock(m_lock);
            hasMonitor = m_monitor != nullptr;
        }

        // The app has gone (crashed, or killed): take the monitor away so that
        // windows do not get stranded on a screen nobody can see.
        if (hasMonitor && GetTickCount64() - m_lastPing > MPCVD_PING_TIMEOUT_MS)
            removeMonitor();
    }
}

} // namespace mpcvd
