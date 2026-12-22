/* Legacy OpenGL views backed by the host window's compatibility context. */
#import "internal.h"
#include <stdio.h>
#include <stdlib.h>
void _scion_gl_flush(void);
@interface NSOpenGLPixelFormat : NSObject
- (instancetype)initWithAttributes:(const uint32_t *)attributes;
@end
@implementation NSOpenGLPixelFormat
- (instancetype)initWithAttributes:(const uint32_t *)a {
    /* attributes with a value: buffer sizes, samples, renderer, screen mask, virtual screens, profile */
    for (; a && *a; a++) {
        if (*a == 54) { [self release]; return nil; }   /* NSOpenGLPFAFullScreen: contexts draw in views only */
        if (*a == 7 || *a == 8 || (*a >= 11 && *a <= 14) || *a == 55 || *a == 56 || *a == 70 || *a == 84 || *a == 99 || *a == 128) a++;
    }
    return [super init];
}
@end
@interface NSOpenGLContext : NSObject {
    uint64_t _ctx, _hwnd;
    NSRect _bounds;
    void *_pixels;
    size_t _capacity;
    BOOL _direct, _flushed;
    NSView *_stripView;
    NSColor *_stripBackground;
    CGFloat _stripScale, _stripInset;
    NSRect _stripBounds;
}
- (instancetype)initWithFormat:(NSOpenGLPixelFormat *)f shareContext:(NSOpenGLContext *)s;
- (void)setView:(NSView *)v;
- (void)makeCurrentContext;
- (void)update;
+ (void)clearCurrentContext;
- (void)clearDrawable;
- (void)flushBuffer;
- (void)setValues:(const int *)v forParameter:(int)p;
@end
@implementation NSOpenGLContext
- (instancetype)initWithFormat:(NSOpenGLPixelFormat *)f shareContext:(NSOpenGLContext *)s { return [super init]; }
- (void)setView:(NSView *)v {
    uint64_t h = [[v window] _mwHwnd];
    NSRect bounds = [v bounds];
    if (h && (h != _hwnd || !NSEqualSizes(_bounds.size, bounds.size)) && getenv("SCION_TRACE_GL")) {
        mw_frame_trace("scion: GL view %g x %g points scale=%g\n", bounds.size.width, bounds.size.height, v.window.backingScaleFactor);
    }
    _bounds = bounds;
    if (!h || (h == _hwnd && _ctx)) return;
    [self _mwForgetStrip];
    _scion_gl_flush();
    if (_ctx) ui(MW_GL_CONTEXT, 2, _ctx, 0, 0, 0);
    _hwnd = h; _ctx = ui(MW_GL_CONTEXT, 0, h, 0, 0, 0);
    if (_ctx == (uint64_t)-1) _ctx = 0;
}
- (void)makeCurrentContext {
    if (!_ctx) return;
    _scion_gl_flush(); /* submit queued commands to the previous context */
    ui(MW_GL_BIND, _hwnd, _ctx, 0, 0, 0);
}
- (void)update {}
+ (void)clearCurrentContext { _scion_gl_flush(); ui(MW_GL_BIND, 0, 0, 0, 0, 0); }
- (void)clearDrawable {}
- (void)_mwForgetStrip {
    [_stripView release]; _stripView = nil;
    [_stripBackground release]; _stripBackground = nil;
}
- (BOOL)_mwDrawWithBar:(NSView *)bar view:(NSView *)view scale:(CGFloat)s {
    NSRect b = bar.frame;
    CGFloat inset = view.frame.origin.y;
    NSColor *bg = view.window.backgroundColor;
    MwImage strip = {(uint32_t)lround(b.size.width*s), (uint32_t)lround(b.size.height*s), NULL};
    BOOL dirty = bar != _stripView || bar.needsDisplay || bar.superview.needsDisplay ||
        _stripBackground != bg || _stripScale != s || _stripInset != inset || !NSEqualRects(_stripBounds, bar.bounds);
    CGContextRef c = NULL;
    if (dirty) {
        CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
        c = CGBitmapContextCreate(NULL, strip.w, strip.h, 8, strip.w*4, space,
            kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
        CGColorSpaceRelease(space);
        if (!c) return NO;
        CGContextScaleCTM(c, s, s);
        /* Any overlap with the drawable remains transparent until the bar draws. */
        CGContextSetFillColorWithColor(c, (bg ?: [NSColor windowBackgroundColor]).CGColor);
        CGContextFillRect(c, CGRectMake(0, 0, b.size.width, inset));
        mw_render_view_into(bar, c, NULL);
        strip.pixels = CGBitmapContextGetData(c);
    }
    BOOL ok = [self _mwDrawDirect:view scale:s strip:&strip];
    if (c) CGContextRelease(c);
    if (!ok || dirty) [self _mwForgetStrip];
    if (ok && dirty) {
        _stripView = [bar retain];
        _stripBackground = [bg retain];
        _stripScale = s; _stripInset = inset; _stripBounds = bar.bounds;
    }
    return ok;
}
- (BOOL)_mwDrawDirect:(NSView *)view scale:(CGFloat)s strip:(MwImage *)strip {
    if (!_ctx || _direct) return NO;
    [self makeCurrentContext];
    if (ui(MW_GL_BEGIN_WINDOW, _hwnd, _ctx, lround(_bounds.size.width*s),
           lround(_bounds.size.height*s), lround(view.frame.origin.y*s)) != 1) return NO;
    _direct = YES;
    _flushed = NO;
    [view drawRect:_bounds];
    _scion_gl_flush();
    _direct = NO;
    return ui(MW_GL_END_WINDOW, _ctx, U(strip), _flushed, 0, 0) == 1;
}
- (void)flushBuffer {
    if (!_ctx) return;
    _scion_gl_flush();
    if (_direct) { _flushed = YES; return; }
    [self _mwForgetStrip];
    CGContextRef dst = [[NSGraphicsContext currentContext] CGContext];
    if (!dst) { ui(MW_GL_SWAP, 0, 0, 0, 0, 0); return; }
    /* The viewport is in backing pixels, which can exceed the view's
       point dimensions on high-DPI displays. */
    int viewport[4] = {0};
    ui(MW_GL_VIEWPORT, U(viewport), 0, 0, 0, 0);
    size_t w = viewport[2] > 0 ? (size_t)viewport[2] : 0;
    size_t h = viewport[3] > 0 ? (size_t)viewport[3] : 0;
    if (!w || !h || w > 16384 || h > 16384) return;
    size_t bytes = w * h * 4;
    if (_capacity < bytes) {
        void *pixels = realloc(_pixels, bytes);
        if (!pixels) return;
        _pixels = pixels;
        _capacity = bytes;
    }
    if (ui(MW_GL_READ, w, h, U(_pixels), 0, 0)) {
        CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
        CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, _pixels, bytes, NULL);
        CGImageRef image = CGImageCreate(w, h, 8, 32, w * 4, space, kCGImageAlphaNoneSkipLast, provider, NULL, false, 0);
        CGDataProviderRelease(provider);
        CGColorSpaceRelease(space);
        if (image) {
            /* GL starts at the bottom. Reverse rows during compositing. */
            NSRect target = _bounds;
            target.origin.y += target.size.height;
            target.size.height = -target.size.height;
            CGContextDrawImage(dst, target, image);
            CGImageRelease(image);
        }
    }
}
- (void)setValues:(const int *)v forParameter:(int)p {}
- (void)dealloc {
    [self _mwForgetStrip];
    free(_pixels);
    if (_ctx) {
        _scion_gl_flush();
        ui(MW_GL_BIND, _hwnd, 0, 0, 0, 0);
        ui(MW_GL_CONTEXT, 2, _ctx, 0, 0, 0);
    }
    [super dealloc];
}
@end
@interface NSOpenGLView : NSView { NSOpenGLContext *_glContext; NSOpenGLPixelFormat *_glFormat; }
- (instancetype)initWithFrame:(NSRect)r pixelFormat:(NSOpenGLPixelFormat *)f;
- (NSOpenGLContext *)openGLContext;
- (NSOpenGLPixelFormat *)pixelFormat;
- (void)prepareOpenGL;
- (void)reshape;
@end
@implementation NSOpenGLView
- (instancetype)initWithFrame:(NSRect)r pixelFormat:(NSOpenGLPixelFormat *)f {
    if ((self = [super initWithFrame:r])) _glFormat = [f retain];
    return self;
}
- (NSOpenGLPixelFormat *)pixelFormat { return _glFormat; }
- (NSOpenGLContext *)openGLContext {
    if (!_glContext) _glContext = [[NSOpenGLContext alloc] initWithFormat:_glFormat shareContext:nil];
    [_glContext setView:self];
    return _glContext;
}
- (BOOL)isOpaque { return YES; }
- (void)prepareOpenGL {}
- (void)reshape {}
- (void)dealloc { [_glContext release]; [_glFormat release]; [super dealloc]; }
@end

