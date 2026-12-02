#include "crypto/hmac.hpp"
#include "encoding.hpp"

#include <doctest/doctest.h>

#include <string>

namespace {

std::string hex_hmac(const std::string& key, const std::string& message) {
    const rca::Sha256Digest mac = rca::hmac_sha256(key, message);
    return rca::hex_encode(mac.data(), mac.size());
}

std::string counting_bytes(char first, std::size_t count) {
    std::string bytes(count, '\0');
    for (std::size_t i = 0; i < count; ++i) {
        bytes[i] = static_cast<char>(first + static_cast<char>(i));
    }
    return bytes;
}

} // namespace

TEST_CASE("HMAC-SHA256 matches the RFC 4231 test cases") {
    CHECK(hex_hmac(std::string(20, '\x0b'), "Hi There") ==
          "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    CHECK(hex_hmac("Jefe", "what do ya want for nothing?") ==
          "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    CHECK(hex_hmac(std::string(20, '\xaa'), std::string(50, '\xdd')) ==
          "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe");
    CHECK(hex_hmac(counting_bytes('\x01', 25), std::string(50, '\xcd')) ==
          "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b");
}

TEST_CASE("HMAC-SHA256 hashes keys longer than a block first (RFC 4231 cases 6 and 7)") {
    const std::string key(131, '\xaa');
    CHECK(hex_hmac(key, "Test Using Larger Than Block-Size Key - Hash Key First") ==
          "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
    CHECK(hex_hmac(key, "This is a test using a larger than block-size key and a larger than "
                        "block-size data. The key needs to be hashed before being used by the "
                        "HMAC algorithm.") ==
          "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2");
}

TEST_CASE("constant_time_equal compares contents and length") {
    CHECK(rca::constant_time_equal("abc", "abc"));
    CHECK(rca::constant_time_equal("", ""));
    CHECK_FALSE(rca::constant_time_equal("abc", "abd"));
    CHECK_FALSE(rca::constant_time_equal("abc", "ab"));
}

TEST_CASE("secure_zero clears memory") {
    std::string secret = "do not keep me";
    rca::secure_zero(secret.data(), secret.size());
    CHECK(secret == std::string(14, '\0'));
}
