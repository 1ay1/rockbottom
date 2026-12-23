// mac/app.m — what makes the window a Mac app (see app.h): the icon, the live
// Dock tile, the menus, a title bar that belongs to the theme, and the system's
// appearance. mayag owns the window and the run loop; this only dresses them.

#import <AppKit/AppKit.h>
#import <CoreServices/CoreServices.h>
#import <objc/runtime.h>
#import "app.h"

#if !__has_feature(objc_arc)
#error app.m needs -fobjc-arc
#endif

static NSString *text(const char *c) { return [NSString stringWithUTF8String:c ?: ""] ?: @""; }
static NSString *const kShow = @"io.github.1ay1.rockbottom.show";

// ── the icon ────────────────────────────────────────────────────────────────

static NSColor *rgb(unsigned v, CGFloat a) {
    return [NSColor colorWithSRGBRed:(v >> 16 & 255) / 255.0 green:(v >> 8 & 255) / 255.0 blue:(v & 255) / 255.0 alpha:a];
}
static NSColor *between(NSColor *a, NSColor *b, CGFloat t) { return [a blendedColorWithFraction:MIN(MAX(t, 0), 1) ofColor:b]; }

// The mountain falling to a flat line, on a night sky. With levels, the bars
// are the last few seconds of this machine instead. `S` is the canvas; the
// plate keeps the margins of Apple's icon grid (824 of 1024).
static void drawIcon(CGFloat S, const float *levels, int n, int health) {
    static const float kSlope[] = {1.0f, 0.80f, 0.60f, 0.42f, 0.27f, 0.15f, 0.07f, 0.07f};
    const BOOL live = levels && n > 0;
    if (!live) { levels = kSlope; n = 8; }
    const CGFloat u = S / 1024;
    const NSRect plate = NSMakeRect(100 * u, 100 * u, 824 * u, 824 * u);
    NSBezierPath *shape = [NSBezierPath bezierPathWithRoundedRect:plate xRadius:186 * u yRadius:186 * u];

    [NSGraphicsContext saveGraphicsState];
    NSShadow *drop = [NSShadow new];
    drop.shadowColor = [NSColor colorWithWhite:0 alpha:0.35];
    drop.shadowBlurRadius = 22 * u;
    drop.shadowOffset = NSMakeSize(0, -10 * u);
    [drop set];
    [rgb(0x0B0E1A, 1) setFill];
    [shape fill];
    [NSGraphicsContext restoreGraphicsState];

    [NSGraphicsContext saveGraphicsState];
    [shape addClip];
    [[[NSGradient alloc] initWithStartingColor:rgb(0x211B3F, 1) endingColor:rgb(0x070A12, 1)] drawInRect:plate angle:-90];
    NSColor *from = rgb(0xC3A0FF, 1), *to = rgb(0x5FB4FF, 1), *alarm = health >= 3 ? rgb(0xFF5A78, 1) : rgb(0xFFB35C, 1);
    const BOOL hot = live && health >= 2;
    void (^glow)(CGFloat, CGFloat, CGFloat, NSColor *) = ^(CGFloat x, CGFloat y, CGFloat r, NSColor *c) {
        [[[NSGradient alloc] initWithStartingColor:c endingColor:[c colorWithAlphaComponent:0]] drawFromCenter:NSMakePoint(x * u, y * u) radius:0 toCenter:NSMakePoint(x * u, y * u) radius:r * u options:0];
    };
    glow(300, 820, 520, [(hot ? alarm : from) colorWithAlphaComponent:0.42]);
    glow(820, 330, 420, [to colorWithAlphaComponent:0.20]);

    const CGFloat floorY = 344, top = 400, left = 206, wide = 612, gap = n > 10 ? 14 : 22, each = (wide + gap) / n;
    for (int i = 0; i < n; ++i) {
        const CGFloat v = MIN(MAX(levels[i], 0.05), 1), x = left + i * each, w = each - gap, h = MAX(top * v, w * 0.55);
        NSColor *c = between(from, to, n > 1 ? (CGFloat)i / (n - 1) : 0);
        if (hot) c = between(c, alarm, 0.45 + 0.55 * v);
        const NSRect bar = NSMakeRect(x * u, floorY * u, w * u, h * u);
        const CGFloat r = MIN(w * 0.30, 26) * u;
        [NSGraphicsContext saveGraphicsState];
        NSShadow *halo = [NSShadow new];
        halo.shadowColor = [c colorWithAlphaComponent:0.60];
        halo.shadowBlurRadius = 34 * u;
        [halo set];
        [c setFill];
        [[NSBezierPath bezierPathWithRoundedRect:bar xRadius:r yRadius:r] fill];
        [NSGraphicsContext restoreGraphicsState];
        [[[NSGradient alloc] initWithStartingColor:between(c, NSColor.blackColor, 0.18) endingColor:between(c, NSColor.whiteColor, 0.34)]
            drawInBezierPath:[NSBezierPath bezierPathWithRoundedRect:bar xRadius:r yRadius:r] angle:90];
        // its reflection in the floor
        const CGFloat deep = MIN(h * 0.42, 150);
        const NSRect under = NSMakeRect(x * u, (floorY - 20 - deep) * u, w * u, deep * u);
        [[[NSGradient alloc] initWithStartingColor:[c colorWithAlphaComponent:0] endingColor:[c colorWithAlphaComponent:0.30]]
            drawInBezierPath:[NSBezierPath bezierPathWithRoundedRect:under xRadius:r yRadius:r] angle:90];
    }
    // the floor: rock bottom
    NSGradient *line = [[NSGradient alloc] initWithColors:@[ [NSColor colorWithWhite:1 alpha:0], [NSColor colorWithWhite:1 alpha:0.55], [NSColor colorWithWhite:1 alpha:0] ]];
    [line drawInRect:NSMakeRect(150 * u, (floorY - 13) * u, 724 * u, MAX(1, 6 * u)) angle:0];
    // light catching the upper edge
    NSBezierPath *rim = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(plate, 3 * u, 3 * u) xRadius:183 * u yRadius:183 * u];
    rim.lineWidth = 6 * u;
    [[NSColor colorWithWhite:1 alpha:0.13] setStroke];
    [rim stroke];
    [NSGraphicsContext restoreGraphicsState];
}

