// tray/mac_ui.m — the AppKit half of the macOS menu-bar extra (see mac_ui.h).
//
// One status item, one popover with a single custom-drawn view. Sampling runs
// on its own queue; the main thread only draws. Nothing here animates: a
// monitor that keeps the GPU awake is part of the problem it's describing.

#import <AppKit/AppKit.h>
#import <CoreServices/CoreServices.h>
#import "mac_ui.h"
#import "../mac/app.h"

#if !__has_feature(objc_arc)
#error mac_ui.m needs -fobjc-arc
#endif

// ── small helpers ───────────────────────────────────────────────────────────

static NSString *str(const char *c) { return [NSString stringWithUTF8String:c] ?: @""; }

static NSString *bytesText(uint64_t v) {
    char b[32];
    rb_tray_format_bytes(v, b, sizeof b);
    return str(b);
}
static NSString *rateText(double v) {
    char b[32];
    rb_tray_format_rate(v, b, sizeof b);
    return str(b);
}
static NSString *pctText(double fraction) {
    return [NSString stringWithFormat:@"%.0f%%", MIN(MAX(fraction, 0), 1) * 100];
}
static NSString *durationText(uint64_t sec) {
    const unsigned long long d = sec / 86400, h = sec / 3600 % 24, m = sec / 60 % 60;
    if (d) return [NSString stringWithFormat:@"%llud %lluh", d, h];
    if (h) return [NSString stringWithFormat:@"%lluh %llum", h, m];
    return [NSString stringWithFormat:@"%llum", m];
}

static NSColor *healthColor(int health) {
    switch (health) {
        case 0:  return NSColor.systemGreenColor;
        case 1:  return NSColor.systemYellowColor;
        case 2:  return NSColor.systemOrangeColor;
        default: return NSColor.systemRedColor;
    }
}

static NSFont *digits(CGFloat size, NSFontWeight w) { return [NSFont monospacedDigitSystemFontOfSize:size weight:w]; }

// The window's own colours, one per subject, in light and in dark.
typedef NS_ENUM(NSInteger, Subject) { SubCpu, SubMem, SubGpu, SubDisk, SubWrite, SubRx, SubTx, SubEff, SubjectCount };
static NSColor *hue(Subject s) {
    static NSColor *made[SubjectCount];
    if (made[s]) return made[s];
    static const unsigned kDark[] = {0x6EA8FF, 0xB98CFF, 0x5BE38E, 0x5CD5FF, 0xFF7AC6, 0x3FE0C5, 0xFF9F5A, 0x3FE0C5};
    static const unsigned kLight[] = {0x2563EB, 0x7C3AED, 0x15803D, 0x0284C7, 0xC026A3, 0x0F766E, 0xC2570C, 0x0F766E};
    NSColor *(^of)(unsigned) = ^(unsigned v) { return [NSColor colorWithSRGBRed:(v >> 16 & 255) / 255.0 green:(v >> 8 & 255) / 255.0 blue:(v & 255) / 255.0 alpha:1]; };
    NSColor *dark = of(kDark[s]), *light = of(kLight[s]);
    made[s] = [NSColor colorWithName:nil dynamicProvider:^NSColor *(NSAppearance *a) {
        return [[a bestMatchFromAppearancesWithNames:@[ NSAppearanceNameAqua, NSAppearanceNameDarkAqua ]] isEqualToString:NSAppearanceNameDarkAqua] ? dark : light;
    }];
    return made[s];
}
// A load as a colour, by the window's rule: calm with headroom, then a step to
// amber, shading into red.
static NSColor *loadColor(NSColor *calm, double v) {
    return v < 0.75 ? calm : v < 0.88 ? NSColor.systemOrangeColor : NSColor.systemRedColor;
}

static void drawText(NSString *s, NSRect r, NSFont *font, NSColor *color, NSTextAlignment align) {
    NSMutableParagraphStyle *p = [NSMutableParagraphStyle new];
    p.alignment = align;
    p.lineBreakMode = NSLineBreakByTruncatingTail;
    [s drawInRect:r withAttributes:@{NSFontAttributeName : font,
                                     NSForegroundColorAttributeName : color,
                                     NSParagraphStyleAttributeName : p}];
}

static void fillRound(NSRect r, CGFloat radius, NSColor *c) {
    if (r.size.width <= 0 || r.size.height <= 0) return;
    radius = MIN(radius, MIN(r.size.width, r.size.height) / 2);
    [c setFill];
    [[NSBezierPath bezierPathWithRoundedRect:r xRadius:radius yRadius:radius] fill];
}

// The window's dial: 270 degrees, open at the bottom, brighter toward its end.
// `down` says which way y grows.
static void dial(NSPoint c, CGFloat r, CGFloat thick, double v, NSColor *tone, NSColor *track, BOOL down) {
    v = MIN(MAX(v, 0), 1);
    const CGFloat start = (down ? 135 : 225) * M_PI / 180, way = (down ? 1 : -1) * 1.5 * M_PI;
    CGContextRef cg = NSGraphicsContext.currentContext.CGContext;
    CGContextSaveGState(cg);
    CGContextSetLineWidth(cg, thick);
    CGContextSetLineCap(cg, kCGLineCapRound);
    [track setStroke];
    CGContextAddArc(cg, c.x, c.y, r, start, start + way, !down);
    CGContextStrokePath(cg);
    if (v >= 0.01) {   // the arc cut out of one gradient, so it has no seams
        const CGFloat end = start + way * v;
        CGContextAddArc(cg, c.x, c.y, r, start, end, !down);
        CGContextReplacePathWithStrokedPath(cg);
        CGContextClip(cg);
        const NSPoint a = NSMakePoint(c.x + r * cos(start), c.y + r * sin(start)), b = NSMakePoint(c.x + r * cos(end), c.y + r * sin(end));
        [[[NSGradient alloc] initWithStartingColor:[tone colorWithAlphaComponent:0.50] endingColor:tone]
            drawFromPoint:a toPoint:b options:NSGradientDrawsBeforeStartingLocation | NSGradientDrawsAfterEndingLocation];
    }
    CGContextRestoreGState(cg);
}

// ── the menu-bar icon ───────────────────────────────────────────────────────

typedef NS_ENUM(NSInteger, IconStyle) { IconGraph, IconNumbers, IconMeters, IconNetwork, IconLogo, IconStyleCount };

static NSString *iconStyleName(IconStyle s) {
    switch (s) {
        case IconNumbers: return @"CPU and Memory %";
        case IconMeters:  return @"CPU, Memory and GPU Dials";
        case IconNetwork: return @"Network Speed";
        case IconLogo:    return @"Logo Only";
        default:          return @"CPU History and Memory";
    }
}

// Every style has a fixed width, so the neighbouring items never shuffle. A
// template image takes the menu bar's own colour; it only turns coloured when
// the verdict says something is wrong.
static NSImage *statusImage(IconStyle style, const RbTraySnap *s) {
    enum { kBars = 9 };
    float bars[kBars] = {0};
    for (int i = 0; i < kBars && i < s->cpu_hist_len; ++i) bars[kBars - 1 - i] = s->cpu_hist[s->cpu_hist_len - 1 - i];
    NSData *history = [NSData dataWithBytes:bars length:sizeof bars];
    const double cpu = MIN(MAX(s->cpu, 0), 1), gpu = s->gpu_known ? MIN(MAX(s->gpu, 0), 1) : -1;
    const double mem = s->mem_total ? (double)s->mem_used / (double)s->mem_total : 0;
    const int health = s->health;
    NSString *up = rateText(s->net_tx), *down = rateText(s->net_rx);

    const CGFloat H = 16;
    const CGFloat widths[IconStyleCount] = {33, 53, gpu >= 0 ? 52 : 34, 50, 17};
    NSImage *img = [NSImage imageWithSize:NSMakeSize(widths[style], H) flipped:NO drawingHandler:^BOOL(NSRect r) {
        const BOOL alert = health >= 2;
        NSColor *ink = alert ? NSColor.labelColor : NSColor.blackColor;
        NSColor *hot = alert ? healthColor(health) : ink;
        NSColor *faint = [ink colorWithAlphaComponent:0.25];
        const CGFloat W = r.size.width;
        // A vertical gauge, filled from the bottom.
        void (^gauge)(CGFloat, CGFloat, double, NSColor *) = ^(CGFloat x, CGFloat w, double v, NSColor *c) {
            fillRound(NSMakeRect(x, 1, w, H - 2), 1.5, faint);
            fillRound(NSMakeRect(x, 1, w, MAX(1.5, (H - 2) * v)), 1.5, c);
        };
        switch (style) {
            case IconNumbers: {
                NSFont *cap = [NSFont systemFontOfSize:7 weight:NSFontWeightSemibold], *num = digits(10, NSFontWeightSemibold);
                NSColor *dim = [ink colorWithAlphaComponent:0.7];
                drawText(@"CPU", NSMakeRect(0, 8, 26, 9), cap, dim, NSTextAlignmentCenter);
                drawText(pctText(cpu), NSMakeRect(-2, -2, 30, 12), num, hot, NSTextAlignmentCenter);
                drawText(@"MEM", NSMakeRect(27, 8, 26, 9), cap, dim, NSTextAlignmentCenter);
                drawText(pctText(mem), NSMakeRect(25, -2, 30, 12), num, ink, NSTextAlignmentCenter);
                break;
            }
            case IconMeters: {
                const double v[3] = {cpu, mem, gpu};
                for (int i = 0; i < 3 && v[i] >= 0; ++i) dial(NSMakePoint(8 + i * 18, 7), 6, 2.75, v[i], i ? ink : hot, faint, NO);
                break;
            }
            case IconLogo: {
                static const CGFloat kSlope[] = {1, 0.76, 0.54, 0.34, 0.18, 0.18};
                for (int i = 0; i < 6; ++i) fillRound(NSMakeRect(i * 3, 1, 2, (H - 2) * kSlope[i]), 0.75, hot);
                break;
            }
            case IconNetwork: {
                NSFont *f = digits(8.5, NSFontWeightMedium);
                drawText(@"\u2191", NSMakeRect(0, 6, 9, 11), f, hot, NSTextAlignmentLeft);
                drawText(up, NSMakeRect(6, 6, W - 6, 11), f, hot, NSTextAlignmentRight);
                drawText(@"\u2193", NSMakeRect(0, -2, 9, 11), f, hot, NSTextAlignmentLeft);
                drawText(down, NSMakeRect(6, -2, W - 6, 11), f, hot, NSTextAlignmentRight);
                break;
            }
            default: {   // the logo's mountain, made of the last seconds; flat when the machine is
                const float *h = history.bytes;
                for (int i = 0; i < kBars; ++i)
                    fillRound(NSMakeRect(i * 3, 1, 2, MAX(2, round((H - 2) * MIN(MAX(h[i], 0), 1) * 2) / 2)), 0.75, hot);
                gauge(29, 4, mem, ink);
                break;
            }
        }
        return YES;
    }];
    img.template = health < 2;
    return img;
}

