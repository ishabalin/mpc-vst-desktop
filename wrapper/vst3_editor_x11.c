/* vst3_editor_x11.c — the editor's X11 window layer: a child window in the host's X11EmbedWindowID with an X connection of
 * its own, its events, and the IRunLoop registration (or a thread of our own) that drives tick(). #included from
 * vst3_editor.c on Linux; it implements that file's win_* functions and shares its statics and view_t. */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <cairo-xlib.h>
#include <poll.h>

struct win {
    Display *dpy;
    Window win;
    cairo_surface_t *xs;   /* the window */
    void *loop;            /* IRunLoop, or NULL: our own thread */
    pthread_t thread;
    volatile int stop;
    int thread_on;
};

static void win_events(view_t *v) {
    struct win *x = v->win;
    if (!x) return;
    while (XPending(x->dpy)) {
        XEvent e;
        XNextEvent(x->dpy, &e);
        double s = v->scale > 0 ? v->scale : 1;
        switch (e.type) {
        case Expose: if (!e.xexpose.count) v->dirty = 1; break;
        case ConfigureNotify:
            if (e.xconfigure.width != v->width || e.xconfigure.height != v->height) {
                v->width = e.xconfigure.width; v->height = e.xconfigure.height;
                cairo_xlib_surface_set_size(x->xs, v->width, v->height);
                v->dirty = 1;
            }
            break;
        case ButtonPress:
            if (e.xbutton.button == 1) press(v, e.xbutton.x / s, e.xbutton.y / s);
            else if (e.xbutton.button == 4 || e.xbutton.button == 5) wheel(v, e.xbutton.x / s, e.xbutton.y / s, e.xbutton.button == 4 ? 1 : -1);
            break;
        case ButtonRelease: if (e.xbutton.button == 1) unpress(v); break;
        case MotionNotify: motion(v, e.xmotion.x / s, e.xmotion.y / s); break;
        default: break;
        }
    }
}

static void *own_loop(void *arg) {   /* no host run loop: events and the redraw timer on this thread */
    view_t *v = arg;
    struct pollfd pf = { ConnectionNumber(v->win->dpy), POLLIN, 0 };
    while (!v->win->stop) {
        poll(&pf, 1, 33);
        tick(v);
    }
    return NULL;
}

static int win_platform(const char *type) { return !strcmp(type, "X11EmbedWindowID"); }

static int win_attach(view_t *v, void *parent, const char *type) {
    (void)type;
    struct win *x = calloc(1, sizeof *x);
    if (!x) return 0;
    /* Our connection is only ever used under v->lock, so it needs no Xlib locking of its own. XInitThreads() is for Xlib's
     * shared state; libX11 1.8 and later call it when it loads, which makes this a no-op there. */
    XInitThreads();
    x->dpy = XOpenDisplay(NULL);
    if (!x->dpy) { free(x); return 0; }
    int scr = DefaultScreen(x->dpy);
    x->win = XCreateSimpleWindow(x->dpy, (Window)(uintptr_t)parent, 0, 0, (unsigned)v->width, (unsigned)v->height, 0, 0,
                                 BlackPixel(x->dpy, scr));
    XSelectInput(x->dpy, x->win, ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | StructureNotifyMask);
    XMapWindow(x->dpy, x->win);
    x->xs = cairo_xlib_surface_create(x->dpy, x->win, DefaultVisual(x->dpy, scr), v->width, v->height);
    XFlush(x->dpy);
    v->win = x;
    FUnknown *fr = v->frame;
    void *loop = NULL;
    if (fr && fr->v->queryInterface(fr, iid_IRunLoop, &loop) == kResultOk && loop) {
        x->loop = loop;
        v->host_thread = 1;
        const RunLoopVtbl *rl = *(const RunLoopVtbl **)loop;
        rl->registerEventHandler(loop, &v->ev, ConnectionNumber(x->dpy));
        rl->registerTimer(loop, &v->tm, 33);
    } else {
        x->stop = 0;
        if (pthread_create(&x->thread, NULL, own_loop, v)) x->stop = 1;
        else x->thread_on = 1;
    }
    return 1;
}

/* The page goes to the window through v->back only: drawing the skin's images straight onto the X surface would leave an
 * uploaded copy cached on each of them, holding the X connection open past removed(). Only the back buffer gets one, so
 * win_detach() frees it before the connection. */
static void win_detach(view_t *v) {
    struct win *x = v->win;
    if (!x) return;
    if (x->loop) {
        const RunLoopVtbl *rl = *(const RunLoopVtbl **)x->loop;
        rl->unregisterTimer(x->loop, &v->tm);
        rl->unregisterEventHandler(x->loop, &v->ev);
        ((FUnknown *)x->loop)->v->release(x->loop);
        x->loop = NULL;
        v->host_thread = 0;
    }
    if (x->thread_on) { x->stop = 1; pthread_join(x->thread, NULL); x->thread_on = 0; }
    cairo_device_t *dev = cairo_device_reference(cairo_surface_get_device(x->xs));
    if (v->back) { cairo_surface_destroy(v->back); v->back = NULL; }
    cairo_surface_destroy(x->xs);
    if (dev) { cairo_device_finish(dev); cairo_device_destroy(dev); }   /* cairo's per-connection state, before the connection goes */
    XDestroyWindow(x->dpy, x->win);
    XCloseDisplay(x->dpy);
    v->win = NULL;
    free(x);
}

static void win_resize(view_t *v) {
    struct win *x = v->win;
    XResizeWindow(x->dpy, x->win, (unsigned)v->width, (unsigned)v->height);
    cairo_xlib_surface_set_size(x->xs, v->width, v->height);
    XFlush(x->dpy);
}

static void win_invalidate(view_t *v) {   /* X11 has no deferred paint here: copy the back buffer now */
    struct win *x = v->win;
    cairo_t *cr = cairo_create(x->xs);
    cairo_set_source_surface(cr, v->back, 0, 0);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(x->xs);
    XFlush(x->dpy);
}
