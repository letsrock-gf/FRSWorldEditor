#include "nfs/WorldRoadGraph.h"

#include "core/Log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <tuple>

namespace nfs {

std::vector<GraphRoad>& WorldGraphRoads() {
    static std::vector<GraphRoad> roads;
    return roads;
}

namespace {

template <class T>
T Get(const std::vector<u8>& bytes, size_t at) { T value; std::memcpy(&value, bytes.data() + at, sizeof(T)); return value; }
template <class T>
void Put(std::vector<u8>& bytes, size_t at, T value) { std::memcpy(bytes.data() + at, &value, sizeof(T)); }

constexpr size_t kNode = 32, kSegment = 24, kRoad = 8, kProfile = 64, kLaneMap = 32;
constexpr float kLengthUnit = 65535.0f / 1000.0f;   // segment +04 (0xC86BA0)
constexpr float kHandleUnit = 65535.0f / 500.0f;    // segment +0E, +10 (0xCC5F7C)
constexpr float kLaneUnit   = 8191.0f / 100.0f;     // profile widths and offsets (0xCCD454)
constexpr float kReach      = 30.0f;                // a loose end this near one of the game's roads joins it
constexpr float kNodeSnap   = 8.0f;                 // ...at the game's node when one is this near along the road
constexpr float kMaxLeg     = 200.0f;               // shipped segments reach 260 m; the field holds 1000
constexpr size_t kMaxPerNode = 7;                   // the node record's seven slots
constexpr size_t kMaxIndex  = 32767;                // indices are read as signed shorts

// A segment's curve from its node A to its node B, in collision axes.
struct Bezier { Vec3 a, ca, cb, b; };

Vec3 At(const Bezier& c, float t) {
    const float u = 1.0f - t;
    return c.a * (u * u * u) + c.ca * (3.0f * u * u * t) + c.cb * (3.0f * u * t * t) + c.b * (t * t * t);
}

float ArcLength(const Bezier& c) {
    float length = 0.0f;
    Vec3 previous = c.a;
    for (int i = 1; i <= 32; ++i) { const Vec3 p = At(c, i / 32.0f); length += Length(p - previous); previous = p; }
    return length;
}

void Split(const Bezier& c, float t, Bezier& first, Bezier& second) {
    const auto mix = [t](const Vec3& p, const Vec3& q) { return p + (q - p) * t; };
    const Vec3 ab = mix(c.a, c.ca), bc = mix(c.ca, c.cb), cd = mix(c.cb, c.b);
    const Vec3 abc = mix(ab, bc), bcd = mix(bc, cd), middle = mix(abc, bcd);
    first = { c.a, ab, abc, middle };
    second = { middle, bcd, cd, c.b };
}

// Game axes (x, y on the ground, z up) to the collision's (x = -game y, up, z = game x).
Vec3 ToCollision(const Vec3& g) { return { -g.y, g.z, g.x }; }

struct Tables {
    std::vector<u8> laneMaps, nodes, profiles, roads, segments;
    std::vector<bool> ours;   // by segment: made here for a road of the editor's

    size_t Nodes() const { return nodes.size() / kNode; }
    size_t Segments() const { return segments.size() / kSegment; }
    size_t Roads() const { return roads.size() / kRoad; }

    // ---- nodes
    Vec3 Position(u16 n) const { return { Get<float>(nodes, n * kNode), Get<float>(nodes, n * kNode + 4), Get<float>(nodes, n * kNode + 8) }; }
    i16  Profile(u16 n) const { return Get<i16>(nodes, n * kNode + 0x0E); }
    size_t Degree(u16 n) const { return nodes[n * kNode + 0x10]; }
    u16  SegmentAt(u16 n, size_t k) const { return Get<u16>(nodes, n * kNode + 0x12 + 2 * k); }
    u16 AddNode(const Vec3& position, i16 profile) {
        const u16 index = (u16)Nodes();
        nodes.resize(nodes.size() + kNode, 0xAA);
        const size_t at = index * kNode;
        const float xyz[3] = { position.x, position.y, position.z };
        std::memcpy(nodes.data() + at, xyz, sizeof(xyz));
        Put<u16>(nodes, at + 0x0C, index);
        Put<i16>(nodes, at + 0x0E, profile);
        nodes[at + 0x10] = 0;
        return index;
    }
    bool Attach(u16 n, u16 segment) {
        const size_t count = Degree(n);
        if (count >= kMaxPerNode) return false;
        Put<u16>(nodes, n * kNode + 0x12 + 2 * count, segment);
        nodes[n * kNode + 0x10] = (u8)(count + 1);
        return true;
    }
    void Replace(u16 n, u16 old, u16 now) {
        for (size_t k = 0; k < Degree(n); ++k)
            if (SegmentAt(n, k) == old) Put<u16>(nodes, n * kNode + 0x12 + 2 * k, now);
    }

    // ---- segments
    u16 A(u16 s) const { return Get<u16>(segments, s * kSegment); }
    u16 B(u16 s) const { return Get<u16>(segments, s * kSegment + 2); }
    i16 Road(u16 s) const { return Get<i16>(segments, s * kSegment + 6); }
    u16 LaneMap(u16 s) const { return Get<u16>(segments, s * kSegment + 0x0A); }
    u16 Flags(u16 s) const { return Get<u16>(segments, s * kSegment + 0x0C); }
    u16 Other(u16 s, u16 n) const { return A(s) == n ? B(s) : A(s); }
    void SetRoad(u16 s, i16 road) { Put<i16>(segments, s * kSegment + 6, road); }
    void SetFlags(u16 s, u16 flags) { Put<u16>(segments, s * kSegment + 0x0C, flags); }

