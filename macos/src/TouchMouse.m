//==============================================================================
// TouchMouse.m
// Copyright 2026 inMusic Brands
// SPDX-License-Identifier: GPL-3.0-or-later
//==============================================================================

#import "TouchMouse.h"

typedef NS_ENUM(NSInteger, GestureState) {
    GestureIdle,     ///< No fingers down
    GesturePending,  ///< One finger down, not yet pressed (waiting to see if a 2nd arrives)
    GestureDragging, ///< Left button held
    GestureScrolling ///< Two or more fingers: scrolling
};

/// How long a single finger rests before the button is pressed. Long enough to
/// tell a two-finger scroll from a press, short enough not to feel laggy.
static const NSTimeInterval kPressDelay = 0.08;
/// Movement (device pixels) that presses the button immediately.
static const CGFloat kPressSlop = 6;
/// Double-click detection.
static const NSTimeInterval kDoubleClickTime = 0.4;
static const CGFloat kDoubleClickSlop = 10;

@implementation TouchMouse
{
    CGDirectDisplayID _display;
    int _screenWidth, _screenHeight;

    GestureState _state;
    NSMutableDictionary<NSNumber *, NSValue *> *_fingers; ///< index -> device point
    int _primary;
    CGPoint _primaryStart;
    NSUInteger _generation; ///< Invalidates scheduled presses
    CGPoint _scrollCentroid;

    NSTimeInterval _lastClickTime;
    CGPoint _lastClickPoint;
    int64_t _clickState;
}

- (instancetype)init
{
    if ((self = [super init]))
    {
        _fingers = [NSMutableDictionary dictionary];
        _screenWidth = 1280;
        _screenHeight = 800;
    }
    return self;
}

- (void)setDisplay:(CGDirectDisplayID)display screenWidth:(int)width height:(int)height
{
    [self reset];
    _display = display;
    _screenWidth = width > 0 ? width : 1280;
    _screenHeight = height > 0 ? height : 800;
}

#pragma mark - Coordinates

/// Device pixels -> global display coordinates (points).
- (CGPoint)globalPoint:(CGPoint)devicePoint
{
    const CGRect bounds = CGDisplayBounds(_display);
    return CGPointMake(bounds.origin.x + devicePoint.x * bounds.size.width / _screenWidth,
                       bounds.origin.y + devicePoint.y * bounds.size.height / _screenHeight);
}

- (CGPoint)centroid
{
    CGPoint sum = CGPointZero;
    for (NSValue *v in _fingers.allValues)
    {
        sum.x += v.pointValue.x;
        sum.y += v.pointValue.y;
    }
    const CGFloat n = MAX(1, (CGFloat) _fingers.count);
    return CGPointMake(sum.x / n, sum.y / n);
}

#pragma mark - Event posting

- (void)post:(CGEventType)type at:(CGPoint)devicePoint
{
    const CGPoint p = [self globalPoint:devicePoint];
    CGEventRef event = CGEventCreateMouseEvent(NULL, type, p, kCGMouseButtonLeft);
    if (!event)
        return;
    if (type == kCGEventLeftMouseDown || type == kCGEventLeftMouseUp)
        CGEventSetIntegerValueField(event, kCGMouseEventClickState, _clickState);
    CGEventPost(kCGHIDEventTap, event);
    CFRelease(event);
}

- (void)pressAt:(CGPoint)devicePoint
{
    const NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
    const BOOL isDouble = now - _lastClickTime < kDoubleClickTime
                       && hypot(devicePoint.x - _lastClickPoint.x, devicePoint.y - _lastClickPoint.y)
                              < kDoubleClickSlop;
    _clickState = isDouble ? _clickState + 1 : 1;
    _lastClickTime = now;
    _lastClickPoint = devicePoint;

    [self post:kCGEventMouseMoved at:devicePoint];
    [self post:kCGEventLeftMouseDown at:devicePoint];
    _state = GestureDragging;
}

- (void)scrollBy:(CGPoint)delta
{
    // Content follows the fingers (as with a trackpad's natural scrolling).
    CGEventRef event = CGEventCreateScrollWheelEvent2(NULL,
                                                      kCGScrollEventUnitPixel,
                                                      2,
                                                      (int32_t) lround(delta.y),
                                                      (int32_t) lround(delta.x),
                                                      0);
    if (!event)
        return;
    CGEventPost(kCGHIDEventTap, event);
    CFRelease(event);
}

#pragma mark - Gestures

- (void)handleTouch:(const irs_touch *)touch
{
    if (!_display)
        return;

    NSNumber *key = @(touch->index);
    const CGPoint point = CGPointMake(touch->x, touch->y);

    switch (touch->phase)
    {
        case IRS_TOUCH_BEGAN:
        {
            _fingers[key] = [NSValue valueWithPoint:point];

            if (_state == GestureIdle)
            {
                _state = GesturePending;
                _primary = touch->index;
                _primaryStart = point;
                [self post:kCGEventMouseMoved at:point];

                const NSUInteger generation = ++_generation;
                dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t) (kPressDelay * NSEC_PER_SEC)),
                               dispatch_get_main_queue(),
                               ^{
                                   if (self->_generation == generation
                                       && self->_state == GesturePending)
                                       [self pressAt:self->_primaryStart];
                               });
            }
            else if (_state == GesturePending)
            {
                // A second finger before the press: this is a scroll.
                ++_generation;
                _state = GestureScrolling;
                _scrollCentroid = [self centroid];
            }
            break;
        }

        case IRS_TOUCH_MOVED:
        {
            if (!_fingers[key])
                break;
            _fingers[key] = [NSValue valueWithPoint:point];

            if (_state == GesturePending && touch->index == _primary
                && hypot(point.x - _primaryStart.x, point.y - _primaryStart.y) > kPressSlop)
            {
                ++_generation;
                [self pressAt:_primaryStart];
            }

            if (_state == GestureDragging && touch->index == _primary)
                [self post:kCGEventLeftMouseDragged at:point];

            if (_state == GestureScrolling)
            {
                const CGPoint c = [self centroid];
                const CGRect bounds = CGDisplayBounds(_display);
                const CGFloat sx = bounds.size.width / _screenWidth;
                const CGFloat sy = bounds.size.height / _screenHeight;
                [self scrollBy:CGPointMake((c.x - _scrollCentroid.x) * sx,
                                           (c.y - _scrollCentroid.y) * sy)];
                _scrollCentroid = c;
            }
            break;
        }

        case IRS_TOUCH_ENDED:
        {
            [_fingers removeObjectForKey:key];

            if (_state == GestureScrolling && _fingers.count > 0)
            {
                _scrollCentroid = [self centroid]; // Avoid a jump as a finger lifts
                break;
            }

            if (_fingers.count > 0 && touch->index != _primary)
                break;

            if (_state == GesturePending)
            {
                // A quick tap: click.
                ++_generation;
                [self pressAt:_primaryStart];
                [self post:kCGEventLeftMouseUp at:_primaryStart];
            }
            else if (_state == GestureDragging)
            {
                [self post:kCGEventLeftMouseUp at:point];
            }

            if (_fingers.count == 0 || _state != GestureScrolling)
            {
                [_fingers removeAllObjects];
                _state = GestureIdle;
            }
            break;
        }
    }
}

- (void)reset
{
    ++_generation;
    if (_state == GestureDragging && _fingers[@(_primary)])
        [self post:kCGEventLeftMouseUp at:_fingers[@(_primary)].pointValue];
    [_fingers removeAllObjects];
    _state = GestureIdle;
}

@end
