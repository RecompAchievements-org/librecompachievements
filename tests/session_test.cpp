#include "build_hash.hpp"
#include "crypto/sha256.hpp"
#include "encoding.hpp"
#include "protocol.hpp"
#include "random.hpp"
#include "session.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <string>

using rca::session::parse_started;

namespace {

const std::string kSpecResponse = R"({
  "sessionId": "0193f1a2-7c4e-7b3d-9a51-2e8f6c0d4b17",
  "serverTime": "2026-11-29T18:00:00Z",
  "heartbeatInterval": 45,
  "hardcore": false,
  "softcoreReasons": ["mod_not_allowed", "assist_on", "something_new"],
  "player": { "username": "hunter_of_hunters" },
  "sets": [
    { "kind": "core", "subsetType": null, "achievements": [
      { "apiKeyName": "BOSS_GASCOIGNE", "title": "Father Figure",
        "description": "Defeat Father Gascoigne.", "points": 4, "rarityTier": "uncommon" },
      { "apiKeyName": "HUNT_ENDED", "title": "Dawn Breaks", "description": "Reach an ending.",
        "points": 8, "rarityTier": "mythic" } ] },
    { "kind": "subset", "subsetType": "dlc", "achievements": [
      { "apiKeyName": "DLC_BOSS", "title": "Old Hunter", "description": "Defeat the DLC boss.",
        "points": 6, "rarityTier": "rare" } ] }
  ],
  "unlocks": [
    { "apiKeyName": "BOSS_GASCOIGNE", "softcoreAt": "2026-11-20T21:14:03Z", "hardcoreAt": null },
    { "apiKeyName": "DLC_BOSS", "softcoreAt": null, "hardcoreAt": "2026-11-21T10:00:00Z" }
  ]
})";

} // namespace

TEST_CASE("a session response from the spec reads into the game's view") {
    const auto started = parse_started(kSpecResponse);
    REQUIRE(started.has_value());
    CHECK(started->session_id == "0193f1a2-7c4e-7b3d-9a51-2e8f6c0d4b17");
    CHECK(started->heartbeat_interval == std::chrono::seconds(45));
    CHECK_FALSE(started->hardcore);
    CHECK(started->softcore_reasons == (RCA_SOFTCORE_MOD_NOT_ALLOWED | RCA_SOFTCORE_ASSIST_ON));
    CHECK(started->username == "hunter_of_hunters");
    REQUIRE(started->achievements.size() == 3);

    const auto& boss = started->achievements[0];
    CHECK(boss.api_key_name == "BOSS_GASCOIGNE");
    CHECK(boss.title == "Father Figure");
    CHECK(boss.points == 4);
    CHECK(boss.rarity == RCA_RARITY_UNCOMMON);
    CHECK(boss.set_kind == RCA_SET_CORE);
    CHECK(boss.subset_type.empty());
    CHECK(boss.state == RCA_UNLOCK_SOFTCORE);

    CHECK(started->achievements[1].rarity == RCA_RARITY_UNKNOWN); // A tier this SDK doesn't know.
    CHECK(started->achievements[1].state == RCA_UNLOCK_NONE);
    CHECK(started->achievements[2].set_kind == RCA_SET_SUBSET);
    CHECK(started->achievements[2].subset_type == "dlc");
    CHECK(started->achievements[2].state == RCA_UNLOCK_HARDCORE);
}

TEST_CASE("malformed session responses are refused, and odd intervals fall back") {
    // A session ID that isn't a UUID would end up in request paths.
    CHECK_FALSE(parse_started(
        R"({"sessionId":"../link/start","hardcore":true,"player":{"username":"u"},"sets":[]})"));
    CHECK_FALSE(parse_started("{}").has_value());
    CHECK_FALSE(parse_started("not json").has_value());
    CHECK_FALSE(parse_started(
        R"({"sessionId":"0193f1a2-7c4e-7b3d-9a51-2e8f6c0d4b17","hardcore":true,"player":{"username":"u"}})"));
    CHECK_FALSE(parse_started(
        R"({"sessionId":"0193f1a2-7c4e-7b3d-9a51-2e8f6c0d4b17","hardcore":true,"player":{"username":"u"},"sets":[{"kind":"core","achievements":[{"apiKeyName":"A"}]}]})"));
    const auto started = parse_started(
        R"({"sessionId":"0193f1a2-7c4e-7b3d-9a51-2e8f6c0d4b17","hardcore":true,"heartbeatInterval":0,"player":{"username":"u"},"sets":[]})");
    REQUIRE(started.has_value());
    CHECK(started->heartbeat_interval == std::chrono::seconds(45));
    CHECK(started->softcore_reasons == 0);
}