    Bezier Curve(u16 s) const {
        const size_t at = s * kSegment;
        Bezier c;
        c.a = Position(A(s));
        c.b = Position(B(s));
        if (!(Flags(s) & 0x0100)) {           // straight: handles a third of the way (0x7E71C0)
            c.ca = c.a + (c.b - c.a) * (1.0f / 3.0f);
            c.cb = c.a + (c.b - c.a) * (2.0f / 3.0f);
            return c;
        }
        const float atB = Get<u16>(segments, at + 0x0E) / kHandleUnit / 127.0f;
        const float atA = Get<u16>(segments, at + 0x10) / kHandleUnit / 127.0f;
        const auto dir = [&](size_t o) { return Vec3{ (float)(i8)segments[at + o], (float)(i8)segments[at + o + 1], (float)(i8)segments[at + o + 2] }; };
        c.cb = c.b + dir(0x12) * atB;
        c.ca = c.a + dir(0x15) * atA;
        return c;
    }
    // Length, handles and directions of `s` from its curve; always written as a curved segment.
    void SetCurve(u16 s, const Bezier& c) {
        const size_t at = s * kSegment;
        Put<u16>(segments, at + 4, (u16)std::clamp(std::lround(ArcLength(c) * kLengthUnit), 1l, 65535l));
        const Vec3 chord = Normalize(c.b - c.a);
        const auto handle = [&](const Vec3& from, const Vec3& to, const Vec3& fallback, size_t lengthAt, size_t dirAt) {
            const float length = Length(to - from);
            const Vec3 d = length > 0.01f ? (to - from) * (1.0f / length) : fallback;
            Put<u16>(segments, at + lengthAt, (u16)std::clamp(std::lround(length * kHandleUnit), 0l, 65535l));
            segments[at + dirAt]     = (u8)(i8)std::lround(d.x * 126.0f);
            segments[at + dirAt + 1] = (u8)(i8)std::lround(d.y * 126.0f);
            segments[at + dirAt + 2] = (u8)(i8)std::lround(d.z * 126.0f);
        };
        handle(c.b, c.cb, chord * -1.0f, 0x0E, 0x12);
        handle(c.a, c.ca, chord, 0x10, 0x15);
        SetFlags(s, Flags(s) | 0x0100);
    }
    u16 AddSegment(u16 a, u16 b, const Bezier& c, i16 road, u16 laneMap, u16 flags, bool own) {
        const u16 index = (u16)Segments();
        segments.resize(segments.size() + kSegment, 0);
        const size_t at = index * kSegment;
        Put<u16>(segments, at, a);
        Put<u16>(segments, at + 2, b);
        Put<i16>(segments, at + 6, road);
        Put<u16>(segments, at + 8, index);
        Put<u16>(segments, at + 0x0A, laneMap);
        Put<u16>(segments, at + 0x0C, flags);
        SetCurve(index, c);
        ours.push_back(own);
        return index;
    }

    // ---- roads
    i16 AddRoad(const u8* like, int drivable) {
        const i16 index = (i16)Roads();
        roads.resize(roads.size() + kRoad, 0);
        const size_t at = (size_t)index * kRoad;
        if (like) {
            std::memcpy(roads.data() + at, like, kRoad);
        } else {
            Put<u16>(roads, at, 0x0100);       // cost factor 1.0 (0x6A9160)
            roads[at + 4] = 0xFF;              // run-time gate, set at load anyway
            // +05: its meaning was not read; the shipped roads' commonest value for as many driving lanes.
            static const u8 kByLanes[] = { 101, 101, 135, 169, 203, 237, 255 };
            roads[at + 5] = kByLanes[std::clamp(drivable, 0, 6)];
        }
        return index;
    }
    void MeasureRoad(i16 road) {
        unsigned long total = 0;
        for (size_t s = 0; s < Segments(); ++s)
            if (Road((u16)s) == road) total += Get<u16>(segments, s * kSegment + 4);
        Put<u16>(roads, (size_t)road * kRoad + 2, (u16)std::min(65535ul, (total + 2) / 4));
    }

