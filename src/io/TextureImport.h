#pragma once

#include "core/Types.h"

#include <string>
#include <vector>

// Textures that come in beside an edited model.
//
// The convention is a folder named after the OBJ with the images inside, so
// `airport.obj` is accompanied by `airport\`. A file called `MY_WALL.png` there
// becomes a texture named MY_WALL, and a material in the OBJ that says
// `usemtl MY_WALL` finds it. That keeps the naming in one place -- the file
// system -- rather than in a manifest someone has to keep in step by hand.
//
// The name is what matters, because the game finds a texture by a hash of its
// name and nothing else. The hash is the one the game itself uses: start at
// 0xFFFFFFFF and fold each byte in with h = h * 33 + c. Confirmed against 1,451
// of the 1,611 textures in L4RA; the rest differ only because their stored names
// are cut at 23 characters, so there is no full name left to hash.
struct NewTexture {
    std::string     name;
    u32             hash   = 0;
    u32             width  = 0;
    u32             height = 0;
    u32             fourcc = 0;    // 'DXT1' or 'DXT5'
    bool            hasAlpha = false;

    // Every mip level, tightly packed, largest first -- the layout the pack
    // stores and the game uploads straight from.
    //
    // The chain is not optional. A shipped 256x256 track texture carries six
    // levels, and a surface handed to the game with one would be sampled at
    // full size from any distance: shimmering on every roof and road sign, and
    // the whole texture resident in memory for a building at the horizon.
    std::vector<u8> pixels;
    u32             mipCount = 1;
    u32             baseLevelSize = 0;   // bytes of the largest level alone

    // Read from a TGA, the format the editor exports the game's own textures
    // in -- so possibly one of them coming back rather than a new one.
    bool            fromTga = false;
};

// What an image is to the game's WorldNormalMap material (effect 2): Colour as it is; Normal a tangent-space
// normal map made in Blender (OpenGL, green up), stored with green inverted for the game's DirectX tangent
// frame (+v down) and xyz in RGB; Specular the mask the shader reads from red, stored as grey (luminance).
enum class MapRole { Colour, Normal, Specular };

// Encodes an image for a texture slot that already exists: resampled to the
// slot's size, in its format ('DXT1', 'DXT3' or 'DXT5'), with exactly its mip
// levels, largest first. What replacing a texture in place needs: the bytes
// have to fit where the old ones were. `alphaFrom`, when given, is width x
// height pixels (or alphaWidth x alphaHeight, brought to that size) whose
// alpha is kept in place of the image's: for a texture
// whose alpha is not opacity, which is saved without it.
bool EncodeForSlot(const std::wstring& path, u32 width, u32 height, u32 fourcc, u32 mipCount,
                   std::vector<u8>& out, std::wstring& error, const std::vector<u32>* alphaFrom = nullptr,
                   u32 alphaWidth = 0, u32 alphaHeight = 0, MapRole role = MapRole::Colour);

// Whether an image the editor can read has any pixel that is not opaque.
bool ImageHasAlpha(const std::wstring& path);

// Whether an image is grey: red, green and blue within 2 of each other on at least 99% of its pixels (a
// height map handed to map_Bump, not a normal map).
bool ImageIsGrey(const std::wstring& path);

// The size of an image file the editor can read.
bool ImageSize(const std::wstring& path, u32& width, u32& height);

// The hash the game looks a texture up by.
u32 TextureNameHash(const std::string& name);

// Reads every image in the folder beside `objPath`. Returns false only when the
// folder is there and something in it could not be read; a missing folder is
// simply no new textures.
bool LoadTextureFolder(const std::wstring& objPath, std::vector<NewTexture>& out,
                       std::wstring& error);

// Reads one image as a texture named after the file, upper case, without its
// extension (SHOP_ICON_GAS.png -> SHOP_ICON_GAS), block-compressed with mips.
bool LoadTextureFile(const std::wstring& path, NewTexture& out, std::wstring& error);

// A texture from pixels already in memory (BGRA, top row first), with its
// mips. Both sides must be multiples of four.
void TextureFromPixels(const std::string& name, const std::vector<u32>& bgra, u32 width,
                       u32 height, NewTexture& out);
