#pragma once

#include <cstdint>
#include <span>
#include <string>

namespace sam::crypto {

// The SHA-256 of `data` as 64 lowercase hex digits. Throws std::runtime_error on failure.
std::string sha256_hex(std::span<const std::uint8_t> data);

}  // namespace sam::crypto