// ── the panel ───────────────────────────────────────────────────────────────

typedef NS_ENUM(NSInteger, HitKind) { HitNone, HitTabCpu, HitTabMem, HitMinute, HitHour, HitMoment, HitRow, HitQuit, HitOpen, HitOptions, HitDial, HitHead, HitCpu, HitCard, HitBattery, HitAll };
typedef struct { HitKind kind; int row; } Hit;

@protocol PanelActions <NSObject>
- (void)panelOpen:(NSString *)where;
- (void)panelClose;
- (void)panelShowOptionsAt:(NSPoint)p inView:(NSView *)v;
- (void)panelShowMenuFor:(RbTrayProc)proc at:(NSPoint)p inView:(NSView *)v;
- (void)panelQuit:(RbTrayProc)proc;
- (BOOL)panelCanQuit:(const RbTrayProc *)proc;
@end

static const CGFloat kW = 340, kPad = 12, kGap = 8, kRowH = 26;

@interface PanelView : NSView
@property(nonatomic, weak) id<PanelActions> actions;
@property(nonatomic) BOOL byMemory;
@property(nonatomic) BOOL byHour;   // the CPU graph spans an hour, not a minute
@property(nonatomic) BOOL frozen;   // a menu is open on a row: it must not move
- (void)show:(const RbTraySnap *)snap;
- (void)setHover:(Hit)h;
@end

@implementation PanelView {
    RbTraySnap _s;
    RbTrayProc _rows[RB_TRAY_PROCS];
    int _nrows;
    Hit _hover;
    NSCache<NSString *, NSImage *> *_icons;
}

