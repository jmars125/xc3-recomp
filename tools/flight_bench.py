#!/usr/bin/env python3
"""The camera-flight benchmark (docs/benchmark.md): five fixed flights over landmarks, one per region, in a populated world.

    python tools/flight_bench.py --name before              fly all five; results in build/flight-bench/before/
    python tools/flight_bench.py --name before --only keves --repeat 3
    python tools/flight_bench.py --compare before after     after against before, route by route
    python tools/flight_bench.py --dry-run                  only write the flights
    python tools/flight_bench.py --selftest                 needs no game files

Each flight is a game of its own, started from the title with an empty profile and no save. The same --name again adds runs
to that result; a route's numbers are the medians of its runs. Standard library only.
"""
import argparse
import bisect
import hashlib
import json
import math
import os
import platform
import re
import signal
import statistics
import subprocess
import sys
import tempfile
import time
from collections import namedtuple
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / 'build' / 'upd'
RESULTS = ROOT / 'build' / 'flight-bench'
ROUTES = {   # jump ids; the first is where the field starts
    'aetia': (220, 211, 215, 379, 199, 200, 201, 203, 196, 218, 381, 208, 204, 37),
    'fornis': (393, 415, 423, 414, 413, 420, 412, 396, 404, 401, 427, 436, 425, 437, 440, 442, 447, 449, 454),
    'keves': (717, 765, 738, 737, 739, 740, 741),
    'pentelas': (587, 588, 594, 585, 595, 601, 579, 580),
    'cadensia': (865, 1088, 848, 880, 847, 842, 878, 832, 841, 839, 837, 882, 835, 877, 855),
}
FPS_LIMIT = 360   # the highest the game takes
SETTINGS = {
    # the world: the party held out of sight above the camera, so monsters and NPCs are made along the way
    'XC3_FIELD_PARTY': '1,2,3,4,5,6', 'XC3_FIELD_FLAGS': 'populated', 'XC3_FIELD_WEATHER': '1',
    'XC3_PLAYER_HOLD': 'camera,0,-100', 'XC3_WORLD_LOG': '1', 'XC3_SETTLE': '2000,30000',
    # the picture and the pacing
    'XC3_FPS_LIMIT': str(FPS_LIMIT), 'XC3_CUTSCENE_30': '0', 'XC3_VK_PRESENT': 'immediate', 'XC3_VRR': '0',
    'XC3_FRAME_QUEUE': '0', 'XC3_FRAME_GEN': 'off', 'XC3_FULLSCREEN': '1', 'XC3_OUTPUT_RES': '1920x1080',
    'XC3_RENDER_SCALE': 'game', 'XC3_DYNAMIC_RES': '0', 'XC3_UPSCALER': 'bilinear', 'XC3_HDR': '0',
    # an unattended run
    'XC3_PERF_OVERLAY': 'off', 'XC3_VOLUME': '0', 'XC3_INPUT': 'none', 'XC3_ASSUME_FOCUS': '1',
}


# ---- the flight: an arc from landmark to landmark, WAY_HEIGHT above each, looking ahead. Changing anything here makes
# results incomparable with earlier ones (--compare says so).
START_MS = 4000          # the first keyframe; the field is up before it, and XC3_SETTLE waits there for the load
WAY_HEIGHT = 2           # m over the ground at each landmark
MIN_SPEED, MAX_SPEED = 10, 400   # m/s at a landmark, and at most between two
ACCEL, DECEL = 40, 60    # m/s^2 leaving a landmark and approaching one
MARGIN, REACH = 35, 120  # m of clearance over the ground of other landmarks, for those this near to the line
LOOK = 30                # m ahead and behind that give the direction of view
MAX_PITCH, DOWN_RATE, UP_RATE = 10, 15, 7.5   # degrees above level, and degrees per second

Landmark = namedtuple('Landmark', 'id map formation x y z yaw')


def read_catalog(text):
    """Landmarks by jump id, from tools/tour_list.py --catalog."""
    marks = {}
    for line in text.splitlines():
        f = line.partition('|')[0].split()
        if len(f) == 8 and f[0] == 'jump' and f[4] != '-':
            marks[int(f[1])] = Landmark(int(f[1]), int(f[2]), f[3], *map(float, f[4:]))
    return marks


def party_spot(m):
    """Where the party's leader arrives: 2 m ahead of the landmark's point."""
    k = math.radians(m.yaw)
    return m.x + 2.0 * math.sin(k), m.y, m.z + 2.0 * math.cos(k)


