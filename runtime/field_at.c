// The jump request and the state word's test for a field in play are adapted from Lucky7 (lucky7-xc3) runtime/hle/xc2.c
// xc3_tour and xc3_world_shown @ 8b596bc (MIT, Copyright (c) 2026 Peiikai, Copyright (c) 2026 XCDE Recomp contributors), by
// way of tour.c.
//
// --field-at <jump id> (or XC3_FIELD_AT): load a field from the title with no save, no New Game and no input, for the
// camera-flight benchmark (docs/benchmark.md). XC3_TOUR names the destination list the jump id is looked up in, the one
// the map-jump tour reads (tour.c); a run without the list or with an id it lacks is refused before the game starts.
//
// The route (2.2.1), all of it from the world tick (the tour set's site, tour.c tour_tick) and the title's own update:
//   1. The title object (vtable main+0x1b16090) calls its state handler through the record at +0x58: title_boot
//      (main+0xd3528c) until its components are ready, then title_idle (main+0xd35614). A host function takes the
//      handler's place in the record, runs the title's own handler and follows the record as the title changes it.
//   2. Once the title is idle (its mode +0x228 equals the idle mode at +0x68) the mode is written 2, the New Game result
//      of the title's menu: title_idle fades out, and the title installs title_new_game (main+0xd35934).
//   3. In title_new_game's place the hook asks for world_map_jump (main+0xd65f00), the game's Skip Travel, with the
//      destination's map and formation hash and the New Game request's flags (0x17). title_new_game would call game_start
//      (main+0xd650f4), which leads to the opening; both build the same load task, so the field loads as a New Game's
//      first map does, with no event.
//   4. When the world's state word says the field is in play, the screen's fade-in starts (title_idle's fade-out is never
//      undone otherwise) and the log gets "field: up at jump <id> (map <n>)".
// On the way the title's UI screen (logo, PRESS ANY BUTTON) is closed as a choice in its menu closes it, and the notice
// "This game saves your progress automatically", which a profile without a system save shows and which waits for A, is
// accepted.
//
// Such a field has no party and no story progress; field_state.c gives it both. Nothing is saved: fs_host.c drops the
// game's save commits while the option is on.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "dispatch.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"

#define BOOT_FN (MOD_MAIN_BASE + 0xd3528c)      // title_boot
#define IDLE_FN (MOD_MAIN_BASE + 0xd35614)      // title_idle
#define NEW_GAME_FN (MOD_MAIN_BASE + 0xd35934)  // title_new_game
#define JUMP_FN (MOD_MAIN_BASE + 0xd65f00)      // world_map_jump, (handle, request)
#define FADE_IN_FN (MOD_MAIN_BASE + 0xd64d3c)   // screen_fade_in, (handle, colour, 0) with the seconds in s0
#define FADE_COLOUR (MOD_MAIN_BASE + 0x1b4bc90) // points at the colour title_idle fades to
#define TITLE_VTABLE (MOD_MAIN_BASE + 0x1b16090)
#define SCREEN_VTABLE (MOD_MAIN_BASE + 0x1aff018)   // the title's UI screen
#define OBJECTS 0x4c000000ull        // offset in the alias region, where the game's allocator has its memory (0x34c000000 with
                                     // the region at its usual 0x300000000; memory.c mem_init may place it higher)
#define TITLE_SPAN 0x1000000ull      // the title object lands in the first 16 MiB from there,
#define SCREEN_SPAN 0x2000000ull     // its UI screen in the first 32
#define TITLE_BIT 0x100u             // the world's state word: the title screen
#define NEW_GAME_MODE 2
#define NOTICE_FLAGS 0x270           // the title's flags word: bit 1 the notice is due, 2 on screen, 5 accepted. title_boot
#define NOTICE_DUE 0x2               // waits while bit 1 or 2 is set; the A press sets bit 5
#define NOTICE_ACCEPTED 0x20
#define JUMP_FLAGS 0x17u
#define REQ_SIZE 0x180
#define UP_HOLD_NS 300000000ull      // the field is in play this long before the fade-in
#define SCAN_GAP_NS 250000000ull     // between two scans for an object
#define WAIT_NS 120000000000ull      // the longest to the jump, and from the jump to the field

