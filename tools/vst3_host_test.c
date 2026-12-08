/* Offline test of a VST3 build (tools/build_vst3.sh), run by tools/test_vst3.sh under ASan/UBSan: loads the bundle's .so
 * the way a DAW does and drives it through wrapper/vst3_abi.h.
 *
 *   vst3_host_test <plugin.so> [--passthrough] [--shots <dir>]
 *
 * <plugin.so> is the bundle's binary: Contents/<arch>-linux/<name>.so, Contents/MacOS/<name> (entered through bundleEntry) or,
 * on Windows, Contents/x86_64-win/<name>.vst3 (InitDll).
 *
 * Checks: the factory and class; one object answers IComponent, IAudioProcessor and IEditController; every parameter's info
 * and text; audio at 44.1, 48 and 96 kHz in uneven block sizes (finite, sane level; an effect's bypass is its input delayed by
 * exactly getLatencySamples(); with --passthrough, an effect that passes audio unchanged must do so at that same delay, which
 * checks the resampling and the reported latency); whether an instrument sounds on a note (reported, not failed: a
 * MIDI tool makes no sound); a list parameter set through process()
 * survives getState/setState into a second instance; the editor, when built in: createView, the platform type (X11EmbedWindowID
 * on Linux, NSView on macOS), size and its aspect-keeping constraint; with HOST_X11 (Linux) it is opened in a hidden X11
 * window, with HOST_COCOA (macOS, built as Objective-C) in an NSWindow out of sight, 20 times; in either, each XYPad on
 * page 1 is pressed, dragged and released, and the host must see the writes in MPC's order (find_xy); with either, the
 * pictures on page 1 the plugin sets itself must be drawn anew when a MIDI note makes it set them (test_pushed; in the
 * Cocoa window also live, in their bounds). --shots <dir>
 * renders every skin page as the editor would draw it now (after the audio and MIDI tests, so readouts show something) to
 * <dir>/page<N>.png, and page 1 while each such note is held to <dir>/push<note>.png (Revoke: push36.png, the Lever
 * Pulled; push50.png, the ECHO lamp lit). Exit status 0 = all passed. */
#include "vst3_abi.h"
#ifdef _WIN32
#include <windows.h>
#define dlsym(h, n) ((void *)GetProcAddress((HMODULE)(h), (n)))
#else
#include <dlfcn.h>
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void ascii(char *dst, const char16 *src, int max) {
    int i = 0;
    for (; src[i] && i < max - 1; i++) dst[i] = src[i] < 128 ? (char)src[i] : '?';
    dst[i] = 0;
}

/* ---- host objects: a memory stream, parameter changes, an event list (static, never freed: refcounts are no-ops) ---- */
static tresult no_query(void *s, const TUID iid, void **obj) { (void)s; (void)iid; *obj = NULL; return kNoInterface; }
static uint32_t one(void *s) { (void)s; return 1; }

typedef struct { const IBStreamVtbl *v; char *buf; int64_t len, cap, pos; } mem_stream;
static tresult ms_read(void *s, void *b, int32_t n, int32_t *done) {
    mem_stream *m = s;
    int64_t k = m->len - m->pos < n ? m->len - m->pos : n;
    if (k < 0) k = 0;
    memcpy(b, m->buf + m->pos, (size_t)k);
    m->pos += k;
    if (done) *done = (int32_t)k;
    return kResultOk;
}
static tresult ms_write(void *s, void *b, int32_t n, int32_t *done) {
    mem_stream *m = s;
    if (m->pos + n > m->cap) { m->cap = (m->pos + n) * 2; m->buf = realloc(m->buf, (size_t)m->cap); }
    memcpy(m->buf + m->pos, b, (size_t)n);
    m->pos += n;
    if (m->pos > m->len) m->len = m->pos;
    if (done) *done = n;
    return kResultOk;
}
static tresult ms_seek(void *s, int64_t pos, int32_t mode, int64_t *res) {
    mem_stream *m = s;
    m->pos = mode == 0 ? pos : mode == 1 ? m->pos + pos : m->len + pos;
    if (res) *res = m->pos;
    return kResultOk;
}
static tresult ms_tell(void *s, int64_t *pos) { *pos = ((mem_stream *)s)->pos; return kResultOk; }
static const IBStreamVtbl ms_vtbl = { no_query, one, one, ms_read, ms_write, ms_seek, ms_tell };

typedef struct { const IParamValueQueueVtbl *v; uint32_t id; int n; int32_t off[16]; double val[16]; } queue_t;
static uint32_t q_id(void *s) { return ((queue_t *)s)->id; }
static int32_t q_count(void *s) { return ((queue_t *)s)->n; }
static tresult q_get(void *s, int32_t i, int32_t *off, double *v) {
    queue_t *q = s;
    if (i < 0 || i >= q->n) return kInvalidArgument;
    *off = q->off[i]; *v = q->val[i];
    return kResultOk;
}
static tresult q_add(void *s, int32_t off, double v, int32_t *i) {
    queue_t *q = s;
    if (q->n == 16) return kResultFalse;
    q->off[q->n] = off; q->val[q->n] = v; *i = q->n++;
    return kResultOk;
}
static const IParamValueQueueVtbl q_vtbl = { no_query, one, one, q_id, q_count, q_get, q_add };

typedef struct { const IParameterChangesVtbl *v; int n; queue_t q[64]; } changes_t;
static int32_t pc_count(void *s) { return ((changes_t *)s)->n; }
static IParamValueQueue *pc_get(void *s, int32_t i) {
    changes_t *c = s;
    return i >= 0 && i < c->n ? (IParamValueQueue *)&c->q[i] : NULL;
}
static IParamValueQueue *pc_add(void *s, const uint32_t *id, int32_t *i) {
    changes_t *c = s;
    for (int k = 0; k < c->n; k++) if (c->q[k].id == *id) { *i = k; return (IParamValueQueue *)&c->q[k]; }
    if (c->n == 64) return NULL;
    queue_t *q = &c->q[c->n];
    memset(q, 0, sizeof *q);
    q->v = &q_vtbl; q->id = *id;
    *i = c->n++;
    return (IParamValueQueue *)q;
}
static const IParameterChangesVtbl pc_vtbl = { no_query, one, one, pc_count, pc_get, pc_add };
static void changes_init(changes_t *c) { c->v = &pc_vtbl; c->n = 0; }
static void changes_set(changes_t *c, uint32_t id, double v) {
    int32_t i, j;
    IParamValueQueue *q = pc_add(c, &id, &i);
    q->v->addPoint(q, 0, v, &j);
}

typedef struct { const IEventListVtbl *v; int n; Event e[32]; } events_t;
static int32_t ev_count(void *s) { return ((events_t *)s)->n; }
static tresult ev_get(void *s, int32_t i, Event *e) {
    events_t *l = s;
    if (i < 0 || i >= l->n) return kInvalidArgument;
    *e = l->e[i];
    return kResultOk;
}
static tresult ev_add(void *s, Event *e) { events_t *l = s; if (l->n == 32) return kResultFalse; l->e[l->n++] = *e; return kResultOk; }
static const IEventListVtbl ev_vtbl = { no_query, one, one, ev_count, ev_get, ev_add };

/* ---- the plugin ------------------------------------------------------------------------- */
#define VT(T, p) (*(const T *const *)(p))

typedef struct {
    void *comp, *proc, *ctrl;
    const ComponentVtbl *c;
    const ProcessorVtbl *p;
    const ControllerVtbl *e;
} plug_t;

static void *g_factory;
static TUID g_cid;
static int g_effect;

static int plug_new(plug_t *pl) {
    const FactoryVtbl *f = VT(FactoryVtbl, g_factory);
    memset(pl, 0, sizeof *pl);
    if (f->createInstance(g_factory, (const char *)g_cid, (const char *)iid_IComponent, &pl->comp) != kResultOk || !pl->comp) return 0;
    pl->c = VT(ComponentVtbl, pl->comp);
    if (pl->c->initialize(pl->comp, NULL) != kResultOk) return 0;
    if (pl->c->queryInterface(pl->comp, iid_IAudioProcessor, &pl->proc) != kResultOk) return 0;
    if (pl->c->queryInterface(pl->comp, iid_IEditController, &pl->ctrl) != kResultOk) return 0;
    pl->p = VT(ProcessorVtbl, pl->proc);
    pl->e = VT(ControllerVtbl, pl->ctrl);
    return pl->e->initialize(pl->ctrl, NULL) == kResultOk;
}

static void plug_free(plug_t *pl) {
    if (pl->ctrl) { pl->e->terminate(pl->ctrl); pl->e->release(pl->ctrl); }
    if (pl->proc) pl->p->release(pl->proc);
    if (pl->comp) { pl->c->terminate(pl->comp); pl->c->release(pl->comp); }
}

static int setup(plug_t *pl, double rate) {
    ProcessSetup ps = { 0, 0, 1024, rate };
    uint64_t st = 3;
    if (g_effect) pl->p->setBusArrangements(pl->proc, &st, 1, &st, 1);
    else pl->p->setBusArrangements(pl->proc, NULL, 0, &st, 1);
    if (pl->p->setupProcessing(pl->proc, &ps) != kResultOk) return 0;
    if (pl->c->setActive(pl->comp, 1) != kResultOk) return 0;
    return pl->p->setProcessing(pl->proc, 1) == kResultOk;
}
static void teardown(plug_t *pl) { pl->p->setProcessing(pl->proc, 0); pl->c->setActive(pl->comp, 0); }

/* one process() call; in may be NULL (an instrument) */
static void run(plug_t *pl, float *inl, float *inr, float *outl, float *outr, int n, changes_t *pc, events_t *ev, changes_t *out_pc) {
    float *ib[2] = { inl, inr }, *ob[2] = { outl, outr };
    AudioBusBuffers in = { 2, 0, ib }, out = { 2, 0, ob };
    ProcessContext ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.state = kTempoValid; ctx.tempo = 120;
    ProcessData d = { 0, 0, n, g_effect ? 1 : 0, 1, g_effect ? &in : NULL, &out, (IParameterChanges *)pc, (IParameterChanges *)out_pc,
                      (IEventList *)ev, NULL, &ctx };
    tresult r = pl->p->process(pl->proc, &d);
    CHECK(r == kResultOk, "process() returned %d", r);
}

static uint32_t find_param(plug_t *pl, int want_flags, int min_steps) {
    int n = pl->e->getParameterCount(pl->ctrl);
    for (int i = 0; i < n; i++) {
        ParameterInfo pi;
        if (pl->e->getParameterInfo(pl->ctrl, i, &pi) != kResultOk) continue;
        if ((pi.flags & want_flags) == want_flags && !(pi.flags & (kIsReadOnly | kIsHidden | kIsBypass | kIsProgramChange)) && pi.stepCount >= min_steps)
            return pi.id;
    }
    return 0xFFFFFFFFu;
}

