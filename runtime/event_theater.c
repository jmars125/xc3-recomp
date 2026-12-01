// --event-theater N: play Event Theater scenario N from the title's update, without the title screen, the Event Theater
// menu or a press, and end the run when the scenario's cutscene is over. N is the scenario's ID in MNU_EventTheater_scn
// (mnu.bdat): 1 to 281 in 2.2.1's RomFS, 1 to 288 with the add-ons; tools/event_theater_list.py lists them with their
// events. The Future Redeemed scenarios (MNU_EventTheater_scn_DLC04, IDs 400 on) are read only in Future Redeemed mode
// (bit 24 of the state word), which the title has not entered here, so they are not reachable.
//
// How the game plays a scenario (2.2.1, read from runs that played scenario 1 through the menu under GDB):
//
//   - Choosing Event Theater on the title's menu takes the title to FUN_00d35974, which sends message 7 to the title's
//     scene component (FUN_00d359b0, FUN_00d56170) and parks the title in FUN_00d35aa4, a state that does nothing. The
//     message ends the title's own event (its task's destructor FUN_00d1545c clears bit 8 of the world's state word).
//     The menu object's constructor FUN_0097469c sets bit 17 of that word, the Event Theater mode, and its destructor
//     clears it. With bit 17 the scenario's load runs on the world in place (state 0xb000b); without it the load
//     builds the world as a save load does (bit 16), which took over a minute and never ended.
//   - Playing a scenario, the menu's state FUN_0097c294 calls FUN_00d66ec0(handle, params) with the game's handle and a
//     0x30-byte block (menu+0x24188). FUN_00d66ec0 refuses when a play task already exists, else allocates the play task
//     (0x108 bytes, vtable PTR_01b14e58), constructs it from the block (FUN_00d17abc copies it to task+0xac), registers
//     it with the game's task list and starts it.
//   - The block: +0 the scenario's ID, +2 its first event's ID (ev01_id), +4 a weather row, +6/+8 the clock's hour and
//     minute, +0xa/+0x16/+0x22 three rows of six u16 per party member and +0x2e a flag. The menu's block for scenario 1
//     was 1, 10001, 14, 4, 0, then 0x1b 0x1b 0x1b 0x1b 5 0x23 in the first row and zeros: the weather and clock are the
//     event's own weatherA, clockHour and clockMinute (EVT_listEv), the first row is the menu's choice per member. The
//     task skips an entry that is 0 (FUN_00d18108), so this file leaves the rows zero and the party keeps its own look.
//   - The task is a state machine with the title's member-function record (+0x48 object, +0x50 invoker, +0x58 state).
//     FUN_00d17d7c opens event_theater/<name>, the scenario's eth_name (table 0x18a, or 0x1f7 when bit 24 of the state
//     word is set) or else the event's name; FUN_00d18108 waits for it and starts the load; FUN_00d18730 sets the weather
//     and clock and starts the event, which sets bit 8; FUN_00d17f64 runs while bits 8, 10 or 11 of the state word are
//     set ([word+1] & 0xd), which covers the event and every event its linkID chain leads to, then queues the fade back
//     to the menu.
//
// Here the title's state record (title+0x58) gets a host function in place of the boot handler. The hook runs the boot
// handler until it finishes (the title's world loaded and its hold on the loading screen released: the scenario's first
// frame waits for that release), then in the same update makes the transition the menu makes: message 7, bit 17, the
// play task, and the title parked in FUN_00d35aa4. The present path (event_theater_present) then closes the title's UI
// screen (logo, PRESS ANY BUTTON), which the menu's choice would have closed. The boot handler's last update also starts
// the title's fade-in, and the load under Event Theater mode leaves the world on screen, so from that update until the
// scenario's event has begun and the game's loading screen is gone the host presents are skipped (event_theater_cover):
// the display keeps the boot loading screen's last frame, and neither the title nor the world the scenario loads under
// its loading screen is seen. The present path ends the run (boot.c rt_finish_run) once the scenario's event bits have
// been set and stay clear for END_CLEAR_NS.
//
// The present path reads the world's state word through the object the realtime patch set keeps in the patch page
// (+0x70), so the tool needs that set on (XC3_REALTIME, the default).
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "dispatch.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"

#define BOOT_FN 0xd3528c        // FUN_00d3528c: the title's first state handler
#define IDLE_FN 0xd35614        // FUN_00d35614: the title's idle state handler
#define PARK_FN 0xd35aa4        // FUN_00d35aa4: the title's state under the Event Theater (returns 0)
#define LEAVE_FN 0xd359b0       // FUN_00d359b0: message 7 to the title's scene component, which ends the title's event
#define TITLE_VTABLE 0x1b16090  // FUN_00d34404 writes PTR_DAT_01b64300 + 0x10 as the title object's first word
#define SCREEN_VTABLE 0x1aff018 // the title's UI screen (logo, PRESS ANY BUTTON, its menu): its first word
#define PLAY_FN 0xd66ec0        // FUN_00d66ec0: start the Event Theater play task, (handle, params)
#define BDAT_FN 0x2fa4b4        // FUN_002fa4b4: the game's table set, (handle)
#define TABLE_FN 0x2cbba0       // FUN_002cbba0: one table of the set by number, (set, number)
#define SCN_TABLE 0x18a         // MNU_EventTheater_scn: ev01_id at +16
#define SCN_TABLE_DLC 0x1f7     // MNU_EventTheater_scn_DLC04: ev01_id at +14
#define EV_TABLE 0xc6           // EVT_listEv: weatherA at +56, weatherB at +58, clockHour at +62, clockMinute at +64
#define EV_BASE 10001
#define EV_ROW 206
#define PARAMS_SIZE 0x30
#define THEATER_BIT 0x20000u    // bit 17 of the state word: the Event Theater mode (FUN_0097469c)
#define DLC_BIT 0x1000000u      // bit 24: the Future Redeemed scenarios (FUN_00d650c8)
#define EVENT_BITS 0xd00u       // bits 8, 10, 11: an event plays (FUN_00d17f64)
#define LOAD_BITS 0x80008u      // bits 3 and 19: a load runs
#define TITLE_BIT 0x100u        // bit 8 also marks the title screen, whose own event it is
#define ROOT_GOT 0x1b70af8      // the game's root object: the pointer stored here (the title object and its screen hang off it)
#define ROOT_VTABLE 0x1ab7728   // its vtable
#define COVER_MAX_NS 30000000000ull   // the longest the presents are skipped
#define SCREEN_WAIT_NS 10000000000ull // the longest the title's UI screen is looked for and told to close
#define TITLE_WAIT_NS 300000000000ull // the longest the run waits for the title's world to be ready
#define START_WAIT_NS 120000000000ull // the longest the run waits for the scenario's event to begin
#define END_CLEAR_NS 250000000ull     // how long the event bits stay clear before the cutscene counts as over
#define SCREEN_GONE_WAIT_NS 20000000000ull // the longest the cover waits for the loading screen once the event began
#define SCREEN_GONE_PRESENTS 4        // presents after the loading screen's count reaches 0 before the cover ends: the
                                      // next one or two still show the loading screen (frames already in flight)

