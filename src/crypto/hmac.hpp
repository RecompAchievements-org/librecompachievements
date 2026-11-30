#ifndef RCA_CRYPTO_HMAC_HPP
#define RCA_CRYPTO_HMAC_HPP

#include "crypto/sha256.hpp"

#include <cstddef>
#include <string_view>

namespace rca {

// HMAC-SHA256 (RFC 2104); keys longer than a block are hashed first, as the RFC requires.
Sha256Digest hmac_sha256(std::string_view key, std::string_view message);

// Compares two byte strings in time that depends only on their length, never on their contents.
bool constant_time_equal(std::string_view a, std::string_view b);

// Overwrites memory in a way the compiler can't optimize away; used for key material.
void secure_zero(void* data, std::size_t size);

} // namespace rca

#endif
