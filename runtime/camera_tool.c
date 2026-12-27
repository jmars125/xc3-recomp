// The camera flight of the benchmark (docs/benchmark.md): the patch sets camtool and playerlog, both off by default.
//
// XC3_CAM_FILE=<file>: poses for the game's camera, one per line, '#' starts a comment:
//   @<ms> x y z yaw pitch     the camera is held there from that time on
//   @<ms>~ x y z yaw pitch    a keyframe: up to the next one the camera flies along a smooth curve
// Times are the flight clock's (settle.c settle_clock_us), so a pose is the same at any frame rate. Yaw and pitch are
// degrees: yaw 0 looks along +z and 90 along +x, a positive pitch up; y is up.
//
// XC3_PLAYER_HOLD=camera[,<back>[,<down>]]: keeps the party's leader <back> metres behind the pose and <down> metres below
// it (default 0 and 3; a negative <down> is above), so a flight takes the party along. Monsters and NPCs are made around
// the leader.
//
// XC3_WORLD_LOG=1: once a second of the flight clock, how many characters (party, monsters, NPCs) updated.
//
// The camera. Each frame the renderer's per-view setup (camera_view_setup, main+0xeb7334) copies the view's camera data
// into the render camera the frame draws and measures level of detail with. The data is the view's entry
// (camera_data_entry, main+0x126e940) of the table at [[main+0x1b65df8]]+0x68; the block at its +0x78 holds the eye at
// +0x10, the pose at +0x70 (rows right, up, back, position) and the view matrix, the pose's inverse, at +0xb0. The site
// (main+0xeb7320, the bl to camera_view_setup) calls view_hook, which rewrites the block and then calls the setup.
//
// The leader. The game keeps no pointer to the character the player steers that the host could use, so it is told apart by
// the game's own field camera, which looks at the leader: of the characters that update, the one the camera's aim passes
// through. The playerlog site, at the end of every character's update, records which characters update. Everything that
// updates is the same class, with its position at +0x130.
#include <math.h>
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

#define VIEW_HOOK 0xf30         // patch page offset (patches-upd.txt, set camtool)
#define CHAR_HOOK 0xf38         // the same, set playerlog
#define VIEW_SETUP_FN (MOD_MAIN_BASE + 0xeb7334)
#define VIEW_ENTRY_FN (MOD_MAIN_BASE + 0x126e940)
#define VIEW_OWNER (MOD_MAIN_BASE + 0x1b65df8)
#define DATA_EYE 0x10
#define DATA_POSE 0x70
#define DATA_VIEW 0xb0
#define CHAR_PLACE_FN (MOD_MAIN_BASE + 0xb448f8)   // character_place, (character, position)
#define CHAR_POS 0x130
#define CHAR_LAST 0x230         // the position before this update's move, where the collision sweep starts
#define MAX_POSES 4096
#define MAX_CHARS 1024          // a populated field updates 20 to 200 characters at a time; slots are reused
#define HOLD_LOST_TICKS 30      // the leader is let go after this many world ticks without its update
#define RAD 0.017453292519943295f

typedef struct { int64_t ms; float v[5]; int fly; } Pose;   // v: x y z yaw pitch

static Pose *poses;
static int npose;
static int placed;              // a pose has been written (settle.c, on the present thread)
static int world_log_on;

static struct {
    _Atomic uint64_t ch;
    _Atomic int64_t seen_ms;    // world ms and world tick of its last update
    _Atomic uint64_t seen_tick;
} chars[MAX_CHARS];

// The hold. A character is freed when its map unloads and its memory may be handed out again, so only one whose own update
// ran in the world tick before this one is written to. place runs in the world tick, before the characters' updates: a
// character placed from inside its update does not stay, as the update clears the moved flags the place sets.
static struct {
    int on;
    float back, down;
    _Atomic uint64_t leader;       // 0: none
    _Atomic uint64_t tick, leader_tick;   // world ticks counted, and the one the leader last updated in
    _Atomic int have;              // pos is set
    _Atomic float pos[3];          // a reader may see two frames' values mixed: a frame's step off
} hold = {.down = 3};

static int64_t world_ms(void) {
    const int64_t w = frame_step_world_us();
    return w < 0 ? -1 : w / 1000;
}

// ---- the pose file
static int parse_line(const char *s, Pose *p) {
    char *end;
    if (*s != '@') return 0;
    p->ms = strtoll(s + 1, &end, 10);
    if (end == s + 1 || p->ms < 0) return 0;
    p->fly = *end == '~';
    s = end + p->fly;
    for (int i = 0; i < 5; i++, s = end) {
        p->v[i] = strtof(s, &end);
        if (end == s || !isfinite(p->v[i])) return 0;
    }
    return !s[strspn(s, " \t\r\n")];
}

