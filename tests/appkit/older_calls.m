// Calls from before macOS 10.10 that older apps still make: images composited at a point, a table cell edited in place, sheets with a delegate,
// drags with -dragImage:... inside a window, and scroll views of old nibs. Prints "OLDER CALLS OK".
#import <AppKit/AppKit.h>
#include <stdio.h>
#pragma clang diagnostic ignored "-Wnonnull"
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static BOOL red(NSBitmapImageRep *b, NSInteger x, NSInteger y) { NSColor *c = [b colorAtX:x y:y]; return c.alphaComponent > 0.5 && c.redComponent > 0.5; }
@interface Flipped : NSView @property(retain) NSImage *image; @end
@implementation Flipped
- (BOOL)isFlipped { return YES; }
- (void)drawRect:(NSRect)r { [_image compositeToPoint:NSMakePoint(4, 12) operation:NSCompositingOperationSourceOver]; }
@end
static void images(void) {
    NSImage *i = [[NSImage alloc] initWithSize:NSMakeSize(8, 8)];   /* red below, blue above */
    [i lockFocus];
    [[NSColor colorWithDeviceRed:1 green:0 blue:0 alpha:1] set]; NSRectFill(NSMakeRect(0, 0, 8, 4));
    [[NSColor colorWithDeviceRed:0 green:0 blue:1 alpha:1] set]; NSRectFill(NSMakeRect(0, 4, 8, 4));
    [i unlockFocus];
    NSView *v = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 20, 20)];
    NSBitmapImageRep *b = [v bitmapImageRepForCachingDisplayInRect:v.bounds];
    [NSGraphicsContext saveGraphicsState];
    [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithBitmapImageRep:b]];
    [i compositeToPoint:NSMakePoint(2, 2) fromRect:NSMakeRect(0, 0, 3, 8) operation:NSCompositingOperationSourceOver];
    [NSGraphicsContext restoreGraphicsState];
    NSInteger s = b.pixelsWide / 20;
    CHECK(red(b, 3 * s, 16 * s) && !red(b, 3 * s, 12 * s), "the image at the point");
    CHECK([b colorAtX:7 * s y:16 * s].alphaComponent < 0.1, "only the source rectangle");
    Flipped *f = [[Flipped alloc] initWithFrame:NSMakeRect(0, 0, 20, 20)];
    f.image = i;
    b = [f bitmapImageRepForCachingDisplayInRect:f.bounds];
    [f cacheDisplayInRect:f.bounds toBitmapImageRep:b];
    CHECK(red(b, 6 * s, 10 * s) && !red(b, 6 * s, 6 * s), "upright and above the point in a flipped view");
    CHECK([b colorAtX:6 * s y:14 * s].alphaComponent < 0.1, "nothing under the point in a flipped view");
}

/* a scroll view of a nib, with a document in its clip view */
@interface ScrollCoder : NSCoder { @public NSClipView *clip; } @end
@implementation ScrollCoder
- (BOOL)containsValueForKey:(NSString *)k { return NO; }
- (NSInteger)decodeIntegerForKey:(NSString *)k { return 0; }
- (int64_t)decodeInt64ForKey:(NSString *)k { return 0; }
- (double)decodeDoubleForKey:(NSString *)k { return 0; }
- (BOOL)decodeBoolForKey:(NSString *)k { return NO; }
- (id)decodeObjectForKey:(NSString *)k { return [k isEqual:@"NSContentView"] ? clip : [k isEqual:@"NSSubviews"] ? @[clip] : nil; }
@end
static BOOL nib_scroll_view(void) {
    NSView *doc = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 50, 50)];
    ScrollCoder *c = [ScrollCoder new];
    c->clip = [[NSClipView alloc] initWithFrame:NSMakeRect(0, 0, 40, 40)];
    c->clip.documentView = doc;
    NSScrollView *s = [[NSScrollView alloc] initWithCoder:c];
    return s.documentView == doc && [doc isDescendantOf:s];
}

