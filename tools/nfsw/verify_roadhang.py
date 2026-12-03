"""Reproduce nfsw.exe's load-time traffic flag pass (0x7EBB00 / 0x7EBA50) on an L5RA.BUN road graph and find the
forced cycles that make the path walker 0x892570 spin forever.

Usage: verify_roadhang.py <L5RA.BUN> [first_appended_segment=10898]
Exit 0 when no forced cycle exists; exit 1 when one exists (the game's traffic freezes on it).

Segment-direction (seg, d): d = index of the EXIT node in seg (+0 = node A for d 0, +2 = node B for d 1), so d 1 = A->B.
Code facts mirrored here (static addresses, nfsw.exe):
  alive(s,d)     0x7E58C0 / 0x7EBA50 / 0x87C970: d1 alive = !(f & 2); d0 alive = ((f>>1)&1) == ((f>>3)&1)
  continuations  0x7E58C0 + 0x87C970: segs at exit node, minus s itself, minus connector->connector (both f&1),
                 candidate dir = (cand.nodeA == exit node), kept only if alive
  count          0x88FD10 (via 0x889800) = number of continuations
  dead-end test  0x7EA010: count == 0
  lane test      0x7EA080: no lane pair (a,b) of the lane-map walk (0x7E5A40, step 0x7E1F70, end 0x7E20D0) passes
                 0x7E2160 = alive && 0x7E1E40 (a, b in travel-direction lanes) && lane type 1 at entry (0x7E1ED0)
                 && lane type 1 at exit (0x7E1F20)
  0x7EBA50       if alive and (count == 0 or no lane): d1 -> f ^= 2, f ^= 8; d0 -> f ^= 8 (i.e. mark dead)
  0x7EBB00       f &= ~8 on all, then sweep 0x7EBA50(i,0), 0x7EBA50(i,1) over all segments until nothing changes
"""
import struct
import sys

import road_network as rn

LANE_TYPE_DRIVABLE = 1
MAX_LANE_STEPS = 1000


def load(path):
    p, _ = rn.carp(open(path, "rb").read())
    r = rn.rows(p)
    t = {}
    for tag, stride in rn.STRIDE.items():
        _, _, count, start, _ = r[tag]
        t[tag] = [p[start + i * stride:start + (i + 1) * stride] for i in range(count)]
    return t


class Graph:
    def __init__(self, t):
        self.seg = []
        for b in t[b"RNsg"]:
            a, bb, _, _, _, lm, fl = struct.unpack_from("<HHHhHHH", b, 0)
            self.seg.append([a, bb, lm, fl])
        self.node = []
        for b in t[b"RNnd"]:
            pos = struct.unpack_from("<3f", b, 0)
            pf, cnt = struct.unpack_from("<hB", b, 0x0E)
            self.node.append((pos, pf, list(struct.unpack_from("<7H", b, 0x12))[:cnt]))
        self.pf = t[b"RNpf"]
        self.lm = t[b"RNlm"]
        self.anomalies = []

    def flags(self, s):
        return self.seg[s][3]

    def alive(self, s, d):
        f = self.flags(s)
        if d:
            return not (f >> 1) & 1
        return ((f >> 1) & 1) == ((f >> 3) & 1)

    def exit_node(self, s, d):
        return self.seg[s][d]

    def conts(self, s, d):
        n = self.exit_node(s, d)
        out = []
        for c in self.node[n][2]:
            if c == s:
                continue
            if self.flags(s) & 1 and self.flags(c) & 1:
                continue
            dc = 1 if self.seg[c][0] == n else 0
            if self.alive(c, dc):
                out.append((c, dc))
        return out

    # ---- lane test 0x7EA080 ----
    def _prof(self, s, d, entry):
        a, b, _, f = self.seg[s]
        if entry:   # 0x7DFC10
            node = b if d == 0 else a
            bit = (f >> 10) & 1 if d else (f >> 9) & 1
        else:       # 0x7DFC80
            node = self.seg[s][d]
            bit = (f >> 9) & 1 if d else (f >> 10) & 1
        return self.node[node][1], int(d == 0) ^ bit

    def _lane_ok(self, prof, flip, lane):
        P = self.pf[prof]
        split = P[1] if flip == 0 else P[0] - P[1]
        if lane < split:
            return False
        idx = P[0] - lane - 1 if flip else lane
        if not 0 <= idx < 15:
            self.anomalies.append("lane index %d out of range in profile %d" % (idx, prof))
            return False
        return struct.unpack_from("<I", P, 4 + 4 * idx)[0] & 0xF == LANE_TYPE_DRIVABLE

    def _good_pair(self, s, d, a, b):  # 0x7E2160 returns 0
        if not self.alive(s, d):
            return False
        pe, fe = self._prof(s, d, True)
        px, fx = self._prof(s, d, False)
        return self._lane_ok(pe, fe, a) and self._lane_ok(px, fx, b)

    def _end(self, s, d):  # 0x7E20D0
        L = self.lm[self.seg[s][2]]
        return (L[0x10], L[0]) if d == 0 else (L[0], L[0x10])

    def _step(self, s, d, a, b):  # 0x7E1F70, transcribed from assembly
        L = self.lm[self.seg[s][2]]
        rev = d == 0
        a1, b1 = a + 1, b + 1
        na, nb = a, b
        skip_a = False
        if b1 != (L[0] if rev else L[0x10]):
            v = L[0x10] - L[L[0] - b1] - 1 if rev else L[b1 + 0x11]
            if v == a:
                skip_a = True
        if not skip_a:
            v = L[0] - L[0x10 + L[0x10] - a] - 1 if rev else L[a + 1]
            if v != b1:
                na = a1
        skip_b = False
        if a1 != (L[0x10] if rev else L[0]):
            v = L[0] - L[0x10 + L[0x10] - a1] - 1 if rev else L[a1 + 1]
            if v == b:
                skip_b = True
        if not skip_b:
            v = L[0x10] - L[L[0] - b] - 1 if rev else L[b + 0x11]
            if v != a1:
                nb = b1
        return na, nb

    def no_lane(self, s, d):  # 0x7EA080 true
        a = b = 0
        end = self._end(s, d)
        for _ in range(MAX_LANE_STEPS):
            if (a, b) == end:
                return True
            if self._good_pair(s, d, a, b):
                return False
            try:
                a, b = self._step(s, d, a, b)
            except IndexError:
                self.anomalies.append("lane walk out of range seg %d dir %d" % (s, d))
                return True
        self.anomalies.append("lane walk did not reach end seg %d dir %d" % (s, d))
        return True

    # ---- 0x7EBB00 ----
    def flag_pass(self):
        for sg in self.seg:
            sg[3] &= 0xFFF7
        sweeps = 0
        while True:
            sweeps += 1
            changed = False
            for s in range(len(self.seg)):
                for d in (0, 1):
                    if self._mark(s, d):
                        changed = True
            if not changed:
                return sweeps

    def _mark(self, s, d):  # 0x7EBA50
        if not self.alive(s, d):
            return False
        if self.conts(s, d) and not self.no_lane(s, d):
            return False
        if d:
            self.seg[s][3] ^= 2
        self.seg[s][3] ^= 8
        return True

    # ---- 0x892570 spin pattern ----
    def forced_cycles(self):
        """Cycles of alive segdirs where every member has exactly one continuation."""
        nxt = {}
        for s in range(len(self.seg)):
            for d in (0, 1):
                if self.alive(s, d):
                    c = self.conts(s, d)
                    if len(c) == 1:
                        nxt[(s, d)] = c[0]
        cycles, state = [], {}
        for start in nxt:
            path, x = [], start
            while x in nxt and x not in state:
                state[x] = start
                path.append(x)
                x = nxt[x]
            if x in state and state[x] == start and x in path:
                cycles.append(path[path.index(x):])
        return cycles

    def walk(self, sd, cyc_members, limit=100000):
        """0x892570 second loop with no path entry consumed: follow count==1 steps."""
        seen = set()
        x = sd
        for _ in range(limit):
            c = self.conts(*x)
            if not c:
                return "stops (count 0 at %s)" % fmt(x)
            if len(c) > 1:
                return "branch (count %d at %s): consumes path entry" % (len(c), fmt(x))
            if x in cyc_members or x in seen:
                return "SPINS: forced cycle reached at %s" % fmt(x)
            seen.add(x)
            x = c[0]
        return "limit"

    def reach_cycle(self, starts, cyc_members):
        """Any choice at branches: can an alive walk from starts reach a forced cycle?"""
        todo = [s for s in starts if self.alive(*s)]
        seen = set(todo)
        while todo:
            x = todo.pop()
            if x in cyc_members:
                return x
            for y in self.conts(*x):
                if y not in seen:
                    seen.add(y)
                    todo.append(y)
        return None