    // ---- profiles and lane maps
    void Lanes(i16 profile, bool flipped, int& count, int& first) const {
        count = 2; first = 1;
        if (profile < 0 || (size_t)profile >= profiles.size() / kProfile) return;
        count = profiles[(size_t)profile * kProfile];
        first = profiles[(size_t)profile * kProfile + 1];
        if (flipped) first = count - first;
    }
    template <size_t N>
    static u16 FindOrAdd(std::vector<u8>& table, const u8 (&record)[N]) {
        for (size_t at = 0; at + N <= table.size(); at += N)
            if (!std::memcmp(table.data() + at, record, N)) return (u16)(at / N);
        table.insert(table.end(), record, record + N);
        return (u16)(table.size() / N - 1);
    }
    // The profile of a leg, lanes from left to right of its direction. The first `first` lanes are the ones
    // driven against it; their offsets are stored with the sign turned (0x899BB0). Laid out as the shipped
    // ones are: a shoulder (type 3) at each edge, driving lanes (1), a median (4) in the middle.
    u16 ProfileOf(const GraphLeg& leg) {
        struct Lane { int type; float width, offset; };
        std::vector<Lane> lanes;
        const float w = leg.laneWidth, shoulder = std::clamp(leg.shoulder, 1.0f, 4.0f);
        const int b = leg.backward, f = leg.forward;
        int first = b ? b + 1 : 0;
        if (!leg.offsets.empty()) {
            // Imported one-way leg: each lane where the source game puts it, as wide as the gap to its neighbours
            // (a lone lane: laneWidth), a shoulder outside each outer lane.
            const auto& o = leg.offsets;
            const size_t n = o.size();
            const auto width = [&](size_t k) {
                float gap = 1e9f;
                if (k > 0) gap = std::min(gap, o[k] - o[k - 1]);
                if (k + 1 < n) gap = std::min(gap, o[k + 1] - o[k]);
                return gap > 1e8f ? w : std::clamp(gap, 2.0f, 6.0f);
            };
            lanes.push_back({ 3, shoulder, o[0] - width(0) * 0.5f - shoulder * 0.5f });
            for (size_t k = 0; k < n; ++k) lanes.push_back({ 1, width(k), o[k] });
            lanes.push_back({ 3, shoulder, o[n - 1] + width(n - 1) * 0.5f + shoulder * 0.5f });
            first = 0;
        } else {
        // One way: the lanes sit about the line. Two ways: the line (or the median) parts them.
        const float left = b ? leg.median * 0.5f + b * w : f * w * 0.5f;
        const float start = b ? leg.median * 0.5f : -f * w * 0.5f;
        lanes.push_back({ 3, shoulder, -(left + shoulder * 0.5f) });
        for (int k = b - 1; k >= 0; --k) lanes.push_back({ 1, w, -(leg.median * 0.5f + (k + 0.5f) * w) });
        if (b && leg.median > 0.1f) lanes.push_back({ 4, leg.median, 0.0f });
        for (int k = 0; k < f; ++k) lanes.push_back({ 1, w, start + (k + 0.5f) * w });
        lanes.push_back({ 3, shoulder, start + f * w + shoulder * 0.5f });
        }
        if (lanes.size() > 15) lanes.resize(15);
        u8 record[kProfile];
        for (size_t at = 4; at < kProfile; at += 4) { const u32 fill = 0xFEBFFAFF; std::memcpy(record + at, &fill, 4); }
        record[0] = (u8)lanes.size();
        record[1] = (u8)first;
        record[2] = record[3] = 0xAA;
        for (size_t k = 0; k < lanes.size(); ++k) {
            const long width = std::clamp(std::lround(lanes[k].width * kLaneUnit), 1l, 0x3FFFl);
            const long offset = std::clamp(std::lround(((int)k < first ? -lanes[k].offset : lanes[k].offset) * kLaneUnit), -8191l, 8191l);
            const u32 word = (u32)lanes[k].type | (u32)width << 4 | ((u32)offset & 0x3FFF) << 18;
            std::memcpy(record + 4 + 4 * k, &word, 4);
        }
        return FindOrAdd(profiles, record);
    }
    // Which lane each lane goes on into across a segment (0x87D500), both ways. Lanes are counted from the
    // left of the segment's direction; `first` of them are driven against it. The lanes next to the middle
    // go on into each other, and a lane with none ahead joins the outermost of its side.
    u16 LaneMapOf(int countA, int firstA, int countB, int firstB) {
        const auto into = [](int i, int n1, int f1, int n2, int f2) {
            if (i < f1) return f2 > 0 ? std::clamp(f2 - 1 - (f1 - 1 - i), 0, f2 - 1) : 0;
            return n2 > f2 ? std::min(f2 + (i - f1), n2 - 1) : std::max(0, n2 - 1);
        };
        u8 record[kLaneMap] = {};
        record[0] = (u8)countA;
        for (int i = 0; i < countA && i < 15; ++i) record[1 + i] = (u8)into(i, countA, firstA, countB, firstB);
        record[0x10] = (u8)countB;
        for (int i = 0; i < countB && i < 15; ++i) record[0x11 + i] = (u8)into(i, countB, firstB, countA, firstA);
        return FindOrAdd(laneMaps, record);
    }
    // The same, but each half is shifted so that the lanes that drive nearest the middle meet: with a median, a
    // shoulder of a one-way road or a node passed head on, the halves' first lanes are not both driving lanes
    // and LaneMapOf pairs a lane with a verge (0x7EA080 then finds no lane pair and the direction dies).
    u16 LaneMapByType(i16 profileA, bool flipA, i16 profileB, bool flipB) {
        struct End { int count = 0, first = 0; int with = -1, against = -1; };   // nearest-middle driving lanes
        const auto end = [&](i16 p, bool flip) {
            End e;
            Lanes(p, flip, e.count, e.first);
            if (p < 0 || (size_t)p >= profiles.size() / kProfile) return e;
            const size_t at = (size_t)p * kProfile;
            const auto drives = [&](int i) { const int k = flip ? e.count - 1 - i : i;
                                             return k >= 0 && k < 15 && (Get<u32>(profiles, at + 4 + 4 * k) & 0xF) == 1; };
            for (int i = e.first; i < e.count && e.with < 0; ++i) if (drives(i)) e.with = i;
            for (int i = e.first - 1; i >= 0 && e.against < 0; --i) if (drives(i)) e.against = i;
            return e;
        };
        const End a = end(profileA, flipA), b = end(profileB, flipB);
        const auto into = [](int i, const End& e1, const End& e2) {
            if (i < e1.first) {
                const int shift = e1.against >= 0 && e2.against >= 0 ? e2.against - e1.against : e2.first - e1.first;
                return e2.first > 0 ? std::clamp(i + shift, 0, e2.first - 1) : 0;
            }
            const int shift = e1.with >= 0 && e2.with >= 0 ? e2.with - e1.with : e2.first - e1.first;
            return e2.count > e2.first ? std::clamp(i + shift, e2.first, e2.count - 1) : std::max(0, e2.count - 1);
        };
        u8 record[kLaneMap] = {};
        record[0] = (u8)a.count;
        for (int i = 0; i < a.count && i < 15; ++i) record[1 + i] = (u8)into(i, a, b);
        record[0x10] = (u8)b.count;
        for (int i = 0; i < b.count && i < 15; ++i) record[0x11 + i] = (u8)into(i, b, a);
        return FindOrAdd(laneMaps, record);
    }
    void SetLaneMap(u16 s, u16 laneMap) { Put<u16>(segments, s * kSegment + 0x0A, laneMap); }

    // Whether the profile of node `n` is reversed for a segment that passes it heading `travel` (from its node
    // A to its node B): two segments that run on through a node the same way carry the same bit there, two
    // that meet head on opposite ones (true of all 3211 shipped nodes with two segments). So the node's first
    // segment says which way its profile faces, and a segment heading against that is reversed.
    bool Flipped(u16 n, const Vec3& travel) const {
        if (!Degree(n)) return false;
        const u16 reference = SegmentAt(n, 0);
        const bool asA = A(reference) == n;
        const Bezier c = Curve(reference);
        const Vec3 heading = asA ? c.ca - c.a : c.b - c.cb;
        const bool bit = (Flags(reference) & (asA ? 0x0400 : 0x0200)) != 0;
        return bit != (Dot(heading, travel) < 0.0f);
    }

    // A node on segment `s` at `t`: the segment keeps its start and ends there, a new one goes on to its old end.
    u16 SplitSegment(u16 s, float t) {
        Bezier first, second;
        Split(Curve(s), t, first, second);
        const u16 a = A(s), b = B(s), flags = Flags(s), laneMap = LaneMap(s);
        const bool flipA = (flags & 0x0400) != 0;
        const u16 middle = AddNode(first.b, Profile(a));
        int count = 0, lanesFirst = 0;
        Lanes(Profile(a), flipA, count, lanesFirst);
        Put<u16>(segments, s * kSegment + 2, middle);
        Put<u16>(segments, s * kSegment + 0x0A, LaneMapOf(count, lanesFirst, count, lanesFirst));
        SetFlags(s, (u16)((flags & ~0x0200) | (flipA ? 0x0200 : 0)));
        SetCurve(s, first);
        const u16 rest = AddSegment(middle, b, second, Road(s), laneMap, flags, ours[s]);
        Replace(b, s, rest);
        Attach(middle, s);
        Attach(middle, rest);
        return middle;
    }

