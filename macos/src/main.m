//==============================================================================
// main.m
// Copyright 2026 inMusic Brands
// SPDX-License-Identifier: GPL-3.0-or-later
//==============================================================================
//
// MPC Virtual Display: a menu-bar app that makes an attached MPC (or other
// Remote Screen SDK device, in controller mode) appear as an extra Mac
// display, with its touchscreen driving the mouse.

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>

#import "ScreenLink.h"

#include <inmusic/remote_screen.h>

@interface AppDelegate : NSObject <NSApplicationDelegate, NSMenuItemValidation>
@end

@implementation AppDelegate
{
    NSStatusItem *_statusItem;
    NSMenuItem *_statusLine;
    NSMenuItem *_touchItem;
    NSMenuItem *_standaloneItem;
    ScreenLink *_link;
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification
{
    [self buildMenu];
    [self requestPermissions];

    _link = [ScreenLink new];
    __weak AppDelegate *weakSelf = self;
    _link.statusChanged = ^(NSString *status) { [weakSelf showStatus:status]; };

    NSError *error = nil;
    if (![_link start:&error])
    {
        NSAlert *alert = [NSAlert new];
        alert.messageText = @"MPC Virtual Display cannot start";
        alert.informativeText = error.localizedDescription;
        [alert runModal];
        [NSApp terminate:nil];
    }
}

- (void)applicationWillTerminate:(NSNotification *)notification
{
    [_link stop];
}

#pragma mark - Menu

- (void)buildMenu
{
    _statusItem = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
    _statusItem.button.image = [NSImage imageWithSystemSymbolName:@"display.2"
                                         accessibilityDescription:@"MPC Virtual Display"];

    NSMenu *menu = [NSMenu new];

    _statusLine = [[NSMenuItem alloc] initWithTitle:@"Starting..." action:nil keyEquivalent:@""];
    _statusLine.enabled = NO;
    [menu addItem:_statusLine];
    [menu addItem:NSMenuItem.separatorItem];

    _touchItem = [[NSMenuItem alloc] initWithTitle:@"Touchscreen Controls the Mouse"
                                            action:@selector(toggleTouch:)
                                     keyEquivalent:@""];
    _touchItem.target = self;
    _touchItem.state = NSControlStateValueOn;
    [menu addItem:_touchItem];

    NSMenuItem *displays = [[NSMenuItem alloc] initWithTitle:@"Arrange Displays..."
                                                      action:@selector(openDisplaySettings:)
                                               keyEquivalent:@""];
    displays.target = self;
    [menu addItem:displays];

    NSMenuItem *privacy = [[NSMenuItem alloc] initWithTitle:@"Permissions..."
                                                     action:@selector(openPrivacySettings:)
                                              keyEquivalent:@""];
    privacy.target = self;
    [menu addItem:privacy];

    [menu addItem:NSMenuItem.separatorItem];

    // Enabled only while a device is connected (see validateMenuItem:).
    _standaloneItem = [[NSMenuItem alloc] initWithTitle:@"Switch to Standalone Mode"
                                                 action:@selector(restartStandalone:)
                                          keyEquivalent:@""];
    _standaloneItem.target = self;
    [menu addItem:_standaloneItem];

    [menu addItem:NSMenuItem.separatorItem];

    NSMenuItem *about = [[NSMenuItem alloc]
        initWithTitle:[NSString stringWithFormat:@"Remote Screen SDK %s", irs_get_version_string()]
               action:nil
        keyEquivalent:@""];
    about.enabled = NO;
    [menu addItem:about];

    [menu addItemWithTitle:@"Quit MPC Virtual Display" action:@selector(terminate:) keyEquivalent:@"q"];

    _statusItem.menu = menu;
}

- (void)showStatus:(NSString *)status
{
    _statusLine.title = status;
}

- (void)toggleTouch:(NSMenuItem *)item
{
    const BOOL on = item.state != NSControlStateValueOn;
    item.state = on ? NSControlStateValueOn : NSControlStateValueOff;
    _link.touchControlsMouse = on;
    if (on)
        [self requestAccessibility];
}

- (BOOL)validateMenuItem:(NSMenuItem *)item
{
    if (item == _standaloneItem)
    {
        NSString *name = _link.connectedDeviceName;
        item.title = name ? [NSString stringWithFormat:@"Switch %@ to Standalone Mode", name]
                          : @"Switch to Standalone Mode";
        return name != nil;
    }
    return YES;
}

- (void)restartStandalone:(id)sender
{
    NSError *error = nil;
    if (![_link restartStandalone:&error])
    {
        NSAlert *alert = [NSAlert new];
        alert.messageText = @"Could not switch to standalone mode";
        alert.informativeText = error.localizedDescription;
        [alert runModal];
    }
}

- (void)openDisplaySettings:(id)sender
{
    [NSWorkspace.sharedWorkspace
        openURL:[NSURL URLWithString:@"x-apple.systempreferences:com.apple.Displays-Settings.extension"]];
}

- (void)openPrivacySettings:(id)sender
{
    [NSWorkspace.sharedWorkspace
        openURL:[NSURL URLWithString:@"x-apple.systempreferences:com.apple.preference.security?Privacy"]];
}

#pragma mark - Permissions

- (void)requestPermissions
{
    // Screen Recording: needed to capture the virtual display.
    if (!CGPreflightScreenCaptureAccess())
        CGRequestScreenCaptureAccess();

    [self requestAccessibility];
}

- (void)requestAccessibility
{
    // Accessibility: needed to post mouse events from the touchscreen.
    NSDictionary *options = @{(__bridge NSString *) kAXTrustedCheckOptionPrompt : @YES};
    AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef) options);
}

@end

int main(int argc, const char *argv[])
{
    (void) argc;
    (void) argv;
    @autoreleasepool
    {
        NSApplication *app = NSApplication.sharedApplication;
        AppDelegate *delegate = [AppDelegate new];
        app.delegate = delegate;
        app.activationPolicy = NSApplicationActivationPolicyAccessory;
        [app run];
    }
    return 0;
}