static void test_params(plug_t *pl) {
    int n = pl->e->getParameterCount(pl->ctrl), visible = 0, bypass = 0;
    CHECK(n > 0, "no parameters");
    for (int i = 0; i < n; i++) {
        ParameterInfo pi;
        char16 txt[128];
        char name[128], val[128];
        CHECK(pl->e->getParameterInfo(pl->ctrl, i, &pi) == kResultOk, "getParameterInfo(%d)", i);
        ascii(name, pi.title, sizeof name);
        CHECK(name[0], "parameter %d has no name", i);
        if (pi.flags & kIsBypass) bypass++;
        if (pi.flags & kIsHidden) continue;
        visible++;
        double v = pl->e->getParamNormalized(pl->ctrl, pi.id);
        CHECK(v >= 0 && v <= 1, "%s: value %g out of 0..1", name, v);
        CHECK(pl->e->getParamStringByValue(pl->ctrl, pi.id, v, txt) == kResultOk, "%s: no text", name);
        ascii(val, txt, sizeof val);
        if (!(pi.flags & kIsReadOnly) && pi.stepCount > 0) {
            double back = -1;
            CHECK(pl->e->getParamValueByString(pl->ctrl, pi.id, txt, &back) == kResultOk && fabs(back - v) < 0.5 / pi.stepCount + 1e-9,
                  "%s: text \"%s\" reads back as %g, not %g", name, val, back, v);
        }
    }
    CHECK(bypass == 1, "%d bypass parameters (want 1)", bypass);
    printf("parameters: %d (%d visible)\n", n, visible);
}

static double rms(const float *x, int n) { double s = 0; for (int i = 0; i < n; i++) s += (double)x[i] * x[i]; return n ? sqrt(s / n) : 0; }

static void test_audio(plug_t *pl, double rate, int passthrough) {
    if (!setup(pl, rate)) { CHECK(0, "%.0f Hz: setup failed", rate); return; }
    int lat = (int)pl->p->getLatencySamples(pl->proc), N = (int)rate * 2;
    float *inl = calloc(N, 4), *inr = calloc(N, 4), *outl = calloc(N, 4), *outr = calloc(N, 4);
    for (int i = 0; i < N; i++) { inl[i] = 0.25f * sinf(2 * (float)M_PI * 440 * i / (float)rate); inr[i] = 0.25f * sinf(2 * (float)M_PI * 660 * i / (float)rate); }
    /* uneven sizes, and one past the wrapper's 4096-frame chunk and FIFO size (a DAW rendering offline in big blocks) */
    static const int sizes[] = { 37, 128, 512, 1, 1000, 255, 64, 1024, 16384 };
    events_t ev = { &ev_vtbl, 0, {{0}} };
    changes_t pc, out_pc;
    uint32_t bypass_id = 0x7FFF0001u;
    int bypass_from = N / 2;   /* effect: second half bypassed */
    for (int pos = 0, k = 0; pos < N; k++) {
        int n = sizes[k % (int)(sizeof sizes / sizeof *sizes)];
        if (n > N - pos) n = N - pos;
        changes_init(&pc); changes_init(&out_pc);
        ev.n = 0;
        if (!g_effect && pos == 0) {   /* an instrument: a note for the first second */
            Event e; memset(&e, 0, sizeof e);
            e.type = kNoteOnEvent; e.noteOn.pitch = 60; e.noteOn.velocity = 0.8f; e.noteOn.noteId = -1; e.sampleOffset = 0;
            ev.e[ev.n++] = e;
        }
        if (!g_effect && pos < (int)rate && pos + n >= (int)rate) {
            Event e; memset(&e, 0, sizeof e);
            e.type = kNoteOffEvent; e.noteOff.pitch = 60; e.noteOff.noteId = -1; e.sampleOffset = (int)rate - pos;
            ev.e[ev.n++] = e;
        }
        if (g_effect && pos == 0) changes_set(&pc, bypass_id, 0);
        if (g_effect && pos <= bypass_from && pos + n > bypass_from) { bypass_from = pos; changes_set(&pc, bypass_id, 1); }
        run(pl, g_effect ? inl + pos : NULL, g_effect ? inr + pos : NULL, outl + pos, outr + pos, n, &pc, &ev, &out_pc);
        pos += n;
    }
    int finite = 1;
    float peak = 0;
    for (int i = 0; i < N; i++) { if (!isfinite(outl[i]) || !isfinite(outr[i])) finite = 0; peak = fmaxf(peak, fmaxf(fabsf(outl[i]), fabsf(outr[i]))); }
    CHECK(finite, "%.0f Hz: non-finite output", rate);
    CHECK(peak < 4, "%.0f Hz: output peak %.2f", rate, peak);
    if (g_effect) {
        /* bypass: the input delayed by the latency, sample for sample */
        int bad = 0;
        for (int i = bypass_from; i < N; i++) if (outl[i] != inl[i - lat] || outr[i] != inr[i - lat]) bad++;
        CHECK(!bad, "%.0f Hz: bypassed output is not the input delayed by %d (%d frames differ)", rate, lat, bad);
        if (passthrough) {
            float err[2][4096];
            int from = lat + (int)rate / 4, cnt = bypass_from - from;
            if (cnt > 4096) cnt = 4096;
            for (int i = 0; i < cnt; i++) { err[0][i] = outl[from + i] - inl[from + i - lat]; err[1][i] = outr[from + i] - inr[from + i - lat]; }
            double e = (rms(err[0], cnt) + rms(err[1], cnt)) / 2 / 0.1768;
            CHECK(e < 2e-3, "%.0f Hz: passthrough is not the input delayed by %d (relative error %.1e)", rate, lat, e);
            printf("%6.0f Hz: latency %d, passthrough error %.1e (%.0f dB), peak %.3f\n", rate, lat, e, 20 * log10(e + 1e-12), peak);
        } else {
            printf("%6.0f Hz: latency %d, peak %.3f\n", rate, lat, peak);
        }
    } else {
        double r = rms(outl, (int)rate);
        if (r <= 1e-5) printf("note: %.0f Hz: silent after a note (a MIDI tool or a probe makes no sound; a synth should)\n", rate);
        printf("%6.0f Hz: rms over the note %.4f, peak %.3f\n", rate, r, peak);
    }
    teardown(pl);
    free(inl); free(inr); free(outl); free(outr);
}

/* a program-change parameter (vst.json "presets"): picking the last program reads back as picked and moves some parameter */
static void test_programs(plug_t *pl) {
    int n = pl->e->getParameterCount(pl->ctrl);
    ParameterInfo prog;
    int found = 0;
    for (int i = 0; i < n && !found; i++)
        if (pl->e->getParameterInfo(pl->ctrl, i, &prog) == kResultOk && (prog.flags & kIsProgramChange)) found = 1;
    if (!found) { printf("programs: none\n"); return; }
    double before[4096];
    int m = n < 4096 ? n : 4096;
    for (int i = 0; i < m; i++) { ParameterInfo pi; pl->e->getParameterInfo(pl->ctrl, i, &pi); before[i] = pl->e->getParamNormalized(pl->ctrl, pi.id); }
    if (!setup(pl, 48000)) { CHECK(0, "programs: setup failed"); return; }
    changes_t pc, out_pc;
    changes_init(&pc); changes_init(&out_pc);
    changes_set(&pc, prog.id, 1.0);
    float l[64] = {0}, r[64] = {0}, ol[64], orr[64];
    run(pl, l, r, ol, orr, 64, &pc, NULL, &out_pc);
    char16 txt[128];
    char name[128];
    pl->e->getParamStringByValue(pl->ctrl, prog.id, 1.0, txt);
    ascii(name, txt, sizeof name);
    CHECK(fabs(pl->e->getParamNormalized(pl->ctrl, prog.id) - 1.0) < 1e-9, "programs: the last program does not read back as picked");
    int moved = 0;
    for (int i = 0; i < m; i++) {
        ParameterInfo pi;
        pl->e->getParameterInfo(pl->ctrl, i, &pi);
        if (pi.id != prog.id && fabs(pl->e->getParamNormalized(pl->ctrl, pi.id) - before[i]) > 1e-9) moved++;
    }
    CHECK(moved > 0, "programs: picking \"%s\" changed no parameter", name);
    printf("programs: %d, \"%s\" moved %d parameter(s), %d reported to the host\n", prog.stepCount + 1, name, moved, out_pc.n);
    teardown(pl);
}

/* MIDI CC through IMidiMapping: CC 1 and pitch bend on channel 1 map to parameters, and a move goes through process() */
static void test_midi_cc(plug_t *pl) {
    void *mm = NULL;
    CHECK(pl->c->queryInterface(pl->comp, iid_IMidiMapping, &mm) == kResultOk, "no IMidiMapping");
    if (!mm) return;
    const MidiMappingVtbl *m = VT(MidiMappingVtbl, mm);
    uint32_t cc1 = 0, bend = 0;
    CHECK(m->getMidiControllerAssignment(mm, 0, 0, 1, &cc1) == kResultOk, "CC 1 not mapped");
    CHECK(m->getMidiControllerAssignment(mm, 0, 0, 129, &bend) == kResultOk && bend != cc1, "pitch bend not mapped");
    m->release(mm);
    if (!setup(pl, 48000)) { CHECK(0, "midi cc: setup failed"); return; }
    changes_t pc, out_pc;
    changes_init(&pc); changes_init(&out_pc);
    changes_set(&pc, cc1, 1.0);
    changes_set(&pc, bend, 0.75);
    float l[64] = {0}, r[64] = {0}, ol[64], orr[64];
    run(pl, l, r, ol, orr, 64, &pc, NULL, &out_pc);
    /* what the engine shows now, for a port that echoes controllers on a readout */
    int n = pl->e->getParameterCount(pl->ctrl), shown = 0;
    printf("midi cc: CC 1 = 127 and pitch bend sent; readouts:");
    for (int i = 0; i < n && shown < 6; i++) {
        ParameterInfo pi;
        char16 txt[128];
        char val[128];
        if (pl->e->getParameterInfo(pl->ctrl, i, &pi) != kResultOk || !(pi.flags & kIsReadOnly) || (pi.flags & kIsHidden)) continue;
        pl->e->getParamStringByValue(pl->ctrl, pi.id, 0, txt);
        ascii(val, txt, sizeof val);
        printf(" [%s]", val);
        shown++;
    }
    printf("\n");
    teardown(pl);
}

static void test_state(plug_t *a) {
    uint32_t id = find_param(a, kIsList, 2);
    if (id == 0xFFFFFFFFu) id = find_param(a, kCanAutomate, 1);
    if (id == 0xFFFFFFFFu) { printf("state: no settable parameter, skipped\n"); return; }
    if (!setup(a, 48000)) { CHECK(0, "state: setup failed"); return; }
    changes_t pc, out_pc;
    changes_init(&pc); changes_init(&out_pc);
    double was = a->e->getParamNormalized(a->ctrl, id), want = was < 0.5 ? 1 : 0;
    changes_set(&pc, id, want);
    float l[64] = {0}, r[64] = {0}, ol[64], orr[64];
    run(a, l, r, ol, orr, 64, &pc, NULL, &out_pc);
    double now = a->e->getParamNormalized(a->ctrl, id);
    CHECK(fabs(now - want) < 1e-6, "state: parameter %u set to %g through process() reads %g", id, want, now);
    mem_stream s1 = { &ms_vtbl, NULL, 0, 0, 0 }, s2 = { &ms_vtbl, NULL, 0, 0, 0 };
    CHECK(a->c->getState(a->comp, (IBStream *)&s1) == kResultOk && s1.len > 0, "getState");
    teardown(a);
    plug_t b;
    CHECK(plug_new(&b), "second instance");
    s1.pos = 0;
    CHECK(b.c->setState(b.comp, (IBStream *)&s1) == kResultOk, "setState");
    double got = b.e->getParamNormalized(b.ctrl, id);
    CHECK(fabs(got - want) < 1e-6, "state: parameter %u restored as %g, not %g", id, got, want);
    CHECK(b.c->getState(b.comp, (IBStream *)&s2) == kResultOk, "getState after setState");
    if (s2.len != s1.len || memcmp(s1.buf, s2.buf, (size_t)s1.len))   /* values the engine works out itself, not marked "live" */
        printf("note: state saved again after a restore differs (%lld vs %lld bytes)\n", (long long)s2.len, (long long)s1.len);
    printf("state: %lld bytes, parameter %u round trip ok\n", (long long)s1.len, id);
    plug_free(&b);
    free(s1.buf); free(s2.buf);
}