static int armed, installed;
static volatile int started;    // the hook has made the transition (game thread), or given up
static volatile int failed;     // the scenario could not be started: the run ends with exit code 1
static volatile int cover;      // the host presents are skipped (event_theater_cover)
static uint64_t start_ns;
static uint64_t hook_addr;
static uint8_t *params;         // FUN_00d66ec0's block, guest-visible

// The world's state block, or 0 when the chain does not resolve: the realtime patch set stores the frame-step object
// to the patch page's +0x70 (recomp/patches-upd.txt), whose +0x208 is the world and the world's +0x678 the state.
static uint64_t world_state(void) {
    uint8_t *page = rt_patch_page();
    uint64_t obj = 0, world = 0, state = 0;
    if (!page) return 0;
    memcpy(&obj, page + 0x70, 8);
    if (!obj || !plat_mem_read(obj + 0x208, &world, 8) || !world || !plat_mem_read(world + 0x678, &state, 8)) return 0;
    return state;
}

// The world's state word and its loading-screen count. 0 when the chain does not resolve.
static int world_words(uint32_t *word, uint32_t *screen) {
    uint64_t state = world_state();
    if (!state || !plat_mem_read(state + 0xa8 + 0xe8, word, 4) || !plat_mem_read(state + 0xa8 + 0xd8, screen, 4))
        return 0;
    return 1;
}

// ---- The weather and the time of day of a scenario's events (XC3_EVENT_WEATHER, XC3_EVENT_CLOCK) ----
//
// The menu's block carries the first event's weather and clock, which FUN_00d18730 sets once (weather by main+0x45101c,
// clock by main+0x4456f0, the clock component of the world's state at +0x34 hour, +0x36 minute). Each event of the chain
// then runs the area's set-up (area_setup, main+0x3ce314) before it begins, which applies the event's own weather and
// time: the event's keys (main+0x3ce63c) when it has them, else its weather list. The list is a mask in the area's
// data (+0x2fc, built from the event row's weatherA/B/C); the set-up draws one of the mask's weather ids with the game's
// generator (main+0x3ce5bc to main+0x3ce634: rng(n) of main+0x126d860, an mt19937 seeded from nn::os::GetSystemTick), so
// an event with two weathers (weatherA 1, weatherB 5: 19 events of 2.2.1, scenario 68 among them) has either, per run.
// An event whose row has no weather leaves the world's, an event with no clock the world's clock, which every event
// row but one (clockStop) stops while it plays: the clock is the block's, then each event's own.
//
// With the options set, an Event Theater run (--event-theater) takes the weather from the list in place of the draw
// (the draw is still made, so the generator's other users see the same stream) and the clock from the option:
//   XC3_EVENT_WEATHER=A | B | <weather id>   A is the first weather of the event's list (the lowest id: weatherA), B the
//                                            second (A when the event has one); an id the event's list does not hold is
//                                            not forced on it (A is taken); the first event's block gets A or B of its
//                                            own row, or the id (weather 1 when the row has none and A or B is asked)
//   XC3_EVENT_CLOCK=<hh:mm>                   the block's clock, and every event's after its own set-up
// Without them nothing changes: the two patch sites (patch set evcond) are only switched on when an option is set, and
// run the game's own instructions otherwise. XC3_EVENT_LOG writes one "conditions" line per area set-up with the event,
// the weather, how it was chosen and the clock.
#define COND_PICK_HOOK 0xee8   // @call:ee8, main+0x3ce608: bl rng
#define COND_END_HOOK 0xef0    // @call:ef0, main+0x3ce3f0: ldr x8, [x19, #8], where the weather and time part ends
#define COND_TIME_GOT 0x1b4bb20      // the world's clock component: the index at the pointer stored here, in the array at state+0x198
#define COND_WEATHER_GOT 0x1b507f8   // the same for the weather component
#define COND_RNG_FN 0x126d860
#define COND_CLOCK_SET_FN 0x4456f0   // (clock component, hour, minute, 1)

typedef struct { int kind; unsigned id; } WeatherOpt;   // kind: 0 none, 1 A, 2 B, 3 an id
static WeatherOpt weather_opt(void) {
    static int parsed;
    static WeatherOpt o;
    if (!parsed) {
        const char *e = cfg_get("XC3_EVENT_WEATHER");
        if (e && *e) {
            if ((e[0] == 'A' || e[0] == 'a') && !e[1]) o.kind = 1;
            else if ((e[0] == 'B' || e[0] == 'b') && !e[1]) o.kind = 2;
            else if (atoi(e) > 0) o.kind = 3, o.id = (unsigned)atoi(e);
            else rt_log("event conditions: XC3_EVENT_WEATHER=%s is not A, B or a weather id; ignored", e);
        }
        parsed = 1;
    }
    return o;
}

