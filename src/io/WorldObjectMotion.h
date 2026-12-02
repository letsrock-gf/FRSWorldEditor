#pragma once

#include "core/Math.h"
#include "nfs/World.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace io {

// --- Moving scenery the editor adds to NFS World (edit list XO line) ---------
//
// NFS World keeps its moving scenery in the map's section files, after the
// rest (nfs/WorldAnimation.cpp has the layout, read from nfsw.exe 0x750B80):
//   0x37220  u32 trees, u32 trees, u32 section number, u32 trees
//   0x37260  u32 entities (1), then the entity's 0x37250 and its 0x37240
//   0x37250  0x74 bytes: matrix at rest, hash @0x40, parent 0xFF @0x44, rate
//            @0x45, model @0x48 and @0x4C, section number (u16) @0x62, frames
//            @0x64, @0x68 = 0x80000000 | frames (bit 30 clear: it loops)
//   0x37240  the frames, float4x4 each, absolute (row vectors)
//   0x37270  4 bytes 0x69, the tree's end
// Each payload starts at (chunk + 0x17) & ~15, the gap filled with 0x11.
// Every one of the 53 shipped entities with frames has one model, no parent,
// flags 0, @0x50 and @0x54 0 or a model hash, @0x68 bit 31 set; 109 of the 110
// files with trees have them at the end. The game plays them on its own, from
// when the section loads, looping (0x7503B0 / 0x74FCE0).
//
// An XO line is one such tree of one entity:
//   XO <section> <hash> <model> <rate> <frames file> [<x> <y> <z>]
// the frames file kept in frs-original\objects; x y z: where the still copy it
// replaces stands -- the section's placement of `model` there is taken out, so
// the model is not drawn twice.
struct ObjectMotion {
    u32 section = 0;    // whose file takes it; `model` must be one of its models
    u32 hash = 0;       // the entity's own (+0x40)
    u32 model = 0;      // the solid it draws (+0x48 and +0x4C)
    u8  rate = 0x20;    // +0x45: fps = 15 * ((b & 15) / 15 + max(b >> 4, 1)), 0x20 = 30
    std::string file;   // the frames' file name
    std::vector<Mat4> frames;
};

// Reads an XO line (`line` as read, `kept` = the frs-original folder): loads its frames, keeps it for the
// next save, takes out the still copy it replaces and shows it in the view. False when it cannot be applied.
bool ApplyObjectMotionLine(nfs::World& world, const char* line, const std::wstring& kept,
                           const std::unordered_map<u32, nfs::LoadedSection*>& bySection, std::wstring& why);

// The XO lines for the next save.
std::string ObjectMotionLines();

// Whether some moving scenery draws `model` (a new model with no still placement left is still written).
bool ObjectMotionDraws(u32 model);

// Whether a save has to build this section's file for its moving scenery.
bool HasObjectMotions(const nfs::LoadedSection& loaded);

// Writes this section's moving scenery at the end of `bytes` (its file): a header of its own, or more trees
// counted in the one the file has. Last of all, as it changes the size.
void AppendObjectMotions(const nfs::LoadedSection& loaded, std::vector<u8>& bytes);

// The chunks of `motions` as written at `fileOffset` of a file that has none yet (also what the view reads).
std::vector<u8> ObjectMotionChunks(u32 section, const std::vector<const ObjectMotion*>& motions, size_t fileOffset);

} // namespace io
