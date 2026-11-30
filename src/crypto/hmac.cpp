#include "crypto/hmac.hpp"

#include <algorithm>
#include <array>
#include <cstdint>

namespace rca {
namespace {

constexpr std::size_t kBlockSize = 64;
constexpr std::uint8_t kInnerPad = 0x36;
constexpr std::uint8_t kOuterPad = 0x5c;

} // namespace

Sha256Digest hmac_sha256(std::string_view key, std::string_view message) {
    std::array<std::uint8_t, kBlockSize> key_block{};
    if (key.size() > kBlockSize) {
        const Sha256Digest hashed_key = sha256(key);
        std::copy(hashed_key.begin(), hashed_key.end(), key_block.begin());
    } else {
        std::transform(key.begin(), key.end(), key_block.begin(),
                       [](char byte) { return static_cast<std::uint8_t>(byte); });
    }

    std::array<std::uint8_t, kBlockSize> inner_key{};
    std::array<std::uint8_t, kBlockSize> outer_key{};
    for (std::size_t i = 0; i < kBlockSize; ++i) {
        inner_key[i] = static_cast<std::uint8_t>(key_block[i] ^ kInnerPad);
        outer_key[i] = static_cast<std::uint8_t>(key_block[i] ^ kOuterPad);
    }

    Sha256 inner;
    inner.update(inner_key.data(), inner_key.size());
    inner.update(message);
    const Sha256Digest inner_digest = inner.finish();

    Sha256 outer;
    outer.update(outer_key.data(), outer_key.size());
    outer.update(inner_digest.data(), inner_digest.size());
    const Sha256Digest result = outer.finish();

    secure_zero(key_block.data(), key_block.size());
    secure_zero(inner_key.data(), inner_key.size());
    secure_zero(outer_key.data(), outer_key.size());
    return result;
}

bool constant_time_equal(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    unsigned difference = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        difference |= static_cast<unsigned>(static_cast<std::uint8_t>(a[i]) ^
                                            static_cast<std::uint8_t>(b[i]));
    }
    return difference == 0;
}

void secure_zero(void* data, std::size_t size) {
    auto* bytes = static_cast<volatile std::uint8_t*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        bytes[i] = 0;
    }
}

} // namespace rca