// The clock of XC3_EVENT_CLOCK as hour * 60 + minute, -1 when it is not set.
static int time_opt(void) {
    static int parsed, t = -1;
    if (!parsed) {
        const char *e = cfg_get("XC3_EVENT_CLOCK");
        unsigned h, m;
        if (e && *e) {
            if (sscanf(e, "%u:%u", &h, &m) == 2 && h < 24 && m < 60) t = (int)(h * 60 + m);
            else rt_log("event conditions: XC3_EVENT_CLOCK=%s is not hh:mm; ignored", e);
        }
        parsed = 1;
    }
    return t;
}

// The first event's weather and clock in the block (v: scenario, event, weather, hour, minute; weather_b the row's weatherB).
static void cond_start(uint16_t *v, uint16_t weather_b) {
    WeatherOpt o = weather_opt();
    if (o.kind == 3) v[2] = (uint16_t)o.id;
    else if (o.kind == 2 && weather_b) v[2] = weather_b;
    else if (o.kind && !v[2]) v[2] = 1;
    int t = time_opt();
    if (t >= 0) v[3] = (uint16_t)(t / 60), v[4] = (uint16_t)(t % 60);
}

static uint64_t world_comp(uint64_t got_off) {
    uint64_t st = world_state(), got = 0, arr = 0, comp = 0;
    int32_t idx = -1;
    if (!st || !plat_mem_read(MOD_MAIN_BASE + got_off, &got, 8) || !got || !plat_mem_read(got, &idx, 4) || idx < 0 ||
        idx >= 64 || !plat_mem_read(st + 0x198, &arr, 8) || !arr || !plat_mem_read(arr + (uint64_t)idx * 8, &comp, 8))
        return 0;
    return comp;
}

static char cond_how[64];   // how the weather of the area set-up in progress was chosen, "" when it was not drawn

// Replaces bl main+0x126d860 (x0 = the number of weathers in the event's list, the ids ascending at sp+0x18).
static void cond_pick(Cpu *c) {
    static GuestFn rng;
    if (!rng && !(rng = rt_dispatch_lookup(MOD_MAIN_BASE + COND_RNG_FN))) rt_fatal("event conditions: no function at main+%#x", COND_RNG_FN);
    uint32_t n = (uint32_t)c->x[0], list[32] = {0};
    if (n > 32) n = 32;
    for (uint32_t i = 0; i < n; i++) plat_mem_read(c->sp + 0x18 + 4 * i, &list[i], 4);
    rng(c);   // the game's draw, whatever the options say
    uint32_t r = (uint32_t)c->x[0];
    snprintf(cond_how, sizeof cond_how, "draw %u of %u", r, n);
    WeatherOpt o = weather_opt();
    if (!o.kind || !rt_config()->event_theater || !n) return;
    uint32_t pick = 0;
    if (o.kind == 1) snprintf(cond_how, sizeof cond_how, "option A of %u", n);
    else if (o.kind == 2) {
        pick = n > 1;
        snprintf(cond_how, sizeof cond_how, pick ? "option B of %u" : "option B, not offered: A", n);
    } else {
        uint32_t i;
        for (i = 0; i < n && list[i] != o.id; i++) {}
        if (i < n) pick = i, snprintf(cond_how, sizeof cond_how, "option id %u of %u", o.id, n);
        else snprintf(cond_how, sizeof cond_how, "option id %u, not offered: A", o.id);
    }
    c->x[0] = pick;
}

// Replaces ldr x8, [x19, #8] at the end of the area set-up's weather and time part (x19 the set-up's track, [x19 + 8]
// its event). Sets the clock of XC3_EVENT_CLOCK and writes the conditions line.
static void cond_end(Cpu *c) {
    uint64_t ev = 0;
    plat_mem_read(c->x[19] + 8, &ev, 8);
    int t = time_opt();
    if (t >= 0 && rt_config()->event_theater) {
        uint64_t clock = world_comp(COND_TIME_GOT);
        if (clock) {
            uint64_t save[19];
            memcpy(save, c->x, sizeof save);
            rt_call(c, MOD_MAIN_BASE + COND_CLOCK_SET_FN, 4, clock, (uint64_t)(t / 60), (uint64_t)(t % 60), 1ull);
            memcpy(c->x, save, sizeof save);
        }
    }
    c->x[8] = ev;   // the load this site replaces
    uint8_t keyed = 0;
    plat_mem_read(c->sp + 0x14, &keyed, 1);   // area_setup's flag: the event's own keys set the weather
    if (cfg_get("XC3_EVENT_LOG") && strcmp(cfg_get("XC3_EVENT_LOG"), "0")) {
        char name[32] = "";
        event_log_event_name(ev, name, sizeof name);
        uint64_t clock = world_comp(COND_TIME_GOT), weather = world_comp(COND_WEATHER_GOT);
        uint16_t h = 0, m = 0;
        uint32_t w = 0;
        if (clock) plat_mem_read(clock + 0x34, &h, 2), plat_mem_read(clock + 0x36, &m, 2);
        if (weather) plat_mem_read(weather + 0xf58, &w, 4);
        event_log_note("conditions %s: weather %u (%s), clock %02u:%02u", name[0] ? name : "?", w,
                       cond_how[0] ? cond_how : keyed ? "the event's keys" : "inherited", h, m);
    }
    cond_how[0] = 0;
}

// XC3_EVENT_LOG: a line when the world's clock changes minute (cond_end writes the conditions at each event's set-up; a clock
// that runs between them, or that an event's keys move, shows here). Called once per present.
static void cond_clock_tick(void) {
    static int on = -1, last = -1;
    if (on < 0) on = cfg_get("XC3_EVENT_LOG") && strcmp(cfg_get("XC3_EVENT_LOG"), "0");
    if (!on) return;
    uint64_t clock = world_comp(COND_TIME_GOT);
    uint16_t h = 0, m = 0, sec = 0;
    if (!clock || !plat_mem_read(clock + 0x34, &h, 2) || !plat_mem_read(clock + 0x36, &m, 2)) return;
    plat_mem_read(clock + 0x38, &sec, 2);
    if ((int)(h * 60 + m) == last) return;
    last = h * 60 + m;
    event_log_note("clock %02u:%02u:%02u", h, m, sec);
}