- (instancetype)init {
    self = [super initWithFrame:NSMakeRect(0, 0, kW, 100)];
    _icons = [NSCache new];
    _icons.countLimit = 128;
    [self addTrackingArea:[[NSTrackingArea alloc]
                              initWithRect:NSZeroRect
                                   options:NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited |
                                           NSTrackingActiveAlways | NSTrackingInVisibleRect
                                     owner:self
                                  userInfo:nil]];
    return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { return YES; }

// ── layout: one place, used by drawing and hit-testing alike ──

- (NSRect)headRect { return NSMakeRect(kPad, 10, kW - 2 * kPad, 42); }
- (NSRect)dialRect:(int)i {   // 0 cpu, 1 memory, 2 gpu, 3 disk
    const CGFloat w = (kW - 2 * kPad - 3 * kGap) / 4;
    return NSMakeRect(kPad + i * (w + kGap), NSMaxY(self.headRect) + kGap, w, 92);
}
- (NSRect)cpuCard { return NSMakeRect(kPad, NSMaxY([self dialRect:0]) + kGap, kW - 2 * kPad, 122); }
- (NSRect)spanRect:(int)i {   // 0 minute, 1 hour
    const NSRect c = self.cpuCard;
    return NSMakeRect(c.origin.x + 10 + i * 26, c.origin.y + 27, 26, 15);
}
- (NSRect)cpuGraphRect {
    const NSRect c = self.cpuCard;
    return NSMakeRect(c.origin.x + 10, c.origin.y + 48, c.size.width - 20, 40);
}
- (NSRect)smallCard:(int)i {   // 0 memory, 1 traffic
    const CGFloat w = (kW - 2 * kPad - kGap) / 2;
    return NSMakeRect(kPad + i * (w + kGap), NSMaxY(self.cpuCard) + kGap, w, 76);
}
- (NSRect)batteryCard {
    return NSMakeRect(kPad, NSMaxY([self smallCard:1]) + kGap, kW - 2 * kPad, !_s.bat_present ? 0 : _s.drain_minutes >= 0 ? 60 : 30);
}
- (NSRect)procCard {
    const NSRect b = self.batteryCard;
    return NSMakeRect(kPad, NSMaxY(b) + (_s.bat_present ? kGap : 0), kW - 2 * kPad, 34 + RB_TRAY_PROCS * kRowH + 28);
}
- (NSRect)allRect {
    const NSRect c = self.procCard;
    return NSMakeRect(c.origin.x + 4, NSMaxY(c) - 27, c.size.width - 8, 23);
}
- (NSRect)rowRect:(int)i {
    const NSRect c = self.procCard;
    return NSMakeRect(c.origin.x + 4, c.origin.y + 34 + i * kRowH, c.size.width - 8, kRowH);
}
- (NSRect)quitRect:(int)i {
    const NSRect r = [self rowRect:i];
    return NSMakeRect(NSMaxX(r) - 24, r.origin.y + 3, 20, 20);
}
- (NSRect)tabRect:(int)i {
    const NSRect c = self.procCard;
    return NSMakeRect(NSMaxX(c) - 10 - (2 - i) * 62, c.origin.y + 8, 62, 20);
}
- (NSRect)openRect { return NSMakeRect(kPad, NSMaxY(self.procCard) + kGap, 150, 26); }
- (NSRect)optionsRect { return NSMakeRect(kW - kPad - 34, NSMaxY(self.procCard) + kGap, 34, 26); }
- (NSSize)fittingSize { return NSMakeSize(kW, NSMaxY(self.openRect) + 10); }

- (Hit)hitAt:(NSPoint)p {
    if (NSPointInRect(p, [self tabRect:0])) return (Hit){HitTabCpu, 0};
    if (NSPointInRect(p, [self tabRect:1])) return (Hit){HitTabMem, 0};
    if (NSPointInRect(p, [self spanRect:0])) return (Hit){HitMinute, 0};
    if (NSPointInRect(p, [self spanRect:1])) return (Hit){HitHour, 0};
    const NSRect g = self.cpuGraphRect;
    if (self.byHour && NSPointInRect(p, g)) {
        const int i = (int)((p.x - g.origin.x) / g.size.width * RB_TRAY_MOMENTS);
        return (Hit){HitMoment, MIN(MAX(i, 0), RB_TRAY_MOMENTS - 1)};
    }
    for (int i = 0; i < _nrows; ++i) {
        if (!NSPointInRect(p, [self rowRect:i])) continue;
        const BOOL quit = NSPointInRect(p, [self quitRect:i]) && [self.actions panelCanQuit:&_rows[i]];
        return (Hit){quit ? HitQuit : HitRow, i};
    }
    if (NSPointInRect(p, self.openRect)) return (Hit){HitOpen, 0};
    if (NSPointInRect(p, self.optionsRect)) return (Hit){HitOptions, 0};
    if (NSPointInRect(p, self.allRect)) return (Hit){HitAll, 0};
    if (NSPointInRect(p, self.headRect)) return (Hit){HitHead, 0};
    if (NSPointInRect(p, self.cpuCard)) return (Hit){HitCpu, 0};
    if (_s.bat_present && NSPointInRect(p, self.batteryCard)) return (Hit){HitBattery, 0};
    for (int i = 0; i < 4; ++i) if (NSPointInRect(p, [self dialRect:i])) return (Hit){HitDial, i};
    for (int i = 0; i < 2; ++i) if (NSPointInRect(p, [self smallCard:i])) return (Hit){HitCard, i};
    return (Hit){HitNone, 0};
}

// ── data ──

- (void)show:(const RbTraySnap *)snap {
    _s = *snap;
    const BOOL held = self.frozen || _hover.kind == HitRow || _hover.kind == HitQuit;
    [self takeRowsKeepingOrder:held];
    self.accessibilityLabel = [NSString stringWithFormat:@"%@. CPU %@, memory %@ of %@.", str(_s.headline),
                               pctText(_s.cpu), bytesText(_s.mem_used), bytesText(_s.mem_total)];
    if (!NSEqualSizes(self.frame.size, self.fittingSize)) [self setFrameSize:self.fittingSize];
    self.needsDisplay = YES;
}

// While the pointer is on the list the rows stay put and only their figures
// change. Otherwise the row under a click could become another process between
// aiming and clicking.
- (void)takeRowsKeepingOrder:(BOOL)keep {
    const RbTrayProc *src = self.byMemory ? _s.by_mem : _s.by_cpu;
    const int n = self.byMemory ? _s.by_mem_len : _s.by_cpu_len;
    if (!keep || _nrows == 0) {
        memcpy(_rows, src, sizeof(RbTrayProc) * (size_t)n);
        _nrows = n;
        return;
    }
    for (int i = 0; i < _nrows; ++i) {
        for (int j = 0; j < RB_TRAY_PROCS * 2; ++j) {
            const BOOL second = j >= RB_TRAY_PROCS;
            const int k = j % RB_TRAY_PROCS;
            if (k >= (second ? _s.by_mem_len : _s.by_cpu_len)) continue;
            const RbTrayProc *p = second ? &_s.by_mem[k] : &_s.by_cpu[k];
            if (strcmp(p->path, _rows[i].path) != 0) continue;
            _rows[i] = *p;
            break;
        }
    }
}

// ── input ──

- (void)setHover:(Hit)h {
    if (h.kind == _hover.kind && h.row == _hover.row) return;
    _hover = h;
    self.needsDisplay = YES;
}
- (void)mouseMoved:(NSEvent *)e { [self setHover:[self hitAt:[self convertPoint:e.locationInWindow fromView:nil]]]; }
- (void)mouseExited:(NSEvent *)e { [self setHover:(Hit){HitNone, 0}]; }

- (void)mouseDown:(NSEvent *)e {
    const NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    const Hit h = [self hitAt:p];
    switch (h.kind) {
        case HitTabCpu:
        case HitTabMem:
            self.byMemory = h.kind == HitTabMem;
            [self takeRowsKeepingOrder:NO];
            self.needsDisplay = YES;
            break;
        case HitMinute:
        case HitHour:
            self.byHour = h.kind == HitHour;
            self.needsDisplay = YES;
            break;
        case HitMoment:  break;   // pointing is enough
        case HitRow:     [self.actions panelOpen:[NSString stringWithFormat:@"app:%d", _rows[h.row].pid]]; break;
        case HitQuit:    [self.actions panelQuit:_rows[h.row]]; break;
        case HitOpen:    [self.actions panelOpen:@""]; break;
        case HitHead:    [self.actions panelOpen:@"findings"]; break;
        case HitDial:    [self.actions panelOpen:@[ @"cpu", @"memory", @"graphics", @"disks" ][(NSUInteger)h.row]]; break;
        case HitCpu:     [self.actions panelOpen:@"cpu"]; break;
        case HitCard:    [self.actions panelOpen:h.row ? @"network" : @"memory"]; break;
        case HitBattery: [self.actions panelOpen:@"sensors"]; break;
        case HitAll:     [self.actions panelOpen:@"all-apps"]; break;
        case HitOptions: [self.actions panelShowOptionsAt:NSMakePoint(NSMinX(self.optionsRect), NSMaxY(self.optionsRect) + 4) inView:self]; break;
        case HitNone:    break;
    }
}
- (void)rightMouseDown:(NSEvent *)e {
    const NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    const Hit h = [self hitAt:p];
    if (h.kind == HitRow || h.kind == HitQuit) [self menuForRow:h.row at:p];
}
- (void)menuForRow:(int)i at:(NSPoint)p {
    self.frozen = YES;
    [self.actions panelShowMenuFor:_rows[i] at:p inView:self];   // returns when the menu closes
    self.frozen = NO;
}
- (void)keyDown:(NSEvent *)e {
    if (e.keyCode == 53) [self.actions panelClose];   // Esc
    else [super keyDown:e];
}

// ── drawing ──

static void card(NSRect r, BOOL hot) { fillRound(r, 10, [NSColor.labelColor colorWithAlphaComponent:hot ? 0.095 : 0.055]); }
- (BOOL)over:(HitKind)k row:(int)i { return _hover.kind == k && _hover.row == i; }

static void cardTitle(NSRect r, NSString *title, NSString *value) {
    drawText(title, NSMakeRect(r.origin.x + 10, r.origin.y + 8, r.size.width - 20, 15),
             [NSFont systemFontOfSize:11 weight:NSFontWeightSemibold], NSColor.secondaryLabelColor, NSTextAlignmentLeft);
    drawText(value, NSMakeRect(r.origin.x + 10, r.origin.y + 5, r.size.width - 20, 19), digits(15, NSFontWeightSemibold),
             NSColor.labelColor, NSTextAlignmentRight);
}

static void caption(NSString *s, NSRect r, NSTextAlignment a) {
    drawText(s, r, digits(10, NSFontWeightRegular), NSColor.secondaryLabelColor, a);
}

// A filled history line, newest at the right edge, scaled so `top` is full height.
static void graph(NSRect r, const float *v, int n, double top, NSColor *color) {
    if (n < 2 || top <= 0) return;
    const CGFloat step = r.size.width / (RB_TRAY_HIST - 1), x0 = NSMaxX(r) - (n - 1) * step;
    NSBezierPath *line = [NSBezierPath bezierPath];
    for (int i = 0; i < n; ++i) {
        const CGFloat f = (CGFloat)MIN(MAX(v[i] / top, 0), 1);
        const NSPoint p = NSMakePoint(x0 + i * step, NSMaxY(r) - f * r.size.height);
        if (i) [line lineToPoint:p]; else [line moveToPoint:p];
    }
    NSBezierPath *area = [line copy];
    [area lineToPoint:NSMakePoint(NSMaxX(r), NSMaxY(r))];
    [area lineToPoint:NSMakePoint(x0, NSMaxY(r))];
    [area closePath];
    NSGradient *g = [[NSGradient alloc] initWithStartingColor:[color colorWithAlphaComponent:0.45]
                                                  endingColor:[color colorWithAlphaComponent:0.05]];
    [g drawInBezierPath:area angle:90];
    [color setStroke];
    line.lineWidth = 1.5;
    line.lineJoinStyle = NSLineJoinStyleRound;
    [line stroke];
    // now
    const NSPoint end = NSMakePoint(NSMaxX(r), NSMaxY(r) - (CGFloat)MIN(MAX(v[n - 1] / top, 0), 1) * r.size.height);
    fillRound(NSMakeRect(end.x - 5, end.y - 5, 10, 10), 5, [color colorWithAlphaComponent:0.22]);
    fillRound(NSMakeRect(end.x - 2.25, end.y - 2.25, 4.5, 4.5), 2.25, color);
}

static double peak(const float *v, int n, double least) {
    double m = least;
    for (int i = 0; i < n; ++i) m = MAX(m, v[i]);
    return m;
}

- (void)drawRect:(NSRect)dirty {
    [self drawHeader];
    [self drawDials];
    [self drawCpu:self.cpuCard];
    [self drawMemory:[self smallCard:0]];
    [self drawTraffic:[self smallCard:1]];
    if (_s.bat_present) [self drawBattery:self.batteryCard];
    [self drawProcs:self.procCard];
    [self drawFooter];
}

// The window's banner: the verdict, lit by how serious it is.
- (void)drawHeader {
    const NSRect r = self.headRect;
    NSColor *c = healthColor(_s.health);
    NSBezierPath *shape = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(r, 0.5, 0.5) xRadius:10 yRadius:10];
    const CGFloat lit = (_s.health ? 0.30 : 0.16) + (_hover.kind == HitHead ? 0.06 : 0);
    [[[NSGradient alloc] initWithStartingColor:[c colorWithAlphaComponent:lit] endingColor:[c colorWithAlphaComponent:lit * 0.2]] drawInBezierPath:shape angle:0];
    [[c colorWithAlphaComponent:0.38] setStroke];
    [shape stroke];
    fillRound(NSMakeRect(r.origin.x + 9, r.origin.y + 11, 14, 14), 7, [c colorWithAlphaComponent:0.25]);
    fillRound(NSMakeRect(r.origin.x + 12, r.origin.y + 14, 8, 8), 4, c);
    const CGFloat x = r.origin.x + 30, w = r.size.width - 38;
    drawText(_s.headline[0] ? str(_s.headline) : @"rockbottom", NSMakeRect(x, r.origin.y + 5, w, 17),
             [NSFont systemFontOfSize:12.5 weight:NSFontWeightSemibold], NSColor.labelColor, NSTextAlignmentLeft);
    drawText(str(_s.detail), NSMakeRect(x, r.origin.y + 22, w, 14), [NSFont systemFontOfSize:10.5], NSColor.secondaryLabelColor, NSTextAlignmentLeft);
}

