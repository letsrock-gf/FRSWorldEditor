"""Every physical prop (chunk 0x34027) of a written section must stand where its scenery record stands.

Usage: verify_props.py [--table <L5RA.BUN>] [--original <shipped L5RA.BUN> [--expect <hex>[,<hex>...]]]
                       <written STREAML5RA_<n>.BUN> [...]
With --table, each prop's id must also have a 0x34108 entry naming its container and record, with the record's
flags, and (props the save added) its Bounds key must be one of L5RA.BUN's. With --original, props whose id is past the shipped rows are
counted by attribute collection; each --expect collection must be named by at least one of them.
Prop: 64 bytes after 8 bytes, +0x08 quaternion, +0x18 position in collision axes (x = -game y, y = up, z = game x),
+0x30 id; the id names (scenery number, record) through the container's 0x34106 rows (u16 id, u16 record).
Only the header's count (i16 at +0xA) is read, as the game does (0x6F6730). A prop whose record is
zeroed (removed) fails: the game would still spawn it.
"""
import math
import struct
import sys


TABLE = None
BOUNDS = None          # L5RA's Bounds keys (--table)
SHIPPED_ROWS = None    # 0x34108 rows of the shipped L5RA.BUN (--original): ids from there on are the save's
ADDED = {}             # attribute collection -> props added by the save
ADDED_BAD = [0]        # failing props among them


def fail(idv):
    """Counts one failing prop, apart when the save added it: shipped files already fail the pose rule (scaled
    records), so the save's own props are judged on their own."""
    if SHIPPED_ROWS is not None and idv >= SHIPPED_ROWS:
        ADDED_BAD[0] += 1
    return 1


def check(path):
    d = open(path, 'rb').read()
    conts, props = {}, []

    def walk(o, end, top):
        while o + 8 <= end:
            cid, sz = struct.unpack_from('<II', d, o)
            if top and cid == 0x34027:
                props.append((o + 8, sz))
            if cid == 0x80034100:
                p, kids = o + 8, {}
                while p + 8 <= o + 8 + sz:
                    k, s = struct.unpack_from('<II', d, p)
                    kids[k] = d[p + 8:p + 8 + s]
                    p += 8 + s
                conts[struct.unpack_from('<I', kids[0x34101].lstrip(b'\x11'), 12)[0]] = kids
            elif cid & 0x80000000:
                walk(o + 8, o + 8 + sz, False)
            o += 8 + sz

    walk(0, len(d), True)
    ids = {}
    for num, kids in conts.items():
        rows = kids.get(0x34106, b'')
        for i in range(0, len(rows) - 3, 4):
            a, b = struct.unpack_from('<2H', rows, i)
            ids[a] = (num, b)
    checked = bad = 0
    for off, sz in props:
        first = off
        while d[first] == 0x11:
            first += 1
        count = max(struct.unpack_from('<h', d, first + 10)[0], 0)
        for e in range(first + 8, min(first + 8 + count * 64, off + sz - 63), 64):
            idv = struct.unpack_from('<I', d, e + 0x30)[0]
            if idv not in ids:
                continue
            num, r = ids[idv]
            rec = conts[num][0x34103].lstrip(b'\x11')
            if not any(struct.unpack_from('<9f', rec, r * 96 + 0x2C)):
                bad += fail(idv)
                print(f'  {path}: prop {idv} (scenery {num} record {r}) stays for a removed record')
                continue
            t = struct.unpack_from('<3f', rec, r * 96 + 0x20)
            p = struct.unpack_from('<3f', d, e + 0x18)
            q = struct.unpack_from('<4f', d, e + 0x08)
            checked += 1
            if TABLE is not None:
                if (idv + 1) * 6 > len(TABLE) or struct.unpack_from('<2H', TABLE, idv * 6) != (num, r):
                    bad += fail(idv)
                    print(f'  {path}: prop {idv} (scenery {num} record {r}) has no matching 0x34108 entry')
                    continue
            if math.dist((p[2], -p[0], p[1]), t) > 0.01 or abs(math.sqrt(sum(c * c for c in q)) - 1) > 1e-3:
                bad += fail(idv)
                print(f'  {path}: prop {idv} (scenery {num} record {r}) at{[round(v, 2) for v in (p[2], -p[0], p[1])]}, '
                      f'record at {[round(v, 2) for v in t]}')
            # The rules every shipped prop keeps (measured on all 17489 of frs-original): the prop carries its
            # record's flags, which include 0x40000000; with the table, the row keeps their low 16 bits; the
            # attribute collection is never 0. The Bounds key is one of L5RA's collections for 17384 of them (the
            # other 105 name a key found nowhere in their files), so it is required of the save's own props only.
            added = SHIPPED_ROWS is not None and idv >= SHIPPED_ROWS
            boundsKey, collection = struct.unpack_from('<2I', d, e + 0x28)
            recFlags = struct.unpack_from('<I', rec, r * 96 + 0x0C)[0]
            propFlags = struct.unpack_from('<I', d, e + 0x38)[0]
            why = []
            if propFlags != recFlags:
                why.append(f'flags {propFlags:08X}, record {recFlags:08X}')
            if not recFlags & 0x40000000:
                why.append(f'record flags {recFlags:08X} lack 0x40000000')
            if collection == 0:
                why.append('no attribute collection')
            if TABLE is not None and struct.unpack_from('<H', TABLE, idv * 6 + 4)[0] != recFlags & 0xFFFF:
                why.append(f'0x34108 flags {struct.unpack_from("<H", TABLE, idv * 6 + 4)[0]:04X}')
            if added and BOUNDS is not None and boundsKey not in BOUNDS:
                why.append(f'Bounds {boundsKey:08X} not in L5RA.BUN')
            if why:
                bad += fail(idv)
                print(f'  {path}: prop {idv} (scenery {num} record {r}): ' + '; '.join(why))
            if added:
                ADDED[collection] = ADDED.get(collection, 0) + 1
    return checked, bad


