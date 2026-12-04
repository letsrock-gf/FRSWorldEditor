#pragma once

#include "core/Math.h"
#include "core/Types.h"
#include "nfs/Collision.h"

#include <string>
#include <vector>

// NFS World's road graph, which its traffic drives and its GPS routes over:
// L5RA.BUN chunk 0x3B800, a 'CARP' row table with the tables RNhd, RNlm, RNnd,
// RNpf, RNrd and RNsg (nfsw.exe 0x6F1790 binds them). Fields, limits and the
// evidence for each: docs/research/nfsw-road-network-fields.md. The editor
// only appends -- every shipped index stays what it was -- and joins the new
// roads to the game's where their loose ends come near one.
namespace nfs {

// One cubic Bezier of a road's centre line, in game axes, with the lanes it
// carries: `forward` run from p0 to p3 on the right, `backward` against it.
struct GraphLeg {
    Vec3  p0, p1, p2, p3;
    int   forward = 1, backward = 1;
    float laneWidth = 4.0f, shoulder = 2.0f, median = 0.0f;   // metres
    // Imported roads only (routes file): each forward lane's offset from the line, left to right, positive = right
    // of travel (one-way legs; empty = lanes laid out by laneWidth and median), and a leg that is a junction
    // connector (a branch link of the source game) rather than a road.
    std::vector<float> offsets;
    bool connector = false;
};

// Legs head to tail between two nodes where roads meet or end.
struct GraphRoad {
    std::vector<GraphLeg> legs;
};

// A piece of a segment's curve, in game axes, for the editor's view of the graph.
struct GraphLine {
    enum Kind : u8 { kGame, kConnector, kOurs, kSplit };   // kSplit: a road of the game's cut where one of ours joins it
    Vec3 a, b;
    Kind kind = kGame;
};

struct RoadGraph {
    std::vector<u8>        payload;   // the chunk's new payload, from its first row
    std::vector<GridEntry> cells;     // key = segment index, for list 3 of the collision grid
    size_t roads = 0, segments = 0, nodes = 0, joins = 0;
    bool wantLines = false;
    std::vector<GraphLine> lines;     // every segment, when asked for
};

// The roads of the open region that go into its graph at every save (the edit
// list keeps them as G lines). ponytail: one region open at a time, so one list.
std::vector<GraphRoad>& WorldGraphRoads();

// One G line of a road list: "G <road> <forward> <backward> <laneWidth> <shoulder> <median>" and the curve's four
// points. False when the line is not one.
bool ParseGraphLine(const char* line, unsigned& road, GraphLeg& leg);

// The roads of a file of G lines (routes-<region>.txt: roads imported from another game's routes); empty when the
// file is missing.
std::vector<GraphRoad> ReadGraphRoads(const std::wstring& path);

// The shipped graph of `region` (L5RA.BUN as shipped) with `base` (imported roads) added first, then `roads` (the
// editor's), whose loose ends may join the game's roads and the imported ones.
bool BuildRoadGraph(const std::vector<u8>& region, const std::vector<GraphRoad>& base, const std::vector<GraphRoad>& roads,
                    RoadGraph& out, std::wstring& error);

// Puts `payload` in place of chunk 0x3B800's. What follows moves by a multiple
// of 16 and L5RA.HOT's rows follow, as with the file's other grown chunks.
bool SpliceRoadGraph(std::vector<u8>& region, std::vector<u8>& hot, const std::vector<u8>& payload);

} // namespace nfs