// The poses of f into poses: 1 with at least one, else 0 with the line that is wrong in *ln, or 0 there for a file without any.
static int read_poses(FILE *f, int *ln) {
    char line[256];
    npose = 0;
    poses = calloc(MAX_POSES, sizeof *poses);
    if (!poses) rt_fatal("cam: out of memory");
    for (*ln = 1; fgets(line, sizeof line, f); ++*ln) {
        const char *s = line + strspn(line, " \t\r\n");
        if (!*s || *s == '#') continue;
        if (npose == MAX_POSES || !parse_line(s, &poses[npose]) || (npose && poses[npose].ms < poses[npose - 1].ms)) return 0;
        npose++;
    }
    *ln = 0;
    return npose > 0;
}

// main.c, before the game starts: 0 (with the reason logged) refuses the run.
static int load_poses(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) {
        rt_log("cam: cannot read XC3_CAM_FILE %s", path);
        return 0;
    }
    int ln;
    const int ok = read_poses(f, &ln);
    fclose(f);
    if (!ok && ln) rt_log("cam: %s:%d is not @<ms>[~] x y z yaw pitch, in ascending order (at most %d)", path, ln, MAX_POSES);
    else if (!ok) rt_log("cam: XC3_CAM_FILE %s has no poses", path);
    return ok;
}

// "camera[,<back>[,<down>]]" with finite numbers.
static int parse_hold(const char *s, float *back, float *down) {
    if (strncmp(s, "camera", 6)) return 0;
    s += 6;
    float *out[2] = {back, down};
    for (int i = 0; *s; i++) {
        char *end;
        if (i == 2 || *s != ',') return 0;
        *out[i] = strtof(s + 1, &end);
        if (end == s + 1 || !isfinite(*out[i])) return 0;
        s = end;
    }
    return 1;
}

int camtool_resolve(void) {
    const char *file = cfg_get("XC3_CAM_FILE"), *h = cfg_get("XC3_PLAYER_HOLD"), *w = cfg_get("XC3_WORLD_LOG");
    if (file && *file && !load_poses(file)) return 0;
    world_log_on = w && *w && strcmp(w, "0");
    if (!h || !*h || !strcmp(h, "0")) return 1;
    hold.on = parse_hold(h, &hold.back, &hold.down);
    if (!hold.on) rt_log("cam: XC3_PLAYER_HOLD=%s is not camera[,<back>[,<down>]]", h);
    else if (!npose || !rt_config()->field_at) {
        rt_log("cam: XC3_PLAYER_HOLD needs XC3_CAM_FILE and --field-at");
        return 0;
    }
    return hold.on;
}

// The first keyframe's time, -1 without a flight.
int64_t camtool_flight_start_ms(void) {
    for (int i = 0; i < npose; i++)
        if (poses[i].fly) return poses[i].ms;
    return -1;
}

int camtool_placed(void) { return __atomic_load_n(&placed, __ATOMIC_RELAXED); }

// ---- the flight
static double near_yaw(double a, double ref) { return a + 360.0 * floor((ref - a) / 360.0 + 0.5); }

// The pose at t_us between the keyframes k and k + 1 of p[0..n): a cubic Hermite curve with the slopes of a Catmull-Rom
// spline over the keyframes' times (one-sided at an end of the flight), the yaw taken the short way round.
static void fly_eval(const Pose *p, int n, int k, double t_us, float out[5]) {
    const int i0 = k > 0 && p[k - 1].fly ? k - 1 : k, i3 = k + 2 < n && p[k + 2].fly ? k + 2 : k + 1;
    const double t0 = p[i0].ms * 1e3, t1 = p[k].ms * 1e3, t2 = p[k + 1].ms * 1e3, t3 = p[i3].ms * 1e3, h = t2 - t1;
    double s = h > 0 ? (t_us - t1) / h : 1;
    s = s < 0 ? 0 : s > 1 ? 1 : s;
    const double s2 = s * s, s3 = s2 * s;
    for (int j = 0; j < 5; j++) {
        double v0 = p[i0].v[j], v2 = p[k + 1].v[j], v3 = p[i3].v[j];
        const double v1 = p[k].v[j];
        if (j == 3) v0 = near_yaw(v0, v1), v2 = near_yaw(v2, v1), v3 = near_yaw(v3, v2);
        const double m1 = t2 > t0 ? (v2 - v0) / (t2 - t0) : 0, m2 = t3 > t1 ? (v3 - v1) / (t3 - t1) : 0;
        out[j] = (float)((2 * s3 - 3 * s2 + 1) * v1 + (s3 - 2 * s2 + s) * h * m1 + (3 * s2 - 2 * s3) * v2 + (s3 - s2) * h * m2);
    }
}

