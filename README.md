# MPC Virtual Display

A demo app, built on the inMusic Remote Screen SDK, that makes an attached MPC (or Force, or another
supported device) appear as **an extra display**, much like a DisplayLink monitor. Drag windows onto
it; touch the MPC's screen to use it.

There are two versions, one per platform, in one repository:

| | macOS | Windows |
| --- | --- | --- |
| Folder | [`macos/`](macos/) | [`windows/`](windows/) |
| App | Menu-bar app | Notification-area (tray) app |
| Virtual display | `CGVirtualDisplay` (private CoreGraphics API) | IddCx indirect display driver (public, documented) |
| Capture | ScreenCaptureKit | DXGI Desktop Duplication |
| Touch | Mouse events, with our own gestures | Real Windows touch input; Windows does the gestures |
| Needs | macOS 13+, Screen Recording and Accessibility permissions | Windows 10 1809+ (x64), a one-time driver install (administrator) |

Both use only the public SDK release (headers + library), exactly as an outside developer would.

## How it works

```
 Remote Screen SDK ──► device attached / connected / touches
        │
        ▼
 virtual display ────► the OS gains a display the size of the device screen, named after it
        │                (macOS: CGVirtualDisplay; Windows: our IddCx driver)
        ▼
 screen capture ─────► frames of that display, with the regions that changed
        │                (macOS: ScreenCaptureKit; Windows: Desktop Duplication)
        ▼
 irs_device_send_frame(BGRA32, dirty rects) ──► the MPC's screen

 MPC touches ──► macOS: mouse events (TouchMouse)   Windows: touch injection (TouchInjector)
```

* The virtual display appears when the device connects and disappears when it is unplugged.
* Only changed regions are sent. When the device is busy, changes are merged and sent as soon as it
  is ready, so the MPC never shows a backlog. Frames are sent at up to 30 per second.
* The mouse cursor is drawn into the frames, so a mouse moved onto the display is visible on the MPC.

Before starting either app: put the MPC in controller mode, connect it by USB, and quit the MPC
desktop software (only one app can drive the screen).

---

## macOS

### Build

```sh
macos/build.sh                                  # uses the newest SDK zip in ../builds/remote-screen-sdk-release/dist
macos/build.sh <path to SDK folder or zip>      # or a specific SDK
open "macos/build/MPC Virtual Display.app"
```

Universal (Apple silicon and Intel), macOS 13 or later. The app is signed with the first of these in
your keychain: *Developer ID Application: inMusic LLC*, then any *Apple Development* identity, else
ad-hoc. Set `CODESIGN_IDENTITY` to choose one (a name, its SHA-1, or `-` for ad-hoc).

macOS ties the permissions below to the signature. With a real identity they survive rebuilds. An
ad-hoc signature changes with every build, so macOS asks again each time, even though System
Settings still shows the permission switched on (for the previous build).

### First run

1. Launch the app. A display icon appears in the menu bar.
2. Grant **Screen Recording** (to capture the virtual display) and **Accessibility** (to turn
   touches into mouse events) in System Settings > Privacy & Security, then relaunch. If macOS
   keeps asking although the permission is on, the signature has changed (see *Build*): remove
   the app's entries (`tccutil reset ScreenCapture com.inmusicbrands.mpcvirtualdisplay`, and the
   same with `Accessibility`) and grant them again.
3. Use *Arrange Displays...* in the menu to position the new display relative to your others.

macOS shows its screen-recording indicator in the menu bar while the display is active. DisplayLink
Manager shows the same indicator, for the same reason.

### Touch

One finger presses and drags, a quick tap clicks (two quick taps double-click), two fingers scroll.
macOS has no public API for injecting real touch events, so touches become mouse events.

### Limitations

