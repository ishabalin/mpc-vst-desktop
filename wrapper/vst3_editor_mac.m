/* vst3_editor_mac.m — the editor's Cocoa window layer: a child NSView in the host's NSView that shows the editor's back
 * buffer. Compiled on its own by tools/build_vst3.sh (clang -fobjc-arc, -DMPC_VIEW_CLASS=...), linked with Cocoa; it talks to
 * vst3_editor.c through vst3_editor_mac.h only. Hosts call attached()/removed()/onSize() on the main thread, and drawing
 * happens there too, as do mouse events and the editor's ticks: a 33 ms NSTimer on the main run loop, in the common modes so
 * it keeps going while the host tracks a menu or a drag. A tick redraws the page into the back buffer when its values changed
 * and marks the view for display.
 *
 * Retina: the host's sizes are in points; the back buffer is drawn at points × the window's backing scale, which the view
 * reports to the editor when it moves to a window and whenever the backing changes (a window dragged to a screen with
 * another scale), and drawRect: shows it pixel for pixel. Mouse points go to the editor as they are.
 *
 * Resizing: the host sizes its own view and calls onSize(); the editor sets this view's frame (mac_resize) and redraws the
 * back buffer at the new size × backing scale at once, so the next display already shows the page at the new size.
 *
 * The class name is global in the process: two plugins built from this wrapper, each with an MpcSkinView, would share one
 * class, picked by the runtime. build_vst3.sh names it per port and version (MpcSkinView_<uid hex>_<version>). */
#import <Cocoa/Cocoa.h>
#include "vst3_editor_mac.h"

#ifndef MPC_VIEW_CLASS
#error "MPC_VIEW_CLASS must be set (build_vst3.sh: -DMPC_VIEW_CLASS=MpcSkinView_<uid>_<version>)"
#endif

@interface MPC_VIEW_CLASS : NSView {
@public
    struct mpc_view *ed;   /* not owned: the editor's view outlives this one (mac_detach() comes from its removed()) */
    NSTimer *timer;        /* the ticks, from mac_attach() to mac_detach() */
    double wheel_sum;      /* wheel notches not yet stepped (scrollWheel:) */
}
@end

@implementation MPC_VIEW_CLASS
- (BOOL)isFlipped { return YES; }   /* top-left origin, as the skin's */
- (BOOL)isOpaque { return YES; }

/* The screen's pixels per point, for the back buffer: the window's, or the main screen's while there is no window. */
- (void)backingChanged {
    if (!ed) return;
    double s = self.window ? self.window.backingScaleFactor : NSScreen.mainScreen ? NSScreen.mainScreen.backingScaleFactor : 1;
    mpc_ed_backing(ed, s);
}
- (void)viewDidMoveToWindow { [super viewDidMoveToWindow]; [self backingChanged]; }
- (void)viewDidChangeBackingProperties { [super viewDidChangeBackingProperties]; [self backingChanged]; }

/* The left button, in view points (flipped: from the top left). AppKit sends the drags and the up to this view even when the
 * pointer leaves it. The first click in a window that isn't key goes to the skin too, not only to the window (a DAW's plugin
 * window is often not key when the user reaches for a knob). */
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (void)mouse:(int)what event:(NSEvent *)e {
    if (!ed) return;
    NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    mpc_ed_mouse(ed, what, p.x, p.y);
}
- (void)mouseDown:(NSEvent *)e { [self mouse:MPC_ED_DOWN event:e]; }
- (void)mouseDragged:(NSEvent *)e { [self mouse:MPC_ED_DRAG event:e]; }
- (void)mouseUp:(NSEvent *)e { [self mouse:MPC_ED_UP event:e]; }

/* The wheel steps the control under the pointer once per whole notch. A mouse wheel's deltas are in lines (a notch is one,
 * or more when the system accelerates it); a trackpad's or Magic Mouse's are in points, PT_PER_NOTCH to a notch. The
 * deltas add up until they make a whole notch; a turn the other way starts again from zero, and so does a new trackpad
 * gesture. Momentum after the fingers lift is ignored, so a knob stops when the fingers do. "Up" is the device's: with
 * natural scrolling the system inverts the deltas and says so (isDirectionInvertedFromDevice), and that is undone, so the
 * wheel turned away from the user, or two fingers pushed up, raise the value either way. */
