#ifndef RCA_SIGNING_HPP
#define RCA_SIGNING_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace rca {

/** A game key parsed from its `rca_gk_` text form: the 32 secret bytes and the key ID sent in
 *  X-RCA-Key-Id. The secret is overwritten when the key is destroyed.
**/
class GameKey {
  public:
    static std::optional<GameKey> parse(std::string_view text);

    GameKey(const GameKey&) = default;
    GameKey(GameKey&&) = default;
    GameKey& operator=(const GameKey&) = default;
    GameKey& operator=(GameKey&&) = default;
    ~GameKey();

    [[nodiscard]] const std::string& secret() const {
        return secret_;
    }
    [[nodiscard]] const std::string& id() const {
        return id_;
    }

  private:
    GameKey(std::string secret, std::string id);

    std::string secret_;
    std::string id_;
};

// The headers that sign one request (see "Request signing" in docs/sdk-protocol.md).
struct SignatureHeaders {
    std::string key_id;
    std::string timestamp;
    std::string nonce;
    std::string signature;
};

// Lowercase hex SHA-256 of a request body; an empty body hashes the empty string.
std::string body_sha256(std::string_view body);

// The five newline-separated values that are signed, without a trailing newline.
std::string canonical_string(std::string_view method, std::string_view path,
                             std::int64_t unix_seconds, std::string_view nonce,
                             std::string_view body);

SignatureHeaders sign_request(const GameKey& key, std::string_view method, std::string_view path,
                              std::string_view body, std::int64_t unix_seconds,
                              std::string_view nonce);

} // namespace rca

#endif
