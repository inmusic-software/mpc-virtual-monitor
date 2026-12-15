//==============================================================================
// Capture.cpp
// Copyright 2026 inMusic Brands
// SPDX-License-Identifier: GPL-3.0-or-later
//==============================================================================

#include "Capture.h"

#include "DisplayDriver.h"

#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{

/// More dirty rectangles than this are merged into one full-screen update.
constexpr size_t kMaxDirtyRects = 32;
/// Send rate. The device decodes each frame, so more is not better.
constexpr ULONGLONG kFrameIntervalMs = 1000 / 30;
/// How long AcquireNextFrame waits; also how often pending changes are retried.
constexpr UINT kAcquireTimeoutMs = 16;
/// How often to look for the monitor (and retry Desktop Duplication) while it
/// is not available.
constexpr DWORD kSetupRetryMs = 250;

bool isEmpty(const irs_rect &r)
{
    return r.width <= 0 || r.height <= 0;
}

irs_rect clip(irs_rect r, int width, int height)
{
    const int x0 = std::max(0, r.x), y0 = std::max(0, r.y);
    const int x1 = std::min(width, r.x + r.width), y1 = std::min(height, r.y + r.height);
    return {x0, y0, x1 - x0, y1 - y0};
}

struct Cursor
{
    bool visible = false;
    POINT position = {};
    DXGI_OUTDUPL_POINTER_SHAPE_INFO info = {};
    std::vector<uint8_t> shape;

    irs_rect rect() const
    {
        if (!visible || shape.empty())
            return {0, 0, 0, 0};
        const int height = info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME ? (int) info.Height / 2
                                                                                   : (int) info.Height;
        return {position.x, position.y, (int) info.Width, height};
    }

    /// Draws the cursor into a BGRA buffer of width x height.
    void draw(uint8_t *pixels, int width, int height) const
    {
        const irs_rect r = rect();
        if (isEmpty(r))
            return;

        const int rowBytes = width * 4;
        for (int y = 0; y < r.height; ++y)
        {
            const int py = r.y + y;
            if (py < 0 || py >= height)
                continue;
            for (int x = 0; x < r.width; ++x)
            {
                const int px = r.x + x;
                if (px < 0 || px >= width)
                    continue;

                uint32_t *dst = (uint32_t *) (pixels + py * rowBytes + px * 4);

                switch (info.Type)
                {
                    case DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME:
                    {
                        // An AND mask over an XOR mask, 1 bit per pixel.
                        const uint8_t bit = (uint8_t) (0x80 >> (x % 8));
                        const bool andBit = shape[y * info.Pitch + x / 8] & bit;
                        const bool xorBit = shape[(y + r.height) * info.Pitch + x / 8] & bit;
                        *dst = ((*dst & (andBit ? 0xffffffffu : 0xff000000u)) ^ (xorBit ? 0x00ffffffu : 0))
                             | 0xff000000u;
                        break;
                    }

                    case DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR:
                    {
                        // Straight (non-premultiplied) alpha.
                        const uint32_t src = *(const uint32_t *) &shape[y * info.Pitch + x * 4];
                        const uint32_t a = src >> 24;
                        if (a == 0)
                            break;
                        uint32_t out = 0xff000000u;
                        for (int shift = 0; shift < 24; shift += 8)
                        {
                            const uint32_t s = (src >> shift) & 0xff, d = (*dst >> shift) & 0xff;
                            out |= ((s * a + d * (255 - a) + 127) / 255) << shift;
                        }
                        *dst = out;
                        break;
                    }

                    case DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR:
                    {
                        // Alpha 0: replace; alpha 0xff: XOR with the screen.
                        const uint32_t src = *(const uint32_t *) &shape[y * info.Pitch + x * 4];
                        *dst = ((src >> 24) ? (*dst ^ (src & 0x00ffffffu)) : (src & 0x00ffffffu)) | 0xff000000u;
                        break;
                    }

                    default:
                        break;
                }
            }
        }
    }
};

} // namespace

/// Everything the capture thread owns.
struct Capture::State
{
    int width = 0, height = 0; ///< The device screen

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> duplication;
    ComPtr<ID3D11Texture2D> staging;
    int desktopWidth = 0, desktopHeight = 0;
    bool haveImage = false; ///< Since the duplication was set up

    std::vector<uint8_t> desktop; ///< The monitor's pixels, BGRA, device size
    std::vector<uint8_t> frame;   ///< desktop + cursor, as sent
    std::vector<irs_rect> dirty;  ///< Changed since the last frame sent
    bool fullFrameNeeded = true;

    Cursor cursor;
    bool cursorChanged = false;
    irs_rect sentCursorRect = {0, 0, 0, 0};

    ULONGLONG lastSend = 0;
    std::wstring status;

    void addDirty(irs_rect r)
    {
        r = clip(r, width, height);
        if (isEmpty(r))
            return;
        if (dirty.size() == kMaxDirtyRects)
            fullFrameNeeded = true;
        else
            dirty.push_back(r);
    }

    void releaseDuplication()
    {
        duplication.Reset();
        staging.Reset();
        context.Reset();
        device.Reset();
    }

