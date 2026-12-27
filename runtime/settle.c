// XC3_SETTLE=<quiet ms>,<cap ms> (off by default): a camera flight (XC3_CAM_FILE, camera_tool.c) from a field start
// (--field-at) begins once the area has finished loading instead of at a fixed time, so its frame times leave out the load.
//
// The flight clock (settle_clock_us), which the camera tool, the frame-time window (XC3_FT_WINDOW) and --seconds read, is
// the world clock (frame_step_world_us) until it reaches the flight's first keyframe. There it is held, with the camera at
// that keyframe, until the area is quiet: for <quiet ms> of world time no game data read, no texture created or uploaded,
// no pipeline built, waited for or skipped, no shader skipped and no one-shot wait. Both times count from when the field is
// up and a pose is placed, so a slow title or load never starts the flight: the clock stays held however late the field is
// (field_at.c ends a run whose field does not come up). <cap ms> after that the clock goes on even if the area still loads,
// with a line in the log. From then on it runs behind the world clock by the time it was held.
//
// Two kinds of read do not count, as they go on while nothing loads: sound/, whose music streams, and a spot read before,
// since the game reads a few megabytes of its archive again and again while the camera stands still.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "host.h"
#include "platform/platform.h"

enum { OFF, HOLD, RUN };
int settle_watch;               // the reads are watched (romfs.c romfs_read)
static int clock_state;         // OFF, HOLD, RUN: written by the present thread (release), read by any (acquire)
static int64_t start_us;        // the flight's first keyframe
static int64_t offset_us;       // how long the clock was held; written before clock_state becomes RUN
static volatile int64_t new_bytes;   // game data read since the previous frame, any thread
static int64_t quiet_ms, cap_ms;

// The spots of game data read so far (file and offset): an open-addressing set of hashes, filled by any thread. A read
// that finds no free slot counts as new.
#define SPOTS (1u << 18)
static uint64_t spots[SPOTS];

