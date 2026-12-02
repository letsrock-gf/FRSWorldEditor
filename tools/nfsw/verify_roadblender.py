"""Checks a baked road piece edited in Blender and baked again (test_roadblender.ps1), in the written section files
and the edit list of each step:
  A1  the first bake: every piece a new model (N line, kept NEW_*.obj)
  U1  the Blender edit taken back with Ctrl+Z, saved: the piece is A1's again (a NEW_ file, A1's object)
  E1  the Blender edit saved: exactly one piece is kept as HAND_*.obj (marked "# frs-by-hand") and its object in the
      section files differs from A1's
  B1  baked again: the edited piece keeps E1's HAND_ file and object; every other piece is made again (a new NEW_
      file) and comes out as A1 made it, and no piece is missing or extra
  D1  the editor started again (the list read back) and baked again: as B1
  C2  Roads > Remove baked roads: the edited piece alone stays, as E1 has it
Usage: verify_roadblender.py <test folder>"""
import os
import struct
import sys

root = sys.argv[1]
ok_all = True


def check(ok, text):
    global ok_all
    ok_all &= bool(ok)
    print(("   ok   " if ok else "   FAIL ") + text)
    return ok


LOADER_ALIGNED = {0x134011, 0x134900, 0x134B01, 0x134B02, 0x134B03, 0x134C05, 0x134C06, 0x13401A}


def chunks(b, s, e):
    p, res = s, []
    while p + 8 <= e:
        k, n = struct.unpack_from("<II", b, p)
        if p + 8 + n > e:
            return res
        res.append((k, p, p + 8 + n))
        p += 8 + n
    return res


def canon(b, k, s, e):
    """An object as the game reads it: ids and payloads, fillers and alignment dropped."""
    if k & 0x80000000:
        return (k, tuple(canon(b, *c) for c in chunks(b, s + 8, e) if c[0] != 0))
    d = (s + 8 + 0xF) & ~0xF if k in LOADER_ALIGNED else s + 8
    return (k, bytes(b[d:e]))


def objects(folder):
    """Every model object (0x80134010) of the written .BUN files, by the hash in its header."""
    found = {}

    def walk(b, s, e, depth):
        for k, cs, ce in chunks(b, s, e):
            if k == 0x80134010:
                for k2, s2, e2 in chunks(b, cs + 8, ce):
                    if k2 == 0x134011:
                        d = (s2 + 8 + 0xF) & ~0xF
                        found[struct.unpack_from("<I", b, d + 0x10)[0]] = canon(b, k, cs, ce)
            elif k & 0x80000000 and depth < 4:
                walk(b, cs + 8, ce, depth + 1)

    for name in os.listdir(folder):
        if name.upper().endswith(".BUN"):
            b = open(os.path.join(folder, name), "rb").read()
            walk(b, 0, len(b), 0)
    return found


def new_models(folder):
    """N lines of the edit list: hash -> kept file name."""
    path = os.path.join(folder, "frs-original", "L5RA-edits.txt")
    out = {}
    for line in open(path).read().splitlines() if os.path.exists(path) else []:
        f = line.split()
        if f and f[0] == "N" and len(f) > 3:
            out[int(f[2], 16)] = f[3]
    return out


steps = {}
for step in ("A1", "U1", "E1", "B1", "D1", "C2"):
    folder = os.path.join(root, step)
    if not os.path.isdir(folder):
        check(False, f"{step}: no folder kept")
        continue
    steps[step] = (new_models(folder), objects(folder))
    print(f"{step}: {len(steps[step][0])} N lines, {len(steps[step][1])} objects in the written files")
if len(steps) < 6:
    print("SOME FAILED")
    sys.exit(1)

a_list, a_obj = steps["A1"]
e_list, e_obj = steps["E1"]
hand = [h for h, f in e_list.items() if f.upper().startswith("HAND_")]
check(len(a_list) > 1, f"A1: the bake made {len(a_list)} pieces")
check(all(f.upper().startswith("NEW_") for f in a_list.values()), "A1: every piece is kept as NEW_*.obj")
if not check(len(hand) == 1, f"E1: exactly one piece kept as HAND_ ({len(hand)})"):
    print("SOME FAILED")
    sys.exit(1)
edited = hand[0]
print(f"   edited piece {edited:08X}, kept as {e_list[edited]}")
kept = os.path.join(root, "E1", "frs-original", "meshes", e_list[edited])
check(os.path.exists(kept) and "# frs-by-hand" in open(kept).read(2000), "E1: its kept OBJ says # frs-by-hand")
check(edited in a_list, "E1: the edited piece is one the bake made")
check(edited in e_obj and edited in a_obj and e_obj[edited] != a_obj[edited],
      "E1: its object in the written files is not the baked one (the edit is in the game's files)")
check(set(e_list) == set(a_list), "E1: the other pieces are still there")

u_list, u_obj = steps["U1"]
check(u_list.get(edited, "").upper().startswith("NEW_"), f"U1: after Ctrl+Z the piece is kept as {u_list.get(edited)}")
check(u_obj.get(edited) == a_obj.get(edited), "U1: its object is the baked one again")

for step in ("B1", "D1"):
    s_list, s_obj = steps[step]
    check(s_list.get(edited) == e_list[edited], f"{step}: the edited piece keeps its HAND_ file ({s_list.get(edited)})")
    check(s_obj.get(edited) == e_obj[edited], f"{step}: its object is the edited one, byte for byte")
    others = set(a_list) - {edited}
    check(set(s_list) == set(a_list), f"{step}: the same {len(a_list)} pieces, none missing or extra "
          f"({len(set(a_list) - set(s_list))} missing, {len(set(s_list) - set(a_list))} extra)")
    remade = [h for h in others if s_list.get(h) and s_list[h] != a_list[h] and s_list[h].upper().startswith("NEW_")]
    check(len(remade) == len(others), f"{step}: {len(remade)} of {len(others)} other pieces made again (new NEW_ files)")
    same = [h for h in others if s_obj.get(h) is not None and s_obj.get(h) == a_obj.get(h)]
    check(len(same) == len(others), f"{step}: {len(same)} of {len(others)} other pieces come out as the first bake made them")

c_list, c_obj = steps["C2"]
check(list(c_list) == [edited], f"C2: Remove baked roads leaves the edited piece alone ({len(c_list)} N lines)")
check(c_obj.get(edited) == e_obj[edited], "C2: and it is the edited one")
print("ALL PASS" if ok_all else "SOME FAILED")
sys.exit(0 if ok_all else 1)