TEST_CASE("locale tags reduce to a language the platform has") {
    CHECK(rca::session::normalize_locale("es") == "es");
    CHECK(rca::session::normalize_locale("pt-BR") == "pt");
    CHECK(rca::session::normalize_locale("ES_mx.UTF-8") == "es");
    CHECK(rca::session::normalize_locale("fr") == "en");
    CHECK(rca::session::normalize_locale("") == "en");
}

TEST_CASE("session request bodies follow the protocol") {
    rca::session::State state;
    rca::session::set_toggle(state, "infinite_health", false);
    rca::session::set_toggle(state, "uncapped_fps", true);
    rca::session::set_toggle(state, "infinite_health", true); // Updated in place.
    state.mods.push_back({"hd-textures", "2.1.0"});

    const std::string start =
        rca::session::start_body("0193f19c-4a2b-7e10-8c3d-5f6a7b8c9d0e", "1.09.3",
                                 std::string(64, 'a'), state, std::nullopt, "en");
    CHECK(start.find(R"("toggles":{"infinite_health":true,"uncapped_fps":true})") !=
          std::string::npos);
    CHECK(start.find(R"("mods":[{"id":"hd-textures","version":"2.1.0"}])") != std::string::npos);
    CHECK(start.find(R"("partyId":null)") != std::string::npos);
    CHECK(start.find(R"("buildHash":")" + std::string(64, 'a') + "\"") != std::string::npos);

    CHECK(
        rca::session::update_body(state) ==
        R"({"toggles":{"infinite_health":true,"uncapped_fps":true},"mods":[{"id":"hd-textures","version":"2.1.0"}]})");
    CHECK(rca::session::heartbeat_body({}) == "{}");
    CHECK(rca::session::heartbeat_body({"exploring", {{"area", "Cathedral Ward"}}}) ==
          R"({"presence":{"key":"exploring","values":{"area":"Cathedral Ward"}}})");
}

TEST_CASE("the build hash is the SHA-256 of the executable file") {
    const std::filesystem::path file =
        std::filesystem::temp_directory_path() / ("rca-build-" + rca::random_uuid_v4().value());
    const std::string contents(200000, 'x'); // Several 64 KiB pieces.
    {
        std::ofstream out(file, std::ios::binary);
        out << contents;
    }
    const rca::Sha256Digest expected = rca::sha256(contents);
    CHECK(rca::file_sha256(file.u8string()) == rca::hex_encode(expected.data(), expected.size()));
    std::filesystem::remove(file);
    CHECK_FALSE(rca::file_sha256(file.u8string()).has_value());

    const std::optional<std::string> self = rca::current_executable_path();
    REQUIRE(self.has_value());
    CHECK(std::filesystem::exists(std::filesystem::u8path(*self)));
    CHECK(rca::file_sha256(*self).has_value());
}

TEST_CASE("Unix times format as RFC 3339 UTC, the way the protocol sends them") {
    CHECK(rca::protocol::format_rfc3339(0) == "1970-01-01T00:00:00Z");
    CHECK(rca::protocol::format_rfc3339(1795975446) == "2026-11-29T18:04:06Z");
    CHECK(rca::protocol::format_rfc3339(951782400) == "2000-02-29T00:00:00Z");
    CHECK(rca::protocol::format_rfc3339(1709251199) == "2024-02-29T23:59:59Z");
    CHECK(rca::protocol::format_rfc3339(-1) == "1969-12-31T23:59:59Z");
    CHECK(rca::protocol::format_rfc3339(4102444800) == "2100-01-01T00:00:00Z");
    CHECK(rca::protocol::format_rfc3339(253402300799) == "9999-12-31T23:59:59Z");
}