def fmt(sd):
    return "%d.%s" % (sd[0], "AB" if sd[1] else "BA")


def main():
    path = sys.argv[1]
    first = int(sys.argv[2]) if len(sys.argv) > 2 else 10898
    g = Graph(load(path))
    nseg = len(g.seg)
    file_f2 = sum(1 for sg in g.seg if sg[3] & 2)
    file_f8 = sum(1 for sg in g.seg if sg[3] & 8)
    neg_pf = sum(1 for n in g.node if n[1] < 0)
    sweeps = g.flag_pass()
    print("== %s" % path)
    print("segments %d nodes %d; file flags: 0x2 on %d, 0x8 on %d; nodes with profile < 0: %d" % (
        nseg, len(g.node), file_f2, file_f8, neg_pf))
    alive_n = sum(g.alive(s, d) for s in range(nseg) for d in (0, 1))
    print("flag pass: %d sweeps; alive segment-directions %d of %d" % (sweeps, alive_n, 2 * nseg))
    if first < nseg:
        print("appended segments %d..%d (A->B = dir 1, B->A = dir 0):" % (first, nseg - 1))
        for s in range(first, nseg):
            a, b, lm, f = g.seg[s]
            pa = g.node[a][0]
            print("  seg %5d  A %5d B %5d  flags %04x  A->B %-5s cont %-2s  B->A %-5s cont %-2s  A pos (%.0f %.0f %.0f)" % (
                s, a, b, f, "alive" if g.alive(s, 1) else "dead", len(g.conts(s, 1)) if g.alive(s, 1) else "-",
                "alive" if g.alive(s, 0) else "dead", len(g.conts(s, 0)) if g.alive(s, 0) else "-", *pa))
    cycles = g.forced_cycles()
    members = {x for c in cycles for x in c}
    print("forced cycles (every step the only counted continuation): %d" % len(cycles))
    for c in cycles:
        print("  len %d: %s" % (len(c), " -> ".join(fmt(x) for x in c)))
    if first < nseg:
        starts = [(s, d) for s in range(first, nseg) for d in (0, 1) if g.alive(s, d)]
        print("forced walk (0x892570 with path left) from each alive appended segdir:")
        for sd in starts:
            print("  %-9s %s" % (fmt(sd), g.walk(sd, members)))
        hit = g.reach_cycle(starts, members)
        print("forced cycle reachable from appended segdirs (any branch choice): %s" % (fmt(hit) if hit else "no"))
    for a in sorted(set(g.anomalies))[:10]:
        print("anomaly:", a)
    return 1 if cycles else 0


if __name__ == "__main__":
    sys.exit(main())