static int spot_new(const char *path, int64_t offset) {
    uint64_t h = ((uint64_t)(uintptr_t)path * 0x9e3779b97f4a7c15ull) ^ ((uint64_t)offset * 0xc2b2ae3d27d4eb4full);
    h = h ? h : 1;
    for (unsigned i = 0, k = (unsigned)(h >> 40) & (SPOTS - 1); i < 256; i++, k = (k + 1) & (SPOTS - 1)) {
        uint64_t cur = 0;
        if (__atomic_compare_exchange_n(&spots[k], &cur, h, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return 1;
        if (cur == h) return 0;
    }
    return 1;
}

// romfs.c romfs_read, while settle_watch is set. path is the index's string, valid for the whole run.
void settle_note_read(const char *path, int64_t offset, uint64_t bytes) {
    if (strncmp(path, "sound/", 6) && spot_new(path, offset)) plat_add64(&new_bytes, (int64_t)bytes);
}

static int parse(const char *s, int64_t *quiet, int64_t *cap) {
    char *end;
    const long long q = strtoll(s, &end, 10);
    if (end == s || *end != ',') return 0;
    s = end + 1;
    const long long m = strtoll(s, &end, 10);
    if (end == s || *end || q <= 0 || m < q || m > 3600000) return 0;
    *quiet = q, *cap = m;
    return 1;
}

static int64_t clock_of(int state, int64_t w, int64_t start, int64_t offset) {
    if (state == OFF || w < 0) return w;
    if (state == HOLD) return w < start ? w : start;
    return w - offset;
}

int64_t settle_clock_us(void) {
    const int st = __atomic_load_n(&clock_state, __ATOMIC_ACQUIRE);
    return clock_of(st, frame_step_world_us(), start_us, __atomic_load_n(&offset_us, __ATOMIC_RELAXED));
}

int settle_held(void) {
    return __atomic_load_n(&clock_state, __ATOMIC_ACQUIRE) == HOLD && frame_step_world_us() >= start_us;
}

// Why the clock goes on at world time w, or NULL to hold it. watch: when the field was up with a pose placed, -1 before;
// last: the last load since.
static const char *verdict(int64_t w, int64_t watch, int64_t last, int64_t quiet, int64_t cap) {
    if (watch < 0) return NULL;
    return w - last >= quiet ? "quiet" : w - watch >= cap ? "cap reached, still loading," : NULL;
}

static void release(int64_t w_ms, const char *why, const char *last, int64_t last_ms) {
    const int64_t behind = w_ms > start_us / 1000 ? w_ms - start_us / 1000 : 0;
    __atomic_store_n(&offset_us, behind * 1000, __ATOMIC_RELAXED);
    __atomic_store_n(&clock_state, RUN, __ATOMIC_RELEASE);
    __atomic_store_n(&settle_watch, 0, __ATOMIC_RELAXED);
    rt_log("settle: %s at world %lld ms (last load at %lld ms: %s); the flight clock runs %lld ms behind the world clock", why,
           (long long)w_ms, (long long)last_ms, last, (long long)behind);
}

// perf.c perf_present, once a present while settle_watch is set; cnt holds the running totals of perf_count.
void settle_frame(const int64_t cnt[]) {
    static const struct { int kind; const char *name; } kinds[] = {
        {PERF_CNT_TEX_NEW, "textures created"}, {PERF_CNT_TEX_UP, "textures uploaded"}, {PERF_CNT_TEX_REUP, "textures re-uploaded"},
        {PERF_CNT_PIPE_BUILT, "pipelines built"}, {PERF_CNT_PIPE_WAIT, "pipelines waited for"},
        {PERF_CNT_PIPE_SKIP, "draws skipped for a pipeline"}, {PERF_CNT_SHADER_SKIP, "draws skipped for a shader"},
        {PERF_CNT_ONESHOT_WAIT, "one-shot waits"}};
    static int64_t prev[PERF_CNT_N], last_ms, watch_ms = -1;
    static char last[160] = "nothing";
    const int64_t us = frame_step_world_us();
    if (us < 0) return;
    const int64_t w = us / 1000, bytes = plat_xchg64(&new_bytes, 0);
    if (watch_ms >= 0) {
        char what[160] = "";
        size_t n = 0;
        if (bytes) n = (size_t)snprintf(what, sizeof what, "%lld bytes read", (long long)bytes);
        for (unsigned i = 0; i < sizeof kinds / sizeof *kinds; i++) {
            const int64_t d = cnt[kinds[i].kind] - prev[kinds[i].kind];
            if (d && n < sizeof what)
                n += (size_t)snprintf(what + n, sizeof what - n, "%s%lld %s", n ? ", " : "", (long long)d, kinds[i].name);
        }
        if (n) last_ms = w, memcpy(last, what, sizeof last);
    } else if (camtool_placed() && field_at_up()) {
        watch_ms = last_ms = w;
    }
    memcpy(prev, cnt, sizeof prev);
    const char *why = verdict(w, watch_ms, last_ms, quiet_ms, cap_ms);
    if (why) release(w, why, last, last_ms);
}

// boot.c, after camtool_init.
void settle_init(void) {
    const char *e = cfg_get("XC3_SETTLE");
    if (!e || !*e || !strcmp(e, "0")) return;
    const int64_t start = camtool_flight_start_ms();
    if (!parse(e, &quiet_ms, &cap_ms) || start < 0 || !rt_config()->field_at) {
        rt_log("settle: XC3_SETTLE=%s needs <quiet ms>,<cap ms> with 0 < quiet <= cap, a camera flight (XC3_CAM_FILE) and "
               "--field-at; off", e);
        return;
    }
    start_us = start * 1000;
    __atomic_store_n(&settle_watch, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&clock_state, HOLD, __ATOMIC_RELEASE);
}

// --selftest: XC3_SETTLE's syntax, the flight clock and when it goes on. Returns the failures.
int settle_selftest(void) {
    static const struct { const char *s; int64_t q, c; } p[] = {   // q 0: refused
        {"2000,30000", 2000, 30000}, {"2000,2000", 2000, 2000}, {"2000", 0, 0}, {"0,30000", 0, 0}, {"3000,2000", 0, 0},
        {"2000,30000x", 0, 0}, {"a,b", 0, 0}, {"2000,", 0, 0}, {"-5,10", 0, 0}};
    int bad = 0;
    for (unsigned i = 0; i < sizeof p / sizeof *p; i++) {
        int64_t q = 0, c = 0;
        if (parse(p[i].s, &q, &c) != (p[i].q > 0) || q != p[i].q || c != p[i].c) {
            printf("  FAIL: XC3_SETTLE '%s'\n", p[i].s);
            bad++;
        }
    }
    // held at 4 s, released 6 s later; off it is the world clock
    static const struct { int st; int64_t w, want; } t[] = {
        {HOLD, -1, -1}, {HOLD, 1000000, 1000000}, {HOLD, 4000000, 4000000}, {HOLD, 9000000, 4000000},
        {RUN, 10000000, 4000000}, {RUN, 70000000, 64000000}, {OFF, 9000000, 9000000}};
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++)
        if (clock_of(t[i].st, t[i].w, 4000000, 6000000) != t[i].want) {
            printf("  FAIL: flight clock case %u\n", i);
            bad++;
        }
    // quiet 2 s, cap 30 s; what: the first letter of the reason, 0 held
    static const struct { int64_t w, watch, last; char what; } v[] = {
        {100000, -1, 0, 0},           // the field is not up long after the cap would have passed
        {100000, 100000, 100000, 0},  // it comes up late: both times start there
        {101999, 100000, 100000, 0}, {102000, 100000, 100000, 'q'},
        {129999, 100000, 129000, 0}, {130000, 100000, 129000, 'c'}};
    for (unsigned i = 0; i < sizeof v / sizeof *v; i++) {
        const char *why = verdict(v[i].w, v[i].watch, v[i].last, 2000, 30000);
        if ((why ? *why : 0) != v[i].what) {
            printf("  FAIL: settle case %u\n", i);
            bad++;
        }
    }
    return bad;
}