#if defined(HOST_X11) || defined(HOST_COCOA)
/* ---- the editor in a real window: a fake IPlugFrame (with an IRunLoop, as Reaper offers on Linux), a fake
 * IComponentHandler, and the place to click: the first always-shown radio button whose option isn't already picked ---- */
typedef struct {
    const PlugFrameVtbl *frame;
    const RunLoopVtbl *loop;
    void *fd_handler, *timer;
    int fd, refs;
} fake_frame_t;
#define FF(ptr, m) ((fake_frame_t *)((char *)(ptr) - offsetof(fake_frame_t, m)))
static tresult ff_query(fake_frame_t *f, const TUID iid, void **o) {
    if (!memcmp(iid, iid_IRunLoop, 16)) { *o = &f->loop; f->refs++; return kResultOk; }
    if (!memcmp(iid, iid_IPlugFrame, 16) || !memcmp(iid, iid_FUnknown, 16)) { *o = &f->frame; f->refs++; return kResultOk; }
    *o = NULL;
    return kNoInterface;
}
static tresult fr_q(void *s, const TUID iid, void **o) { return ff_query(FF(s, frame), iid, o); }
static uint32_t fr_ref(void *s) { return ++FF(s, frame)->refs; }
static uint32_t fr_rel(void *s) { return --FF(s, frame)->refs; }
static tresult fr_resize(void *s, void *view, ViewRect *r) { (void)s; (void)view; (void)r; return kResultOk; }
static tresult rl_q(void *s, const TUID iid, void **o) { return ff_query(FF(s, loop), iid, o); }
static uint32_t rl_ref(void *s) { return ++FF(s, loop)->refs; }
static uint32_t rl_rel(void *s) { return --FF(s, loop)->refs; }
static tresult rl_reg_ev(void *s, void *h, int fd) { FF(s, loop)->fd_handler = h; FF(s, loop)->fd = fd; return kResultOk; }
static tresult rl_unreg_ev(void *s, void *h) { if (FF(s, loop)->fd_handler == h) FF(s, loop)->fd_handler = NULL; return kResultOk; }
static tresult rl_reg_tm(void *s, void *h, uint64_t ms) { (void)ms; FF(s, loop)->timer = h; return kResultOk; }
static tresult rl_unreg_tm(void *s, void *h) { if (FF(s, loop)->timer == h) FF(s, loop)->timer = NULL; return kResultOk; }
static const PlugFrameVtbl fr_vtbl = { fr_q, fr_ref, fr_rel, fr_resize };
static const RunLoopVtbl rl_vtbl = { rl_q, rl_ref, rl_rel, rl_reg_ev, rl_unreg_ev, rl_reg_tm, rl_unreg_tm };

/* a DAW's IComponentHandler: records the editor's last gesture, and every call in order (calls; ncalls counts past
 * MAX_CALLS) */
typedef struct { char op; uint32_t id; double v; } call_t;   /* op: 'b' beginEdit, 'p' performEdit, 'e' endEdit */
#define MAX_CALLS 64
typedef struct {
    const IComponentHandlerVtbl *v;
    int begins, ends, edits;
    uint32_t id;
    double value;
    int ncalls;
    call_t calls[MAX_CALLS];
} fake_handler_t;
static void fh_log(fake_handler_t *h, char op, uint32_t id, double v) {
    if (h->ncalls < MAX_CALLS) h->calls[h->ncalls] = (call_t){ op, id, v };
    h->ncalls++;
}
static tresult fh_q(void *s, const TUID iid, void **o) { (void)s; (void)iid; *o = NULL; return kNoInterface; }
static uint32_t fh_ref(void *s) { (void)s; return 1; }
static tresult fh_begin(void *s, uint32_t id) { fake_handler_t *h = s; h->begins++; h->id = id; fh_log(h, 'b', id, 0); return kResultOk; }
static tresult fh_perform(void *s, uint32_t id, double v) { fake_handler_t *h = s; h->edits += h->id == id; h->value = v; fh_log(h, 'p', id, v); return kResultOk; }
static tresult fh_end(void *s, uint32_t id) { fake_handler_t *h = s; h->ends += h->id == id; fh_log(h, 'e', id, 0); return kResultOk; }
static tresult fh_restart(void *s, int32_t f) { (void)s; (void)f; return kResultOk; }
static const IComponentHandlerVtbl fh_vtbl = { fh_q, fh_ref, fh_ref, fh_begin, fh_perform, fh_end, fh_restart };
#define FH_NEW ((fake_handler_t){ .v = &fh_vtbl, .id = 0xFFFFFFFFu, .value = -1 })   /* nothing recorded yet */

/* From the bundle's desktop.skin (next to the binary: ../Resources/skin): the radio button to click (p < 0 if none), the
 * parameter of the first value readout on the first page that is always shown (vp < 0 if none), and the first knob there
 * (a drag hit; dp < 0 if none) */
typedef struct { int tabs, tab, x, y, p; double want; int vp; int dx, dy, dp; } target_t;
static void skin_file(const char *so_path, const char *name, char *path, size_t len) {   /* <bundle>/Contents/Resources/skin/<name> */
    snprintf(path, len, "%s", so_path);
    char *slash = strrchr(path, '/');
    if (slash) *slash = 0;
    strncat(path, "/../Resources/skin/", len - strlen(path) - 1);
    strncat(path, name, len - strlen(path) - 1);
}
static target_t find_radio(plug_t *pl, const char *so_path) {
    target_t t = { 0, 0, 0, 0, -1, 0, -1, 0, 0, -1 };
    char path[1024], line[4096];
    skin_file(so_path, "desktop.skin", path, sizeof path);
    FILE *sk = fopen(path, "r");
    while (sk && fgets(line, sizeof line, sk)) {
        if (!strncmp(line, "tab\t", 4)) t.tabs++;
        int x, y, w, h, p, id, n;
        if (t.vp < 0 && t.tabs == 1 && !strstr(line, "\tif=")
            && sscanf(line, "label\tx=%d\ty=%d\tw=%d\th=%d\tparam=%d\tkind=value", &x, &y, &w, &h, &p) == 5) t.vp = p;
        if (t.dp < 0 && t.tabs == 1 && !strstr(line, "\tif=") && strstr(line, "\tmode=drag\t")   /* sscanf can't check it */
            && sscanf(line, "hit\tx=%d\ty=%d\tw=%d\th=%d\tparam=%d\tmode=drag", &x, &y, &w, &h, &p) == 5) {
            t.dx = x + w / 2; t.dy = y + h / 2; t.dp = p;
        }
        if (t.p >= 0 || strncmp(line, "hit\t", 4) || !strstr(line, "mode=radio") || strstr(line, "\tif=")) continue;
        if (sscanf(line, "hit\tx=%d\ty=%d\tw=%d\th=%d\tparam=%d\tmode=radio\tid=%d\tn=%d", &x, &y, &w, &h, &p, &id, &n) != 7 || n < 2) continue;
        double v = (double)id / (n - 1);
        if (fabs(pl->e->getParamNormalized(pl->ctrl, (uint32_t)p) - v) < 1e-6) continue;
        t.x = x + w / 2; t.y = y + h / 2; t.p = p; t.want = v; t.tab = t.tabs - 1;
    }
    if (sk) fclose(sk);
    return t;
}

/* ---- an XYPad, driven as MPC drives one ----
 * Each `xy` item on page 1 that is always shown, with Down, X and Y all on ResetOnGestureEnd (Revoke's Lever and Roll
 * strip: probe 9's XY B), and its puck's size from the PNG's header. The gesture: a press at a quarter across and three quarters down,
 * a drag straight up to a quarter down, a drag out of the pad 40 px up and left (X clamps to 0, Y to 1), and the release
 * there. What the editor must write, as probe 9 logged MPC writing it (Revoke test/fixtures/revoke-probe9.log, XY B):
 * the press: X, Y, then Down 1 and 0; a drag: the axes that change; the release: X 0, then Y 0. Each axis is one edit from
 * the press to the release, Down one edit at the press. Values are the puck's centre over the pad less the puck, in whole
 * pixels, Y up from the bottom. */
typedef struct { int ok, x, y, w, h, down, px, py, pw, ph; double pt[3][2]; } xy_target_t;
static const char *skin_field(const char *line, const char *key) {   /* the value after "\t<key>=" ("" if none) */
    char k[32];
    snprintf(k, sizeof k, "\t%s=", key);
    const char *f = strstr(line, k);
    return f ? f + strlen(k) : "";
}
static xy_target_t xy_target(const char *so_path, const char *line) {
    xy_target_t t;
    memset(&t, 0, sizeof t);
    char path[1024], src[256] = "";
    t.x = atoi(skin_field(line, "x")); t.y = atoi(skin_field(line, "y"));
    t.w = atoi(skin_field(line, "w")); t.h = atoi(skin_field(line, "h"));
    t.down = atoi(skin_field(line, "param")); t.px = atoi(skin_field(line, "px")); t.py = atoi(skin_field(line, "py"));
    sscanf(skin_field(line, "src"), "%255[^\t\n]", src);
    t.ok = t.down >= 0 && t.px >= 0 && t.py >= 0 && t.w > 0 && t.h > 0;
    if (!t.ok) return t;
    unsigned char hd[24];
    skin_file(so_path, src, path, sizeof path);
    FILE *pf = src[0] ? fopen(path, "rb") : NULL;
    if (pf && fread(hd, 1, 24, pf) == 24 && !memcmp(hd, "\x89PNG", 4)) {
        t.pw = (int)(((unsigned)hd[16] << 24 | (unsigned)hd[17] << 16 | (unsigned)hd[18] << 8 | hd[19]));
        t.ph = (int)(((unsigned)hd[20] << 24 | (unsigned)hd[21] << 16 | (unsigned)hd[22] << 8 | hd[23]));
    }
    if (pf) fclose(pf);
    if (t.pw > t.w) t.pw = t.w;
    if (t.ph > t.h) t.ph = t.h;
    t.pt[0][0] = t.x + t.w / 4;  t.pt[0][1] = t.y + 3 * t.h / 4;   /* the press */
    t.pt[1][0] = t.pt[0][0];     t.pt[1][1] = t.y + t.h / 4;       /* straight up */
    t.pt[2][0] = fmax(t.x - 40, 0); t.pt[2][1] = fmax(t.y - 40, -40);   /* out, up and left; the release */
    return t;
}
#define MAX_XY 8
static int find_xy(const char *so_path, xy_target_t *t) {   /* up to MAX_XY of them, in the skin's order */
    char path[1024], line[4096];
    int tabs = 0, n = 0;
    skin_file(so_path, "desktop.skin", path, sizeof path);
    FILE *sk = fopen(path, "r");
    while (sk && n < MAX_XY && fgets(line, sizeof line, sk)) {
        if (!strncmp(line, "tab\t", 4)) tabs++;
        if (tabs != 1 || strncmp(line, "xy\t", 3) || strstr(line, "\tif=")) continue;
        const char *r = skin_field(line, "reset");
        if (!strchr(r, 'd') || !strchr(r, 'x') || !strchr(r, 'y')) continue;
        t[n] = xy_target(so_path, line);
        n += t[n].ok;
    }
    if (sk) fclose(sk);
    return n;
}
static double xy_x(const xy_target_t *t, double px) {
    double v = round(px - t->x - t->pw / 2.0) / (t->w - t->pw);
    return v < 0 ? 0 : v > 1 ? 1 : v;
}
static double xy_y(const xy_target_t *t, double py) {
    double v = round(t->y + t->h - t->ph / 2.0 - py) / (t->h - t->ph);
    return v < 0 ? 0 : v > 1 ? 1 : v;
}
/* What the editor must write: for the whole gesture (whole = 1), or for a press and then the view removed (whole = 0: the
 * touch ends as at a release). Returns the count. */
