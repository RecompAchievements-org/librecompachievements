/** Sends real requests through the built-in transport (WinHTTP or libcurl) to the mock server in
 *  tools/mock-server, which CTest starts and names in RCA_MOCK_SERVER_URL.
**/
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "random.hpp"
#include "rca/rca.h"
#include "signing.hpp"
#include "transport/transport.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <string>
#include <thread>

namespace {

constexpr const char* kGameKey = "rca_gk_AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8";
constexpr const char* kGameId = "0193f19c-4a2b-7e10-8c3d-5f6a7b8c9d0e";

std::string server_url() {
    const char* url = std::getenv("RCA_MOCK_SERVER_URL"); // NOLINT(concurrency-mt-unsafe)
    REQUIRE_MESSAGE(url != nullptr, "run through tools/mock-server/mock_server.py --run");
    return url;
}

rca::HttpRequest signed_request(const std::string& method, const std::string& path,
                                const std::string& body) {
    const std::optional<rca::GameKey> key = rca::GameKey::parse(kGameKey);
    REQUIRE(key.has_value());
    const std::optional<std::string> nonce = rca::random_nonce();
    REQUIRE(nonce.has_value());
    const rca::SignatureHeaders signature = rca::sign_request(
        *key, method, path, body, static_cast<std::int64_t>(std::time(nullptr)), *nonce);
    rca::HttpRequest request;
    request.method = method;
    request.url = server_url() + path;
    request.body = body;
    request.headers = {{"Content-Type", "application/json"},
                       {"X-RCA-Key-Id", signature.key_id},
                       {"X-RCA-Timestamp", signature.timestamp},
                       {"X-RCA-Nonce", signature.nonce},
                       {"X-RCA-Signature", signature.signature}};
    return request;
}

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

} // namespace

TEST_CASE("a body, headers, and the method arrive intact") {
    const auto transport = rca::make_builtin_transport();
    for (const char* method : {"POST", "PATCH", "DELETE"}) {
        rca::HttpRequest request;
        request.method = method;
        request.url = server_url() + "/__mock/echo";
        request.headers = {{"Content-Type", "application/json"}, {"X-Test", "kept"}};
        request.body = R"({"text":")" + std::string(70000, 'x') + R"("})";

        const rca::TransportResult result = transport->send(request);
        CAPTURE(method);
        REQUIRE(result.ok());
        CHECK(result.response.status == 200);
        CHECK(contains(result.response.body, std::string(R"("method": ")") + method + "\""));
        CHECK(contains(result.response.body, R"("X-Test": "kept")"));
        CHECK(contains(result.response.body, std::string(70000, 'x')));
        CHECK(result.response.header("content-type") == "application/json");
        CHECK(result.response.header("Date").has_value());
    }
}

TEST_CASE("a response over the size limit is a network error") {
    const auto transport = rca::make_builtin_transport();
    rca::HttpRequest request;
    request.method = "POST";
    request.url = server_url() + "/__mock/echo"; // Echoes the body back, plus a little more.
    request.headers = {{"Content-Type", "application/json"}};
    request.body = R"({"text":")" + std::string(rca::kMaxResponseBytes, 'x') + R"("})";
    CHECK(transport->send(request).error == rca::TransportError::network);
}

