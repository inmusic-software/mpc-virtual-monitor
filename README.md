# MPC Virtual Display

A demo macOS menu-bar app, built on the inMusic Remote Screen SDK, that makes an attached MPC (or
Force, or another supported device) appear as **an extra Mac display**, much like a DisplayLink
monitor. Drag windows onto it; touch the MPC's screen to click, drag and scroll.

It is deliberately separate from the SDK: it uses only the public SDK release (headers + dylib),
exactly as an outside developer would.

## How it works

```
 Remote Screen SDK ──► device attached / connected / touches
        │
        ▼
 CGVirtualDisplay ───► macOS gains a 1280x800 display named after the device
        │
        ▼
 ScreenCaptureKit ───► frames of that display, with the regions that changed
        │
        ▼
 irs_device_send_frame(BGRA32, dirty rects) ──► the MPC's screen

 MPC touches ──► TouchMouse ──► CGEvent mouse events on that display
```

* The virtual display appears when the device connects and disappears when it is unplugged.
* Only changed regions are sent. When the device is busy, changes are merged and sent as soon as it
  is ready, so the MPC never shows a backlog.
* Touch: one finger presses and drags, a quick tap clicks (two quick taps double-click), two
  fingers scroll. macOS has no public API for injecting real touch events, so touches become mouse
  events.

## Build

```sh
./build.sh                                  # uses the newest SDK zip in ../builds/remote-screen-sdk-release/dist
./build.sh <path to SDK folder or zip>      # or a specific SDK
open "build/MPC Virtual Display.app"
```

Universal (Apple silicon and Intel), macOS 13 or later. Set `CODESIGN_IDENTITY` to sign with a real
identity; by default the app is ad-hoc signed.

## First run

1. Put the MPC in controller mode, connect it by USB, and quit the MPC desktop software (only one
   app can drive the screen).
2. Launch the app. A display icon appears in the menu bar.
3. Grant **Screen Recording** (to capture the virtual display) and **Accessibility** (to turn
   touches into mouse events) in System Settings > Privacy & Security, then relaunch. With the
   default ad-hoc signature macOS asks again after every rebuild; sign with a real identity to
   avoid that.
4. Use *Arrange Displays...* in the menu to position the new display relative to your others.

macOS shows its screen-recording indicator in the menu bar while the display is active. DisplayLink
Manager shows the same indicator, for the same reason.

## Limitations

* **Private API.** macOS has no public API for creating a virtual display; Apple's DTS has said so
  ("No, not a public one ... There's an SPI that's relatively widely known and which several apps
  have built upon"). This app uses that SPI, CoreGraphics' `CGVirtualDisplay`, as DeskPad and
  BetterDisplay do. It cannot go in the Mac App Store, and a macOS update could break it. The app
  checks the classes exist before using them.
* **Mouse, not touch.** See above. There is no right-click gesture yet.
* **One device at a time** (the first one that appears).
* **Protected content** (for example HDCP video) cannot be captured, so it shows as black.
* **Untested on hardware** as of 2026-11-21: built and signed, but not yet run against a device.

## Files

| File | Purpose |
| --- | --- |
| `src/main.m` | Menu-bar app, permissions |
| `src/ScreenLink.m` | SDK events, virtual display, capture, frame sending |
| `src/TouchMouse.m` | Touch gestures to mouse events |
| `src/CGVirtualDisplayPrivate.h` | Declarations of the private CoreGraphics classes |
| `build.sh` | Builds and signs the app bundle, embedding the SDK dylibs |
