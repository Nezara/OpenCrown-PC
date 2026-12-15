// Customize: Vita player colour atlases (FTX holding a GXT: swizzled UBC2 / UBC3 = DXT3 / DXT5).
// Blocks are kept linear (row-major 4x4 blocks) while a look is built and swizzled back for the game.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace customize {

enum class Bc : uint8_t { Dxt3, Dxt5 };

struct GxtTexture {
    uint32_t data_off = 0, data_size = 0;  // inside the FTX file
    uint32_t width = 0, height = 0;
    Bc format = Bc::Dxt5;
};
// Textures of a Vita FTX (only swizzled DXT3 / DXT5 single-mip ones are accepted). "" or why not.
std::string gxt_textures(const uint8_t* ftx, size_t size, std::vector<GxtTexture>& out);

// Block grid (width/4 x height/4, power-of-two sides) between the game's swizzled order and row-major.
void unswizzle_blocks(const uint8_t* src, uint8_t* dst, uint32_t width, uint32_t height);
void swizzle_blocks(const uint8_t* src, uint8_t* dst, uint32_t width, uint32_t height);

// One 16-byte block <-> 16 RGBA8 texels (raster order).
void bc_decode(const uint8_t block[16], Bc f, uint8_t rgba[64]);
// `from0` / `from1`: optional source blocks (DXT3/5, 16 B) whose colour ends compete with the fitted ones.
void bc_encode(const uint8_t rgba[64], Bc f, uint8_t block[16], const uint8_t* from0 = nullptr, const uint8_t* from1 = nullptr);
// A block of `from` format as `to` (colour half kept, alpha half converted).
void bc_convert(const uint8_t in[16], Bc from, Bc to, uint8_t out[16]);

}  // namespace customize