static int xy_expect(const xy_target_t *t, int whole, call_t *c) {
    int n = 0;
    uint32_t X = (uint32_t)t->px, Y = (uint32_t)t->py, D = (uint32_t)t->down;
    double x = xy_x(t, t->pt[0][0]), y = xy_y(t, t->pt[0][1]);
    c[n++] = (call_t){ 'b', X, 0 }; c[n++] = (call_t){ 'p', X, x };
    c[n++] = (call_t){ 'b', Y, 0 }; c[n++] = (call_t){ 'p', Y, y };
    c[n++] = (call_t){ 'b', D, 0 }; c[n++] = (call_t){ 'p', D, 1 }; c[n++] = (call_t){ 'p', D, 0 }; c[n++] = (call_t){ 'e', D, 0 };
    for (int k = 1; whole && k < 3; k++) {
        double nx = xy_x(t, t->pt[k][0]), ny = xy_y(t, t->pt[k][1]);
        if (nx != x) c[n++] = (call_t){ 'p', X, x = nx };
        if (ny != y) c[n++] = (call_t){ 'p', Y, y = ny };
    }
    c[n++] = (call_t){ 'p', X, 0 }; c[n++] = (call_t){ 'e', X, 0 };
    c[n++] = (call_t){ 'p', Y, 0 }; c[n++] = (call_t){ 'e', Y, 0 };
    return n;
}
static void calls_text(const call_t *c, int n, char *buf, size_t len) {
    size_t o = 0;
    buf[0] = 0;
    for (int i = 0; i < n && o < len; i++)
        o += (size_t)snprintf(buf + o, len - o, c[i].op == 'p' ? "%s%c%u=%.4f" : "%s%c%u", i ? " " : "", c[i].op, c[i].id, c[i].v);
}
static int xy_check(const char *who, const char *what, const fake_handler_t *fh, const xy_target_t *t, int whole) {
    call_t want[32];
    int n = xy_expect(t, whole, want), ok = fh->ncalls == n;
    for (int i = 0; ok && i < n; i++)
        ok = fh->calls[i].op == want[i].op && fh->calls[i].id == want[i].id && fabs(fh->calls[i].v - want[i].v) < 1e-9;
    if (!ok) {
        char got[2048], exp[2048];
        calls_text(fh->calls, fh->ncalls < MAX_CALLS ? fh->ncalls : MAX_CALLS, got, sizeof got);
        calls_text(want, n, exp, sizeof exp);
        CHECK(0, "%s: on the XYPad at %d,%d (%dx%d, puck %dx%d), %s gave %d calls (b begin, p perform, e end):\n  %s\n"
              "want %d:\n  %s", who, t->x, t->y, t->w, t->h, t->pw, t->ph, what, fh->ncalls, got, n, exp);
    }
    return ok;
}
#endif

#ifdef HOST_X11
/* The editor in a real X11 window, as a DAW embeds it, but hidden: the parent is never mapped, so nothing shows on the
 * desktop. The fake frame's IRunLoop is pumped here; the test clicks the page tab and then the radio button, and checks the
 * parameter moves once process() runs. */
#include <X11/Xlib.h>
#include <poll.h>
#include <time.h>
static void pump(fake_frame_t *f, int ms) {
    for (int t = 0; t < ms; t += 10) {
        struct pollfd pf = { f->fd, POLLIN, 0 };
        if (f->fd_handler && poll(&pf, 1, 10) > 0) VT(EventHandlerVtbl, f->fd_handler)->onFDIsSet(f->fd_handler, f->fd);
        else if (!f->fd_handler) { struct timespec ts = { 0, 10000000 }; nanosleep(&ts, NULL); }
        if (f->timer) VT(TimerHandlerVtbl, f->timer)->onTimer(f->timer);
    }
}

/* the left button pressed (ButtonPress), dragged (MotionNotify) or released at (x, y) in the editor's window */
static void x11_mouse(Display *dpy, Window w, Window root, int type, int x, int y) {
    XEvent e;
    memset(&e, 0, sizeof e);
    long mask = type == ButtonPress ? ButtonPressMask : type == ButtonRelease ? ButtonReleaseMask : PointerMotionMask;
    if (type == MotionNotify) {
        e.xmotion.type = type; e.xmotion.display = dpy; e.xmotion.window = w; e.xmotion.root = root;
        e.xmotion.x = x; e.xmotion.y = y; e.xmotion.state = Button1Mask; e.xmotion.same_screen = True;
    } else {
        e.xbutton.type = type; e.xbutton.display = dpy; e.xbutton.window = w; e.xbutton.root = root;
        e.xbutton.x = x; e.xbutton.y = y; e.xbutton.button = Button1; e.xbutton.same_screen = True;
    }
    XSendEvent(dpy, w, False, mask, &e);
}

static void test_window(plug_t *pl, const char *so_path) {
    Display *dpy = getenv("DISPLAY") ? XOpenDisplay(NULL) : NULL;
    if (!dpy) { printf("editor window: not tried (no X display)\n"); return; }
    target_t t = find_radio(pl, so_path);
    int tabs = t.tabs, hx = t.x, hy = t.y, hp = t.p, htab = t.tab;
    double want = t.want;
    Window parent = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, 1280, 700, 0, 0, 0);   /* never mapped */
    XFlush(dpy);
    fake_frame_t f = { &fr_vtbl, &rl_vtbl, NULL, NULL, -1, 1 };
    void *view = pl->e->createView(pl->ctrl, "editor");
    const PlugViewVtbl *v = VT(PlugViewVtbl, view);
    CHECK(v->setFrame(view, &f.frame) == kResultOk, "editor: setFrame");
    CHECK(v->attached(view, (void *)(uintptr_t)parent, "X11EmbedWindowID") == kResultOk, "editor: attached");
    CHECK(f.fd_handler && f.timer, "editor: did not register with the host run loop");
    pump(&f, 200);
    Window root, par, *kids = NULL;
    unsigned nk = 0;
    XQueryTree(dpy, parent, &root, &par, &kids, &nk);
    CHECK(nk == 1, "editor: %u child windows (want 1)", nk);
    if (nk == 1 && hp >= 0) {
        if (!setup(pl, 44100)) CHECK(0, "editor window: setup");
        fake_handler_t fh = FH_NEW;
        pl->e->setComponentHandler(pl->ctrl, (IComponentHandler *)&fh);
        for (int k = 0; k < 4; k++) {   /* press and release on the page's tab (above the page, 44 px), then on the button */
            int type = k & 1 ? ButtonRelease : ButtonPress;
            XEvent e;
            memset(&e, 0, sizeof e);
            e.xbutton.type = type; e.xbutton.display = dpy; e.xbutton.window = kids[0]; e.xbutton.root = root;
            e.xbutton.x = k < 2 ? (int)((htab + 0.5) * 1280 / tabs) : hx;
            e.xbutton.y = k < 2 ? 22 : hy + 44;
            e.xbutton.button = Button1; e.xbutton.same_screen = True;
            XSendEvent(dpy, kids[0], False, type == ButtonPress ? ButtonPressMask : ButtonReleaseMask, &e);
        }
        XFlush(dpy);
        pump(&f, 200);
        CHECK(fh.begins == 1 && fh.edits == 1 && fh.ends == 1 && fh.id == (uint32_t)hp && fabs(fh.value - want) < 1e-6,
              "editor window: the click reached the host as %d begin / %d perform / %d end on %u = %g (want 1/1/1 on %d = %g)",
              fh.begins, fh.edits, fh.ends, fh.id, fh.value, hp, want);
        pl->e->setComponentHandler(pl->ctrl, NULL);
        changes_t pc;   /* the host sends the edit back in process(), as a DAW does */
        changes_init(&pc);
        changes_set(&pc, (uint32_t)hp, fh.value);
        float buf[4][128] = {{0}};
        run(pl, buf[0], buf[1], buf[2], buf[3], 128, &pc, NULL, NULL);
        double got = pl->e->getParamNormalized(pl->ctrl, (uint32_t)hp);
        CHECK(fabs(got - want) < 1e-6, "editor window: a click on parameter %d's option left it at %g, not %g", hp, got, want);
        printf("editor window: drawn, a click on page %d set parameter %d to %g\n", htab + 1, hp, got);
        teardown(pl);
    } else printf("editor window: drawn (no radio button to click)\n");
    /* each XYPad on page 1: a press, two drags (the second out of the pad) and the release, as MPC writes them; then a
     * press on the last, and the view removed mid-touch */
    xy_target_t xts[MAX_XY];
    int nxy = nk == 1 ? find_xy(so_path, xts) : 0, xy_whole = 0, xy_closed = -1;
    fake_handler_t fh = FH_NEW;
    if (nxy) {
        pl->e->setComponentHandler(pl->ctrl, (IComponentHandler *)&fh);
        for (int i = 0; i <= nxy; i++) {
            const xy_target_t *xt = &xts[i < nxy ? i : nxy - 1];
            fh = FH_NEW;
            x11_mouse(dpy, kids[0], root, ButtonPress, (int)xt->pt[0][0], (int)xt->pt[0][1] + 44);
            for (int k = 1; i < nxy && k < 3; k++) x11_mouse(dpy, kids[0], root, MotionNotify, (int)xt->pt[k][0], (int)xt->pt[k][1] + 44);
            if (i < nxy) x11_mouse(dpy, kids[0], root, ButtonRelease, (int)xt->pt[2][0], (int)xt->pt[2][1] + 44);
            XFlush(dpy);
            pump(&f, 100);
            if (i < nxy) xy_whole += xy_check("editor window", "a press, two drags and a release", &fh, xt, 1);
        }
    }
    if (kids) XFree(kids);
    CHECK(v->removed(view) == kResultOk, "editor: removed");
    if (nxy) {
        xy_closed = xy_check("editor window", "a press and then removed()", &fh, &xts[nxy - 1], 0);
        pl->e->setComponentHandler(pl->ctrl, NULL);
        for (int i = 0; i < nxy; i++) printf("%s%d", i ? "/" : "editor window: the XYPads with Down ", xts[i].down);
        printf(" wrote MPC's order for a press, drags and release in %d of %d, and %s for a press and removed() on %d\n",
               xy_whole, nxy, xy_closed ? "did" : "did NOT", xts[nxy - 1].down);
    }
    CHECK(!f.fd_handler && !f.timer, "editor: still registered with the run loop after removed()");
    CHECK(v->release(view) == 0, "editor: view still referenced after release");
    XQueryTree(dpy, parent, &root, &par, &kids, &nk);
    CHECK(nk == 0, "editor: its window outlived removed()");
    if (kids) XFree(kids);
    XDestroyWindow(dpy, parent);
    XCloseDisplay(dpy);
}
#endif

