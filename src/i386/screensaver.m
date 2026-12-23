/* The ScreenSaver framework for a saver in a window: ScreenSaverView, ScreenSaverDefaults and a host with an Options sheet.
 * Written from the public documentation. The end has the older calls that the clock of the LotsaBlankers savers needs. */
#import <AppKit/AppKit.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

@interface ScreenSaverDefaults : NSUserDefaults @end
@implementation ScreenSaverDefaults
+ (instancetype)defaultsForModuleWithName:(NSString *)name {
    static NSMutableDictionary *all; if (!all) all = [NSMutableDictionary new];
    ScreenSaverDefaults *d = name ? all[name] : nil;
    if (!d && name) { d = [[[self alloc] initWithSuiteName:name] autorelease]; all[name] = d; }
    return d;
}
@end

@interface ScreenSaverView : NSView { NSTimeInterval _saverInterval; NSTimer *_saverTimer; BOOL _saverPreview; }
@property NSTimeInterval animationTimeInterval;
@end
@implementation ScreenSaverView
+ (NSBackingStoreType)backingStoreType { return NSBackingStoreBuffered; }
+ (BOOL)performGammaFade { return YES; }
- (instancetype)initWithFrame:(NSRect)f isPreview:(BOOL)p {
    if ((self = [super initWithFrame:f])) { _saverPreview = p; _saverInterval = 1 / 30.0; }
    return self;
}
- (instancetype)initWithFrame:(NSRect)f { return [self initWithFrame:f isPreview:NO]; }
- (NSTimeInterval)animationTimeInterval { return _saverInterval; }
- (void)setAnimationTimeInterval:(NSTimeInterval)t { _saverInterval = t; }
- (void)startAnimation {
    if (!_saverTimer) _saverTimer = [NSTimer scheduledTimerWithTimeInterval:_saverInterval target:self selector:@selector(animateOneFrame) userInfo:nil repeats:YES];   /* the run loop keeps it */
}
- (void)stopAnimation { [_saverTimer invalidate]; _saverTimer = nil; }
- (BOOL)isAnimating { return _saverTimer != nil; }
- (BOOL)isPreview { return _saverPreview; }
- (void)animateOneFrame {}
- (void)drawRect:(NSRect)r { [[NSColor blackColor] set]; NSRectFill(r); }
- (BOOL)hasConfigureSheet { return NO; }
- (NSWindow *)configureSheet { return nil; }
@end

@interface SaverHost : NSObject <NSApplicationDelegate> { @public NSWindow *window; ScreenSaverView *view; } @end
@implementation SaverHost
- (void)applicationDidFinishLaunching:(NSNotification *)n { [window makeKeyAndOrderFront:nil]; [view startAnimation]; }
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)a { return YES; }
- (void)applicationWillTerminate:(NSNotification *)n { [view stopAnimation]; }
- (BOOL)validateMenuItem:(NSMenuItem *)i { return i.action != @selector(options:) || view.hasConfigureSheet; }
- (void)options:(id)sender {
    NSWindow *sheet = view.configureSheet;
    if (sheet) [NSApp beginSheet:sheet modalForWindow:window modalDelegate:self didEndSelector:@selector(optionsEnded:code:info:) contextInfo:NULL];
}
- (void)optionsEnded:(NSWindow *)sheet code:(NSInteger)c info:(void *)i {   /* savers read their options when they start */
    [sheet orderOut:nil]; if ([NSColorPanel sharedColorPanelExists]) [[NSColorPanel sharedColorPanel] close];
    [view stopAnimation]; [view startAnimation];
}
@end
int saver_main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSString *name = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"NSPrincipalClass"]; Class c = NSClassFromString(name);
    if (![c isSubclassOfClass:[ScreenSaverView class]]) { fprintf(stderr, "oldmac: %s is not a screen saver\n", [name UTF8String] ?: "(no NSPrincipalClass)"); return 70; }
    [NSApplication sharedApplication];
    NSString *title = [[[NSBundle mainBundle] bundlePath].lastPathComponent stringByDeletingPathExtension];
    SaverHost *h = [SaverHost new]; NSApp.delegate = h;
    NSMenu *bar = [[NSMenu new] autorelease], *menu = [[[NSMenu alloc] initWithTitle:title] autorelease];
    [menu addItemWithTitle:@"Options…" action:@selector(options:) keyEquivalent:@","].target = h;
    [menu addItem:[NSMenuItem separatorItem]];
    [menu addItemWithTitle:[@"Quit " stringByAppendingString:title] action:@selector(terminate:) keyEquivalent:@"q"];
    [bar addItemWithTitle:title action:NULL keyEquivalent:@""].submenu = menu; NSApp.mainMenu = bar;
    NSRect r = NSMakeRect(0, 0, 800, 600);           /* ponytail: one size; savers of this time do not follow a resize */
    h->window = [[NSWindow alloc] initWithContentRect:r styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable backing:NSBackingStoreBuffered defer:NO];
    h->window.title = title; h->window.backgroundColor = [NSColor blackColor]; [h->window center];
    h->view = [[c alloc] initWithFrame:r isPreview:NO];
    if (!h->view) { fprintf(stderr, "oldmac: the screen saver does not start\n"); return 70; }
    [h->window.contentView addSubview:h->view];
    [pool release]; [NSApp run]; return 0;
}

#ifndef OLDMAC_NATIVE                                /* macOS has all of these */
/* ---- the clock. ponytail: it stays invisible: Scion has no glyph outlines and, on Linux, no transparent windows */
@interface NSCalendarDate : NSDate { NSTimeInterval _t; } @end
@implementation NSCalendarDate
+ (instancetype)calendarDate { return [[[self alloc] initWithTimeIntervalSinceReferenceDate:[NSDate timeIntervalSinceReferenceDate]] autorelease]; }
- (instancetype)initWithTimeIntervalSinceReferenceDate:(NSTimeInterval)t { if ((self = [super init])) _t = t; return self; }
- (NSTimeInterval)timeIntervalSinceReferenceDate { return _t; }
- (NSInteger)minuteOfHour { time_t t = [self timeIntervalSince1970]; struct tm m; localtime_r(&t, &m); return m.tm_min; }
@end
@interface NSDate (Older) @end
@implementation NSDate (Older)
- (NSString *)descriptionWithCalendarFormat:(NSString *)f timeZone:(NSTimeZone *)z locale:(id)l { time_t t = [self timeIntervalSince1970]; struct tm m; char b[256]; localtime_r(&t, &m); return strftime(b, sizeof b, [f UTF8String], &m) ? [NSString stringWithUTF8String:b] : @""; }
@end
@interface NSBezierPath (Older) @end
@implementation NSBezierPath (Older)
- (void)appendBezierPathWithGlyphs:(const uint32_t *)g count:(NSInteger)n inFont:(NSFont *)f {}
@end
@interface NSLayoutManager (Older) @end
@implementation NSLayoutManager (Older)
- (NSRange)glyphRangeForCharacterRange:(NSRange)r actualCharacterRange:(NSRange *)a { if (a) *a = r; return r; }
- (NSUInteger)getGlyphs:(uint32_t *)g range:(NSRange)r { memset(g, 0, (r.length + 1) * sizeof *g); return r.length; }
@end
#endif