if __name__ == '__main__':
    total = fails = 0
    args = sys.argv[1:]
    expect = []
    while args[:1] in (['--table'], ['--original'], ['--expect']):
        if args[0] == '--expect':
            expect = [int(h, 16) for h in args[1].split(',')]
        else:
            region = open(args[1], 'rb').read()
            o = 0
            while o + 8 <= len(region):
                cid, sz = struct.unpack_from('<II', region, o)
                if cid == 0x34108 and args[0] == '--original':
                    SHIPPED_ROWS = sz // 6
                elif cid == 0x34108:
                    TABLE = region[o + 8:o + 8 + sz]
                elif cid == 0x8003B900 and args[0] == '--table':
                    # Bounds collections: children 0x3B901, data 16-aligned from (child + 0x17), key first.
                    BOUNDS, p = BOUNDS or set(), o + 8
                    while p + 8 <= o + 8 + sz:
                        BOUNDS.add(struct.unpack_from('<I', region, (p + 0x17) & ~0xF)[0])
                        p += 8 + struct.unpack_from('<I', region, p + 4)[0]
                o += 8 + sz
        args = args[2:]
    for path in args:
        c, b = check(path)
        total += c
        fails += b
    if SHIPPED_ROWS is not None:
        print('props added by the save, by attribute collection:',
              ', '.join(f'{k:08X} x{n}' for k, n in sorted(ADDED.items())) or 'none',
              f'({ADDED_BAD[0]} of them failing a rule)')
    for collection in expect:
        if collection not in ADDED:
            ADDED_BAD[0] += 1
            print(f'  no added prop names collection {collection:08X}')
    print(f'{total} props checked, {fails} failing a rule:', 'PASS' if fails == 0 else 'FAIL')
    if SHIPPED_ROWS is not None:
        print('added props:', 'PASS' if ADDED_BAD[0] == 0 else 'FAIL')