// The pose at the flight clock's time us; 0 before the first one.
static int pose_at(int64_t us, float out[5]) {
    static int cur;   // render thread only; the clock does not go back
    while (cur + 1 < npose && poses[cur + 1].ms * 1000 <= us) cur++;
    if (!npose || poses[cur].ms * 1000 > us) return 0;
    if (poses[cur].fly && cur + 1 < npose && poses[cur + 1].fly) fly_eval(poses, npose, cur, (double)us, out);
    else memcpy(out, poses[cur].v, sizeof poses[cur].v);
    return 1;
}

static void write_pose(uint64_t data, const float p[5]) {
    const float sy = sinf(p[3] * RAD), cy = cosf(p[3] * RAD), sp = sinf(p[4] * RAD), cp = cosf(p[4] * RAD);
    const float r[3] = {-cy, 0, sy}, u[3] = {-sp * sy, cp, -sp * cy}, b[3] = {-cp * sy, -sp, -cp * cy};
    const float pose[16] = {r[0], r[1], r[2], 0, u[0], u[1], u[2], 0, b[0], b[1], b[2], 0, p[0], p[1], p[2], 1};
    float view[16] = {r[0], u[0], b[0], 0, r[1], u[1], b[1], 0, r[2], u[2], b[2], 0, 0, 0, 0, 1};
    view[12] = -(p[0] * r[0] + p[1] * r[1] + p[2] * r[2]);
    view[13] = -(p[0] * u[0] + p[1] * u[1] + p[2] * u[2]);
    view[14] = -(p[0] * b[0] + p[1] * b[1] + p[2] * b[2]);
    memcpy((void *)(uintptr_t)(data + DATA_EYE), p, 12);
    memcpy((void *)(uintptr_t)(data + DATA_POSE), pose, sizeof pose);
    memcpy((void *)(uintptr_t)(data + DATA_VIEW), view, sizeof view);
}

// ---- the characters
static void char_hook(Cpu *c) {
    const uint64_t ch = c->x[19], tick = atomic_load_explicit(&hold.tick, memory_order_relaxed);
    c->x[0] = ch;   // the instruction the site replaced
    const int64_t ms = world_ms();
    if (ms < 0) return;
    if (ch == atomic_load_explicit(&hold.leader, memory_order_relaxed))
        atomic_store_explicit(&hold.leader_tick, tick, memory_order_relaxed);
    int slot = -1;
    uint64_t was = 0;
    for (int i = 0; i < MAX_CHARS; i++) {
        const uint64_t cur = atomic_load_explicit(&chars[i].ch, memory_order_relaxed);
        if (cur == ch) {
            slot = i;
            was = ch;
            break;
        }
        // a character seen first takes a free slot, else that of one that stopped updating 5 s ago
        if (slot < 0 && (!cur || ms - atomic_load_explicit(&chars[i].seen_ms, memory_order_relaxed) > 5000)) slot = i, was = cur;
    }
    if (slot < 0 || (was != ch && !atomic_compare_exchange_strong(&chars[slot].ch, &was, ch))) return;   // lost a race: next update
    atomic_store_explicit(&chars[slot].seen_ms, ms, memory_order_relaxed);
    atomic_store_explicit(&chars[slot].seen_tick, tick, memory_order_relaxed);
}

// The hold takes the character the game camera's aim passes through, on the ground plane (the height differs with the
// pitch): a follower stands 0.3 m or more beside it. m is the game camera's pose.
static void find_leader(const float m[16]) {
    const uint64_t tick = atomic_load_explicit(&hold.tick, memory_order_relaxed);
    const double h = hypot(m[8], m[10]);
    if (h < 1e-3) return;   // looks straight up or down
    const double ax = -m[8] / h, az = -m[10] / h;
    uint64_t best = 0, best_tick = 0;
    double best_off = 0.3;
    for (int i = 0; i < MAX_CHARS; i++) {
        const uint64_t ch = atomic_load_explicit(&chars[i].ch, memory_order_relaxed);
        const uint64_t seen = atomic_load_explicit(&chars[i].seen_tick, memory_order_relaxed);
        float q[3];
        // the checked read: the page of a character that went away may be gone
        if (!ch || seen + 1 < tick || !plat_mem_read(ch + CHAR_POS, q, sizeof q)) continue;
        if (q[0] == 0 && q[2] == 0) continue;   // not placed yet
        const double dx = q[0] - m[12], dz = q[2] - m[14], along = dx * ax + dz * az, off = fabs(dx * az - dz * ax);
        if (along > 0.5 && along < 60 && off < best_off) best = ch, best_tick = seen, best_off = off;
    }
    if (!best) return;
    atomic_store_explicit(&hold.leader_tick, best_tick, memory_order_relaxed);
    atomic_store_explicit(&hold.leader, best, memory_order_relaxed);
    rt_log("cam: the party's leader is held at the flight's pose");
}

