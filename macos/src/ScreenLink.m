//==============================================================================
// ScreenLink.m
// Copyright 2026 inMusic Brands
// SPDX-License-Identifier: GPL-3.0-or-later
//==============================================================================

#import "ScreenLink.h"

#import "CGVirtualDisplayPrivate.h"
#import "TouchMouse.h"

#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <inmusic/remote_screen.h>

#include <os/lock.h>

/// More dirty rectangles than this are merged into one full-screen update.
enum { kMaxDirtyRects = 32 };
/// Capture rate. The device decodes each frame, so more is not better.
static const int32_t kFramesPerSecond = 30;

@interface ScreenLink () <SCStreamOutput, SCStreamDelegate>
@property (readwrite, copy) NSString *status;
@end

@implementation ScreenLink
{
    irs_context *_context;
    NSThread *_eventThread;
    BOOL _running;

    // Main thread
    irs_device_id _deviceId;
    irs_device_info _info;
    CGVirtualDisplay *_display;
    SCStream *_stream;
    TouchMouse *_touchMouse;
    NSUInteger _captureAttempt;

    // Shared between main thread and capture queue (guarded by _lock)
    os_unfair_lock _lock;
    irs_device *_device;
    BOOL _connected;
    CVPixelBufferRef _latestFrame;
    irs_rect _dirty[kMaxDirtyRects];
    size_t _numDirty;
    BOOL _fullFrameNeeded;

    dispatch_queue_t _captureQueue;
    dispatch_source_t _flushTimer;
}

- (instancetype)init
{
    if ((self = [super init]))
    {
        _lock = OS_UNFAIR_LOCK_INIT;
        _touchMouse = [TouchMouse new];
        _touchControlsMouse = YES;
        _captureQueue = dispatch_queue_create("com.inmusicbrands.mpcvirtualdisplay.capture",
                                              DISPATCH_QUEUE_SERIAL);
        _status = @"Starting...";
    }
    return self;
}

- (void)dealloc
{
    [self stop];
}

- (void)setStatusText:(NSString *)text
{
    self.status = text;
    if (self.statusChanged)
        self.statusChanged(text);
}

#pragma mark - Lifecycle

- (BOOL)start:(NSError **)error
{
    if (!NSClassFromString(@"CGVirtualDisplay"))
    {
        if (error)
            *error = [NSError errorWithDomain:@"ScreenLink"
                                         code:1
                                     userInfo:@{
                                         NSLocalizedDescriptionKey :
                                             @"This version of macOS does not provide virtual displays."
                                     }];
        return NO;
    }

    const irs_result result = irs_context_create(&_context);
    if (result != IRS_OK)
    {
        if (error)
            *error = [NSError
                errorWithDomain:@"ScreenLink"
                           code:result
                       userInfo:@{
                           NSLocalizedDescriptionKey : [NSString
                               stringWithFormat:@"Remote Screen SDK: %s", irs_result_string(result)]
                       }];
        return NO;
    }

    _running = YES;
    _eventThread = [[NSThread alloc] initWithTarget:self selector:@selector(eventLoop) object:nil];
    _eventThread.name = @"Remote Screen events";
    [_eventThread start];

    // Sends whatever is pending once the device is ready again (frames that
    // arrived while it was busy are merged, not queued).
    _flushTimer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, _captureQueue);
    dispatch_source_set_timer(_flushTimer,
                              DISPATCH_TIME_NOW,
                              NSEC_PER_SEC / (2 * kFramesPerSecond),
                              NSEC_PER_MSEC);
    __weak ScreenLink *weakSelf = self;
    dispatch_source_set_event_handler(_flushTimer, ^{ [weakSelf flushIfReady]; });
    dispatch_resume(_flushTimer);

    [self setStatusText:@"Waiting for a device in controller mode"];
    return YES;
}

- (void)stop
{
    if (!_context)
        return;

    _running = NO;
    irs_context_interrupt_wait(_context);
    while (_eventThread && !_eventThread.finished)
        [NSThread sleepForTimeInterval:0.01];

    if (_flushTimer)
    {
        dispatch_source_cancel(_flushTimer);
        _flushTimer = nil;
    }

    [self closeDevice];
    irs_context_destroy(_context);
    _context = NULL;
}

#pragma mark - Device control