@interface NSPopUpButton (Chosen) - (void)_mwChose:(NSMenuItem *)i; @end   /* Scion's own: the end of a click on an item */
@interface Setting : NSObject @property NSInteger look, seen; @end
@implementation Setting - (void)changed:(id)s { _seen = _look; } @end
/* the items of a pop-up button stay enabled without an action, and with the internal one that old nibs archive */
static void popups(void) {
    NSPopUpButton *b = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 80, 22) pullsDown:NO];
    [b addItemsWithTitles:@[@"One", @"Two", @"Three"]];
    [b itemAtIndex:1].action = NSSelectorFromString(@"_popUpItemAction:"); [b itemAtIndex:2].enabled = NO;
    [b.menu update];
    CHECK([b itemAtIndex:0].enabled && [b itemAtIndex:1].enabled && ![b itemAtIndex:2].enabled, "a pop-up button's items keep their state");
    NSMenu *m = [[NSMenu alloc] initWithTitle:@"m"]; [m addItemWithTitle:@"x" action:NULL keyEquivalent:@""]; [m update];
    CHECK(![m itemAtIndex:0].enabled, "an item without an action is disabled in other menus");
    NSMenu *n = [[NSMenu alloc] initWithTitle:@"n"]; [n addItemWithTitle:@"x" action:NULL keyEquivalent:@""]; b.menu = n; [n update];
    CHECK([n itemAtIndex:0].enabled, "a menu given to a pop-up button");
    Setting *o = [Setting new]; o.look = 1;
    NSPopUpButton *p = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 80, 22) pullsDown:NO];
    [p addItemsWithTitles:@[@"One", @"Two", @"Three"]]; p.target = o; p.action = @selector(changed:);
    [p bind:@"selectedIndex" toObject:o withKeyPath:@"look" options:nil];
    CHECK(p.indexOfSelectedItem == 1, "the bound value selects the item");
    [p _mwChose:[p itemAtIndex:2]];
    CHECK(o.look == 2 && o.seen == 2 && p.indexOfSelectedItem == 2, "a choice reaches the bound object before the action (%ld, %ld)", (long)o.look, (long)o.seen);
}