def leg_points(a, b, marks):
    """Points 1 m apart along the arc from landmark a to b, raised over the landmarks near the line."""
    pa, pb = party_spot(a), party_spot(b)
    dx, dz = pb[0] - pa[0], pb[2] - pa[2]
    dist = math.hypot(dx, dz)
    p0, p1 = (pa[0], pa[1] + WAY_HEIGHT, pa[2]), (pb[0], pb[1] + WAY_HEIGHT, pb[2])
    rise = 30 + 0.08 * dist
    span2 = dx * dx + dz * dz
    span = math.sqrt(span2)
    near = []   # (metres along the line, height to clear there)
    for m in marks.values():
        if m.map != a.map or min(math.dist(party_spot(m), pa), math.dist(party_spot(m), pb)) <= 10:
            continue
        t = ((m.x - p0[0]) * dx + (m.z - p0[2]) * dz) / span2
        if -0.05 <= t <= 1.05 and abs((m.x - p0[0]) * dz - (m.z - p0[2]) * dx) / span <= REACH:
            near.append((t * span, m.y + MARGIN))

    def height(u):
        ease = 0.5 - 0.5 * math.cos(math.pi * u)
        y = p0[1] + (p1[1] - p0[1]) * ease + rise * math.sin(math.pi * u)
        if 0 < u < 1:   # the ends stay at the landmarks
            for along, need in near:
                y = max(y, need - 0.25 * abs(u * span - along))
        return y
    n = max(int(math.hypot(p1[0] - p0[0], p1[2] - p0[2])) * 2, 2)
    raw = [(p0[0] + (p1[0] - p0[0]) * i / n, height(i / n), p0[2] + (p1[2] - p0[2]) * i / n) for i in range(n + 1)]
    seg = [math.dist(p, q) for p, q in zip(raw, raw[1:])]
    out, total, cum, i, s = [raw[0]], sum(seg), 0.0, 0, 1.0
    while s < total:
        while cum + seg[i] < s:
            cum += seg[i]
            i += 1
        f = (s - cum) / seg[i]
        out.append(tuple(raw[i][c] + (raw[i + 1][c] - raw[i][c]) * f for c in range(3)))
        s += 1.0
    return out + [raw[-1]]


class Leg:
    """The speed along `length` m: from MIN_SPEED up at ACCEL, level at MAX_SPEED if it gets there, down at DECEL."""

    def __init__(self, length):
        self.length = length
        self.peak = min(MAX_SPEED, math.sqrt(MIN_SPEED * MIN_SPEED + 2 * length * ACCEL * DECEL / (ACCEL + DECEL)))
        self.t_up, t_down = (self.peak - MIN_SPEED) / ACCEL, (self.peak - MIN_SPEED) / DECEL
        self.d_up, d_down = (self.peak + MIN_SPEED) / 2 * self.t_up, (self.peak + MIN_SPEED) / 2 * t_down
        self.t_level = max(0.0, length - self.d_up - d_down) / self.peak
        self.seconds = self.t_up + self.t_level + t_down

    def at(self, t):
        """Metres from the start after t seconds."""
        if t <= self.t_up:
            return MIN_SPEED * t + ACCEL * t * t / 2
        if t <= self.t_up + self.t_level:
            return self.d_up + self.peak * (t - self.t_up)
        left = max(0.0, self.seconds - t)
        return self.length - (MIN_SPEED * left + DECEL * left * left / 2)


