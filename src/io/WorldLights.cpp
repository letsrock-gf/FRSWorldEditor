#include "io/WorldLights.h"

#include "core/Log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace io {

namespace {

constexpr u32 kLightPack = 0x80135000, kLightHeader = 0x00135001, kLightTree = 0x00135002, kLights = 0x00135003;
constexpr size_t kLightBytes = 0x60, kNodeBytes = 0x30, kNodeSlots = 10;
// A light belongs to a lamp when it stands within this of where the lamp's model has it.
constexpr float kSameLight = 0.5f;
// How far outside its model's box a model's light may stand.
constexpr float kReach = 3.0f;

using Record = std::array<u8, kLightBytes>;

float GetF(const u8* p) { float v; std::memcpy(&v, p, 4); return v; }
void SetF(u8* p, float v) { std::memcpy(p, &v, 4); }
u32 Get32(const u8* p) { u32 v; std::memcpy(&v, p, 4); return v; }
void Set32(u8* p, u32 v) { std::memcpy(p, &v, 4); }
void Set16(u8* p, u16 v) { std::memcpy(p, &v, 2); }
Vec3 GetV(const u8* p) { return { GetF(p), GetF(p + 4), GetF(p + 8) }; }
void SetV(u8* p, const Vec3& v) { SetF(p, v.x); SetF(p + 4, v.y); SetF(p + 8, v.z); }

// The lights of a light pack's payload (its children), filler left out.
std::vector<Record> PackLights(const std::vector<u8>& payload) {
    std::vector<Record> out;
    size_t at = 0;
    while (at + 8 <= payload.size()) {
        const u32 id = Get32(payload.data() + at), size = Get32(payload.data() + at + 4);
        if (at + 8 + size > payload.size()) break;
        size_t from = at + 8;
        const size_t end = at + 8 + size;
        while (from < end && payload[from] == 0x11) ++from;
        if (id == kLights)
            for (size_t r = from; r + kLightBytes <= end; r += kLightBytes) {
                Record rec;
                std::memcpy(rec.data(), payload.data() + r, kLightBytes);
                out.push_back(rec);
            }
        at = end;
    }
    return out;
}

// The section's light pack as shipped (World::SectionBytes: the kept copy of the shipped file).
std::vector<Record> ShippedLights(const nfs::World& world, const nfs::Section& section) {
    const ByteSpan s = world.SectionBytes(section);
    size_t at = 0;
    while (at + 8 <= s.size) {
        const u32 id = Get32(s.data + at), size = Get32(s.data + at + 4);
        if (at + 8 + size > s.size) break;
        if (id == kLightPack) return PackLights(std::vector<u8>(s.data + at + 8, s.data + at + 8 + size));
        at += 8 + size;
    }
    return {};
}

bool Moved(const nfs::LoadedSection& loaded, const nfs::SceneryInstance& instance) {
    for (const auto& m : loaded.movedNatives)
        if (m.sceneryNumber == instance.sceneryNumber && m.record == instance.record) return true;
    return std::find(loaded.removedNatives.begin(), loaded.removedNatives.end(),
                     std::make_pair(instance.sceneryNumber, instance.record)) != loaded.removedNatives.end();
}

// The models an info places at its detail levels (the 72-byte entry: four hashes from +0x18).
std::vector<u32> Levels(const nfs::SceneryInfo& info) {
    std::vector<u32> out;
    for (size_t k = 0; k < 4 && 0x18 + 4 * (k + 1) <= info.raw.size(); ++k)
        if (const u32 h = Get32(info.raw.data() + 0x18 + 4 * k)) out.push_back(h);
    return out;
}

struct LampLight {
    Vec3 local, dir;     // model space
    Record record;
    size_t hits = 0;
};

struct Learned {
    const nfs::World* world = nullptr;
    size_t sections = 0;
    std::map<u32, std::vector<LampLight>> lamps;   // model hash -> its lights
};

// Where the game's models have their lights: for every model, the shipped lights inside its box (a little grown)
// in its own space, over all its shipped copies in sections that have lights; a place counts when at least half
// of those copies (and two, or the one copy of a model named a light) have a light there.
const Learned& Learn(const nfs::World& world) {
    static Learned learned;
    if (learned.world == &world && learned.sections == world.Loaded().size()) return learned;
    learned = Learned{};
    learned.world = &world;
    learned.sections = world.Loaded().size();
    std::map<u32, size_t> copies;
    std::map<u32, std::vector<LampLight>> found;
    for (const auto& loaded : world.Loaded()) {
        if (!loaded || !loaded->info) continue;
        const std::vector<Record> lights = ShippedLights(world, *loaded->info);
        if (lights.empty()) continue;
        const nfs::Scenery& scenery = loaded->scenery;
        for (const nfs::SceneryInstance& instance : scenery.instances) {
            if (Moved(*loaded, instance)) continue;
            const u32 hash = scenery.ModelHash(instance);
            const nfs::SolidObject* model = world.FindModel(hash);
            if (!model || !model->bounds.Valid()) continue;
            ++copies[hash];
            const Mat4 toLocal = InverseAffine(instance.transform);
            const Aabb& b = model->bounds;
            for (const Record& r : lights) {
                const Vec3 local = toLocal.TransformPoint(GetV(r.data() + 0x10));
                // A lamp's light hangs a little under or beyond its model (the Getty lamp's: 15 m up, 8 m out).
                if (local.x < b.min.x - kReach || local.x > b.max.x + kReach || local.y < b.min.y - kReach ||
                    local.y > b.max.y + kReach || local.z < b.min.z - kReach || local.z > b.max.z + kReach)
                    continue;
                std::vector<LampLight>& list = found[hash];
                auto same = std::find_if(list.begin(), list.end(),
                                         [&](const LampLight& l) { return Length(l.local - local) < kSameLight; });
                if (same != list.end()) { ++same->hits; continue; }
                LampLight l;
                l.local = local;
                l.dir = Normalize(toLocal.TransformDirection(GetV(r.data() + 0x20)));
                l.record = r;
                l.hits = 1;
                list.push_back(l);
            }
        }
    }
    size_t lit = 0;
    std::map<u32, u32> lodOf;   // another detail level's model -> the one the copies were counted under
    for (const auto& loaded : world.Loaded()) {
        if (!loaded) continue;
        for (const nfs::SceneryInfo& info : loaded->scenery.infos)
            for (const u32 level : Levels(info))
                if (level != info.solidHash && !found.count(level)) lodOf.emplace(level, info.solidHash);
    }
    for (auto& [hash, list] : found) {
        const size_t n = copies[hash];
        const nfs::SolidObject* model = world.FindModel(hash);
        const bool named = model && (model->name.find("LIGHT") != std::string::npos ||
                                     model->name.find("LAMP") != std::string::npos);
        std::vector<LampLight> kept;
        for (const LampLight& l : list)
            if ((l.hits >= 2 && l.hits * 2 >= n) || (n == 1 && named)) kept.push_back(l);
        if (kept.empty()) continue;
        lit += kept.size();
        learned.lamps[hash] = std::move(kept);
    }
    // The Library places any detail level of a model (XOU_STREETLAMPGETTY01_1B_00 where the scenery names _1A_00):
    // each takes the lights of the level its info places.
    for (const auto& [level, placed] : lodOf)
        if (const auto lamp = learned.lamps.find(placed); lamp != learned.lamps.end())
            learned.lamps.emplace(level, lamp->second);
    LOG_INFO("lights: %zu models carry %zu lights in the shipped sections", learned.lamps.size(), lit);
    return learned;
}

Record Placed(const Record& from, const Vec3& at, const Vec3& dir, u32 section) {
    Record r = from;
    SetV(r.data() + 0x10, at);
    SetV(r.data() + 0x20, dir);
    Set16(r.data() + 0x3C, (u16)section);   // the section's number, in every shipped light
    return r;
}

// A child chunk whose payload starts on a 16-byte boundary of the file, `at` being where it starts.
void Child(std::vector<u8>& out, u32 id, const std::vector<u8>& data, size_t at) {
    const size_t filler = (16 - (at + 8) % 16) % 16;
    const size_t start = out.size();
    out.resize(start + 8 + filler, 0x11);
    Set32(out.data() + start, id);
    Set32(out.data() + start + 4, (u32)(filler + data.size()));
    out.insert(out.end(), data.begin(), data.end());
}

// The lookup tree (0x135002) as the shipped packs have it: 16 bytes (u32 0, u16 lights, u16 inner nodes, u16 nodes,
// u16 levels, u32 0), then 0x30-byte nodes, the root first: centre, s16 parent (-1 the root), s16 count (children
// > 0, or -lights in a leaf), half size, ten s16 slots. A leaf a light: centred on it, half size twice its reach.
std::vector<u8> Tree(const std::vector<Record>& lights) {
    struct Node { Vec3 lo, hi; std::vector<int> children; int light = -1; };
    std::vector<Node> nodes;
    std::vector<int> level;
    for (size_t i = 0; i < lights.size(); ++i) {
        const Vec3 c = GetV(lights[i].data() + 0x10);
        const float r = 2.0f * GetF(lights[i].data() + 0x1C);
        nodes.push_back({ c - Vec3{ r, r, r }, c + Vec3{ r, r, r }, {}, (int)i });
        level.push_back((int)nodes.size() - 1);
    }
    u16 levels = 1;
    do {   // the root is always an inner node (0x616910 reads its count as children)
        std::vector<int> up;
        for (size_t at = 0; at < level.size(); at += kNodeSlots) {
            Node parent{ nodes[level[at]].lo, nodes[level[at]].hi, {}, -1 };
            for (size_t k = at; k < std::min(level.size(), at + kNodeSlots); ++k) {
                const Node& n = nodes[level[k]];
                parent.lo = { std::min(parent.lo.x, n.lo.x), std::min(parent.lo.y, n.lo.y), std::min(parent.lo.z, n.lo.z) };
                parent.hi = { std::max(parent.hi.x, n.hi.x), std::max(parent.hi.y, n.hi.y), std::max(parent.hi.z, n.hi.z) };
                parent.children.push_back(level[k]);
            }
            nodes.push_back(parent);
            up.push_back((int)nodes.size() - 1);
        }
        level = std::move(up);
        ++levels;
    } while (level.size() > 1);

    // Breadth first from the root.
    std::vector<int> order{ level[0] }, parentOf{ -1 }, indexOf(nodes.size(), -1);
    indexOf[level[0]] = 0;
    for (size_t k = 0; k < order.size(); ++k)
        for (int c : nodes[order[k]].children) {
            indexOf[c] = (int)order.size();
            order.push_back(c);
            parentOf.push_back((int)k);
        }
    std::vector<u8> out(16 + order.size() * kNodeBytes, 0);
    size_t inner = 0;
    for (size_t k = 0; k < order.size(); ++k) {
        const Node& n = nodes[order[k]];
        u8* p = out.data() + 16 + k * kNodeBytes;
        SetV(p, (n.lo + n.hi) * 0.5f);
        Set16(p + 0x0C, (u16)(i16)parentOf[k]);
        SetV(p + 0x10, (n.hi - n.lo) * 0.5f);
        if (n.light >= 0) {
            Set16(p + 0x0E, (u16)(i16)-1);
            Set16(p + 0x1C, (u16)n.light);
        } else {
            ++inner;
            Set16(p + 0x0E, (u16)n.children.size());
            for (size_t s = 0; s < n.children.size(); ++s) Set16(p + 0x1C + 2 * s, (u16)indexOf[n.children[s]]);
        }
    }
    Set16(out.data() + 4, (u16)lights.size());
    Set16(out.data() + 6, (u16)inner);
    Set16(out.data() + 8, (u16)order.size());
    Set16(out.data() + 10, levels);
    return out;
}

std::vector<u8> LightPack(const std::vector<Record>& lights, u32 section, size_t at) {
    std::vector<u8> header(0x20, 0);
    Set16(header.data() + 0x08, 4);            // 0x7AA100 links version 4 only
    Set32(header.data() + 0x0C, section);
    Set32(header.data() + 0x1C, (u32)lights.size());
    std::vector<u8> records;
    for (const Record& r : lights) records.insert(records.end(), r.begin(), r.end());
    std::vector<u8> body;
    Child(body, kLightHeader, header, at + 8);  // first: the unloader 0x7AA230 looks for it there
    Child(body, kLightTree, Tree(lights), at + 8 + body.size());
    Child(body, kLights, records, at + 8 + body.size());
    std::vector<u8> out(8);
    Set32(out.data(), kLightPack);
    Set32(out.data() + 4, (u32)body.size());
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

// Turns every top-level chunk `id` of `bytes` into padding (id 0): its size stays, so nothing after it moves.
void Pad(std::vector<u8>& bytes, u32 id) {
    size_t at = 0;
    while (at + 8 <= bytes.size()) {
        const u32 size = Get32(bytes.data() + at + 4);
        if (at + 8 + size > bytes.size()) break;
        if (Get32(bytes.data() + at) == id) Set32(bytes.data() + at, 0);
        at += 8 + size;
    }
}

} // namespace

bool WriteSectionLights(const nfs::World& world, const nfs::LoadedSection& loaded, std::vector<u8>& bytes,
                        WorldLightsCount& count, std::wstring& error) {
    if (!loaded.info || world.EmptyCity()) return true;
    if (loaded.movedNatives.empty() && loaded.removedNatives.empty() && loaded.placements.empty()) return true;
    const Learned& learned = Learn(world);
    const u32 number = loaded.info->number;

    std::vector<Record> lights = ShippedLights(world, *loaded.info);
    std::vector<bool> gone(lights.size(), false);
    std::vector<Record> added;
    size_t removed = 0;

    // The shipped lamps moved or removed: their lights leave; a moved one takes them along.
    for (const nfs::SceneryInstance& instance : loaded.scenery.instances) {
        const nfs::LoadedSection::MovedNative* moved = nullptr;
        for (const auto& m : loaded.movedNatives)
            if (m.sceneryNumber == instance.sceneryNumber && m.record == instance.record) moved = &m;
        const bool deleted = std::find(loaded.removedNatives.begin(), loaded.removedNatives.end(),
                                       std::make_pair(instance.sceneryNumber, instance.record)) !=
                             loaded.removedNatives.end();
        if (!moved && !deleted) continue;
        const auto lamp = learned.lamps.find(loaded.scenery.ModelHash(instance));
        if (lamp == learned.lamps.end()) continue;
        const Mat4& was = moved ? moved->original : instance.transform;
        for (const LampLight& l : lamp->second) {
            const Vec3 old = was.TransformPoint(l.local);
            for (size_t i = 0; i < lights.size(); ++i)
                if (!gone[i] && Length(GetV(lights[i].data() + 0x10) - old) < kSameLight) {
                    gone[i] = true;
                    ++removed;
                    break;
                }
            if (moved && !deleted)
                added.push_back(Placed(l.record, moved->moved.TransformPoint(l.local),
                                       Normalize(moved->moved.TransformDirection(l.dir)), number));
        }
    }
    // The objects placed in the editor: a copy of a lamp model gets its lights.
    for (const auto& placement : loaded.placements) {
        const Mat4& at = placement.instance.transform;
        const auto lamp = learned.lamps.find(placement.instance.modelHash);
        if (lamp == learned.lamps.end()) continue;
        for (const LampLight& l : lamp->second)
            added.push_back(Placed(l.record, at.TransformPoint(l.local), Normalize(at.TransformDirection(l.dir)),
                                   number));
    }
    if (!removed && added.empty()) return true;

    std::vector<Record> kept;
    for (size_t i = 0; i < lights.size(); ++i)
        if (!gone[i]) kept.push_back(lights[i]);
    kept.insert(kept.end(), added.begin(), added.end());
    if (kept.size() > 0x7FFF) {
        error = L"Too many lights in section " + std::to_wstring(number) + L" for the game's light pack.";
        return false;
    }
    Pad(bytes, kLightPack);
    if (!kept.empty()) {
        const std::vector<u8> pack = LightPack(kept, number, bytes.size());
        bytes.insert(bytes.end(), pack.begin(), pack.end());
    }
    count.lightsAdded += added.size();
    count.lightsRemoved += removed;
    LOG_INFO("lights: section %s: %zu shipped lights, %zu taken away, %zu added", loaded.info->name.c_str(),
             lights.size(), removed, added.size());
    return true;
}

} // namespace io