enum { S_TITLE, S_CHOSEN, S_JUMPED, S_UP };   // the title runs; New Game is chosen; the jump is asked for; the field is up

static uint32_t at_id, at_map, at_hash;
static int armed;
static uint64_t hook_addr;
static uint8_t *req;     // world_map_jump's request, guest-visible
static uint64_t handle;  // the game's handle, as title_new_game gets it
// The title's update and the world tick may run on different threads: a store that publishes a step is a release, the
// load that acts on it an acquire.
static int stage;
static uint64_t cur_fn;  // the title's handler the hook runs
#define LD(v) __atomic_load_n(&(v), __ATOMIC_ACQUIRE)
#define ST(v, x) __atomic_store_n(&(v), (x), __ATOMIC_RELEASE)

int field_at_up(void) { return LD(stage) == S_UP; }

// A jump id from the command line (arg) or XC3_FIELD_AT: 1 with it in *id. 0 is off for the setting and refused as an argument.
int field_at_parse(const char *s, int arg, uint32_t *id) {
    char *end;
    if (!arg && !*s) return 1;
    const unsigned long long v = strtoull(s, &end, 10);
    if (*s < '0' || *s > '9' || *end || v > UINT32_MAX || (arg && !v)) return 0;
    *id = (uint32_t)v;
    return 1;
}

// A line "<jump id> <map> <formation hash>" of the destination list; anything after it is ignored.
static int list_line(const char *s, uint32_t *id, uint32_t *map, uint32_t *hash) {
    return sscanf(s, "%u %u %x", id, map, hash) == 3;
}

// main.c, before the game starts: look the jump id up. 0 (with the reason logged) refuses the run.
int field_at_resolve(void) {
    const uint32_t want = rt_config()->field_at;
    if (!want) return 1;
    if (rt_patch_set("tour") < 0) {
        rt_log("field: --field-at needs the tour patch set, which this build lacks");
        return 0;
    }
    const char *list = cfg_get("XC3_TOUR");
    FILE *f = list && *list ? fopen(list, "r") : NULL;
    if (!f) {
        rt_log("field: --field-at needs the destination list: set XC3_TOUR to the file tools/tour_list.py writes");
        return 0;
    }
    char line[256];
    while (!at_id && fgets(line, sizeof line, f)) {
        uint32_t id, map, hash;
        if (list_line(line, &id, &map, &hash) && id == want) at_id = id, at_map = map, at_hash = hash;
    }
    fclose(f);
    if (!at_id) rt_log("field: jump %u is not in %s", want, list);
    else rt_log("field: jump %u, map %u, formation %08x; the field loads from the title with no save", at_id, at_map, at_hash);
    return at_id != 0;
}

// The title's state record holds this in place of the title's own handler (cur_fn). x0 is the title object.
static void title_hook(Cpu *c) {
    const uint64_t title = arg_x(c, 0), fn = LD(cur_fn);
    volatile uint64_t *rec = (volatile uint64_t *)(uintptr_t)(title + 0x58);
    const int st = LD(stage);
    if (st >= S_JUMPED) {   // the title still runs a few updates before the load removes it
        ret_x(c, 1);
        return;
    }
    if (fn == NEW_GAME_FN) {
        handle = LD64(LD64(title + 0x18) + 8);
        uint32_t w[REQ_SIZE / 4] = {0};
        w[0] = 1, w[1] = at_map, w[0x30 / 4] = at_hash, w[0x58 / 4] = 0x3f800000u, w[0x74 / 4] = JUMP_FLAGS;
        w[0x90 / 4] = w[0x94 / 4] = 0x3f000000u;
        memcpy(req, w, sizeof w);
        field_state_apply(c, handle);   // the load reads the party and the flags
        rt_call(c, JUMP_FN, 2, handle, (uint64_t)(uintptr_t)req);
        ST(stage, S_JUMPED);
        rt_log("field: the title's New Game leads to the jump to map %u instead", at_map);
        ret_x(c, 1);
        return;
    }
    if (fn == IDLE_FN && st == S_TITLE) {
        volatile int32_t *mode = (volatile int32_t *)(uintptr_t)(title + 0x228);
        if (*mode == *(volatile int32_t *)(uintptr_t)(title + 0x68)) {
            *mode = NEW_GAME_MODE;
            ST(stage, S_CHOSEN);
        }
    }
    const uint64_t r = rt_call(c, fn, 1, title), now = *rec;
    if (now != hook_addr) {   // the handler installed the next one: run that from the hook as well
        ST(cur_fn, now);
        *rec = hook_addr;
    }
    ret_x(c, r);
}