- (void)drawDials {
    const double mem = _s.mem_total ? (double)_s.mem_used / (double)_s.mem_total : 0, disk = _s.disk_total ? (double)_s.disk_used / (double)_s.disk_total : 0;
    NSString *gpu = _s.gpu_temp_c > 0 ? [NSString stringWithFormat:@"%.0f\u00b0", _s.gpu_temp_c] : _s.gpu_power_w > 0 ? [NSString stringWithFormat:@"%.1f W", _s.gpu_power_w] : _s.gpu_known ? (_s.gpu < 0.02 ? @"idle" : @"in use") : @"\u2013";
    const struct { __unsafe_unretained NSString *name; double v; BOOL known; NSColor *__unsafe_unretained calm; BOOL alarms; } all[4] = {
        {@"CPU", _s.cpu, YES, hue(SubCpu), YES}, {@"Memory", mem, _s.mem_total > 0, hue(SubMem), _s.mem_pressure >= 2}, {@"GPU", _s.gpu, _s.gpu_known, hue(SubGpu), NO}, {@"Disk", disk, _s.disk_total > 0, hue(SubDisk), YES}};
    NSArray<NSString *> *under = @[ _s.cpu_temp_c > 0 ? [NSString stringWithFormat:@"%.0f\u00b0", _s.cpu_temp_c] : [NSString stringWithFormat:@"%d cores", _s.ncores],
                                    bytesText(_s.mem_used), gpu, [bytesText(_s.disk_total - _s.disk_used) stringByAppendingString:@" free"] ];
    for (int i = 0; i < 4; ++i) {
        const NSRect c = [self dialRect:i];
        card(c, [self over:HitDial row:i]);
        const NSPoint mid = NSMakePoint(NSMidX(c), c.origin.y + 33);
        dial(mid, 21, 5, all[i].known ? all[i].v : 0, all[i].alarms ? loadColor(all[i].calm, all[i].v) : all[i].calm, [NSColor.labelColor colorWithAlphaComponent:0.10], YES);
        drawText(all[i].known ? pctText(all[i].v) : @"\u2013", NSMakeRect(mid.x - 24, mid.y - 8, 48, 16), digits(12, NSFontWeightBold), NSColor.labelColor, NSTextAlignmentCenter);
        drawText(all[i].name, NSMakeRect(c.origin.x, c.origin.y + 60, c.size.width, 14), [NSFont systemFontOfSize:11 weight:NSFontWeightSemibold], NSColor.labelColor, NSTextAlignmentCenter);
        caption(under[(NSUInteger)i], NSMakeRect(c.origin.x + 2, c.origin.y + 74, c.size.width - 4, 13), NSTextAlignmentCenter);
    }
}

// "14:32 · 83% · clang 358%, node 91%"
- (NSString *)momentText:(int)i {
    const RbTrayMoment *m = &_s.hour[i];
    static NSDateFormatter *clock;
    if (!clock) {
        clock = [NSDateFormatter new];
        clock.dateStyle = NSDateFormatterNoStyle;
        clock.timeStyle = NSDateFormatterShortStyle;
    }
    NSDate *when = [NSDate dateWithTimeIntervalSinceNow:-(double)(RB_TRAY_MOMENTS - 1 - i) * RB_TRAY_MOMENT_SEC];
    NSString *at = [clock stringFromDate:when];
    if (m->cpu < 0) return [at stringByAppendingString:@" \u00b7 not recorded"];
    NSMutableArray<NSString *> *who = [NSMutableArray array];
    for (int a = 0; a < m->napps; ++a) [who addObject:[NSString stringWithFormat:@"%@ %.0f%%", str(m->app[a]), m->app_cpu[a]]];
    NSString *head = [NSString stringWithFormat:@"%@ \u00b7 %@", at, pctText(m->cpu)];
    return who.count ? [NSString stringWithFormat:@"%@ \u00b7 %@", head, [who componentsJoinedByString:@", "]] : head;
}

// The line above the graph. Pointing at the hour names that moment; otherwise
// it names the busiest one, which is usually what you opened the panel to ask.
- (NSString *)momentLine {
    if (self.byHour && _hover.kind == HitMoment) return [self momentText:_hover.row];
    int best = -1;
    for (int i = 0; i < RB_TRAY_MOMENTS; ++i)
        if (_s.hour[i].cpu >= 0.5 && (best < 0 || _s.hour[i].cpu > _s.hour[best].cpu)) best = i;
    if (best >= 0) return [@"busiest " stringByAppendingString:[self momentText:best]];
    return self.byHour ? @"point at the graph to see what was running" : @"";
}

// One thin column per moment. Gaps stay gaps: the Mac slept, or rb wasn't up.
- (void)drawHour:(NSRect)r {
    const CGFloat step = r.size.width / RB_TRAY_MOMENTS;
    fillRound(NSMakeRect(r.origin.x, NSMaxY(r) - 0.5, r.size.width, 0.5), 0, [NSColor.labelColor colorWithAlphaComponent:0.2]);
    const int at = _hover.kind == HitMoment ? _hover.row : -1;
    if (at >= 0) fillRound(NSMakeRect(r.origin.x + at * step - 0.5, r.origin.y, step + 1, r.size.height), 1,
                           [NSColor.labelColor colorWithAlphaComponent:0.25]);
    // a column takes the colour of its load, as in the window
    for (int tone = 0; tone < 3; ++tone) {
        NSBezierPath *columns = [NSBezierPath bezierPath];
        for (int i = 0; i < RB_TRAY_MOMENTS; ++i) {
            const float v = _s.hour[i].cpu;
            if (v < 0 || (v < 0.75f ? 0 : v < 0.88f ? 1 : 2) != tone) continue;
            const CGFloat h = MAX(1, r.size.height * MIN(v, 1));
            [columns appendBezierPathWithRect:NSMakeRect(r.origin.x + i * step, NSMaxY(r) - h, step, h)];
        }
        [[(tone == 0 ? hue(SubCpu) : tone == 1 ? NSColor.systemOrangeColor : NSColor.systemRedColor) colorWithAlphaComponent:0.85] setFill];
        [columns fill];
    }
}

- (void)drawCpu:(NSRect)c {
    card(c, _hover.kind == HitCpu);
    cardTitle(c, @"CPU", @"");
    NSString *sub = [NSString stringWithFormat:@"user %@ \u00b7 system %@ \u00b7 load %.1f", pctText(_s.cpu_user), pctText(_s.cpu_sys), _s.load1];
    caption(sub, NSMakeRect(c.origin.x + 40, c.origin.y + 9, c.size.width - 50, 14), NSTextAlignmentRight);
    for (int i = 0; i < 2; ++i) {
        const BOOL on = self.byHour == (i == 1), hot = _hover.kind == (i ? HitHour : HitMinute);
        const NSRect t = [self spanRect:i];
        if (on || hot) fillRound(t, 5, [NSColor.labelColor colorWithAlphaComponent:on ? 0.12 : 0.05]);
        drawText(i ? @"1h" : @"1m", NSOffsetRect(t, 0, 1), digits(10, on ? NSFontWeightSemibold : NSFontWeightRegular),
                 on ? NSColor.labelColor : NSColor.secondaryLabelColor, NSTextAlignmentCenter);
    }
    const CGFloat after = NSMaxX([self spanRect:1]) + 8;
    caption([self momentLine], NSMakeRect(after, c.origin.y + 28, NSMaxX(c) - 10 - after, 13), NSTextAlignmentLeft);
    if (self.byHour) [self drawHour:self.cpuGraphRect];
    else graph(self.cpuGraphRect, _s.cpu_hist, _s.cpu_hist_len, 1, hue(SubCpu));

    // One bar per core; efficiency cores in teal, so "all E-cores busy, P idle"
    // (background work, not a problem) reads at a glance.
    if (_s.ncores <= 0) return;
    const NSRect b = NSMakeRect(c.origin.x + 10, c.origin.y + 96, c.size.width - 20, 16);
    const CGFloat gap = _s.ncores > 32 ? 1 : 3, w = (b.size.width - gap * (_s.ncores - 1)) / _s.ncores;
    for (int i = 0; i < _s.ncores; ++i) {
        const CGFloat x = b.origin.x + i * (w + gap), h = MAX(1.5, b.size.height * MIN(MAX(_s.core_use[i], 0), 1));
        fillRound(NSMakeRect(x, b.origin.y, w, b.size.height), 2, [NSColor.labelColor colorWithAlphaComponent:0.08]);
        fillRound(NSMakeRect(x, NSMaxY(b) - h, w, h), 2, loadColor(hue(_s.core_eff[i] ? SubEff : SubCpu), _s.core_use[i]));
    }
}

- (void)drawMemory:(NSRect)c {
    card(c, [self over:HitCard row:0]);
    const double total = (double)_s.mem_total;
    cardTitle(c, @"Memory", @"");
    caption(_s.swap_used > 0 ? [@"swap " stringByAppendingString:bytesText(_s.swap_used)] : @"no swap", NSMakeRect(c.origin.x + 60, c.origin.y + 9, c.size.width - 70, 14), NSTextAlignmentRight);
    const NSRect b = NSMakeRect(c.origin.x + 10, c.origin.y + 31, c.size.width - 20, 8);
    fillRound(b, 4, [NSColor.labelColor colorWithAlphaComponent:0.1]);
    if (total > 0) {
        [NSGraphicsContext saveGraphicsState];
        [[NSBezierPath bezierPathWithRoundedRect:b xRadius:4 yRadius:4] addClip];
        const uint64_t part[3] = {_s.mem_app, _s.mem_wired, _s.mem_compressed};
        NSArray<NSColor *> *tint = @[ hue(SubMem), hue(SubEff), hue(SubWrite) ];
        CGFloat x = b.origin.x;
        for (NSUInteger i = 0; i < 3; ++i) {
            const CGFloat w = b.size.width * (CGFloat)((double)part[i] / total);
            [tint[i] setFill];
            NSRectFill(NSMakeRect(x, b.origin.y, w, b.size.height));
            x += w;
        }
        [NSGraphicsContext restoreGraphicsState];
    }
    const NSRect l1 = NSMakeRect(b.origin.x, c.origin.y + 43, b.size.width, 13);
    NSString *amount = [NSString stringWithFormat:@"%@ of %@", bytesText(_s.mem_used), bytesText(_s.mem_total)];
    caption(amount, l1, NSTextAlignmentLeft);
    // The kernel's own pressure level, not a guess from the percentage: a Mac
    // at 85% is normal, and one at 70% that is swapping hard may not be.
    const BOOL tight = _s.mem_pressure >= 2;
    NSString *pressure = _s.mem_pressure >= 4 ? @"pressure critical" : tight ? @"pressure high" : @"pressure normal";
    drawText(pressure, NSOffsetRect(l1, 0, 13), digits(10, tight ? NSFontWeightSemibold : NSFontWeightRegular),
             tight ? healthColor(_s.mem_pressure >= 4 ? 3 : 2) : NSColor.secondaryLabelColor, NSTextAlignmentLeft);
}

