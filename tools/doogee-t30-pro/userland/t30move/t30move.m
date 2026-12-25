// SPDX-License-Identifier: MIT
// t30move [SECONDS=10] [WIDTH=1000] [HEIGHT=700]   moves a window of its own in a circle, one step per tick of the display, then ends:
// the same picture every time, to compare how many frames a second the desktop shows. Prints the ticks it got. Touches no other window.
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
@interface Mover : NSObject
@property NSWindow *window; @property double seconds, start; @property long ticks; @property NSPoint middle; @property double rx, ry;
@end
@implementation Mover
- (void)tick:(CADisplayLink *)link
{
    const double now = CACurrentMediaTime();
    if (!self.start) self.start = now;
    const double t = now - self.start;
    self.ticks++;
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
        const double seconds = argc > 1 ? atof(argv[1]) : 10, w = argc > 2 ? atof(argv[2]) : 1000, h = argc > 3 ? atof(argv[3]) : 700;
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
        [win orderFrontRegardless];
        CADisplayLink *link = [win displayLinkWithTarget:m selector:@selector(tick:)];
        [link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)((m.seconds + 15) * 1e9)), dispatch_get_main_queue(), ^{
            printf("t30move: only %ld ticks, given up\n", m.ticks); exit(1); });
        [NSApp run];
    }
    return 0;
}
