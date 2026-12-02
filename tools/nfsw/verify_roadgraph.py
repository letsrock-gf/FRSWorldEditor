"""Checks a road graph the editor wrote (L5RA.BUN chunk 0x3B800, src/nfs/WorldRoadGraph.cpp) against the rules every
shipped record keeps (docs/research/nfsw-road-network-fields.md) and against the shipped file it was made from.
Usage: verify_roadgraph.py <shipped L5RA.BUN> <written L5RA.BUN> [<written STREAML5RA_25000.BUN>]
Exit 0 when every check holds."""
import collections
import struct
import sys

import road_network as rn


def load(path):
    p, base = rn.carp(open(path, "rb").read())
    r = rn.rows(p)
    t = {}
    for tag, stride in rn.STRIDE.items():
        kind, size, count, start, row = r[tag]
        t[tag] = [p[start + i * stride:start + (i + 1) * stride] for i in range(count)]
    t["hd"] = struct.unpack_from("<7H", p, r[b"RNhd"][3])
    t["len"] = len(p)
    return t


def seg(b):
    a, bb, ln, road, own, lm, fl, hb, ha = struct.unpack_from("<HHHhHHHHH", b, 0)
    return dict(a=a, b=bb, len=ln, road=road, own=own, lm=lm, fl=fl, hb=hb, ha=ha,
                vb=struct.unpack_from("<3b", b, 0x12), va=struct.unpack_from("<3b", b, 0x15))


def node(b):
    idx, pf, cnt = struct.unpack_from("<HhB", b, 0x0C)
    return dict(p=struct.unpack_from("<3f", b, 0), own=idx, pf=pf, segs=list(struct.unpack_from("<7H", b, 0x12))[:cnt], cnt=cnt)


def arc(s, nodes):
    A, B = nodes[s["a"]]["p"], nodes[s["b"]]["p"]
    if s["fl"] & 0x100:
        kb, ka = s["hb"] * 500 / 65535 / 127, s["ha"] * 500 / 65535 / 127
        P1 = [B[i] + s["vb"][i] * kb for i in range(3)]
        P2 = [A[i] + s["va"][i] * ka for i in range(3)]
    else:
        P1 = [(2 * B[i] + A[i]) / 3 for i in range(3)]
        P2 = [(B[i] + 2 * A[i]) / 3 for i in range(3)]
    total, prev, pts = 0.0, B, []
    for k in range(1, 33):
        t = k / 32
        u = 1 - t
        q = [u * u * u * B[i] + 3 * u * u * t * P1[i] + 3 * u * t * t * P2[i] + t * t * t * A[i] for i in range(3)]
        total += sum((q[i] - prev[i]) ** 2 for i in range(3)) ** 0.5
        prev = q
        pts.append(q)
    return total, pts


