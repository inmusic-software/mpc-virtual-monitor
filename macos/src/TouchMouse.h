//==============================================================================
// TouchMouse.h
// Copyright 2026 inMusic Brands
// SPDX-License-Identifier: GPL-3.0-or-later
//==============================================================================
//
// Turns MPC touches into macOS mouse events. macOS has no public API for
// injecting touch events, so:
//   one finger      -> left button press, drag, release (a quick tap clicks;
//                      two quick taps double-click)
//   two fingers     -> scrolling (content follows the fingers)
// Posting events needs the Accessibility permission.

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>

#include <inmusic/remote_screen.h>

@interface TouchMouse : NSObject

/// The display that touches land on, and the device screen size they are
/// scaled from.
- (void)setDisplay:(CGDirectDisplayID)display screenWidth:(int)width height:(int)height;

/// Feeds one touch event (call on the main thread).
- (void)handleTouch:(const irs_touch *)touch;

/// Releases anything held down (e.g. when the device disconnects).
- (void)reset;

@end
