#include "random.hpp"

#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <set>
#include <string>

TEST_CASE("random_bytes fills the buffer") {
    std::array<std::uint8_t, 64> first{};
    std::array<std::uint8_t, 64> second{};
    REQUIRE(rca::random_bytes(first.data(), first.size()));
    REQUIRE(rca::random_bytes(second.data(), second.size()));
    CHECK(first != second);
}

TEST_CASE("nonces are 22 base64url characters and never repeat") {
    std::set<std::string> seen;
    for (int i = 0; i < 1000; ++i) {
        const std::optional<std::string> nonce = rca::random_nonce();
        REQUIRE(nonce.has_value());
        CHECK(nonce->size() == 22);
        CHECK(nonce->find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
                                       "0123456789-_") == std::string::npos);
        CHECK(seen.insert(*nonce).second);
    }
}

TEST_CASE("UUIDs are lowercase version 4 with the RFC 4122 variant") {
    for (int i = 0; i < 100; ++i) {
        const std::optional<std::string> uuid = rca::random_uuid_v4();
        REQUIRE(uuid.has_value());
        REQUIRE(uuid->size() == 36);
        CHECK((*uuid)[8] == '-');
        CHECK((*uuid)[13] == '-');
        CHECK((*uuid)[18] == '-');
        CHECK((*uuid)[23] == '-');
        CHECK((*uuid)[14] == '4');
        CHECK(std::string("89ab").find((*uuid)[19]) != std::string::npos);
        CHECK(uuid->find_first_not_of("0123456789abcdef-") == std::string::npos);
    }
}
