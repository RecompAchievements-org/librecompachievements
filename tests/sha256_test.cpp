#include "crypto/sha256.hpp"
#include "encoding.hpp"

#include <doctest/doctest.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace {

std::string hex_sha256(std::string_view data) {
    const rca::Sha256Digest digest = rca::sha256(data);
    return rca::hex_encode(digest.data(), digest.size());
}

// The bytes 0, 1, 2, ... modulo 251, so lengths around block boundaries get varied content.
std::string pattern(std::size_t size) {
    std::string bytes(size, '\0');
    for (std::size_t i = 0; i < size; ++i) {
        bytes[i] = static_cast<char>(i % 251);
    }
    return bytes;
}

} // namespace

TEST_CASE("SHA-256 matches the FIPS 180-4 examples") {
    CHECK(hex_sha256("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(hex_sha256("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(hex_sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK(hex_sha256(
              "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqk"
              "lmnopqrlmnopqrsmnopqrstnopqrstu") ==
          "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1");
    CHECK(hex_sha256(std::string(1000000, 'a')) ==
          "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST_CASE("SHA-256 handles lengths around the padding and block boundaries") {
    const std::vector<std::pair<std::size_t, std::string>> expected = {
        {55, "463eb28e72f82e0a96c0a4cc53690c571281131f672aa229e0d45ae59b598b59"},
        {56, "da2ae4d6b36748f2a318f23e7ab1dfdf45acdc9d049bd80e59de82a60895f562"},
        {63, "29af2686fd53374a36b0846694cc342177e428d1647515f078784d69cdb9e488"},
        {64, "fdeab9acf3710362bd2658cdc9a29e8f9c757fcf9811603a8c447cd1d9151108"},
        {65, "4bfd2c8b6f1eec7a2afeb48b934ee4b2694182027e6d0fc075074f2fabb31781"},
        {119, "da18797ed7c3a777f0847f429724a2d8cd5138e6ed2895c3fa1a6d39d18f7ec6"},
        {120, "f52b23db1fbb6ded89ef42a23ce0c8922c45f25c50b568a93bf1c075420bbb7c"},
        {127, "92ca0fa6651ee2f97b884b7246a562fa71250fedefe5ebf270d31c546bfea976"},
        {128, "471fb943aa23c511f6f72f8d1652d9c880cfa392ad80503120547703e56a2be5"},
    };
    for (const auto& entry : expected) {
        const std::size_t size = entry.first;
        CAPTURE(size);
        CHECK(hex_sha256(pattern(size)) == entry.second);
    }
}

TEST_CASE("SHA-256 gives the same digest however the input is split") {
    const std::string data = pattern(200);
    const rca::Sha256Digest whole = rca::sha256(data);
    for (std::size_t first = 0; first <= data.size(); ++first) {
        for (const std::size_t second :
             {std::size_t{0}, std::size_t{1}, std::size_t{63}, std::size_t{64}, std::size_t{65}}) {
            const std::size_t middle = std::min(second, data.size() - first);
            rca::Sha256 hash;
            hash.update(data.data(), first);
            hash.update(data.data() + first, middle);
            hash.update(data.data() + first + middle, data.size() - first - middle);
            CAPTURE(first);
            CAPTURE(middle);
            CHECK(hash.finish() == whole);
        }
    }
}
