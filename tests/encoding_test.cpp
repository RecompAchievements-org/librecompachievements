#include "encoding.hpp"

#include <doctest/doctest.h>

#include <string>

TEST_CASE("base64url encodes the RFC 4648 examples without padding") {
    CHECK(rca::base64url_encode("") == "");
    CHECK(rca::base64url_encode("f") == "Zg");
    CHECK(rca::base64url_encode("fo") == "Zm8");
    CHECK(rca::base64url_encode("foo") == "Zm9v");
    CHECK(rca::base64url_encode("foob") == "Zm9vYg");
    CHECK(rca::base64url_encode("fooba") == "Zm9vYmE");
    CHECK(rca::base64url_encode("foobar") == "Zm9vYmFy");
}

TEST_CASE("base64url uses - and _ instead of + and /") {
    CHECK(rca::base64url_encode(std::string("\xfb\xff\xbf", 3)) == "-_-_");
    CHECK(rca::base64url_decode("-_-_") == std::string("\xfb\xff\xbf", 3));
}

TEST_CASE("base64url decoding round-trips every byte value") {
    std::string bytes;
    for (int value = 0; value < 256; ++value) {
        bytes += static_cast<char>(value);
    }
    for (std::size_t size = 0; size <= bytes.size(); ++size) {
        const std::string part = bytes.substr(0, size);
        CAPTURE(size);
        CHECK(rca::base64url_decode(rca::base64url_encode(part)) == part);
    }
}

TEST_CASE("base64url decoding refuses anything but canonical unpadded input") {
    CHECK_FALSE(rca::base64url_decode("Zg==").has_value());
    CHECK_FALSE(rca::base64url_decode("Zm9v+").has_value());
    CHECK_FALSE(rca::base64url_decode("Zm9v/w").has_value());
    CHECK_FALSE(rca::base64url_decode("Z").has_value());
    CHECK_FALSE(rca::base64url_decode("Zh").has_value());
    CHECK_FALSE(rca::base64url_decode("Zm9 v").has_value());
}

TEST_CASE("hex_encode writes lowercase pairs") {
    CHECK(rca::hex_encode("\x00\x0f\xa0\xff", 4) == "000fa0ff");
    CHECK(rca::hex_encode("", 0) == "");
}
