#include "io/WorldObjectMotion.h"

#include "core/Log.h"
#include "nfs/ChunkReader.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace io {

namespace {

constexpr u32 kHeader = 0x37220, kFrames = 0x37240, kEntity = 0x37250, kTree = 0x37260, kTreeEnd = 0x37270;
constexpr size_t kEntitySize = 0x74;
constexpr size_t kMostFrames = 0xFFFF;   // @0x68 keeps the count in its low 16 bits

// ponytail: beside the texture motions' (io/WorldTexture.cpp GivenAnimations), kept for the next save.
std::vector<ObjectMotion>& Given() {
    static std::vector<ObjectMotion> motions;
    return motions;
}

template <typename T>
void Put(u8* at, T value) { std::memcpy(at, &value, sizeof(T)); }

// One chunk at the end of `out`, which starts at `fileOffset` of its file: the payload at (chunk + 0x17) & ~15
// as the game reads it, the gap filled with 0x11.
void Emit(std::vector<u8>& out, size_t fileOffset, u32 id, const void* data, size_t size) {
    const size_t header = out.size(), at = fileOffset + header;
    const size_t filler = ((at + 0x17) & ~(size_t)15) - (at + 8);
    out.resize(header + 8, 0);
    out.insert(out.end(), filler, (u8)0x11);
    const u8* bytes = static_cast<const u8*>(data);
    out.insert(out.end(), bytes, bytes + size);
    Put<u32>(out.data() + header, id);
    Put<u32>(out.data() + header + 4, (u32)(filler + size));
}

void WriteMatrix(u8* at, const Mat4& m) {
    for (int k = 0; k < 16; ++k) Put<float>(at + 4 * k, m.m[k / 4][k % 4]);
}

std::vector<u8> Chunks(u32 section, const std::vector<const ObjectMotion*>& motions, size_t fileOffset, bool header) {
    std::vector<u8> out;
    if (header) {
        // The shipped headers all start on 16 (110 of 110): a chunk of id 0 before them takes up the gap.
        const size_t gap = (16 - (fileOffset + 8) % 16) % 16;
        out.resize(8 + gap, 0);
        Put<u32>(out.data() + 4, (u32)gap);
        const u32 count = (u32)motions.size();
        const u32 fields[4] = { count, count, section, count };
        Emit(out, fileOffset, kHeader, fields, sizeof(fields));
    }
    for (const ObjectMotion* motion : motions) {
        const u32 one = 1;
        Emit(out, fileOffset, kTree, &one, 4);
        u8 entity[kEntitySize] = {};
        WriteMatrix(entity, motion->frames.front());
        Put<u32>(entity + 0x40, motion->hash);
        entity[0x44] = 0xFF;   // no parent
        entity[0x45] = motion->rate;
        Put<u32>(entity + 0x48, motion->model);
        Put<u32>(entity + 0x4C, motion->model);
        // @0x58: a hash of its own on every shipped entity (0x7503B0 hands it to the drawn instance, +0x98);
        // its meaning is not known, so ours is the entity's hash, its own too.
        Put<u32>(entity + 0x58, motion->hash);
        Put<u16>(entity + 0x62, (u16)section);
        const u32 frames = (u32)motion->frames.size();
        Put<u32>(entity + 0x64, frames);
        Put<u32>(entity + 0x68, 0x80000000u | frames);
        Emit(out, fileOffset, kEntity, entity, sizeof(entity));
        std::vector<u8> matrices(motion->frames.size() * 64);
        for (size_t f = 0; f < motion->frames.size(); ++f) WriteMatrix(matrices.data() + f * 64, motion->frames[f]);
        Emit(out, fileOffset, kFrames, matrices.data(), matrices.size());
        const u32 end = 0x69696969u;
        Emit(out, fileOffset, kTreeEnd, &end, 4);
    }
    return out;
}

std::vector<const ObjectMotion*> MotionsOf(u32 section) {
    std::vector<const ObjectMotion*> motions;
    for (const ObjectMotion& motion : Given())
        if (motion.section == section) motions.push_back(&motion);
    return motions;
}

} // namespace

std::vector<u8> ObjectMotionChunks(u32 section, const std::vector<const ObjectMotion*>& motions, size_t fileOffset) {
    return Chunks(section, motions, fileOffset, true);
}