// Two rates on one line, each behind its arrow.
static void twoRates(NSRect c, CGFloat y, NSString *name, NSString *a, double av, NSColor *ac, NSString *b, double bv, NSColor *bc) {
    NSFont *f = digits(10.5, NSFontWeightMedium);
    const CGFloat x = c.origin.x + 10, each = (c.size.width - 20 - 28) / 2;
    caption(name, NSMakeRect(x, c.origin.y + y + 1, 30, 13), NSTextAlignmentLeft);
    for (int i = 0; i < 2; ++i) {
        const CGFloat at = x + 28 + i * each;
        drawText(i ? b : a, NSMakeRect(at, c.origin.y + y, 12, 14), f, i ? bc : ac, NSTextAlignmentLeft);
        drawText(rateText(i ? bv : av), NSMakeRect(at + 13, c.origin.y + y, each - 13, 14), f, NSColor.labelColor, NSTextAlignmentLeft);
    }
}

- (void)drawTraffic:(NSRect)c {
    card(c, [self over:HitCard row:1]);
    cardTitle(c, @"Traffic", @"");
    twoRates(c, 25, @"Net", @"\u2193", _s.net_rx, hue(SubRx), @"\u2191", _s.net_tx, hue(SubTx));
    twoRates(c, 39, @"Disk", @"R", _s.disk_read, hue(SubDisk), @"W", _s.disk_write, hue(SubWrite));
    // One scale for both directions, at least 64 KB/s so idle chatter is flat.
    const double top = MAX(peak(_s.net_rx_hist, _s.net_hist_len, 65536), peak(_s.net_tx_hist, _s.net_hist_len, 0));
    const NSRect g = NSMakeRect(c.origin.x + 10, c.origin.y + 57, c.size.width - 20, 13);
    graph(g, _s.net_rx_hist, _s.net_hist_len, top, hue(SubRx));
    graph(g, _s.net_tx_hist, _s.net_hist_len, top, hue(SubTx));
}

- (void)drawBattery:(NSRect)c {
    card(c, _hover.kind == HitBattery);
    NSMutableArray<NSString *> *facts = [NSMutableArray array];
    if (_s.bat_on_ac) [facts addObject:_s.bat_charging ? @"charging" : @"on power"];
    if (_s.bat_watts > 0.05 || _s.bat_watts < -0.05) [facts addObject:[NSString stringWithFormat:@"%+.1f W", _s.bat_watts]];
    if (_s.bat_minutes_left > 0) [facts addObject:[durationText((uint64_t)_s.bat_minutes_left * 60) stringByAppendingString:@" left"]];
    if (_s.bat_cycles > 0) [facts addObject:[NSString stringWithFormat:@"%d cycles", _s.bat_cycles]];
    drawText(@"Battery", NSMakeRect(c.origin.x + 10, c.origin.y + 8, 60, 15),
             [NSFont systemFontOfSize:11 weight:NSFontWeightSemibold], NSColor.secondaryLabelColor, NSTextAlignmentLeft);
    caption([facts componentsJoinedByString:@" \u00b7 "], NSMakeRect(c.origin.x + 62, c.origin.y + 9, c.size.width - 118, 14), NSTextAlignmentLeft);
    drawText([NSString stringWithFormat:@"%d%%", _s.bat_percent], NSMakeRect(NSMaxX(c) - 60, c.origin.y + 5, 50, 19),
             digits(15, NSFontWeightSemibold), !_s.bat_on_ac && _s.bat_percent <= 10 ? NSColor.systemRedColor : NSColor.labelColor,
             NSTextAlignmentRight);
    if (_s.drain_minutes < 0) return;
    // CPU energy per app is measured; the remainder is named for what it is, and
    // has its own corner so a long app name can't push it out.
    NSString *span = durationText((uint64_t)_s.drain_minutes * 60);
    NSMutableArray<NSString *> *who = [NSMutableArray array];
    double rest = 1;
    for (int i = 0; i < _s.drain_len; ++i) {
        [who addObject:[NSString stringWithFormat:@"%@ %@", str(_s.drain_app[i]), pctText(_s.drain_part[i])]];
        rest -= _s.drain_part[i];
    }
    const NSRect l = NSMakeRect(c.origin.x + 10, c.origin.y + 27, c.size.width - 20, 13);
    caption([NSString stringWithFormat:_s.bat_on_ac ? @"last %@ on battery" : @"%@ on battery", span], l, NSTextAlignmentLeft);
    caption([@"screen & rest " stringByAppendingString:pctText(rest)], l, NSTextAlignmentRight);
    drawText(who.count ? [who componentsJoinedByString:@" \u00b7 "] : @"no app stands out", NSOffsetRect(l, 0, 14),
             digits(10, NSFontWeightMedium), NSColor.labelColor, NSTextAlignmentLeft);
}

- (NSImage *)iconFor:(const RbTrayProc *)p {
    NSString *path = str(p->path);
    NSImage *img = [_icons objectForKey:path];
    if (!img) {
        img = [NSWorkspace.sharedWorkspace iconForFile:path];
        if (!img) return nil;
        [_icons setObject:img forKey:path];
    }
    return img;
}

- (void)drawProcs:(NSRect)c {
    card(c, NO);
    drawText(@"Top apps", NSMakeRect(c.origin.x + 10, c.origin.y + 10, 120, 15),
             [NSFont systemFontOfSize:11 weight:NSFontWeightSemibold], NSColor.secondaryLabelColor, NSTextAlignmentLeft);
    for (int i = 0; i < 2; ++i) {
        const BOOL on = self.byMemory == (i == 1), hot = _hover.kind == (i ? HitTabMem : HitTabCpu);
        const NSRect t = [self tabRect:i];
        if (on || hot) fillRound(t, 6, [NSColor.labelColor colorWithAlphaComponent:on ? 0.12 : 0.05]);
        drawText(i ? @"Memory" : @"CPU", NSOffsetRect(t, 0, 3),
                 [NSFont systemFontOfSize:11 weight:on ? NSFontWeightSemibold : NSFontWeightRegular],
                 on ? NSColor.labelColor : NSColor.secondaryLabelColor, NSTextAlignmentCenter);
    }

    // CPU bars are out of at least one full core, so a quiet machine looks quiet.
    double top = self.byMemory ? 1 : 100;
    for (int i = 0; i < _nrows; ++i) top = MAX(top, self.byMemory ? (double)_rows[i].mem : _rows[i].cpu);
    for (int i = 0; i < _nrows; ++i) {
        const RbTrayProc *p = &_rows[i];
        const NSRect r = [self rowRect:i];
        const BOOL hover = (_hover.kind == HitRow || _hover.kind == HitQuit) && _hover.row == i;
        if (hover) fillRound(r, 6, [NSColor.labelColor colorWithAlphaComponent:0.08]);
        const double v = self.byMemory ? (double)p->mem : p->cpu;
        const NSRect bar = NSMakeRect(r.origin.x + 30, NSMaxY(r) - 4, r.size.width - 38, 2);
        fillRound(NSMakeRect(bar.origin.x, bar.origin.y, bar.size.width * (CGFloat)(v / top), 2), 1,
                  [(self.byMemory ? hue(SubMem) : loadColor(hue(SubCpu), p->cpu / 200)) colorWithAlphaComponent:0.75]);

        [[self iconFor:p] drawInRect:NSMakeRect(r.origin.x + 6, r.origin.y + 4, 18, 18)
                            fromRect:NSZeroRect operation:NSCompositingOperationSourceOver
                            fraction:1 respectFlipped:YES hints:nil];

        const BOOL quit = hover && [self.actions panelCanQuit:p];
        const CGFloat right = NSMaxX(r) - (quit ? 28 : 8);
        NSString *figure = self.byMemory ? bytesText(p->mem) : [NSString stringWithFormat:@"%.*f%%", p->cpu < 10 ? 1 : 0, p->cpu];
        drawText(figure, NSMakeRect(right - 56, r.origin.y + 4, 56, 16), digits(12, NSFontWeightMedium), NSColor.labelColor, NSTextAlignmentRight);

        NSMutableAttributedString *name = [[NSMutableAttributedString alloc]
            initWithString:str(p->name)
                attributes:@{NSFontAttributeName : [NSFont systemFontOfSize:12], NSForegroundColorAttributeName : NSColor.labelColor}];
        if (p->count > 1)
            [name appendAttributedString:[[NSAttributedString alloc]
                                             initWithString:[NSString stringWithFormat:@"  \u00d7%d", p->count]
                                                 attributes:@{NSFontAttributeName : digits(10, NSFontWeightRegular),
                                                              NSForegroundColorAttributeName : NSColor.tertiaryLabelColor}]];
        NSMutableParagraphStyle *ps = [NSMutableParagraphStyle new];
        ps.lineBreakMode = NSLineBreakByTruncatingTail;
        [name addAttribute:NSParagraphStyleAttributeName value:ps range:NSMakeRange(0, name.length)];
        [name drawInRect:NSMakeRect(r.origin.x + 30, r.origin.y + 4, right - 62 - (r.origin.x + 30), 16)];

        if (quit) {
            const NSRect q = [self quitRect:i];
            const BOOL hot = _hover.kind == HitQuit;
            fillRound(NSInsetRect(q, 2, 2), 8, hot ? NSColor.systemRedColor : [NSColor.labelColor colorWithAlphaComponent:0.15]);
            NSBezierPath *x = [NSBezierPath bezierPath];
            const NSRect k = NSInsetRect(q, 7, 7);
            [x moveToPoint:k.origin];
            [x lineToPoint:NSMakePoint(NSMaxX(k), NSMaxY(k))];
            [x moveToPoint:NSMakePoint(NSMaxX(k), NSMinY(k))];
            [x lineToPoint:NSMakePoint(NSMinX(k), NSMaxY(k))];
            x.lineWidth = 1.5;
            x.lineCapStyle = NSLineCapStyleRound;
            [(hot ? NSColor.whiteColor : NSColor.labelColor) setStroke];
            [x stroke];
        }
    }
}

