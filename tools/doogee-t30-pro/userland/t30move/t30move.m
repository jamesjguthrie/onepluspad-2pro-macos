// SPDX-License-Identifier: MIT
// t30move [SECONDS=10] [WIDTH=1000] [HEIGHT=700]   moves a window of its own in a circle, one step per tick of the display, then ends:
// the same picture every time, to compare how many frames a second the desktop shows. Prints the ticks it got. Touches no other window.
// t30move at DWELL X,Y[,W,H] ...   stays DWELL seconds near each place (top left corner in points, as t30wins shows it), swinging by T30_SWING=RADIUS,SPEED (points, radians a second; 20,6), and prints
// the machine time of each stay: what a frame costs depends on what the window covers (work with the display driver's timeline).
// A window sits on whole points: with the 6,9 of before 2026-12-28 it stood still in 8.6 % of the refreshes, so no more than 53.7 pictures a second could be shown.
// t30move ptr X,Y   puts the mouse pointer there and prints where it was, where it is, and the part of the screen the Dock and the menu bar leave free.
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#include <mach/mach_time.h>
@interface Mover : NSObject
@property NSWindow *window; @property double seconds, start; @property long ticks; @property NSPoint middle; @property double rx, ry;
@property double dwell, radius, speed; @property long still; @property NSPoint last; @property NSArray<NSValue *> *places; @property NSInteger at; @property uint64_t since;
@end
@implementation Mover
- (void)tick:(CADisplayLink *)link
{
    const double now = CACurrentMediaTime();
    if (!self.start) self.start = now;
    const double t = now - self.start;
    self.ticks++;
    if (self.places) {
        const NSInteger n = (NSInteger)(t / self.dwell);
        if (n != self.at || self.ticks == 1) {
            if (self.ticks > 1) { const NSRect p = self.places[self.at].rectValue; printf("t30move: at %.0f,%.0f,%.0f,%.0f from %llu to %llu\n", p.origin.x, p.origin.y, p.size.width, p.size.height, self.since, mach_absolute_time()); fflush(stdout); }
            if (n >= (NSInteger)self.places.count) { printf("t30move: %ld ticks in %.2f s, %.1f a second, %ld without a move\n", self.ticks, t, self.ticks / t, self.still); exit(0); }
            self.at = n; self.since = mach_absolute_time();
        }
        const NSRect p = self.places[n].rectValue; const double top = NSMaxY(NSScreen.mainScreen.frame);
        const NSRect f = NSMakeRect(p.origin.x + self.radius * cos(t * self.speed), top - p.origin.y - p.size.height + self.radius * sin(t * self.speed), p.size.width, p.size.height);
        if (NSEqualSizes(self.window.frame.size, f.size)) [self.window setFrameOrigin:f.origin]; else [self.window setFrame:f display:NO];
        if (NSEqualPoints(self.window.frame.origin, self.last)) self.still++;
        self.last = self.window.frame.origin;
        return;
    }
    [self.window setFrameOrigin:NSMakePoint(self.middle.x + self.rx * cos(t * 2.5), self.middle.y + self.ry * sin(t * 2.5))];
    if (t >= self.seconds) {
        printf("t30move: %ld ticks in %.2f s, %.1f a second\n", self.ticks, t, self.ticks / t);
        fflush(stdout);
        exit(0);
    }
}
@end
int main(int argc, char **argv)
{
    @autoreleasepool {
        if (argc == 3 && !strcmp(argv[1], "ptr")) {
            double x, y; if (sscanf(argv[2], "%lf,%lf", &x, &y) != 2) { fprintf(stderr, "t30move: X,Y wanted\n"); return 2; }
            CGEventRef a = CGEventCreate(NULL); const CGPoint before = CGEventGetLocation(a); CFRelease(a);
            const CGError e = CGWarpMouseCursorPosition(CGPointMake(x, y)); usleep(300000);
            CGEventRef b = CGEventCreate(NULL); const CGPoint now = CGEventGetLocation(b); CFRelease(b);
            const NSRect v = NSScreen.mainScreen.visibleFrame, f = NSScreen.mainScreen.frame;
            printf("t30move: pointer was %.0f,%.0f, is %.0f,%.0f, error %d; free part x %.0f..%.0f y %.0f..%.0f (from the top)\n", before.x, before.y, now.x, now.y, e,
                NSMinX(v), NSMaxX(v), NSMaxY(f) - NSMaxY(v), NSMaxY(f) - NSMinY(v));
            return e != kCGErrorSuccess;
        }
        const bool still = argc > 3 && !strcmp(argv[1], "at");
        const double seconds = still ? 60 : argc > 1 ? atof(argv[1]) : 10, w = !still && argc > 2 ? atof(argv[2]) : 1000, h = !still && argc > 3 ? atof(argv[3]) : 700;
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        const NSRect s = NSScreen.mainScreen.visibleFrame;
        const double W = MIN(w, s.size.width * 0.7), H = MIN(h, s.size.height * 0.7);
        Mover *m = [Mover new];
        m.seconds = MIN(MAX(seconds, 1), 120);
        m.rx = (s.size.width - W) / 2 * 0.9; m.ry = (s.size.height - H) / 2 * 0.9;
        m.middle = NSMakePoint(NSMidX(s) - W / 2, NSMidY(s) - H / 2);
        NSWindow *win = [[NSWindow alloc] initWithContentRect:NSMakeRect(m.middle.x + m.rx, m.middle.y, W, H)
            styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
        win.title = @"Speed test: this window closes by itself";
        win.releasedWhenClosed = NO;
        NSTextField *text = [NSTextField wrappingLabelWithString:[@"" stringByPaddingToLength:2400 withString:@"The quick brown fox jumps over the lazy dog. "
            startingAtIndex:0]];
        text.frame = NSInsetRect(win.contentView.bounds, 20, 20);
        [win.contentView addSubview:text];
        m.window = win;
        if (still) {
            NSMutableArray *a = [NSMutableArray array];
            for (int i = 3; i < argc; i++) { double x = 0, y = 0, pw = W, ph = H; if (sscanf(argv[i], "%lf,%lf,%lf,%lf", &x, &y, &pw, &ph) < 2) { fprintf(stderr, "t30move: X,Y[,W,H] wanted\n"); return 2; } [a addObject:[NSValue valueWithRect:NSMakeRect(x, y, pw, ph)]]; }
            m.radius = 20; m.speed = 6; double sr, sw; const char *swing = getenv("T30_SWING"); if (swing && sscanf(swing, "%lf,%lf", &sr, &sw) == 2) { m.radius = MIN(MAX(sr, 1), 200); m.speed = MIN(MAX(sw, .5), 30); }
            m.places = a; m.dwell = MIN(MAX(atof(argv[2]), .5), 20);
        }
        [win orderFrontRegardless];
        CADisplayLink *link = [win displayLinkWithTarget:m selector:@selector(tick:)];
        [link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)((m.seconds + 15) * 1e9)), dispatch_get_main_queue(), ^{
            printf("t30move: only %ld ticks, given up\n", m.ticks); exit(1); });
        [NSApp run];
    }
    return 0;
}