TEST_CASE("a signed request is accepted by the mock server") {
    const auto transport = rca::make_builtin_transport();
    const std::string body = std::string(R"({"gameId":")") + kGameId + R"(","deviceName":"CI"})";
    const rca::TransportResult result =
        transport->send(signed_request("POST", "/api/sdk/v1/link/start", body));
    REQUIRE(result.ok());
    CHECK(result.response.status == 201);
    CHECK(contains(result.response.body, "\"userCode\""));
}

TEST_CASE("a request with a wrong signature is refused") {
    const auto transport = rca::make_builtin_transport();
    const std::string body = std::string(R"({"gameId":")") + kGameId + R"(","deviceName":"CI"})";
    rca::HttpRequest request = signed_request("POST", "/api/sdk/v1/link/start", body);
    request.body = std::string(R"({"gameId":")") + kGameId + R"(","deviceName":"Changed"})";

    const rca::TransportResult result = transport->send(request);
    REQUIRE(result.ok());
    CHECK(result.response.status == 401);
    CHECK(contains(result.response.body, "invalid_signature"));
    CHECK(result.response.header("Content-Type") == "application/problem+json");
}

TEST_CASE("a slow answer ends in a timeout") {
    const auto transport = rca::make_builtin_transport();
    rca::HttpRequest request;
    request.method = "GET";
    request.url = server_url() + "/__mock/sleep?ms=3000";
    request.timeout = std::chrono::milliseconds(500);
    CHECK(transport->send(request).error == rca::TransportError::timeout);
}

TEST_CASE("an unreachable server is a network error") {
    const auto transport = rca::make_builtin_transport();
    rca::HttpRequest request;
    request.method = "GET";
    request.url = "http://127.0.0.1:9/"; // The discard port: nothing listens there.
    // Windows retries a refused connection for about 2 seconds before failing; allow for that.
    request.timeout = std::chrono::milliseconds(10000);
    CHECK(transport->send(request).error == rca::TransportError::network);
}

TEST_CASE("the C API links a game and runs a session through the mock server") {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() /
                                         ("rca-integration-" + rca::random_uuid_v4().value());
    const std::string url = server_url();
    const std::string data_dir = folder.u8string();
    rca_config config;
    rca_config_init(&config);
    config.game_id = kGameId;
    config.game_key = kGameKey;
    config.game_version = "integration";
    config.api_base_url = url.c_str();
    config.data_dir = data_dir.c_str();

    rca_client* client = nullptr;
    REQUIRE(rca_client_create(&config, &client) == RCA_OK);
    REQUIRE(rca_link_begin(client, "CI") == RCA_OK);

    // The mock approves after a couple of polls, one second apart.
    std::vector<rca_event_type> seen;
    std::string username;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (std::chrono::steady_clock::now() < deadline && rca_is_linked(client) == 0) {
        rca_event event{};
        while (rca_poll(client, &event) != 0) {
            seen.push_back(event.type);
            if (event.type == RCA_EVENT_LINKED) {
                username = event.data.linked.username;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    rca_event event{};
    while (rca_poll(client, &event) != 0) {
        seen.push_back(event.type);
        if (event.type == RCA_EVENT_LINKED) {
            username = event.data.linked.username;
        }
    }
    CHECK(rca_is_linked(client) == 1);
    CHECK(seen == std::vector<rca_event_type>{RCA_EVENT_LINK_CODE, RCA_EVENT_LINKED});
    CHECK(username == "test_player");

    // A session: the mock knows three achievements; turning on an assist loses hardcore.
    const rca_toggle toggles[] = {{"infinite_health", 0}};
    rca_session_options options;
    rca_session_options_init(&options);
    options.toggles = toggles;
    options.toggle_count = 1;
    REQUIRE(rca_session_start(client, &options) == RCA_OK);
    const auto wait_for = [&](rca_event_type type) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < until) {
            rca_event next{};
            while (rca_poll(client, &next) != 0) {
                if (next.type == type) {
                    return next;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        FAIL("no event of the expected type");
        return rca_event{};
    };
    const rca_event started = wait_for(RCA_EVENT_SESSION_STARTED);
    CHECK(started.data.session_started.hardcore == 1);
    REQUIRE(rca_achievement_count(client) == 3);
    rca_achievement achievement{};
    REQUIRE(rca_achievement_at(client, 0, &achievement) == RCA_OK);
    CHECK(std::string(achievement.api_key_name) == "TEST_FIRST_STEP");
    CHECK(achievement.rarity == RCA_RARITY_COMMON);

    REQUIRE(rca_session_set_toggle(client, "infinite_health", 1) == RCA_OK);
    const rca_event changed = wait_for(RCA_EVENT_HARDCORE_CHANGED);
    CHECK(changed.data.hardcore_changed.hardcore == 0);
    CHECK(changed.data.hardcore_changed.softcore_reasons == RCA_SOFTCORE_ASSIST_ON);
    CHECK(rca_session_end(client) == RCA_OK);
    CHECK(rca_unlink(client) == RCA_OK);
    rca_client_destroy(client);
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

// The unlock queue, end to end ---------------------------------------------------------------

namespace {

// A client for `data_dir`, talking to `url`.
rca_client* create_client(const std::string& url, const std::string& data_dir) {
    rca_config config;
    rca_config_init(&config);
    config.game_id = kGameId;
    config.game_key = kGameKey;
    config.game_version = "integration";
    config.api_base_url = url.c_str();
    config.data_dir = data_dir.c_str();
    rca_client* client = nullptr;
    REQUIRE(rca_client_create(&config, &client) == RCA_OK);
    return client;
}

// The next event of `type`, or a failed test after `seconds`.
rca_event wait_for_event(rca_client* client, rca_event_type type, int seconds = 15) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < until) {
        rca_event next{};
        while (rca_poll(client, &next) != 0) {
            if (next.type == type) {
                return next;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    FAIL("no event of the expected type");
    return rca_event{};
}

// A data folder with a player linked through the mock server.
std::string linked_folder() {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() /
                                         ("rca-integration-" + rca::random_uuid_v4().value());
    rca_client* client = create_client(server_url(), folder.u8string());
    REQUIRE(rca_link_begin(client, "CI") == RCA_OK);
    wait_for_event(client, RCA_EVENT_LINKED);
    rca_client_destroy(client);
    return folder.u8string();
}

std::string mock_get(const std::string& path) {
    const auto transport = rca::make_builtin_transport();
    rca::HttpRequest request;
    request.method = "GET";
    request.url = server_url() + path;
    const rca::TransportResult result = transport->send(request);
    REQUIRE(result.ok());
    return result.response.body;
}

} // namespace

TEST_CASE("an unlock earned with the platform unreachable syncs softcore at the next run") {
    const std::string folder = linked_folder();
    {
        // The discard port: nothing listens there, as when the computer is offline.
        rca_client* offline = create_client("http://127.0.0.1:9", folder);
        rca_session_options options;
        rca_session_options_init(&options);
        REQUIRE(rca_session_start(offline, &options) == RCA_OK);
        REQUIRE(rca_unlock(offline, "TEST_GUARDIAN") == RCA_OK);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        rca_client_destroy(offline);
    }
    rca_client* online = create_client(server_url(), folder);
    const rca_event result = wait_for_event(online, RCA_EVENT_UNLOCK_RESULT);
    CHECK(std::string(result.data.unlock_result.api_key_name) == "TEST_GUARDIAN");
    CHECK(result.data.unlock_result.state == RCA_UNLOCK_SOFTCORE);
    rca_client_destroy(online);
    CHECK(contains(mock_get("/__mock/offline-sessions"), "TEST_GUARDIAN"));
    std::error_code error;
    std::filesystem::remove_all(std::filesystem::u8path(folder), error);
}

TEST_CASE("an unlock sent through an outage in an online session arrives hardcore") {
    const std::string folder = linked_folder();
    rca_client* client = create_client(server_url(), folder);
    rca_session_options options;
    rca_session_options_init(&options);
    REQUIRE(rca_session_start(client, &options) == RCA_OK);
    wait_for_event(client, RCA_EVENT_SESSION_STARTED);

    // The platform is down for the next few unlock requests.
    const auto transport = rca::make_builtin_transport();
    rca::HttpRequest fail;
    fail.method = "POST";
    fail.url = server_url() + "/__mock/fail";
    fail.body = R"({"path":"/api/sdk/v1/sessions/{sessionId}/unlocks","status":503,"times":3})";
    REQUIRE(transport->send(fail).ok());

    REQUIRE(rca_unlock(client, "TEST_ENDING") == RCA_OK);
    const rca_event result = wait_for_event(client, RCA_EVENT_UNLOCK_RESULT, 60);
    CHECK(std::string(result.data.unlock_result.api_key_name) == "TEST_ENDING");
    CHECK(result.data.unlock_result.state == RCA_UNLOCK_HARDCORE);
    rca_client_destroy(client);
    std::error_code error;
    std::filesystem::remove_all(std::filesystem::u8path(folder), error);
}

TEST_CASE("finishing the game in hardcore reports its medals, up to Platinum") {
    const std::string folder = linked_folder();
    rca_client* client = create_client(server_url(), folder);
    rca_session_options options;
    rca_session_options_init(&options);
    REQUIRE(rca_session_start(client, &options) == RCA_OK);
    wait_for_event(client, RCA_EVENT_SESSION_STARTED);

    // Earlier tests may have earned a lower medal for the same mock player, never Platinum.
    for (const char* name : {"TEST_GUARDIAN", "TEST_ENDING", "TEST_FIRST_STEP"}) {
        REQUIRE(rca_unlock(client, name) == RCA_OK);
    }
    // Each medal reported is higher than the last; the last unlock completes Platinum.
    int tier = 0;
    std::string earned_by;
    while (tier != static_cast<int>(RCA_MEDAL_PLATINUM)) {
        const rca_event medal = wait_for_event(client, RCA_EVENT_MEDAL_EARNED);
        REQUIRE(static_cast<int>(medal.data.medal_earned.tier) > tier);
        tier = static_cast<int>(medal.data.medal_earned.tier);
        earned_by = medal.data.medal_earned.api_key_name;
    }
    CHECK(earned_by == "TEST_FIRST_STEP");
    rca_client_destroy(client);
    std::error_code error;
    std::filesystem::remove_all(std::filesystem::u8path(folder), error);
}