// The set is switched on for an --event-theater run that gives an option (event_theater_init).
static void cond_init(void) {
    int set = rt_patch_set("evcond");
    if (set < 0) return;
    rt_register_host((uint64_t)(uintptr_t)rt_patch_page() + COND_PICK_HOOK, cond_pick);
    rt_register_host((uint64_t)(uintptr_t)rt_patch_page() + COND_END_HOOK, cond_end);
    // Only for --event-theater runs that are given an option: rt_patches_init reads XC3_EVENT_COND from the environment and
    // the settings file, and this overrides it either way.
    int on = rt_config()->event_theater && (weather_opt().kind || time_opt() >= 0);
    if (rt_patch_enabled(set) && !on) rt_log("event theater: XC3_EVENT_COND is ignored: patch set evcond is only for --event-theater runs");
    rt_patch_switch(set, on);
    if (on) rt_log("event theater: patch set evcond on (XC3_EVENT_WEATHER or XC3_EVENT_CLOCK given)");
}

// A loaded BDAT table, as FUN_00d1269c reads it: row count at +0xc, first ID at +0x10, rows at +0x20, row size at
// +0x24, strings at +0x28.
typedef struct { uint64_t at; uint32_t count, base, rows, size; } Table;

static int table_get(Cpu *c, uint64_t set, uint32_t number, Table *t) {
    uint64_t holder = rt_call(c, MOD_MAIN_BASE + TABLE_FN, 2, set, (uint64_t)number);
    if (!holder || !plat_mem_read(holder + 0x18, &t->at, 8) || !t->at) return 0;
    return plat_mem_read(t->at + 0xc, &t->count, 4) && plat_mem_read(t->at + 0x10, &t->base, 4) &&
           plat_mem_read(t->at + 0x20, &t->rows, 4) && plat_mem_read(t->at + 0x24, &t->size, 4);
}

// The row of id, 0 when the table does not have it.
static uint64_t table_row(const Table *t, uint32_t id) {
    if (id < t->base || id - t->base >= t->count) return 0;
    return t->at + t->rows + (uint64_t)(id - t->base) * t->size;
}

static uint16_t rd16(uint64_t a) {
    uint16_t v = 0;
    plat_mem_read(a, &v, 2);
    return v;
}

// Fill the block for scenario id. 0 with a log line when a table or a row is missing.
static int build_params(Cpu *c, uint64_t handle, unsigned id, int dlc) {
    uint64_t set = rt_call(c, MOD_MAIN_BASE + BDAT_FN, 1, handle);
    Table scn, ev;
    if (!set || !table_get(c, set, dlc ? SCN_TABLE_DLC : SCN_TABLE, &scn) || !table_get(c, set, EV_TABLE, &ev)) {
        rt_log("event theater: the game's scenario or event table is not loaded");
        return 0;
    }
    if (ev.base != EV_BASE || ev.size != EV_ROW) {
        rt_log("event theater: table %#x is not EVT_listEv (first id %u, rows of %u bytes)", EV_TABLE, ev.base, ev.size);
        return 0;
    }
    uint64_t srow = table_row(&scn, id);
    if (!srow) {
        rt_log("event theater: no scenario %u (the %s table has ids %u to %u)", id, dlc ? "Future Redeemed" : "main",
               scn.base, scn.base + scn.count - 1);
        return 0;
    }
    uint16_t event = rd16(srow + (dlc ? 14 : 16));
    uint64_t erow = table_row(&ev, event);
    if (!erow) {
        rt_log("event theater: scenario %u's event %u is not in EVT_listEv", id, event);
        return 0;
    }
    uint16_t v[5] = {(uint16_t)id, event, rd16(erow + 56), rd16(erow + 62), rd16(erow + 64)};
    cond_start(v, rd16(erow + 58));
    memset(params, 0, PARAMS_SIZE);
    memcpy(params, v, sizeof v);
    rt_log("event theater: scenario %u, event %u, weather %u, clock %02u:%02u", id, event, v[2], v[3], v[4]);
    return 1;
}

// ---- Finding the title object and its UI screen by pointer paths (2.2.1)
//
// Both hang off the game's root object, the one main+0x1b70af8 points to (its vtable is main+0x1ab7728; it is allocated
// at boot and stays). Read from runs of the title under a pointer search over the guest's heap and image:
//
//   title: root +0x28 -> the world's scene object (the one the title's +0x18 names), its +0x68 -> a task group whose +0x50
//          is the sentinel of an intrusive list with the title in it: a node is {prev, next, ...}, the sentinel's +0 is
//          the last node and its +8 the first, and the title's node is at title + 8, so the title is the first node - 8.
//   UI screen: root +0x60 -> the UI manager, its +0x1b0 -> a list of live objects (22 at the title) whose sentinel is
//          at +8; a screen's node is at screen + 0xa8 (nodes of other kinds sit at other offsets). The title's screen is
//          the one of SCREEN_VTABLE whose request (+0xc8) is the title's (title+0xb0).
//
// An object that is not there yet (before the title exists) reads as 0 and is tried again at the next present; a root
// object whose vtable is not main+0x1ab7728 means another build of the game, and is reported once.
static int layout_bad;

static uint64_t rd64(uint64_t a) {
    uint64_t v = 0;
    return a && plat_mem_read(a, &v, 8) ? v : 0;
}

static uint64_t root_object(void) {
    uint64_t root = rd64(MOD_MAIN_BASE + ROOT_GOT);
    if (!root) return 0;
    uint64_t vt = rd64(root);
    if (vt != MOD_MAIN_BASE + ROOT_VTABLE) {
        if (!layout_bad)
            rt_log("event theater: the game's root object %#llx (main+%#x) has vtable %#llx, not main+%#x: this is not the "
                   "2.2.1 layout the title is found by", (unsigned long long)root, ROOT_GOT, (unsigned long long)vt,
                   ROOT_VTABLE);
        layout_bad = 1;
        return 0;
    }
    return root;
}

