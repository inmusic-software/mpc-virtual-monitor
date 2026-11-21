//==============================================================================
// main.cpp
// Copyright 2026 inMusic Brands. All rights reserved.
//==============================================================================
//
// MPC Virtual Display for Windows: a notification-area (tray) app that makes
// an attached MPC (or other Remote Screen SDK device, in controller mode)
// appear as an extra Windows display, with its touchscreen as a Windows
// touchscreen on it.
//
//   MpcVirtualDisplay.exe                    the tray app
//   MpcVirtualDisplay.exe --install-driver   (elevated) installs driver\MpcVirtualDisplay.inf
//   MpcVirtualDisplay.exe --uninstall-driver (elevated) removes the driver
//
// The tray menu runs the last two through a UAC prompt. The installer runs them
// with --quiet added (no message box); the exit code is 0 for success, 3010
// (ERROR_SUCCESS_REBOOT_REQUIRED) for success that needs a restart, else 1.

#include "DisplayDriver.h"
#include "ScreenLink.h"

#include <inmusic/remote_screen.h>

#include <windows.h>

#include <shellapi.h>

#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace
{

const wchar_t kAppName[] = L"MPC Virtual Display";
const wchar_t kWindowClass[] = L"MpcVirtualDisplayTray";
const wchar_t kInstanceMutex[] = L"Local\\MpcVirtualDisplay.SingleInstance";

constexpr UINT kTrayMessage = WM_APP + 10;
constexpr UINT kDriverToolFinished = WM_APP + 11; ///< wParam: exit code
constexpr UINT_PTR kTouchTimer = 1;
constexpr UINT kTrayId = 1;

enum MenuId : UINT
{
    kMenuTouch = 100,
    kMenuArrange,
    kMenuStandalone,
    kMenuInstallDriver,
    kMenuUninstallDriver,
    kMenuQuit,
};

std::unique_ptr<ScreenLink> g_link;
UINT g_taskbarCreated = 0;
bool g_driverToolRunning = false;

std::wstring exePath()
{
    std::vector<wchar_t> buffer(MAX_PATH);
    for (;;)
    {
        const DWORD n = GetModuleFileNameW(nullptr, buffer.data(), (DWORD) buffer.size());
        if (n < buffer.size())
            return std::wstring(buffer.data(), n);
        buffer.resize(buffer.size() * 2);
    }
}

std::wstring exeDirectory()
{
    const std::wstring path = exePath();
    return path.substr(0, path.find_last_of(L"\\/"));
}

std::wstring widen(const char *text)
{
    const int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    std::wstring result(n > 0 ? n - 1 : 0, L'\0');
    if (n > 0)
        MultiByteToWideChar(CP_UTF8, 0, text, -1, result.data(), n);
    return result;
}

//------------------------------------------------------------------------------
// Tray icon

/// A small display glyph, drawn at the size the notification area wants.
HICON createTrayIcon()
{
    const int s = GetSystemMetrics(SM_CXSMICON);
    std::vector<uint32_t> pixels((size_t) s * s, 0);

    auto fill = [&](int x0, int y0, int x1, int y1, uint32_t argb) {
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x)
                if (x >= 0 && y >= 0 && x < s && y < s)
                    pixels[(size_t) y * s + x] = argb;
    };

    const int t = s >= 24 ? 2 : 1; // Outline thickness
    const int screenBottom = s * 11 / 16;
    fill(0, s / 8, s, screenBottom, 0xff202020);                       // Bezel
    fill(t, s / 8 + t, s - t, screenBottom - t, 0xff3a7bd5);           // Screen
    fill(s / 2 - t, screenBottom, s / 2 + t, s - 2 * t, 0xff202020);   // Neck
    fill(s / 4, s - 2 * t, s - s / 4, s, 0xff202020);                  // Foot

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = s;
    bmi.bmiHeader.biHeight = -s; // Top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = nullptr;
    HDC dc = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, dc);
    if (!color)
        return LoadIconW(nullptr, IDI_APPLICATION);
    memcpy(bits, pixels.data(), pixels.size() * 4);

    HBITMAP mask = CreateBitmap(s, s, 1, 1, nullptr);
    ICONINFO info = {};
    info.fIcon = TRUE;
    info.hbmColor = color;
    info.hbmMask = mask;
    HICON icon = CreateIconIndirect(&info);
    DeleteObject(color);
    DeleteObject(mask);
    return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}

