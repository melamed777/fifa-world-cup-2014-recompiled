// The game's UI images as Direct3D 11 textures.
//
// The front-end art the launcher uses (data/ui/imgassets/...) is stored as PC
// .dds files with DXT1/3/5 blocks, which Direct3D 11 samples directly (BC1-3):
// no decoding, the blocks go to the GPU as they are. The menu backgrounds are
// Xbox 360 textures (XPR2) and are decoded on the CPU (DecodeXpr2).

#pragma once

#ifdef _WIN32
#include <d3d11.h>
#include <wrl/client.h>
using TextureDevice = ID3D11Device;
#else
// Linux textures are OpenGL textures created by the launcher's renderer.
struct TextureDevice {};
#endif

#include <cstdint>
#include <string>
#include <vector>

namespace launcher {

class GameFiles;

struct Texture {
#ifdef _WIN32
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
#else
  unsigned int gl_texture = 0;
#endif
  // The visible part (alpha > 0), cropped like the game's own
  // art: its size in pixels and texture coordinates. The game's UI textures
  // often hold a small picture in a larger power-of-two texture.
  int width = 0;
  int height = 0;
  float u0 = 0, v0 = 0, u1 = 1, v1 = 1;

  explicit operator bool() const {
#ifdef _WIN32
    return view != nullptr;
#else
    return gl_texture != 0;
#endif
  }
  // For ImGui (ImTextureID is a 64-bit integer holding the view / texture name).
  unsigned long long id() const {
#ifdef _WIN32
    return reinterpret_cast<unsigned long long>(view.Get());
#else
    return gl_texture;
#endif
  }
};

// A .dds file's top mip level (DXT1/3/5). An empty texture if the data isn't one.
Texture LoadDds(TextureDevice* device, const std::vector<uint8_t>& dds);

// A .dds file's top mip level decoded to RGBA (8 bits each, rows top to
// bottom), for images made on the CPU (the icon). Empty if it isn't DXT1/3/5.
std::vector<uint8_t> DecodeDds(const std::vector<uint8_t>& dds, int* width, int* height);

// The first texture of an XPR2 package (the Xbox 360's texture resources, as in
// the game's background archives: tiled, byte-swapped DXT1/3/5), decoded to RGBA
// like DecodeDds. Empty if it isn't one.
std::vector<uint8_t> DecodeXpr2(const std::vector<uint8_t>& xpr2, int* width, int* height);

// An RGBA image (8 bits each, rows top to bottom) as a texture.
Texture LoadRgba(TextureDevice* device, const std::vector<uint8_t>& rgba, int width, int height);

// A .dds entry of the game's archives.
Texture LoadGameTexture(TextureDevice* device, const GameFiles& files, const std::string& path);

}  // namespace launcher
