// PNG read / write (RGBA8). Our own inflate / deflate, no third-party library.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace dcp::formats {

struct Image { int w = 0, h = 0; std::vector<uint8_t> rgba; };  // RGBA8, top row first

// 8-bit RGBA/RGB/grey(+alpha)/palette (also 1/2/4-bit grey/palette and 16-bit), non-interlaced.
bool png_read(const std::string& path, Image& out, std::string* err = nullptr);
// RGBA8 with real deflate compression. Paths are UTF-8.
bool png_write(const std::string& path, const Image& img, std::string* err = nullptr);

// In-memory variants (tests).
bool png_decode(const std::vector<uint8_t>& file, Image& out, std::string* err = nullptr);
std::vector<uint8_t> png_encode(const Image& img);

}  // namespace dcp::formats