// The title object (vtable TITLE_VTABLE, a title mode at +0x228 the boot handler's phases show), or 0.
static uint64_t title_object(void) {
    uint64_t root = root_object();
    if (!root) return 0;
    uint64_t group = rd64(rd64(root + 0x28) + 0x68), sentinel = rd64(group + 0x50);
    if (!sentinel) return 0;
    uint64_t node = rd64(sentinel + 8);
    for (int n = 0; node && node != sentinel && n < 16; n++, node = rd64(node + 8)) {
        int32_t mode = 0;
        if (rd64(node - 8) != MOD_MAIN_BASE + TITLE_VTABLE || !plat_mem_read(node - 8 + 0x228, &mode, 4)) continue;
        if (mode == 0x11 || mode == 9 || mode == 0xc || mode == 2) return node - 8;
    }
    return 0;
}

// The title's UI screen: the object of SCREEN_VTABLE whose request (+0xc8) is the title's (title+0xb0), or 0. The
// screen's update (FUN_00aa8b6c) returns its byte +0x60, and the UI closes a screen whose update returned 1: choosing
// Event Theater in the title's menu sets it (FUN_00aaaae8, result 5).
static uint64_t title_screen(uint64_t title) {
    uint64_t req = rd64(title + 0xb0), root = root_object();
    uint64_t list = root ? rd64(rd64(root + 0x60) + 0x1b0) : 0;
    if (!req || !list) return 0;
    uint64_t sentinel = list + 8, node = rd64(sentinel + 8);
    for (int n = 0; node && node != sentinel && n < 64; n++, node = rd64(node + 8))
        if (rd64(node - 0xa8) == MOD_MAIN_BASE + SCREEN_VTABLE && rd64(node - 0xa8 + 0xc8) == req) return node - 0xa8;
    return 0;
}

// The title's Event Theater transition without the menu (see the top of this file). x0 is the title object.
static void leave_title(Cpu *c, uint64_t title) {
    uint64_t world = *(volatile uint64_t *)(uintptr_t)(title + 0x18);
    uint64_t handle = *(volatile uint64_t *)(uintptr_t)(world + 8);
    // The state word, as FUN_00e89538 finds it from the handle: [[handle] + 0x678] + 0xa8 + 0xe8.
    uint64_t game = 0, state = 0;
    if (!plat_mem_read(handle, &game, 8) || !game || !plat_mem_read(game + 0x678, &state, 8) || !state) {
        rt_log("event theater: the game's state block is not there");
        failed = 1;
        return;
    }
    volatile uint32_t *word = (volatile uint32_t *)(uintptr_t)(state + 0xa8 + 0xe8);
    if (!build_params(c, handle, rt_config()->event_theater, (*word & DLC_BIT) != 0)) {
        failed = 1;
        return;
    }
    rt_call(c, MOD_MAIN_BASE + LEAVE_FN, 1, title);
    *word |= THEATER_BIT;
    rt_call(c, MOD_MAIN_BASE + PLAY_FN, 2, handle, (uint64_t)(uintptr_t)params);
    rt_log("event theater: the title's event ended, the Event Theater mode set and the play task asked for (state %08x)",
           *word);
}

// The title's UI screen closes as after a choice in its menu, but without a result: the title's own handler for the
// result (FUN_00d3628c) would take the Event Theater menu's path. The boot handler's last update only queues the
// screen's opening, so the present path looks for it from then on and sets its byte +0x60 until the screen is gone
// (its update clears the byte when it enters a state). Returns 1 once there is nothing left to do.
static int close_title_screen(uint64_t title, uint64_t now) {
    static uint64_t screen, last, first;
    if (!first) first = now;
    if (now - first > SCREEN_WAIT_NS) {
        rt_log("event theater: the title's UI screen %s", screen ? "did not close" : "was not found");
        return 1;
    }
    if (!screen) {
        if (last && now - last < 20000000ull) return 0;
        last = now;
        if (!(screen = title_screen(title))) return 0;
        rt_log("event theater: the title's UI screen %#llx found after %.2f s", (unsigned long long)screen,
               (now - first) / 1e9);
    }
    uint64_t v = 0;
    if (!plat_mem_read(screen, &v, 8) || v != MOD_MAIN_BASE + SCREEN_VTABLE) {
        rt_log("event theater: the title's UI screen closed after %.2f s", (now - first) / 1e9);
        return 1;
    }
    *(volatile uint8_t *)(uintptr_t)(screen + 0x60) = 1;
    return 0;
}

// The title's state handler in place of the boot handler (or the idle one, when the hook went in late).
static void title_hook(Cpu *c) {
    uint64_t title = arg_x(c, 0);
    volatile uint64_t *rec = (volatile uint64_t *)(uintptr_t)(title + 0x58);
    if (!started) {
        // The boot handler waits for the title's world, then releases the title's hold on the loading screen, starts
        // the title's fade-in and installs the idle handler in the record. Until then the hook stays in the record.
        uint64_t next = MOD_MAIN_BASE + BOOT_FN;
        int booting = *(volatile int *)&installed == 1;   // 1: the hook took the boot handler's place
        if (booting) {
            rt_call(c, next, 1, title);
            if (*rec == hook_addr) {
                ret_x(c, 0);
                return;
            }
            *rec = hook_addr;
        }
        cover = 1;   // the title's fade-in starts now: from here the display keeps the loading screen's last frame
        start_ns = plat_now_ns();
        rt_log("event theater: the title's world is ready");
        leave_title(c, title);
        started = 1;
    }
    *rec = MOD_MAIN_BASE + PARK_FN;   // the title's own state under the Event Theater: the hook is not called again
    ret_x(c, 0);
}

// nvn_api_obj.c nvnQueuePresentTexture: 1 while the host presents are skipped, from the title's fade-in until the
// scenario's event begins, so the display keeps the boot loading screen and the title is not seen.
int event_theater_cover(void) { return cover; }