- (void)drawFooter {
    const NSRect o = self.openRect, m = self.optionsRect, all = self.allRect;
    if (_s.napps > 0) {
        const BOOL hot = _hover.kind == HitAll;
        if (hot) fillRound(all, 6, [NSColor.labelColor colorWithAlphaComponent:0.08]);
        drawText([NSString stringWithFormat:@"Show all %d", _s.napps], NSOffsetRect(all, 0, 4), [NSFont systemFontOfSize:11 weight:NSFontWeightMedium], hot ? NSColor.labelColor : NSColor.secondaryLabelColor, NSTextAlignmentCenter);
    }
    // the wordmark's own gradient, with ink that reads on it either way
    NSColor *a = [NSColor colorWithSRGBRed:0.49 green:0.30 blue:0.93 alpha:1], *b = [NSColor colorWithSRGBRed:0.17 green:0.42 blue:0.93 alpha:1];
    if (_hover.kind == HitOpen) { a = [a blendedColorWithFraction:0.14 ofColor:NSColor.whiteColor]; b = [b blendedColorWithFraction:0.14 ofColor:NSColor.whiteColor]; }
    [[[NSGradient alloc] initWithStartingColor:a endingColor:b] drawInBezierPath:[NSBezierPath bezierPathWithRoundedRect:o xRadius:7 yRadius:7] angle:0];
    drawText(@"Open Rockbottom", NSOffsetRect(o, 0, 5), [NSFont systemFontOfSize:12 weight:NSFontWeightSemibold], NSColor.whiteColor, NSTextAlignmentCenter);
    caption([@"up " stringByAppendingString:durationText(_s.uptime_sec)],
            NSMakeRect(NSMaxX(o) + 8, o.origin.y + 7, NSMinX(m) - NSMaxX(o) - 18, 14), NSTextAlignmentRight);
    fillRound(m, 7, [NSColor.labelColor colorWithAlphaComponent:_hover.kind == HitOptions ? 0.16 : 0.08]);
    for (int i = 0; i < 3; ++i)
        fillRound(NSMakeRect(NSMidX(m) - 8 + i * 6.5, NSMidY(m) - 1.5, 3, 3), 1.5, NSColor.labelColor);
}

@end

// ── the app ─────────────────────────────────────────────────────────────────

static NSString *const kId = @RB_MAC_PREFS;

@interface Tray : NSObject <NSApplicationDelegate, NSPopoverDelegate, PanelActions>
- (instancetype)initWithExe:(NSString *)exe support:(NSString *)dir terminal:(NSString *)terminal;
@end

@implementation Tray {
    NSString *_exe, *_dir;
    NSUserDefaults *_prefs;
    NSStatusItem *_item;
    NSPopover *_popover;
    PanelView *_panel;
    RbTraySnap _snap;
    BOOL _haveSnap, _asleep;
    NSString *_iconKey;
    double _iconLevel[3];         // what the dials in it show
    int _iconHealth;
    NSTimeInterval _iconAt;
    NSTimeInterval _closedAt;
    dispatch_queue_t _queue;
    dispatch_source_t _timer;
    id _activity;
}

- (instancetype)initWithExe:(NSString *)exe support:(NSString *)dir terminal:(NSString *)terminal {
    self = [super init];
    _exe = exe;
    _dir = dir;
    _prefs = [[NSUserDefaults alloc] initWithSuiteName:kId];
    if (terminal.length) [_prefs setObject:terminal forKey:@"terminal"];
    _queue = dispatch_queue_create("rockbottom.sample", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0));
    return self;
}

- (void)applicationDidFinishLaunching:(NSNotification *)n {
    _panel = [PanelView new];
    _panel.actions = self;
    _panel.byMemory = [_prefs boolForKey:@"byMemory"];
    _panel.byHour = [_prefs boolForKey:@"byHour"];
    NSViewController *vc = [NSViewController new];
    vc.view = _panel;
    _popover = [NSPopover new];
    _popover.contentViewController = vc;
    _popover.behavior = NSPopoverBehaviorTransient;
    _popover.animates = NO;
    _popover.delegate = self;

    _item = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
    _item.autosaveName = kId;   // stays where the user drags it
    _item.button.target = self;
    _item.button.action = @selector(clicked:);
    [_item.button sendActionOn:NSEventMaskLeftMouseDown | NSEventMaskRightMouseDown];
    [self refreshIcon];

    // Without this, App Nap stretches the timer of an app with no windows.
    _activity = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep
                                                             reason:@"live menu bar readings"];
    if ([NSFileManager.defaultManager fileExistsAtPath:self.agentPath]) [self setStartAtLogin:YES];   // repoint a moved rb

    // Nobody can see the menu bar of a dark screen or another user's session.
    NSNotificationCenter *ws = NSWorkspace.sharedWorkspace.notificationCenter;
    for (NSNotificationName name in @[ NSWorkspaceScreensDidSleepNotification, NSWorkspaceSessionDidResignActiveNotification ])
        [ws addObserver:self selector:@selector(hidden:) name:name object:nil];
    for (NSNotificationName name in @[ NSWorkspaceScreensDidWakeNotification, NSWorkspaceSessionDidBecomeActiveNotification ])
        [ws addObserver:self selector:@selector(visible:) name:name object:nil];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(powerModeChanged:)
                                               name:@"NSProcessInfoPowerStateDidChangeNotification" object:nil];
    [self reschedule];
}

// ── sampling ──

- (void)hidden:(NSNotification *)n { _asleep = YES; [self reschedule]; }
- (void)visible:(NSNotification *)n { _asleep = NO; [self reschedule]; }
- (void)powerModeChanged:(NSNotification *)n { dispatch_async(dispatch_get_main_queue(), ^{ [self reschedule]; }); }

- (BOOL)lowPower {
    if (![NSProcessInfo.processInfo respondsToSelector:NSSelectorFromString(@"isLowPowerModeEnabled")]) return NO;
    return [[NSProcessInfo.processInfo valueForKey:@"lowPowerModeEnabled"] boolValue];
}

// Every second while the panel is open, every two behind the icon, every five
// in Low Power Mode, and not at all while the screen is off. Behind the icon
// only one tick in ten seconds looks at the processes; the others read just
// the levels the icon draws.
- (void)reschedule {
    if (_timer) { dispatch_source_cancel(_timer); _timer = nil; }
    if (_asleep) return;
    const BOOL open = _popover.shown, gpu = self.style == IconMeters;
    const double period = open ? 1 : self.lowPower ? 5 : 2;
    const int every = open ? 1 : self.lowPower ? 2 : 5;
    _timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, _queue);
    dispatch_source_set_timer(_timer, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.3 * NSEC_PER_SEC)),
                              (uint64_t)(period * NSEC_PER_SEC), (uint64_t)(period * (open ? 0.1 : 0.25) * NSEC_PER_SEC));
    __weak Tray *weak = self;
    __block int tick = 0;
    dispatch_source_set_event_handler(_timer, ^{
        NSMutableData *d = [NSMutableData dataWithLength:sizeof(RbTraySnap)];
        rb_tray_sample(d.mutableBytes, open, tick++ % every == 0, gpu);
        dispatch_async(dispatch_get_main_queue(), ^{ [weak took:d]; });
    });
    dispatch_resume(_timer);
}

- (void)took:(NSData *)d {
    memcpy(&_snap, d.bytes, sizeof _snap);
    if (!_haveSnap) _iconKey = nil;   // so far it stood for nothing
    _haveSnap = YES;
    [self refreshIcon];
    if (_popover.shown) [self refreshPanel];
}

- (void)refreshPanel {
    [_panel show:&_snap];
    if (!NSEqualSizes(_popover.contentSize, _panel.fittingSize)) _popover.contentSize = _panel.fittingSize;
}

- (IconStyle)style {
    const NSInteger s = [_prefs integerForKey:@"icon"];
    return s >= 0 && s < IconStyleCount ? (IconStyle)s : IconGraph;
}