// boot.c, before hostfn_seal.
void field_at_init(void) {
    if (!at_id) return;
    tour_hook_on();
    req = mem_kernel_alloc(REQ_SIZE, 16);
    hook_addr = hostfn_register("<field at title>", title_hook);
    field_state_init();
    armed = 1;
}

static int is_title(uint64_t a) {   // the mode is one of the title's
    int32_t mode = 0;
    return plat_mem_read(a + 0x228, &mode, 4) && (mode == 0x11 || mode == 9 || mode == 0xc || mode == NEW_GAME_MODE);
}

static uint64_t screen_req;   // the title's UI request (title+0xb0), which its screen holds at +0xc8

static int is_screen(uint64_t a) {
    uint64_t r = 0;
    return plat_mem_read(a + 0xc8, &r, 8) && r == screen_req;
}

// The first object in the first `span` bytes from OBJECTS whose first word is vt and which ok accepts, or 0. They are read
// 64 KiB at a time (a read is a system call on Linux), a page at a time where a piece is not all mapped.
static uint64_t object_find(uint64_t span, uint64_t vt, int (*ok)(uint64_t)) {
    enum { PIECE = 0x10000, PAGE = 0x1000 };
    static uint64_t buf[PIECE / 8];
    const uint64_t lo = mem_layout()->alias.base + OBJECTS;
    for (uint64_t at = lo; at < lo + span; at += PIECE) {
        const uint64_t step = plat_mem_read(at, buf, PIECE) ? PIECE : PAGE;
        for (uint64_t a = at; a < at + PIECE; a += step) {
            if (step == PAGE && !plat_mem_read(a, buf, PAGE)) continue;
            for (uint64_t i = 0; i < step / 8; i++)
                if (buf[i] == vt && ok(a + i * 8)) return a + i * 8;
        }
    }
    return 0;
}

// Accept the first-boot notice before it opens: the state change its A press makes. Only a profile without a system save
// has bit 1 set. The title's own thread may change other bits, so a store that raced with it is kept.
static void notice_accept(uint64_t title) {
    int32_t v = 0;
    if (!plat_mem_read(title + NOTICE_FLAGS, &v, 4) || !(v & NOTICE_DUE)) return;
    plat_cas32((volatile int32_t *)(uintptr_t)(title + NOTICE_FLAGS), (v & ~NOTICE_DUE) | NOTICE_ACCEPTED, v);
}

// The title's UI screen closes when its update finds the byte at +0x60 set; the update clears the byte when it enters a
// state, so it is set until the screen is gone.
static void screen_close(uint64_t title, uint64_t now) {
    static uint64_t screen, last;
    static int done;
    if (done) return;
    if (!screen) {
        if (now - last < SCAN_GAP_NS || !plat_mem_read(title + 0xb0, &screen_req, 8) || !screen_req) return;
        last = now;
        if (!(screen = object_find(SCREEN_SPAN, SCREEN_VTABLE, is_screen))) return;
    }
    uint64_t v = 0;
    if (!plat_mem_read(screen, &v, 8) || v != SCREEN_VTABLE) done = 1;
    else *(volatile uint8_t *)(uintptr_t)(screen + 0x60) = 1;
}