- (NSString *)connectedDeviceName
{
    os_unfair_lock_lock(&_lock);
    const BOOL connected = _device && _connected;
    os_unfair_lock_unlock(&_lock);
    return connected ? [NSString stringWithUTF8String:_info.product_name] : nil;
}

- (BOOL)restartStandalone:(NSError **)error
{
    os_unfair_lock_lock(&_lock);
    irs_device *device = _connected ? _device : NULL;
    os_unfair_lock_unlock(&_lock);

    // The device pointer is only cleared (and closed) on the main thread, so it
    // stays valid for this call.
    const irs_result result = device ? irs_device_restart_standalone(device) : IRS_ERROR_NOT_CONNECTED;
    if (result != IRS_OK)
    {
        if (error)
            *error = [NSError errorWithDomain:@"ScreenLink"
                                         code:result
                                     userInfo:@{
                                         NSLocalizedDescriptionKey :
                                             [NSString stringWithUTF8String:irs_result_string(result)]
                                     }];
        return NO;
    }

    [self setStatusText:[NSString stringWithFormat:@"%s: switching to standalone mode...",
                                                   _info.product_name]];
    return YES;
}

#pragma mark - SDK events

- (void)eventLoop
{
    irs_event event;
    while (_running)
    {
        if (!irs_context_wait_event(_context, &event, 500))
            continue;

        dispatch_async(dispatch_get_main_queue(), ^{ [self handleEvent:event]; });
    }
}

- (void)handleEvent:(irs_event)event
{
    switch (event.type)
    {
        case IRS_EVENT_DEVICE_ATTACHED:
            if (!_deviceId)
                [self openDevice:event.device_id];
            break;

        case IRS_EVENT_DEVICE_CONNECTED:
            if (event.device_id == _deviceId)
                [self deviceConnected];
            break;

        case IRS_EVENT_DEVICE_DISCONNECTED:
            if (event.device_id == _deviceId)
            {
                os_unfair_lock_lock(&_lock);
                _connected = NO;
                os_unfair_lock_unlock(&_lock);
                [_touchMouse reset];
                [self setStatusText:[NSString stringWithFormat:@"%s: reconnecting...",
                                                               _info.product_name]];
            }
            break;

        case IRS_EVENT_DEVICE_DETACHED:
            if (event.device_id == _deviceId)
            {
                [self closeDevice];
                [self setStatusText:@"Waiting for a device in controller mode"];
                [self openNextAttachedDevice];
            }
            break;

        case IRS_EVENT_TOUCH:
            if (event.device_id == _deviceId && _touchControlsMouse && _display)
                [_touchMouse handleTouch:&event.touch];
            break;

        default:
            break;
    }
}

- (void)openNextAttachedDevice
{
    irs_device_id ids[8];
    const size_t n = irs_context_get_attached_devices(_context, ids, 8);
    for (size_t i = 0; i < n && i < 8 && !_deviceId; ++i)
        [self openDevice:ids[i]];
}

- (void)openDevice:(irs_device_id)deviceId
{
    memset(&_info, 0, sizeof(_info));
    _info.struct_size = sizeof(_info);
    if (irs_context_get_device_info(_context, deviceId, &_info) != IRS_OK)
        return;

    irs_device *device = NULL;
    const irs_result result = irs_device_open(_context, deviceId, &device);
    if (result != IRS_OK)
    {
        [self setStatusText:[NSString stringWithFormat:@"%s: %s (is MPC software running?)",
                                                       _info.product_name,
                                                       irs_result_string(result)]];
        return;
    }

    _deviceId = deviceId;
    os_unfair_lock_lock(&_lock);
    _device = device;
    os_unfair_lock_unlock(&_lock);

    [self setStatusText:[NSString stringWithFormat:@"%s: connecting...", _info.product_name]];
}

- (void)deviceConnected
{
    if (!_display && ![self createDisplay])
    {
        [self setStatusText:[NSString stringWithFormat:@"%s: could not create a virtual display",
                                                       _info.product_name]];
        return;
    }

    os_unfair_lock_lock(&_lock);
    _connected = YES;
    _fullFrameNeeded = YES; // The device needs a full frame after every (re)connection
    os_unfair_lock_unlock(&_lock);

    if (!_stream)
        [self startCaptureAttempt:++_captureAttempt remaining:30];

    [self setStatusText:[NSString stringWithFormat:@"Showing a display on %s", _info.product_name]];
}