* **Private API.** macOS has no public API for creating a virtual display; Apple's DTS has said so
  ("No, not a public one ... There's an SPI that's relatively widely known and which several apps
  have built upon"). This app uses that SPI, CoreGraphics' `CGVirtualDisplay`, as DeskPad and
  BetterDisplay do. It cannot go in the Mac App Store, and a macOS update could break it. The app
  checks the classes exist before using them.
* **Mouse, not touch.** See above. There is no right-click gesture yet.

---

## Windows

### Pieces

* **`MpcVirtualDisplay.exe`**: the tray app. It runs as the signed-in user, without
  administrator rights.
* **The MPC Virtual Display driver** (`driver\MpcVirtualDisplay.inf` + `.dll` + `.cat`): an IddCx
  (Indirect Display) user-mode driver, the documented Windows mechanism for virtual and USB
  displays (DisplayLink uses the same one). The driver only makes the monitor exist: the app tells
  it to plug in a monitor of the device's size, and to unplug it again. The app pings it every
  second; if the pings stop (the app crashed or was killed), the driver unplugs the monitor after
  5 seconds so that windows are not left stranded on a screen nobody can see.

The protocol between them is in [`windows/shared/MpcVirtualDisplayProtocol.h`](windows/shared/MpcVirtualDisplayProtocol.h).

### Build

Needs Visual Studio 2022 (C++ desktop workload), the **Windows Driver Kit** (WDK, with its Visual
Studio extension), CMake 3.20+, **Inno Setup 6** (for the installer), and an SDK zip **with Windows
libraries** (a `-macos-only` SDK zip cannot build the Windows app). From a "x64 Native Tools Command Prompt for VS 2022":

```bat
powershell -ExecutionPolicy Bypass -File windows\build.ps1 -Sdk <path to SDK zip or folder>
```

The output, in `windows\build\dist`, is:

* `MPC-Virtual-Display-<version>-<commit>-Windows-Setup.exe`: the installer (see below).
* `MPC-Virtual-Display-<version>-<commit>-Windows.zip`: the same files, unpackaged:

```
MPC-Virtual-Display-Windows\
    MpcVirtualDisplay.exe
    inmusic_remote_screen.dll, libusb-1.0.dll     (from the SDK)
    driver\MpcVirtualDisplay.inf / .dll / .cat
    driver\MpcVirtualDisplayTest.cer              (test-signed builds only)
```

* `MPC-Virtual-Display-<version>-Driver.cab`: signed builds only; the driver package to submit
  to Microsoft (see *Driver signing*).

Options: `-CertThumbprint <sha1>` signs the app, driver and installer with a certificate from the
store (otherwise the driver is test-signed; see below), `-SignedDriver <zip>` packages a
Microsoft-signed driver instead of the one just built, `-Installer Yes|No` (by default the
installer is built if Inno Setup is installed), `-BuildNumber <n>`, `-Configuration Debug`,
`-SkipDriver` (app only, no WDK needed).

### Installer

[`windows/installer/MpcVirtualDisplay.iss`](windows/installer/MpcVirtualDisplay.iss) (Inno Setup).
It installs the app to `Program Files\Akai Pro\MPC Virtual Display`, adds a Start menu shortcut
(and, optionally, starts the app at sign-in), then installs the display driver by running
`MpcVirtualDisplay.exe --install-driver --quiet`, the same code as the tray menu's *Install Display
Driver...*. Uninstalling removes the driver first. Either may ask for a restart. In a test-signed
build it also offers to trust the test certificate; test signing itself must still be turned on by
hand (below).

### Driver signing

64-bit Windows only loads a driver that Microsoft has signed. That applies to every driver,
however it is signed by us. There are two ways to run it:

* **Development (test signing).** `build.ps1` signs the driver with a self-signed test certificate
  (it creates one once, in your user certificate store) and puts the `.cer` in the package. On
  the test PC, from an administrator prompt:

  ```bat
  bcdedit /set testsigning on
  certutil -addstore Root driver\MpcVirtualDisplayTest.cer
  certutil -addstore TrustedPublisher driver\MpcVirtualDisplayTest.cer
  ```

  then restart Windows. "Test Mode" shows on the desktop. Secure Boot must be off for test signing.
* **Release (attestation signing).** Not done yet. The step is marked *MICROSOFT DRIVER
  SIGNING* in [`windows/build.ps1`](windows/build.ps1):
  1. Build with the inMusic EV certificate (`-CertThumbprint`, or `DO_CODESIGN` on Jenkins). This
     also makes the signed driver `.cab`.
  2. Submit the `.cab` in Partner Center (Hardware > Submit new hardware, attestation signing for
     Windows 10 and 11 x64), using the inMusic account with the EV certificate registered.
  3. Download the signed package and build again with `-SignedDriver <zip>`. The zip and
     installer then contain Microsoft's signed driver, and work without test signing.

  Steps 2 and 3 are manual. `build.ps1` contains commented-out, untested code that would do them
  with the Partner Center hardware API, given API credentials. The signature only covers the
  submitted files, so re-submit whenever the driver changes.

### First run

1. Run the installer. It installs the driver too, which adds an "MPC Virtual Display" device under
   *Display adapters* that shows no monitor until an MPC connects. A display icon appears in the
   notification area of the taskbar (it may be in the overflow menu).

   Or, from the zip: run `MpcVirtualDisplay.exe` and choose **Install Display Driver...** from its
   menu (left- or right-click the icon), accepting the administrator prompt. You only do this
   once; *Uninstall Display Driver...* removes it again.
3. Connect the MPC. A new display appears; use **Arrange Displays...** to position it.

Windows remembers the arrangement for each MPC (by its USB serial number).

### Touch

Touches become real Windows touch input on the virtual display, so Windows provides the gestures:
tap, drag, two-finger scroll and pinch, and press-and-hold for a right-click. *Touchscreen Input*
in the menu turns this off.

### Limitations

* **Driver signing.** See above: until the driver is attestation-signed, it only runs on PCs in
  test-signing mode.
* **Elevated windows.** Windows does not let a normal app send input to an administrator window (or
  the UAC prompt), so touches do nothing over one. Capture also pauses while the UAC prompt or the
  lock screen is showing.
* **HDR.** If HDR is turned on for the virtual display, capture cannot get 8-bit pixels and the
  app says so. Leave HDR off for it.

---

## Both platforms

### Limitations

* **One device at a time** (the first one that appears).
* **Protected content** (for example HDCP video) cannot be captured, so it shows as black.
* **Untested on hardware** as of 2026-11-21. macOS: built and signed, not yet run against a device.
  Windows: the app compiles and links (checked with MinGW against a stand-in SDK import library);
  the driver, `build.ps1`, the installer and the Jenkins pipeline have not been built or run yet, because no
  Windows machine with the WDK was available. The first Jenkins run will be their first build.

### Continuous integration

[`ci/Jenkinsfile`](ci/Jenkinsfile) builds both platforms in parallel and archives a zip for each:

| Stage | Agent | Does |
| --- | --- | --- |
| macOS | `cam-mac && xcode_<version>` | `macos/build.sh`, then zips the app |
| Windows | `WINDOWS_LABEL` (default `cam-windows`) | `windows\build.ps1` after `vcvars64.bat`; archives the zip, installer and (signed) driver `.cab` |

Each stage copies the SDK zip from the job that builds it (ACVS
`build/Jenkins/RemoteScreenSDK.jenkinsfile`; parameter `SDK_JOB`, default `RemoteScreenSDK`; its
last successful build unless `SDK_BUILD` names one). Setup:

* Create the job as "Pipeline script from SCM" pointing at this repository, script path
  `ci/Jenkinsfile`.
* Jenkins needs the **Copy Artifact** plugin, and the SDK job must allow this job to copy its
  artifacts (in the SDK job's configuration, or `copyArtifactPermission` in its Jenkinsfile).
* The SDK job must be run with `BUILD_WINDOWS` ticked for the Windows stage to work.
* The Windows node needs Visual Studio 2022, **the WDK** and Inno Setup 6 installed (Jenkins
  requires the installer, so a node without Inno Setup fails the build). The MPC build uses Visual
  Studio and Inno Setup 6 on its Windows nodes; whether they have the WDK is not known yet.
* `DO_CODESIGN` signs with the inMusic certificates, as the SDK job does (macOS Developer ID;
  Windows via the node's `SIGNTOOLPATH`). The macOS app is not notarised yet.

## Files

| File | Purpose |
| --- | --- |
| `macos/src/main.m` | Menu-bar app, permissions |
| `macos/src/ScreenLink.m` | SDK events, virtual display, capture, frame sending |
| `macos/src/TouchMouse.m` | Touch gestures to mouse events |
| `macos/src/CGVirtualDisplayPrivate.h` | Declarations of the private CoreGraphics classes |
| `macos/build.sh` | Builds and signs the app bundle, embedding the SDK dylibs |
| `macos/resources/AppIcon.icns` | App icon (the same as the Remote Screen Viewer app's, `remote-screen/assets/MPC_Remote.icns`) |
| `windows/app/AppIcon.ico` | App, tray and installer icon (the Remote Screen Viewer's, `remote-screen/assets/MPC_Remote.ico`) |
| `windows/app/main.cpp` | Tray app, menu, elevated driver install/uninstall |
| `windows/app/ScreenLink.cpp` | SDK events, device lifecycle; ties the pieces below together |
| `windows/app/DisplayDriver.cpp` | Talks to the driver; finds the monitor; installs the driver |
| `windows/app/Capture.cpp` | Desktop Duplication, dirty rects, cursor, frame sending |
| `windows/app/TouchInjector.cpp` | Touches to Windows touch input |
| `windows/driver/` | The IddCx driver: `Driver.cpp`, INF, WDK project |
| `windows/shared/MpcVirtualDisplayProtocol.h` | App/driver protocol: interface GUID, IOCTLs, EDID |
| `windows/CMakeLists.txt` | Builds the app |
| `windows/installer/MpcVirtualDisplay.iss` | Inno Setup installer: app, driver install/uninstall |
| `windows/build.ps1` | Builds app + driver, signs, zips, builds the installer; the driver signing step |
| `ci/Jenkinsfile` | Jenkins pipeline for both platforms |
