#include "client.hpp"
#include "fake_server.hpp"
#include "random.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using Reply = FakeServer::Reply;

constexpr const char* kGameId = "0193f19c-4a2b-7e10-8c3d-5f6a7b8c9d0e";
constexpr const char* kStart = "POST /api/sdk/v1/link/start";
constexpr const char* kPoll = "POST /api/sdk/v1/link/poll";
constexpr const char* kRevoke = "DELETE /api/sdk/v1/token";

const std::string kLinkStarted =
    R"({"deviceCode":"device-code","userCode":"BDFH-KLMN",)"
    R"("verificationUri":"https://example.test/link",)"
    R"("verificationUriComplete":"https://example.test/link?code=BDFH-KLMN",)"
    R"("expiresIn":600,"interval":5})";
const std::string kApproved =
    R"({"playerToken":"rca_pt_secret-token-value","player":{"username":"hunter"}})";

// A data folder of its own for each test, removed afterwards.
class TemporaryFolder {
  public:
    TemporaryFolder()
        : path_(fs::temp_directory_path() / ("rca-test-" + rca::random_uuid_v4().value())) {}
    TemporaryFolder(const TemporaryFolder&) = delete;
    TemporaryFolder& operator=(const TemporaryFolder&) = delete;
    ~TemporaryFolder() {
        std::error_code error;
        fs::remove_all(path_, error);
    }
    [[nodiscard]] std::string string() const {
        return path_.u8string();
    }
    [[nodiscard]] fs::path token_file() const {
        return path_ / kGameId / "player_token";
    }

  private:
    fs::path path_;
};

struct Captured {
    std::vector<std::string> logs;
};

void capture_log(void* user_data, rca_log_level /*level*/, const char* message) {
    static_cast<Captured*>(user_data)->logs.emplace_back(message);
}

std::unique_ptr<rca::Client> make_client(const FakeServer& server, const TemporaryFolder& folder,
                                         Captured* captured = nullptr) {
    rca::ClientSettings settings{
        kGameId,
        *rca::GameKey::parse("rca_gk_AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8"),
        "1.0-test",
        "https://api.example.test",
        folder.string(),
        captured != nullptr ? capture_log : nullptr,
        captured,
        RCA_LOG_DEBUG,
        server.transport(),
        0.001, // Waits of seconds take milliseconds.
    };
    return std::make_unique<rca::Client>(std::move(settings));
}

// Polls until an event arrives or two seconds pass.
std::optional<rca_event> next_event(rca::Client& client) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    rca_event event{};
    while (std::chrono::steady_clock::now() < deadline) {
        if (client.poll(event)) {
            return event;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return std::nullopt;
}

void drain_logs(rca::Client& client) {
    rca_event event{};
    while (client.poll(event)) {
    }
}

std::string header(const rca::HttpRequest& request, const std::string& name) {
    for (const rca::HttpHeader& candidate : request.headers) {
        if (rca::equals_ignoring_case(candidate.name, name)) {
            return candidate.value;
        }
    }
    return {};
}

} // namespace

