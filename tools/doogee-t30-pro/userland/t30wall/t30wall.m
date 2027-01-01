// SPDX-License-Identifier: MIT
// t30wall [FILE]   without FILE: says which picture is the wallpaper; with FILE: makes this picture file the wallpaper of every screen (as the user who is logged in)
#import <AppKit/AppKit.h>
int main(int argc, char **argv)
{
  @autoreleasepool {
    [NSApplication sharedApplication]; int bad = 0;
    for (NSScreen *s in NSScreen.screens) {
      NSWorkspace *w = NSWorkspace.sharedWorkspace;
      if (argc > 1) {
        NSURL *u = [NSURL fileURLWithPath:@(argv[1])]; NSError *e = nil;
        if (![NSFileManager.defaultManager isReadableFileAtPath:u.path]) { printf("t30wall: cannot read %s\n", argv[1]); return 1; }
        if (![w setDesktopImageURL:u forScreen:s options:@{ NSWorkspaceDesktopImageScalingKey: @(NSImageScaleProportionallyUpOrDown), NSWorkspaceDesktopImageAllowClippingKey: @YES } error:&e]) {
          printf("t30wall: %s\n", e.localizedDescription.UTF8String); bad = 1;
        }
      }
      printf("t30wall: %s\n", [w desktopImageURLForScreen:s].path.UTF8String ?: "none");
    }
    return bad;
  }
}
