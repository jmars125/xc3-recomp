"""The destination list of the map-jump tour (runtime/tour.c, XC3_TOUR): every landmark's Skip Travel jump.

Adapted from Lucky7 (lucky7-xc3) @ 8b596bc (MIT, Copyright (c) 2026 Peiikai, Copyright (c) 2026 XCDE Recomp
contributors): tools/xc3/tour_gen.py (the list), tools/xc3/bdat4.py (BDAT v4 tables, murmur3 names) and
tools/xc2/arh.py (the arh1 index). Reads bf3.arh and bf3.ard inside the extracted RomFS image (romfs.bin, located by
index.json); no file is unpacked to disk.

    .venv-py314\\Scripts\\python tools\\tour_list.py build\\extracted\\upd\\romfs > build\\upd\\tour.txt

One line per destination: <jump id> <map> <formation hash, hex>, the jump ids every table of map.bdat names in a
MapJumpID column, looked up in sys.bdat's SYS_MapJumpList. The output holds numbers from the game's tables: keep it
under build/.

arh1 header (u32s after the magic): string table length, node count, string table offset and length, node table
offset and length, file table offset, file count, key. The string and node tables are XORed u32 by u32 with
key ^ 0xF3F35353. The node table is a double-array trie of (next, prev) i32 pairs: from node i the child for byte c
is next ^ c when its prev is i; next < 0 is a leaf whose rest of the path is a NUL-terminated string at string
offset -next, followed by the u32 file index. File entries (0x18 bytes): offset u64, compressed size, uncompressed
size, flags, id. Flag 2: an xbc1 block (type 1 zlib, 3 zstd; sizes at +8, +0xc; data at +0x30).

--catalog <file> writes where each jump arrives instead of printing the list, for the camera-flight benchmark
(docs/benchmark.md); it too stays under build/. One line per jump that has a position, in metres with y up:

    jump <jump id> <map> <formation hash> <x> <y> <z> <yaw> | <landmark name>

The formation hash names a row of prg.bdat's placement table for the jump's map, which holds the position and a rotation
(Euler angles, applied as Rz * Ry * Rx). The yaw is the heading of the rotated +z in degrees, 0 along +z and positive
towards +x. The name is the place-name row (English system.bdat) the landmark's LocationName column points at; a few
jumps have none.
"""
import json
import math
import struct
import sys
import zlib
from compression import zstd
from pathlib import Path


def murmur3(s, seed=0):
    d = s.encode()
    c1, c2, h = 0xcc9e2d51, 0x1b873593, seed
    rot = lambda x, r: ((x << r) | (x >> (32 - r))) & 0xffffffff  # noqa: E731
    n = len(d) // 4
    for i in range(n):
        k = struct.unpack_from('<I', d, i * 4)[0]
        k = rot((k * c1) & 0xffffffff, 15) * c2 & 0xffffffff
        h = (rot(h ^ k, 13) * 5 + 0xe6546b64) & 0xffffffff
    t, k = d[n * 4:], 0
    for i, b in enumerate(t):
        k |= b << (8 * i)
    if t:
        h ^= rot((k * c1) & 0xffffffff, 15) * c2 & 0xffffffff
    h ^= len(d)
    h ^= h >> 16
    h = h * 0x85ebca6b & 0xffffffff
    h ^= h >> 13
    h = h * 0xc2b2ae35 & 0xffffffff
    return h ^ (h >> 16)