HICON g_icon = nullptr;

void updateTray(HWND window, DWORD action)
{
    NOTIFYICONDATAW data = {};
    data.cbSize = sizeof(data);
    data.hWnd = window;
    data.uID = kTrayId;
    data.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE | NIF_SHOWTIP;
    data.uCallbackMessage = kTrayMessage;
    data.hIcon = g_icon;

    std::wstring tip = kAppName;
    if (g_link)
        tip += L"\n" + g_link->status();
    wcsncpy_s(data.szTip, tip.c_str(), _TRUNCATE);

    Shell_NotifyIconW(action, &data);
    if (action == NIM_ADD)
    {
        data.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &data);
    }
}

void removeTray(HWND window)
{
    NOTIFYICONDATAW data = {};
    data.cbSize = sizeof(data);
    data.hWnd = window;
    data.uID = kTrayId;
    Shell_NotifyIconW(NIM_DELETE, &data);
}

//------------------------------------------------------------------------------
// Menu

void showMenu(HWND window, POINT where)
{
    HMENU menu = CreatePopupMenu();

    std::wstring status = g_link ? g_link->status() : L"Starting...";
    if (status.size() > 80)
        status = status.substr(0, 77) + L"...";
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, status.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    AppendMenuW(menu, MF_STRING | (g_link && g_link->touchEnabled() ? MF_CHECKED : 0), kMenuTouch,
                L"Touchscreen Input");
    AppendMenuW(menu, MF_STRING, kMenuArrange, L"Arrange Displays...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    const std::wstring device = g_link ? g_link->connectedDeviceName() : std::wstring();
    AppendMenuW(menu, MF_STRING | (device.empty() ? MF_GRAYED : 0), kMenuStandalone,
                device.empty() ? L"Switch to Standalone Mode"
                               : (L"Switch " + device + L" to Standalone Mode").c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    const UINT toolFlags = g_driverToolRunning ? MF_GRAYED : 0;
    if (DisplayDriver::isInstalled())
    {
        AppendMenuW(menu, MF_STRING | toolFlags, kMenuInstallDriver, L"Reinstall Display Driver...");
        AppendMenuW(menu, MF_STRING | toolFlags, kMenuUninstallDriver, L"Uninstall Display Driver...");
    }
    else
    {
        AppendMenuW(menu, MF_STRING | toolFlags, kMenuInstallDriver, L"Install Display Driver...");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    const std::wstring about = L"Remote Screen SDK " + widen(irs_get_version_string());
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, about.c_str());
    AppendMenuW(menu, MF_STRING, kMenuQuit, L"Quit MPC Virtual Display");

    // Without this, the menu does not close when the user clicks elsewhere.
    SetForegroundWindow(window);
    TrackPopupMenuEx(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, where.x, where.y, window, nullptr);
    PostMessageW(window, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

/// Runs this exe elevated with `argument` (UAC prompt), and posts
/// kDriverToolFinished when it exits.
void runDriverTool(HWND window, const wchar_t *argument)
{
    const std::wstring exe = exePath();

    SHELLEXECUTEINFOW info = {};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS;
    info.hwnd = window;
    info.lpVerb = L"runas";
    info.lpFile = exe.c_str();
    info.lpParameters = argument;
    info.nShow = SW_SHOWNORMAL;

    // Windows cannot replace or remove the driver while we hold it open.
    g_link->releaseDriver();

    if (!ShellExecuteExW(&info) || !info.hProcess)
    {
        g_link->driverChanged(); // Cancelled at the UAC prompt: carry on as before
        return;
    }

    g_driverToolRunning = true;
    std::thread([window, process = info.hProcess] {
        WaitForSingleObject(process, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(process, &code);
        CloseHandle(process);
        PostMessageW(window, kDriverToolFinished, code, 0);
    }).detach();
}

void onCommand(HWND window, UINT id)
{
    switch (id)
    {
        case kMenuTouch:
            g_link->setTouchEnabled(!g_link->touchEnabled());
            break;

        case kMenuArrange:
            ShellExecuteW(nullptr, L"open", L"ms-settings:display", nullptr, nullptr, SW_SHOWNORMAL);
            break;

        case kMenuStandalone:
        {
            std::wstring error;
            if (!g_link->restartStandalone(error))
                MessageBoxW(window, error.c_str(), L"Could not switch to standalone mode", MB_ICONWARNING);
            break;
        }

        case kMenuInstallDriver:
            runDriverTool(window, L"--install-driver");
            break;

        case kMenuUninstallDriver:
            runDriverTool(window, L"--uninstall-driver");
            break;

        case kMenuQuit:
            DestroyWindow(window);
            break;

        default:
            break;
    }
}

//------------------------------------------------------------------------------
// Window

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (g_link && g_link->handleMessage(message, wParam, lParam))
        return 0;

    if (message == g_taskbarCreated && g_taskbarCreated)
    {
        updateTray(window, NIM_ADD); // Explorer restarted
        return 0;
    }

    switch (message)
    {
        case kTrayMessage:
            switch (LOWORD(lParam))
            {
                case WM_CONTEXTMENU:
                case NIN_SELECT:
                case NIN_KEYSELECT:
                    showMenu(window, POINT{(short) LOWORD(wParam), (short) HIWORD(wParam)});
                    break;
                default:
                    break;
            }
            return 0;

        case WM_COMMAND:
            onCommand(window, LOWORD(wParam));
            return 0;

        case WM_TIMER:
            if (wParam == kTouchTimer && g_link && g_link->hasTouches())
                g_link->refreshTouches();
            return 0;

        case kDriverToolFinished:
            g_driverToolRunning = false;
            if (g_link)
                g_link->driverChanged();
            return 0;

        case WM_DESTROY:
            KillTimer(window, kTouchTimer);
            removeTray(window);
            if (g_link)
                g_link->stop();
            PostQuitMessage(0);
            return 0;

        default:
            return DefWindowProcW(window, message, wParam, lParam);
    }
}

//------------------------------------------------------------------------------

int runDriverCommand(const std::wstring &command, bool quiet)
{
    std::wstring message;
    int code;
    if (command == L"--install-driver")
        code = DisplayDriver::install(exeDirectory() + L"\\driver\\MpcVirtualDisplay.inf", message);
    else
        code = DisplayDriver::uninstall(message);

    if (!quiet)
        MessageBoxW(nullptr, message.c_str(), kAppName, code == 1 ? MB_ICONERROR : MB_ICONINFORMATION);
    return code;
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    // Physical pixels everywhere (touch coordinates, display rectangles). The
    // manifest says the same; this covers a build without it.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const std::wstring command = argc > 1 ? argv[1] : L"";
    const bool quiet = argc > 2 && std::wstring(argv[2]) == L"--quiet";
    LocalFree(argv);
    if (command == L"--install-driver" || command == L"--uninstall-driver")
        return runDriverCommand(command, quiet);

    HANDLE mutex = CreateMutexW(nullptr, TRUE, kInstanceMutex);
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        MessageBoxW(nullptr, L"MPC Virtual Display is already running. Its icon is in the "
                             L"notification area of the taskbar.",
                    kAppName, MB_ICONINFORMATION);
        return 0;
    }

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = windowProc;
    wc.hInstance = instance;
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);

    // A hidden top-level window (not message-only, so that it receives the
    // TaskbarCreated broadcast).
    HWND window = CreateWindowExW(0, kWindowClass, kAppName, WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr,
                                  instance, nullptr);
    if (!window)
        return 1;

    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    g_icon = createTrayIcon();

    g_link = std::make_unique<ScreenLink>(window);
    g_link->statusChanged = [window] { updateTray(window, NIM_MODIFY); };
    updateTray(window, NIM_ADD);

    std::wstring error;
    if (!g_link->start(error))
    {
        MessageBoxW(nullptr, error.c_str(), L"MPC Virtual Display cannot start", MB_ICONERROR);
        removeTray(window);
        return 1;
    }

    SetTimer(window, kTouchTimer, 50, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_link.reset();
    DestroyIcon(g_icon);
    if (mutex)
        CloseHandle(mutex);
    return 0;
}