// tour.c tour_tick, once a frame before the characters' updates.
void camtool_world_tick(Cpu *c) {
    if (!hold.on) return;
    const uint64_t tick = atomic_fetch_add_explicit(&hold.tick, 1, memory_order_relaxed) + 1;
    const uint64_t ch = atomic_load_explicit(&hold.leader, memory_order_relaxed);
    const uint64_t seen = atomic_load_explicit(&hold.leader_tick, memory_order_relaxed);
    if (!ch || !atomic_load_explicit(&hold.have, memory_order_acquire)) return;
    if (seen + 1 != tick) {
        if (tick - seen > HOLD_LOST_TICKS) {
            atomic_store_explicit(&hold.leader, 0, memory_order_relaxed);
            rt_log("cam: hold let go: the leader stopped updating");
        }
        return;
    }
    if (!plat_mem_readable(ch, 0x298)) return;
    float pos[4] = {0, 0, 0, 1};
    for (int i = 0; i < 3; i++) pos[i] = atomic_load_explicit(&hold.pos[i], memory_order_relaxed);
    rt_call(c, CHAR_PLACE_FN, 2, ch, (uint64_t)(uintptr_t)pos);
    memcpy((void *)(uintptr_t)(ch + CHAR_LAST), pos, 12);   // the collision sweep has no way to go and cannot put it back
}

static void world_log(int64_t clock_ms, int64_t ms) {
    int n = 0;
    for (int i = 0; i < MAX_CHARS; i++)
        n += atomic_load_explicit(&chars[i].ch, memory_order_relaxed) &&
             ms - atomic_load_explicit(&chars[i].seen_ms, memory_order_relaxed) <= 1000;
    rt_log("world: at %lld ms %d characters update", (long long)clock_ms, n);
}

// ---- the camera's site
static uint64_t rd64(uint64_t a) {   // the view table goes away while an area unloads
    uint64_t v = 0;
    return a && plat_mem_read(a, &v, 8) ? v : 0;
}

static void view_frame(Cpu *c) {
    static int64_t next_find, next_log;
    const int64_t ms = world_ms(), clock = settle_clock_us();
    if (ms < 0) return;
    if (world_log_on && clock / 1000 >= next_log) {
        next_log = clock / 1000 - clock / 1000 % 1000 + 1000;
        world_log(clock / 1000, ms);
    }
    const uint64_t table = rd64(rd64(rd64(VIEW_OWNER)) + 0x68);
    const uint64_t entry = table ? rt_call(c, VIEW_ENTRY_FN, 2, table, 0ull) : 0;
    const uint64_t data = entry ? rd64(entry + 0x78) : 0;
    if (!data || !plat_mem_readable(data, 0x200)) return;
    if (hold.on && ms >= next_find && field_at_up() && !atomic_load_explicit(&hold.leader, memory_order_relaxed)) {
        float m[16];
        next_find = ms + 1000;
        memcpy(m, (const void *)(uintptr_t)(data + DATA_POSE), sizeof m);
        find_leader(m);
    }
    float p[5];
    if (!pose_at(clock, p)) return;
    write_pose(data, p);
    __atomic_store_n(&placed, 1, __ATOMIC_RELAXED);
    if (!hold.on) return;
    atomic_store_explicit(&hold.pos[0], p[0] - hold.back * sinf(p[3] * RAD), memory_order_relaxed);
    atomic_store_explicit(&hold.pos[1], p[1] - hold.down, memory_order_relaxed);
    atomic_store_explicit(&hold.pos[2], p[2] - hold.back * cosf(p[3] * RAD), memory_order_relaxed);
    atomic_store_explicit(&hold.have, 1, memory_order_release);
}

static void view_hook(Cpu *c) {
    uint64_t save[19];
    memcpy(save, c->x, sizeof save);
    if (!save[1]) view_frame(c);   // view 0, the world's
    rt_call(c, VIEW_SETUP_FN, 2, save[0], save[1]);
    memcpy(c->x, save, sizeof save);
}

