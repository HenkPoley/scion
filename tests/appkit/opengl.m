/* Exercise direct swaps, the cached bottom view and the composited fallback (WGL on Windows, EGL on Linux). */
#import <AppKit/AppKit.h>
#include "../../src/uibridge.h"
#include <stdio.h>
#include <math.h>

int64_t _scion_ui(int, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
void glClearColor(float, float, float, float);
void glClear(unsigned);
void glViewport(int, int, int, int);
@interface NSOpenGLContext : NSObject
- (void)makeCurrentContext;
- (void)flushBuffer;
@end
@interface NSOpenGLView : NSView
- (instancetype)initWithFrame:(NSRect)frame pixelFormat:(id)format;
- (NSOpenGLContext *)openGLContext;
@end
@interface Surface : NSOpenGLView @end
@implementation Surface
- (void)drawRect:(NSRect)rect {
    NSRect pixels = [self convertRectToBacking:self.bounds];
    [[self openGLContext] makeCurrentContext];
    glViewport(0, 0, lround(pixels.size.width), lround(pixels.size.height));
    glClearColor(1, 0, 0, 1);
    glClear(0x4000); /* GL_COLOR_BUFFER_BIT */
    [[self openGLContext] flushBuffer];
}
@end
@interface Strip : NSView
@property BOOL blue;
@end
@implementation Strip
- (void)drawRect:(NSRect)rect {
    [(_blue ? [NSColor blueColor] : [NSColor greenColor]) setFill];
    NSRectFill(self.bounds);
}
@end
/* what the window shows where the guest composites it: BGRA at x, y from the top left, 0 without such pixels */
static unsigned shown(NSWindow *w, int x, int y) {
    MwImage img = {0};
    if (_scion_ui(UI_TEST, 3, (uint64_t)w.windowNumber, (uint64_t)(uintptr_t)&img, 0, 0) != 1) return 0;
    CGFloat s = w.backingScaleFactor;
    unsigned px = ((unsigned *)img.pixels)[(size_t)(y * s) * img.w + (size_t)(x * s)];
    _scion_ui(UI_FREE, (uint64_t)(uintptr_t)img.pixels, 0, 0, 0, 0);
    return px & 0xffffff;
}
int main(void) {
    @autoreleasepool {
        if (_scion_ui(MW_GL_TEST, 0, 0, 0, 0, 0) != 1) {
            puts("the host has no OpenGL test hook");
            return 77;   /* skipped */
        }
        [NSApplication sharedApplication];
        NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(80, 80, 320, 240)
            styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
        Surface *surface = [[Surface alloc] initWithFrame:NSMakeRect(0, 24, 320, 216) pixelFormat:nil];
        Strip *strip = [[Strip alloc] initWithFrame:NSMakeRect(0, 0, 320, 24)];
        [w.contentView addSubview:surface];
        [w.contentView addSubview:strip];
        [w makeKeyAndOrderFront:nil];
        for (int i = 0; i < 3; ++i) {
            if (i == 2) { strip.blue = YES; strip.needsDisplay = YES; }
            _scion_ui(MW_GL_TEST, 0, 0, 0, 0, 0);
            [w display];
            int expected = i == 2 ? 5 : 3;
            int actual = (int)_scion_ui(MW_GL_TEST, 1, 0, 0, 0, 0);
            if (actual != expected) {
                printf("swap %d: expected pixel mask %d, got %d\n", i + 1, expected, actual);
                return 1;
            }
        }
        /* a third view: the guest composites the frame, and the window shows that instead of the swapped one */
        Strip *over = [[Strip alloc] initWithFrame:NSMakeRect(0, 200, 40, 40)];
        [w.contentView addSubview:over];
        [w display];
        unsigned gl = shown(w, 160, 100), corner = shown(w, 10, 10), bottom = shown(w, 160, 230);
        if (gl != 0xff0000 || corner != 0x00ff00 || bottom != 0x0000ff) {
            printf("composited: %06x %06x %06x\n", gl, corner, bottom);
            return 1;
        }
        /* and back to direct swaps */
        [over removeFromSuperview];
        _scion_ui(MW_GL_TEST, 0, 0, 0, 0, 0);
        [w display];
        if (_scion_ui(MW_GL_TEST, 1, 0, 0, 0, 0) != 5) { puts("no direct swap after compositing"); return 1; }
        puts("OPENGL OK");
    }
    return 0;
}