// ---- The event clock (XC3_SHOTS=e<lo>-<hi>:<step>, boot.c series_shot) ----
//
// The game time (the steps the game took, frame_rate.c frame_step_game_us) the scenario has spent on screen, from the
// first present after its event began that finds the loading screen gone; -1 before. A step taken while a load runs or
// the loading screen is up is left out, and so is one taken while no event updates and no movie plays (event_clock: the
// waits between the parts of the chain), so the clock stands still across a load inside the scenario's chain and a
// load of any length leaves the cutscene's later pictures at the same clock value. Two runs at different frame rates
// are captured at the same moments of the cutscene by it. The world clock does not serve: a cutscene held at 30 fps
// adds nothing to it.
//
// The clock counts the event updates the game makes, which needs the patch set evclock: its site is the call of
// event_frame_time (main+0x1249b08) that every event update makes, and the hook counts the call and multiplies as the
// instruction it replaces does. The set is switched on for an --event-theater run that takes shots by the clock or
// writes the cutscene log (event_theater_init); otherwise the clock does not run.
static volatile int64_t ev_us = -1;
static _Atomic uint64_t event_updates;   // calls of event_frame_time: one per event update
static int clock_on;

int64_t event_theater_clock_us(void) { return ev_us; }

#define UPDATE_HOOK 0xf90   // @call:f90, main+0x1249b60: fmul s0, s0, s1 after the call of event_frame_time

// Replaces fmul s0, s0, s1: the product the instruction makes, with the count.
static void update_count(Cpu *c) {
    atomic_fetch_add_explicit(&event_updates, 1, memory_order_relaxed);
    float a, b;
    memcpy(&a, &c->v[0], 4);
    memcpy(&b, &c->v[1], 4);
    a *= b;
    uint32_t w;
    memcpy(&w, &a, 4);
    c->v[0] = w;   // as the fmul it replaces, which clears the rest of the vector register
}

// The running event time (XC3_SHOTS=v<lo>-<hi>:<step>, boot.c series_shot): where the cutscene is, counted in the
// events' own time instead of the game steps the clock above sums. Within a part (an event of the scenario's chain) it
// is the event's time (event_log.c sync_step, the frame block's +0x10), which follows the sound and so differs from the
// clock by the jumps an event makes when it waits for a movie or sound; each new event that begins updating
// (event_log.c tracks_pass) adds the length of the part before it, the last time that part's event reached. It
// therefore stands still where the event time does (between parts, a movie, a hold) and never goes back, so a shot
// schedule on it takes every due position once, and two runs at different frame rates reach the same position at the
// same point of the cutscene. Events that begin before the event clock starts (the title's own) only rename the first
// part. The values are written by the game thread and read by the present thread; a torn pair is one frame stale.
static _Atomic int64_t v_base_us, v_cur_us;   // the parts before, and the current part's event time so far
static _Atomic int v_part = -1;
static char v_name[40];
static uint64_t v_player, v_prev_player;   // the player that steps the current part's event, and the previous part's

void event_theater_part_begin(const char *name) {
    int part = atomic_load_explicit(&v_part, memory_order_relaxed);
    int64_t cur = atomic_load_explicit(&v_cur_us, memory_order_relaxed);
    if (ev_us >= 0 && part >= 0 && cur > 0) {   // a part that ran (an event that begins and moves no time is only renamed)
        atomic_store_explicit(&v_base_us, atomic_load_explicit(&v_base_us, memory_order_relaxed) + cur, memory_order_relaxed);
        atomic_store_explicit(&v_cur_us, 0, memory_order_relaxed);
        part++;
    } else if (part < 0) {
        part = 0;
    }
    // The new event's player is the first one that steps after this begin and is not the previous part's: the previous
    // event goes on updating for a few frames (its player's time stands where it ended) and must not move the new part.
    v_prev_player = v_player ? v_player : v_prev_player;
    v_player = 0;
    snprintf(v_name, sizeof v_name, "%s", name);
    atomic_store_explicit(&v_part, part, memory_order_release);
}

void event_theater_part_time(uint64_t player, float t) {
    if (ev_us < 0 || t < 0 || atomic_load_explicit(&v_part, memory_order_relaxed) < 0) return;
    if (!v_player) {
        if (player == v_prev_player) return;
        v_player = player;
    } else if (player != v_player) {
        return;
    }
    int64_t us = (int64_t)((double)t * 1e6 + 0.5);
    if (us > atomic_load_explicit(&v_cur_us, memory_order_relaxed)) atomic_store_explicit(&v_cur_us, us, memory_order_relaxed);
}

int64_t event_theater_vtime_us(void) {
    if (ev_us < 0 || atomic_load_explicit(&v_part, memory_order_acquire) < 0) return -1;
    return atomic_load_explicit(&v_base_us, memory_order_relaxed) + atomic_load_explicit(&v_cur_us, memory_order_relaxed);
}

int event_theater_part_info(char *name, unsigned cap, int64_t *in_part_us) {
    int part = atomic_load_explicit(&v_part, memory_order_acquire);
    snprintf(name, cap, "%s", part >= 0 ? v_name : "");
    *in_part_us = atomic_load_explicit(&v_cur_us, memory_order_relaxed);
    return part;
}

// Frame times while the event clock runs: the wall time between presents, in 0.1 ms bins, logged at the end of the run
// (finish). A present that a screenshot was taken in or after (boot.c series_shot: a GPU finish, a readback and a PNG
// encode on the present path) is left out, and so is the first present after a load. A frame in which no event updated
// and no movie frame came is held back: it counts once activity follows (an uncapped present often falls between two
// event updates), and is left out when the clock pauses or ends after it instead. The frame that ends an event, which
// tears it down (about 200 ms at any frame rate), is one of those.
#define FT_BINS 5000   // up to 500 ms; slower frames land in the last bin
static uint32_t ft_hist[FT_BINS];
static uint64_t ft_n, ft_shot, ft_idle, ft_max_ns, ft_last_ns;
#define FT_HELD 256
static uint64_t ft_held[FT_HELD];   // frames without activity since the last active one (ns)
static int ft_nheld;