def main():
    old, new = load(sys.argv[1]), load(sys.argv[2])
    bad = []

    def check(ok, text):
        if not ok:
            bad.append(text)

    segs = [seg(b) for b in new[b"RNsg"]]
    nodes = [node(b) for b in new[b"RNnd"]]
    oldsegs = [seg(b) for b in old[b"RNsg"]]
    pf, lm, rd = new[b"RNpf"], new[b"RNlm"], new[b"RNrd"]
    hd = new["hd"]
    check(hd[0] == len(pf) and hd[1] == len(nodes) and hd[2] == len(segs) and hd[4] == len(rd) and hd[6] == len(lm),
          "RNhd counts %s do not match the tables" % (hd,))
    check(new["len"] % 16 == 0 and (new["len"] - old["len"]) % 16 == 0, "the payload did not grow by a multiple of 16")
    check(max(len(nodes), len(segs), len(rd), len(pf)) <= 32767, "a table passed 32767 records")
    for tag in (b"RNpf", b"RNlm", b"RNrd", b"RNnd", b"RNsg"):
        check(len(new[tag]) >= len(old[tag]), "%s lost records" % tag.decode())
    check(new[b"RNpf"][:len(old[b"RNpf"])] == old[b"RNpf"], "a shipped lane profile changed")
    check(new[b"RNlm"][:len(old[b"RNlm"])] == old[b"RNlm"], "a shipped lane map changed")
    changed_seg = [i for i in range(len(oldsegs)) if new[b"RNsg"][i] != old[b"RNsg"][i]]
    changed_node = [i for i in range(len(old[b"RNnd"])) if new[b"RNnd"][i] != old[b"RNnd"][i]]
    changed_road = [i for i in range(len(old[b"RNrd"])) if new[b"RNrd"][i] != old[b"RNrd"][i]]
    for i in changed_node:
        check(new[b"RNnd"][i][:0x10] == old[b"RNnd"][i][:0x10], "shipped node %d moved or changed profile" % i)

    for i, s in enumerate(segs):
        check(s["own"] == i, "segment %d holds index %d" % (i, s["own"]))
        check(s["a"] < len(nodes) and s["b"] < len(nodes) and s["a"] != s["b"], "segment %d has bad nodes" % i)
        check(s["lm"] < len(lm), "segment %d has no lane map" % i)
        check(-1 <= s["road"] < len(rd), "segment %d has no road" % i)
        check((s["road"] < 0) == bool(s["fl"] & 1), "segment %d: connector bit and road disagree" % i)
        # made or reshaped here (a shipped segment moved to another road keeps its shape and its stored length)
        if i >= len(oldsegs) or new[b"RNsg"][i][:6] + new[b"RNsg"][i][8:] != old[b"RNsg"][i][:6] + old[b"RNsg"][i][8:]:
            check(not s["fl"] & 0xF08C, "segment %d carries a run-time flag (%04x)" % (i, s["fl"]))
            length, _ = arc(s, nodes)
            stored = s["len"] * 1000 / 65535
            check(abs(length - stored) <= max(0.5, 0.02 * length), "segment %d: length %.1f stored, curve %.1f" % (i, stored, length))
            for v in (s["va"], s["vb"]):
                n = sum(c * c for c in v) ** 0.5
                check(120 <= n <= 128, "segment %d: a direction of length %.1f" % (i, n))
            chord = [nodes[s["b"]]["p"][k] - nodes[s["a"]]["p"][k] for k in range(3)]
            check(sum(chord[k] * s["va"][k] for k in range(3)) > 0 > sum(chord[k] * s["vb"][k] for k in range(3)),
                  "segment %d: its handles point out of it" % i)
        # lane map counts against the two profiles
        m = lm[s["lm"]]
        pa, pb = nodes[s["a"]]["pf"], nodes[s["b"]]["pf"]
        if pa >= 0 and pb >= 0 and pa < len(pf) and pb < len(pf):
            check(m[0] == pf[pa][0] and m[0x10] == pf[pb][0], "segment %d: lane map %d-%d for profiles of %d and %d lanes" %
                  (i, m[0], m[0x10], pf[pa][0], pf[pb][0]))
            check(all(v < m[0x10] for v in m[1:1 + m[0]]) and all(v < m[0] for v in m[0x11:0x11 + m[0x10]]),
                  "segment %d: its lane map names a lane the far end lacks" % i)

    uses = collections.defaultdict(list)
    for i, s in enumerate(segs):
        uses[s["a"]].append(i)
        uses[s["b"]].append(i)
    for i, n in enumerate(nodes):
        check(n["own"] == i, "node %d holds index %d" % (i, n["own"]))
        check(-1 <= n["pf"] < len(pf), "node %d has no profile" % i)
        check(sorted(n["segs"]) == sorted(uses[i]), "node %d lists %s, segments at it are %s" % (i, n["segs"], uses[i]))
        check(1 <= n["cnt"] <= 7, "node %d has %d segments" % (i, n["cnt"]))
        if n["cnt"] == 2:
            s0, s1 = segs[n["segs"][0]], segs[n["segs"][1]]
            check(s0["road"] == s1["road"], "node %d joins two segments of different roads (%d, %d)" % (i, s0["road"], s1["road"]))
            a0, a1 = s0["a"] == i, s1["a"] == i
            b0, b1 = bool(s0["fl"] & (0x400 if a0 else 0x200)), bool(s1["fl"] & (0x400 if a1 else 0x200))
            check((b0 == b1) == (a0 != a1), "node %d: the two segments' flip bits disagree" % i)

    # every road one simple chain, its length the sum of its segments' / 4
    by_road = collections.defaultdict(list)
    for i, s in enumerate(segs):
        if s["road"] >= 0:
            by_road[s["road"]].append(i)
    for r, members in by_road.items():
        deg = collections.Counter()
        for i in members:
            deg[segs[i]["a"]] += 1
            deg[segs[i]["b"]] += 1
        ends = [n for n, d in deg.items() if d == 1]
        check(len(ends) == 2 and all(d <= 2 for d in deg.values()), "road %d is not one chain (%d segments, %d ends)" % (r, len(members), len(ends)))
        for n, d in deg.items():
            if d == 2:
                check(nodes[n]["cnt"] == 2, "road %d runs through node %d, where %d segments meet" % (r, n, nodes[n]["cnt"]))
        if r >= len(old[b"RNrd"]) or r in changed_road:
            total = sum(segs[i]["len"] for i in members)
            stored = struct.unpack_from("<H", rd[r], 2)[0]
            check(abs(stored - min(65535, total / 4)) <= 1, "road %d: length %d, its segments' sum / 4 is %.1f" % (r, stored, total / 4))
            check(rd[r][0:2] == b"\x00\x01", "road %d: cost factor is not 1.0" % r)

    listed = None
    if len(sys.argv) > 3:
        import grid_lists
        listed = collections.defaultdict(set)
        for raw in grid_lists.chunks(open(sys.argv[3], "rb").read(), 0x3B802):
            f = 0
            while f < 16 and raw[f] == 0x11:
                f += 1
            d = raw[f:]
            at = 48 + grid_lists.u32(d, 48 + 12)
            origin = None
            for _ in range(grid_lists.u32(d, 48 + 8)):
                counts = d[at + 8:at + 12]
                offs = struct.unpack_from("<4H", d, at + 12)
                cell = struct.unpack_from("<H", d, at + 4)[0]
                check(offs == (0, 4 * counts[0], 4 * (counts[0] + counts[1]), 4 * (counts[0] + counts[1] + counts[2])),
                      "grid cell %d: list offsets %s for counts %s" % (cell, offs, tuple(counts)))
                for i in range(counts[3]):
                    v = grid_lists.u32(d, at + 0x14 + offs[3] + 4 * i)
                    check(v < len(segs), "grid cell %d lists segment %d, past the end" % (cell, v))
                    listed[v].add(cell)
                at += 0x14 + 4 * sum(counts)
        for i in list(range(len(oldsegs), len(segs))) + changed_seg:
            check(len(listed.get(i, ())) > 0, "segment %d is in no grid cell's list" % i)

    new_segs = len(segs) - len(oldsegs)
    joins = sum(1 for i in changed_node if len(nodes[i]["segs"]) != node(old[b"RNnd"][i])["cnt"])
    print("road graph: %d segments (+%d), %d nodes (+%d), %d roads (+%d), %d profiles (+%d), %d lane maps (+%d)" % (
        len(segs), new_segs, len(nodes), len(nodes) - len(old[b"RNnd"]), len(rd), len(rd) - len(old[b"RNrd"]),
        len(pf), len(pf) - len(old[b"RNpf"]), len(lm), len(lm) - len(old[b"RNlm"])))
    print("shipped records changed: %d segments, %d nodes (%d took a segment), %d roads" % (
        len(changed_seg), len(changed_node), joins, len(changed_road)))
    if listed is not None:
        print("grid: %d of the new or changed segments listed" % sum(1 for i in list(range(len(oldsegs), len(segs))) + changed_seg if listed.get(i)))
    for line in bad[:40]:
        print("FAIL", line)
    print("verify_roadgraph: %s" % ("OK" if not bad else "%d problems" % len(bad)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
