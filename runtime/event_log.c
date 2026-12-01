// The cutscene log (patch set evlog, XC3_EVENT_LOG=1; recomp/patches-upd.txt explains the sites): one line per thing an
// in-engine event does, with the time it happened, so two runs (30 fps and uncapped) can be lined up and the first
// thing that happened at a different time found.
//
//   evlog <event clock> <event time> <what>
//
// The event clock is --event-theater's (event_theater.c event_theater_clock_us, -1 outside it); the event time is the
// event's own (the frame block's +0x10). Lines:
//   event <obj> begin / end, tracks <n>      an event of the chain starts or stops updating; at the start every track
//   track <obj> #<i> type <vtable>           is listed with its type (the vtable as a main offset)
//   segment begin <frame> len <frames>       the player follows a synced stretch (event_sync_step, player +0x158/+0x15c)
//   segment end
//   jump +<s> (step <s>)                     the event's time moved more than 1.5 steps in one update
//   hold since <clock> / hold ends after <s>  the event's time stood still for more than 0.25 s (end: over 0.05 s)
//   pace wall <s> (clock <s>, ahead <s>)     every 2 s of the clock: wall time against it (a stall of the game thread)
//   clip begin/end #<i> id <id> <a>-<b>      an effect track's active entry (frames a to b), track +0x88/+0x288
//   <type label> #<i> key frame <f> / flag <v>  the field watch_track follows for that track type (watched[])
//   camera #<i> shot <n> at (x y z)          a camera track (type main+0x1ab2f28) cuts to its next shot (+0x17c, +0x60)
//   sound post <name> (object <id>)          Wwise PostEvent by name (cues ev..._0010, props' loops, ambience)
//   line end <name>                          the event sound track ends a voiced line (the talk layer stops after it)
//   sound prepare <name>                     a cue prepared ahead of its post
//   motion <char> layer <l> weight <w>       a character's motion layer set (6: talking, 0: body)
//   actor action handle <h>                  an event actor action (main+0x4189e0)
//   movie key <i> '<name>' at <t> ...        a key the movie track found (main+0x3d1e38), with its movie's state
//   subtitle <id>: <text>                    a line of the event's text shown (main+0x3f5564)
#include <stdarg.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cfg.h"
#include "dispatch.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"

#define TRACKS_HOOK 0xfb0   // @call:fb0, main+0x3edeec: ldr x23, [x19, #0xe0] in the event update's track pass
#define STEP_HOOK 0xfb8     // @call:fb8, main+0x33553c: bl event_sync_step
#define SYNC_STEP 0x338234
#define VT_EFFECT 0x1ab35b8 // event effect track (event_fx_track_update main+0x3cd174)
#define VT_KEYED 0x1ab2f28  // the camera track: shot index at +0x17c, a position at +0x60 (two tracks: eye and target?)
// Track types followed by one field (watch_track): the field, a label, whether it is a flag rather than a key's frame.
static const struct { uint64_t vt; uint32_t off; const char *label; int flag; } watched[] = {
    {0x1ab37c8, 0x64, "render override", 0},    // the three types that call render_override_owner and area_setup
    {0x1ab3878, 0x124, "render override b", 0},
    {0x1ab39d8, 0x2a4, "render override c", 0},
    {0x1ab3718, 0x60, "world state", 0},        // calls world_state
    {0x1ab3298, 0x6a0, "map objects", 0},       // EVT_MAP_OBJ; an entry's last frame (its first at +0x69c)
    {0x1ab3088, 0x98, "type 0x1ab3088", 0},     // an index at +0x90
    {0x1ab3388, 0x254, "type 0x1ab3388", 1},    // flickers, with 0x1ab3438
    {0x1ab3438, 0x54, "type 0x1ab3438", 1},
};
#define MAX_EVENTS 8
#define MAX_TRACKS 160

typedef struct {
    uint64_t track, vt;
    int32_t key;
    uint32_t nclip;
    uint8_t clip[16][32];
} TrackState;

typedef struct {
    uint64_t obj, last_seen;
    int ntracks;
    TrackState t[MAX_TRACKS];
} EventState;

static EventState evs[MAX_EVENTS];
static uint64_t pass;   // track passes so far: an event not seen for a while has ended
static int on = -1;
static float last_time = -1;

static int enabled(void) {
    if (on < 0) on = cfg_get("XC3_EVENT_LOG") && strcmp(cfg_get("XC3_EVENT_LOG"), "0");
    return on;
}

