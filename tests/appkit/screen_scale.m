/* A scale per screen on the Linux host: a window takes its screen's scale (SCION_SCALE, by name or for all), and when
 * that changes (a test hook does what moving it to a screen of another scale does) it keeps its size in points, its
 * backing scale and the menu bar follow, and the app hears NSWindowDidChangeBackingPropertiesNotification.
 * "screen_scale [S]": S is the scale the screen starts with (1). Prints "SCALE OK"; hosts without the hook (Windows)
 * say so and pass. ARC. */
#import <Cocoa/Cocoa.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int64_t _scion_ui(int op, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e);
enum { UI_TEST = 25 };
typedef struct { int32_t x, y, w, h; } R;
static int fails;
#define CHECK(c, ...) do { if (c) printf("  ok: " __VA_ARGS__); else { printf("  FAIL: " __VA_ARGS__); fails++; } printf("\n"); fflush(stdout); } while (0)
static int bar_height(void) { R r = {0}; return _scion_ui(UI_TEST, 8, 1 /* the bar's first title */, (uint64_t)(uintptr_t)&r, 0, 0) == 1 ? r.h : -1; }

static double g_start, g_to;
static NSWindow *g_win;
static NSSize g_size;

static void finish(void) {
    _scion_ui(UI_TEST, 11, 0, 0, 0, 0);
    printf(fails ? "SCALE FAIL\n" : "SCALE OK\n");
    exit(fails != 0);
}
static void after_change(int tries) {   /* the X server resizes the window a moment after the scale changes */
    NSSize s = g_win.contentView.frame.size;
    if ((fabs(s.width - g_size.width) > 1 || fabs(s.height - g_size.height) > 1 || bar_height() != (int)(24 * g_to)) && tries < 30) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ after_change(tries + 1); });
        return;
    }
    CHECK(g_win.backingScaleFactor == g_to, "backing scale %.2f -> %.2f", g_start, g_win.backingScaleFactor);
    CHECK(fabs(s.width - g_size.width) <= 1 && fabs(s.height - g_size.height) <= 1, "size in points kept: %.0fx%.0f (was %.0fx%.0f)",
          s.width, s.height, g_size.width, g_size.height);
    CHECK(bar_height() == (int)(24 * g_to), "menu bar %d pixels high", bar_height());
    CHECK(NSScreen.mainScreen.backingScaleFactor == g_to, "screen scale %.2f", NSScreen.mainScreen.backingScaleFactor);
    finish();
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        g_start = argc > 1 ? atof(argv[1]) : 1;
        g_to = g_start == 1 ? 2 : 1;
        NSMenu *bar = [NSMenu new];
        NSMenuItem *appItem = [NSMenuItem new]; NSMenu *app = [[NSMenu alloc] initWithTitle:@"ScaleTest"];   /* 1 */
        [app addItemWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@"q"];                       /* 2 */
        appItem.submenu = app; [bar addItem:appItem];
        NSApp.mainMenu = bar;
        g_win = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 300, 200)
                                            styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable
                                              backing:NSBackingStoreBuffered defer:NO];
        g_win.title = @"screen scale";
        [g_win makeKeyAndOrderFront:nil];
        [[NSNotificationCenter defaultCenter] addObserverForName:NSWindowDidChangeBackingPropertiesNotification object:g_win queue:nil
                                                      usingBlock:^(NSNotification *n) {
            NSNumber *old = n.userInfo[NSBackingPropertyOldScaleFactorKey];
            CHECK(old.doubleValue == g_start, "previous scale %.2f", old.doubleValue);
            after_change(0);
        }];
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
            if (_scion_ui(UI_TEST, 11, 0, 0, 0, 0) != 1) { printf("SCALE OK (the host has no test hook for screens)\n"); exit(0); }
            CHECK(g_win.backingScaleFactor == g_start, "window scale %.2f", g_win.backingScaleFactor);
            CHECK(NSScreen.mainScreen.backingScaleFactor == g_start, "screen scale %.2f", NSScreen.mainScreen.backingScaleFactor);
            CHECK(bar_height() == (int)(24 * g_start), "menu bar %d pixels high", bar_height());
            g_size = g_win.contentView.frame.size;
            _scion_ui(UI_TEST, 11, 0, (uint64_t)(96 * g_to), 0, 0);
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
                printf("  FAIL: no NSWindowDidChangeBackingPropertiesNotification\n"); fails++; finish();
            });
        });
        [NSApp run];
    }
    return 0;
}
