#include "nfs/TexturePack.h"

#include "core/Log.h"
#include "nfs/EaCompress.h"
#include "nfs/GameFormat.h"

#include <algorithm>
#include <cstring>

namespace nfs {

namespace {

// --- Texture header, chunk 0x33310004 --------------------------------------
constexpr size_t kTextureEntrySize = 124;
constexpr size_t kTexName          = 0x0C;  // 20 bytes, zero terminated
constexpr size_t kTexNameCapacity  = 20;
constexpr size_t kTexHash          = 0x24;
constexpr size_t kTexDataOffset    = 0x30;  // byte offset into the pixel block
constexpr size_t kTexPaletteOffset = 0x34;  // zero unless the texture is palettised
constexpr size_t kTexDataSize      = 0x38;  // bytes covering every mip level
constexpr size_t kTexPaletteSize   = 0x3C;  // 1024 for a 256-entry palette
constexpr size_t kTexBaseLevelSize = 0x40;
constexpr size_t kTexWidth         = 0x44;
constexpr size_t kTexHeight        = 0x46;
constexpr size_t kTexMipCount      = 0x4E;
constexpr size_t kTexScrollType    = 0x52;
constexpr size_t kTexScrollStep    = 0x58;  // i16, 8.8 fixed point, as are the two after it
constexpr size_t kTexScrollS       = 0x5A;
constexpr size_t kTexScrollT       = 0x5C;
// Across the 1 821 textures of the eight track streams +0x55 only ever holds
// 0..2 and +0x56 0..2, and they line up with what the game draws: every neon
// sign and flare is 2/2, the barrier tape and smoke 2/1, trees and chain-link
// fences 1/0, and the road textures -- whose alpha is gloss -- 2/0 or 0/0.
constexpr size_t kTexAlphaUsage    = 0x55;
constexpr size_t kTexAlphaBlend    = 0x56;

// --- Format entry, chunk 0x33310005 ----------------------------------------
constexpr size_t kFormatEntrySize = 32;
constexpr size_t kFormatFourCc    = 0x14;

// --- NFS World texture header ------------------------------------------------
// Measured on the STREAML5RA_0x*.BUN packs: the fixed part is 0x90 bytes and
// the name follows it as a length byte and that many characters, so the
// entries are not all one size. The format table keeps its 32 bytes, with the
// FourCC at +0x0C.
constexpr size_t kWorldTexHash          = 0x0C;
constexpr size_t kWorldTexBaseLevelSize = 0x1C;
constexpr size_t kWorldTexWidth         = 0x20;   // u32
constexpr size_t kWorldTexHeight        = 0x24;   // u32
constexpr size_t kWorldTexMipCount      = 0x31;
constexpr size_t kWorldTexAlphaUsage    = 0x38;   // 0 none, 1 cut-out (fences, leaves), 2 opacity
constexpr size_t kWorldTexAlphaBlend    = 0x39;   // 0 copy, 1 blend (glass), 2 additive (lit windows, neon)
constexpr size_t kWorldTexDataSize      = 0x4C;
constexpr size_t kWorldTexDataOffset    = 0x50;
constexpr size_t kWorldTexNameLength    = 0x90;
constexpr size_t kWorldFormatFourCc     = 0x0C;
// The scroll, read by nfsw.exe 0x62BBD0 (s) / 0x62BC20 (t) into 0x7493F0: u8 type
// (0 none, 1 smooth, 2 in steps), i16 step in 1/256 s, i16 speeds in 1/4096 per
// second -- not UG2's 1/256. 42 shipped textures move (waterfalls, neon, tickers).
constexpr size_t kWorldTexScrollType    = 0x35;
constexpr size_t kWorldTexScrollStep    = 0x3C;
constexpr size_t kWorldTexScrollS       = 0x3E;
constexpr size_t kWorldTexScrollT       = 0x40;

void ReadWorldScroll(ByteSpan entry, Texture& texture) {
    texture.scrollType = entry.read<u8>(kWorldTexScrollType);
    texture.scrollStep = entry.read<i16>(kWorldTexScrollStep) / 256.0f;
    texture.scrollS    = entry.read<i16>(kWorldTexScrollS) / 4096.0f;
    texture.scrollT    = entry.read<i16>(kWorldTexScrollT) / 4096.0f;
    if (texture.scrollType > 2 || (texture.scrollS == 0.0f && texture.scrollT == 0.0f)) texture.scrollType = 0;
    if (!(texture.scrollStep > 0.0f)) texture.scrollStep = 1.0f;
}

TextureFormat FormatFromFourCc(u32 fourCc) {
    switch (fourCc) {
        case 0x31545844: return TextureFormat::Dxt1;  // "DXT1"
        case 0x33545844: return TextureFormat::Dxt3;  // "DXT3"
        case 0x35545844: return TextureFormat::Dxt5;  // "DXT5"
        case 0x31495441: return TextureFormat::Ati1;  // "ATI1"
        case 0x32495441: return TextureFormat::Ati2;  // "ATI2"
        case 41:         return TextureFormat::Palettised8;  // D3DFMT_P8
        case 21:         return TextureFormat::Argb8888;     // D3DFMT_A8R8G8B8
        default:         return TextureFormat::Unknown;
    }
}

std::string ReadFixedName(ByteSpan span, size_t offset, size_t capacity) {
    if (offset >= span.size) return {};
    const size_t available = std::min(capacity, span.size - offset);
    const char* text = (const char*)span.data + offset;
    return std::string(text, ::strnlen(text, available));
}

} // namespace

const char* ToString(TextureFormat format) {
    switch (format) {
        case TextureFormat::Dxt1: return "DXT1";
        case TextureFormat::Dxt3: return "DXT3";
        case TextureFormat::Dxt5: return "DXT5";
        case TextureFormat::Palettised8: return "P8";
        case TextureFormat::Argb8888: return "A8R8G8B8";
        default:                  return "unknown";
    }
}

static Texture ReadHeader(ByteSpan entry, ByteSpan format) {
    Texture texture;
    texture.name          = ReadFixedName(entry, kTexName, kTexNameCapacity);
    texture.hash          = entry.read<u32>(kTexHash);
    texture.width         = entry.read<u16>(kTexWidth);
    texture.height        = entry.read<u16>(kTexHeight);
    texture.mipCount      = entry.read<u8>(kTexMipCount);
    texture.baseLevelSize = entry.read<u32>(kTexBaseLevelSize);
    texture.alphaUsage    = (AlphaUsage)std::min<u8>(entry.read<u8>(kTexAlphaUsage), 2);
    texture.alphaBlend    = (AlphaBlend)std::min<u8>(entry.read<u8>(kTexAlphaBlend), 2);
    if (!format.empty()) texture.format = FormatFromFourCc(format.read<u32>(kFormatFourCc));
    texture.scrollType    = entry.read<u8>(kTexScrollType);
    texture.scrollStep    = entry.read<i16>(kTexScrollStep) / 256.0f;
    texture.scrollS       = entry.read<i16>(kTexScrollS) / 256.0f;
    texture.scrollT       = entry.read<i16>(kTexScrollT) / 256.0f;
    if (texture.scrollType > 2 || (texture.scrollS == 0.0f && texture.scrollT == 0.0f)) texture.scrollType = 0;
    if (!(texture.scrollStep > 0.0f)) texture.scrollStep = 1.0f;
    if (texture.mipCount == 0) texture.mipCount = 1;
    return texture;
}

// 0xB3312000 > 0xB3312004 per animation > 0x33312001 (44 bytes: 8 bytes the game
// links it by, name[16], hash, u8 frame count, u8 fps, u8 clock (0 game, else
// real time), zeros) and 0x33312002 (12 bytes a frame: texture hash, then 8
// bytes the game fills). Read from nfsw.exe 0x74A150 / 0x74A330 (2026-12-02);
// 28 of them ship in the STREAML5RA packs (tools/nfsw/tex_motion.py).
void TexturePack::ReadAnimations(const Chunk& container) {
    ChunkReader records = ChunkReader::Children(container);
    Chunk record;
    while (records.Next(record)) {
        if (record.id != 0xB3312004u) continue;
        ByteSpan info, frames;
        ChunkReader parts = ChunkReader::Children(record);
        Chunk part;
        while (parts.Next(part)) {
            if (part.id == 0x33312001u) info = part.data;
            else if (part.id == 0x33312002u) frames = part.data;
        }
        if (info.size < 0x20) continue;
        Animation animation;
        animation.name = ReadFixedName(info, 0x08, 16);
        animation.hash = info.read<u32>(0x18);
        const u8 count = info.read<u8>(0x1C);
        animation.fps = (float)info.read<u8>(0x1D);
        for (u32 k = 0; k < count && (size_t)(k + 1) * 12 <= frames.size; ++k)
            animation.frames.push_back(frames.read<u32>((size_t)k * 12));
        if (animation.frames.size() > 1 && animation.fps > 0.0f) animations_.push_back(std::move(animation));
    }
}

bool TexturePack::ParseCompressed(const Chunk& packChunk, ByteSpan index) {
    // Index entries: hash, absolute file offset, compressed size, size, flags, 0.
    const u8* file = packChunk.data.data - packChunk.dataOffset;
    const u64 fileEnd = packChunk.dataOffset + packChunk.data.size;
    if (IsWorld()) {
        // NFS World (GLOBAL\SkyDomeTextures.bin, "NFS-TexEd" packs): 36-byte entries {hash, absolute offset,
        // block size, payload size, tail size, ...}. Each block is stored, not compressed: magic 0x55441122,
        // a header of (block size - payload size) bytes, the payload. The payload ends with `tail` bytes:
        // the NFS World texture header (fixed 0x90 bytes, name length, name) and its 32-byte format entry.
        constexpr size_t kWorldEntry = 36;
        size_t failed = 0;
        for (size_t i = 0; i + kWorldEntry <= index.size; i += kWorldEntry) {
            const u32 offset = index.read<u32>(i + 4), blockSize = index.read<u32>(i + 8);
            const u32 payloadSize = index.read<u32>(i + 12), tail = index.read<u32>(i + 16);
            if (offset < packChunk.dataOffset || (u64)offset + blockSize > fileEnd || payloadSize > blockSize ||
                tail < kWorldTexNameLength + 1 + kFormatEntrySize || tail > payloadSize) { ++failed; continue; }
            const ByteSpan block{ file + offset, blockSize };
            if (block.read<u32>(0) != 0x55441122u) { ++failed; continue; }   // compressed: not met in the packs read
            const ByteSpan payload = block.sub(blockSize - payloadSize, payloadSize);
            const ByteSpan entry = payload.sub(payloadSize - tail, tail);
            const u8 nameLength = entry.read<u8>(kWorldTexNameLength);
            Texture texture;
            texture.name          = ReadFixedName(entry, kWorldTexNameLength + 1, nameLength);
            texture.hash          = entry.read<u32>(kWorldTexHash);
            texture.width         = (u16)entry.read<u32>(kWorldTexWidth);
            texture.height        = (u16)entry.read<u32>(kWorldTexHeight);
            texture.mipCount      = std::max<u8>(entry.read<u8>(kWorldTexMipCount), 1);
            texture.baseLevelSize = entry.read<u32>(kWorldTexBaseLevelSize);
            texture.alphaUsage    = (AlphaUsage)std::min<u8>(entry.read<u8>(kWorldTexAlphaUsage), 2);
            texture.alphaBlend    = (AlphaBlend)std::min<u8>(entry.read<u8>(kWorldTexAlphaBlend), 2);
            ReadWorldScroll(entry, texture);
            texture.fourCc        = entry.sub(tail - kFormatEntrySize, kFormatEntrySize).read<u32>(kWorldFormatFourCc);
            texture.format        = FormatFromFourCc(texture.fourCc);
            const u32 dataSize    = entry.read<u32>(kWorldTexDataSize);
            if (dataSize > payloadSize - tail || texture.format == TextureFormat::Unknown) { ++failed; continue; }
            texture.pixels = payload.sub(0, dataSize);
            byHash_.emplace(texture.hash, textures_.size());
            textures_.push_back(std::move(texture));
        }
        LOG_INFO("stored texture pack '%s': %zu textures, %zu unreadable", name_.c_str(), textures_.size(), failed);
        return !textures_.empty();
    }
    constexpr size_t kEntry = 24;
    constexpr size_t kTail = kTextureEntrySize + kFormatEntrySize;
    size_t failed = 0;
    for (size_t i = 0; i + kEntry <= index.size; i += kEntry) {
        const u32 offset = index.read<u32>(i + 4), size = index.read<u32>(i + 8);
        if (offset < packChunk.dataOffset || (u64)offset + size > fileEnd) { ++failed; continue; }
        std::vector<u8> block;
        if (!EaDecompress({ file + offset, size }, block) || block.size() < kTail) { ++failed; continue; }
        owned_.push_back(std::move(block));
        const ByteSpan all{ owned_.back().data(), owned_.back().size() };
        const ByteSpan entry = all.sub(all.size - kTail, kTextureEntrySize);
        Texture texture = ReadHeader(entry, all.sub(all.size - kFormatEntrySize, kFormatEntrySize));
        texture.pixels = all.sub(0, std::min<size_t>(entry.read<u32>(kTexDataSize), all.size - kTail));
        if (texture.format == TextureFormat::Palettised8) { ++failed; continue; }   // none ship
        byHash_.emplace(texture.hash, textures_.size());
        textures_.push_back(std::move(texture));
    }
    LOG_INFO("compressed texture pack '%s': %zu textures, %zu unreadable", name_.c_str(), textures_.size(), failed);
    return !textures_.empty();
}

bool TexturePack::Parse(const Chunk& packChunk) {
    textures_.clear();
    byHash_.clear();
    owned_.clear();

    ByteSpan headers, formats, pixels, compressed;

    ChunkReader top = ChunkReader::Children(packChunk);
    Chunk block;
    while (top.Next(block)) {
        if (block.id == kChunkTpkInfoBlock) {
            ChunkReader info = ChunkReader::Children(block);
            Chunk part;
            while (info.Next(part)) {
                switch (part.id) {
                    case kChunkTpkHeader:
                        name_ = ReadFixedName(part.data, IsWorld() ? 0x04 : 0x0C, 28);
                        break;
                    case kChunkTpkTextureHeaders: headers = part.data; break;
                    case kChunkTpkFormatTable:    formats = part.data; break;
                    case kChunkTpkCompressedIndex: compressed = part.data; break;
                    case 0xB3312000u: if (IsWorld()) ReadAnimations(part); break;
                    default: break;
                }
            }
        } else if (block.id == kChunkTpkDataBlock) {
            ChunkReader data = ChunkReader::Children(block);
            Chunk part;
            while (data.Next(part)) {
                if (part.id == kChunkTpkPixelData) pixels = part.data;
            }
        }
    }

    if (headers.empty() && !compressed.empty()) return ParseCompressed(packChunk, compressed);
    if (headers.empty() || pixels.empty()) {
        LOG_WARN("texture pack '%s' is missing headers or pixel data", name_.c_str());
        return false;
    }

    if (IsWorld()) {
        // ATI1 and ATI2 are the specular and normal maps (the game look samples them).
        size_t at = 0;
        for (size_t i = 0; at + kWorldTexNameLength + 1 <= headers.size; ++i) {
            const ByteSpan entry = headers.sub(at, headers.size - at);
            const u8 nameLength = entry.read<u8>(kWorldTexNameLength);

            Texture texture;
            texture.name          = ReadFixedName(entry, kWorldTexNameLength + 1, nameLength);
            texture.hash          = entry.read<u32>(kWorldTexHash);
            texture.width         = (u16)entry.read<u32>(kWorldTexWidth);
            texture.height        = (u16)entry.read<u32>(kWorldTexHeight);
            texture.mipCount      = entry.read<u8>(kWorldTexMipCount);
            texture.baseLevelSize = entry.read<u32>(kWorldTexBaseLevelSize);
            texture.alphaUsage    = (AlphaUsage)std::min<u8>(entry.read<u8>(kWorldTexAlphaUsage), 2);
            texture.alphaBlend    = (AlphaBlend)std::min<u8>(entry.read<u8>(kWorldTexAlphaBlend), 2);
            ReadWorldScroll(entry, texture);

            if ((i + 1) * kFormatEntrySize <= formats.size) {
                texture.fourCc = formats.sub(i * kFormatEntrySize, kFormatEntrySize).read<u32>(kWorldFormatFourCc);
                texture.format = FormatFromFourCc(texture.fourCc);
            }

            texture.pixels = pixels.sub(entry.read<u32>(kWorldTexDataOffset),
                                        entry.read<u32>(kWorldTexDataSize));
            if (texture.mipCount == 0) texture.mipCount = 1;

            byHash_.emplace(texture.hash, textures_.size());
            textures_.push_back(std::move(texture));

            at += kWorldTexNameLength + 1 + nameLength;
        }
        return !textures_.empty();
    }

    const size_t count = headers.size / kTextureEntrySize;
    textures_.reserve(count);

    for (size_t i = 0; i < count; ++i) {
        const ByteSpan entry = headers.sub(i * kTextureEntrySize, kTextureEntrySize);

        // The format table runs parallel to the header table.
        const ByteSpan format = (i + 1) * kFormatEntrySize <= formats.size
                                    ? formats.sub(i * kFormatEntrySize, kFormatEntrySize) : ByteSpan{};
        Texture texture = ReadHeader(entry, format);
        if (!format.empty()) texture.fourCc = format.read<u32>(kFormatFourCc);

        const u32 dataOffset = entry.read<u32>(kTexDataOffset);
        const u32 dataSize   = entry.read<u32>(kTexDataSize);
        texture.pixels = pixels.sub(dataOffset, dataSize);

        // Palettes live in the gap the pixel block leaves before its first
        // texture slice, addressed the same way as the pixels.
        if (const u32 paletteSize = entry.read<u32>(kTexPaletteSize))
            texture.palette = pixels.sub(entry.read<u32>(kTexPaletteOffset), paletteSize);

        byHash_.emplace(texture.hash, textures_.size());
        textures_.push_back(std::move(texture));
    }

    LOG_INFO("texture pack '%s': %zu textures", name_.c_str(), textures_.size());
    return !textures_.empty();
}

const Texture* TexturePack::Find(u32 hash) const {
    const auto it = byHash_.find(hash);
    return it == byHash_.end() ? nullptr : &textures_[it->second];
}

} // namespace nfs
