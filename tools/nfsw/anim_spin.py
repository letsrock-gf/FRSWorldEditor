"""Survey the spins of NFS World's world animations (read-only), the way nfsw.exe sets them up.

What the game does (static addresses, a Ghidra project, 2026-12-02):
  loader 0x750B80   section 25002 (0x61AA) is the library: its trees are kept, up to 8 entities each.
                    In any other section an entity with flags @0x46 & 2 takes the spins (i16 @0x5C/@0x5E/@0x60,
                    i16 @0x6C) of the library tree whose first entity's hash @0x40 equals its @0x48 or @0x4C,
                    and that library tree's other entities (and frames) are appended to its tree. Flags & 4 with
                    @0x70 != 0 copies the parent's spins and frames.
  setup 0x7503B0    channel k (x, y, z) per entity: rate = i16 @0x5C/@0x5E/@0x60, swing = |i16 @0x6C| when rate != 0.
  init 0x74F090     count = int(swing * 2 / (rate * 0.13333) + 0.5); count > 0 makes a table of a half sine
                    times swing (degrees).
  update 0x74FCE0   only when some channel's rate > 0: each channel steps with dt * 0.5 (0x74EF90): no table ->
                    angle += rate * dt' (degrees, wrapped to 0..360); table -> index = int(t * 30), sign flips at
                    each wrap (a swing back and forth). Then pose = Rx * Ry * Rz * pose (0x74F160, 0x6105D0).
Usage: anim_spin.py <TRACKS dir> [--check]   (--check: exit 1 unless the counts below hold)"""
import glob
import os
import struct
import sys
from collections import Counter


def payload(pos):
    return (pos + 0x17) & ~15


def entities_of(path):
    """Yield (section number, tree index, entity bytes, has frames) for one section file."""
    b = open(path, "rb").read()
    section, tree, out = None, -1, []
    pos, last = 0, None
    while pos + 8 <= len(b):
        cid, size = struct.unpack_from("<II", b, pos)
        if pos + 8 + size > len(b):
            break
        if cid == 0x37220:
            section = struct.unpack_from("<I", b, payload(pos) + 8)[0]
        elif cid == 0x37260:
            tree += 1
        elif cid == 0x37250:
            e = payload(pos)
            last = [section, tree, b[e:e + 0x74], False]
            out.append(last)
        elif cid == 0x37240 and last:
            last[3] = True
        pos += 8 + size
    return out


def main():
    tracks = sys.argv[1]
    library, rows = {}, []
    for path in sorted(glob.glob(os.path.join(tracks, "STREAML5RA_*.BUN"))):
        for section, tree, e, frames in entities_of(path):
            if section == 25002:
                library.setdefault((os.path.basename(path), tree), []).append(e)
            else:
                rows.append((os.path.basename(path), section, e, frames))
    by_root = {struct.unpack_from("<I", t[0], 0x40)[0]: t for t in library.values()}

    kinds, spinning, swinging, children = Counter(), 0, 0, 0
    samples = []
    for name, section, e, frames in rows:
        flags = e[0x46]
        spins = list(struct.unpack_from("<3h", e, 0x5C))
        swing = struct.unpack_from("<h", e, 0x6C)[0]
        extra = 0
        if flags & 2:
            lib = by_root.get(struct.unpack_from("<I", e, 0x48)[0]) or by_root.get(struct.unpack_from("<I", e, 0x4C)[0])
            if lib is None:
                kinds["library entry missing"] += 1
                continue
            spins = list(struct.unpack_from("<3h", lib[0], 0x5C))
            swing = struct.unpack_from("<h", lib[0], 0x6C)[0]
            extra = len(lib) - 1
        children += extra
        moves = any(s > 0 for s in spins)
        table = moves and swing != 0
        kinds[("frames " if frames else "") + ("swing" if table else "spin" if moves else "still")] += 1
        spinning += moves and not table
        swinging += table
        if moves and len(samples) < 8:
            pos = struct.unpack_from("<3f", e, 0x30)
            samples.append("%s %d spins %s swing %d +%d library parts at (%.0f, %.0f, %.0f)" %
                           (name, section, spins, swing, extra, *pos))
    print("library trees %d; section entities %d; appended library parts %d" % (len(library), len(rows), children))
    print("kinds:", dict(kinds))
    for s in samples:
        print("  ", s)
    if "--check" in sys.argv:
        # The shipped Palmont files: every flag-2 entity finds its library tree and some of them move.
        ok = kinds["library entry missing"] == 0 and spinning + swinging > 0
        print("check:", "OK" if ok else "FAILED")
        sys.exit(0 if ok else 1)


main()