static void ft_add(uint64_t f) {
    uint64_t b = f / 100000ull;
    ft_hist[b < FT_BINS ? b : FT_BINS - 1]++;
    ft_n++;
    if (f > ft_max_ns) ft_max_ns = f;
}

static void ft_drop_held(void) { ft_idle += (uint64_t)ft_nheld, ft_nheld = 0; }
static volatile int ft_shot_flag;

void event_theater_shot_taken(void) { ft_shot_flag = 1; }

static double ft_pct(double p) {
    uint64_t want = (uint64_t)(p * (double)ft_n + 0.5), acc = 0;
    if (want < 1) want = 1;
    for (int b = 0; b < FT_BINS; b++)
        if ((acc += ft_hist[b]) >= want) return (b + 0.5) * 0.1;
    return FT_BINS * 0.1;
}

static void ft_log(void) {
    if (!ft_n) return;
    rt_log("event theater: frame times on screen: %llu frames (%llu with a shot and %llu at the end of a part left "
           "out), median %.2f ms, p95 %.2f ms, p99 %.2f ms, max %.1f ms", (unsigned long long)ft_n,
           (unsigned long long)ft_shot, (unsigned long long)ft_idle, ft_pct(0.5), ft_pct(0.95), ft_pct(0.99),
           ft_max_ns / 1e6);
}

// Whether the scenario's picture is moving on: an event updated since the previous present (event_updates), or a movie
// frame was handed to the game within MOVIE_GAP_NS (movies run on the host clock at their own rate, so an uncapped
// present often falls between two of their frames). Between two events of the chain, or between an event and a movie,
// neither holds while the game prepares the next part, and how long that takes depends on the frame rate and on whether
// the data is in the file cache.
#define MOVIE_GAP_NS 50000000ll
#define PAUSE_AFTER_US 100000ll   // game time with neither before the clock stops: an uncapped present can fall between
                                  // two event updates, and a hitch can hold one back, without the event standing still

// The event clock's value at the last present with activity (an event update or a movie frame), and the presents since
// it that had none. The clock runs on through those (the teardown frames of a part: two at 30 fps, about 67 ms, a few
// ms uncapped) until it pauses or the run ends, so its end lags the cutscene's last picture by a frame-rate dependent
// amount; the last activity does not.
static int64_t active_ev;
static uint32_t idle_since;

static void log_last_activity(const char *where) {
    rt_log("event theater: last activity at %.3f s (%u frames after it left out)%s", active_ev / 1e6, idle_since, where);
}

static void event_clock(int playing, uint32_t word, uint32_t screen) {
    static int64_t last_world = -1, paused_us, active_w = -1;
    static int paused;
    static uint64_t last_updates;
    int64_t w = (int64_t)frame_step_game_us();
    int64_t d = last_world >= 0 && w >= last_world ? w - last_world : 0;
    last_world = w;
    uint64_t upd = atomic_load_explicit(&event_updates, memory_order_relaxed);
    int updated = upd != last_updates;
    last_updates = upd;
    int64_t mv = movie_last_frame_ns();
    int active = updated || (mv && (int64_t)kern_now_ns() - mv < MOVIE_GAP_NS);
    if (!playing || screen || (word & LOAD_BITS) == LOAD_BITS) {
        ft_last_ns = 0;
        return;
    }
    if (ev_us < 0) {
        ev_us = 0;
        active_w = w, active_ev = 0;
        ft_last_ns = plat_now_ns();
        rt_log("event theater: the event clock starts (game time %.3f s)", w / 1e6);
        return;
    }
    if (!active && w - active_w >= PAUSE_AFTER_US) {
        // Between the parts of the scenario: the clock goes back to where the last activity left it and stands still,
        // and the frame times leave these presents out.
        if (!paused) paused = 1, ev_us = active_ev, log_last_activity(", the clock pauses");
        ft_drop_held();
        ft_last_ns = 0;
        return;
    }
    if (paused && active) {
        paused = 0;
        paused_us += w - active_w;
        rt_log("event theater: the event clock ran again at %.3f s after %.3f s of game time with no event update and "
               "no movie frame (%.3f s in all)", ev_us / 1e6, (w - active_w) / 1e6, paused_us / 1e6);
    }
    if (paused) return;
    ev_us += d;
    if (active) active_w = w, active_ev = ev_us, idle_since = 0;
    else idle_since++;
    uint64_t now = plat_now_ns();
    if (ft_last_ns && ft_shot_flag) ft_shot++;
    else if (ft_last_ns && !active) {   // held until activity follows or the clock pauses
        if (ft_nheld == FT_HELD) ft_add(ft_held[0]), memmove(ft_held, ft_held + 1, sizeof ft_held[0] * (FT_HELD - 1)), ft_nheld--;
        ft_held[ft_nheld++] = now - ft_last_ns;
    } else if (ft_last_ns) {
        for (int i = 0; i < ft_nheld; i++) ft_add(ft_held[i]);
        ft_nheld = 0;
        ft_add(now - ft_last_ns);
    }
    ft_shot_flag = 0;
    ft_last_ns = now;
}

// Whether this run wants the event clock: it takes shots by the clock or by the running event time, or writes the cutscene
// log, whose lines start with the clock.
static int clock_wanted(void) {
    const char *s = cfg_get("XC3_SHOTS"), *l = cfg_get("XC3_EVENT_LOG");
    return (s && (s[0] == 'e' || s[0] == 'v')) || (l && *l && strcmp(l, "0"));
}

static void clock_init(void) {
    int set = rt_patch_set("evclock");
    if (set < 0) return;
    rt_register_host((uint64_t)(uintptr_t)rt_patch_page() + UPDATE_HOOK, update_count);
    // The set is only for --event-theater runs: rt_patches_init reads XC3_EVENT_UPDATES from the environment and the
    // settings file, and this overrides it either way.
    int on = rt_config()->event_theater && clock_wanted();
    if (rt_patch_enabled(set) && !on) rt_log("event theater: XC3_EVENT_UPDATES is ignored: patch set evclock is only for --event-theater runs");
    rt_patch_switch(set, on);
    if (!on) return;
    clock_on = 1;
    movie_track_frames(1);   // the movie frames the clock tells activity by are only timestamped in these runs
    rt_log("event theater: patch set evclock on (the event clock runs)");
}