- (void)refreshIcon {
    // Only when the picture visibly changes, and then not at every tick: for
    // any change of the item macOS draws it again for every menu bar there is,
    // ~7 ms, many times what a light sample costs. Trouble shows at once.
    const double mem = _snap.mem_total ? (double)_snap.mem_used / (double)_snap.mem_total : 0;
    const double level[3] = {_snap.cpu, mem, _snap.gpu};
    NSString *key = nil;
    switch (self.style) {
        case IconNumbers: key = [NSString stringWithFormat:@"n%d %@ %@", _snap.health, pctText(_snap.cpu), pctText(mem)]; break;
        case IconMeters: {   // from what is drawn, so a level on the edge of a step doesn't flicker
            BOOL moved = NO;
            for (int i = 0; i < 3; ++i) moved |= fabs(level[i] - _iconLevel[i]) >= 0.05;
            key = moved ? @"m moved" : @"m";
            break;
        }
        case IconNetwork: key = [NSString stringWithFormat:@"r%d %@ %@", _snap.health, rateText(_snap.net_rx), rateText(_snap.net_tx)]; break;
        case IconLogo:    key = [NSString stringWithFormat:@"l%d", _snap.health]; break;
        default: {   // to the half pixel each bar is drawn to
            NSMutableString *k = [NSMutableString stringWithFormat:@"g%d %.0f", _snap.health, mem * 28];
            for (int i = MAX(0, _snap.cpu_hist_len - 9); i < _snap.cpu_hist_len; ++i) [k appendFormat:@" %.0f", MIN(MAX(_snap.cpu_hist[i], 0), 1) * 28];
            key = k;
            break;
        }
    }
    const NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
    const BOOL same = [_iconKey isEqualToString:key] && now - _iconAt < 30;   // the tooltip's sake
    if (_iconKey && _snap.health == _iconHealth && (same || now - _iconAt < 3.5)) return;
    _item.button.image = statusImage(self.style, &_snap);
    _iconKey = self.style == IconMeters ? @"m" : key;
    memcpy(_iconLevel, level, sizeof level);
    _iconHealth = _snap.health;
    _iconAt = now;
    [self refreshTip];
}

// The tooltip counts as a change too, and its rates never stand still: so it
// goes with the icon, which makes it free.
- (void)refreshTip {
    const double mem = _snap.mem_total ? (double)_snap.mem_used / (double)_snap.mem_total : 0;
    NSString *tip = !_haveSnap ? @"rockbottom" : [NSString stringWithFormat:@"%@\nCPU %@ \u00b7 Memory %@\n\u2193 %@  \u2191 %@",
                     str(_snap.headline), pctText(_snap.cpu), pctText(mem), rateText(_snap.net_rx), rateText(_snap.net_tx)];
    if ([_item.button.toolTip isEqualToString:tip]) return;
    _item.button.toolTip = tip;
    _item.button.accessibilityLabel = [@"rockbottom. " stringByAppendingString:tip];
}

// ── the status item ──

- (void)clicked:(id)sender {
    NSEvent *e = NSApp.currentEvent;
    if (e.type == NSEventTypeRightMouseDown || (e.modifierFlags & NSEventModifierFlagControl)) {
        [_popover close];
        _item.menu = [self optionsMenu];
        [_item.button performClick:nil];   // shows the menu, returns when it closes
        _item.menu = nil;
        return;
    }
    if (_popover.shown) { [_popover close]; return; }
    // The click that dismissed the panel is also a click on this button.
    if (NSProcessInfo.processInfo.systemUptime - _closedAt < 0.25) return;
    if (_haveSnap) [self refreshPanel];
    [NSApp activateIgnoringOtherApps:YES];
    [_popover showRelativeToRect:_item.button.bounds ofView:_item.button preferredEdge:NSRectEdgeMinY];
    [_panel.window makeFirstResponder:_panel];
    [self reschedule];
}

- (void)popoverDidClose:(NSNotification *)n {
    _closedAt = NSProcessInfo.processInfo.systemUptime;
    [_prefs setBool:_panel.byMemory forKey:@"byMemory"];
    [_prefs setBool:_panel.byHour forKey:@"byHour"];
    [_panel mouseExited:NSApp.currentEvent];   // forget the hovered row
    [self reschedule];
}

- (NSMenuItem *)add:(NSString *)title to:(NSMenu *)m does:(SEL)action {
    NSMenuItem *i = [m addItemWithTitle:title action:action keyEquivalent:@""];
    i.target = self;
    return i;
}

- (NSMenu *)optionsMenu {
    NSMenu *m = [NSMenu new];
    [self add:@"Open Rockbottom" to:m does:@selector(openWindowItem:)];
    [self add:@"Open in Terminal" to:m does:@selector(openRbItem:)];
    [m addItem:NSMenuItem.separatorItem];
    NSMenu *styles = [NSMenu new];
    for (NSInteger s = 0; s < IconStyleCount; ++s) {
        NSMenuItem *i = [self add:iconStyleName((IconStyle)s) to:styles does:@selector(pickStyle:)];
        i.tag = s;
        i.state = s == self.style ? NSControlStateValueOn : NSControlStateValueOff;
        if (_haveSnap) {
            RbTraySnap calm = _snap;
            calm.health = 0;
            i.image = statusImage((IconStyle)s, &calm);
        }
    }
    [m addItemWithTitle:@"Icon" action:nil keyEquivalent:@""].submenu = styles;
    [self add:@"Start at Login" to:m does:@selector(toggleLogin:)].state =
        [NSFileManager.defaultManager fileExistsAtPath:self.agentPath] ? NSControlStateValueOn : NSControlStateValueOff;
    [m addItem:NSMenuItem.separatorItem];
    [self add:@"About Rockbottom" to:m does:@selector(aboutItem:)];
    [self add:@"Quit Rockbottom" to:m does:@selector(quit:)].keyEquivalent = @"q";
    return m;
}

- (void)openWindow:(NSString *)where {
    [_popover close];
    if (!rb_tray_open_window(where.UTF8String)) [self report:@"Couldn't open Rockbottom." because:@"The program may have been moved. Start it again with rb --tray."];
}
// Rockbottom.app opened while only this item runs from it: they want the window.
- (BOOL)applicationShouldHandleReopen:(NSApplication *)a hasVisibleWindows:(BOOL)v { [self openWindow:@""]; return NO; }
- (void)openWindowItem:(id)sender { [self openWindow:@""]; }
- (void)aboutItem:(id)sender { [self openWindow:@"about"]; }
- (void)openRbItem:(id)sender {
    [_popover close];
    rb_mac_open_terminal(_exe, _dir, ^(NSString *why) { [self report:@"Couldn't open a terminal." because:why]; });
}
// All of it: the window is asked to close, as by its own button, then this goes.
- (void)quit:(id)sender {
    [_popover close];
    const int pid = rb_tray_window_pid();
    if (pid > 1 && ![[NSRunningApplication runningApplicationWithProcessIdentifier:pid] terminate]) (void)kill(pid, SIGTERM);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)((pid > 1 ? 0.3 : 0) * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{ [NSApp terminate:nil]; });
}
- (void)pickStyle:(NSMenuItem *)i {
    [_prefs setInteger:i.tag forKey:@"icon"];
    _iconKey = nil;
    [self refreshIcon];
    [self reschedule];   // only one style needs the GPU read
}
- (void)toggleLogin:(NSMenuItem *)i { [self setStartAtLogin:i.state != NSControlStateValueOn]; }

// ── start at login ──

// A plain launch agent: rb is a bare binary, and SMAppService wants a bundle.
- (NSString *)agentPath {
    return [NSHomeDirectory() stringByAppendingPathComponent:[NSString stringWithFormat:@"Library/LaunchAgents/%@.plist", kId]];
}

