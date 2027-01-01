// SPDX-License-Identifier: MIT
// t30scroll [SECONDS=60] [X,Y,W,H]   a window of its own with a large ruled page in it (default: 700x500 points in the middle of the desktop, where kern.t30_touch_scroll_play puts its fingers).
// Prints every scroll event and click it gets, and at the end the sums and how far the page really moved. Touches no other window.
//   wheel 10 of T30Touch must arrive as 10 points ("precise"), not 100; fingers up = the page goes up = its visible top grows.
// t30scroll self   the same without a window or real events: three events made here go to the page directly, to test this program itself.
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
static double gStart, gX, gY; static long gEvents, gCoarse, gPhased, gDowns, gRights, gDrags; static double gLast, gLongest;
static double ms(void) { return (CACurrentMediaTime() - gStart) * 1000; }
@interface Page : NSView
@end
@implementation Page
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)event { (void)event; return YES; }
- (void)drawRect:(NSRect)r
{
    [NSColor.whiteColor set]; NSRectFill(r); NSDictionary *a = @{NSFontAttributeName : [NSFont monospacedDigitSystemFontOfSize:12 weight:NSFontWeightRegular], NSForegroundColorAttributeName : NSColor.blackColor};
    for (int y = (int)NSMinY(r) / 25 * 25; y < NSMaxY(r); y += 25) for (int x = (int)NSMinX(r) / 100 * 100; x < NSMaxX(r); x += 100) {
        [[NSColor colorWithWhite:(y / 25 + x / 100) % 2 ? 0.93 : 1 alpha:1] set]; NSRectFill(NSMakeRect(x, y, 100, 25)); [[NSString stringWithFormat:@"%d,%d", x, y] drawAtPoint:NSMakePoint(x + 4, y + 4) withAttributes:a]; }
}
- (void)mouseDown:(NSEvent *)e { gDowns++; printf("%8.1f ms button down at %.0f,%.0f\n", ms(), e.locationInWindow.x, e.locationInWindow.y); }
- (void)mouseDragged:(NSEvent *)e { (void)e; gDrags++; }
- (void)mouseUp:(NSEvent *)e { printf("%8.1f ms button up at %.0f,%.0f\n", ms(), e.locationInWindow.x, e.locationInWindow.y); }
- (void)rightMouseDown:(NSEvent *)e { gRights++; printf("%8.1f ms right button down at %.0f,%.0f\n", ms(), e.locationInWindow.x, e.locationInWindow.y); }
@end
@interface Scroller : NSScrollView
@end
@implementation Scroller
- (void)scrollWheel:(NSEvent *)e
{
    const double now = ms(); gEvents++; gX += e.scrollingDeltaX; gY += e.scrollingDeltaY; gCoarse += !e.hasPreciseScrollingDeltas; gPhased += e.phase || e.momentumPhase;
    if (gLast && now - gLast < 200 && now - gLast > gLongest) gLongest = now - gLast;
    gLast = now; [super scrollWheel:e];
    const NSPoint top = self.contentView.bounds.origin;
    printf("%8.1f ms scroll %+.1f,%+.1f %s, phase %lu/%lu, natural %d; page at %.1f,%.1f\n", now, e.scrollingDeltaX, e.scrollingDeltaY, e.hasPreciseScrollingDeltas ? "precise" : "COARSE", (unsigned long)e.phase, (unsigned long)e.momentumPhase, e.isDirectionInvertedFromDevice, top.x, top.y);
}
@end
int main(int argc, char **argv)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0); const bool self = argc > 1 && !strcmp(argv[1], "self"); const double seconds = argc > 1 && !self ? atof(argv[1]) : 60; double x = -1, y = 0, w = 700, h = 500;
        if (argc > 2 && sscanf(argv[2], "%lf,%lf,%lf,%lf", &x, &y, &w, &h) != 4) { fprintf(stderr, "t30scroll: X,Y,W,H wanted\n"); return 2; }
        [NSApplication sharedApplication]; [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory]; const NSRect screen = NSScreen.mainScreen.frame;
        if (x < 0) x = (screen.size.width - w) / 2, y = (screen.size.height - h) / 2;
        NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(x, NSMaxY(screen) - y - h, w, h) styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO]; window.level = NSFloatingWindowLevel;
        Scroller *scroller = [[Scroller alloc] initWithFrame:NSMakeRect(0, 0, w, h)]; scroller.hasVerticalScroller = scroller.hasHorizontalScroller = YES; scroller.documentView = [[Page alloc] initWithFrame:NSMakeRect(0, 0, 20000, 20000)]; window.contentView = scroller;
        const NSPoint first = NSMakePoint(10000, 10000); [scroller.contentView scrollToPoint:first]; [scroller reflectScrolledClipView:scroller.contentView]; gStart = CACurrentMediaTime();
        void (^end)(void) = ^{
            const NSPoint now = scroller.contentView.bounds.origin;
            printf("t30scroll: %ld scroll events (%ld coarse, %ld with a phase), sum %+.0f,%+.0f points; the page moved %+.0f,%+.0f; longest pause while scrolling %.1f ms; clicks %ld, right clicks %ld, drags %ld\n", gEvents, gCoarse, gPhased, gX, gY, first.x - now.x, first.y - now.y, gLongest, gDowns, gRights, gDrags);
            exit(0); };
        if (self) {
            for (int i = 1; i <= 3; i++) { CGEventRef e = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitPixel, 2, -10 * i, 5 * i); [scroller scrollWheel:[NSEvent eventWithCGEvent:e]]; CFRelease(e); }
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 2), dispatch_get_main_queue(), end);
        } else { [window orderFrontRegardless]; printf("t30scroll: window at %.0f,%.0f, %.0fx%.0f, desktop %.0fx%.0f points; %.0f s\n", x, y, w, h, screen.size.width, screen.size.height, seconds); dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(seconds * 1e9)), dispatch_get_main_queue(), end); }
        [NSApp run];
    }
}