// Before the menu's result is written: find the title, accept its notice and keep the hook in its record. The swap can
// lose to title_boot storing title_idle as it ends, so it is made whenever the record holds one of the two.
static uint64_t title_step(uint64_t title, uint32_t word, uint64_t now) {
    static uint64_t last;
    uint64_t vt = 0, h = 0;
    if (!title) {
        if (!(word & TITLE_BIT) || now - last < SCAN_GAP_NS) return 0;
        last = now;
        if (!(title = object_find(TITLE_SPAN, TITLE_VTABLE, is_title))) return 0;
    }
    if (!plat_mem_read(title, &vt, 8) || vt != TITLE_VTABLE) return 0;
    notice_accept(title);
    if (!plat_mem_read(title + 0x58, &h, 8) || (h != BOOT_FN && h != IDLE_FN)) return title;
    ST(cur_fn, h);
    plat_cas64((volatile int64_t *)(uintptr_t)(title + 0x58), (int64_t)hook_addr, (int64_t)h);
    return title;
}

// tour.c tour_tick, once a frame, with the tick's object.
void field_at_world_tick(Cpu *c, uint64_t self) {
    if (!armed) return;
    static uint64_t since, title, up_since;   // since: the first tick, then the jump
    static int seen;                          // the stage `since` belongs to
    const int st = LD(stage);
    const uint64_t now = plat_now_ns();
    uint64_t world = 0, state = 0;
    uint32_t word = 0;
    // the world's state block, and its state word: 0 until the world exists
    if (!plat_mem_read(self + 0x208, &world, 8) || !world || !plat_mem_read(world + 0x678, &state, 8) || !state ||
        !plat_mem_read(state + 0x190, &word, 4))
        state = word = 0;
    if (st == S_UP) {
        field_weather_tick(c, state, word);
        return;
    }
    if (!since || (st == S_JUMPED && seen != S_JUMPED)) since = now;
    seen = st;
    if (now - since > WAIT_NS)
        rt_fatal("field: the %s within %llu s (state %08x)", st == S_JUMPED ? "field was not up" : "title did not reach New Game",
                 WAIT_NS / 1000000000ull, word);
    if (st == S_TITLE) title = title_step(title, word, now);
    else if (title) screen_close(title, now);
    if (st != S_JUMPED) return;
    if ((word & 3) != 3 || (word & 0xff0008u)) {   // not in play yet, or a load runs
        up_since = 0;
        return;
    }
    if (!up_since) up_since = now;
    if (now - up_since < UP_HOLD_NS) return;
    c->v[0] = 0x3f000000u;   // 0.5 s
    rt_call(c, FADE_IN_FN, 3, handle, LD64(FADE_COLOUR), 0ull);
    ST(stage, S_UP);
    rt_log("field: up at jump %u (map %u), %.2f s after the jump, world %lld ms", at_id, at_map, (up_since - since) / 1e9,
           (long long)(frame_step_world_us() / 1000));
}

// --selftest: the list's lines and the jump id. Returns the failures.
int field_at_selftest(void) {
    static const struct { const char *s; int ok; } t[] = {
        {"717 21 5084ccad\n", 1}, {"717 21 5084ccad Some Place\n", 1}, {"# 717 21 5084ccad", 0}, {"717 21", 0}, {"\n", 0}};
    int bad = 0;
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {
        uint32_t id = 0, map = 0, hash = 0;
        const int ok = list_line(t[i].s, &id, &map, &hash);
        if (ok != t[i].ok || (ok && (id != 717 || map != 21 || hash != 0x5084ccad))) {
            printf("  FAIL: destination list line %u\n", i);
            bad++;
        }
    }
    static const struct { const char *s; int arg, ok; uint32_t id; } a[] = {
        {"717", 1, 1, 717}, {"717", 0, 1, 717}, {"0", 1, 0, 0}, {"0", 0, 1, 0}, {"", 1, 0, 0}, {"", 0, 1, 0}, {"-1", 1, 0, 0},
        {"717x", 0, 0, 0}, {"4294967295", 1, 1, UINT32_MAX}, {"4294967296", 1, 0, 0}};
    for (unsigned i = 0; i < sizeof a / sizeof *a; i++) {
        uint32_t id = 0;
        if (field_at_parse(a[i].s, a[i].arg, &id) != a[i].ok || id != a[i].id) {
            printf("  FAIL: jump id '%s'\n", a[i].s);
            bad++;
        }
    }
    return bad;
}
