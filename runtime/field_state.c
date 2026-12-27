// What a field start (--field-at, field_at.c) lacks against a save: a party, story progress and a fixed weather.
//
// XC3_FIELD_PARTY=<id>[,<id>...]: character ids, 1 Noah, 2 Mio, 3 Eunie, 4 Taion, 5 Lanz, 6 Sena, heroes from 7. Monsters
// and NPCs are made around the party's leader, so a field without a party has none where the camera is. Before the jump,
// in the order game_start (main+0xd650f4) has them for a New Game: game_data_reset (main+0x305f3c), the two set-up calls
// after it (main+0x25a174, main+0x25a484), then party_fill (main+0x310574) with the ids. The first id is the leader.
//
// XC3_FIELD_FLAGS=populated: the story progress that puts the NPCs in place. The game data holds every flag in tables by
// width, which game_flag_set (main+0x300d80) indexes; `populated` below lists what is set. Each part is needed: progress
// alone opens a tutorial that pauses the world, and the 1-bit and 2-bit flags without it bring fewer NPCs.
//
// XC3_FIELD_WEATHER=<weather id>: the field draws its weather at random, so two runs can show clear sky and snow haze.
// While the field is in play, a weather (the weather component's +0xf58) other than the id is changed to it through
// weather_change (main+0x450f4c), as an event's own weather key does.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "dispatch.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"

#define RESET_FN (MOD_MAIN_BASE + 0x305f3c)       // game_data_reset, (handle, 0, 0)
#define SETUP_A_FN (MOD_MAIN_BASE + 0x25a174)     // (handle)
#define SETUP_B_FN (MOD_MAIN_BASE + 0x25a484)
#define PARTY_FILL_FN (MOD_MAIN_BASE + 0x310574)  // party_fill, (handle, {u16 ids[16]; u64 count}, 1)
#define FLAG_SET_FN (MOD_MAIN_BASE + 0x300d80)    // game_flag_set, (handle, width, index, value)
#define WEATHER_FN (MOD_MAIN_BASE + 0x450f4c)     // weather_change, (weather component, &id)
#define WEATHER_INDEX (MOD_MAIN_BASE + 0x1b507f8) // points at the component's index in the array at the world state's +0x198
#define PARTY_MAX 7             // six members and the hero
#define PARTY_ROSTER 33         // the playable characters of 2.2.1
#define WEATHER_CHANGES_MAX 50

static const struct { uint32_t width, first, last, value; } populated[] = {
    {16, 1, 1, 1537},      // the story progress, near its end
    {1, 0, 65535, 1},
    {1, 23894, 23894, 0},  // set, it puts a leader placed by XC3_PLAYER_HOLD back on its old spot every update
    {2, 0, 65535, 2},
};

typedef struct { uint16_t ids[16]; uint64_t count; } Party;   // the block party_fill reads

static Party party, *guest_party;
static int flags_on;
static uint32_t weather, *guest_weather;

// "<id>[,<id>...]": 1 with the party filled when it is 1 to PARTY_MAX ids from 1 to PARTY_ROSTER.
static int party_parse(const char *s, Party *p) {
    memset(p, 0, sizeof *p);
    for (;;) {
        char *end;
        const unsigned long v = strtoul(s, &end, 10);
        if (*s < '0' || *s > '9' || !v || v > PARTY_ROSTER || p->count == PARTY_MAX || (*end && *end != ',')) return 0;
        p->ids[p->count++] = (uint16_t)v;
        if (!*end) return 1;
        s = end + 1;
    }
}