typedef int (*snap_fn)(void *component, int tab, double scale, const char *png);   /* mpc_vst3_snapshot */

#if defined(HOST_X11) || defined(HOST_COCOA)   /* skin_file(), skin_field() */
#include <unistd.h>
/* ---- a picture the plugin sets itself ----
 * Page 1's film, btn and lamp items that are always shown and whose parameter no touch area or XYPad on the page writes:
 * values only the plugin changes (Revoke's Lever Drawn frame, and its Selected and Roll zone lamp strips: FilmStrip
 * Images over a type's picture since its 0.1.4). push_find() plays MIDI
 * notes one at a time from a given one (a note-on, then a few blocks; a note-off when nothing moved) until the engine
 * changes one of those parameters by itself and process() reports it to the host (outputParameterChanges: the wrapper's
 * push, from mpc_engine_changed); the note is left held, and push_end() lets it go and marks the parameter done. Then
 * the search goes on from the next note, for the parameters not done yet (Revoke: note 36 Pulls the Lever, which sets
 * Lever Drawn; note 50 picks the Release type ECHO, which sets Selected Release and so the frame of the three Release lamp
 * strips). The pictures of each parameter found must change: in the snapshot (test_pushed) and in the open view
 * (test_cocoa). */
#define MAX_PUSH 64
#define PUSH_BLOCKS 4
typedef struct {
    int n, p[MAX_PUSH];       /* the items' parameters */
    unsigned char done[MAX_PUSH];   /* the item's parameter was found already */
    int note, param;          /* found: the note held, the parameter it changed (-1: none yet) */
    double from, to;
    int x0, y0, x1, y1;       /* the pictures of that parameter: their bounds, in skin pixels */
    int ix0[MAX_PUSH], iy0[MAX_PUSH], ix1[MAX_PUSH], iy1[MAX_PUSH];
} push_t;
static int push_items(const char *so_path, push_t *t) {
    char path[1024], line[4096];
    static unsigned char written[4096];
    int tabs = 0;
    memset(t, 0, sizeof *t);
    memset(written, 0, sizeof written);
    t->note = t->param = -1;
    skin_file(so_path, "desktop.skin", path, sizeof path);
    for (int pass = 0; pass < 2; pass++) {   /* first what the page writes, then the pictures of the rest */
        FILE *sk = fopen(path, "r");
        tabs = 0;
        while (sk && fgets(line, sizeof line, sk)) {
            if (!strncmp(line, "tab\t", 4)) tabs++;
            if (tabs != 1) continue;
            int p = atoi(skin_field(line, "param"));
            if (!pass) {
                const char *keys[3] = { "param", "px", "py" };
                for (int k = 0; k < (strncmp(line, "xy\t", 3) ? 1 : 3); k++) {
                    int q = atoi(skin_field(line, keys[k]));
                    if ((!strncmp(line, "hit\t", 4) || !strncmp(line, "xy\t", 3)) && q >= 0 && q < 4096) written[q] = 1;
                }
                continue;
            }
            if ((strncmp(line, "film\t", 5) && strncmp(line, "btn\t", 4) && strncmp(line, "lamp\t", 5))
                || strstr(line, "\tif=") || p < 0 || p >= 4096 || written[p] || t->n == MAX_PUSH) continue;
            int x = atoi(skin_field(line, "x")), y = atoi(skin_field(line, "y"));
            t->ix0[t->n] = x; t->iy0[t->n] = y;
            t->ix1[t->n] = x + atoi(skin_field(line, "w")); t->iy1[t->n] = y + atoi(skin_field(line, "h"));
            t->p[t->n++] = p;
        }
        if (sk) fclose(sk);
    }
    return t->n;
}
static void push_note(plug_t *pl, int type, int note, int blocks, changes_t *out) {   /* the event, then blocks of 128 */
    events_t ev = { &ev_vtbl, 0, {{0}} };
    Event e;
    memset(&e, 0, sizeof e);
    e.type = type;
    if (type == kNoteOnEvent) { e.noteOn.pitch = (int16_t)note; e.noteOn.velocity = 0.8f; e.noteOn.noteId = -1; }
    else { e.noteOff.pitch = (int16_t)note; e.noteOff.noteId = -1; }
    ev.e[ev.n++] = e;
    for (int b = 0; b < blocks; b++) {
        float buf[4][128] = {{0}};
        changes_t pc;
        changes_init(&pc);
        if (out) changes_init(&out[b]);
        run(pl, buf[0], buf[1], buf[2], buf[3], 128, &pc, b ? NULL : &ev, out ? &out[b] : NULL);
    }
}
static int push_find(plug_t *pl, push_t *t, int first) {   /* from note first; processing must be set up */
    double was[MAX_PUSH];
    for (int i = 0; i < t->n; i++) was[i] = pl->e->getParamNormalized(pl->ctrl, (uint32_t)t->p[i]);
    t->note = t->param = -1;
    for (int note = first; note < 128; note++) {
        changes_t out[PUSH_BLOCKS];
        push_note(pl, kNoteOnEvent, note, PUSH_BLOCKS, out);
        for (int b = 0; b < PUSH_BLOCKS; b++)
            for (int q = 0; q < out[b].n; q++)
                for (int i = 0; i < t->n; i++) {
                    double now = pl->e->getParamNormalized(pl->ctrl, (uint32_t)t->p[i]);
                    if (t->done[i] || out[b].q[q].id != (uint32_t)t->p[i] || fabs(now - was[i]) < 1e-9) continue;
                    t->note = note; t->param = t->p[i]; t->from = was[i]; t->to = now;
                    t->x0 = t->y0 = 1 << 30; t->x1 = t->y1 = -(1 << 30);
                    for (int k = 0; k < t->n; k++) {
                        if (t->p[k] != t->param) continue;
                        if (t->ix0[k] < t->x0) t->x0 = t->ix0[k];
                        if (t->iy0[k] < t->y0) t->y0 = t->iy0[k];
                        if (t->ix1[k] > t->x1) t->x1 = t->ix1[k];
                        if (t->iy1[k] > t->y1) t->y1 = t->iy1[k];
                    }
                    return 1;
                }
        push_note(pl, kNoteOffEvent, note, PUSH_BLOCKS, NULL);
    }
    return 0;
}
static void push_end(plug_t *pl, push_t *t) {   /* the note off, then 0.2 s for the plugin to settle */
    if (t->note >= 0) push_note(pl, kNoteOffEvent, t->note, 64, NULL);
    for (int i = 0; i < t->n; i++) t->done[i] |= t->p[i] == t->param;
}
static int same_file(const char *a, const char *b) {   /* 1 if both read and are byte for byte the same */
    FILE *fa = fopen(a, "rb"), *fb = fopen(b, "rb");
    int same = fa && fb;
    while (same) {
        int ca = fgetc(fa), cb = fgetc(fb);
        if (ca != cb) same = 0;
        if (ca == EOF || cb == EOF) break;
    }
    if (fa) fclose(fa);
    if (fb) fclose(fb);
    return same;
}

/* The snapshot (mpc_vst3_snapshot: the editor's drawing) of page 1 must change when the plugin sets one of its pictures'
 * values by itself, and is reported back to as it was once the note is let go. With shots, page 1 is also drawn while
 * the note is held, to <shots>/push<note>.png, to check by eye. */
static void test_pushed(plug_t *pl, void *so, const char *so_path, const char *shots) {
    snap_fn snap = (snap_fn)dlsym(so, "mpc_vst3_snapshot");
    push_t t;
    if (!snap || !push_items(so_path, &t)) { printf("pushed pictures: none on page 1\n"); return; }
    if (!setup(pl, 44100)) { CHECK(0, "pushed pictures: setup"); return; }
    char a[1024], b[1024], c[1024];
    const char *tmp = getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
    snprintf(a, sizeof a, "%s/vst3_host_test_push_%d_a.png", tmp, (int)getpid());
    snprintf(b, sizeof b, "%s/vst3_host_test_push_%d_b.png", tmp, (int)getpid());
    snprintf(c, sizeof c, "%s/vst3_host_test_push_%d_c.png", tmp, (int)getpid());
    push_note(pl, kNoteOffEvent, 0, PUSH_BLOCKS, NULL);   /* a few blocks first, so readouts show what they will */
    int found = 0;
    for (int first = 0; snap(pl->comp, 0, 1, a) && push_find(pl, &t, first); first = t.note + 1, found++) {
        int changed = snap(pl->comp, 0, 1, b) && !same_file(a, b);
        if (shots) {   /* the page while the note is still held */
            char keep[1024];
            snprintf(keep, sizeof keep, "%s/push%d.png", shots, t.note);
            CHECK(snap(pl->comp, 0, 1, keep), "pushed pictures: could not draw %s", keep);
        }
        push_end(pl, &t);
        int back = snap(pl->comp, 0, 1, c) && same_file(a, c);
        CHECK(changed, "pushed pictures: note %d made the plugin set parameter %d from %g to %g and report it, but page 1 "
              "is drawn the same (its pictures at %d,%d-%d,%d)", t.note, t.param, t.from, t.to, t.x0, t.y0, t.x1, t.y1);
        if (changed) printf("pushed pictures: note %d made the plugin set parameter %d from %g to %g, and page 1 is drawn "
                            "anew%s\n", t.note, t.param, t.from, t.to, back ? " (and as before once the note was let go)" : "");
    }
    printf("pushed pictures: %d on page 1, %d of their parameters set by the plugin from a MIDI note%s\n", t.n, found,
           found ? "" : " (not tried)");
    remove(a); remove(b); remove(c);
    teardown(pl);
}
#endif