TEST_CASE("RFC 3339 times read back to the Unix time they were written from") {
    for (const std::int64_t time : {std::int64_t{0}, std::int64_t{1795975446},
                                    std::int64_t{951782400}, std::int64_t{253402300799}}) {
        CHECK(rca::protocol::parse_rfc3339(rca::protocol::format_rfc3339(time)) == time);
    }
    CHECK_FALSE(rca::protocol::parse_rfc3339("2026-11-29T18:04:06").has_value());
    CHECK_FALSE(rca::protocol::parse_rfc3339("2026-11-29 18:04:06Z").has_value());
    CHECK_FALSE(rca::protocol::parse_rfc3339("2026-13-29T18:04:06Z").has_value());
    CHECK_FALSE(rca::protocol::parse_rfc3339("2026-11-29T24:04:06Z").has_value());
    CHECK_FALSE(rca::protocol::parse_rfc3339("2026-11-29T18:04:06+01:00").has_value());
}

TEST_CASE("unlock and offline-session bodies, and their answers, follow the protocol") {
    const rca::session::Unlock unlock{"BOSS_GASCOIGNE", "2026-11-29T18:04:05Z"};
    CHECK(rca::session::unlock_body(unlock) ==
          R"({"apiKeyName":"BOSS_GASCOIGNE","earnedAt":"2026-11-29T18:04:05Z"})");

    rca::session::State state;
    rca::session::set_toggle(state, "infinite_health", false);
    const std::string offline = rca::session::offline_body(
        "0193f2b7-1d3e-7a4c-8b6f-0e9d2c1a5b48", "0193f19c-4a2b-7e10-8c3d-5f6a7b8c9d0e", "1.0",
        std::string(64, 'a'), state, "2026-11-28T09:12:00Z", "2026-11-28T11:40:21Z", {unlock});
    CHECK(offline.find(R"("sessionId":"0193f2b7-1d3e-7a4c-8b6f-0e9d2c1a5b48")") !=
          std::string::npos);
    CHECK(offline.find(R"("startedAt":"2026-11-28T09:12:00Z","endedAt":"2026-11-28T11:40:21Z")") !=
          std::string::npos);
    CHECK(offline.find(
              R"("unlocks":[{"apiKeyName":"BOSS_GASCOIGNE","earnedAt":"2026-11-29T18:04:05Z"}])") !=
          std::string::npos);

    const auto result = rca::session::parse_unlock_result(
        R"({"apiKeyName":"BOSS_GASCOIGNE","result":"upgraded","mode":"hardcore"})");
    REQUIRE(result.has_value());
    CHECK(result->result == "upgraded");
    CHECK(result->mode == RCA_UNLOCK_HARDCORE);
    CHECK_FALSE(result->medal.has_value());
    CHECK_FALSE(rca::session::parse_unlock_result(R"({"result":"unlocked"})").has_value());

    // The medal it earned; null, missing, or a medal this SDK doesn't know reads as none.
    const auto gold = rca::session::parse_unlock_result(
        R"({"apiKeyName":"A","result":"unlocked","mode":"hardcore","medal":"gold"})");
    REQUIRE(gold.has_value());
    CHECK(gold->medal == RCA_MEDAL_GOLD);
    const auto none = rca::session::parse_unlock_result(
        R"({"apiKeyName":"A","result":"unlocked","mode":"hardcore","medal":null})");
    REQUIRE(none.has_value());
    CHECK_FALSE(none->medal.has_value());
    const auto later = rca::session::parse_unlock_result(
        R"({"apiKeyName":"A","result":"unlocked","mode":"softcore","medal":"beaten"})");
    REQUIRE(later.has_value());
    CHECK_FALSE(later->medal.has_value());

    const auto rows = rca::session::parse_offline_results(
        R"({"unlocks":[{"apiKeyName":"A","result":"unlocked","mode":"softcore","medal":"silver"},)"
        R"({"apiKeyName":"B","result":"unknown_achievement"}]})");
    REQUIRE(rows.has_value());
    REQUIRE(rows->size() == 2);
    CHECK((*rows)[0].mode == RCA_UNLOCK_SOFTCORE);
    CHECK((*rows)[0].medal == RCA_MEDAL_SILVER);
    CHECK_FALSE((*rows)[1].medal.has_value());
    CHECK((*rows)[1].result == "unknown_achievement");
    CHECK_FALSE(rca::session::parse_offline_results("{}").has_value());
}
