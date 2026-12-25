// SPDX-License-Identifier: MIT
// t30wins   the windows on the screen, front to back: layer, owner, position, size, alpha. No titles, no pictures.
#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
int main(void)
{
  @autoreleasepool {
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    if (!list) { printf("no window list (not in the user's session?)\n"); return 1; }
    for (NSDictionary *w in (__bridge NSArray *)list) {
      NSDictionary *b = w[(id)kCGWindowBounds];
      printf("%6ld %-28s %5d,%5d %5dx%-5d alpha %.2f\n", [w[(id)kCGWindowLayer] longValue], [w[(id)kCGWindowOwnerName] UTF8String] ?: "?", [b[@"X"] intValue],
             [b[@"Y"] intValue], [b[@"Width"] intValue], [b[@"Height"] intValue], [w[(id)kCGWindowAlpha] doubleValue]);
    }
    CFRelease(list);
  }
  return 0;
}
