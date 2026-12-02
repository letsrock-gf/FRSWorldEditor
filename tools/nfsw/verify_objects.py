r"""Checks the moving scenery a save wrote (edit list XO lines, io/WorldObjectMotion.h) against the layout of a
shipped Palmont tree with frames (read-only).

For every XO line of the saved list: the section file holds one 0x37220 header whose three counts equal its trees
and whose section field is the file's number, the trees sit at the end of the file, and the tree of that hash is
0x37260 (1 entity), 0x37250, 0x37240, 0x37270 in a row, each payload at (chunk + 0x17) & ~15 behind 0x11 filler,
as in the reference file. Its entity has the reference's sizes and constant fields (parent 0xFF, flags 0, the same
model @0x48 and @0x4C, @0x68 = 0x80000000 | frames, @0x64 = frames = 0x37240 size / 64, section @0x62), its rest
matrix is its first frame, its frames are the kept file's, its model is in the file's solid list, and the still
copy it replaced is no longer a P line.
Usage: verify_objects.py <scratch save folder> <reference section file> [<lines given>]   (exit 1 on any failure)"""
import os
import struct
import sys

HEADER, FRAMES, ENTITY, TREE, END = 0x37220, 0x37240, 0x37250, 0x37260, 0x37270


def chunks(b):
    """Top-level chunks: (offset, id, size, payload offset)."""
    out, pos = [], 0
    while pos + 8 <= len(b):
        cid, size = struct.unpack_from("<II", b, pos)
        if pos + 8 + size > len(b):
            break
        out.append((pos, cid, size, (pos + 0x17) & ~15))
        pos += 8 + size
    return out


def aligned(b, c):
    pos, _, size, payload = c
    return payload <= pos + 8 + size and all(x == 0x11 for x in b[pos + 8:payload])


def trees(b):
    """[(entity bytes, frames bytes, [chunks])] of a section file, and its header chunk."""
    cs, out, header = chunks(b), [], None
    for k, c in enumerate(cs):
        if c[1] == HEADER:
            header = c
        if c[1] == TREE:
            group = cs[k:k + 4]
            if [g[1] for g in group] == [TREE, ENTITY, FRAMES, END]:
                e, f = group[1], group[2]
                out.append((b[e[3]:e[3] + 0x74], b[f[3]:f[0] + 8 + f[2]], group))
            else:
                out.append((None, None, group))
    return out, header


def main():
    save, reference = sys.argv[1], sys.argv[2]
    # The XO lines given to the save name where the still copy they replace stands (x y z after the file name).
    replaced = {}
    if len(sys.argv) > 3:
        for line in open(sys.argv[3]):
            f = line.split()
            if f and f[0] == "XO" and len(f) >= 9:
                replaced[f[2]] = (float(f[6]), float(f[7]), float(f[8]))
    fails = []

    def check(ok, what):
        if not ok:
            fails.append(what)

    ref = open(reference, "rb").read()
    ref_trees, ref_header = trees(ref)
    framed = [t for t in ref_trees if t[0] is not None]
    check(framed, "reference %s: no tree with frames" % reference)
    ref_entity = framed[0][0]

    listed = open(os.path.join(save, "frs-original", "L5RA-edits.txt"), encoding="utf-8", errors="replace").read()
    xo = [l.split() for l in listed.splitlines() if l.startswith("XO ")]
    stills = [l.split() for l in listed.splitlines() if l.startswith("P ")]
    check(xo, "the saved list has no XO line")
    by_section = {}
    for f in xo:
        by_section.setdefault(int(f[1]), []).append(f)

    checked = 0
    for section, lines in sorted(by_section.items()):
        path = os.path.join(save, "STREAML5RA_%d.BUN" % section)
        if not os.path.exists(path):
            check(False, "section %d: no file written" % section)
            continue
        b = open(path, "rb").read()
        found, header = trees(b)
        check(header is not None, "section %d: no 0x37220 header" % section)
        if header:
            counts = struct.unpack_from("<4I", b, header[3])
            check(counts[0] == counts[1] == counts[3] == len(found), "section %d: header %s, %d trees" %
                  (section, counts, len(found)))
            check(counts[2] == section, "section %d: header names section %d" % (section, counts[2]))
            check(header[2] == ref_header[2] and aligned(b, header), "section %d: header chunk not as shipped" % section)
        last = chunks(b)[-1]
        check(last[1] == END and last[0] + 8 + last[2] == len(b), "section %d: trees not at the end" % section)
        by_hash = {struct.unpack_from("<I", e, 0x40)[0]: (e, fr, g) for e, fr, g in found if e}
        for f in lines:
            hash_, model = int(f[2], 16), int(f[3], 16)
            what = "section %d tree %s" % (section, f[2])
            if hash_ not in by_hash:
                check(False, what + ": not in the file")
                continue
            e, frames, group = by_hash[hash_]
            check(all(aligned(b, c) for c in group), what + ": payload not at (chunk + 0x17) & ~15 behind 0x11")
            check(struct.unpack_from("<I", b, group[0][3])[0] == 1, what + ": 0x37260 does not say 1 entity")
            check(b[group[3][3]:group[3][3] + 4] == b"\x69\x69\x69\x69", what + ": 0x37270 payload")
            check(group[1][0] + 8 + group[1][2] - group[1][3] == 0x74, what + ": entity payload not 0x74 bytes")
            n = len(frames) // 64
            check(len(frames) % 64 == 0 and n > 0, what + ": frames not whole float4x4")
            kept = open(os.path.join(save, "frs-original", "objects", f[5]), "rb").read()
            check(kept == frames, what + ": frames differ from " + f[5])
            check(e[:64] == frames[:64], what + ": rest matrix is not the first frame")
            for at, size in ((0x44, 1), (0x46, 2)):
                check(e[at:at + size] == ref_entity[at:at + size], what + ": @0x%X %s, reference %s" %
                      (at, e[at:at + size].hex(), ref_entity[at:at + size].hex()))
            check(e[0x45] == int(f[4], 16), what + ": rate byte")
            check(struct.unpack_from("<II", e, 0x48) == (model, model), what + ": model @0x48/@0x4C")
            check(struct.unpack_from("<H", e, 0x62)[0] == section, what + ": section @0x62")
            check(struct.unpack_from("<I", e, 0x64)[0] == n, what + ": @0x64 is not the frame count")
            flags = struct.unpack_from("<I", e, 0x68)[0]
            ref_flags = struct.unpack_from("<I", ref_entity, 0x68)[0]
            check(flags >> 16 == ref_flags >> 16 and flags & 0xFFFF == n, what + ": @0x68 %08X" % flags)
            check(e[0x5C:0x62] == bytes(6) and e[0x6C:0x74] == bytes(8), what + ": spins or swing set")
            solids = [c for c in chunks(b) if c[1] == 0x80134000]
            check(any(struct.pack("<I", model) in b[c[0]:c[0] + 8 + c[2]] for c in solids),
                  what + ": model %08X not in the file's solid list" % model)
            if f[2] in replaced:
                x, y, z = replaced[f[2]]
                check(not any(int(s[1]) == section and s[3].upper() == f[3].upper() and
                              abs(float(s[16]) - x) < 0.5 and abs(float(s[17]) - y) < 0.5 for s in stills),
                      what + ": the still copy it replaces is still a P line")
            checked += 1

    print("%d moving parts checked in %d sections against %s" % (checked, len(by_section), os.path.basename(reference)))
    for f in fails:
        print("FAIL " + f)
    print("check:", "OK" if not fails and checked == len(xo) else "FAILED")
    sys.exit(0 if not fails and checked == len(xo) else 1)


main()