#define PT_PER_NOTCH 10.0
- (void)scrollWheel:(NSEvent *)e {
    if (!ed || e.momentumPhase != NSEventPhaseNone) return;
    if (e.phase == NSEventPhaseBegan || e.phase == NSEventPhaseMayBegin) wheel_sum = 0;
    double d = e.scrollingDeltaY / (e.hasPreciseScrollingDeltas ? PT_PER_NOTCH : 1.0);
    if (e.isDirectionInvertedFromDevice) d = -d;
    if (d * wheel_sum < 0) wheel_sum = 0;
    wheel_sum += d;
    int n = (int)wheel_sum;   /* towards zero: the rest waits for more */
    if (!n) return;
    wheel_sum -= n;
    NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    mpc_ed_wheel(ed, p.x, p.y, n);
}

/* The back buffer, scale pixels per point: cairo's RGB24 is 32-bit native-endian xRGB, which CoreGraphics reads as
 * little-endian, alpha (skipped) first. The image is a copy, made under the editor's lock, and drawn at its size in points
 * (pixel for pixel when its scale is the window's; the next tick redraws it when it isn't); the context is flipped
 * (isFlipped), so the image is drawn upside down within a flip of its own. */
- (void)drawRect:(NSRect)dirty {
    (void)dirty;
    CGContextRef cg = [[NSGraphicsContext currentContext] CGContext];
    NSRect b = [self bounds];
    CGContextSetRGBFillColor(cg, 0, 0, 0, 1);
    CGContextFillRect(cg, NSRectToCGRect(b));
    const uint8_t *data;
    int w, h, stride;
    double scale;
    if (!ed || !mpc_ed_back(ed, &data, &w, &h, &stride, &scale)) return;
    CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef bm = CGBitmapContextCreate((void *)data, (size_t)w, (size_t)h, 8, (size_t)stride, rgb,
                                            (CGBitmapInfo)kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
    CGImageRef im = bm ? CGBitmapContextCreateImage(bm) : NULL;
    mpc_ed_back_done(ed);
    if (im) {
        CGFloat pw = w / scale, ph = h / scale;
        CGContextSaveGState(cg);
        CGContextTranslateCTM(cg, 0, ph);
        CGContextScaleCTM(cg, 1, -1);
        CGContextDrawImage(cg, CGRectMake(0, 0, pw, ph), im);
        CGContextRestoreGState(cg);
        CGImageRelease(im);
    }
    if (bm) CGContextRelease(bm);
    CGColorSpaceRelease(rgb);
}
@end

int mac_platform(const char *type) { return !strcmp(type, "NSView"); }

struct win *mac_attach(struct mpc_view *v, void *parent, int width, int height) {
    NSView *p = (__bridge NSView *)parent;
    if (!p || ![p isKindOfClass:[NSView class]]) return NULL;
    MPC_VIEW_CLASS *view = [[MPC_VIEW_CLASS alloc] initWithFrame:NSMakeRect(0, 0, width, height)];
    view->ed = v;
    [p addSubview:view];
    /* The run loop and the view hold the timer, and the timer its block; the block holds the view weakly, so there is no
     * cycle (view, timer, block, view). mac_detach() invalidates it; a fire that finds no editor stops it too. */
    __weak MPC_VIEW_CLASS *weak = view;
    view->timer = [NSTimer timerWithTimeInterval:0.033 repeats:YES block:^(NSTimer *t) {
        MPC_VIEW_CLASS *s = weak;
        if (s && s->ed) mpc_ed_tick(s->ed);
        else [t invalidate];
    }];
    [[NSRunLoop mainRunLoop] addTimer:view->timer forMode:NSRunLoopCommonModes];
    return (__bridge_retained struct win *)view;   /* the editor holds it until mac_detach() */
}

void mac_detach(struct win *x) {
    MPC_VIEW_CLASS *view = (__bridge_transfer MPC_VIEW_CLASS *)x;   /* released at the end of this scope */
    [view->timer invalidate];   /* no tick after this: the editor frees the back buffer next */
    view->timer = nil;
    view->ed = NULL;
    [view removeFromSuperview];
}

void mac_resize(struct win *x, int width, int height) {
    NSView *view = (__bridge NSView *)x;
    [view setFrameSize:NSMakeSize(width, height)];
}

void mac_invalidate(struct win *x) { [(__bridge NSView *)x setNeedsDisplay:YES]; }