    // A road is one chain between nodes where roads meet (0x6DF2C0 walks it, the path search counts on it): a
    // node with two segments about to take a third ends its road there, and the far side becomes a road of its own.
    void SplitRoadAt(u16 n) {
        if (Degree(n) != 2) return;
        const u16 keep = SegmentAt(n, 0);
        u16 at = SegmentAt(n, 1);
        const i16 road = Road(keep);
        if (road < 0 || Road(at) != road) return;
        const i16 fresh = AddRoad(roads.data() + (size_t)road * kRoad, 0);
        u16 node = n;
        for (size_t guard = 0; guard < Segments(); ++guard) {
            SetRoad(at, fresh);
            node = Other(at, node);
            if (Degree(node) != 2) break;
            const u16 next = SegmentAt(node, 0) == at ? SegmentAt(node, 1) : SegmentAt(node, 0);
            if (Road(next) != road) break;
            at = next;
        }
        MeasureRoad(road);
        MeasureRoad(fresh);
    }
};

// One chunk row: {tag, kind | size << 8, count, offset from the row}.
struct Row { size_t at = 0, data = 0, size = 0; u32 count = 0; };

bool FindChunk(const std::vector<u8>& region, size_t& at, size_t& size) {
    for (size_t pos = 0; pos + 8 <= region.size();) {
        const size_t length = Get<u32>(region, pos + 4);
        if (pos + 8 + length > region.size()) return false;
        if (Get<u32>(region, pos) == 0x0003B800) { at = pos + 8; size = length; return true; }
        pos += 8 + length;
    }
    return false;
}

constexpr u32 kTags[6] = { 0x524E6864, 0x524E6C6D, 0x524E6E64, 0x524E7066, 0x524E7264, 0x524E7367 };   // RNhd lm nd pf rd sg

GridEntry CellsOf(u16 segment, const Bezier& c) {
    // More cells than the shipped lists name (they follow no box exactly): a segment listed once too often
    // is only looked at once too often.
    constexpr float kPad = 12.0f;
    GridEntry entry{ segment, 1e30f, -1e30f, 1e30f, -1e30f };
    for (int i = 0; i <= 8; ++i) {
        const Vec3 p = At(c, i / 8.0f);
        entry.x0 = std::min(entry.x0, p.x - kPad); entry.x1 = std::max(entry.x1, p.x + kPad);
        entry.z0 = std::min(entry.z0, p.z - kPad); entry.z1 = std::max(entry.z1, p.z + kPad);
    }
    return entry;
}

// ---- the game's load-time traffic pass (0x7EBB00) on a copy of the flags, and the loop 0x892570 never leaves.
// A segment-direction is s * 2 + d, d = the slot of the node it drives towards (1 = A to B).
struct TrafficPass {
    const Tables& t;
    std::vector<u16> flags;     // 0x2 / 0x8 as 0x7EBB00 leaves them
    std::vector<u8> noLane;     // by segment-direction: 0x7EA080 holds (no flag it reads changes in the pass)

    explicit TrafficPass(const Tables& tables) : t(tables) {}

    u16 Exit(u16 s, int d) const { return d ? t.B(s) : t.A(s); }
    // 0x7E58C0 / 0x7EBA50: A to B is dead on 0x2, B to A on 0x2 xor 0x8.
    bool Alive(u16 s, int d) const { const u16 f = flags[s]; return d ? !(f & 2) : ((f >> 1) & 1) == ((f >> 3) & 1); }

    // 0x7E58C0 / 0x87C970 / 0x88FD10: the live ways on at the exit node, not back along s, not connector to
    // connector. Returns their count; next = the last one.
    int Next(u16 s, int d, int& next) const {
        const u16 n = Exit(s, d);
        int count = 0;
        for (size_t k = 0; k < t.Degree(n); ++k) {
            const u16 c = t.SegmentAt(n, k);
            if (c == s || ((flags[s] & 1) && (flags[c] & 1))) continue;
            const int dc = t.A(c) == n ? 1 : 0;
            if (Alive(c, dc)) { ++count; next = c * 2 + dc; }
        }
        return count;
    }

    // 0x7E1E40 / 0x7E1ED0 / 0x7E1F20: the lane is in this direction's half of the node's profile and of type 1.
    bool LaneOk(u16 node, bool flip, int lane) const {
        const i16 p = t.Profile(node);
        if (p < 0 || (size_t)p >= t.profiles.size() / kProfile) return false;
        const size_t at = (size_t)p * kProfile;
        const int count = t.profiles[at], first = t.profiles[at + 1];
        const int index = flip ? count - lane - 1 : lane;
        if (lane < (flip ? count - first : first) || index < 0 || index >= 15) return false;
        return (Get<u32>(t.profiles, at + 4 + 4 * index) & 0xF) == 1;
    }

    // 0x7EA080: no lane pair of the lane-map walk (0x7E5A40, step 0x7E1F70, end 0x7E20D0) passes 0x7E2160.
    bool NoLane(u16 s, int d) const {
        const size_t at = (size_t)t.LaneMap(s) * kLaneMap;
        if (at + kLaneMap > t.laneMaps.size()) return true;
        bool bad = false;
        const auto Byte = [&](int i) -> int { if (i < 0 || i >= (int)kLaneMap) { bad = true; return 0; } return t.laneMaps[at + i]; };
        const u16 f = t.Flags(s);   // only 0x400 / 0x200, which the pass leaves alone: usable before Run
        const bool rev = d == 0;
        // Profiles at the entry (0x7DFC10) and exit (0x7DFC80) nodes, flipped by 0x400 at A / 0x200 at B.
        const u16 from = d ? t.A(s) : t.B(s), to = Exit(s, d);
        const bool flipEntry = rev != (d ? (f & 0x0400) != 0 : (f & 0x0200) != 0);
        const bool flipExit = rev != (d ? (f & 0x0200) != 0 : (f & 0x0400) != 0);
        const int endA = rev ? Byte(0x10) : Byte(0), endB = rev ? Byte(0) : Byte(0x10);
        const auto mapA = [&](int x) { return rev ? Byte(0) - Byte(0x10 + Byte(0x10) - x) - 1 : Byte(x + 1); };
        const auto mapB = [&](int y) { return rev ? Byte(0x10) - Byte(Byte(0) - y) - 1 : Byte(y + 0x11); };
        int a = 0, b = 0;
        for (int step = 0; step < 1000; ++step) {
            if (a == endA && b == endB) return true;
            if (LaneOk(from, flipEntry, a) && LaneOk(to, flipExit, b)) return false;
            const int a1 = a + 1, b1 = b + 1;
            int na = a, nb = b;
            if (!(b1 != endB && mapB(b1) == a) && mapA(a) != b1) na = a1;
            if (!(a1 != endA && mapA(a1) == b) && mapB(b) != a1) nb = b1;
            if (bad) return true;
            a = na; b = nb;
        }
        return true;
    }

