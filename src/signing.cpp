#include "signing.hpp"

#include "crypto/hmac.hpp"
#include "encoding.hpp"

#include <utility>

namespace rca {
namespace {

constexpr std::string_view kGameKeyPrefix = "rca_gk_";
constexpr std::size_t kGameKeySize = 32;
constexpr std::size_t kKeyIdHexLength = 16;

} // namespace

std::optional<GameKey> GameKey::parse(std::string_view text) {
    if (text.substr(0, kGameKeyPrefix.size()) != kGameKeyPrefix) {
        return std::nullopt;
    }
    std::optional<std::string> secret = base64url_decode(text.substr(kGameKeyPrefix.size()));
    if (!secret || secret->size() != kGameKeySize) {
        if (secret) {
            secure_zero(secret->data(), secret->size());
        }
        return std::nullopt;
    }
    const Sha256Digest digest = sha256(*secret);
    std::string id = hex_encode(digest.data(), digest.size()).substr(0, kKeyIdHexLength);
    return GameKey(std::move(*secret), std::move(id));
}

GameKey::GameKey(std::string secret, std::string id)
    : secret_(std::move(secret)), id_(std::move(id)) {}

GameKey::~GameKey() {
    secure_zero(secret_.data(), secret_.size());
}

std::string body_sha256(std::string_view body) {
    const Sha256Digest digest = sha256(body);
    return hex_encode(digest.data(), digest.size());
}

std::string canonical_string(std::string_view method, std::string_view path,
                             std::int64_t unix_seconds, std::string_view nonce,
                             std::string_view body) {
    std::string text;
    text.append(method).append("\n");
    text.append(path).append("\n");
    text.append(std::to_string(unix_seconds)).append("\n");
    text.append(nonce).append("\n");
    text.append(body_sha256(body));
    return text;
}

SignatureHeaders sign_request(const GameKey& key, std::string_view method, std::string_view path,
                              std::string_view body, std::int64_t unix_seconds,
                              std::string_view nonce) {
    const std::string canonical = canonical_string(method, path, unix_seconds, nonce, body);
    const Sha256Digest mac = hmac_sha256(key.secret(), canonical);
    return SignatureHeaders{
        key.id(),
        std::to_string(unix_seconds),
        std::string(nonce),
        base64url_encode(mac.data(), mac.size()),
    };
}

} // namespace rca
