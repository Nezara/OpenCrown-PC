// Minimal Photoshop .psd read / write: 8-bit RGB(A), pixel layers, raw or RLE (PackBits) channel data.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace dcp::sprite::psd {

struct Layer {
    std::string name;  // UTF-8
    int top = 0, left = 0, bottom = 0, right = 0;
    std::vector<uint8_t> rgba;  // (right-left) * (bottom-top) * 4, straight alpha
    bool hidden = false;
    uint8_t opacity = 255;
    int section = 0;  // 'lsct': 1 open folder, 2 closed folder (header, above its layers), 3 folder end (below them)
    // read only
    bool pixels = true;  // false: group / divider / adjustment / unreadable; no usable rgba
    int width() const { return right - left; }
    int height() const { return bottom - top; }
};

struct Doc {
    int w = 0, h = 0;
    std::vector<Layer> layers;      // bottom first
    std::vector<uint8_t> composite; // w * h * 4 (write: required; read: may be empty)
    std::vector<std::string> warnings;
};

std::vector<uint8_t> encode(const Doc& d);
bool decode(const std::vector<uint8_t>& file, Doc& d, std::string* err);
bool write(const std::string& path, const Doc& d, std::string* err);
bool read(const std::string& path, Doc& d, std::string* err);

}  // namespace dcp::sprite::psd