def keyframes(route, marks):
    """[(ms, x, y, z, yaw, pitch)], at most a second apart, with one on every landmark."""
    missing = [i for i in route if i not in marks]
    if missing:
        sys.exit(f'the catalog has no position for jumps {missing}')
    stops = [marks[i] for i in route]
    pts, ends = [], [0]   # ends: the index in pts of each landmark
    for a, b in zip(stops, stops[1:]):
        pts += leg_points(a, b, marks)[1 if pts else 0:]
        ends.append(len(pts) - 1)
    cum = [0.0]
    for p, q in zip(pts, pts[1:]):
        cum.append(cum[-1] + math.dist(p, q))

    def at(s):
        s = min(max(s, 0.0), cum[-1])
        i = min(max(bisect.bisect_right(cum, s) - 1, 0), len(cum) - 2)
        f = (s - cum[i]) / (cum[i + 1] - cum[i]) if cum[i + 1] > cum[i] else 0
        return tuple(pts[i][c] + (pts[i + 1][c] - pts[i][c]) * f for c in range(3))
    keys, start = [], 0.0   # start: seconds into the flight at the leg's first landmark
    for n, (first, last) in enumerate(zip(ends, ends[1:])):
        leg = Leg(cum[last] - cum[first])
        parts = max(1, math.ceil(leg.seconds - 1e-9))
        for i in range(0 if n == 0 else 1, parts + 1):
            t = leg.seconds * i / parts
            s = cum[first] + leg.at(t)
            p, q = at(s - LOOK), at(s + LOOK)
            dx, dy, dz = q[0] - p[0], q[1] - p[1], q[2] - p[2]
            ms, pitch = START_MS + round((start + t) * 1000), math.degrees(math.atan2(dy, math.hypot(dx, dz)))
            pitch = min(MAX_PITCH, max(-80.0, pitch))
            if keys:   # turn up and down no faster than the two rates
                step, prev = (ms - keys[-1][0]) / 1000, keys[-1][5]
                pitch = max(prev - DOWN_RATE * step, min(prev + UP_RATE * step, pitch))
            keys.append((ms, *at(s), math.degrees(math.atan2(dx, dz)), pitch))
        start += leg.seconds
    return keys


def flight_text(keys):
    """XC3_CAM_FILE: the first pose held from the start, then the keyframes."""
    pose = ' %.3f %.3f %.3f %.3f %.3f\n'
    return '@0' + pose % keys[0][1:] + ''.join('@%d~' % k[0] + pose % k[1:] for k in keys)


# ---- one run
WINDOW = re.compile(r'frametime: window (\d+)-(\d+) ms: (\d+) frames in ([\d.]+) s, mean ([\d.]+) fps, p50/p95/p99 '
                    r'([\d.]+)/([\d.]+)/([\d.]+) ms, max ([\d.]+) ms at (\d+) ms, over 100 ms (\d+); '
                    r'pipelines built (\d+) waited (\d+)( \(incomplete\))?')


def parse_log(text):
    """A run's numbers; a ValueError says why it does not count."""
    up = re.search(r'field: up at .*, world (-?\d+) ms', text)
    if not up:
        raise ValueError('the field never came up')
    m = WINDOW.search(text)
    if not m or m.group(14):
        raise ValueError('the flight was not flown to its end')
    # The window and the character lines are on the flight clock, which XC3_SETTLE holds at the first keyframe; the field's
    # line is on the world clock. The hold's length turns the start of the flight into world time.
    lo, hi = int(m.group(1)), int(m.group(2))
    held = re.search(r'settle: .*the flight clock runs (\d+) ms behind', text)
    if lo + (int(held.group(1)) if held else 0) < int(up.group(1)):
        raise ValueError('the flight started before the field was up')
    keys = ('frames', 'seconds', 'fps', 'p50', 'p95', 'p99', 'max', 'max_at', 'over100', 'built', 'waited')
    run = {k: float(v) if '.' in v else int(v) for k, v in zip(keys, m.groups()[2:13])}
    chars = [int(n) for t, n in re.findall(r'world: at (\d+) ms (\d+) characters', text) if lo < int(t) <= hi]
    run.update(chars=statistics.median(chars) if chars else 0, chars_max=max(chars, default=0),
               hold_lost=text.count('hold let go'), settle_capped='settle: cap reached' in text)
    return run