@interface Picked : NSObject @property int count; @property(strong) NSColor *color; @end
@implementation Picked - (void)pick:(NSColorWell *)w { _count++; _color = w.color; } @end
static NSSlider *red_slider(NSView *v) { for (NSView *s in v.subviews) if ([s isKindOfClass:[NSSlider class]]) return (NSSlider *)s; return nil; }
/* a click makes a color well follow the color panel; a click on a second one makes the first one stop */
static void colors(NSWindow *w) {
    Picked *t = [Picked new]; NSColorPanel *p = [NSColorPanel sharedColorPanel]; NSColorWell *a = [[NSColorWell alloc] initWithFrame:NSMakeRect(0, 0, 40, 20)], *b = [[NSColorWell alloc] initWithFrame:NSMakeRect(50, 0, 40, 20)];
    a.color = [NSColor colorWithDeviceRed:0.25 green:0.5 blue:1 alpha:1]; b.color = [NSColor blackColor]; a.target = b.target = t; a.action = b.action = @selector(pick:);
    [w.contentView addSubview:a]; [w.contentView addSubview:b];
    NSEvent *e = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDown location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:w.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1];
    [a mouseDown:e]; NSSlider *red = red_slider(p.contentView);
    CHECK(a.isActive && p.isVisible && t.count == 0 && fabs(red.doubleValue - 0.25) < 0.01, "a click opens the color panel with the color of the well");
    red.doubleValue = 0.75; [red sendAction:red.action to:red.target];
    CGFloat r, g, bl, al; [a.color getRed:&r green:&g blue:&bl alpha:&al];
    CHECK(t.count == 1 && fabs(r - 0.75) < 0.01 && fabs(g - 0.5) < 0.01 && fabs(bl - 1) < 0.01, "the well takes the color of the panel and sends its action once");
    [b mouseDown:e]; CHECK(b.isActive && !a.isActive, "one active well"); red.doubleValue = 1; [red sendAction:red.action to:red.target];
    [a.color getRed:&r green:&g blue:&bl alpha:&al]; CHECK(t.count == 2 && fabs(r - 0.75) < 0.01, "the first well keeps its color");
    [p close]; CHECK(!b.isActive, "closing the panel deactivates the well"); [a removeFromSuperview]; [b removeFromSuperview];
}
@interface Table : NSTableView { @public int ended, movement; } @end
@implementation Table
- (void)textDidEndEditing:(NSNotification *)n { ended++; movement = [n.userInfo[@"NSTextMovement"] intValue]; [super textDidEndEditing:n]; }
@end
@interface Names : NSObject <NSTableViewDataSource> { @public NSMutableArray *names; } @end
@implementation Names
- (NSInteger)numberOfRowsInTableView:(NSTableView *)t { return [names count]; }
- (id)tableView:(NSTableView *)t objectValueForTableColumn:(NSTableColumn *)c row:(NSInteger)r { return names[r]; }
- (void)tableView:(NSTableView *)t setObjectValue:(id)o forTableColumn:(NSTableColumn *)c row:(NSInteger)r { names[r] = o; }
@end
static void key(NSWindow *w, NSString *s) {
    [w sendEvent:[NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:w.windowNumber context:nil
                                characters:s charactersIgnoringModifiers:s isARepeat:NO keyCode:0]];
}
static void editing(NSWindow *w) {
    Names *d = [Names new]; d->names = [@[@"one", @"two"] mutableCopy];
    Table *t = [[Table alloc] initWithFrame:NSMakeRect(0, 0, 200, 100)];
    [t addTableColumn:[[NSTableColumn alloc] initWithIdentifier:@"name"]];
    t.dataSource = d;
    [w.contentView addSubview:t];
    [t reloadData];
    [t editColumn:0 row:1 withEvent:nil select:YES];
    CHECK(t.editedRow == 1 && t.editedColumn == 0, "the cell is being edited");
    CGFloat h = [w fieldEditor:NO forObject:t].frame.size.height;
    key(w, @"A"); key(w, @"b");
    CHECK(h < 30 && [w fieldEditor:NO forObject:t].frame.size.height == h, "the editor stays in its cell (%g)", h);
    CHECK([d->names[1] isEqual:@"two"], "nothing stored while typing");
    key(w, @"\r");
    CHECK([d->names[1] isEqual:@"Ab"], "typing replaces the text (%s)", [d->names[1] UTF8String]);
    CHECK(t->ended == 1 && t->movement == 16, "ended once, with Return (%d, %d)", t->ended, t->movement);
    CHECK(t.editedRow == -1 && w.firstResponder == t, "the table has the keys again");
    [t editColumn:0 row:0 withEvent:nil select:NO];
    key(w, @"!");
    [w makeFirstResponder:nil];
    CHECK([d->names[0] isEqual:@"one!"] && t->ended == 2, "leaving the cell stores it");
    [t removeFromSuperview];
}

/* a table that goes away while a cell is edited: the window's field editor must not call it */
static void abandoned(NSWindow *w) {
    Names *d = [Names new]; d->names = [@[@"one"] mutableCopy];
    @autoreleasepool {
        Table *t = [[Table alloc] initWithFrame:NSMakeRect(0, 0, 200, 100)];
        [t addTableColumn:[[NSTableColumn alloc] initWithIdentifier:@"name"]];
        t.dataSource = d;
        [w.contentView addSubview:t];
        [t reloadData];
        [t editColumn:0 row:0 withEvent:nil select:YES];
        [t removeFromSuperview];
    }
    key(w, @"x"); key(w, @"\r");
    [w makeFirstResponder:nil];
    CHECK([d->names[0] isEqual:@"one"], "a removed table stores nothing");
}