// Every read of guest memory in the track log goes through rd: the log follows pointers inside the event's data
// (resource, data elements, names), and a stale pointer inside the guest's heap range can name a page the guest gave
// back (decommitted), which faults the host. An unreadable range reads as zeros and the first few are logged with their
// address and length, so the next one leaves its data.
static int rd(uint64_t a, void *out, size_t n) {
    if (plat_mem_readable(a, n)) {
        memcpy(out, (const void *)(uintptr_t)a, n);
        return 1;
    }
    static _Atomic int bad;
    if (atomic_fetch_add_explicit(&bad, 1, memory_order_relaxed) < 16)
        rt_log("evlog: unreadable guest memory %#llx+%zu (read as zeros)", (unsigned long long)a, n);
    memset(out, 0, n);
    return 0;
}
static uint64_t q(uint64_t a) { uint64_t v; rd(a, &v, 8); return v; }
static uint32_t w(uint64_t a) { uint32_t v; rd(a, &v, 4); return v; }
static float f(uint64_t a) { float v; rd(a, &v, 4); return v; }
static uint8_t b8(uint64_t a) { uint8_t v; rd(a, &v, 1); return v; }
static uint64_t moff(uint64_t a) { return a >= MOD_MAIN_BASE ? a - MOD_MAIN_BASE : a; }

static int heap(uint64_t a) { return a >= 0x300000000ull && a < 0x600000000ull; }