- (void)setStartAtLogin:(BOOL)on {
    NSFileManager *fm = NSFileManager.defaultManager;
    NSString *path = self.agentPath;
    if (!on) { [fm removeItemAtPath:path error:nil]; return; }
    NSDictionary *want = @{
        @"Label" : kId,
        @"ProgramArguments" : @[ _exe, @"--tray-host" ],
        @"RunAtLoad" : @YES,
        @"LimitLoadToSessionType" : @"Aqua",
        @"ProcessType" : @"Interactive",
    };
    if ([[NSDictionary dictionaryWithContentsOfFile:path] isEqualToDictionary:want]) return;
    [fm createDirectoryAtPath:path.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
    NSError *err = nil;
    if (![want writeToURL:[NSURL fileURLWithPath:path] error:&err])
        [self report:@"Couldn't turn on Start at Login." because:err.localizedDescription ?: @"The launch agent couldn't be written."];
}

// ── process actions ──

- (NSArray<NSRunningApplication *> *)runningApps:(const RbTrayProc *)p {
    if (!p->is_app) return @[];
    NSString *path = str(p->path);
    NSMutableArray *out = [NSMutableArray array];
    for (NSRunningApplication *a in NSWorkspace.sharedWorkspace.runningApplications)
        if (a.processIdentifier == p->pid || [a.bundleURL.path isEqualToString:path]) [out addObject:a];
    return out;
}

// An app quits as a whole. Several unrelated processes that happen to share an
// executable (node, python, a compiler) don't: which one is for the user to
// say, in rb.
- (BOOL)panelCanQuit:(const RbTrayProc *)p {
    if (p->pid <= 1 || strcmp(p->user, "root") == 0 || p->user[0] == '_') return NO;
    return p->count == 1 || [self runningApps:p].count > 0;
}

- (void)report:(NSString *)title because:(NSString *)why {
    [_popover close];
    NSAlert *a = [NSAlert new];
    a.messageText = title;
    a.informativeText = why ?: @"";
    [NSApp activateIgnoringOtherApps:YES];
    [a runModal];
}

- (BOOL)confirm:(NSString *)title detail:(NSString *)detail button:(NSString *)verb {
    [_popover close];
    NSAlert *a = [NSAlert new];
    a.alertStyle = NSAlertStyleWarning;
    a.messageText = title;
    a.informativeText = detail;
    [a addButtonWithTitle:@"Cancel"].keyEquivalent = @"\r";   // the default is the safe one
    NSButton *go = [a addButtonWithTitle:verb];
    go.keyEquivalent = @"";
    go.hasDestructiveAction = YES;
    [NSApp activateIgnoringOtherApps:YES];
    return [a runModal] == NSAlertSecondButtonReturn;
}

- (void)end:(RbTrayProc)p force:(BOOL)force {
    NSString *name = str(p.name);
    NSArray<NSRunningApplication *> *apps = [self runningApps:&p];
    if (apps.count) {
        // A normal quit lets the app ask about unsaved work, so it needs no
        // question from us. Forcing it doesn't.
        if (force && ![self confirm:[NSString stringWithFormat:@"Force %@ to quit?", name]
                             detail:@"You will lose any unsaved changes."
                             button:@"Force Quit"]) return;
        for (NSRunningApplication *a in apps) force ? [a forceTerminate] : [a terminate];
        return;
    }
    if (![self confirm:[NSString stringWithFormat:@"%@ %@ (PID %d)?", force ? @"Force quit" : @"Quit", name, p.pid]
                detail:@"Any unsaved work in it will be lost."
                button:force ? @"Force Quit" : @"Quit"]) return;
    char err[256] = "";
    if (!rb_tray_kill(p.pid, p.start_sec, force, err, sizeof err))
        [self report:[NSString stringWithFormat:@"Couldn't quit %@.", name] because:str(err)];
}

- (void)panelQuit:(RbTrayProc)p { [self end:p force:NO]; }
- (void)panelOpen:(NSString *)where { [self openWindow:where]; }
- (void)panelClose { [_popover close]; }
- (void)panelShowOptionsAt:(NSPoint)p inView:(NSView *)v {
    [[self optionsMenu] popUpMenuPositioningItem:nil atLocation:p inView:v];
}

static RbTrayProc procOf(NSMenuItem *i) {
    RbTrayProc p;
    [(NSData *)i.representedObject getBytes:&p length:sizeof p];
    return p;
}
- (void)quitItem:(NSMenuItem *)i { [self end:procOf(i) force:NO]; }
- (void)forceItem:(NSMenuItem *)i { [self end:procOf(i) force:YES]; }
- (void)inspectItem:(NSMenuItem *)i { [self openWindow:[NSString stringWithFormat:@"app:%d", procOf(i).pid]]; }
- (void)revealItem:(NSMenuItem *)i {
    RbTrayProc p = procOf(i);
    [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[ [NSURL fileURLWithPath:str(p.path)] ]];
}
- (void)copyItem:(NSMenuItem *)i {
    RbTrayProc p = procOf(i);
    [NSPasteboard.generalPasteboard clearContents];
    [NSPasteboard.generalPasteboard setString:str(p.path) forType:NSPasteboardTypeString];
}

- (void)panelShowMenuFor:(RbTrayProc)p at:(NSPoint)at inView:(NSView *)v {
    NSMenu *m = [NSMenu new];
    NSData *d = [NSData dataWithBytes:&p length:sizeof p];
    NSString *what = p.count > 1 ? [NSString stringWithFormat:@"%d processes", p.count] : [NSString stringWithFormat:@"PID %d", p.pid];
    NSString *meta = [NSString stringWithFormat:@"%@ \u00b7 %@ \u00b7 %.0f%% CPU \u00b7 %@", what, str(p.user), p.cpu, bytesText(p.mem)];
    [m addItemWithTitle:meta action:nil keyEquivalent:@""];
    [m addItem:NSMenuItem.separatorItem];
    if ([self panelCanQuit:&p]) {
        [self add:[@"Quit " stringByAppendingString:str(p.name)] to:m does:@selector(quitItem:)].representedObject = d;
        [self add:@"Force Quit\u2026" to:m does:@selector(forceItem:)].representedObject = d;
        [m addItem:NSMenuItem.separatorItem];
    }
    [self add:@"Show in Rockbottom" to:m does:@selector(inspectItem:)].representedObject = d;
    if (p.path[0] == '/') {
        [self add:@"Show in Finder" to:m does:@selector(revealItem:)].representedObject = d;
        [self add:@"Copy Path" to:m does:@selector(copyItem:)].representedObject = d;
    }
    [m popUpMenuPositioningItem:nil atLocation:at inView:v];
}

@end

// ── entry points ────────────────────────────────────────────────────────────

bool rb_tray_ui_available(void) {
    CFDictionaryRef session = CGSessionCopyCurrentDictionary();
    if (!session) return false;
    CFRelease(session);
    return true;
}

int rb_tray_ui_run(const char *exe, const char *support_dir, const char *terminal) {
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        app.activationPolicy = NSApplicationActivationPolicyAccessory;   // no Dock icon
        static Tray *tray;   // NSApplication.delegate is weak
        tray = [[Tray alloc] initWithExe:str(exe) support:str(support_dir) terminal:str(terminal)];
        app.delegate = tray;
        [app run];
    }
    return 0;
}

static BOOL writePNG(NSString *path, NSSize size, NSAppearance *look, NSColor *back, void (^draw)(void)) {
    const CGFloat scale = 2;
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc]
        initWithBitmapDataPlanes:NULL pixelsWide:(NSInteger)(size.width * scale) pixelsHigh:(NSInteger)(size.height * scale)
                   bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSCalibratedRGBColorSpace
                     bytesPerRow:0 bitsPerPixel:0];
    rep.size = size;
    [look performAsCurrentDrawingAppearance:^{
        [NSGraphicsContext saveGraphicsState];
        NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
        [back setFill];
        NSRectFill(NSMakeRect(0, 0, size.width, size.height));
        draw();
        [NSGraphicsContext restoreGraphicsState];
    }];
    return [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:path atomically:YES];
}

int rb_tray_ui_render(const char *dir) {
    @autoreleasepool {
        static RbTraySnap s;
        for (int i = 0; i < 12; ++i) {   // enough history for the graphs to have a shape
            rb_tray_sample(&s, true, true, true);
            [NSThread sleepForTimeInterval:0.15];
        }
        // An hour, or a stretch on battery, can't be sampled here, so the third
        // panel draws made-up ones.
        static RbTraySnap past;
        past = s;
        past.bat_present = true;
        past.bat_on_ac = past.bat_charging = false;
        past.bat_percent = 64;
        past.bat_watts = -11.3;
        past.bat_minutes_left = 215;
        past.drain_minutes = 72;
        past.drain_len = 3;
        past.drain_part[0] = 0.31;
        past.drain_part[1] = 0.08;
        past.drain_part[2] = 0.03;
        strlcpy(past.drain_app[2], "Slack", sizeof past.drain_app[2]);
        strlcpy(past.drain_app[0], "Google Chrome", sizeof past.drain_app[0]);
        strlcpy(past.drain_app[1], "Xcode", sizeof past.drain_app[1]);
        for (int i = 0; i < RB_TRAY_MOMENTS; ++i) {
            RbTrayMoment *m = &past.hour[i];
            const BOOL spike = i >= 150 && i < 170;
            *m = (RbTrayMoment){.cpu = i < 30 ? -1 : spike ? 0.92f : 0.12f + 0.06f * (float)(i % 5), .napps = i < 30 ? 0 : 2,
                                .app_cpu = {spike ? 612 : 38, 21}};
            strlcpy(m->app[0], spike ? "Xcode" : "Safari", sizeof m->app[0]);
            strlcpy(m->app[1], "Music", sizeof m->app[1]);
        }
        BOOL ok = YES;
        for (NSString *tag in @[ @"light", @"dark", @"hour" ]) {
            NSAppearance *look = [NSAppearance appearanceNamed:[tag isEqualToString:@"light"] ? NSAppearanceNameAqua : NSAppearanceNameDarkAqua];
            const BOOL hour = [tag isEqualToString:@"hour"];
            PanelView *v = [PanelView new];
            v.appearance = look;
            v.byHour = hour;
            [v show:hour ? &past : &s];
            if (hour) [v setHover:(Hit){HitMoment, 160}];
            const NSSize size = v.fittingSize;
            ok &= writePNG([str(dir) stringByAppendingPathComponent:[NSString stringWithFormat:@"panel-%@.png", tag]], size, look,
                           NSColor.windowBackgroundColor, ^{
                NSAffineTransform *flip = [NSAffineTransform transform];
                [flip translateXBy:0 yBy:size.height];
                [flip scaleXBy:1 yBy:-1];
                [flip concat];
                NSGraphicsContext *cg = [NSGraphicsContext graphicsContextWithCGContext:NSGraphicsContext.currentContext.CGContext flipped:YES];
                [NSGraphicsContext saveGraphicsState];
                NSGraphicsContext.currentContext = cg;
                [v drawRect:v.bounds];
                [NSGraphicsContext restoreGraphicsState];
            });
        }
        // Icons: a row per health level, calm (template black) and alerting.
        ok &= writePNG([str(dir) stringByAppendingPathComponent:@"icons.png"], NSMakeSize(300, 52),
                       [NSAppearance appearanceNamed:NSAppearanceNameAqua], NSColor.whiteColor, ^{
            for (int row = 0; row < 2; ++row) {
                RbTraySnap t = s;
                t.health = row ? 3 : 0;
                CGFloat x = 8;
                for (NSInteger i = 0; i < IconStyleCount; ++i) {
                    NSImage *img = statusImage((IconStyle)i, &t);
                    [img drawAtPoint:NSMakePoint(x, row ? 6 : 30) fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1];
                    x += img.size.width + 16;
                }
            }
        });
        return ok ? 0 : 1;
    }
}
