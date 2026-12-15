// Experimental (element-textures fork): small BC7 block decoder and single-subset encoder, for colour atlases that must be
// mixed per pixel. Decodes all eight modes (false only for the reserved mode, first byte 0).
#pragma once
#include <cstdint>

namespace dcp::render {

bool bc7_decode_block(const uint8_t block[16], uint8_t rgba[64]);  // pixels in raster order
void bc7_encode_block(const uint8_t rgba[64], uint8_t block[16]);  // mode 6

}  // namespace dcp::render