bool ApplyObjectMotionLine(nfs::World& world, const char* line, const std::wstring& kept,
                           const std::unordered_map<u32, nfs::LoadedSection*>& bySection, std::wstring& why) {
    ObjectMotion motion;
    unsigned section = 0, hash = 0, model = 0, rate = 0;
    char file[260] = {};
    int consumed = 0;
    if (std::sscanf(line, "XO %u %x %x %x %259s%n", &section, &hash, &model, &rate, file, &consumed) != 5 || !rate ||
        rate > 0xFF) {
        why = L"the line cannot be read";
        return false;
    }
    float x = 0, y = 0, z = 0;
    const bool replaces = std::sscanf(line + consumed, " %f %f %f", &x, &y, &z) == 3;
    const auto found = bySection.find(section);
    if (found == bySection.end()) { why = L"no such section"; return false; }
    nfs::LoadedSection& loaded = *found->second;
    if (!world.FindModel(model)) { why = L"its model is not loaded"; return false; }

    const std::wstring path = kept + L"\\objects\\" + std::wstring(file, file + std::strlen(file));
    FILE* in = nullptr;
    if (::_wfopen_s(&in, path.c_str(), L"rb") != 0 || !in) { why = L"cannot open " + path; return false; }
    std::vector<u8> bytes;
    u8 block[1 << 16];
    for (size_t got; (got = std::fread(block, 1, sizeof(block), in)) > 0;) bytes.insert(bytes.end(), block, block + got);
    std::fclose(in);
    if (bytes.empty() || bytes.size() % 64 || bytes.size() / 64 > kMostFrames) {
        why = L"its frames file is not whole float4x4 frames: " + path;
        return false;
    }
    motion.frames.resize(bytes.size() / 64);
    for (size_t f = 0; f < motion.frames.size(); ++f)
        for (int k = 0; k < 16; ++k) std::memcpy(&motion.frames[f].m[k / 4][k % 4], bytes.data() + f * 64 + 4 * k, 4);
    motion.section = section;
    motion.hash = hash;
    motion.model = model;
    motion.rate = (u8)rate;
    motion.file = file;

    if (replaces) {
        // The still copy: the section's placement of the model standing there.
        auto& placements = loaded.placements;
        const auto still = std::find_if(placements.begin(), placements.end(), [&](const auto& p) {
            const Mat4& m = p.instance.transform;
            const float dx = m.m[3][0] - x, dy = m.m[3][1] - y, dz = m.m[3][2] - z;
            return p.instance.modelHash == model && dx * dx + dy * dy + dz * dz < 0.25f;
        });
        if (still != placements.end()) {
            placements.erase(still);
            loaded.placementsChanged = true;
        } else {
            LOG_WARN("moving model %08X: no still copy at (%.1f, %.1f, %.1f) in section %u to take out", model, x, y,
                     z, section);
        }
    }

    auto& given = Given();
    given.erase(std::remove_if(given.begin(), given.end(), [&](const ObjectMotion& m) { return m.hash == hash; }),
                given.end());
    given.push_back(std::move(motion));

    // Shown as the game will play it: the view reads the chunks the save writes.
    const std::vector<u8> chunks = ObjectMotionChunks(section, { &given.back() }, 0);
    nfs::ChunkReader reader(ByteSpan{ chunks.data(), chunks.size() }, 0);
    std::vector<nfs::Chunk> read;
    for (nfs::Chunk chunk; reader.Next(chunk);) read.push_back(chunk);
    world.AddObjectAnimationChunks(read, (int)section);
    return true;
}

std::string ObjectMotionLines() {
    std::string lines;
    for (const ObjectMotion& motion : Given()) {
        char line[400];
        std::snprintf(line, sizeof(line), "XO %u %08X %08X %X %s\n", motion.section, motion.hash, motion.model,
                      motion.rate, motion.file.c_str());
        lines += line;
    }
    return lines;
}

bool ObjectMotionDraws(u32 model) {
    return std::any_of(Given().begin(), Given().end(), [&](const ObjectMotion& m) { return m.model == model; });
}

bool HasObjectMotions(const nfs::LoadedSection& loaded) {
    return loaded.info && !MotionsOf(loaded.info->number).empty();
}

void AppendObjectMotions(const nfs::LoadedSection& loaded, std::vector<u8>& bytes) {
    if (!loaded.info) return;
    const std::vector<const ObjectMotion*> motions = MotionsOf(loaded.info->number);
    if (motions.empty()) return;
    // A file with trees of its own keeps its header, which counts ours too (fields 0, 1 and 3).
    size_t header = SIZE_MAX;
    nfs::ChunkReader reader(ByteSpan{ bytes.data(), bytes.size() }, 0);
    for (nfs::Chunk chunk; reader.Next(chunk);)
        if (chunk.id == kHeader) header = (size_t)((chunk.headerOffset + 0x17) & ~(u64)15);
    if (header != SIZE_MAX && header + 16 <= bytes.size())
        for (size_t field : { 0, 4, 12 }) {
            u32 count = 0;
            std::memcpy(&count, bytes.data() + header + field, 4);
            Put<u32>(bytes.data() + header + field, count + (u32)motions.size());
        }
    const std::vector<u8> chunks = Chunks(loaded.info->number, motions, bytes.size(), header == SIZE_MAX);
    bytes.insert(bytes.end(), chunks.begin(), chunks.end());
    LOG_INFO("section %s: %zu moving models written", loaded.info->name.c_str(), motions.size());
}

} // namespace io
