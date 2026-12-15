//==============================================================================
// ScreenLink.h
// Copyright 2026 inMusic Brands
// SPDX-License-Identifier: GPL-3.0-or-later
//==============================================================================
//
// Presents an MPC (or other Remote Screen SDK device) as an extra Mac display:
//
//   Remote Screen SDK  -> finds the device, opens it, receives touches
//   CGVirtualDisplay   -> a 1280x800 virtual monitor appears in macOS
//   ScreenCaptureKit   -> captures that monitor, with changed regions
//   irs_device_send_frame(dirty rects) -> the device's screen
//   TouchMouse         -> device touches become mouse events on that monitor

#import <Foundation/Foundation.h>

@interface ScreenLink : NSObject

/// Human-readable state, for the menu ("Waiting for a device...").
@property (readonly, copy) NSString *status;

/// Called on the main thread whenever status changes.
@property (copy) void (^statusChanged)(NSString *status);

/// Whether touches drive the mouse (default YES).
@property (nonatomic) BOOL touchControlsMouse;

/// The connected device's product name, or nil when none is connected. Main thread.
@property (readonly, copy) NSString *connectedDeviceName;

- (BOOL)start:(NSError **)error;
- (void)stop;

/// Asks the connected device to leave controller mode and restart in standalone
/// mode. It detaches shortly afterwards. Main thread.
- (BOOL)restartStandalone:(NSError **)error;

@end
