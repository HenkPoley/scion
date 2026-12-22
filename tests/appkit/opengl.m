/* Exercise direct swaps, the cached bottom view and the composited fallback (WGL on Windows, EGL on Linux). */
#import <AppKit/AppKit.h>
#include "../../src/uibridge.h"
#include <stdio.h>
#include <math.h>

int64_t _scion_ui(int, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
void glClearColor(float, float, float, float);
void glClear(unsigned);
void glViewport(int, int, int, int);
void glGenTextures(int, unsigned *), glDeleteTextures(int, const unsigned *), glBindTexture(unsigned, unsigned), glTexParameteri(unsigned, unsigned, int), glTexEnvi(unsigned, unsigned, int), glPixelStorei(unsigned, int);
void glEnable(unsigned), glDisable(unsigned), glBegin(unsigned), glEnd(void), glTexCoord2f(float, float), glVertex2f(float, float), glColor3f(float, float, float), glRotatef(float, float, float, float), glLoadIdentity(void);
void glTexImage2D(unsigned, int, int, int, int, int, unsigned, unsigned, const void *), glReadPixels(int, int, int, int, unsigned, unsigned, void *), glGetIntegerv(unsigned, int *), glPushClientAttrib(unsigned), glPopClientAttrib(void), glFlush(void);
int gluBuild2DMipmaps(unsigned, int, int, int, unsigned, unsigned, const void *);
@interface NSOpenGLContext : NSObject
- (void)makeCurrentContext;
+ (void)clearCurrentContext;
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
/* a texture of a green and a blue half, turned by 180 degrees; then its smallest mipmap level, the mean of a pattern */
static int textures(NSOpenGLContext *c) {
    enum { TEX = 0xde1, RGBA = 0x1908, BYTE = 0x1401, UNPACK_ALIGNMENT = 0xcf5 };
    unsigned tex = 0, px[2] = { 0, 0 }, halves[2] = { 0xff00ff00, 0xffff0000 }, tiles[64 * 64]; int vp[4] = { 0 }, align = 0;
    for (int i = 0; i < 64 * 64; i++) tiles[i] = (i ^ i / 64) & 1 ? 0xffffffff : 0xff000000;
    [c makeCurrentContext];
    glViewport(0, 0, 64, 64); glGetIntegerv(0xba2, vp);
    glPushClientAttrib(1); glPixelStorei(UNPACK_ALIGNMENT, 1); glPopClientAttrib(); glGetIntegerv(UNPACK_ALIGNMENT, &align);
    glGenTextures(1, &tex); glBindTexture(TEX, tex); glTexEnvi(0x2300, 0x2200, 0x2100);
    glTexParameteri(TEX, 0x2801, 0x2600); glTexParameteri(TEX, 0x2800, 0x2600);
    glTexImage2D(TEX, 0, RGBA, 2, 1, 0, RGBA, BYTE, halves);
    for (int pass = 0; pass < 2; pass++) {
        if (pass) { glTexParameteri(TEX, 0x2801, 0x2701); gluBuild2DMipmaps(TEX, RGBA, 64, 64, RGBA, BYTE, tiles); }
        glClearColor(0, 0, 0, 1); glClear(0x4000); glEnable(TEX); glColor3f(1, 1, 1);
        glLoadIdentity(); glRotatef(180, 0, 0, 1);
        float r = pass ? 1 / 32.0f : 1;   /* 2 x 2 pixels: the driver takes a small level */
        glBegin(7); glTexCoord2f(0, 0); glVertex2f(-r, -r); glTexCoord2f(1, 0); glVertex2f(r, -r); glTexCoord2f(1, 1); glVertex2f(r, r); glTexCoord2f(0, 1); glVertex2f(-r, r); glEnd();
        glDisable(TEX); glLoadIdentity(); glFlush();
        if (!pass) { glReadPixels(8, 32, 1, 1, RGBA, BYTE, &px[0]); glReadPixels(56, 32, 1, 1, RGBA, BYTE, &px[1]);
            if (px[0] != 0xffff0000 || px[1] != 0xff00ff00) { printf("texture: %08x %08x\n", px[0], px[1]); return 1; } }
        else { glReadPixels(32, 32, 1, 1, RGBA, BYTE, px); int v = px[0] & 255; if (v < 100 || v > 156) { printf("mipmap: %08x\n", px[0]); return 1; } }
    }
    glDeleteTextures(1, &tex); glBindTexture(TEX, 0);
    [NSOpenGLContext clearCurrentContext];
    int none[4] = { -1, -1, -1, -1 }; glGetIntegerv(0xba2, none);
    if (tex == 0 || vp[2] != 64 || align != 4 || none[2] != -1) { printf("state: %u %d %d %d\n", tex, vp[2], align, none[2]); return 1; }
    return 0;
}
int main(void) {
    @autoreleasepool {
        if (_scion_ui(MW_GL_TEST, 0, 0, 0, 0, 0) != 1) {
            puts("OPENGL OK (host has no OpenGL test hook)");
            return 0;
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
            if (_scion_ui(MW_GL_TEST, 1, 0, 0, 0, 0) != (i == 2 ? 5 : 3)) return 1;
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
        if (textures([surface openGLContext])) return 1;
        puts("OPENGL OK");
    }
    return 0;
}