// main.c, after field_at_resolve: 0 (with the reason logged) refuses the run.
int field_state_resolve(void) {
    if (!rt_config()->field_at) return 1;   // a save brings its own party and flags
    const char *p = cfg_get("XC3_FIELD_PARTY"), *f = cfg_get("XC3_FIELD_FLAGS"), *w = cfg_get("XC3_FIELD_WEATHER");
    if (p && *p && !party_parse(p, &party)) {
        rt_log("field: XC3_FIELD_PARTY=%s is not 1 to %d character ids from 1 to %d, separated by commas", p, PARTY_MAX, PARTY_ROSTER);
        return 0;
    }
    flags_on = f && !strcmp(f, "populated");
    if (f && *f && strcmp(f, "0") && !flags_on) {
        rt_log("field: XC3_FIELD_FLAGS=%s is not populated", f);
        return 0;
    }
    weather = w && atoi(w) > 0 ? (uint32_t)atoi(w) : 0;
    return 1;
}

// field_at.c field_at_init, before hostfn_seal: the blocks the guest reads.
void field_state_init(void) {
    guest_party = mem_kernel_alloc(sizeof *guest_party, 16);
    *guest_party = party;
    guest_weather = mem_kernel_alloc(sizeof *guest_weather, 16);
    *guest_weather = weather;
}

// field_at.c title_hook, before the jump is asked for.
void field_state_apply(Cpu *c, uint64_t handle) {
    if (!party.count && !flags_on) return;
    rt_call(c, RESET_FN, 3, handle, 0ull, 0ull);
    rt_call(c, SETUP_A_FN, 1, handle);
    rt_call(c, SETUP_B_FN, 1, handle);
    if (party.count) rt_call(c, PARTY_FILL_FN, 3, handle, (uint64_t)(uintptr_t)guest_party, 1ull);
    for (unsigned i = 0; flags_on && i < sizeof populated / sizeof *populated; i++)
        for (uint32_t k = populated[i].first; k <= populated[i].last; k++)
            rt_call(c, FLAG_SET_FN, 4, handle, (uint64_t)populated[i].width, (uint64_t)k, (uint64_t)populated[i].value);
    rt_log("field: a New Game's data with a party of %d%s", (int)party.count, flags_on ? " and the populated flags" : "");
}

// field_at.c, once a frame while the field is up, with the world's state block and state word.
void field_weather_tick(Cpu *c, uint64_t state, uint32_t word) {
    static int changes;
    if (!weather || word != 3 || changes == WEATHER_CHANGES_MAX) return;   // 3: in play, nothing else going on
    uint64_t at = 0, comps = 0, comp = 0;
    int32_t index = -1;
    uint32_t was = 0;
    if (!plat_mem_read(WEATHER_INDEX, &at, 8) || !at || !plat_mem_read(at, &index, 4) || index < 0 || index >= 64 ||
        !plat_mem_read(state + 0x198, &comps, 8) || !comps || !plat_mem_read(comps + (uint64_t)index * 8, &comp, 8) ||
        !comp || !plat_mem_read(comp + 0xf58, &was, 4) || was == weather)
        return;
    rt_call(c, WEATHER_FN, 2, comp, (uint64_t)(uintptr_t)guest_weather);
    rt_log("field: weather %u changed to %u%s", was, weather, ++changes == WEATHER_CHANGES_MAX ? "; no more changes from here" : "");
}

// --selftest: XC3_FIELD_PARTY's syntax. Returns the failures.
int field_state_selftest(void) {
    static const struct { const char *s; int n; } t[] = {
        {"1,2,3,4,5,6", 6}, {"33", 1}, {"1,2,3,4,5,6,7", 7}, {"1,2,3,4,5,6,7,8", 0}, {"0", 0}, {"34", 0}, {"1,", 0}, {",1", 0},
        {"1;2", 0}, {"-1", 0}, {"a", 0}};
    int bad = 0;
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {
        Party p;
        const int ok = party_parse(t[i].s, &p);
        if (ok != (t[i].n > 0) || (ok && (int)p.count != t[i].n)) {
            printf("  FAIL: XC3_FIELD_PARTY '%s'\n", t[i].s);
            bad++;
        }
    }
    return bad;
}
