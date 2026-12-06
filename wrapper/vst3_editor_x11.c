/* vst3_editor_x11.c — the editor's X11 window: the child window in the host's X11EmbedWindowID, its events, and the
 * IRunLoop handlers (or a thread of our own) that drive tick(). #included from vst3_editor.c on Linux; it shares that
 * file's statics and view_t. */
#include <poll.h>

static void handle_events(view_t *v) {
    if (!v->dpy) return;
    while (XPending(v->dpy)) {
        XEvent e;
        XNextEvent(v->dpy, &e);
        double s = v->scale > 0 ? v->scale : 1;
        switch (e.type) {
        case Expose: if (!e.xexpose.count) v->dirty = 1; break;
        case ConfigureNotify:
            if (e.xconfigure.width != v->width || e.xconfigure.height != v->height) {
                v->width = e.xconfigure.width; v->height = e.xconfigure.height;
                cairo_xlib_surface_set_size(v->xs, v->width, v->height);
                v->dirty = 1;
            }
            break;
        case ButtonPress:
            if (e.xbutton.button == 1) press(v, e.xbutton.x / s, e.xbutton.y / s);
            else if (e.xbutton.button == 4 || e.xbutton.button == 5) wheel(v, e.xbutton.x / s, e.xbutton.y / s, e.xbutton.button == 4);
            break;
        case ButtonRelease: if (e.xbutton.button == 1) unpress(v); break;
        case MotionNotify: motion(v, e.xmotion.y / s); break;
        default: break;
        }
    }
}

static void ev_fd(void *s, int fd) { (void)fd; tick(VIEW(s, ev)); }
static void tm_timer(void *s) { tick(VIEW(s, tm)); }
static const EventHandlerVtbl ev_vtbl = { pe_q, pe_ref, pe_rel, ev_fd };
static const TimerHandlerVtbl tm_vtbl = { pt_q, pt_ref, pt_rel, tm_timer };

static void *own_loop(void *arg) {   /* no host run loop: events and the redraw timer on this thread */
    view_t *v = arg;
    struct pollfd pf = { ConnectionNumber(v->dpy), POLLIN, 0 };
    while (!v->stop) {
        poll(&pf, 1, 33);
        tick(v);
    }
    return NULL;
}

static tresult pv_platform(void *s, const char *type) { (void)s; return type && !strcmp(type, "X11EmbedWindowID") ? kResultOk : kResultFalse; }

static tresult pv_attached(void *s, void *parent, const char *type) {
    view_t *v = VIEW(s, vt);
    if (!type || strcmp(type, "X11EmbedWindowID") || v->dpy) return kResultFalse;
    /* Our connection is only ever used under v->lock, so it needs no Xlib locking of its own. XInitThreads() is for Xlib's
     * shared state; libX11 1.8 and later call it when it loads, which makes this a no-op there. */
    XInitThreads();
    v->dpy = XOpenDisplay(NULL);
    if (!v->dpy) return kResultFalse;
    int scr = DefaultScreen(v->dpy);
    v->win = XCreateSimpleWindow(v->dpy, (Window)(uintptr_t)parent, 0, 0, (unsigned)v->width, (unsigned)v->height, 0, 0,
                                 BlackPixel(v->dpy, scr));
    XSelectInput(v->dpy, v->win, ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | StructureNotifyMask);
    XMapWindow(v->dpy, v->win);
    v->xs = cairo_xlib_surface_create(v->dpy, v->win, DefaultVisual(v->dpy, scr), v->width, v->height);
    XFlush(v->dpy);
    v->dirty = 1;
    FUnknown *fr = v->frame;
    void *loop = NULL;
    if (fr && fr->v->queryInterface(fr, iid_IRunLoop, &loop) == kResultOk && loop) {
        v->loop = loop;
        const RunLoopVtbl *rl = *(const RunLoopVtbl **)loop;
        rl->registerEventHandler(loop, &v->ev, ConnectionNumber(v->dpy));
        rl->registerTimer(loop, &v->tm, 33);
    } else {
        v->stop = 0;
        if (pthread_create(&v->thread, NULL, own_loop, v)) v->stop = 1;
        else v->thread_on = 1;
    }
    return kResultOk;
}

static void view_detach(view_t *v) {
    if (v->loop) {
        const RunLoopVtbl *rl = *(const RunLoopVtbl **)v->loop;
        rl->unregisterTimer(v->loop, &v->tm);
        rl->unregisterEventHandler(v->loop, &v->ev);
        ((FUnknown *)v->loop)->v->release(v->loop);
        v->loop = NULL;
    }
    if (v->thread_on) { v->stop = 1; pthread_join(v->thread, NULL); v->thread_on = 0; }
    cairo_device_t *dev = v->xs ? cairo_device_reference(cairo_surface_get_device(v->xs)) : NULL;
    if (v->back) { cairo_surface_destroy(v->back); v->back = NULL; }
    if (v->xs) { cairo_surface_destroy(v->xs); v->xs = NULL; }
    if (dev) { cairo_device_finish(dev); cairo_device_destroy(dev); }   /* cairo's per-connection state, before the connection goes */
    if (v->dpy) {
        XDestroyWindow(v->dpy, v->win);
        XCloseDisplay(v->dpy);
        v->dpy = NULL;
    }
    close_popups(v, -1);
}

static tresult pv_on_size(void *s, ViewRect *r) {
    view_t *v = VIEW(s, vt);
    pthread_mutex_lock(&v->lock);
    v->width = r->right - r->left;
    v->height = r->bottom - r->top;
    if (v->dpy) {
        XResizeWindow(v->dpy, v->win, (unsigned)v->width, (unsigned)v->height);
        cairo_xlib_surface_set_size(v->xs, v->width, v->height);
        v->dirty = 1;
        XFlush(v->dpy);
    }
    pthread_mutex_unlock(&v->lock);
    return kResultOk;
}