// The options alone decide: a set its own switch turned on (XC3_CAMTOOL, XC3_PLAYERLOG) would call a hook nobody registered.
static void set_switch(const char *name, int on, uint64_t slot, GuestFn fn) {
    const int set = rt_patch_set(name);
    if (on && set < 0) rt_fatal("cam: this build has no %s patch set", name);
    if (on) rt_register_host((uint64_t)(uintptr_t)rt_patch_page() + slot, fn);
    rt_patch_switch(set, on);
}

// boot.c, before hostfn_seal.
void camtool_init(void) {
    set_switch("playerlog", hold.on || world_log_on, CHAR_HOOK, char_hook);
    set_switch("camtool", npose || world_log_on, VIEW_HOOK, view_hook);
    if (npose) rt_log("cam: %d poses from XC3_CAM_FILE", npose);
}

// --selftest: the pose lines and files, XC3_PLAYER_HOLD's syntax and the flight's curve. Returns the failures.
int camtool_selftest(void) {
    int bad = 0;
    static const struct { const char *s; int ok, fly; } l[] = {
        {"@0 1 2 3 4 5\n", 1, 0}, {"@4000~ -1.5 2 3 4 5\r\n", 1, 1}, {"4000 1 2 3 4 5", 0, 0}, {"@ 1 2 3 4", 0, 0},
        {"@1~ 1 2 3 4", 0, 0}, {"@1~ 1 2 3 4 5 6", 0, 0}, {"@1~ 1 2 3 4 nan", 0, 0}, {"@-1 1 2 3 4 5", 0, 0}};
    for (unsigned i = 0; i < sizeof l / sizeof *l; i++) {
        Pose p;
        const int ok = parse_line(l[i].s, &p);
        if (ok != l[i].ok || (ok && (p.fly != l[i].fly || p.v[4] != 5))) {
            printf("  FAIL: XC3_CAM_FILE line %u\n", i);
            bad++;
        }
    }
    static const struct { const char *s; int ok, ln; } files[] = {   // ln: the line refused
        {"# a flight\n@0 1 2 3 4 5\n\n@9~ 1 2 3 4 5", 1, 0}, {"", 0, 0}, {"# nothing\n\n", 0, 0}, {"@9 1 2 3 4 5\n@8 1 2 3 4 5\n", 0, 2}};
    for (unsigned i = 0; i < sizeof files / sizeof *files; i++) {
        FILE *f = tmpfile();
        if (!f) break;   // no place for a temporary file
        fputs(files[i].s, f);
        rewind(f);
        int ln;
        if (read_poses(f, &ln) != files[i].ok || ln != files[i].ln) {
            printf("  FAIL: XC3_CAM_FILE file %u\n", i);
            bad++;
        }
        fclose(f);
        free(poses);
        poses = NULL, npose = 0;
    }
    static const struct { const char *s; int ok; float back, down; } h[] = {
        {"camera", 1, 0, 3}, {"camera,2", 1, 2, 3}, {"camera,0,-100", 1, 0, -100}, {"camera,", 0, 0, 0}, {"camerax", 0, 0, 0},
        {"camera,1,2,3", 0, 0, 0}, {"camera,nan", 0, 0, 0}, {"1,2,3", 0, 0, 0}};
    for (unsigned i = 0; i < sizeof h / sizeof *h; i++) {
        float back = 0, down = 3;
        const int ok = parse_hold(h[i].s, &back, &down);
        if (ok != h[i].ok || (ok && (back != h[i].back || down != h[i].down))) {
            printf("  FAIL: XC3_PLAYER_HOLD '%s'\n", h[i].s);
            bad++;
        }
    }
    // The curve passes through its keyframes, runs straight where they are evenly spaced on a line, and turns the short way.
    static const Pose k[] = {{0, {0, 0, 0, 170, 0}, 1}, {1000, {10, 0, 0, -170, 0}, 1}, {2000, {20, 0, 0, -150, 0}, 1}};
    float a[5], b[5], m[5];
    fly_eval(k, 3, 0, 0, a);
    fly_eval(k, 3, 1, 1e6, b);
    fly_eval(k, 3, 0, 5e5, m);
    if (fabsf(a[0]) > 1e-4f || fabsf(b[0] - 10) > 1e-4f || fabsf(m[0] - 5) > 1e-4f || fabsf(m[3] - 180) > 1e-3f) {
        printf("  FAIL: the flight's curve\n");
        bad++;
    }
    return bad;
}