def kill_tree(p):
    """End a process of play() that has not been waited for, with its children: the game may have started itself again as one."""
    if os.name == 'nt':
        subprocess.run(['taskkill', '/F', '/T', '/PID', str(p.pid)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        p.kill()   # if taskkill could not
    else:
        os.killpg(p.pid, signal.SIGKILL)   # the session play() gave it
    p.wait()


def play(cmd, timeout, **options):
    """The exit code, or 'timeout'. A timeout or Ctrl-C ends the whole process tree."""
    p = subprocess.Popen(cmd, start_new_session=os.name != 'nt', **options)
    try:
        return p.wait(timeout)
    except subprocess.TimeoutExpired:
        kill_tree(p)
        return 'timeout'
    except BaseException:
        kill_tree(p)
        raise


def fly(exe, route, marks, keys, flight, log):
    """Play one flight in an empty profile; the game's output goes to log. Returns the exit code."""
    first = marks[route[0]]
    with tempfile.TemporaryDirectory(prefix='xc3-flight-') as tmp:
        destinations = Path(tmp) / 'list.txt'
        destinations.write_text(f'{first.id} {first.map} {first.formation}\n')
        env = {**os.environ, **SETTINGS, 'XC3_TOUR': str(destinations), 'XC3_FIELD_AT': str(first.id),
               'XC3_CAM_FILE': str(flight), 'XC3_FT_WINDOW': f'{keys[0][0]}-{keys[-1][0]}'}
        seconds = math.ceil(keys[-1][0] / 1000) + 4
        with open(log, 'wb') as f:
            # the title and the load may take 2 minutes each (field_at.c), then the hold's cap
            return play([str(exe), '--profile', str(Path(tmp) / 'profile'), '--seconds', str(seconds)], seconds + 330, env=env,
                        cwd=str(exe.parent), stdout=f, stderr=subprocess.STDOUT)


# ---- results
SHOW = (('mean fps', 'fps', 1), ('p50 ms', 'p50', 2), ('p95 ms', 'p95', 2), ('p99 ms', 'p99', 2), ('max ms', 'max', 1),
        ('>100 ms', 'over100', 0), ('built', 'built', 0), ('waited', 'waited', 0))


def med(runs, key):
    return statistics.median(r[key] for r in runs)


def table(routes):
    rows = [f'{"route":<10}{"runs":>5}{"seconds":>9}' + ''.join(f'{h:>10}' for h, _, _ in SHOW) + f'{"characters":>12}']
    for name in ROUTES:
        runs = routes.get(name)
        if runs:
            chars = '%.0f/%.0f' % (med(runs, 'chars'), med(runs, 'chars_max'))
            rows.append(f'{name:<10}{len(runs):>5}{med(runs, "seconds"):>9.1f}' + ''.join(f'{med(runs, k):>10.{p}f}' for _, k, p in SHOW)
                        + f'{chars:>12}')
    if all(routes.get(n) for n in ROUTES):
        seconds = sum(med(routes[n], 'seconds') for n in ROUTES)
        rows.append(f'{"all":<10}{"":>5}{seconds:>9.1f}{sum(med(routes[n], "frames") for n in ROUTES) / seconds:>10.1f}')
    return '\n'.join(rows)


def notes(name, runs):
    """What to know before trusting a route's numbers."""
    out = []
    if med(runs, 'fps') > 0.9 * FPS_LIMIT:
        out.append(f'{name}: close to the {FPS_LIMIT} fps limit, which holds the fast frames back')
    if any(r['settle_capped'] for r in runs):
        out.append(f'{name}: the area was still loading when a flight started')
    if any(r['hold_lost'] for r in runs):
        out.append(f'{name}: the party was left behind for a while')
    return out


def load(name):
    path = RESULTS / name / 'results.json'
    if not path.is_file():
        sys.exit(f'no result {path}')
    return json.loads(path.read_text(encoding='utf-8'))


def comparison(a, b, names=('A', 'B')):
    rows = [f'{"route":<10}{"runs":>7}' + ''.join(f'{h:>26}' for h, _, _ in SHOW[:4])]
    for name in ROUTES:
        ra, rb = a['routes'].get(name), b['routes'].get(name)
        if not ra or not rb:
            continue
        row = f'{name:<10}{f"{len(ra)}/{len(rb)}":>7}'
        for _, k, p in SHOW[:4]:
            x, y = med(ra, k), med(rb, k)
            row += f'{f"{x:.{p}f} > {y:.{p}f} ({(y / x - 1) * 100:+.1f}%)":>26}'
        rows.append(row + ('  the flights differ' if ra[0]['flight'] != rb[0]['flight'] else ''))
    common = [n for n in ROUTES if a['routes'].get(n) and b['routes'].get(n)]
    rows += [f'{side}: {note}' for side, result in zip(names, (a, b)) for n in common for note in notes(n, result['routes'][n])]
    if a['machine'] != b['machine']:
        rows.append('the machines differ')
    for k in sorted(a['settings'].keys() | b['settings'].keys()):
        x, y = a['settings'].get(k), b['settings'].get(k)
        if x != y:
            rows.append(f'{k}: {x} > {y}')
    return '\n'.join(rows)


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def bench(args, names):
    catalog = Path(args.catalog)
    if not catalog.is_file():
        sys.exit(f'no landmark catalog {catalog}: write it with tools/tour_list.py <romfs folder> --catalog {catalog}')
    marks = read_catalog(catalog.read_text(encoding='utf-8'))
    out = RESULTS / args.name
    out.mkdir(parents=True, exist_ok=True)
    flights = {}
    for name in names:
        keys, path = keyframes(ROUTES[name], marks), out / f'{name}.txt'
        flights[name] = keys, path
        text = flight_text(keys)
        if path.is_file() and path.read_text() != text:
            sys.exit(f'{path} is another flight (the catalog or this script changed); use another --name')
        path.write_bytes(text.encode())   # the same bytes on every system
        if args.dry_run:
            print(f'{path}: {len(keys)} keyframes, {(keys[-1][0] - keys[0][0]) / 1000:.1f} s')
    if args.dry_run:
        return 0
    exe = Path(args.exe).resolve()
    if not exe.is_file():
        sys.exit(f'no game at {exe}; pass --exe')
    # the variables of this shell go to the game too, so a setting not in SETTINGS can be compared
    settings = {k: v for k, v in {**os.environ, **SETTINGS}.items() if k.startswith('XC3_')}
    this = dict(machine=platform.node(), exe=sha256(exe), settings=settings)
    path = out / 'results.json'
    result = json.loads(path.read_text(encoding='utf-8')) if path.is_file() else {**this, 'routes': {}}
    changed = [k for k in this if result[k] != this[k]]
    if changed:
        sys.exit(f'{path} was flown with another {" and ".join(changed)}; use another --name')
    failed = 0
    for _ in range(args.repeat):
        for name in names:   # whole passes, so a slow drift of the machine spreads over the routes
            runs = result['routes'].setdefault(name, [])
            keys, flight = flights[name]
            log = out / f'{name}-{time.strftime("%Y%m%d-%H%M%S")}.log'
            code = fly(exe, ROUTES[name], marks, keys, flight, log)
            try:
                if code:
                    raise ValueError(f'the game ended with {code}')
                run = parse_log(log.read_text(encoding='utf-8', errors='replace'))
            except ValueError as e:
                print(f'{name}: {e}; the run does not count, see {log}', flush=True)
                failed += 1
                continue
            runs.append({**run, 'log': log.name, 'flight': sha256(flight)})
            path.write_text(json.dumps(result, indent=1), encoding='utf-8')
            print(f'{name}: {run["fps"]:.1f} fps, p99 {run["p99"]:.2f} ms, max {run["max"]:.1f} ms', flush=True)
    text = '\n'.join([table(result['routes'])] + [n for name in ROUTES if result['routes'].get(name) for n in notes(name, result['routes'][name])])
    (out / 'results.txt').write_text(text + '\n', encoding='utf-8')
    print(f'{text}\n{path}')
    return 1 if failed else 0


def selftest():
    text = ('jump 1 9 0badf00d - - - - | nowhere\njump 10 9 00000001 0.0 5.0 0.0 0.00 | A\njump 11 9 00000002 400.0 25.0 300.0 90.00 | B\n'
            'jump 12 9 00000003 200.0 200.0 150.0 0.00 | a hill\njump 13 9 00000004 900.0 5.0 300.0 180.00 |\njump 14 8 00000005 200.0 900.0 150.0 0.00 | another map\n')
    marks = read_catalog(text)
    assert sorted(marks) == [10, 11, 12, 13, 14] and marks[10].formation == '00000001'
    assert math.dist(party_spot(marks[11]), (402, 25, 300)) < 1e-9
    keys = keyframes((10, 11, 13), marks)
    spots = [party_spot(marks[i]) for i in (10, 11, 13)]
    for x, y, z in spots:   # every landmark is met, WAY_HEIGHT above it
        assert min(math.dist(k[1:4], (x, y + WAY_HEIGHT, z)) for k in keys) < 1e-6
    assert max(k[2] for k in keys) > 200 and max(k[2] for k in keys) < 400   # over the hill, not over the other map's
    assert keys[0][0] == START_MS
    for a, b in zip(keys, keys[1:]):
        step = (b[0] - a[0]) / 1000
        assert 0 < step <= 1.001 and math.dist(a[1:4], b[1:4]) <= MAX_SPEED * step + 1
        assert -DOWN_RATE * step - 1e-9 <= b[5] - a[5] <= UP_RATE * step + 1e-9 and b[5] <= MAX_PITCH
    for length in (5, 500, 20000):
        leg = Leg(length)
        assert abs(leg.at(leg.seconds) - length) < 1e-6 and leg.at(0) == 0 and leg.peak <= MAX_SPEED
    lines = flight_text(keys).splitlines()
    assert lines[0].startswith('@0 ') and lines[1].startswith('@4000~ ') and lines[0].split()[1:] == lines[1].split()[1:]
    log = ('[host] field: up at jump 717 (map 21), 0.54 s after the jump, world 2122 ms\n[host] world: at 4000 ms 99 characters update\n'
           '[host] settle: quiet at world 5929 ms (last load at 3929 ms: 2 textures created); the flight clock runs 1929 ms behind the world clock\n'
           '[host] world: at 5000 ms 7 characters update\n[host] world: at 6000 ms 9 characters update\n'
           '[host] world: at 33000 ms 99 characters update\n'   # past the window's end, like the one at its start
           '[host] frametime: window 4000-32921 ms: 10332 frames in 28.9 s, mean 357.3 fps, p50/p95/p99 3.00/4.50/4.75 ms, '
           'max 5.33 ms at 18301 ms, over 100 ms 0; pipelines built 3 waited 1')
    run = parse_log(log)
    assert (run['frames'], run['fps'], run['p99'], run['max_at'], run['built'], run['waited']) == (10332, 357.3, 4.75, 18301, 3, 1)
    assert (run['chars'], run['chars_max'], run['hold_lost'], run['settle_capped']) == (8, 9, 0, False)
    late = log.replace('world 2122 ms', 'world 40000 ms')   # up long after the first keyframe's time
    assert parse_log(late.replace('1929 ms behind', '38000 ms behind'))['fps'] == 357.3   # the clock was held for it
    for bad, why in ((log + ' (incomplete)', 'to its end'), (log.replace('field: up', ''), 'never came up'), (log[:300], 'to its end'),
                     (late, 'before the field'), (re.sub('.*settle.*\n', '', late), 'before the field')):
        try:
            parse_log(bad)
        except ValueError as e:
            assert why in str(e), (why, e)
            continue
        raise AssertionError(bad)
    slow = {**run, 'fps': 100.0, 'flight': 'x'}
    routes = {n: [slow] for n in ROUTES}
    assert table(routes).splitlines()[-1].startswith('all') and not notes('keves', [slow]) and notes('keves', [run])
    a = dict(machine='m', settings={'XC3_A': '1'}, routes=routes)
    b = dict(machine='m', settings={}, routes={'keves': [{**slow, 'fps': 110.0}]})
    assert '(+10.0%)' in comparison(a, b) and 'XC3_A: 1 > None' in comparison(a, b) and 'differ' not in comparison(a, b)
    assert 'limit' not in comparison(a, b)
    b['routes']['keves'] = [{**run, 'settle_capped': True, 'hold_lost': 1, 'flight': 'x'}]
    text = comparison(a, b, ('one', 'two'))
    assert all(w in text for w in ('two: keves: close', 'still loading', 'left behind')) and 'one: ' not in text
    assert play([sys.executable, '-c', 'raise SystemExit(3)'], 30) == 3
    # a timeout ends a grandchild too: the pipe both hold reaches its end only once both are gone
    child = 'import subprocess, sys; subprocess.run([sys.executable, "-c", "print(1, flush=True); import time; time.sleep(60)"])'
    r, w = os.pipe()
    start = time.monotonic()
    code = play([sys.executable, '-c', child], 3, stdout=w)
    os.close(w)
    with open(r, 'rb') as f:
        seen = f.read()
    assert code == 'timeout' and seen.strip() == b'1' and time.monotonic() - start < 30, (code, seen)
    print('flight_bench selftest: ok')
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--name', default=time.strftime('%Y%m%d-%H%M%S'), help='the result\'s folder in build/flight-bench (default: the time)')
    ap.add_argument('--only', default=','.join(ROUTES), help='routes, separated by commas')
    ap.add_argument('--repeat', type=int, default=1, help='passes over the routes')
    ap.add_argument('--exe', default=str(BUILD / ('xc3.exe' if os.name == 'nt' else 'xc3')), help='the game (default: %(default)s)')
    ap.add_argument('--catalog', default=str(BUILD / 'landmarks.txt'), help='the landmark catalog (default: %(default)s)')
    ap.add_argument('--dry-run', action='store_true', help='write the flights and start no game')
    ap.add_argument('--compare', nargs=2, metavar=('A', 'B'), help='two results by name')
    ap.add_argument('--selftest', action='store_true')
    args = ap.parse_args()
    if args.selftest:
        return selftest()
    if args.compare:
        print(comparison(*map(load, args.compare), names=args.compare))
        return 0
    names = args.only.split(',')
    if set(names) - set(ROUTES):
        ap.error(f'the routes are {", ".join(ROUTES)}')
    return bench(args, names)


if __name__ == '__main__':
    sys.exit(main())