#ifdef HOST_COCOA
/* The editor in a Cocoa window, as a DAW embeds it, but out of sight: the window is fully transparent, behind every other
 * one, and lets the real mouse through (the app has no Dock icon and never becomes active). It must be ordered in all the
 * same: [NSWindow sendEvent:] drops mouse events for a window that isn't on screen. 20 rounds of: a new view, attached() to
 * the window's content view, a few run-loop turns, a click on the page tab and then on the radio button (sent to the window
 * as AppKit's event loop would), which must reach the host as one edit, removed(), released. The first round also checks
 * the view draws the page, at the window's backing scale (its pixels match mpc_vst3_snapshot() at that scale: on a Retina
 * screen, 2 × 2 pixels per skin pixel, not the 1x page scaled up), follows a value changed through process(), that a drag on the first page's first knob moves
 * it, as do a mouse wheel notch and a trackpad's points adding up to one, and that the click's edit, sent back through
 * process() as a DAW does, sets the parameter. Every other round resizes the view to 3/4 (onSize, after the window's
 * content) before the click, which must land all the same; the second round checks the view shows the page at the new size
 * at once, and again back at full size. Not covered: acceptsFirstMouse: (this window never becomes key, and AppKit
 * delivers its first click either way); natural scrolling and trackpad momentum (sendEvent: drops momentum events that
 * follow no real gesture). Built as Objective-C (ARC) by tools/test_vst3.sh on macOS. */
#import <Cocoa/Cocoa.h>
#include <unistd.h>
#define SNAP_TOL 2   /* a channel step the view's pixels may be off the snapshot's */
static void turns(int n) {   /* run the main run loop for n × 10 ms */
    for (int i = 0; i < n; i++) @autoreleasepool { [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]]; }
}
static void mouse(NSWindow *w, NSEventType type, double x, double y) {   /* in skin pixels from the window's top left */
    [w sendEvent:[NSEvent mouseEventWithType:type location:NSMakePoint(x, w.contentView.bounds.size.height - y) modifierFlags:0
                                   timestamp:[NSProcessInfo processInfo].systemUptime windowNumber:w.windowNumber
                                     context:nil eventNumber:0 clickCount:1 pressure:type == NSEventTypeLeftMouseUp ? 0 : 1]];
}
/* The wheel at (x, y) in skin pixels from the window's top left: d lines (a mouse wheel's notches) or, precise, d points (a
 * trackpad's), up > 0, natural scrolling off. NSEvent has no factory for scroll events and a CGEvent made as one has no
 * window (sendEvent: drops it), so this takes a mouse event made for the window and makes it a scroll event, with the
 * fields AppKit reads for deltaY and scrollingDeltaY copied from one CoreGraphics made. */
static void scroll(NSWindow *w, int precise, int d, double x, double y) {
    NSEvent *m = [NSEvent mouseEventWithType:NSEventTypeMouseMoved location:NSMakePoint(x, w.contentView.bounds.size.height - y)
                               modifierFlags:0 timestamp:[NSProcessInfo processInfo].systemUptime windowNumber:w.windowNumber
                                     context:nil eventNumber:0 clickCount:0 pressure:0];
    CGEventRef cg = CGEventCreateCopy(m.CGEvent);
    CGEventRef sc = CGEventCreateScrollWheelEvent(NULL, precise ? kCGScrollEventUnitPixel : kCGScrollEventUnitLine, 1, d);
    CGEventSetType(cg, kCGEventScrollWheel);
    const CGEventField fs[] = { kCGScrollWheelEventDeltaAxis1, kCGScrollWheelEventIsContinuous,
                                kCGScrollWheelEventFixedPtDeltaAxis1, kCGScrollWheelEventPointDeltaAxis1 };
    for (int k = 0; k < 4; k++) CGEventSetIntegerValueField(cg, fs[k], CGEventGetIntegerValueField(sc, fs[k]));
    [w sendEvent:[NSEvent eventWithCGEvent:cg]];
    CFRelease(sc);
    CFRelease(cg);
}
static void click(NSWindow *w, double x, double y) {
    mouse(w, NSEventTypeLeftMouseDown, x, y);
    mouse(w, NSEventTypeLeftMouseUp, x, y);
}

static NSBitmapImageRep *grab(NSView *v) {   /* what the view shows now */
    NSBitmapImageRep *rep = [v bitmapImageRepForCachingDisplayInRect:v.bounds];
    [v cacheDisplayInRect:v.bounds toBitmapImageRep:rep];
    return rep;
}
static long differ(NSBitmapImageRep *a, NSBitmapImageRep *b) {   /* pixels that differ; -1 if the images can't be compared */
    if (a.pixelsWide != b.pixelsWide || a.pixelsHigh != b.pixelsHigh || a.bytesPerRow != b.bytesPerRow || a.bitsPerPixel != 32)
        return -1;
    long n = 0;
    for (NSInteger y = 0; y < a.pixelsHigh; y++) {
        const uint32_t *pa = (const uint32_t *)(a.bitmapData + y * a.bytesPerRow), *pb = (const uint32_t *)(b.bitmapData + y * b.bytesPerRow);
        for (NSInteger x = 0; x < a.pixelsWide; x++) n += pa[x] != pb[x];
    }
    return n;
}
/* pixels that differ within a picture's bounds (skin pixels, below the tab strip) on a view at full size, k pixels per
 * skin pixel; -1 if the images can't be compared */
static long differ_in(NSBitmapImageRep *a, NSBitmapImageRep *b, double k, int x0, int y0, int x1, int y1) {
    if (a.pixelsWide != b.pixelsWide || a.pixelsHigh != b.pixelsHigh || a.bytesPerRow != b.bytesPerRow || a.bitsPerPixel != 32)
        return -1;
    long n = 0;
    NSInteger r0 = (NSInteger)floor((y0 + 44) * k), r1 = (NSInteger)ceil((y1 + 44) * k);
    NSInteger c0 = (NSInteger)floor(x0 * k), c1 = (NSInteger)ceil(x1 * k);
    for (NSInteger y = r0 < 0 ? 0 : r0; y < r1 && y < a.pixelsHigh; y++) {
        const uint32_t *pa = (const uint32_t *)(a.bitmapData + y * a.bytesPerRow), *pb = (const uint32_t *)(b.bitmapData + y * b.bytesPerRow);
        for (NSInteger x = c0 < 0 ? 0 : c0; x < c1 && x < a.pixelsWide; x++) n += pa[x] != pb[x];
    }
    return n;
}
/* The image as 8-bit sRGB RGBX, top row first; nil if it can't be drawn. */
static NSData *rgbx(NSImageRep *rep, NSInteger w, NSInteger h) {
    NSMutableData *d = [NSMutableData dataWithLength:(NSUInteger)(w * h * 4)];
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef cg = CGBitmapContextCreate(d.mutableBytes, (size_t)w, (size_t)h, 8, (size_t)w * 4, srgb, (CGBitmapInfo)kCGImageAlphaNoneSkipLast);
    CGColorSpaceRelease(srgb);
    if (!cg) return nil;
    CGImageRef im = [rep CGImageForProposedRect:NULL context:nil hints:nil];
    if (im) CGContextDrawImage(cg, CGRectMake(0, 0, w, h), im);
    CGContextRelease(cg);
    return im ? d : nil;
}
/* The view's pixels against page 1 rendered by mpc_vst3_snapshot() at the window's backing scale: the pixels further apart
 * than tol in any channel (-1 if the sizes differ or either can't be read), and the largest channel difference. */
static long against_snapshot(NSBitmapImageRep *view, plug_t *pl, snap_fn snap, double scale, int tol, int *largest, long *w, long *h) {
    *largest = -1;
    *w = (long)view.pixelsWide; *h = (long)view.pixelsHigh;
    NSString *png = [NSTemporaryDirectory() stringByAppendingPathComponent:
                     [NSString stringWithFormat:@"vst3_host_test_%d.png", (int)getpid()]];
    if (!snap || !snap(pl->comp, 0, scale, png.fileSystemRepresentation)) return -1;
    NSBitmapImageRep *page = (NSBitmapImageRep *)[NSBitmapImageRep imageRepWithContentsOfFile:png];
    [[NSFileManager defaultManager] removeItemAtPath:png error:nil];
    if (!page || page.pixelsWide != view.pixelsWide || page.pixelsHigh != view.pixelsHigh) return -1;
    NSData *a = rgbx(view, *w, *h), *b = rgbx(page, *w, *h);
    if (!a || !b) return -1;
    const uint8_t *pa = a.bytes, *pb = b.bytes;
    long n = 0;
    *largest = 0;
    for (long i = 0; i < *w * *h; i++) {
        int m = 0;
        for (int c = 0; c < 3; c++) { int d = abs(pa[i * 4 + c] - pb[i * 4 + c]); if (d > m) m = d; }
        if (m > *largest) *largest = m;
        n += m > tol;
    }
    return n;
}
static void set_via_process(plug_t *pl, int p, double v) {   /* as DAW automation does: a change in the next block */
    changes_t pc;
    changes_init(&pc);
    changes_set(&pc, (uint32_t)p, v);
    float buf[4][128] = {{0}};
    run(pl, buf[0], buf[1], buf[2], buf[3], 128, &pc, NULL, NULL);
}

/* As a DAW resizes a plugin window: the size the view agrees to (checkSizeConstraint), the host's own view (here the
 * window's content) at that size, then onSize(). Returns the scale the page should now be drawn at (new width / full). */
static double resize_view(NSWindow *w, void *view, const PlugViewVtbl *v, const ViewRect *full, int width) {
    ViewRect q = { 0, 0, width, full->bottom };
    v->checkSizeConstraint(view, &q);
    [w setContentSize:NSMakeSize(q.right, q.bottom)];
    CHECK(v->onSize(view, &q) == kResultOk, "editor (Cocoa): onSize %dx%d", q.right, q.bottom);
    return (double)q.right / full->right;
}

