// Portable SHA-256 and HMAC-SHA-256 (FIPS 180-4, RFC 2104). Same file in every platform tree.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace net {

using Sha256Digest = std::array<uint8_t, 32>;

class Sha256 {
public:
    Sha256();
    void update(const void* data, size_t len);
    Sha256Digest finish();

private:
    void block(const uint8_t* p);
    uint32_t h_[8];
    uint8_t buf_[64];
    size_t used_ = 0;
    uint64_t total_ = 0;
};

Sha256Digest sha256(const void* data, size_t len);
Sha256Digest hmac_sha256(const void* key, size_t key_len, const void* data, size_t len);
std::string sha256_hex_of(const std::string& text);  // lower-case hex of SHA-256(text)
std::string to_hex(const uint8_t* p, size_t n);       // lower-case

}  // namespace net