- (void)closeDevice
{
    [_touchMouse reset];
    [self stopCapture];

    // Make sure the capture queue is not inside the SDK before closing.
    __block irs_device *device = NULL;
    dispatch_sync(_captureQueue, ^{
        os_unfair_lock_lock(&self->_lock);
        device = self->_device;
        self->_device = NULL;
        self->_connected = NO;
        if (self->_latestFrame)
        {
            CVPixelBufferRelease(self->_latestFrame);
            self->_latestFrame = NULL;
        }
        self->_numDirty = 0;
        os_unfair_lock_unlock(&self->_lock);
    });
    irs_device_close(device);

    _display = nil; // Releasing the virtual display removes it from macOS
    _deviceId = 0;
}

#pragma mark - Virtual display

- (BOOL)createDisplay
{
    const unsigned int width = (unsigned int) _info.screen_width;
    const unsigned int height = (unsigned int) _info.screen_height;

    CGVirtualDisplayDescriptor *descriptor = [CGVirtualDisplayDescriptor new];
    descriptor.queue = dispatch_get_main_queue();
    descriptor.name = [NSString stringWithFormat:@"%s", _info.product_name];
    descriptor.maxPixelsWide = width;
    descriptor.maxPixelsHigh = height;
    descriptor.sizeInMillimeters = CGSizeMake(154, 96); // A 7" 16:10 panel
    descriptor.vendorID = _info.usb_vendor_id;
    descriptor.productID = _info.usb_product_id;
    descriptor.serialNum = (unsigned int) _info.device_id;
    descriptor.terminationHandler = ^(id unused, CGVirtualDisplay *display) {
        (void) unused;
        (void) display;
    };

    CGVirtualDisplay *display = [[CGVirtualDisplay alloc] initWithDescriptor:descriptor];
    if (!display)
        return NO;

    CGVirtualDisplaySettings *settings = [CGVirtualDisplaySettings new];
    settings.hiDPI = 0;
    settings.modes = @[ [[CGVirtualDisplayMode alloc] initWithWidth:width
                                                             height:height
                                                        refreshRate:60] ];
    if (![display applySettings:settings])
        return NO;

    _display = display;
    [_touchMouse setDisplay:display.displayID screenWidth:(int) width height:(int) height];
    return YES;
}

#pragma mark - Capture

/// A new display takes a moment to appear in ScreenCaptureKit; retry briefly.
- (void)startCaptureAttempt:(NSUInteger)attempt remaining:(int)remaining
{
    if (attempt != _captureAttempt || !_display || _stream)
        return;

    const CGDirectDisplayID displayID = _display.displayID;

    [SCShareableContent getShareableContentWithCompletionHandler:^(SCShareableContent *content,
                                                                   NSError *error) {
        dispatch_async(dispatch_get_main_queue(), ^{
            if (attempt != self->_captureAttempt || !self->_display || self->_stream)
                return;

            if (error)
            {
                [self setStatusText:@"Allow Screen Recording for MPC Virtual Display in System "
                                    @"Settings > Privacy & Security, then relaunch."];
                return;
            }

            SCDisplay *target = nil;
            for (SCDisplay *d in content.displays)
                if (d.displayID == displayID)
                    target = d;

            if (!target)
            {
                if (remaining > 0)
                    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC),
                                   dispatch_get_main_queue(),
                                   ^{ [self startCaptureAttempt:attempt remaining:remaining - 1]; });
                return;
            }

            [self startStreamForDisplay:target];
        });
    }];
}

- (void)startStreamForDisplay:(SCDisplay *)display
{
    SCContentFilter *filter = [[SCContentFilter alloc] initWithDisplay:display excludingWindows:@[]];

    SCStreamConfiguration *config = [SCStreamConfiguration new];
    config.width = (size_t) _info.screen_width;
    config.height = (size_t) _info.screen_height;
    config.pixelFormat = kCVPixelFormatType_32BGRA;
    config.minimumFrameInterval = CMTimeMake(1, kFramesPerSecond);
    config.queueDepth = 4;
    config.showsCursor = YES;

    NSError *error = nil;
    SCStream *stream = [[SCStream alloc] initWithFilter:filter configuration:config delegate:self];
    if (![stream addStreamOutput:self
                            type:SCStreamOutputTypeScreen
              sampleHandlerQueue:_captureQueue
                           error:&error])
    {
        [self setStatusText:[NSString stringWithFormat:@"Capture failed: %@",
                                                       error.localizedDescription]];
        return;
    }

    _stream = stream;
    [stream startCaptureWithCompletionHandler:^(NSError *startError) {
        if (startError)
            dispatch_async(dispatch_get_main_queue(), ^{
                self->_stream = nil;
                [self setStatusText:[NSString stringWithFormat:@"Capture failed: %@",
                                                               startError.localizedDescription]];
            });
    }];
}