static void test_cocoa(plug_t *pl, void *so, const char *so_path) {
    @autoreleasepool {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
    void *probe = pl->e->createView(pl->ctrl, "editor");
    ViewRect r = {0, 0, 0, 0};
    VT(PlugViewVtbl, probe)->getSize(probe, &r);
    VT(PlugViewVtbl, probe)->release(probe);
    NSWindow *win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, r.right, r.bottom) styleMask:NSWindowStyleMaskBorderless
                                                  backing:NSBackingStoreBuffered defer:NO];
    win.releasedWhenClosed = NO;
    win.alphaValue = 0;
    win.ignoresMouseEvents = YES;   /* the window server's routing only: sendEvent: still delivers */
    win.colorSpace = [NSColorSpace sRGBColorSpace];   /* as the view's image: its pixels then come back unconverted */
    [win orderBack:nil];
    NSView *content = win.contentView;
    target_t t = find_radio(pl, so_path);
    xy_target_t xts[MAX_XY];
    int nxy = find_xy(so_path, xts), xy_whole = 0, xy_closed = -1;
    const xy_target_t *last_xy = nxy ? &xts[nxy - 1] : NULL;   /* removed() mid-touch: on the last (Revoke's Lever) */
    double radio_was = t.p >= 0 ? pl->e->getParamNormalized(pl->ctrl, (uint32_t)t.p) : 0;   /* restored after the click */
    push_t pushed;   /* the pictures the plugin sets itself (test_pushed) */
    int npushed = push_items(so_path, &pushed), push_found = 0, push_shown = 0, push_ms = 0, push_back = 0;
    fake_handler_t fh = FH_NEW;
    pl->e->setComponentHandler(pl->ctrl, (IComponentHandler *)&fh);
    int rounds = 0, follow_ms = -1, clicked = 0, dragged = -1, snap_largest = -1, resized = 0;
    long snap_off = -1, snap_w = 0, snap_h = 0, small_off = -1, small_w = 0, small_h = 0, big_off = -1;
    double lit = -1, backing = win.backingScaleFactor, drag_from = 0, drag_to = 0, click_set = -1, wheel_line = -1, wheel_px = -1;
    for (; rounds < 20; rounds++) @autoreleasepool {
        void *view = pl->e->createView(pl->ctrl, "editor");
        const PlugViewVtbl *v = VT(PlugViewVtbl, view);
        fake_frame_t f = { &fr_vtbl, &rl_vtbl, NULL, NULL, -1, 1 };
        CHECK(v->setFrame(view, &f.frame) == kResultOk, "editor (Cocoa): setFrame");
        if (v->attached(view, (__bridge void *)content, "NSView") != kResultOk) {
            CHECK(0, "editor (Cocoa): attached failed in round %d", rounds + 1);
            v->release(view);
            break;
        }
        NSView *child = content.subviews.count == 1 ? content.subviews[0] : nil;
        CHECK(child && NSEqualSizes(child.frame.size, NSMakeSize(r.right, r.bottom)),
              "editor (Cocoa): %lu child views (want 1, %dx%d)", (unsigned long)content.subviews.count, r.right, r.bottom);
        turns(5);
        if (!rounds && child) {   /* drawRect: fills black and then draws the page; a page that is all black was not drawn */
            NSBitmapImageRep *rep = grab(child);
            long on = 0, all = 0;
            for (NSInteger y = 0; y < rep.pixelsHigh; y += 8)
                for (NSInteger x = 0; x < rep.pixelsWide; x += 8) {
                    NSUInteger px[4] = {0};
                    [rep getPixel:px atX:x y:y];
                    all++;
                    on += px[0] || px[1] || px[2];
                }
            lit = all ? 100.0 * on / all : 0;
            CHECK(lit > 1, "editor (Cocoa): the view drew no page (%.1f %% of %ldx%ld pixels not black)", lit,
                  (long)rep.pixelsWide, (long)rep.pixelsHigh);
            /* Drawn at the backing scale: the view's pixels are the page rendered at that scale, not the 1x page scaled
             * up (that differs at every edge of text and art). A little room for CoreGraphics' rounding. */
            snap_off = against_snapshot(rep, pl, (snap_fn)dlsym(so, "mpc_vst3_snapshot"), backing, SNAP_TOL, &snap_largest, &snap_w, &snap_h);
            CHECK(snap_off >= 0 && snap_off <= snap_w * snap_h / 10000, "editor (Cocoa): at backing scale %g the view's "
                  "%ldx%ld pixels are not page 1 rendered at that scale (%ld pixels differ by more than %d, largest %d; "
                  "want at most 0.01 %%)", backing, snap_w, snap_h, snap_off, SNAP_TOL, snap_largest);
            /* The ticks: a value on the page, changed through process(), must show up within a few of them (33 ms each)
             * with nothing else happening; then it is set back. */
            if (t.vp >= 0 && setup(pl, 44100)) {
                double was = pl->e->getParamNormalized(pl->ctrl, (uint32_t)t.vp);
                set_via_process(pl, t.vp, was < 0.5 ? 1 : 0);
                long d = 0;
                for (follow_ms = 0; follow_ms < 500 && !d; follow_ms += 10) { turns(1); d = differ(rep, grab(child)); }
                CHECK(d > 0, "editor (Cocoa): parameter %d changed through process() but the view still shows the old "
                      "value after %d ms (%ld pixels differ)", t.vp, follow_ms, d);
                if (d <= 0) follow_ms = -2;
                set_via_process(pl, t.vp, was);
                turns(10);
                CHECK(differ(rep, grab(child)) == 0, "editor (Cocoa): parameter %d set back, but the view did not "
                      "return to the first page's pixels", t.vp);
                teardown(pl);
            } else CHECK(t.vp < 0, "editor (Cocoa): setup");
            /* A picture the plugin sets itself: a note held makes the plugin set its value and report it (push_find).
             * Within a few ticks the view must redraw it, in its own bounds; once the note is let go and the value is
             * back, so must the picture be. */
            if (npushed && setup(pl, 44100)) {
                for (int first = 0; ; first = pushed.note + 1) {
                    NSBitmapImageRep *before = grab(child);
                    if (!push_find(pl, &pushed, first)) break;
                    push_found++;
                    long d = 0;
                    int ms = 0;
                    for (; ms < 500 && !d; ms += 10) {
                        turns(1);
                        d = differ_in(before, grab(child), backing, pushed.x0, pushed.y0, pushed.x1, pushed.y1);
                    }
                    CHECK(d > 0, "editor (Cocoa): note %d made the plugin set parameter %d from %g to %g and report it, "
                          "but after %d ms its pictures (%d,%d-%d,%d) still show the old value", pushed.note, pushed.param,
                          pushed.from, pushed.to, ms, pushed.x0, pushed.y0, pushed.x1, pushed.y1);
                    if (d > 0) { push_shown++; if (ms > push_ms) push_ms = ms; }
                    push_end(pl, &pushed);
                    turns(10);
                    if (fabs(pl->e->getParamNormalized(pl->ctrl, (uint32_t)pushed.param) - pushed.from) < 1e-9) {
                        d = differ_in(before, grab(child), backing, pushed.x0, pushed.y0, pushed.x1, pushed.y1);
                        CHECK(d == 0, "editor (Cocoa): parameter %d is back at %g after note %d's release, but %ld pixels "
                              "of its pictures still differ", pushed.param, pushed.from, pushed.note, d);
                        push_back += d == 0;
                    }
                }
                teardown(pl);
            } else CHECK(!npushed, "editor (Cocoa): setup");
            /* A drag on the first knob, 60 skin pixels towards the far end of its range (DRAG_PX is 300 for a whole one):
             * begin, a perform per step that moves it, end. */
            if (t.dp >= 0) {
                drag_from = pl->e->getParamNormalized(pl->ctrl, (uint32_t)t.dp);
                int dir = drag_from < 0.5 ? -1 : 1;   /* up raises the value */
                fh = FH_NEW;
                mouse(win, NSEventTypeLeftMouseDown, t.dx, t.dy + 44);
                for (int k = 1; k <= 6; k++) mouse(win, NSEventTypeLeftMouseDragged, t.dx, t.dy + 44 + dir * 10 * k);
                mouse(win, NSEventTypeLeftMouseUp, t.dx, t.dy + 44 + dir * 60);
                dragged = fh.edits;
                drag_to = fh.value;
                CHECK(fh.begins == 1 && fh.ends == 1 && fh.edits >= 2 && fh.id == (uint32_t)t.dp
                      && (drag_to - drag_from) * -dir >= 0.1 && (drag_to - drag_from) * -dir <= 0.25,
                      "editor (Cocoa): a 60 px drag on parameter %d (at %g) gave %d begin / %d perform / %d end on %u, "
                      "ending at %g (want 1 / 2 or more / 1, about 0.2 %s)", t.dp, drag_from, fh.begins, fh.edits, fh.ends,
                      fh.id, drag_to, dir < 0 ? "higher" : "lower");
                turns(2);
                /* The wheel on the same knob (the engine still has drag_from: the fake handler keeps the drag's edits):
                 * a mouse wheel notch is one step, one whole edit; a trackpad's 6 points are not a notch yet, and 6 more
                 * make one (PT_PER_NOTCH 10), the same step again. */
                ParameterInfo pi;
                int steps = pl->e->getParameterInfo(pl->ctrl, t.dp, &pi) == kResultOk && pi.id == (uint32_t)t.dp ? pi.stepCount : -1;
                double want = fmin(1, fmax(0, drag_from - dir * (steps > 0 ? 1.0 / steps : 0.01)));
                fh = FH_NEW;
                scroll(win, 0, -dir, t.dx, t.dy + 44);
                wheel_line = fh.value;
                CHECK(fh.begins == 1 && fh.edits == 1 && fh.ends == 1 && fh.id == (uint32_t)t.dp && fabs(wheel_line - want) < 1e-6,
                      "editor (Cocoa): a wheel notch on parameter %d (at %g, %d steps) gave %d begin / %d perform / %d end "
                      "on %u = %g (want 1/1/1 = %g)", t.dp, drag_from, steps, fh.begins, fh.edits, fh.ends, fh.id, wheel_line, want);
                fh = FH_NEW;
                scroll(win, 1, -dir * 6, t.dx, t.dy + 44);
                int early = fh.edits;
                scroll(win, 1, -dir * 6, t.dx, t.dy + 44);
                wheel_px = fh.value;
                CHECK(!early && fh.begins == 1 && fh.edits == 1 && fh.ends == 1 && fabs(wheel_px - want) < 1e-6,
                      "editor (Cocoa): 6 + 6 trackpad points on parameter %d gave %d edits after the first 6 and then %d "
                      "begin / %d perform / %d end = %g (want 0, then 1/1/1 = %g)", t.dp, early, fh.begins, fh.edits,
                      fh.ends, wheel_px, want);
                turns(2);
            }
            /* The XYPad: a press, two drags (the second out of the pad) and the release, as MPC writes them */
            for (int i = 0; i < nxy; i++) {
                const xy_target_t *xt = &xts[i];
                fh = FH_NEW;
                mouse(win, NSEventTypeLeftMouseDown, xt->pt[0][0], xt->pt[0][1] + 44);
                for (int k = 1; k < 3; k++) mouse(win, NSEventTypeLeftMouseDragged, xt->pt[k][0], xt->pt[k][1] + 44);
                mouse(win, NSEventTypeLeftMouseUp, xt->pt[2][0], xt->pt[2][1] + 44);
                xy_whole += xy_check("editor (Cocoa)", "a press, two drags and a release", &fh, xt, 1);
                turns(2);
            }
        }
        /* Every other round the view is resized to 3/4 before the click, which then lands at 3/4 of the skin's
         * coordinates. In round 2 the view must show the page at the new size at once, with no tick in between (drawn at
         * 3/4 × the backing scale, so it matches the snapshot at that scale), and again after growing back to full size. */
        double k = 1;
        if (rounds % 2 && child) {
            int largest = -1;
            k = resize_view(win, view, v, &r, r.right * 3 / 4);
            CHECK(NSEqualSizes(child.frame.size, content.bounds.size), "editor (Cocoa): after onSize the view is %gx%g, "
                  "not %gx%g", child.frame.size.width, child.frame.size.height, content.bounds.size.width, content.bounds.size.height);
            if (rounds == 1) {
                snap_fn snap = (snap_fn)dlsym(so, "mpc_vst3_snapshot");
                small_off = against_snapshot(grab(child), pl, snap, backing * k, SNAP_TOL, &largest, &small_w, &small_h);
                CHECK(small_off >= 0 && small_off <= small_w * small_h / 10000, "editor (Cocoa): resized to %g, the view's "
                      "%ldx%ld pixels are not page 1 at %g × %g (%ld pixels differ by more than %d, largest %d)", k, small_w,
                      small_h, k, backing, small_off, SNAP_TOL, largest);
                long bw, bh;
                resize_view(win, view, v, &r, r.right);
                big_off = against_snapshot(grab(child), pl, snap, backing, SNAP_TOL, &largest, &bw, &bh);
                CHECK(big_off >= 0 && big_off <= bw * bh / 10000, "editor (Cocoa): back at full size, the view's %ldx%ld "
                      "pixels are not page 1 (%ld pixels differ by more than %d, largest %d)", bw, bh, big_off, SNAP_TOL, largest);
                k = resize_view(win, view, v, &r, r.right * 3 / 4);
            }
            resized++;
            turns(2);
        }
        if (t.p >= 0) {   /* the page's tab, then the button: one whole edit, through the host */
            fh = FH_NEW;
            click(win, (t.tab + 0.5) * r.right / t.tabs * k, 22 * k);
            click(win, t.x * k, (t.y + 44) * k);
            int ok = fh.begins == 1 && fh.edits == 1 && fh.ends == 1 && fh.id == (uint32_t)t.p && fabs(fh.value - t.want) < 1e-6;
            CHECK(ok, "editor (Cocoa): in round %d the click reached the host as %d begin / %d perform / %d end on %u = %g "
                  "(want 1/1/1 on %d = %g)", rounds + 1, fh.begins, fh.edits, fh.ends, fh.id, fh.value, t.p, t.want);
            clicked += ok;
            if (!rounds && ok && setup(pl, 44100)) {   /* the host sends the edit back in process(), as a DAW does */
                set_via_process(pl, t.p, fh.value);
                click_set = pl->e->getParamNormalized(pl->ctrl, (uint32_t)t.p);
                CHECK(fabs(click_set - t.want) < 1e-6, "editor (Cocoa): a click on parameter %d's option left it at %g, "
                      "not %g", t.p, click_set, t.want);
                set_via_process(pl, t.p, radio_was);
                teardown(pl);
            }
        }
        turns(2);
        int mid_touch = !rounds && last_xy && child;   /* the view removed mid-touch: the touch ends as at a release */
        if (mid_touch) {
            fh = FH_NEW;
            mouse(win, NSEventTypeLeftMouseDown, last_xy->pt[0][0], last_xy->pt[0][1] + 44);
        }
        CHECK(v->removed(view) == kResultOk, "editor (Cocoa): removed");
        if (mid_touch) xy_closed = xy_check("editor (Cocoa)", "a press and then removed()", &fh, last_xy, 0);
        CHECK(content.subviews.count == 0, "editor (Cocoa): its view outlived removed() in round %d", rounds + 1);
        CHECK(v->release(view) == 0, "editor (Cocoa): view still referenced after release in round %d", rounds + 1);
        [win setContentSize:NSMakeSize(r.right, r.bottom)];   /* a new view opens at the skin's size */
    }
    pl->e->setComponentHandler(pl->ctrl, NULL);
    [win close];
    printf("editor (Cocoa): %d rounds of attached/removed, page drawn (%.0f %% not black) at backing scale %g "
           "(%ldx%ld, %ld pixels off the snapshot by more than %d, largest %d)", rounds, lit, backing, snap_w, snap_h,
           snap_off, SNAP_TOL, snap_largest);
    if (follow_ms >= 0) printf(", parameter %d changed through process() shown within %d ms", t.vp, follow_ms);
    else if (follow_ms == -2) printf(", parameter %d changed through process() not shown", t.vp);
    else printf(", no value readout on page 1");
    if (push_found)
        printf(", the pictures of %d of %d parameters the plugin set from a note redrew within %d ms (%d went back with "
               "the value)", push_shown, push_found, push_ms, push_back);
    else printf(npushed ? ", no note made the plugin set a picture's value" : ", no picture the plugin sets on page 1");
    if (dragged >= 0) printf(", a drag moved parameter %d from %g to %g in %d edits, a wheel notch to %g, 12 trackpad points "
                             "to %g", t.dp, drag_from, drag_to, dragged, wheel_line, wheel_px);
    else printf(", no knob on page 1");
    printf(", resized to 3/4 in %d rounds (%ldx%ld: %ld pixels off; back at full size: %ld)", resized, small_w, small_h,
           small_off, big_off);
    for (int i = 0; i < nxy; i++) printf("%s%d", i ? "/" : ", the XYPads with Down ", xts[i].down);
    if (nxy) printf(" wrote MPC's order for a press, drags and release in %d of %d, and %s for a press and removed() on %d",
                    xy_whole, nxy, xy_closed > 0 ? "did" : "did NOT", last_xy->down);
    else printf(", no XYPad on page 1");
    if (t.p >= 0) printf(", a click on page %d reached the host in %d of %d rounds and set parameter %d to %g\n", t.tab + 1,
                         clicked, rounds, t.p, click_set);
    else printf(", no radio button to click\n");
    }
}
#endif