@interface Ender : NSObject { @public NSWindow *sheet; NSInteger code; void *info; } @end
@implementation Ender - (void)sheetDidEnd:(NSWindow *)s returnCode:(NSInteger)c contextInfo:(void *)i { sheet = s; code = c; info = i; } @end
static void sheets(NSWindow *w) {
    NSWindow *s = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 80, 60) styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
    s.releasedWhenClosed = NO;
    Ender *e = [Ender new];
    [NSApp beginSheet:s modalForWindow:w modalDelegate:e didEndSelector:@selector(sheetDidEnd:returnCode:contextInfo:) contextInfo:&fails];
    CHECK(s.isVisible, "the sheet shows");
    [NSApp endSheet:s returnCode:7];
    CHECK(e->sheet == s && e->code == 7 && e->info == &fails, "the delegate hears how it ended");
    [NSApp beginSheet:s modalForWindow:w modalDelegate:nil didEndSelector:nil contextInfo:nil];
    [NSApp endSheet:s];
    CHECK(!s.isVisible, "a sheet without a delegate closes");
}

@interface Target : NSView { @public int entered, updated, exited, dropped; NSPoint image; } @end
@implementation Target
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)i { entered++; return NSDragOperationMove; }
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)i { updated++; image = i.draggedImageLocation; return NSDragOperationMove; }
- (void)draggingExited:(id<NSDraggingInfo>)i { exited++; }
- (BOOL)performDragOperation:(id<NSDraggingInfo>)i { dropped += [[i.draggingPasteboard stringForType:@"test"] isEqual:@"key"]; return YES; }
@end
@interface Source : NSView { @public NSInteger op; } @end
@implementation Source
- (NSUInteger)draggingSourceOperationMaskForLocal:(BOOL)l { return NSDragOperationMove; }
- (void)draggedImage:(NSImage *)i endedAt:(NSPoint)p operation:(NSDragOperation)o { op = (NSInteger)o; }
@end
static NSEvent *mouse(NSWindow *w, NSEventType t, CGFloat x, CGFloat y) {
    return [NSEvent mouseEventWithType:t location:NSMakePoint(x, y) modifierFlags:0 timestamp:0 windowNumber:w.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1];
}
static void drags(NSWindow *w) {
    Source *s = [[Source alloc] initWithFrame:NSMakeRect(0, 0, 50, 50)];
    Target *t = [[Target alloc] initWithFrame:NSMakeRect(100, 0, 50, 50)];
    [w.contentView addSubview:s]; [w.contentView addSubview:t];
    [t registerForDraggedTypes:@[@"test"]];
    NSPasteboard *pb = [NSPasteboard pasteboardWithName:NSPasteboardNameDrag];
    [pb declareTypes:@[@"test"] owner:nil]; [pb setString:@"key" forType:@"test"];
    NSImage *i = [[NSImage alloc] initWithSize:NSMakeSize(8, 8)];
    for (int in = 0; in < 2; in++) {   /* dropped outside, then inside */
        s->op = -1;
        [NSApp postEvent:mouse(w, NSEventTypeLeftMouseDragged, 120, 20) atStart:NO];
        [NSApp postEvent:mouse(w, NSEventTypeLeftMouseUp, in ? 121 : 180, 20) atStart:NO];
        [s dragImage:i at:NSMakePoint(5, 5) offset:NSZeroSize event:mouse(w, NSEventTypeLeftMouseDown, 10, 10) pasteboard:pb source:s slideBack:NO];
        CHECK(t->entered == in + 1 && t->exited == 1 && t->dropped == in, "drag %d: %d in, %d out, %d dropped", in, t->entered, t->exited, t->dropped);
        CHECK(s->op == (in ? NSDragOperationMove : NSDragOperationNone), "drag %d ended with %ld", in, (long)s->op);
    }
    CHECK(NSEqualPoints(t->image, NSMakePoint(116, 15)), "the image moves with the pointer (%g, %g)", t->image.x, t->image.y);
    NSPoint p = [w convertScreenToBase:[w convertBaseToScreen:NSMakePoint(3, 4)]];
    CHECK(NSEqualPoints(p, NSMakePoint(3, 4)), "window to screen and back");
}
int main(void) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 200, 100) styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
        [w makeKeyAndOrderFront:nil];
        CHECK(nib_scroll_view(), "a nib's scroll view shows its document");
        images(); popups(); colors(w); editing(w); abandoned(w); sheets(w); drags(w);
        printf(fails ? "OLDER CALLS FAIL (%d)\n" : "OLDER CALLS OK\n", fails);
    }
    return fails != 0;
}
