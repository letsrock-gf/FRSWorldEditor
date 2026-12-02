#pragma once

#include "core/Math.h"
#include "nfs/World.h"

#include <map>
#include <string>
#include <vector>

// The lights of street lamps the editor places or moves, written into NFS World.
//
// What a lamp is made of in nfsw.exe (measured 02/12 on the shipped sections and the exe):
// - its corona: position markers in its model (0x13401A, IParam0 6), turned into a flare every frame at the
//   instance's transform (0x73A7A0 -> pool 0x79FB80, drawn by 0x7B9570). It follows the model wherever it stands.
// - its light on the cars: an eLight record of the section's light pack 0x80135000 (header 0x135001, lookup
//   tree 0x135002, 0x60-byte lights 0x135003; loaded by 0x7AA100, queried for the cars by 0x7AA320 through the
//   tree walk 0x616910). Its position is absolute, so a lamp moved or copied leaves it behind, and a placed copy
//   has none.
// - the light baked into the ground: vertex colours (WriteNativeLights in ui/RoadsExtension.cpp).
namespace io {

struct WorldLightsCount {
    size_t lightsAdded = 0, lightsRemoved = 0;
};

// Brings one section's light pack in line with its moved,
// removed and placed objects: lights of a moved or removed shipped lamp leave their old place, a moved one and a
// placed copy of a lamp model get its lights at their transform. The shipped pack is turned into padding and the
// new one appended at the end of `bytes` (later chunks keep their offsets). Nothing changes when no lamp is touched.
bool WriteSectionLights(const nfs::World& world, const nfs::LoadedSection& loaded, std::vector<u8>& bytes,
                        WorldLightsCount& count, std::wstring& error);

} // namespace io