static void test_editor(plug_t *pl, void *so, const char *shots) {
    void *view = pl->e->createView(pl->ctrl, "editor");
    if (!view) { printf("editor: none\n"); return; }
    const PlugViewVtbl *v = VT(PlugViewVtbl, view);
#ifdef __APPLE__   /* the Cocoa layer: NSView only, and only with a parent view */
    CHECK(v->isPlatformTypeSupported(view, "NSView") == kResultOk, "editor: NSView not supported");
    CHECK(v->attached(view, NULL, "NSView") != kResultOk, "editor: attached to a null NSView");
    CHECK(v->isPlatformTypeSupported(view, "X11EmbedWindowID") != kResultOk, "editor: claims X11EmbedWindowID on macOS");
#else
    CHECK(v->isPlatformTypeSupported(view, "X11EmbedWindowID") == kResultOk, "editor: X11EmbedWindowID not supported");
#endif
    CHECK(v->isPlatformTypeSupported(view, "HWND") != kResultOk, "editor: claims HWND");
    ViewRect r = {0, 0, 0, 0};
    CHECK(v->getSize(view, &r) == kResultOk && r.right > 0 && r.bottom > 0, "editor: getSize");
    ViewRect half = {0, 0, r.right / 2, r.bottom};
    CHECK(v->checkSizeConstraint(view, &half) == kResultOk && labs((long)half.bottom * r.right - (long)r.bottom * half.right) <= r.right,
          "editor: checkSizeConstraint does not keep the shape (%dx%d for %dx%d)", half.right, half.bottom, r.right, r.bottom);
    printf("editor: %dx%d\n", r.right, r.bottom);
    CHECK(v->release(view) == 0, "editor: view still referenced after release");
    snap_fn snap = (snap_fn)dlsym(so, "mpc_vst3_snapshot");
    if (!shots || !snap) return;
    char path[1024];
    int n = 0;
    for (; n < 64; n++) {
        snprintf(path, sizeof path, "%s/page%d.png", shots, n + 1);
        if (!snap(pl->comp, n, 1, path)) break;
    }
    CHECK(n > 0, "editor: no page drawn to %s (does the folder exist?)", shots);
    printf("editor: %d pages drawn to %s\n", n, shots);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s plugin.so [--passthrough]\n", argv[0]); return 2; }
    int passthrough = 0;
    const char *shots = NULL;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--passthrough")) passthrough = 1;
        else if (!strcmp(argv[i], "--shots") && i + 1 < argc) shots = argv[++i];
    }
#ifdef _WIN32   /* Windows bundles export InitDll/ExitDll instead of ModuleEntry/ModuleExit */
    const char *entry_name = "InitDll", *leave_name = "ExitDll";
    void *h = (void *)LoadLibraryA(argv[1]);
    if (!h) { printf("FAIL: LoadLibrary %s: error %lu\n", argv[1], GetLastError()); return 1; }
    int (*entry)(void *) = (int (*)(void *))dlsym(h, entry_name);   /* takes no argument; ignores the one passed */
    int (*leave)(void) = (int (*)(void))dlsym(h, leave_name);
#else
    void *h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!h) { printf("FAIL: dlopen: %s\n", dlerror()); return 1; }
#ifdef __APPLE__   /* macOS bundles export bundleEntry/bundleExit; the argument would be the CFBundleRef */
    const char *entry_name = "bundleEntry", *leave_name = "bundleExit";
#else
    const char *entry_name = "ModuleEntry", *leave_name = "ModuleExit";
#endif
    int (*entry)(void *) = (int (*)(void *))dlsym(h, entry_name);
    int (*leave)(void) = (int (*)(void))dlsym(h, leave_name);
#endif
    void *(*get_factory)(void) = (void *(*)(void))dlsym(h, "GetPluginFactory");
    if (!entry || !leave || !get_factory) { printf("FAIL: missing %s/%s/GetPluginFactory\n", entry_name, leave_name); return 1; }
    CHECK(entry(h), "%s", entry_name);
    g_factory = get_factory();
    const FactoryVtbl *f = VT(FactoryVtbl, g_factory);
    void *f2 = NULL;
    CHECK(f->queryInterface(g_factory, iid_IPluginFactory2, &f2) == kResultOk, "no IPluginFactory2");
    CHECK(f->countClasses(g_factory) == 1, "class count %d", f->countClasses(g_factory));
    PClassInfo2 ci;
    CHECK(f->getClassInfo2(g_factory, 0, &ci) == kResultOk, "getClassInfo2");
    memcpy(g_cid, ci.cid, 16);
    g_effect = !strncmp(ci.subCategories, "Fx", 2);
    printf("class: %s (%s) by %s, version %s\n", ci.name, ci.subCategories, ci.vendor, ci.version);

    plug_t pl;
    if (!plug_new(&pl)) { printf("FAIL: could not create an instance with all three interfaces\n"); return 1; }
    TUID ccid;
    CHECK(pl.c->getControllerClassId(pl.comp, ccid) != kResultOk, "getControllerClassId names a separate controller");
    CHECK(pl.c->getBusCount(pl.comp, kEvent, kInput) == 1, "no MIDI input bus");
    test_params(&pl);
    test_audio(&pl, 44100, passthrough);
    test_audio(&pl, 48000, passthrough);
    test_audio(&pl, 96000, passthrough);
    test_programs(&pl);
    test_midi_cc(&pl);
    test_state(&pl);
    test_editor(&pl, h, shots);
#if defined(HOST_X11) || defined(HOST_COCOA)
    {   /* an editor: its pictures follow what the plugin sets */
        void *pv = pl.e->createView(pl.ctrl, "editor");
        if (pv) { VT(PlugViewVtbl, pv)->release(pv); test_pushed(&pl, h, argv[1], shots); }
    }
#endif
#ifdef HOST_X11
    void *probe = pl.e->createView(pl.ctrl, "editor");   /* is there an editor? */
    if (probe) { VT(PlugViewVtbl, probe)->release(probe); test_window(&pl, argv[1]); }
#endif
#ifdef HOST_COCOA
    void *probe = pl.e->createView(pl.ctrl, "editor");   /* is there an editor? */
    if (probe) { VT(PlugViewVtbl, probe)->release(probe); test_cocoa(&pl, h, argv[1]); }
#endif
    plug_free(&pl);
    CHECK(leave(), "%s", leave_name);
    (void)h;   /* not dlclose()d: LeakSanitizer can then name the plugin's frames */
    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
