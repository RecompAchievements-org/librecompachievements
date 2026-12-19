// The public C API: configuration, validation, and the event contract, through rca.h only.
#include "random.hpp"
#include "rca/rca.h"
#include "rca/transport.h"

#include <doctest/doctest.h>

#include <chrono>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

// The SDK writes rca_event into the game's own copy, so it never grows within 1.x: a new event's
// data must fit in the union's largest member, link_code, as it has since 1.0.
static_assert(sizeof(rca_event{}.data) == sizeof(rca_event{}.data.link_code),
              "an event's data grew rca_event, which breaks games built against SDK 1.0");

namespace {

constexpr const char* kGameId = "0193f19c-4a2b-7e10-8c3d-5f6a7b8c9d0e";
constexpr const char* kGameKey = "rca_gk_AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8";

// A C transport that answers the device link at once: started, then approved.
struct LinkTransport {
    int requests = 0;
    std::string body;
};

rca_result link_send(void* user_data, const rca_http_request* request,
                     rca_http_response* response) {
    auto* transport = static_cast<LinkTransport*>(user_data);
    ++transport->requests;
    const std::string url = request->url;
    if (url.find("/link/start") != std::string::npos) {
        transport->body = R"({"deviceCode":"d","userCode":"BDFH-KLMN",)"
                          R"("verificationUri":"https://example.test/link",)"
                          R"("verificationUriComplete":"https://example.test/link?code=BDFH-KLMN",)"
                          R"("expiresIn":600,"interval":1})";
        response->status = 201;
    } else {
        transport->body = R"({"playerToken":"rca_pt_x","player":{"username":"hunter"}})";
        response->status = 200;
    }
    response->body = reinterpret_cast<const unsigned char*>(transport->body.data());
    response->body_size = transport->body.size();
    return RCA_OK;
}

struct Logs {
    std::vector<std::string> lines;
};

void collect(void* user_data, rca_log_level /*level*/, const char* message) {
    static_cast<Logs*>(user_data)->lines.emplace_back(message);
}

rca_config valid_config() {
    rca_config config;
    rca_config_init(&config);
    config.game_id = kGameId;
    config.game_key = kGameKey;
    return config;
}

bool wait_for_event(rca_client* client, rca_event* event) {
    // Generous: the link polls after the 1-second interval, on real time.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
        if (rca_poll(client, event) != 0) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

} // namespace

TEST_CASE("rca_config_init sets the size and the defaults") {
    rca_config config;
    std::memset(&config, 0xAB, sizeof(config));
    rca_config_init(&config);
    CHECK(config.struct_size == sizeof(rca_config));
    CHECK(config.game_id == nullptr);
    CHECK(config.api_base_url == nullptr);
    CHECK(config.log == nullptr);
    CHECK(config.log_level == RCA_LOG_INFO);
    CHECK(config.transport == nullptr);
    rca_config_init(nullptr);
}

TEST_CASE("rca_client_create refuses missing or malformed settings, and says why") {
    rca_client* client = nullptr;
    CHECK(rca_client_create(nullptr, &client) == RCA_ERROR_INVALID_ARGUMENT);
    rca_config config = valid_config();
    CHECK(rca_client_create(&config, nullptr) == RCA_ERROR_INVALID_ARGUMENT);

    Logs logs;
    const auto refused = [&](rca_config bad) {
        bad.log = collect;
        bad.log_user_data = &logs;
        rca_client* created = nullptr;
        const rca_result result = rca_client_create(&bad, &created);
        rca_client_destroy(created);
        return result == RCA_ERROR_INVALID_ARGUMENT && created == nullptr;
    };
    rca_config bad = valid_config();
    bad.game_id = nullptr;
    CHECK(refused(bad));
    bad.game_id = "bbport-pc";
    CHECK(refused(bad));
    bad = valid_config();
    bad.game_key = "rca_pt_AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8";
    CHECK(refused(bad));
    bad.game_key = nullptr;
    CHECK(refused(bad));
    bad = valid_config();
    bad.api_base_url = "http://api.recompachievements.org";
    CHECK(refused(bad));
    bad = valid_config();
    bad.game_version = "1.0\r\nX-Injected: 1";
    CHECK(refused(bad));
    bad = valid_config();
    bad.struct_size = 4;
    CHECK(rca_client_create(&bad, &client) == RCA_ERROR_INVALID_ARGUMENT);

    REQUIRE(logs.lines.size() == 6);
    CHECK(logs.lines[0].find("game_id") != std::string::npos);
    CHECK(logs.lines[2].find("game_key") != std::string::npos);
    CHECK(logs.lines[4].find("api_base_url") != std::string::npos);
    CHECK(logs.lines[5].find("game_version") != std::string::npos);
}

TEST_CASE("a game built with an older, smaller rca_config still works") {
    rca_config config = valid_config();
    config.struct_size = offsetof(rca_config, data_dir); // Ends after api_base_url.
    config.api_base_url = "http://127.0.0.1:9";
    config.log = collect; // Beyond struct_size: must be ignored.
    rca_client* client = nullptr;
    REQUIRE(rca_client_create(&config, &client) == RCA_OK);
    REQUIRE(client != nullptr);
    rca_client_destroy(client);
}

TEST_CASE("the event loop links a game through a custom transport") {
    const std::filesystem::path folder =
        std::filesystem::temp_directory_path() / ("rca-api-" + rca::random_uuid_v4().value());
    LinkTransport link;
    const rca_transport transport{sizeof(rca_transport), &link, link_send, nullptr};
    rca_config config = valid_config();
    const std::string data_dir = folder.u8string();
    config.data_dir = data_dir.c_str();
    config.api_base_url = "https://api.example.test/";
    config.transport = &transport;
    config.game_version = "1.0";

    rca_client* client = nullptr;
    REQUIRE(rca_client_create(&config, &client) == RCA_OK);
    CHECK(rca_is_linked(client) == 0);
    rca_event event{};
    CHECK(rca_poll(client, &event) == 0);
    CHECK(rca_link_cancel(client) == RCA_OK);
    REQUIRE(rca_link_begin(client, "Steam Deck") == RCA_OK);
    CHECK(rca_link_begin(client, nullptr) == RCA_ERROR_INVALID_STATE);

    REQUIRE(wait_for_event(client, &event));
    REQUIRE(event.type == RCA_EVENT_LINK_CODE);
    const std::string code = event.data.link_code.user_code; // Valid until the next poll.
    CHECK(code == "BDFH-KLMN");
    REQUIRE(wait_for_event(client, &event));
    REQUIRE(event.type == RCA_EVENT_LINKED);
    CHECK(std::string(event.data.linked.username) == "hunter");
    CHECK(rca_is_linked(client) == 1);
    CHECK(link.requests == 2);

    CHECK(rca_unlink(client) == RCA_OK);
    CHECK(rca_is_linked(client) == 0);
    rca_client_destroy(client);
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

TEST_CASE("a custom transport is accepted at its 1.0 size or larger, never smaller") {
    const std::filesystem::path folder =
        std::filesystem::temp_directory_path() / ("rca-api-" + rca::random_uuid_v4().value());
    LinkTransport link;
    rca_transport transport{sizeof(rca_transport), &link, link_send, nullptr};
    rca_config config = valid_config();
    const std::string data_dir = folder.u8string();
    config.data_dir = data_dir.c_str();
    config.transport = &transport;

    rca_client* client = nullptr;
    transport.struct_size = sizeof(rca_transport) - 1;
    CHECK(rca_client_create(&config, &client) == RCA_ERROR_INVALID_ARGUMENT);
    CHECK(client == nullptr);
    transport.struct_size = sizeof(rca_transport) + 16; // A game built with a later, larger one.
    REQUIRE(rca_client_create(&config, &client) == RCA_OK);
    rca_client_destroy(client);
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

TEST_CASE("the C API tolerates NULL handles") {
    rca_event event{};
    CHECK(rca_poll(nullptr, &event) == 0);
    CHECK(rca_link_begin(nullptr, "PC") == RCA_ERROR_INVALID_ARGUMENT);
    CHECK(rca_link_cancel(nullptr) == RCA_ERROR_INVALID_ARGUMENT);
    CHECK(rca_unlink(nullptr) == RCA_ERROR_INVALID_ARGUMENT);
    CHECK(rca_is_linked(nullptr) == 0);
    rca_client_destroy(nullptr);
    CHECK(std::string(rca_result_string(RCA_ERROR_INVALID_STATE)) != "unknown result");
}

TEST_CASE("session options and achievement queries check their arguments") {
    rca_session_options options;
    std::memset(&options, 0xAB, sizeof(options));
    rca_session_options_init(&options);
    CHECK(options.struct_size == sizeof(rca_session_options));
    CHECK(options.toggles == nullptr);
    CHECK(options.party_id == nullptr);
    rca_session_options_init(nullptr);

    rca_config config = valid_config();
    config.api_base_url = "http://127.0.0.1:9";
    rca_client* client = nullptr;
    REQUIRE(rca_client_create(&config, &client) == RCA_OK);

    // Malformed options are refused before anything else is checked.
    rca_session_options bad;
    rca_session_options_init(&bad);
    bad.party_id = "not-a-uuid";
    CHECK(rca_session_start(client, &bad) == RCA_ERROR_INVALID_ARGUMENT);
    rca_session_options_init(&bad);
    bad.toggle_count = 1;
    CHECK(rca_session_start(client, &bad) == RCA_ERROR_INVALID_ARGUMENT);
    const rca_toggle no_key[] = {{nullptr, 1}};
    bad.toggles = no_key;
    CHECK(rca_session_start(client, &bad) == RCA_ERROR_INVALID_ARGUMENT);
    rca_session_options_init(&bad);
    bad.mod_count = 2;
    CHECK(rca_session_start(client, &bad) == RCA_ERROR_INVALID_ARGUMENT);
    rca_session_options_init(&bad);
    bad.struct_size = 1;
    CHECK(rca_session_start(client, &bad) == RCA_ERROR_INVALID_ARGUMENT);

    // Well-formed, but nobody is linked; NULL options mean no toggles or mods.
    const rca_toggle toggles[] = {{"infinite_health", 0}};
    const rca_mod mods[] = {{"hd-textures", "2.1.0"}};
    rca_session_options good;
    rca_session_options_init(&good);
    good.toggles = toggles;
    good.toggle_count = 1;
    good.mods = mods;
    good.mod_count = 1;
    char party[37];
    rca_party_id_generate(party);
    good.party_id = party;
    CHECK(rca_session_start(client, &good) == RCA_ERROR_NOT_LINKED);
    CHECK(rca_session_start(client, nullptr) == RCA_ERROR_NOT_LINKED);
    CHECK(rca_session_set_toggle(client, "infinite_health", 1) == RCA_ERROR_INVALID_STATE);
    CHECK(rca_session_set_toggle(client, nullptr, 1) == RCA_ERROR_INVALID_ARGUMENT);
    CHECK(rca_session_set_mods(client, nullptr, 1) == RCA_ERROR_INVALID_ARGUMENT);
    CHECK(rca_session_set_mods(client, nullptr, 0) == RCA_ERROR_INVALID_STATE);
    const rca_presence_value value = {"area", "Hub"};
    CHECK(rca_presence_set(client, "exploring", &value, 1) == RCA_ERROR_INVALID_STATE);
    CHECK(rca_presence_set(client, "exploring", nullptr, 1) == RCA_ERROR_INVALID_ARGUMENT);
    CHECK(rca_session_end(client) == RCA_OK);

    CHECK(rca_achievement_count(client) == 0);
    rca_achievement achievement{};
    CHECK(rca_achievement_at(client, 0, &achievement) == RCA_ERROR_INVALID_ARGUMENT);
    CHECK(rca_unlock_state_of(client, "ANY") == RCA_UNLOCK_NONE);
    CHECK(rca_unlock_state_of(client, nullptr) == RCA_UNLOCK_NONE);
    CHECK(rca_unlock(client, "ANY") == RCA_ERROR_INVALID_STATE);
    CHECK(rca_unlock(client, nullptr) == RCA_ERROR_INVALID_ARGUMENT);
    CHECK(rca_unlock(client, "") == RCA_ERROR_INVALID_ARGUMENT);
    rca_client_destroy(client);

    CHECK(rca_unlock(nullptr, "ANY") == RCA_ERROR_INVALID_ARGUMENT);
    CHECK(std::string(rca_result_string(RCA_ERROR_UNKNOWN_ACHIEVEMENT)) != "unknown result");
    CHECK(rca_achievement_count(nullptr) == 0);
    CHECK(rca_session_start(nullptr, nullptr) == RCA_ERROR_INVALID_ARGUMENT);
    CHECK(std::string(rca_result_string(RCA_ERROR_NOT_LINKED)) != "unknown result");
}

TEST_CASE("party IDs are fresh version 4 UUIDs") {
    char first[37];
    char second[37];
    rca_party_id_generate(first);
    rca_party_id_generate(second);
    CHECK(std::strlen(first) == 36);
    CHECK(first[14] == '4');
    CHECK(std::string(first) != std::string(second));
    rca_party_id_generate(nullptr);
}
