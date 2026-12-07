/* vst3_editor_mac.h — between the editor (vst3_editor.c, part of vst3_wrap.c) and its Cocoa window layer
 * (vst3_editor_mac.m), which is Objective-C and so compiled on its own. The editor's win_* functions call mac_* here; the
 * layer calls back through mpc_ed_*. Everything is hidden (-fvisibility=hidden): the only name the two share with other
 * plugins in the process is the view's Objective-C class, MPC_VIEW_CLASS, which build_vst3.sh makes unique per port. */
#ifndef VST3_EDITOR_MAC_H
#define VST3_EDITOR_MAC_H
#include <stdint.h>

struct mpc_view;   /* the editor's view_t */
struct win;        /* the layer's: a retained NSView */

/* the layer (vst3_editor_mac.m); all on the main thread */
int mac_platform(const char *type);   /* 1 for "NSView" */
/* a child view of parent, ticking the editor (mpc_ed_tick) every 33 ms; NULL if none */
struct win *mac_attach(struct mpc_view *v, void *parent, int width, int height);
void mac_detach(struct win *x);       /* stop the ticks, remove the view from its parent and release it */
void mac_resize(struct win *x, int width, int height);   /* the view's new frame size, in points (onSize) */
void mac_invalidate(struct win *x);   /* the back buffer holds a new page: draw it at the next display */

/* the editor (vst3_editor.c), for the layer */
void mpc_ed_tick(struct mpc_view *v);
/* The window's backing scale (pixels per point: 2 on Retina, 1 otherwise): the next tick redraws the back buffer at the
 * view's size in points × scale. The editor's sizes and mouse points stay in points. */
void mpc_ed_backing(struct mpc_view *v, double scale);
/* The left mouse button: down, dragged, up, at (x, y) in view points from the view's top left (a drag uses only y, but
 * both on an XYPad; up uses neither). The edit goes to the host with performEdit (the main thread is its UI thread) and
 * the view is ticked. */
enum { MPC_ED_DOWN, MPC_ED_DRAG, MPC_ED_UP };
void mpc_ed_mouse(struct mpc_view *v, int what, double x, double y);
/* The wheel: notches whole steps over the control at (x, y), in view points as above; up (> 0) raises it. One edit, as a
 * click's, then a tick. */
void mpc_ed_wheel(struct mpc_view *v, double x, double y, int notches);
/* With v->lock held: the back buffer (CAIRO_FORMAT_RGB24, 32-bit native-endian pixels, top row first) and the backing scale
 * it was made for (its pixels per view point). 0 if there is none yet; then the lock is not held. mpc_ed_back_done()
 * unlocks. */
int mpc_ed_back(struct mpc_view *v, const uint8_t **data, int *width, int *height, int *stride, double *scale);
void mpc_ed_back_done(struct mpc_view *v);

#endif
