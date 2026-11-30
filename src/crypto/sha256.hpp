#ifndef RCA_CRYPTO_SHA256_HPP
#define RCA_CRYPTO_SHA256_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace rca {

inline constexpr std::size_t kSha256Size = 32;
using Sha256Digest = std::array<std::uint8_t, kSha256Size>;

/** SHA-256 (FIPS 180-4), fed in any number of pieces.
 *  Call finish() once, after the last update(); the object can't be reused afterwards.
**/
class Sha256 {
  public:
    Sha256();

    void update(const void* data, std::size_t size);
    void update(std::string_view data) {
        update(data.data(), data.size());
    }
    Sha256Digest finish();

  private:
    void compress(const std::uint8_t* block);

    std::array<std::uint32_t, 8> state_;
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t buffered_ = 0;
    std::uint64_t total_bytes_ = 0;
};

Sha256Digest sha256(std::string_view data);

} // namespace rca

#endif