TEST_CASE("a device link shows the code, then links once the player approves") {
    FakeServer server;
    server.on(kStart, {FakeServer::json(201, kLinkStarted)});
    server.on(kPoll, {FakeServer::problem(400, "authorization_pending"),
                      FakeServer::problem(400, "authorization_pending"),
                      FakeServer::json(200, kApproved)});
    TemporaryFolder folder;
    auto client = make_client(server, folder);

    CHECK_FALSE(client->is_linked());
    REQUIRE(client->link_begin("Steam Deck") == RCA_OK);
    CHECK(client->link_begin("Steam Deck") == RCA_ERROR_INVALID_STATE);

    const std::optional<rca_event> code = next_event(*client);
    REQUIRE(code.has_value());
    REQUIRE(code->type == RCA_EVENT_LINK_CODE);
    CHECK(std::string(code->data.link_code.user_code) == "BDFH-KLMN");
    CHECK(std::string(code->data.link_code.verification_uri) == "https://example.test/link");
    CHECK(std::string(code->data.link_code.verification_uri_complete) ==
          "https://example.test/link?code=BDFH-KLMN");
    CHECK(code->data.link_code.expires_in_seconds == 600);

    const std::optional<rca_event> linked = next_event(*client);
    REQUIRE(linked.has_value());
    REQUIRE(linked->type == RCA_EVENT_LINKED);
    CHECK(std::string(linked->data.linked.username) == "hunter");
    CHECK(client->is_linked());
    CHECK(client->link_begin("Steam Deck") == RCA_ERROR_INVALID_STATE);

    const std::vector<rca::HttpRequest> requests = server.requests();
    REQUIRE(requests.size() == 4);
    CHECK(requests[0].url == "https://api.example.test/api/sdk/v1/link/start");
    CHECK(requests[0].body ==
          std::string(R"({"gameId":")") + kGameId + R"(","deviceName":"Steam Deck"})");
    CHECK(requests[1].body == R"({"deviceCode":"device-code"})");
    CHECK(header(requests[0], "Content-Type") == "application/json");
    CHECK(header(requests[0], "User-Agent").rfind("librecompachievements/", 0) == 0);
    CHECK(header(requests[0], "User-Agent").find(std::string(kGameId) + "/1.0-test") !=
          std::string::npos);
    CHECK(header(requests[0], "Authorization").empty());
    CHECK(server.all_signed_correctly());

    std::ifstream token_file(folder.token_file());
    std::string saved;
    std::getline(token_file, saved);
    CHECK(saved == "rca_pt_secret-token-value");
}

TEST_CASE("a saved token keeps the game linked after a restart, until it unlinks") {
    FakeServer server;
    server.on(kStart, {FakeServer::json(201, kLinkStarted)});
    server.on(kPoll, {FakeServer::json(200, kApproved)});
    server.on(kRevoke, {Reply{204, {}, {}, {}}});
    TemporaryFolder folder;
    {
        auto first = make_client(server, folder);
        REQUIRE(first->link_begin("PC") == RCA_OK);
        next_event(*first);
        REQUIRE(next_event(*first)->type == RCA_EVENT_LINKED);
    }

    auto second = make_client(server, folder);
    CHECK(second->is_linked());
    REQUIRE(second->unlink() == RCA_OK);
    CHECK_FALSE(second->is_linked());
    CHECK_FALSE(fs::exists(folder.token_file()));
    CHECK(second->unlink() == RCA_OK);
    second.reset(); // The revocation goes out even while the client stops.

    REQUIRE(server.count(kRevoke) == 1);
    const rca::HttpRequest revoke = server.requests().back();
    CHECK(header(revoke, "Authorization") == "Bearer rca_pt_secret-token-value");
    CHECK(revoke.body.empty());
    CHECK(server.all_signed_correctly());
    CHECK_FALSE(make_client(server, folder)->is_linked());
}

TEST_CASE("each way a link can end gives its failure reason") {
    struct Case {
        const char* name;
        std::vector<Reply> start;
        std::vector<Reply> poll;
        rca_link_failure reason;
    };
    const std::vector<Case> cases = {
        {"denied",
         {FakeServer::json(201, kLinkStarted)},
         {FakeServer::problem(403, "access_denied")},
         RCA_LINK_FAILURE_DENIED},
        {"expired",
         {FakeServer::json(201, kLinkStarted)},
         {FakeServer::problem(400, "expired_token")},
         RCA_LINK_FAILURE_EXPIRED},
        {"unreachable",
         {FakeServer::failure(rca::TransportError::network)},
         {},
         RCA_LINK_FAILURE_NETWORK},
        {"unavailable", {FakeServer::problem(503, "")}, {}, RCA_LINK_FAILURE_NETWORK},
        {"bad signature",
         {FakeServer::problem(401, "invalid_signature")},
         {},
         RCA_LINK_FAILURE_ERROR},
        {"unknown game", {FakeServer::problem(404, "unknown_game")}, {}, RCA_LINK_FAILURE_ERROR},
        {"malformed", {FakeServer::json(201, R"({"userCode":"X"})")}, {}, RCA_LINK_FAILURE_ERROR},
    };
    for (const Case& test : cases) {
        CAPTURE(test.name);
        FakeServer server;
        server.on(kStart, test.start);
        server.on(kPoll, test.poll);
        TemporaryFolder folder;
        auto client = make_client(server, folder);
        REQUIRE(client->link_begin("PC") == RCA_OK);
        std::optional<rca_event> event = next_event(*client);
        if (event && event->type == RCA_EVENT_LINK_CODE) {
            event = next_event(*client);
        }
        REQUIRE(event.has_value());
        REQUIRE(event->type == RCA_EVENT_LINK_FAILED);
        CHECK(event->data.link_failed.reason == test.reason);
        CHECK_FALSE(client->is_linked());
        CHECK(client->link_begin("PC") == RCA_OK); // A new link can start.
    }
}

TEST_CASE("a code that runs out while pending expires without the server saying so") {
    FakeServer server;
    server.on(kStart, {FakeServer::json(201, R"({"deviceCode":"d","userCode":"BDFH-KLMN",)"
                                             R"("verificationUri":"https://example.test/link",)"
                                             R"("expiresIn":30,"interval":5})")});
    server.on(kPoll, {FakeServer::problem(400, "authorization_pending")});
    TemporaryFolder folder;
    auto client = make_client(server, folder);
    REQUIRE(client->link_begin("PC") == RCA_OK);
    const std::optional<rca_event> code = next_event(*client);
    REQUIRE(code->type == RCA_EVENT_LINK_CODE);
    CHECK(std::string(code->data.link_code.verification_uri_complete) ==
          "https://example.test/link");
    const std::optional<rca_event> failed = next_event(*client);
    REQUIRE(failed.has_value());
    CHECK(failed->data.link_failed.reason == RCA_LINK_FAILURE_EXPIRED);
}

TEST_CASE("polling slows down when asked and keeps going through outages") {
    FakeServer server;
    server.on(kStart, {FakeServer::json(201, kLinkStarted)});
    Reply unavailable = FakeServer::problem(503, "");
    unavailable.headers.push_back({"Retry-After", "2"});
    server.on(kPoll, {FakeServer::problem(400, "slow_down"),
                      FakeServer::failure(rca::TransportError::timeout), unavailable,
                      FakeServer::problem(429, ""), FakeServer::json(200, kApproved)});
    TemporaryFolder folder;
    auto client = make_client(server, folder);
    REQUIRE(client->link_begin("PC") == RCA_OK);
    next_event(*client);
    const std::optional<rca_event> linked = next_event(*client);
    REQUIRE(linked.has_value());
    CHECK(linked->type == RCA_EVENT_LINKED);
    CHECK(server.count(kPoll) == 5);
}

TEST_CASE("an update-required answer raises its own event") {
    struct Case {
        const char* name;
        std::vector<Reply> start;
        std::vector<Reply> poll;
        rca_update_reason reason;
    };
    const std::vector<Case> cases = {
        {"key revoked at start",
         {FakeServer::problem(401, "key_revoked")},
         {},
         RCA_UPDATE_KEY_REVOKED},
        {"SDK outdated while polling",
         {FakeServer::json(201, kLinkStarted)},
         {FakeServer::problem(426, "sdk_outdated")},
         RCA_UPDATE_SDK_OUTDATED},
    };
    for (const Case& test : cases) {
        CAPTURE(test.name);
        FakeServer server;
        server.on(kStart, test.start);
        server.on(kPoll, test.poll);
        TemporaryFolder folder;
        auto client = make_client(server, folder);
        REQUIRE(client->link_begin("PC") == RCA_OK);
        std::optional<rca_event> event = next_event(*client);
        if (event && event->type == RCA_EVENT_LINK_CODE) {
            event = next_event(*client);
        }
        REQUIRE(event.has_value());
        REQUIRE(event->type == RCA_EVENT_UPDATE_REQUIRED);
        CHECK(event->data.update_required.reason == test.reason);
        const std::optional<rca_event> failed = next_event(*client);
        REQUIRE(failed.has_value());
        CHECK(failed->data.link_failed.reason == RCA_LINK_FAILURE_UPDATE_REQUIRED);
    }
}

TEST_CASE("a stale-request answer corrects the clock from the Date header and signs again") {
    FakeServer server;
    Reply stale = FakeServer::problem(401, "stale_request");
    stale.headers.push_back({"Date", "Sun, 29 Nov 2037 18:00:00 GMT"});
    server.on(kStart, {stale, FakeServer::json(201, kLinkStarted)});
    TemporaryFolder folder;
    auto client = make_client(server, folder);
    REQUIRE(client->link_begin("PC") == RCA_OK);
    REQUIRE(next_event(*client)->type == RCA_EVENT_LINK_CODE);

    const std::vector<rca::HttpRequest> requests = server.requests();
    REQUIRE(requests.size() >= 2);
    const long long corrected = std::stoll(header(requests[1], "X-RCA-Timestamp"));
    CHECK(corrected >= 2143130400LL); // 2037-11-29T18:00:00Z
    CHECK(corrected < 2143130400LL + 60);
    CHECK(header(requests[0], "X-RCA-Nonce") != header(requests[1], "X-RCA-Nonce"));
    CHECK(server.all_signed_correctly());
}

TEST_CASE("cancelling stops polling without an event") {
    FakeServer server;
    server.on(kStart, {FakeServer::json(201, kLinkStarted)});
    server.on(kPoll, {FakeServer::problem(400, "authorization_pending")});
    TemporaryFolder folder;
    auto client = make_client(server, folder);
    REQUIRE(client->link_begin("PC") == RCA_OK);
    REQUIRE(next_event(*client)->type == RCA_EVENT_LINK_CODE);
    REQUIRE(client->link_cancel() == RCA_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const int polls = server.count(kPoll);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(server.count(kPoll) == polls);
    rca_event event{};
    CHECK_FALSE(client->poll(event));
    CHECK(client->link_cancel() == RCA_OK);
    CHECK(client->link_begin("PC") == RCA_OK);
}

TEST_CASE("log lines arrive through poll and never contain the player token") {
    FakeServer server;
    server.on(kStart, {FakeServer::json(201, kLinkStarted)});
    server.on(kPoll, {FakeServer::json(200, kApproved)});
    server.on(kRevoke, {FakeServer::problem(503, "")});
    TemporaryFolder folder;
    Captured captured;
    auto client = make_client(server, folder, &captured);
    REQUIRE(client->link_begin("PC") == RCA_OK);
    next_event(*client);
    next_event(*client);
    client->unlink();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    drain_logs(*client);

    REQUIRE_FALSE(captured.logs.empty());
    bool mentions_link = false;
    for (const std::string& line : captured.logs) {
        CHECK(line.find("rca_pt_") == std::string::npos);
        CHECK(line.find("secret-token-value") == std::string::npos);
        mentions_link = mentions_link || line.find("linked to hunter") != std::string::npos;
    }
    CHECK(mentions_link);
}

TEST_CASE("destroying a client with a link in progress returns promptly") {
    FakeServer server;
    server.on(kStart, {FakeServer::json(201, kLinkStarted)});
    server.on(kPoll, {FakeServer::problem(400, "authorization_pending")});
    TemporaryFolder folder;
    auto client = make_client(server, folder);
    REQUIRE(client->link_begin("PC") == RCA_OK);
    next_event(*client);
    const auto started = std::chrono::steady_clock::now();
    client.reset();
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(1));
}