    /// Finds the virtual monitor's DXGI output and starts duplicating it.
    bool setUp(std::wstring &why)
    {
        VirtualMonitor monitor;
        if (!DisplayDriver::findMonitor(monitor))
        {
            why = L"Waiting for Windows to show the virtual display";
            return false;
        }

        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        {
            why = L"DXGI is not available";
            return false;
        }

        ComPtr<IDXGIAdapter1> adapter;
        ComPtr<IDXGIOutput> output;
        for (UINT a = 0; !output && factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a)
        {
            ComPtr<IDXGIOutput> candidate;
            for (UINT o = 0; adapter->EnumOutputs(o, &candidate) != DXGI_ERROR_NOT_FOUND; ++o)
            {
                DXGI_OUTPUT_DESC desc;
                if (SUCCEEDED(candidate->GetDesc(&desc)) && monitor.gdiName == desc.DeviceName)
                {
                    output = candidate;
                    break;
                }
            }
            if (!output)
                adapter.Reset();
        }
        if (!output)
        {
            why = L"Waiting for Windows to show the virtual display";
            return false;
        }

        if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                     D3D11_SDK_VERSION, &device, nullptr, &context)))
        {
            why = L"Could not create a Direct3D device for capture";
            return false;
        }

        HRESULT hr;
        ComPtr<IDXGIOutput5> output5;
        if (SUCCEEDED(output.As(&output5)))
        {
            const DXGI_FORMAT formats[] = {DXGI_FORMAT_B8G8R8A8_UNORM};
            hr = output5->DuplicateOutput1(device.Get(), 0, ARRAYSIZE(formats), formats, &duplication);
        }
        else
        {
            ComPtr<IDXGIOutput1> output1;
            hr = output.As(&output1);
            if (SUCCEEDED(hr))
                hr = output1->DuplicateOutput(device.Get(), &duplication);
        }
        if (FAILED(hr))
        {
            releaseDuplication();
            why = hr == E_ACCESSDENIED ? L"Capture is paused while Windows shows a secure screen"
                                       : L"Desktop capture is not available right now";
            return false;
        }

        DXGI_OUTDUPL_DESC desc;
        duplication->GetDesc(&desc);
        if (desc.ModeDesc.Format != DXGI_FORMAT_B8G8R8A8_UNORM)
        {
            releaseDuplication();
            why = L"The virtual display uses an unsupported pixel format (is HDR on?)";
            return false;
        }

        desktopWidth = (int) desc.ModeDesc.Width;
        desktopHeight = (int) desc.ModeDesc.Height;

        D3D11_TEXTURE2D_DESC staged = {};
        staged.Width = desc.ModeDesc.Width;
        staged.Height = desc.ModeDesc.Height;
        staged.MipLevels = 1;
        staged.ArraySize = 1;
        staged.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        staged.SampleDesc.Count = 1;
        staged.Usage = D3D11_USAGE_STAGING;
        staged.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device->CreateTexture2D(&staged, nullptr, &staging)))
        {
            releaseDuplication();
            why = L"Could not create a capture texture";
            return false;
        }

        fullFrameNeeded = true;
        haveImage = false;
        cursor = Cursor();
        return true;
    }

    /// Takes in one frame from Desktop Duplication. Returns false if the
    /// duplication must be recreated.
    bool processFrame(IDXGIOutputDuplication *dup, const DXGI_OUTDUPL_FRAME_INFO &info, IDXGIResource *resource)
    {
        // The cursor (reported separately from the image).
        if (info.LastMouseUpdateTime.QuadPart != 0)
        {
            cursor.visible = info.PointerPosition.Visible != FALSE;
            cursor.position = info.PointerPosition.Position;
            cursorChanged = true;
        }
        if (info.PointerShapeBufferSize > 0)
        {
            cursor.shape.resize(info.PointerShapeBufferSize);
            UINT required = 0;
            if (FAILED(dup->GetFramePointerShape((UINT) cursor.shape.size(), cursor.shape.data(), &required,
                                                 &cursor.info)))
                cursor.shape.clear();
            cursorChanged = true;
        }

        if (info.LastPresentTime.QuadPart == 0)
            return true; // Only the cursor changed

        // Which regions changed.
        std::vector<irs_rect> changed;
        bool all = fullFrameNeeded || info.TotalMetadataBufferSize == 0;
        if (!all)
        {
            std::vector<uint8_t> buffer(info.TotalMetadataBufferSize);
            UINT used = 0;
            if (SUCCEEDED(dup->GetFrameMoveRects((UINT) buffer.size(), (DXGI_OUTDUPL_MOVE_RECT *) buffer.data(),
                                                 &used)))
            {
                const auto *moves = (const DXGI_OUTDUPL_MOVE_RECT *) buffer.data();
                for (UINT i = 0; i < used / sizeof(DXGI_OUTDUPL_MOVE_RECT); ++i)
                {
                    const RECT &d = moves[i].DestinationRect;
                    changed.push_back({d.left, d.top, d.right - d.left, d.bottom - d.top});
                }
            }
            else
                all = true;

            if (!all && SUCCEEDED(dup->GetFrameDirtyRects((UINT) buffer.size(), (RECT *) buffer.data(), &used)))
            {
                const RECT *rects = (const RECT *) buffer.data();
                for (UINT i = 0; i < used / sizeof(RECT); ++i)
                    changed.push_back({rects[i].left, rects[i].top, rects[i].right - rects[i].left,
                                       rects[i].bottom - rects[i].top});
            }
            else
                all = true;
        }

        // Copy the image to the CPU.
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(resource->QueryInterface(IID_PPV_ARGS(&texture))))
            return false;
        context->CopyResource(staging.Get(), texture.Get());

        D3D11_MAPPED_SUBRESOURCE mapped;
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
            return false;

        const int w = std::min(width, desktopWidth), h = std::min(height, desktopHeight);
        auto copyRect = [&](const irs_rect &r0) {
            const irs_rect r = clip(r0, w, h);
            for (int y = r.y; y < r.y + r.height; ++y)
                memcpy(&desktop[((size_t) y * width + r.x) * 4],
                       (const uint8_t *) mapped.pData + (size_t) y * mapped.RowPitch + (size_t) r.x * 4,
                       (size_t) r.width * 4);
        };

        if (all)
        {
            copyRect({0, 0, w, h});
            fullFrameNeeded = true;
        }
        else
        {
            for (const irs_rect &r : changed)
            {
                copyRect(r);
                addDirty(r);
            }
        }

        context->Unmap(staging.Get(), 0);
        haveImage = true;
        return true;
    }
};

