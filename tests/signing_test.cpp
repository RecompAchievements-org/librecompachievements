#include "signing.hpp"

#include <doctest/doctest.h>

#include <optional>
#include <string>

// The worked example in docs/sdk-protocol.md ("Request signing"), reproduced byte for byte.
namespace {

constexpr const char* kExampleKey = "rca_gk_AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8";
constexpr const char* kExamplePath =
    "/api/sdk/v1/sessions/0193f1a2-7c4e-7b3d-9a51-2e8f6c0d4b17/unlocks";
constexpr const char* kExampleBody =
    R"({"apiKeyName":"BOSS_GASCOIGNE","earnedAt":"2026-11-29T18:04:05Z"})";
constexpr std::int64_t kExampleTimestamp = 1795975446;
constexpr const char* kExampleNonce = "jzwqkdBOW296GMni07Sl9g";

} // namespace

TEST_CASE("a game key parses into its 32 bytes and key ID") {
    const std::optional<rca::GameKey> key = rca::GameKey::parse(kExampleKey);
    REQUIRE(key.has_value());
    REQUIRE(key->secret().size() == 32);
    for (std::size_t i = 0; i < 32; ++i) {
        CHECK(static_cast<unsigned char>(key->secret()[i]) == i);
    }
    CHECK(key->id() == "630dcd2966c43366");
}

TEST_CASE("malformed game keys are refused") {
    CHECK_FALSE(rca::GameKey::parse("AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8").has_value());
    CHECK_FALSE(rca::GameKey::parse("rca_pt_AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8"));
    CHECK_FALSE(rca::GameKey::parse("rca_gk_AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHg"));
    CHECK_FALSE(rca::GameKey::parse("rca_gk_AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8A"));
    CHECK_FALSE(rca::GameKey::parse("rca_gk_AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh+"));
    CHECK_FALSE(rca::GameKey::parse("rca_gk_").has_value());
    CHECK_FALSE(rca::GameKey::parse("").has_value());
}

TEST_CASE("the canonical string matches the protocol's worked example") {
    CHECK(rca::canonical_string("POST", kExamplePath, kExampleTimestamp, kExampleNonce,
                                kExampleBody) ==
          std::string("POST\n") + kExamplePath +
              "\n1795975446\njzwqkdBOW296GMni07Sl9g\n"
              "5409b4e33a13d345940521085a8891221450b19adf86b8767dc0e057c13f5ed4");
}

TEST_CASE("signing the worked example gives the documented headers") {
    const std::optional<rca::GameKey> key = rca::GameKey::parse(kExampleKey);
    REQUIRE(key.has_value());
    const rca::SignatureHeaders headers = rca::sign_request(
        *key, "POST", kExamplePath, kExampleBody, kExampleTimestamp, kExampleNonce);
    CHECK(headers.key_id == "630dcd2966c43366");
    CHECK(headers.timestamp == "1795975446");
    CHECK(headers.nonce == "jzwqkdBOW296GMni07Sl9g");
    CHECK(headers.signature == "Kjj-8uIK4ihSRQvNtZpjg5_KAbwa8q2FY3-MB6SQqAk");
}

TEST_CASE("an empty body is signed with the hash of the empty string") {
    CHECK(rca::body_sha256("") ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}