/* A full-width GL drawable with an optional AppKit strip below it.
   Keep the general compositor for layers, transforms, other siblings,
   transparent windows and offscreen drawing. */
BOOL mw_gl_render_window(NSWindow *w, NSView *root, CGFloat scale) {
    NSView *view = root, *bar = nil;
    if ([root class] == [NSView class]) {
        NSArray *children = root.subviews;
        if (children.count < 1 || children.count > 2) return NO;
        view = children[0];
        if (children.count == 2) bar = children[1];
    }
    if (![view isKindOfClass:[NSOpenGLView class]] || getenv("SCION_GL_BITMAP") ||
        !w.isOpaque || [w _mwTransparent] || root.layer || root.isFlipped || root.alphaValue != 1 ||
        view.layer || view.isFlipped || view.isHidden || !view.isOpaque || view.alphaValue != 1 ||
        view.subviews.count || !NSEqualSizes(root.frame.size, root.bounds.size) ||
        !NSEqualPoints(root.bounds.origin, NSZeroPoint)) return NO;
    NSRect f = view.frame;
    if (f.origin.x != 0 || f.origin.y < 0 || f.size.width != root.bounds.size.width ||
        NSMaxY(f) != root.bounds.size.height || !NSEqualSizes(f.size, view.bounds.size) ||
        !NSEqualPoints(view.bounds.origin, NSZeroPoint)) return NO;
    if (!bar && f.origin.y != 0) return NO;
    NSOpenGLContext *gl = [(NSOpenGLView *)view openGLContext];
    if (!bar) return [gl _mwDrawDirect:view scale:scale strip:NULL];
    NSRect b = bar.frame;
    if (bar.isHidden || bar.layer || bar.subviews.count || b.origin.x || b.origin.y ||
        bar.alphaValue != 1 || !NSEqualSizes(b.size, bar.bounds.size) ||
        b.size.width != f.size.width || b.size.height < f.origin.y ||
        b.size.height > root.bounds.size.height) return NO;
    return [gl _mwDrawWithBar:bar view:view scale:scale];
}