static NSImage *iconImage(const float *levels, int n, int health) {
    float copy[16];
    n = MIN(n, 16);
    if (n > 0) memcpy(copy, levels, sizeof(float) * (size_t)n);
    NSData *held = n > 0 ? [NSData dataWithBytes:copy length:sizeof(float) * (size_t)n] : nil;
    return [NSImage imageWithSize:NSMakeSize(256, 256) flipped:NO drawingHandler:^BOOL(NSRect r) {
        drawIcon(r.size.width, held.bytes, n, health);
        return YES;
    }];
}

static NSData *iconPNG(int px, const float *levels, int n, int health) {
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:px pixelsHigh:px bitsPerSample:8 samplesPerPixel:4
                                                                      hasAlpha:YES isPlanar:NO colorSpaceName:NSCalibratedRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
    rep = [rep bitmapImageRepByRetaggingWithColorSpace:NSColorSpace.sRGBColorSpace] ?: rep;
    [NSGraphicsContext saveGraphicsState];
    NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
    drawIcon(px, levels, n, health);
    [NSGraphicsContext restoreGraphicsState];
    return [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
}

bool rb_mac_write_icon_png(const char *path, int size, const float *cpu, int n, int health) {
    @autoreleasepool { return [iconPNG(size, cpu, n, health) writeToFile:text(path) atomically:YES]; }
}

// An .icns is a header and PNGs, each behind a four-letter size.
bool rb_mac_write_icon(const char *path) {
    @autoreleasepool {
        static const struct { const char *type; int px; } kSizes[] = {
            {"icp4", 16}, {"icp5", 32}, {"ic07", 128}, {"ic08", 256}, {"ic09", 512}, {"ic10", 1024}, {"ic11", 32}, {"ic12", 64}, {"ic13", 256}, {"ic14", 512}};
        NSMutableData *body = [NSMutableData data];
        void (^entry)(NSMutableData *, const char *, uint32_t) = ^(NSMutableData *to, const char *type, uint32_t len) {
            const uint32_t big = CFSwapInt32HostToBig(len + 8);
            [to appendBytes:type length:4];
            [to appendBytes:&big length:4];
        };
        for (size_t i = 0; i < sizeof kSizes / sizeof *kSizes; ++i) {
            NSData *png = iconPNG(kSizes[i].px, NULL, 0, 0);
            if (!png) return false;
            entry(body, kSizes[i].type, (uint32_t)png.length);
            [body appendData:png];
        }
        NSMutableData *all = [NSMutableData data];
        entry(all, "icns", (uint32_t)body.length);
        [all appendData:body];
        return [all writeToFile:text(path) atomically:YES];
    }
}

void rb_mac_register_app(const char *path) {
    @autoreleasepool { LSRegisterURL((__bridge CFURLRef)[NSURL fileURLWithPath:text(path)], true); }
}

// ── the window's place on the desktop ───────────────────────────────────────

@interface RbDesk : NSObject <NSMenuDelegate, NSMenuItemValidation>
@end

static const RbMacHooks *g_hooks;
static RbDesk *g_me;
static NSWindow *g_window;
static BOOL g_full;                    // full screen: no title bar to keep clear of

static void say(NSString *what) { if (g_hooks) g_hooks->say(what.UTF8String); }

@implementation RbDesk {
    float _shown[8];
    int _shownHealth;
    NSTimeInterval _drawnAt;
}

- (NSUserDefaults *)prefs { return NSUserDefaults.standardUserDefaults; }
- (BOOL)liveDock { return ![self.prefs boolForKey:@"plainDockIcon"]; }

// Every shortcut in the menus is one the window handles itself: mayag sees a
// key before the menu does. The menu still names it, and still works by mouse.
- (BOOL)fromKey { return NSApp.currentEvent.type == NSEventTypeKeyDown; }
- (void)command:(NSMenuItem *)i { if (!self.fromKey) say(i.representedObject); }

- (NSMenuItem *)in:(NSMenu *)m add:(NSString *)title says:(NSString *)what key:(NSString *)key mods:(NSEventModifierFlags)mods {
    NSMenuItem *i = [m addItemWithTitle:title action:@selector(command:) keyEquivalent:key];
    i.keyEquivalentModifierMask = mods;
    i.target = self;
    i.representedObject = what;
    return i;
}
- (NSMenuItem *)in:(NSMenu *)m add:(NSString *)title does:(SEL)action {
    NSMenuItem *i = [m addItemWithTitle:title action:action keyEquivalent:@""];
    i.target = self;
    return i;
}
- (NSMenu *)on:(NSMenu *)bar menu:(NSString *)title {
    NSMenu *m = [[NSMenu alloc] initWithTitle:title];
    [bar addItemWithTitle:title action:nil keyEquivalent:@""].submenu = m;
    return m;
}

- (void)buildMenus {
    const NSEventModifierFlags cmd = NSEventModifierFlagCommand;
    NSMenu *bar = [NSMenu new], *app = [self on:bar menu:@"Rockbottom"];
    [self in:app add:@"About Rockbottom" says:@"about" key:@"" mods:0];
    [app addItem:NSMenuItem.separatorItem];
    [self in:app add:@"Themes\u2026" says:@"themes" key:@"," mods:cmd];
    [self in:app add:@"Match System Appearance" says:@"auto" key:@"" mods:0];
    [app addItem:NSMenuItem.separatorItem];
    [self in:app add:@"Live Dock Icon" does:@selector(toggleDock:)];
    if (!g_hooks->bundled) [self in:app add:@"Add to Applications" does:@selector(install:)];
    [app addItem:NSMenuItem.separatorItem];
    [app addItemWithTitle:@"Hide Rockbottom" action:@selector(hide:) keyEquivalent:@"h"];
    [app addItemWithTitle:@"Hide Others" action:@selector(hideOtherApplications:) keyEquivalent:@"h"].keyEquivalentModifierMask = cmd | NSEventModifierFlagOption;
    [app addItemWithTitle:@"Show All" action:@selector(unhideAllApplications:) keyEquivalent:@""];
    [app addItem:NSMenuItem.separatorItem];
    // the window goes, the menu-bar item stays; quitting for good is over there
    [app addItemWithTitle:@"Close to Menu Bar" action:@selector(terminate:) keyEquivalent:@"q"];

    NSMenu *file = [self on:bar menu:@"File"];
    [self in:file add:@"Find a Process\u2026" says:@"find" key:@"f" mods:cmd];
    [self in:file add:@"Show All\u2026" says:@"all" key:@"a" mods:cmd | NSEventModifierFlagShift];
    [self in:file add:@"Freeze the Picture" says:@"pause" key:@"" mods:0];
    [file addItem:NSMenuItem.separatorItem];
    [self in:file add:@"Open in Terminal" does:@selector(terminal:)];
    [file addItem:NSMenuItem.separatorItem];
    [file addItemWithTitle:@"Close" action:@selector(performClose:) keyEquivalent:@"w"];

    NSMenu *edit = [self on:bar menu:@"Edit"];
    [self in:edit add:@"Paste" says:@"paste" key:@"v" mods:cmd];

    NSMenu *view = [self on:bar menu:@"View"];
    NSArray<NSString *> *pages = @[ @"Overview", @"Apps", @"Processes", @"CPU", @"Memory", @"Disks", @"Network", @"Graphics", @"Sensors", @"Users" ];
    for (NSUInteger i = 0; i < pages.count; ++i)
        [self in:view add:pages[i] says:pages[i].lowercaseString key:i < 9 ? [NSString stringWithFormat:@"%lu", (unsigned long)i + 1] : @"" mods:cmd];
    [view addItem:NSMenuItem.separatorItem];
    [self in:view add:@"Larger Text" says:@"larger" key:@"+" mods:cmd];
    [self in:view add:@"Smaller Text" says:@"smaller" key:@"-" mods:cmd];
    [self in:view add:@"Normal Text" says:@"normal" key:@"0" mods:cmd];
    [view addItem:NSMenuItem.separatorItem];
    [view addItemWithTitle:@"Enter Full Screen" action:@selector(toggleFullScreen:) keyEquivalent:@"f"].keyEquivalentModifierMask = cmd | NSEventModifierFlagControl;

    NSMenu *win = [self on:bar menu:@"Window"];
    [win addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
    [win addItemWithTitle:@"Zoom" action:@selector(performZoom:) keyEquivalent:@""];
    [win addItem:NSMenuItem.separatorItem];
    [win addItemWithTitle:@"Bring All to Front" action:@selector(arrangeInFront:) keyEquivalent:@""];

    NSMenu *help = [self on:bar menu:@"Help"];
    [self in:help add:@"Keyboard Shortcuts" says:@"keys" key:@"/" mods:cmd];
    [help addItem:NSMenuItem.separatorItem];
    [self in:help add:@"Rockbottom on GitHub" does:@selector(github:)];
    [self in:help add:@"Report a Problem\u2026" does:@selector(report:)];
    NSApp.mainMenu = bar;
    NSApp.windowsMenu = win;
    NSApp.helpMenu = help;
}

- (BOOL)validateMenuItem:(NSMenuItem *)i {
    if (i.action == @selector(toggleDock:)) i.state = self.liveDock ? NSControlStateValueOn : NSControlStateValueOff;
    return YES;
}
- (void)toggleDock:(id)s {
    [self.prefs setBool:self.liveDock forKey:@"plainDockIcon"];
    _drawnAt = 0;
    NSApp.applicationIconImage = iconImage(NULL, 0, 0);
}
- (void)install:(id)s {
    const BOOL ok = g_hooks->install();
    NSAlert *a = [NSAlert new];
    a.messageText = ok ? @"Rockbottom is in your Applications" : @"Rockbottom couldn't be added";
    a.informativeText = ok ? @"Open it from there, from Spotlight, or by typing rb. Run this again after updating rb."
                           : @"Neither /Applications nor the one in your home folder could be written to.";
    a.icon = iconImage(NULL, 0, 0);
    [a beginSheetModalForWindow:g_window completionHandler:nil];
}
- (void)github:(id)s { rb_mac_browse("https://github.com/1ay1/rockbottom"); }
- (void)report:(id)s { rb_mac_browse("https://github.com/1ay1/rockbottom/issues/new"); }

- (void)terminal:(id)s {
    rb_mac_open_terminal(text(g_hooks->exe), text(g_hooks->support_dir), ^(NSString *why) {
        NSAlert *a = [NSAlert new];
        a.messageText = @"Couldn't open a terminal";
        a.informativeText = why;
        a.icon = iconImage(NULL, 0, 0);
        [a beginSheetModalForWindow:g_window completionHandler:nil];
    });
}

// ── the Dock ──

- (NSMenu *)dockMenu {
    NSMenu *m = [NSMenu new];
    for (NSString *p in @[ @"Overview", @"Processes", @"CPU", @"Memory", @"Network" ]) [self in:m add:p says:p.lowercaseString key:@"" mods:0];
    [m addItem:NSMenuItem.separatorItem];
    [self in:m add:@"Find a Process\u2026" says:@"find" key:@"" mods:0];
    return m;
}

// The bars move with the machine. Only a visible change is drawn, and never
// more than every other second: the Dock redraws for each one.
- (void)load:(const float *)cpu count:(int)n health:(int)health {
    if (!self.liveDock || n < 8) return;
    const NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
    if (now - _drawnAt < 2) return;
    float v[8];
    BOOL same = _drawnAt > 0 && health == _shownHealth;
    for (int i = 0; i < 8; ++i) {
        v[i] = roundf(MIN(MAX(cpu[n - 8 + i], 0), 1) * 24) / 24;
        same &= v[i] == _shown[i];
    }
    if (same) return;
    memcpy(_shown, v, sizeof v);
    _shownHealth = health;
    _drawnAt = now;
    NSApp.applicationIconImage = iconImage(v, 8, health);
}

// ── what the system says ──

- (void)appearance:(NSNotification *)n {
    dispatch_async(dispatch_get_main_queue(), ^{ say(rb_mac_dark() ? @"dark" : @"light"); });   // the setting follows its own news
}
- (void)asked:(NSNotification *)n {
    if ([n.userInfo[@"pid"] intValue] != NSProcessInfo.processInfo.processIdentifier) return;
    if (g_window.miniaturized) [g_window deminiaturize:nil];
    [NSApp unhide:nil];
    [g_window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    NSString *where = n.object;
    if (where.length) say(where);
}
- (void)enteredFull:(NSNotification *)n { g_full = YES; }
- (void)leftFull:(NSNotification *)n { g_full = NO; }
@end

static NSMenu *dockMenu(id self, SEL s, NSApplication *app) { return [g_me dockMenu]; }
static BOOL reopen(id self, SEL s, NSApplication *app, BOOL visible) {
    if (g_window.miniaturized) [g_window deminiaturize:nil];
    [g_window makeKeyAndOrderFront:nil];
    return NO;
}

void rb_mac_opened(const RbMacHooks *hooks) {
    @autoreleasepool {
        g_hooks = hooks;
        // The menu-bar item may be up already, started from somewhere else.
        NSString *from = text(getenv("RB_TRAY_TERMINAL"));
        if (from.length) [[[NSUserDefaults alloc] initWithSuiteName:@RB_MAC_PREFS] setObject:from forKey:@"terminal"];
        g_me = [RbDesk new];
        for (NSWindow *w in NSApp.windows) if (w.contentView && (w.styleMask & NSWindowStyleMaskTitled)) { g_window = w; break; }
        if (!g_window) return;
        [g_me buildMenus];
        NSApp.applicationIconImage = iconImage(NULL, 0, 0);

        // the window's own ground runs up under the title bar
        NSView *content = g_window.contentView;
        g_window.styleMask |= NSWindowStyleMaskFullSizeContentView;
        g_window.titlebarAppearsTransparent = YES;
        g_window.titleVisibility = NSWindowTitleHidden;
        g_window.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
        [g_window makeFirstResponder:content];
        [g_window setFrameAutosaveName:@"main"];   // opens where and as large as it was left

        // mayag's delegate answers for quitting; the Dock's questions go to us
        Class delegate = [(NSObject *)NSApp.delegate class];
        if (delegate) {
            class_addMethod(delegate, @selector(applicationDockMenu:), (IMP)dockMenu, "@@:@");
            class_addMethod(delegate, @selector(applicationShouldHandleReopen:hasVisibleWindows:), (IMP)reopen, "c@:@c");
        }
        NSNotificationCenter *here = NSNotificationCenter.defaultCenter;
        [here addObserver:g_me selector:@selector(enteredFull:) name:NSWindowWillEnterFullScreenNotification object:g_window];
        [here addObserver:g_me selector:@selector(leftFull:) name:NSWindowWillExitFullScreenNotification object:g_window];
        NSDistributedNotificationCenter *all = NSDistributedNotificationCenter.defaultCenter;
        [all addObserver:g_me selector:@selector(appearance:) name:@"AppleInterfaceThemeChangedNotification" object:nil
            suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
        [all addObserver:g_me selector:@selector(asked:) name:kShow object:nil suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
    }
}

void rb_mac_load(const float *cpu, int n, int health) { @autoreleasepool { [g_me load:cpu count:n health:health]; } }

void rb_mac_dress(bool dark, float r, float g, float b) {
    @autoreleasepool {
        g_window.appearance = [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
        g_window.backgroundColor = [NSColor colorWithSRGBRed:r green:g blue:b alpha:1];
    }
}

bool rb_mac_dark(void) {
    @autoreleasepool {
        return [[NSUserDefaults.standardUserDefaults persistentDomainForName:NSGlobalDomain][@"AppleInterfaceStyle"] isEqualToString:@"Dark"];
    }
}
bool rb_mac_still(void) { return NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion; }
float rb_mac_inset(void) { return !g_window || g_full ? 0 : (float)(g_window.frame.size.height - g_window.contentLayoutRect.size.height); }

void rb_mac_browse(const char *url) {
    @autoreleasepool { [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:text(url)]]; }
}

// Editors open .command files too, to edit them, and some have a terminal rb
// can be started from. Only a terminal says it plays the "Shell" role.
static BOOL isTerminal(NSURL *app) {
    if (!app) return NO;
    for (NSDictionary *type in [[NSBundle bundleWithURL:app] objectForInfoDictionaryKey:@"CFBundleDocumentTypes"])
        if ([type[@"CFBundleTypeRole"] isEqual:@"Shell"]) return YES;
    return NO;
}

static NSString *lastTerminal(void) { return [[[NSUserDefaults alloc] initWithSuiteName:@RB_MAC_PREFS] stringForKey:@"terminal"]; }

// These ask before running a script, every time, or can't open one at all. They
// take the command as arguments instead; nil for the rest.
static NSArray<NSString *> *argumentsBefore(NSString *terminal) {
    return terminal ? @{
        @"net.kovidgoyal.kitty" : @[ @"-o", @"macos_quit_when_last_window_closed=yes", @"--directory", NSHomeDirectory() ],
        @"com.mitchellh.ghostty" : @[ @"-e" ],
        @"org.alacritty" : @[ @"-e" ],
        @"com.github.wez.wezterm" : @[ @"start", @"--" ],
    }[terminal] : nil;
}

static NSURL *terminalFor(NSURL *script) {
    NSWorkspace *ws = NSWorkspace.sharedWorkspace;
    NSString *want = lastTerminal();
    NSArray<NSURL *> *apps = CFBridgingRelease(LSCopyApplicationURLsForURL((__bridge CFURLRef)script, kLSRolesAll));
    if (want.length)
        for (NSURL *u in apps)
            if ([[NSBundle bundleWithURL:u].bundleIdentifier isEqualToString:want] && isTerminal(u)) return u;
    NSURL *usual = [ws URLForApplicationToOpenURL:script];
    return isTerminal(usual) ? usual : [ws URLForApplicationWithBundleIdentifier:@"com.apple.Terminal"];
}

// A .command file is how macOS says "run this in a terminal". It needs no
// Automation permission and works with any terminal that registers for it.
void rb_mac_open_terminal(NSString *exe, NSString *dir, void (^failed)(NSString *)) {
    static NSTimeInterval last = -10;
    const NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
    if (now - last < 1) return;   // a double click is one request
    last = now;
    NSWorkspace *ws = NSWorkspace.sharedWorkspace;
    NSWorkspaceOpenConfiguration *how = [NSWorkspaceOpenConfiguration configuration];
    void (^opened)(NSRunningApplication *, NSError *) = ^(NSRunningApplication *a, NSError *e) {
        if (e) dispatch_async(dispatch_get_main_queue(), ^{ failed(e.localizedDescription); });
    };
    NSString *mine = lastTerminal();
    NSArray<NSString *> *before = argumentsBefore(mine);
    NSURL *direct = before ? [ws URLForApplicationWithBundleIdentifier:mine] : nil;
    if (direct) {
        how.createsNewApplicationInstance = YES;   // a running one wouldn't see the arguments
        how.arguments = [before arrayByAddingObjectsFromArray:@[ exe, @"--tui" ]];
        [ws openApplicationAtURL:direct configuration:how completionHandler:opened];
        return;
    }
    NSString *sh = [NSString stringWithFormat:@"#!/bin/sh\ncd\nclear\nexec '%@' --tui\n", [exe stringByReplacingOccurrencesOfString:@"'" withString:@"'\\''"]];
    NSURL *script = [NSURL fileURLWithPath:[dir stringByAppendingPathComponent:@"rockbottom.command"]];
    NSError *err = nil;
    if (![sh writeToURL:script atomically:YES encoding:NSUTF8StringEncoding error:&err] ||
        ![NSFileManager.defaultManager setAttributes:@{NSFilePosixPermissions : @0700} ofItemAtPath:script.path error:&err]) {
        failed(err.localizedDescription ?: @"The script that starts it couldn't be written.");
        return;
    }
    NSURL *app = terminalFor(script);
    if (!app) { failed(@"No terminal app was found on this Mac."); return; }
    [ws openURLs:@[ script ] withApplicationAtURL:app configuration:how completionHandler:opened];
}

void rb_mac_title_clicked_twice(void) {
    @autoreleasepool {
        if (!g_window || g_full) return;
        NSUserDefaults *d = NSUserDefaults.standardUserDefaults;
        NSString *want = [d stringForKey:@"AppleActionOnDoubleClick"];
        if (!want.length && [d boolForKey:@"AppleMiniaturizeOnDoubleClick"]) want = @"Minimize";
        if ([want isEqualToString:@"None"]) return;
        const BOOL away = [want isEqualToString:@"Minimize"];
        // not from inside the click: the window animates to its new size
        dispatch_async(dispatch_get_main_queue(), ^{
            if (away) [g_window performMiniaturize:nil];
            else [g_window performZoom:nil];
        });
    }
}

void rb_mac_ask(int pid, const char *where) {
    @autoreleasepool {
        [NSDistributedNotificationCenter.defaultCenter postNotificationName:kShow object:text(where) userInfo:@{@"pid" : @(pid)} deliverImmediately:YES];
        [[NSRunningApplication runningApplicationWithProcessIdentifier:pid] activateWithOptions:NSApplicationActivateIgnoringOtherApps];
    }
}
