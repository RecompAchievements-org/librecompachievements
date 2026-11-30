#include "encoding.hpp"

#include <cstdint>

namespace rca {
namespace {

constexpr std::string_view kBase64UrlAlphabet =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
constexpr std::string_view kHexDigits = "0123456789abcdef";
constexpr int kInvalid = -1;

int base64url_value(char character) {
    if (character >= 'A' && character <= 'Z') {
        return character - 'A';
    }
    if (character >= 'a' && character <= 'z') {
        return character - 'a' + 26;
    }
    if (character >= '0' && character <= '9') {
        return character - '0' + 52;
    }
    if (character == '-') {
        return 62;
    }
    if (character == '_') {
        return 63;
    }
    return kInvalid;
}

} // namespace

std::string base64url_encode(const void* data, std::size_t size) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::string text;
    text.reserve(((size * 4) + 2) / 3);

    std::size_t i = 0;
    for (; i + 3 <= size; i += 3) {
        const std::uint32_t group = (static_cast<std::uint32_t>(bytes[i]) << 16U) |
                                    (static_cast<std::uint32_t>(bytes[i + 1]) << 8U) |
                                    static_cast<std::uint32_t>(bytes[i + 2]);
        text += kBase64UrlAlphabet[(group >> 18U) & 0x3FU];
        text += kBase64UrlAlphabet[(group >> 12U) & 0x3FU];
        text += kBase64UrlAlphabet[(group >> 6U) & 0x3FU];
        text += kBase64UrlAlphabet[group & 0x3FU];
    }

    const std::size_t remaining = size - i;
    if (remaining == 1) {
        const std::uint32_t group = static_cast<std::uint32_t>(bytes[i]) << 16U;
        text += kBase64UrlAlphabet[(group >> 18U) & 0x3FU];
        text += kBase64UrlAlphabet[(group >> 12U) & 0x3FU];
    } else if (remaining == 2) {
        const std::uint32_t group = (static_cast<std::uint32_t>(bytes[i]) << 16U) |
                                    (static_cast<std::uint32_t>(bytes[i + 1]) << 8U);
        text += kBase64UrlAlphabet[(group >> 18U) & 0x3FU];
        text += kBase64UrlAlphabet[(group >> 12U) & 0x3FU];
        text += kBase64UrlAlphabet[(group >> 6U) & 0x3FU];
    }
    return text;
}

std::string base64url_encode(std::string_view data) {
    return base64url_encode(data.data(), data.size());
}

std::optional<std::string> base64url_decode(std::string_view text) {
    if (text.size() % 4 == 1) {
        return std::nullopt;
    }

    std::string bytes;
    bytes.reserve(text.size() * 3 / 4);
    std::uint32_t buffer = 0;
    unsigned buffered_bits = 0;
    for (const char character : text) {
        const int value = base64url_value(character);
        if (value == kInvalid) {
            return std::nullopt;
        }
        buffer = (buffer << 6U) | static_cast<std::uint32_t>(value);
        buffered_bits += 6;
        if (buffered_bits >= 8) {
            buffered_bits -= 8;
            bytes += static_cast<char>((buffer >> buffered_bits) & 0xFFU);
        }
    }

    // A canonical encoding leaves only zero bits behind.
    if ((buffer & ((1U << buffered_bits) - 1U)) != 0) {
        return std::nullopt;
    }
    return bytes;
}

std::string hex_encode(const void* data, std::size_t size) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::string text;
    text.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        text += kHexDigits[bytes[i] >> 4U];
        text += kHexDigits[bytes[i] & 0x0FU];
    }
    return text;
}

} // namespace rca