//------------------------------------------------------------------------------

Capture::Capture()
{
    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

Capture::~Capture()
{
    stop();
    CloseHandle(m_stopEvent);
}

void Capture::start(irs_device *device, int width, int height)
{
    stop();
    m_device = device;
    m_width = width;
    m_height = height;
    ResetEvent(m_stopEvent);
    m_thread = std::thread([this] { run(); });
}

void Capture::stop()
{
    if (!m_thread.joinable())
        return;
    SetEvent(m_stopEvent);
    m_thread.join();
    m_device = nullptr;
}

void Capture::setConnected(bool connected)
{
    if (connected)
        m_reconnected = true; // The device needs a full frame after every (re)connection
    m_connected = connected;
}

void Capture::run()
{
    State s;
    s.width = m_width;
    s.height = m_height;
    s.desktop.assign((size_t) m_width * m_height * 4, 0);
    s.frame.resize(s.desktop.size());

    auto report = [&](const std::wstring &status) {
        if (status != s.status)
        {
            s.status = status;
            if (statusChanged)
                statusChanged(status);
        }
    };

    auto flush = [&] {
        if (m_reconnected.exchange(false))
            s.fullFrameNeeded = true;

        const irs_rect cursorRect = clip(s.cursor.rect(), s.width, s.height);
        const bool pending = s.fullFrameNeeded || !s.dirty.empty() || s.cursorChanged;
        if (!m_connected || !pending || !s.duplication || !s.haveImage)
            return;

        const ULONGLONG now = GetTickCount64();
        if (now - s.lastSend < kFrameIntervalMs || !irs_device_is_ready_for_frame(m_device))
            return;

        if (s.cursorChanged)
        {
            s.addDirty(s.sentCursorRect); // Where it was
            s.addDirty(cursorRect);       // Where it is
        }

        memcpy(s.frame.data(), s.desktop.data(), s.desktop.size());
        s.cursor.draw(s.frame.data(), s.width, s.height);

        const bool full = s.fullFrameNeeded;
        const irs_result result = irs_device_send_frame(m_device,
                                                        s.frame.data(),
                                                        (size_t) s.width * 4,
                                                        IRS_PIXEL_FORMAT_BGRA32,
                                                        full ? nullptr : s.dirty.data(),
                                                        full ? 0 : s.dirty.size());
        s.dirty.clear();
        s.cursorChanged = false;
        s.sentCursorRect = cursorRect;
        s.lastSend = now;
        s.fullFrameNeeded = result != IRS_OK; // Try again with everything
    };

    while (WaitForSingleObject(m_stopEvent, 0) == WAIT_TIMEOUT)
    {
        if (!s.duplication)
        {
            std::wstring why;
            if (!s.setUp(why))
            {
                report(why);
                WaitForSingleObject(m_stopEvent, kSetupRetryMs);
                continue;
            }
            report(L"");
        }

        DXGI_OUTDUPL_FRAME_INFO info;
        ComPtr<IDXGIResource> resource;
        const HRESULT hr = s.duplication->AcquireNextFrame(kAcquireTimeoutMs, &info, &resource);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT)
        {
            flush();
            continue;
        }
        if (FAILED(hr))
        {
            // DXGI_ERROR_ACCESS_LOST: a mode change, or a switch to a secure
            // desktop. Start again.
            s.releaseDuplication();
            continue;
        }

        const bool ok = s.processFrame(s.duplication.Get(), info, resource.Get());
        resource.Reset();
        s.duplication->ReleaseFrame();
        if (!ok)
        {
            s.releaseDuplication();
            continue;
        }

        flush();
    }
}