- (void)stopCapture
{
    ++_captureAttempt;
    SCStream *stream = _stream;
    _stream = nil;
    if (!stream)
        return;

    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [stream stopCaptureWithCompletionHandler:^(NSError *error) {
        (void) error;
        dispatch_semaphore_signal(done);
    }];
    dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
}

- (void)stream:(SCStream *)stream didStopWithError:(NSError *)error
{
    dispatch_async(dispatch_get_main_queue(), ^{
        if (stream != self->_stream)
            return;
        self->_stream = nil;
        [self setStatusText:[NSString stringWithFormat:@"Capture stopped: %@",
                                                       error.localizedDescription]];
    });
}

// Capture queue.
- (void)stream:(SCStream *)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
                   ofType:(SCStreamOutputType)type
{
    if (type != SCStreamOutputTypeScreen || !CMSampleBufferIsValid(sampleBuffer))
        return;

    CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, false);
    if (!attachments || CFArrayGetCount(attachments) == 0)
        return;

    NSDictionary *info = (__bridge NSDictionary *) CFArrayGetValueAtIndex(attachments, 0);
    NSNumber *status = info[SCStreamFrameInfoStatus];
    if (!status || status.integerValue != SCFrameStatusComplete)
        return; // Idle / blank frames carry no new content

    CVPixelBufferRef pixels = CMSampleBufferGetImageBuffer(sampleBuffer);
    if (!pixels)
        return;

    NSArray *dirtyRects = info[SCStreamFrameInfoDirtyRects];

    os_unfair_lock_lock(&_lock);
    if (_latestFrame)
        CVPixelBufferRelease(_latestFrame);
    _latestFrame = CVPixelBufferRetain(pixels);

    if (!dirtyRects)
    {
        _fullFrameNeeded = YES;
    }
    else
    {
        for (id value in dirtyRects)
        {
            CGRect r;
            if (!CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef) value, &r))
                continue;
            if (_numDirty == kMaxDirtyRects)
            {
                _fullFrameNeeded = YES;
                break;
            }
            r = CGRectIntegral(r);
            _dirty[_numDirty++] = (irs_rect){(int32_t) r.origin.x,
                                             (int32_t) r.origin.y,
                                             (int32_t) r.size.width,
                                             (int32_t) r.size.height};
        }
    }
    os_unfair_lock_unlock(&_lock);

    [self flushIfReady];
}

// Capture queue.
- (void)flushIfReady
{
    os_unfair_lock_lock(&_lock);
    irs_device *device = _device;
    const BOOL pending = _connected && _latestFrame && (_fullFrameNeeded || _numDirty > 0);
    os_unfair_lock_unlock(&_lock);

    if (!pending || !device || !irs_device_is_ready_for_frame(device))
        return;

    os_unfair_lock_lock(&_lock);
    CVPixelBufferRef frame = CVPixelBufferRetain(_latestFrame);
    irs_rect rects[kMaxDirtyRects];
    const size_t numRects = _fullFrameNeeded ? 0 : _numDirty;
    memcpy(rects, _dirty, numRects * sizeof(irs_rect));
    _numDirty = 0;
    _fullFrameNeeded = NO;
    os_unfair_lock_unlock(&_lock);

    if (CVPixelBufferLockBaseAddress(frame, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess)
    {
        const irs_result result = irs_device_send_frame(device,
                                                        CVPixelBufferGetBaseAddress(frame),
                                                        CVPixelBufferGetBytesPerRow(frame),
                                                        IRS_PIXEL_FORMAT_BGRA32,
                                                        numRects ? rects : NULL,
                                                        numRects);
        CVPixelBufferUnlockBaseAddress(frame, kCVPixelBufferLock_ReadOnly);

        if (result != IRS_OK)
        {
            os_unfair_lock_lock(&_lock);
            _fullFrameNeeded = YES; // Try again with everything
            os_unfair_lock_unlock(&_lock);
        }
    }
    CVPixelBufferRelease(frame);
}

@end
