#pragma once

#include "core/Math.h"
#include "core/Types.h"
#include "nfs/ChunkReader.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace nfs {

// The world's moving scenery: garage doors, the planes over the airport, tower
// cranes, searchlights, the trams. The layout file (L4Rx.BUN) holds
//   0x00037080  entities: one part of an animated tree each -- its model, its
//               parent, its matrix at rest and the animation that moves it;
//   0x00037090  instances: one placement of a tree in the world, with speed
//               and delays (one door tree is placed at several garages);
//   0x00E34010  EAGL animation banks: little ELF objects with the tracks
//               "<animation>_t", "_q" and "_s" (translation, rotation, scale).
// Each part's matrix is its pose relative to its parent, and the tree's root
// takes the instance's matrix (row vectors, as everywhere in the game).
struct WorldAnimationPart {
    u32  name = 0;           // hash of the part
    u32  model = 0;          // solid hash, 0 for the tree's root
    int  parent = -1;        // index in the tree's parts
    Mat4 rest;               // relative to the parent
    std::string animation;   // empty when it does not move

    // Decoded tracks, one value per frame; empty when the track is absent.
    std::vector<Vec3> translation;
    std::vector<Vec4> rotation;   // x, y, z, w
    std::vector<Vec3> scale;
    int   frames = 0;
    float fps = 30.0f;

    // NFS World: one absolute matrix per frame (chunk 0x37240), shown as is
    // at round(seconds * fps) -- no blending, no parent product -- going
    // forward and wrapping, or back and forth when pingPong (nfsw.exe
    // 0x74FCE0 / 0x74F520).
    std::vector<Mat4> baked;
    bool pingPong = false;

    // NFS World spins (entity +0x5C/+0x5E/+0x60 rate per axis, +0x6C swing in
    // degrees): a part with frames or without turns about its own x, y and z
    // on top of its pose. Flag 2 (+0x46) takes them from the library tree
    // (section 25002) whose root hash is one of `libraryKeys` (+0x48, +0x4C).
    i16  spin[3] = { 0, 0, 0 };
    i16  swing = 0;
    u8   flags = 0;
    u32  libraryKeys[2] = { 0, 0 };
};

// The spin of one NFS World part, as nfsw.exe sets it up (0x7503B0, 0x74F090)
// and steps it (0x74FCE0 -> 0x74EF90, 0x74F160): the rotation that goes in
// front of the part's pose at `seconds`, or false when the part keeps still.
bool WorldSpin(const i16 spin[3], i16 swing, double seconds, Mat4& rotation);

struct WorldAnimationTree {
    u32 hash = 0;
    std::vector<WorldAnimationPart> parts;   // parents before children
};

struct WorldAnimationPlacement {
    size_t tree = 0;
    int    section = -1;
    Mat4   matrix;
    float  speed = 1.0f;
    float  loopDelay = 0.0f;   // seconds held at the end before it starts again
    u32    key = 0;            // +0x20: what it answers to -- a garage door, its shop's zone hash
};

class WorldAnimations {
public:
    // Reads every animated tree of a region's layout file.
    void Parse(ByteSpan layout);
    void Clear() { trees_.clear(); placements_.clear(); shipped_ = 0; library_.clear(); }

    // NFS World keeps its moving scenery in the section files instead: the
    // section's top-level chunks, in file order. Adds its trees and one
    // placement each, before any extra placements. `section` = its number.
    void AddWorldSection(const std::vector<Chunk>& chunks, int section);

    // Placements of the editor's own after the region's -- shown, never
    // written: a preview of what an extension is about to put in the game.
    // Each call replaces the last set.
    void SetExtraPlacements(std::vector<WorldAnimationPlacement> extra);

    const std::vector<WorldAnimationTree>& Trees() const { return trees_; }
    const std::vector<WorldAnimationPlacement>& Placements() const { return placements_; }

    // World matrices of a placement's parts at `seconds` (looping).
    void Pose(const WorldAnimationPlacement& placement, double seconds, std::vector<Mat4>& out) const;

    // Parts that move at all: frames, or a spin (their library's, for flag 2).
    size_t MovingParts() const;

private:
    bool PartSpin(const WorldAnimationPart& part, double seconds, Mat4& rotation) const;
    std::vector<WorldAnimationTree>      trees_;
    std::vector<WorldAnimationPlacement> placements_;
    size_t shipped_ = 0;   // the region's own, before any extra ones

    // NFS World's library (section 25002): the spin of each tree's first
    // entity, by its hash (+0x40). Sections may load before the library, so
    // parts look theirs up when posed.
    struct LibrarySpin { i16 spin[3] = { 0, 0, 0 }; i16 swing = 0; };
    std::unordered_map<u32, LibrarySpin> library_;
};

} // namespace nfs
