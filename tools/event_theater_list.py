"""The Event Theater's scenarios for --event-theater (runtime/event_theater.c): one line per scenario with its ID, what
it plays (prerendered movies, in-engine events or both), its English title and the events it plays.

Reads mnu.bdat (MNU_EventTheater_scn), evt.bdat (EVT_listEv) and the English menu.bdat inside the extracted RomFS image
with tools/tour_list.py's reader, and the movie files from the RomFS index and the add-on content folders. The output
holds names and numbers from the game's tables: keep it under build/.

    .venv-py314\\Scripts\\python tools\\event_theater_list.py build\\extracted\\upd\\romfs build\\extracted\\upd\\aoc > build\\upd\\event_theater.txt

A scenario plays its first event (ev01_id; the other nine columns are 0 in 2.2.1) and every event that event's linkID
chain leads to: the play task's state FUN_00d17f64 waits until the game's event bits clear, and a run of scenario 1
played mv01005100 and then mv01010100 that way. An event is a prerendered movie when a movie file carries its name
(ev01005100 plays movie/mv01005100.webm); those events are category 5 in EVT_listEv, and every other event is drawn
in-engine. The kinds: movie (every event of the chain is a movie), mixed, engine (no movie), empty (a row with no
title and no event: 8 of them in 2.2.1).

    <ID> <kind> <title> | <event>[:movie] > <event> > ...
"""
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from tour_list import Archive, Arh, murmur3, tables  # noqa: E402

TITLES_ROWS = 324   # the English menu.bdat table of Event Theater titles: 324 rows or more in 2.2.1, the first "Prologue"


class Dlc(Archive):
    """bf3_dlc0<n>.arh / .ard in an add-on content folder."""

    def __init__(self, folder, n):
        self.arh = Arh((Path(folder) / f'bf3_dlc0{n}.arh').read_bytes())
        self.index = dict(self.arh.paths())
        self.image = open(Path(folder) / f'bf3_dlc0{n}.ard', 'rb')
        self.ard_at = 0


def newest(archives, path):
    """The file from the last archive that has it: the add-ons from wave 2 on carry the whole of mnu.bdat and evt.bdat
    (MNU_EventTheater_scn has 281 rows in the RomFS, 286 in the second add-on, 288 in the third and fourth)."""
    return next(a for a in reversed(archives) if path in a.index).read(path)


def table(blob, name):
    return next(t for t in tables(blob) if t.name in (name, murmur3(name)))


def col(t, name):
    h = murmur3(name)
    return next(c[0] for c in t.cols if c[0] in (name, h))


def movies(romfs, aoc):
    """Event digits -> movie file names, from the RomFS index and every <aoc>/<n>/movie folder."""
    names = [Path(f['path']).name for f in json.loads((Path(romfs) / 'index.json').read_text())['files']
             if f['path'].startswith('movie/')]
    if aoc:
        names += [p.name for p in Path(aoc).glob('*/movie/*') if p.is_file()]
    out = {}
    for n in names:
        m = re.match(r'mv(\d+)', n)
        if m:
            out.setdefault(m.group(1), []).append(n)
    return out


def titles(archives):
    for t in tables(newest(archives, '/bdat/gb/game/menu.bdat')):
        strs = [c for c in t.cols if c[1] == 7]
        if t.nrow >= TITLES_ROWS and len(strs) == 1 and t.row(0)[strs[0][0]] == 'Prologue':
            return lambda i: t.row(i - t.base)[strs[0][0]] if t.base <= i < t.base + t.nrow else ''
    return lambda i: ''


def main(romfs, aoc=None):
    ar = Archive(romfs)
    archives = [ar] + ([Dlc(p.parent, p.parent.name) for p in sorted(Path(aoc).glob('*/bf3_dlc0*.arh'))] if aoc else [])
    mnu = newest(archives, '/bdat/mnu.bdat')
    scn = table(mnu, 'MNU_EventTheater_scn')
    ev = table(newest(archives, '/bdat/evt.bdat'), 'EVT_listEv')
    dlc = [t for t in tables(mnu) if t.name in ('MNU_EventTheater_scn_DLC04', murmur3('MNU_EventTheater_scn_DLC04'))]
    if dlc and dlc[0].nrow:
        print(f'# {dlc[0].nrow} Future Redeemed scenarios (IDs {dlc[0].base} on) are not listed: the play task reads '
              'them only in Future Redeemed mode, which --event-theater does not set', file=sys.stderr)
    c_title, c_ev1, c_eth = col(scn, 'title'), col(scn, 'ev01_id'), col(scn, 'eth_name')
    c_name, c_link = col(ev, 'name'), col(ev, 'linkID')
    mv = movies(romfs, aoc)
    title = titles(archives)
    for i in range(scn.nrow):
        s = scn.row(i)
        chain, e, seen = [], s[c_ev1], set()
        while e and e not in seen and ev.base <= e < ev.base + ev.nrow:
            seen.add(e)
            r = ev.row(e - ev.base)
            name = r[c_name]
            files = mv.get(name[2:], []) if name.startswith('ev') else []
            chain.append(name + (':' + ','.join(sorted(files)) if files else ''))
            e = r[c_link]
        n_movie = sum(':' in c for c in chain)
        kind = 'empty' if not chain else 'movie' if n_movie == len(chain) else 'mixed' if n_movie else 'engine'
        eth = s[c_eth]
        print(f'{scn.base + i} {kind} {title(s[c_title])}' + (f' [{eth}]' if eth else '') + ' | ' + ' > '.join(chain))


if __name__ == '__main__':
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    main(*sys.argv[1:])