    // 0x7EBB00: clear 0x8, then 0x7EBA50 on both directions of every segment until none changes. 0x7EBA50 kills a
    // live direction with no way on (0x7EA010) or no lane (0x7EA080): d 1 flips 0x2 and 0x8, d 0 flips 0x8.
    void Run() {
        const size_t n = t.Segments();
        flags.resize(n);
        noLane.resize(2 * n);
        for (size_t s = 0; s < n; ++s) {
            flags[s] = t.Flags((u16)s) & 0xFFF7;
            noLane[2 * s] = NoLane((u16)s, 0);
            noLane[2 * s + 1] = NoLane((u16)s, 1);
        }
        for (bool changed = true; changed;) {
            changed = false;
            for (size_t s = 0; s < n; ++s)
                for (int d = 0; d < 2; ++d) {
                    int next = 0;
                    if (!Alive((u16)s, d) || (Next((u16)s, d, next) && !noLane[2 * s + d])) continue;
                    if (d) flags[s] ^= 2;
                    flags[s] ^= 8;
                    changed = true;
                }
        }
    }

    // 0x892570 follows a lone way on without taking a path entry: a loop of lone ways spins it forever.
    // Returns a segment-direction on such a loop, or -1.
    int ForcedLoop() const {
        const size_t n = 2 * t.Segments();
        std::vector<int> next(n, -1), walk(n, 0);
        for (size_t x = 0; x < n; ++x) {
            int on = 0;
            if (Alive((u16)(x / 2), (int)(x % 2)) && Next((u16)(x / 2), (int)(x % 2), on) == 1) next[x] = on;
        }
        for (size_t start = 0; start < n; ++start) {
            int x = (int)start;
            while (x >= 0 && !walk[x]) { walk[x] = (int)start + 1; x = next[x]; }
            if (x >= 0 && walk[x] == (int)start + 1) return x;
        }
        return -1;
    }
};

} // namespace

bool ParseGraphLine(const char* line, unsigned& road, GraphLeg& leg) {
    int used = 0;
    if (std::sscanf(line, "G %u %d %d %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f%n", &road, &leg.forward, &leg.backward,
                    &leg.laneWidth, &leg.shoulder, &leg.median, &leg.p0.x, &leg.p0.y, &leg.p0.z, &leg.p1.x, &leg.p1.y,
                    &leg.p1.z, &leg.p2.x, &leg.p2.y, &leg.p2.z, &leg.p3.x, &leg.p3.y, &leg.p3.z, &used) != 18 || road > 100000)
        return false;
    // Imported roads: " O <offset per forward lane>" and " C" (connector).
    const char* p = line + used;
    while (*p == ' ') ++p;
    if (*p == 'O') {
        ++p;
        for (int k = 0; k < leg.forward && k < 15; ++k) {
            float v = 0.0f;
            int n = 0;
            if (std::sscanf(p, " %f%n", &v, &n) != 1) return false;
            leg.offsets.push_back(v);
            p += n;
        }
        if ((int)leg.offsets.size() != leg.forward || leg.backward != 0) return false;
        while (*p == ' ') ++p;
    }
    leg.connector = *p == 'C';
    return true;
}

std::vector<GraphRoad> ReadGraphRoads(const std::wstring& path) {
    std::vector<GraphRoad> roads;
    FILE* file = _wfopen(path.c_str(), L"rb");
    if (!file) return roads;
    char line[1024];
    while (std::fgets(line, sizeof(line), file)) {
        unsigned road = 0;
        GraphLeg leg;
        if (line[0] != 'G' || !ParseGraphLine(line, road, leg)) continue;
        if (roads.size() <= road) roads.resize(road + 1);
        roads[road].legs.push_back(leg);
    }
    std::fclose(file);
    return roads;
}

bool BuildRoadGraph(const std::vector<u8>& region, const std::vector<GraphRoad>& base, const std::vector<GraphRoad>& roads,
                    RoadGraph& out, std::wstring& error) {
    size_t chunkAt = 0, chunkSize = 0;
    if (!FindChunk(region, chunkAt, chunkSize)) { error = L"the region file has no road graph (chunk 0x3B800)"; return false; }
    const size_t start = (chunkAt + 15) & ~(size_t)15;
    const std::vector<u8> shipped(region.begin() + (std::ptrdiff_t)start, region.begin() + (std::ptrdiff_t)(chunkAt + chunkSize));
    Row rows[6];
    for (size_t at = 0; at + 16 <= shipped.size() && Get<u32>(shipped, at) != 0xAAAAAAAA; at += 16)
        for (int k = 0; k < 6; ++k)
            if (Get<u32>(shipped, at) == kTags[k] && (shipped[at + 4] & 0xFF) == 2)
                rows[k] = { at, at + Get<u32>(shipped, at + 12), Get<u32>(shipped, at + 4) >> 8, Get<u32>(shipped, at + 8) };
    const size_t strides[6] = { 14, kLaneMap, kNode, kProfile, kRoad, kSegment };
    for (int k = 0; k < 6; ++k) {
        // Laid out as shipped: the six tables one after the other, each 16-aligned, RNsg last.
        const bool ordered = k == 0 || rows[k].data == ((rows[k - 1].data + rows[k - 1].size + 15) & ~(size_t)15);
        if (!rows[k].at || rows[k].size != rows[k].count * strides[k] || rows[k].data + rows[k].size > shipped.size() || !ordered) {
            error = L"the road graph is laid out in a way the editor does not write";
            return false;
        }
    }
    const auto take = [&](int k) { return std::vector<u8>(shipped.begin() + (std::ptrdiff_t)rows[k].data, shipped.begin() + (std::ptrdiff_t)(rows[k].data + rows[k].size)); };
    Tables t;
    t.laneMaps = take(1); t.nodes = take(2); t.profiles = take(3); t.roads = take(4); t.segments = take(5);
    t.ours.assign(t.Segments(), false);
    const size_t shippedSegments = t.Segments(), shippedNodes = t.Nodes(), shippedRoads = t.Roads();

    // The imported roads first, then the editor's: their loose ends join the game's roads and the imported ones.
    size_t imported = 0, connectors = 0;
    const auto add = [&](const std::vector<GraphRoad>& list, size_t& count, bool junctions) -> bool {
    // ---- the roads as pieces no longer than a segment may be, in collision axes
    struct Piece { Bezier curve; GraphLeg leg; };
    std::vector<std::vector<Piece>> chains;
    for (const GraphRoad& road : list) {
        std::vector<GraphLeg> legs = road.legs;
        if (legs.empty()) continue;
        // Lanes against the line only: the same road drawn the other way.
        const bool against = std::all_of(legs.begin(), legs.end(), [](const GraphLeg& l) { return l.forward == 0; });
        if (against) {
            std::reverse(legs.begin(), legs.end());
            for (GraphLeg& l : legs) { std::swap(l.p0, l.p3); std::swap(l.p1, l.p2); std::swap(l.forward, l.backward); }
        }
        std::vector<Piece> chain;
        for (const GraphLeg& leg : legs) {
            if (leg.forward + leg.backward <= 0) continue;
            std::vector<Bezier> todo{ { ToCollision(leg.p0), ToCollision(leg.p1), ToCollision(leg.p2), ToCollision(leg.p3) } };
            while (!todo.empty()) {
                const Bezier c = todo.back();
                todo.pop_back();
                if (ArcLength(c) > kMaxLeg) {
                    Bezier first, second;
                    Split(c, 0.5f, first, second);
                    todo.push_back(second);     // the first half comes off the stack first
                    todo.push_back(first);
                } else if (ArcLength(c) > 0.5f) {
                    chain.push_back({ c, leg });
                }
            }
        }
        if (!chain.empty()) chains.push_back(std::move(chain));
    }

    // ---- where roads end: one node for all that end at the same place
    struct End { Vec3 position; int degree = 0; int node = -1; i16 extend = -1; };
    std::map<std::tuple<long, long, long>, End> ends;
    const auto endAt = [&](const Vec3& p) -> End& {
        End& e = ends[{ std::lround(p.x * 4.0f), std::lround(p.y * 4.0f), std::lround(p.z * 4.0f) }];
        e.position = p;
        return e;
    };
    for (const auto& chain : chains) { ++endAt(chain.front().curve.a).degree; ++endAt(chain.back().curve.b).degree; }

    // ---- imported roads meet as the shipped ones do: each road ends on a node of its own (its own lane profile,
    // facing its road), pulled back from the point where three or more meet, and connector segments (flag 0x0001,
    // road -1) join every pair of those nodes. One shared node would give every other road a foreign profile, and
    // the lanes jump sideways next to it.
    struct Member { size_t chain; bool head; Vec3 into; };
    std::map<std::tuple<long, long, long>, std::vector<Member>> junctionsAt;
    // A routes file that places every lane and names its connectors (the source game's own links) brings its
    // junctions with it: its roads meet only where it says, each node with the profile of the road leaving it.
    const bool explicitLinks = junctions && std::any_of(chains.begin(), chains.end(), [](const std::vector<Piece>& c) {
        return !c.front().leg.offsets.empty() || c.front().leg.connector; });
    if (junctions && !explicitLinks) {
        const auto keyOf = [](const Vec3& p) { return std::make_tuple(std::lround(p.x * 4.0f), std::lround(p.y * 4.0f), std::lround(p.z * 4.0f)); };
        const auto width = [](const GraphLeg& l) { return (l.forward + l.backward) * l.laneWidth + l.median + 2.0f * l.shoulder; };
        std::map<std::tuple<long, long, long>, float> radius;
        for (const auto& chain : chains)
            for (const Piece* p : { &chain.front(), &chain.back() }) {
                const Vec3 at = p == &chain.front() ? p->curve.a : p->curve.b;
                if (endAt(at).degree < 3) continue;
                float& r = radius[keyOf(at)];
                r = std::max(r, std::clamp(0.5f * width(p->leg) + 2.0f, 6.0f, 20.0f));
            }
        // The parameter on `c` at arc length `length` from its start.
        const auto tAt = [](const Bezier& c, float length) {
            float run = 0.0f;
            Vec3 previous = c.a;
            for (int i = 1; i <= 64; ++i) {
                const Vec3 p = At(c, i / 64.0f);
                run += Length(p - previous);
                previous = p;
                if (run >= length) return i / 64.0f;
            }
            return 1.0f;
        };
        for (size_t k = 0; k < chains.size(); ++k) {
            auto& chain = chains[k];
            const bool single = chain.size() == 1;
            const float whole = ArcLength(chain.front().curve);
            for (const bool head : { true, false }) {
                Piece& p = head ? chain.front() : chain.back();
                const Vec3 at = head ? p.curve.a : p.curve.b;
                const auto found = radius.find(keyOf(at));
                if (found == radius.end()) continue;
                const float pull = std::min(found->second, 0.4f * (single ? whole : ArcLength(p.curve)));
                Bezier first, second;
                if (head) {
                    Split(p.curve, tAt(p.curve, pull), first, second);
                    p.curve = second;
                } else {
                    const Bezier back{ p.curve.b, p.curve.cb, p.curve.ca, p.curve.a };
                    Split(back, tAt(back, pull), first, second);
                    p.curve = { second.b, second.cb, second.ca, second.a };
                }
                const Vec3 into = head ? p.curve.a - p.curve.ca : p.curve.b - p.curve.cb;
                junctionsAt[found->first].push_back({ k, head, Length(into) > 0.01f ? Normalize(into) : Vec3{} });
            }
        }
    }

    // ---- loose ends near one of the game's roads join it
    for (auto& [key, end] : ends) {
        if (end.degree != 1) continue;
        float best = kReach, bestT = 0.0f;
        int bestSegment = -1;
        for (size_t s = 0; s < t.Segments(); ++s) {
            if (t.Road((u16)s) < 0) continue;
            const Vec3 a = t.Position(t.A((u16)s)), b = t.Position(t.B((u16)s));
            const float reach = Length(b - a) + best;      // the curve stays within its chord's length of either end
            if (Length(end.position - a) > reach && Length(end.position - b) > reach) continue;
            const Bezier c = t.Curve((u16)s);
            for (int i = 0; i <= 32; ++i) {
                const float d = Length(At(c, i / 32.0f) - end.position);
                if (d < best) { best = d; bestT = i / 32.0f; bestSegment = (int)s; }
            }
        }
        if (bestSegment < 0) continue;
        const u16 s = (u16)bestSegment;
        const float length = ArcLength(t.Curve(s));
        u16 node = 0;
        if (bestT * length < kNodeSnap) node = t.A(s);
        else if ((1.0f - bestT) * length < kNodeSnap) node = t.B(s);
        else if (t.Nodes() < kMaxIndex && t.Segments() < kMaxIndex) node = t.SplitSegment(s, bestT);
        else continue;
        if (t.Degree(node) >= kMaxPerNode) {
            LOG_WARN("road graph: the game's node %u has no room for another road; an end 30 m from it stays loose", node);
            continue;
        }
        if (t.Degree(node) == 1 && t.Road(t.SegmentAt(node, 0)) >= 0) end.extend = t.Road(t.SegmentAt(node, 0));   // a dead end: its road goes on
        t.SplitRoadAt(node);
        end.node = node;
        ++out.joins;
        if (!out.wantLines) LOG_INFO("road graph: a road's end joins the game's node %u (segment %u), %.1f m away", node, s, best);
    }

    // ---- explicit links: a node where roads meet takes the profile of a road that leaves it (the source game
    // places a node's lanes on the stretch leaving it)
    const size_t ownNodes = t.Nodes();     // nodes from here on are the routes file's own
    if (explicitLinks)
        for (const auto& chain : chains) {
            End& head = endAt(chain.front().curve.a);
            if (head.node < 0) head.node = t.AddNode(head.position, (i16)t.ProfileOf(chain.front().leg));
        }

    // ---- the roads themselves
    std::vector<i16> measured;
    for (const auto& chain : chains) {
        End& head = endAt(chain.front().curve.a);
        End& tail = endAt(chain.back().curve.b);
        if (t.Nodes() + chain.size() + 1 > kMaxIndex || t.Segments() + chain.size() > kMaxIndex) {
            error = L"the road graph is full (32767 nodes or segments)";
            return false;
        }
        const auto drivable = [](const GraphLeg& l) { return l.forward + l.backward; };
        const bool connector = chain.front().leg.connector;   // a junction connector of the routes file: road -1
        i16 road = connector ? -1 : head.extend >= 0 ? head.extend : tail.extend;
        if (road < 0 && !connector) road = t.AddRoad(nullptr, drivable(chain.front().leg));
        else if (!connector && head.extend >= 0 && tail.extend >= 0 && tail.extend != head.extend)
            // It joins two dead ends: the three are one road now.
            for (size_t s = 0; s < t.Segments(); ++s)
                if (t.Road((u16)s) == tail.extend) t.SetRoad((u16)s, road);
        if (head.node < 0) head.node = t.AddNode(head.position, (i16)t.ProfileOf(chain.front().leg));
        u16 from = (u16)head.node;
        for (size_t i = 0; i < chain.size(); ++i) {
            const bool last = i + 1 == chain.size();
            if (last && tail.node < 0) tail.node = t.AddNode(tail.position, (i16)t.ProfileOf(chain[i].leg));
            const u16 to = last ? (u16)tail.node : t.AddNode(chain[i].curve.b, (i16)t.ProfileOf(chain[i + 1].leg));
            // An end moved onto the game's node takes its handle along.
            Bezier c = chain[i].curve;
            const Vec3 a = t.Position(from), b = t.Position(to);
            c.ca += a - c.a; c.a = a;
            c.cb += b - c.b; c.b = b;
            // Every leg of a routes file with explicit links is one-way and runs on through its nodes (in at B, out
            // at A), so at its own nodes all carry the same profile bit, whatever angle a connector turns: the
            // tangent test would reverse a connector that leaves a road at more than 90 degrees and kill its lanes.
            const auto flipAt = [&](u16 n, const Vec3& travel) {
                if (!explicitLinks || n < ownNodes || !t.Degree(n)) return t.Flipped(n, travel);
                const u16 ref = t.SegmentAt(n, 0);
                return (t.Flags(ref) & (t.A(ref) == n ? 0x0400 : 0x0200)) != 0;
            };
            const bool flipA = flipAt(from, c.ca - c.a), flipB = flipAt(to, c.b - c.cb);
            int countA, firstA, countB, firstB;
            t.Lanes(t.Profile(from), flipA, countA, firstA);
            t.Lanes(t.Profile(to), flipB, countB, firstB);
            const u16 flags = (u16)((connector ? 0x0101 : 0x0100) | (flipA ? 0x0400 : 0) | (flipB ? 0x0200 : 0) | (chain[i].leg.backward == 0 ? 0x0040 : 0));
            const u16 s = t.AddSegment(from, to, c, road, connector ? t.LaneMapByType(t.Profile(from), flipA, t.Profile(to), flipB)
                                                                    : t.LaneMapOf(countA, firstA, countB, firstB), flags, true);
            // A way the leg has lanes for but no lane pair across it (0x7EA080): the lane map by lane type.
            const TrafficPass probe(t);
            if (!connector && ((chain[i].leg.forward > 0 && probe.NoLane(s, 1)) || (chain[i].leg.backward > 0 && probe.NoLane(s, 0))))
                t.SetLaneMap(s, t.LaneMapByType(t.Profile(from), flipA, t.Profile(to), flipB));
            if (!t.Attach(from, s) || !t.Attach(to, s)) {
                error = L"more than seven roads meet at one node of the road graph";
                return false;
            }
            from = to;
        }
        if (connector) { ++connectors; continue; }
        measured.push_back(road);
        ++count;
    }
    for (const i16 road : measured) t.MeasureRoad(road);

    // ---- the connectors of each junction: one between every pair of its roads' end nodes, leaving one road and
    // entering the other along their directions, both ways, lane map by lane type
    for (const auto& [key, members] : junctionsAt)
        for (size_t i = 0; i < members.size(); ++i)
            for (size_t j = i + 1; j < members.size(); ++j) {
                const auto nodeOf = [&](const Member& m) {
                    return (u16)endAt(m.head ? chains[m.chain].front().curve.a : chains[m.chain].back().curve.b).node;
                };
                const u16 a = nodeOf(members[i]), b = nodeOf(members[j]);
                if (a == b || t.Segments() >= kMaxIndex) continue;
                const Vec3 pa = t.Position(a), pb = t.Position(b);
                const float third = Length(pb - pa) / 3.0f;
                // A handle keeps at least a quarter of its length along the chord (a U-turn's would point back out).
                const Vec3 u = Normalize(pb - pa);
                const auto along = [&](const Vec3& d) {
                    const float k = Dot(d, u);
                    if (k >= 0.25f) return d;
                    const Vec3 side = d - u * k;
                    return Length(side) > 0.01f ? Normalize(side) * 0.968f + u * 0.25f : u;
                };
                const Vec3 out = along(members[i].into), in = along(members[j].into * -1.0f);
                const Bezier c{ pa, pa + out * third, pb - in * third, pb };
                const bool flipA = t.Flipped(a, c.ca - c.a), flipB = t.Flipped(b, c.b - c.cb);
                const u16 flags = (u16)(0x0101 | (flipA ? 0x0400 : 0) | (flipB ? 0x0200 : 0));
                const u16 s = t.AddSegment(a, b, c, -1, t.LaneMapByType(t.Profile(a), flipA, t.Profile(b), flipB), flags, true);
                if (!t.Attach(a, s) || !t.Attach(b, s)) {
                    error = L"more than seven roads meet at one junction of the road graph";
                    return false;
                }
                ++connectors;
            }
    return true;
    };
    if (!add(base, imported, true) || !add(roads, out.roads, false)) return false;
    if (t.Roads() > kMaxIndex || t.profiles.size() / kProfile > kMaxIndex || t.laneMaps.size() / kLaneMap > 0xFFFF) {
        error = L"the road graph is full (roads, lane profiles or lane maps)";
        return false;
    }

    // ---- no loop traffic cannot leave without a second way on: the game's traffic freezes on it (0x892570)
    {
        TrafficPass pass(t);
        pass.Run();
        const int loop = pass.ForcedLoop();
        if (loop >= 0) {
            const Vec3 c = t.Position(t.A((u16)(loop / 2)));
            error = L"roads form a loop that traffic cannot leave and that has no junction with a second way on, "
                    L"and the game freezes on it. One point of the loop, in game axes: ("
                    + std::to_wstring(std::lround(c.z)) + L", " + std::to_wstring(std::lround(-c.x)) + L", "
                    + std::to_wstring(std::lround(c.y)) + L"). Add a road that branches off the loop and comes "
                    L"back to it, or set the loop's roads to \"Traffic: no\" and \"GPS: no\".";
            return false;
        }
    }

    // ---- list 3 of the collision grid: every new segment, and both halves of the game's that were split
    for (size_t s = 0; s < t.Segments(); ++s)
        if (s >= shippedSegments || std::memcmp(t.segments.data() + s * kSegment, shipped.data() + rows[5].data + s * kSegment, kSegment))
            out.cells.push_back(CellsOf((u16)s, t.Curve((u16)s)));

    if (out.wantLines)
        for (size_t s = 0; s < t.Segments(); ++s) {
            const bool changed = s >= shippedSegments ||
                                 std::memcmp(t.segments.data() + s * kSegment, shipped.data() + rows[5].data + s * kSegment, kSegment);
            const GraphLine::Kind kind = t.ours[s] ? GraphLine::kOurs : changed ? GraphLine::kSplit
                                       : (t.Flags((u16)s) & 1) ? GraphLine::kConnector : GraphLine::kGame;
            const Bezier c = t.Curve((u16)s);
            const auto game = [](const Vec3& p) { return Vec3{ p.z, -p.x, p.y }; };
            const int steps = (t.Flags((u16)s) & 0x0100) ? 6 : 1;
            for (int i = 0; i < steps; ++i)
                out.lines.push_back({ game(At(c, (float)i / steps)), game(At(c, (float)(i + 1) / steps)), kind });
        }

    // ---- the chunk again: what came before the tables, the tables, what followed them
    std::vector<u8> head(14);
    std::memcpy(head.data(), shipped.data() + rows[0].data, 14);
    Put<u16>(head, 0, (u16)(t.profiles.size() / kProfile));
    Put<u16>(head, 2, (u16)t.Nodes());
    Put<u16>(head, 4, (u16)t.Segments());
    Put<u16>(head, 8, (u16)t.Roads());
    Put<u16>(head, 12, (u16)(t.laneMaps.size() / kLaneMap));
    const std::vector<u8>* tables[6] = { &head, &t.laneMaps, &t.nodes, &t.profiles, &t.roads, &t.segments };
    out.payload.assign(shipped.begin(), shipped.begin() + (std::ptrdiff_t)rows[0].data);
    for (int k = 0; k < 6; ++k) {
        out.payload.resize((out.payload.size() + 15) & ~(size_t)15, 0xAA);
        const size_t data = out.payload.size();
        out.payload.insert(out.payload.end(), tables[k]->begin(), tables[k]->end());
        Put<u32>(out.payload, rows[k].at + 4, (u32)(tables[k]->size() << 8) | 2);
        Put<u32>(out.payload, rows[k].at + 8, (u32)(tables[k]->size() / strides[k]));
        Put<u32>(out.payload, rows[k].at + 12, (u32)(data - rows[k].at));
    }
    out.payload.insert(out.payload.end(), shipped.begin() + (std::ptrdiff_t)(rows[5].data + rows[5].size), shipped.end());
    out.payload.resize((out.payload.size() + 15) & ~(size_t)15, 0xAA);
    out.segments = t.Segments() - shippedSegments;
    out.nodes = t.Nodes() - shippedNodes;
    if (!out.wantLines)
    LOG_INFO("road graph: %zu imported roads (%zu junction connectors) and %zu roads of the editor's: %zu segments, %zu nodes and "
             "%zu roads added to the game's (%zu, %zu, %zu), %zu ends joined to its roads",
             imported, connectors, out.roads, out.segments, out.nodes, t.Roads() - shippedRoads, shippedSegments, shippedNodes, shippedRoads, out.joins);
    return true;
}

bool SpliceRoadGraph(std::vector<u8>& region, std::vector<u8>& hot, const std::vector<u8>& payload) {
    size_t at = 0, size = 0;
    if (!FindChunk(region, at, size)) return false;
    const size_t start = (at + 15) & ~(size_t)15;
    const long delta = (long)(start - at + payload.size()) - (long)size;
    if (delta % 16) return false;
    region.erase(region.begin() + (std::ptrdiff_t)start, region.begin() + (std::ptrdiff_t)(at + size));
    region.insert(region.begin() + (std::ptrdiff_t)start, payload.begin(), payload.end());
    const u32 grown = (u32)((long)size + delta);
    Put<u32>(region, at - 4, grown);
    if (delta && hot.size() >= 16 && hot.size() % 16 == 0) {
        for (size_t row = 16; row + 16 <= hot.size(); row += 16) {
            const u32 offset = Get<u32>(hot, row + 8);
            if (offset == at - 8) Put<u32>(hot, row + 4, grown);
            else if (offset > at - 8) Put<u32>(hot, row + 8, (u32)((long)offset + delta));
        }
    }
    return true;
}

} // namespace nfs