class Arh:
    def __init__(self, data):
        if data[:4] != b'arh1':
            raise ValueError('not an arh1 archive')
        (_, _, str_off, str_len, node_off, node_len, file_off, file_count, key) = struct.unpack_from('<9I', data, 4)
        key ^= 0xF3F35353
        b = bytearray(data)
        for off, n in ((str_off, str_len), (node_off, node_len)):
            for i in range(off, off + (n & ~3), 4):
                struct.pack_into('<I', b, i, struct.unpack_from('<I', b, i)[0] ^ key)
        self.strings = bytes(b[str_off:str_off + str_len])
        self.nodes = [struct.unpack_from('<ii', b, node_off + 8 * i) for i in range(node_len // 8)]
        self.files = [struct.unpack_from('<QIIII', b, file_off + 0x18 * i) for i in range(file_count)]

    def paths(self):
        """(path, file index) for every leaf of the trie."""
        nodes, n = self.nodes, len(self.nodes)
        stack = [(0, b'')]
        while stack:
            i, pre = stack.pop()
            nxt, _ = nodes[i]
            if nxt < 0:
                s = -nxt
                e = self.strings.index(b'\0', s)
                idx = struct.unpack_from('<I', self.strings, e + 1)[0] if e + 5 <= len(self.strings) else None
                yield (pre + self.strings[s:e]).decode('latin1'), idx
                continue
            for c in range(1, 128):
                j = nxt ^ c
                if 0 < j < n and nodes[j][1] == i:
                    stack.append((j, pre + bytes([c])))


class Archive:
    """bf3.arh / bf3.ard inside romfs.bin."""

    def __init__(self, romfs):
        romfs = Path(romfs)
        files = {f['path']: (f['offset'], f['size']) for f in json.loads((romfs / 'index.json').read_text())['files']}
        self.image = open(romfs / 'romfs.bin', 'rb')
        arh_at, arh_size = files['bf3.arh']
        self.ard_at = files['bf3.ard'][0]
        self.image.seek(arh_at)
        self.arh = Arh(self.image.read(arh_size))
        self.index = dict(self.arh.paths())

    def read(self, path):
        off, csize, usize, flags, _ = self.arh.files[self.index[path]]
        self.image.seek(self.ard_at + off)
        if not flags & 2:
            return self.image.read(usize or csize)
        blob = self.image.read(csize + 0x30)
        kind, _, size = struct.unpack_from('<III', blob, 4)
        raw = blob[0x30:0x30 + size]
        return zstd.decompress(raw) if kind == 3 else zlib.decompress(raw) if kind == 1 else raw


SIZE = {1: 1, 2: 2, 3: 4, 4: 1, 5: 2, 6: 4, 7: 4, 8: 4, 9: 4, 10: 1, 11: 4, 12: 1, 13: 2}
UNPACK = {1: '<B', 12: '<B', 2: '<H', 13: '<H', 3: '<I', 9: '<I', 11: '<I', 4: '<b', 5: '<h', 6: '<i', 8: '<f'}


class Table:
    """One BDAT v4 table; column names are murmur3 hashes (or strings in tables that keep them)."""

    def __init__(self, b, o):
        self.b, self.o = b, o
        (self.ncol, self.nrow, self.base, _, col, _, self.rows, self.rowlen, self.str, _) = struct.unpack_from('<10I', b, o + 8)
        hashed = b[o + self.str] == 0
        self.name = struct.unpack_from('<I', b, o + self.str + 1)[0] if hashed else self._cstr(self.str + 1)
        self.cols, off = [], 0
        for i in range(self.ncol):
            t, n = struct.unpack_from('<BH', b, o + col + i * 3)
            name = struct.unpack_from('<I', b, o + self.str + n)[0] if hashed else self._cstr(self.str + n)
            self.cols.append((name, t, off))
            off += SIZE.get(t, 4)

    def _cstr(self, off):
        p = self.o + off
        return self.b[p:self.b.index(0, p)].decode('utf-8', 'replace')

    def row(self, i):
        p = self.o + self.rows + i * self.rowlen
        out = {}
        for name, t, off in self.cols:
            if t == 7:
                out[name] = self._cstr(self.str + struct.unpack_from('<I', self.b, p + off)[0])
            else:
                out[name] = struct.unpack_from(UNPACK.get(t, '<B'), self.b, p + off)[0]
        return out


def tables(blob):
    if blob[:4] != b'BDAT':
        raise ValueError('not BDAT')
    n = struct.unpack_from('<I', blob, 8)[0]
    return [Table(blob, struct.unpack_from('<I', blob, 16 + i * 4)[0]) for i in range(n)]


PLACEMENT_TABLE = 0xcb74ac0d   # hashes of names the game does not ship: the table, and its columns
PLACE_MAP, PLACE_HASH = 0xf96161ce, 0xce48890e
PLACE_POS = (0x2814d70c, 0xdd29f651, 0x3dbac09d)
PLACE_ROT = (0xd05770a1, 0xaa41f0c7, 0xb9fa81e9)


def heading(rx, ry, rz):
    x, y, z = 0.0, -math.sin(rx), math.cos(rx)
    x, z = x * math.cos(ry) + z * math.sin(ry), -x * math.sin(ry) + z * math.cos(ry)
    x = x * math.cos(rz) - y * math.sin(rz)
    return math.degrees(math.atan2(x, z))


def place_names(ar):
    """LocationName id -> text: the one table of system.bdat with a single string column whose first rows name regions."""
    for t in tables(ar.read('/bdat/gb/game/system.bdat')):
        text = [c[0] for c in t.cols if c[1] == 7]
        if len(text) == 1 and 500 <= t.nrow <= 700 and any(str(t.row(i)[text[0]]).endswith('Region') for i in range(8)):
            return {t.base + i: t.row(i)[text[0]] for i in range(t.nrow)}
    return {}


def write_catalog(ar, jumps, locations, out):
    """jumps: [(jump id, map, formation hash)]; locations: jump id -> LocationName id."""
    names, places = place_names(ar), {}
    t = next(t for t in tables(ar.read('/bdat/prg.bdat')) if t.name == PLACEMENT_TABLE)
    for i in range(t.nrow):
        r = t.row(i)
        places.setdefault((r[PLACE_MAP], r[PLACE_HASH]), r)
    lines = []
    for jump, map_id, formation in jumps:
        r = places.get((map_id, formation))
        if r:
            lines.append('jump %d %d %08x %.3f %.3f %.3f %.2f | %s\n' % (
                jump, map_id, formation, *(r[c] for c in PLACE_POS), heading(*(r[c] for c in PLACE_ROT)),
                names.get(locations.get(jump), '')))
    Path(out).write_text(''.join(lines), encoding='utf-8')
    print(f'{out}: {len(lines)} of {len(jumps)} jumps')


def main(romfs, catalog=None):
    ar = Archive(romfs)
    want, location = murmur3('MapJumpID'), murmur3('LocationName')
    ids, locations = set(), {}
    for t in tables(ar.read('/bdat/map.bdat')):
        if t.nrow and any(c[0] == want for c in t.cols):
            for r in map(t.row, range(t.nrow)):
                ids.add(r[want])
                if r.get(location):
                    locations.setdefault(r[want], r[location])
    ids.discard(0)
    names = ('SYS_MapJumpList', murmur3('SYS_MapJumpList'))
    jump = next(t for t in tables(ar.read('/bdat/sys.bdat')) if t.name in names)
    col_map, col_hash = jump.cols[1][0], jump.cols[2][0]
    jumps = [(i, r[col_map], r[col_hash]) for i in sorted(ids) for r in [jump.row(i - jump.base)]]
    if catalog:
        write_catalog(ar, jumps, locations, catalog)
        return
    for i, map_id, formation in jumps:
        print(i, map_id, '%08x' % formation)


if __name__ == '__main__':
    if len(sys.argv) != 2 and not (len(sys.argv) == 4 and sys.argv[2] == '--catalog'):
        sys.exit(__doc__)
    main(sys.argv[1], *sys.argv[3:])