// The first run of at least 4 identifier characters (letters, digits, _) starting with a letter in n bytes at a (an
// inline name in the event data), or "". With a prefix, the first run that contains it, from the prefix on.
static int ident(uint8_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

static void inline_name(uint64_t a, size_t n, char *out, size_t cap, const char *prefix) {
    out[0] = 0;
    if (!heap(a) || n > 0x100) return;
    uint8_t p[0x100 + 1];
    rd(a, p, n);   // the window is copied: its page may be gone
    p[n] = 0;
    for (size_t i = 0; i < n; i++) {
        size_t j = i;
        while (j < n && ident(p[j])) j++;
        size_t from = i;
        if (prefix) {
            size_t pl = strlen(prefix);
            while (from + pl <= j && strncmp((const char *)p + from, prefix, pl)) from++;
            if (from + pl > j) from = j;
        }
        int letter = from < j && ((p[from] >= 'a' && p[from] <= 'z') || (p[from] >= 'A' && p[from] <= 'Z'));
        if (j - from >= 4 && letter) {
            size_t len = j - from < cap - 1 ? j - from : cap - 1;
            memcpy(out, p + from, len);
            out[len] = 0;
            return;
        }
        i = j;
    }
}

// The event's data root ([[ev+0xc8]+0x10], the resource cached while ev+0xd0 is set) and its vector of every track's
// data element at +0x30 (begin, end); an element's id at +0x10 is its track's +0x50.
static uint64_t data_root(uint64_t ev) {
    if (!b8(ev + 0xd0)) return 0;
    uint64_t res = q(ev + 0xc8);
    return heap(res) && heap(q(res + 0x10)) ? q(res + 0x10) : 0;
}

// The name of an event object (ev01020100, ev04140100): the event resource's own name, else the one inline in the event's
// data. Empty when neither is there. Also used by event_theater.c for the conditions line.
void event_log_event_name(uint64_t ev, char *out, size_t cap) {
    out[0] = 0;
    uint64_t root = data_root(ev);
    if (b8(ev + 0xd0) && heap(q(ev + 0xc8)))   // the event resource's name (+0x60)
        inline_name(q(ev + 0xc8) + 0x60, 0x20, out, cap, NULL);
    if (root && !out[0]) {   // the event's own name sits inline in one of the per-type elements (ev01020100)
        uint64_t b = q(root + 0x30), en = q(root + 0x38);
        for (uint64_t p = b; heap(b) && p < en && p - b < 8 * 1024 && !out[0]; p += 8)
            inline_name(q(p), 0x100, out, cap, "ev");
    }
}

static uint64_t data_element(uint64_t root, uint64_t id) {
    if (!root) return 0;
    uint64_t b = q(root + 0x30), e = q(root + 0x38);
    if (!heap(b) || e < b || e - b > 8 * 1024) return 0;
    for (uint64_t p = b; p < e; p += 8) {
        uint64_t el = q(p);
        if (heap(el) && q(el + 0x10) == id) return el;
    }
    return 0;
}

static void line(float etime, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void line(float etime, const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    rt_log("evlog %9.4f %9.4f %s", event_theater_clock_us() / 1e6, etime, buf);
}

// An effect track entry: id at +0, its first and last frame at +0x14 and +0x18; the rest changes while it plays.
static int same_clip(const uint8_t *a, const uint8_t *b) { return !memcmp(a, b, 4) && !memcmp(a + 0x14, b + 0x14, 8); }

static void watch_track(TrackState *s, int i, float et, int first) {
    uint64_t t = s->track;
    if (s->vt == VT_EFFECT) {
        uint64_t n = q(t + 0x288);
        if (n > 16) n = 16;
        uint8_t now[16][32];
        for (uint64_t k = 0; k < n; k++) rd(t + 0x88 + 32 * k, now[k], 32);
        for (uint64_t k = 0; k < n; k++) {   // entries now active that were not
            int had = 0;
            for (uint32_t j = 0; j < s->nclip && !had; j++) had = same_clip(s->clip[j], now[k]);
            if (!had && !first) {
                uint32_t id, a, b;
                memcpy(&id, now[k], 4), memcpy(&a, now[k] + 0x14, 4), memcpy(&b, now[k] + 0x18, 4);
                line(et, "clip begin #%d id %#x frames %u-%u", i, id, a, b);
            }
        }
        for (uint32_t j = 0; j < s->nclip; j++) {   // entries no longer active
            int has = 0;
            for (uint64_t k = 0; k < n && !has; k++) has = same_clip(s->clip[j], now[k]);
            if (!has) {
                uint32_t id, a, b;
                memcpy(&id, s->clip[j], 4), memcpy(&a, s->clip[j] + 0x14, 4), memcpy(&b, s->clip[j] + 0x18, 4);
                line(et, "clip end #%d id %#x frames %u-%u", i, id, a, b);
            }
        }
        s->nclip = (uint32_t)n;
        memcpy(s->clip, now, sizeof now[0] * n);
    } else if (s->vt == VT_KEYED) {
        int32_t k = (int32_t)w(t + 0x17c);
        if (!first && k != s->key)
            line(et, "camera #%d shot %d at (%.2f %.2f %.2f)", i, k, f(t + 0x60), f(t + 0x64), f(t + 0x68));
        s->key = k;
    } else {
        // Other track types: one int32 field each that holds the active key's first frame (-1 or 0 while none is) or
        // an on/off flag, found by sampling every track of Event Theater scenario 41 for 40 s (notes: trackfields).
        for (size_t j = 0; j < sizeof watched / sizeof watched[0]; j++) {
            if (s->vt != watched[j].vt) continue;
            int32_t k = (int32_t)w(t + watched[j].off);
            if (!first && k != s->key) line(et, "%s #%d %s %d", watched[j].label, i, watched[j].flag ? "flag" : "key frame", k);
            s->key = k;
            break;
        }
    }
}

// Replaces ldr x23, [x19, #0xe0] (main+0x3edeec): x19 the event object, its track list at +0xd8 (head) / +0xe0.
static void tracks_pass(Cpu *c) {
    uint64_t ev = c->x[19];
    c->x[23] = q(ev + 0xe0);
    if (!enabled()) return;
    pass++;
    float et = last_time;
    EventState *e = NULL, *free_entry = NULL;
    for (int i = 0; i < MAX_EVENTS; i++) {
        if (evs[i].obj == ev) e = &evs[i];
        // Not passed for 120 passes: ended. The count is the log's own, so the title's event, which stops before the
        // clock starts, is reported 119 event frames in, whatever the frame rate.
        else if (evs[i].obj && pass - evs[i].last_seen > 120) {
            line(et, "event %#llx end", (unsigned long long)evs[i].obj);
            evs[i].obj = 0;
        }
        if (!evs[i].obj && !free_entry) free_entry = &evs[i];
    }
    int first = 0;
    if (!e) {
        if (!free_entry) return;
        e = free_entry;
        memset(e, 0, sizeof *e);
        e->obj = ev;
        first = 1;
        uint64_t head = ev + 0xd8, node = q(ev + 0xe0);
        while (node && node != head && e->ntracks < MAX_TRACKS) {
            TrackState *s = &e->t[e->ntracks++];
            s->track = q(node + 0x10);
            s->vt = moff(q(s->track));
            s->key = -2;
            node = q(node + 8);
        }
        uint64_t root = data_root(ev);
        char evname[32] = "";
        event_log_event_name(ev, evname, sizeof evname);
        line(et, "event %#llx begin %s, tracks %d", (unsigned long long)ev, evname[0] ? evname : "?", e->ntracks);
        event_theater_part_begin(evname[0] ? evname : "?");   // the running event time of XC3_SHOTS=v
        for (int i = 0; i < e->ntracks; i++) {
            char nm[40] = "";
            uint64_t el = data_element(root, q(e->t[i].track + 0x50));
            if (el) inline_name(el + 0x60, 0x40, nm, sizeof nm, NULL);
            line(et, "track %#llx #%d type %#llx%s%s", (unsigned long long)ev, i, (unsigned long long)e->t[i].vt,
                 nm[0] ? " " : "", nm);
        }
    }
    e->last_seen = pass;
    for (int i = 0; i < e->ntracks; i++) watch_track(&e->t[i], i, et, first);
}

// Replaces bl event_sync_step (main+0x33553c): x0 the player, x1 the frame block (time at +0x10).
static void sync_step(Cpu *c) {
    static GuestFn fn;
    if (!fn && !(fn = rt_dispatch_lookup(MOD_MAIN_BASE + SYNC_STEP))) rt_fatal("evlog: no function at main+%#x", SYNC_STEP);
    uint64_t player = c->x[0], blk = c->x[1];
    float t0 = f(blk + 0x10), step = f(player + 0x58);
    fn(c);
    float t1 = f(blk + 0x10);
    event_theater_part_time(player, t1);   // the running event time of XC3_SHOTS=v (event_theater.c)
    if (!enabled()) return;
    static int32_t seg = -1;
    static int held;
    int32_t s1 = (int32_t)w(player + 0x158);
    last_time = t1;
    if (s1 != seg) {
        if (s1 >= 0) line(t1, "segment begin %d len %d (time %.4f -> %.4f)", s1, (int32_t)w(player + 0x15c), t0, t1);
        else line(t1, "segment end (time %.4f -> %.4f)", t0, t1);
        seg = s1;
    }
    float d = t1 - t0;
    // The wall time against the clock and the event's time, every 2 s of the clock while the clock runs: a synced event
    // follows the sound, which plays in wall time, while the clock counts the steps the game took.
    static uint64_t wall0;
    static int64_t pace_at = -1;
    int64_t pnow = event_theater_clock_us();
    if (pnow >= 0) {
        uint64_t wnow = plat_now_ns();
        if (!wall0) wall0 = wnow - (uint64_t)pnow * 1000;
        if (pace_at < 0 || pnow - pace_at >= 2000000) {
            pace_at = pnow;
            line(t1, "pace wall %.3f (clock %.3f, ahead %+.3f)", (wnow - wall0) / 1e9, pnow / 1e6,
                 (wnow - wall0) / 1e9 - pnow / 1e6);
        }
    }
    // A jump: the time moved more than 1.5 steps in one update. Sound-synced events move in 21 ms steps, which at a high
    // frame rate is a jump every few updates, so after a logged jump the next ones within 0.5 s of the event clock are
    // counted, and logged as one line when they stop.
    static int64_t jump_at = -1;
    static int jumps;
    static float jump_sum;
    int64_t jnow = event_theater_clock_us();
    if (step > 0 && d > step * 1.5f + 1e-4f) {
        if (jump_at >= 0 && jnow - jump_at < 500000) jumps++, jump_sum += d - step;
        else line(t1, "jump %+.4f (step %.4f)", d, step);
        jump_at = jnow;
    } else if (jumps && jnow - jump_at >= 500000) {
        line(t1, "jumps: %d more, %+.4f s beyond the steps", jumps, jump_sum);
        jumps = 0, jump_sum = 0;
    }
    // A hold: the time did not move while the step was not 0. Sound-synced events hold for a frame or two all the time
    // (their time follows the sound's position in 1024-sample steps), so a hold is logged once it has lasted 0.25 s of
    // the event clock, and its end only if it lasted more than 0.05 s.
    static int64_t hold_from;
    static int reported;
    int64_t now = event_theater_clock_us();
    if (step > 0 && d == 0) {
        if (!held) held = 1, hold_from = now, reported = 0;
        else if (!reported && now - hold_from > 250000) {
            line(t1, "hold since %.4f (step %.4f)", hold_from / 1e6, step);
            reported = 1;
        }
    } else {
        if (held && (reported || now - hold_from > 50000)) line(t1, "hold ends after %.3f s", (now - hold_from) / 1e6);
        held = 0;
    }
}

// Sound: three calls replaced by host functions that log, then make the call (patches-upd.txt, set evlog).
//   main+0x6240c  bl main+0x113d110  Wwise PostEvent(name, game object, flags, callback, ...) from the game's wrapper
//   main+0x3bd994 bl main+0x33dd74   the event sound track (type main+0x1ab3138) starting a cue (name in x0)
//   main+0x63398  bl main+0x113d5f0  a cue prepared ahead of its post (name in x0)
#define POST_HOOK 0xfc0
#define CUE_HOOK 0xfc8
#define PREP_HOOK 0xfd0

static const char *cstr(uint64_t a, char *buf, size_t cap) {
    buf[0] = 0;
    if (!heap(a) && !(a >= 0x11f000000ull && a < 0x120000000ull) && !(a >= 0x460000000ull && a < 0x470000000ull)) return buf;
    char win[128];
    if (cap > sizeof win) cap = sizeof win;
    rd(a, win, cap);   // a copy of the window: the string may end at a page that is gone
    const char *p = win;
    size_t i = 0;
    while (i < cap - 1 && p[i] >= 0x20 && p[i] < 0x7f) buf[i] = p[i], i++;
    buf[i] = 0;
    if (p[i] != 0) buf[0] = 0;   // not a whole string
    return buf;
}

static void call_through(Cpu *c, uint64_t target, GuestFn *fn) {
    if (!*fn && !(*fn = rt_dispatch_lookup(MOD_MAIN_BASE + target))) rt_fatal("evlog: no function at main+%#llx",
                                                                              (unsigned long long)target);
    (*fn)(c);
}

static void sound_post(Cpu *c) {
    static GuestFn fn;
    if (enabled()) {
        char n[96];
        if (cstr(c->x[0], n, sizeof n)[0]) line(last_time, "sound post %s (object %#llx)", n, (unsigned long long)c->x[1]);
    }
    call_through(c, 0x113d110, &fn);
}

static void sound_cue(Cpu *c) {
    static GuestFn fn;
    if (enabled()) {
        char n[96];
        if (cstr(c->x[0], n, sizeof n)[0] || cstr(c->x[1], n, sizeof n)[0]) line(last_time, "line end %s", n);
    }
    call_through(c, 0x33dd74, &fn);
}

static void sound_prepare(Cpu *c) {
    static GuestFn fn;
    if (enabled()) {
        char n[96];
        if (cstr(c->x[0], n, sizeof n)[0]) line(last_time, "sound prepare %s", n);
    }
    call_through(c, 0x113d5f0, &fn);
}

// Actors: two hooks inside functions with many callers, one instruction after the return address is saved.
//   main+0xb00770 (add x29, sp, #8) in main+0xb00768(character, layer, ...; s0 weight): a character's motion layer is
//                 set; layer 6 follows the voice lines (the speaker's talk layer), layer 0 the body's motion
//   main+0x4189e8 (mov x29, sp) in main+0x4189e0(event actor manager, handle, ...): an event actor action
#define LAYER_HOOK 0xe00
#define ACTOR_HOOK 0xe08

// Characters: main+0xb00768 is called on the character (vtable main+0x1b03938). The event's actor code calls it with an
// event actor handle (vtable main+0x1ab2a90) in one of its callee-saved registers now and then, still the caller's at
// the hook; the handle's +8 is the actor's runtime object, with the actor's name at +0xf8 (PC_NOAH, MOB_0001). The
// name is remembered per character and shown in every motion line from then on. The body layer is set every frame:
// a (character, layer) is logged only when its weight or its arguments change.
#define VT_ACTOR_HANDLE 0x1ab2a90
#define MAX_CHARS 64

static struct { uint64_t obj; char name[24]; struct { float w; uint64_t a, b; int set; } layer[11]; } chars[MAX_CHARS];
static int nchars;

static int char_index(uint64_t obj) {
    for (int i = 0; i < nchars; i++)
        if (chars[i].obj == obj) return i;
    int i = nchars < MAX_CHARS ? nchars++ : (int)(obj >> 4) % MAX_CHARS;
    memset(&chars[i], 0, sizeof chars[i]);
    chars[i].obj = obj;
    return i;
}

static void motion_layer(Cpu *c) {
    c->x[29] = c->sp + 8;
    if (!enabled()) return;
    float w;
    memcpy(&w, &c->v[0], 4);
    uint64_t obj = c->x[0];
    unsigned layer = (unsigned)c->x[1];
    int k = char_index(obj);
    if (!chars[k].name[0])
        for (int r = 19; r <= 28; r++) {
            uint64_t v = c->x[r], vt = 0, actor = 0;
            if (!heap(v)) continue;
            plat_mem_read(v, &vt, 8);
            if (moff(vt) != VT_ACTOR_HANDLE) continue;
            plat_mem_read(v + 8, &actor, 8);
            if (heap(actor) && cstr(actor + 0xf8, chars[k].name, sizeof chars[k].name)[0]) {
                line(last_time, "character %#llx is %s", (unsigned long long)obj, chars[k].name);
                break;
            }
        }
    if (layer < 11) {
        __typeof__(chars[k].layer[0]) *l = &chars[k].layer[layer];
        if (l->set && l->w == w && l->a == c->x[2] && l->b == c->x[3]) return;
        l->set = 1, l->w = w, l->a = c->x[2], l->b = c->x[3];
    }
    uint64_t ret = 0;
    plat_mem_read(c->sp + 0x10, &ret, 8);   // the caller, saved by the prologue's stp x29, x30, [sp, #8]
    line(last_time, "motion %s%s%#llx layer %u weight %.2f (%#llx %#llx) from main+%#llx", chars[k].name,
         chars[k].name[0] ? " " : "", (unsigned long long)obj, layer, w, (unsigned long long)c->x[2],
         (unsigned long long)c->x[3], (unsigned long long)moff(ret));
}

static void actor_action(Cpu *c) {
    c->x[29] = c->sp;
    if (!enabled()) return;
    float a;
    memcpy(&a, &c->v[0], 4);
    line(last_time, "actor action handle %#llx (%#llx %#llx, %.3g)", (unsigned long long)c->x[1],
         (unsigned long long)c->x[2], (unsigned long long)c->x[3], a);
}

// Subtitles: main+0x3f5564 shows an event's line; at main+0x3f5604 it looks the text up with main+0xd11ec8(message
// table, message id), which event_log.c calls in place of the bl and logs the id and the text it returns.
#define TEXT_HOOK 0xe10

static void subtitle(Cpu *c) {
    static GuestFn fn;
    uint32_t id = (uint32_t)(c->x[1] & 0xffff);
    call_through(c, 0xd11ec8, &fn);
    if (!enabled()) return;
    char t[160];
    t[0] = 0;
    if (c->x[0] && plat_mem_read(c->x[0], t, sizeof t - 1)) {   // UTF-8, possibly with line breaks
        t[sizeof t - 1] = 0;
        for (char *p = t; *p; p++)
            if (*p == '\n' || *p == '\r') *p = ' ';
    } else {
        t[0] = 0;
    }
    // Markup: [ML:undisp ] marks a line that is voiced but not shown; other [..] tags are dropped.
    char o[160];
    size_t n = 0;
    const char *p = t;
    if (!strncmp(p, "[ML:undisp ]", 12)) {
        memcpy(o, "(not shown) ", 12), n = 12, p += 12;
    }
    while (*p && n < sizeof o - 1) {
        if (*p == '[') {
            const char *e = strchr(p, ']');
            if (e) { p = e + 1; continue; }
        }
        o[n++] = *p++;
    }
    o[n] = 0;
    // Who asked: main+0x3f5564's object (x19 there) and its caller (the return address its prologue saved at x29+8).
    uint64_t ret = 0;
    plat_mem_read(c->x[29] + 8, &ret, 8);
    line(last_time, "subtitle %u: %s (object %#llx, from main+%#llx)", id, o[0] ? o : "?", (unsigned long long)c->x[19],
         (unsigned long long)moff(ret));
}

// Movie keys: the movie track's key method (main+0x3d1e38, vtable entry +0x60) finds the key at the event's time with
// main+0x34d214 and hands it to main+0x3d1f08, which plays the track's movie when the key is the track's and the movie
// has loaded. event_log.c makes that call (main+0x3d1f00) and logs each key found: the time window (event time and
// step), the key's index and name, and the track's movie state (+0x84: 1 opened, 3 played) and id (+0x88).
#define MOVIE_KEY_HOOK 0xe18

static void movie_key(Cpu *c) {
    static GuestFn fn;
    uint64_t track = c->x[0], k = c->x[1];
    int32_t idx = 0, before = 0, after = 0, id = 0;
    float t = 0, step = 0;
    uint64_t name = 0;
    int on = enabled();
    if (on) {
        plat_mem_read(k + 8, &t, 4), plat_mem_read(k + 0x10, &step, 4);
        plat_mem_read(k + 0x38, &idx, 4), plat_mem_read(k + 0x40, &name, 8);
        plat_mem_read(track + 0x84, &before, 4), plat_mem_read(track + 0x88, &id, 4);
    }
    // Before the handler, at most every 0.5 s while the track waits (state 1): what its two tests return, the name
    // comparison (strcmp of track +0x60 and the key's name) and the manager's loaded test (main+0x3410cc).
    static int64_t last_pre = -1000000;
    int64_t pre_now = event_theater_clock_us();
    if (on && idx >= 0 && before == 1 && pre_now - last_pre >= 500000) {
        last_pre = pre_now;
        uint64_t save[31];
        memcpy(save, c->x, sizeof save);
        uint64_t ev = 0, evh = 0;
        plat_mem_read(track + 8, &ev, 8), plat_mem_read(ev + 8, &evh, 8);
        uint64_t mgr = rt_call(c, MOD_MAIN_BASE + 0x3385e4, 1, evh);
        uint64_t ready = rt_call(c, MOD_MAIN_BASE + 0x3410cc, 2, mgr, (uint64_t)(uint32_t)id) & 1;
        memcpy(c->x, save, sizeof save);
        char tn[64] = "", kn[64] = "";
        if (name) rd(name, kn, sizeof kn - 1);
        rd(track + 0x60, tn, sizeof tn - 1);
        int same = name && !strcmp(tn, kn);
        uint64_t cnt = 0;
        plat_mem_read(track + 0x290, &cnt, 8);
        line(last_time, "movie key check: names %s, entries %llu, manager %#llx loaded %d", same ? "equal" : "differ",
             (unsigned long long)cnt, (unsigned long long)mgr, (int)ready);
    }
    call_through(c, 0x3d1f08, &fn);
    if (!on || idx < 0) return;
    plat_mem_read(track + 0x84, &after, 4);
    char kn[40] = "", tn[40] = "";
    if (name) cstr(name, kn, sizeof kn);
    cstr(track + 0x60, tn, sizeof tn);
    line(last_time, "movie key %d '%s' at %.4f step %.4f, track %#llx '%s' movie %d state %d -> %d", idx, kn, t, step,
         (unsigned long long)track, tn, id, before, after);
    // Not played: why the movie manager does not call it loaded (main+0x3410cc: its entry opened, +0x30, and in state
    // 2, +0x28; it gets there from 1 when the player wrapper's +0x178 is set and the movie's video thread has queued
    // more than one frame, main+0x3f0d8 and main+0xe90230). At most every 0.5 s of the event clock.
    static int64_t last_why = -1000000;
    int64_t now = event_theater_clock_us();
    if (after != 1 || now - last_why < 500000) return;
    last_why = now;
    uint64_t save[19];
    memcpy(save, c->x, sizeof save);
    uint64_t ev = 0, evh = 0;
    plat_mem_read(track + 8, &ev, 8), plat_mem_read(ev + 8, &evh, 8);
    uint64_t mgr = rt_call(c, MOD_MAIN_BASE + 0x3385e4, 1, evh);
    uint64_t mh = 0, n = 0;
    plat_mem_read(mgr + 8, &mh, 8), plat_mem_read(mgr + 0x218, &n, 8);
    char ent[160] = "";
    size_t o = 0;
    for (uint64_t i = 0; i < n && i < 8 && o < sizeof ent - 24; i++) {
        int32_t eid = 0, est = 0;
        uint8_t eop = 0;
        uint64_t e = mgr + 0x58 + 0x38 * i;
        plat_mem_read(e + 0x24, &eid, 4), plat_mem_read(e + 0x28, &est, 4), plat_mem_read(e + 0x30, &eop, 1);
        o += (size_t)snprintf(ent + o, sizeof ent - o, " [id %d state %d opened %d]", eid, est, eop);
    }
    uint64_t w = mh ? rt_call(c, MOD_MAIN_BASE + 0x106e0, 1, mh) : 0;
    uint64_t w178 = 0, mov = 0, impl = 0, vt = 0, cnt = 0;
    uint8_t paused = 0;
    if (w) plat_mem_read(w + 0x178, &w178, 8), plat_mem_read(w + 0x40, &mov, 8);
    if (mov) plat_mem_read(mov + 8, &impl, 8);
    if (impl) plat_mem_read(impl + 0x438, &vt, 8);
    if (vt) plat_mem_read(vt + 0x280, &cnt, 8), plat_mem_read(vt + 0x270, &paused, 1);
    memcpy(c->x, save, sizeof save);
    line(last_time, "movie not loaded: manager %#llx%s, wrapper %#llx +0x178 %#llx movie %#llx, video thread %#llx "
         "frames %lld paused %d", (unsigned long long)mgr, ent, (unsigned long long)w, (unsigned long long)w178,
         (unsigned long long)mov, (unsigned long long)vt, (long long)cnt, paused);
}

// Movie track entries: the lookahead (main+0x3d1518, vtable entry +0x30) asks the event's data for the movie keys in
// [time - 1/30, time + 3] each update, marks the track's entries (0x48 bytes from +0x50, count at +0x290) it got back,
// and prunes the rest with main+0x3d1984; when the query comes back empty it prunes them all. event_log.c makes both
// prune calls (main+0x3d166c after a query that found keys, main+0x3d169c after an empty one) and logs a track's
// entry count when it differs from the one after the track's previous update (an add or a prune).
#define PRUNE_FOUND_HOOK 0xe20
#define PRUNE_EMPTY_HOOK 0xe28

static void prune(Cpu *c, int found) {
    static GuestFn fn;
    uint64_t track = c->x[0], n0 = 0, n1 = 0;
    int on = enabled();
    // The query's window, [time - 1/30, time + 3], is on the lookahead's stack (sp+0x30, sp+0x34); the last window
    // per track is kept to show the update before a prune.
    float lo = 0, hi = 0;
    static uint64_t prev_track[8];
    static float prev_lo[8], prev_hi[8];
    static uint64_t prev_n[8];
    if (on) plat_mem_read(track + 0x290, &n0, 8), plat_mem_read(c->sp + 0x30, &lo, 4), plat_mem_read(c->sp + 0x34, &hi, 4);
    call_through(c, 0x3d1984, &fn);
    if (!on) return;
    plat_mem_read(track + 0x290, &n1, 8);
    int at = (int)((track >> 4) & 7);
    float plo = prev_track[at] == track ? prev_lo[at] : -1, phi = prev_track[at] == track ? prev_hi[at] : -1;
    uint64_t pn = prev_track[at] == track ? prev_n[at] : 0;
    prev_track[at] = track, prev_lo[at] = lo, prev_hi[at] = hi, prev_n[at] = n1;
    if (pn == n1) return;
    n0 = pn;
    char tn[40] = "";
    cstr(track + 0x60, tn, sizeof tn);
    line(last_time, "movie track %#llx '%s' entries %llu -> %llu (query %s, window %.4f-%.4f, the update before %.4f-%.4f)",
         (unsigned long long)track, tn, (unsigned long long)n0, (unsigned long long)n1, found ? "found keys" : "empty",
         lo, hi, plo, phi);
}
static void prune_found(Cpu *c) { prune(c, 1); }
static void prune_empty(Cpu *c) { prune(c, 0); }

// A line from elsewhere in the runtime (host.h): written only with XC3_EVENT_LOG on, at the event's last time.
void event_log_note(const char *fmt, ...) {
    if (!enabled()) return;
    char buf[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    line(last_time, "%s", buf);
}

void event_log_init(void) {
    if (rt_patch_set("evlog") < 0) return;
    rt_register_host((uint64_t)(uintptr_t)rt_patch_page() + STEP_HOOK, sync_step);
    rt_register_host((uint64_t)(uintptr_t)rt_patch_page() + TRACKS_HOOK, tracks_pass);
    rt_register_host((uint64_t)(uintptr_t)rt_patch_page() + POST_HOOK, sound_post);
    rt_register_host((uint64_t)(uintptr_t)rt_patch_page() + CUE_HOOK, sound_cue);
    rt_register_host((uint64_t)(uintptr_t)rt_patch_page() + PREP_HOOK, sound_prepare);
    rt_register_host((uint64_t)(uintptr_t)rt_patch_page() + LAYER_HOOK, motion_layer);
    rt_register_host((uint64_t)(uintptr_t)rt_patch_page() + ACTOR_HOOK, actor_action);
    rt_register_host((uint64_t)(uintptr_t)rt_patch_page() + TEXT_HOOK, subtitle);
    rt_register_host((uint64_t)(uintptr_t)rt_patch_page() + MOVIE_KEY_HOOK, movie_key);
    rt_register_host((uint64_t)(uintptr_t)rt_patch_page() + PRUNE_FOUND_HOOK, prune_found);
    rt_register_host((uint64_t)(uintptr_t)rt_patch_page() + PRUNE_EMPTY_HOOK, prune_empty);
}