// boot.c, before hostfn_seal.
void event_theater_init(void) {
    clock_init();
    cond_init();
    if (!rt_config()->event_theater) return;
    params = mem_kernel_alloc(PARAMS_SIZE, 16);
    hook_addr = hostfn_register("<event theater title>", title_hook);
    armed = 1;
}

static void finish(int code, const char *why) {
    cover = 0;
    ft_drop_held();
    ft_log();
    if (ev_us >= 0) {
        log_last_activity(", the run ends");
        rt_log("event theater: the event clock ends at %.3f s", ev_us / 1e6);
        char pn[40];
        int64_t in_part;
        int part = event_theater_part_info(pn, sizeof pn, &in_part);
        if (part >= 0)
            rt_log("event theater: the running event time ends at %.3f s, in part %d %s at %.3f s", event_theater_vtime_us() / 1e6,
                   part, pn, in_part / 1e6);
    }
    rt_log("event theater: %s; the run ends", why);
    rt_finish_run(code);
}

// Once a present: put the hook in the title's record, then follow the scenario's event bits to the end.
static void tick(uint32_t word, uint32_t screen) {
    cond_clock_tick();
    static uint64_t title, cover_ns, clear_ns, play_ns;
    static int done, loaded, playing, screen_done, gone;
    uint64_t now = plat_now_ns();
    if (done) return;
    if (started && !failed && !screen_done) screen_done = close_title_screen(title, now);
    if (!installed) {
        if (!(word & TITLE_BIT)) return;
        if (!title && !(title = title_object())) {
            if (layout_bad) { done = 1; finish(1, "the game's layout is not the one the title is found by"); }
            return;
        }
        uint64_t h = 0;
        if (!plat_mem_read(title + 0x58, &h, 8) || (h != MOD_MAIN_BASE + BOOT_FN && h != MOD_MAIN_BASE + IDLE_FN)) return;
        // A compare-and-swap: the boot handler's last update may install the idle handler.
        int boot = h == MOD_MAIN_BASE + BOOT_FN;
        installed = boot ? 1 : 2;   // before the swap: the hook's first call reads it
        if (plat_cas64((volatile int64_t *)(uintptr_t)(title + 0x58), (int64_t)hook_addr, (int64_t)h) != (int64_t)h) {
            installed = 0;
            return;
        }
        rt_log("event theater: the title %#llx runs handler %#llx; scenario %u starts once the title's world is ready",
               (unsigned long long)title, (unsigned long long)(h - MOD_MAIN_BASE), rt_config()->event_theater);
        return;
    }
    if (!started) return;
    if (!cover_ns) cover_ns = now;
    if (failed) { done = 1; finish(1, "the scenario could not be started"); return; }
    // The title's event clears bit 8 within a frame or two of message 7, so bit 8 after the scenario's load is its own.
    if ((word & LOAD_BITS) == LOAD_BITS) loaded = 1;
    int event = loaded && (word & LOAD_BITS) != LOAD_BITS && (word & EVENT_BITS);
    if (event && !playing) {
        playing = 1;
        play_ns = now;
        rt_log("event theater: the cutscene plays (state %08x, loading screen %u)", word, screen);
    }
    // The cover ends once the scenario's event has begun and the game's loading screen is gone. The load under Event
    // Theater mode leaves the world on screen, and the event sets its bits while the loading screen is still up: until
    // the screen goes the game draws the title's world and then the scenario's field, without the event's characters
    // and with the loading icon, and a movie event's pictures only show after it (scenarios 1, 2 and 4: 0.2 to 0.6 s).
    // From there the display shows the event's own picture: an in-engine event's characters, a movie's first picture.
    // SCREEN_GONE_WAIT_NS after the event began, and COVER_MAX_NS before it, end the cover whatever the screen shows.
    if (clock_on) event_clock(playing, word, screen);
    gone = playing && !screen ? gone + 1 : 0;
    int shown = gone >= SCREEN_GONE_PRESENTS;
    if (cover && (shown || (playing ? now - play_ns > SCREEN_GONE_WAIT_NS : now - cover_ns > COVER_MAX_NS))) {
        cover = 0;
        rt_log("event theater: presents shown again, %.2f s after the title's world was ready%s", (now - cover_ns) / 1e9,
               shown ? ", the cutscene begun and the loading screen gone"
               : playing ? ", the loading screen still up" : "");
    }
    if (!playing) {
        if (now - start_ns > START_WAIT_NS) { done = 1; finish(1, "the scenario's event never began"); }
        return;
    }
    // FUN_00d17f64 ends the playback at the first update that finds the event bits clear; the present path samples the
    // word less exactly, so the bits have to stay clear a little while.
    if (word & EVENT_BITS) { clear_ns = 0; return; }
    if (!clear_ns) clear_ns = now;
    if (now - clear_ns < END_CLEAR_NS) return;
    char why[96];
    snprintf(why, sizeof why, "the cutscene is over, %.1f s after the title's world was ready", (now - start_ns) / 1e9);
    done = 1;
    finish(0, why);
}

// nvnQueuePresentTexture, after frame_step_present: the title's hook goes in, the scenario starts and the run ends from
// here, on the game's state word. A run whose world cannot be read, or whose title never gets ready, ends with code 1.
void event_theater_present(void) {
    static uint64_t first_ns;
    static int gave_up;
    if (!armed || gave_up) return;
    uint64_t now = plat_now_ns();
    if (!first_ns) first_ns = now;
    uint32_t word = 0, screen = 0;
    if (world_words(&word, &screen)) {
        tick(word, screen);
        if (installed || now - first_ns <= TITLE_WAIT_NS) return;
    } else if (now - first_ns <= TITLE_WAIT_NS) {
        return;
    }
    gave_up = 1;
    finish(1, "the title's world was not found (is the realtime patch set on?)");
}
