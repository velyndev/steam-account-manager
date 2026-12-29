#include "core/crypto/sha256.hpp"

#include <array>
#include <stdexcept>

#include <mbedtls/md.h>

namespace sam::crypto {

std::string sha256_hex(std::span<const std::uint8_t> data) {
    const auto* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    std::array<std::uint8_t, 32> digest{};
    if (info == nullptr || mbedtls_md_get_size(info) != digest.size() ||
        mbedtls_md(info, data.data(), data.size(), digest.data()) != 0) {
        throw std::runtime_error("sha256: mbedtls_md failed");
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(digest.size() * 2);
    for (const std::uint8_t b : digest) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 15]);
    }
    return out;
}

}  // namespace sam::crypto
