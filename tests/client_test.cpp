#include "client.hpp"
#include "crypto/sha256.hpp"
#include "encoding.hpp"
#include "fake_server.hpp"
#include "journal.hpp"
#include "protocol.hpp"
#include "random.hpp"
#include "storage.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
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
    [[nodiscard]] fs::path queue_file() const {
        return path_ / kGameId / "unlock_queue";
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
        std::nullopt,
        "en",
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
        {"no wait between polls",
         {FakeServer::json(201, R"({"deviceCode":"d","userCode":"BDFH-KLMN",)"
                                R"("verificationUri":"https://example.test/link",)"
                                R"("expiresIn":600,"interval":0})")},
         {},
         RCA_LINK_FAILURE_ERROR},
        {"code valid for ages",
         {FakeServer::json(201, R"({"deviceCode":"d","userCode":"BDFH-KLMN",)"
                                R"("verificationUri":"https://example.test/link",)"
                                R"("expiresIn":9223372036854775807,"interval":5})")},
         {},
         RCA_LINK_FAILURE_ERROR},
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

// Sessions -----------------------------------------------------------------------------------

namespace {

constexpr const char* kSessions = "POST /api/sdk/v1/sessions";
constexpr const char* kSessionId = "0193f1a2-7c4e-7b3d-9a51-2e8f6c0d4b17";
const std::string kSessionPath = std::string("/api/sdk/v1/sessions/") + kSessionId;

const std::string kSessionStarted =
    std::string(R"({"sessionId":")") + kSessionId +
    R"(","serverTime":"2026-11-29T18:00:00Z","heartbeatInterval":5,"hardcore":true,)"
    R"("softcoreReasons":[],"player":{"username":"hunter"},"sets":[{"kind":"core","subsetType":null,)"
    R"("achievements":[{"apiKeyName":"TEST_ONE","title":"One","description":"First.","points":1,)"
    R"("rarityTier":"common"},{"apiKeyName":"TEST_TWO","title":"Two","description":"Second.",)"
    R"("points":5,"rarityTier":"epic"}]}],"unlocks":[{"apiKeyName":"TEST_TWO",)"
    R"("softcoreAt":"2026-11-20T21:14:03Z","hardcoreAt":null}]})";

// A client that is already linked, with a known executable to hash.
std::unique_ptr<rca::Client> make_linked_client(const FakeServer& server,
                                                const TemporaryFolder& folder,
                                                Captured* captured = nullptr) {
    REQUIRE(rca::storage::save_token(folder.string(), kGameId, "rca_pt_session-token"));
    const fs::path executable = fs::u8path(folder.string()) / "game.bin";
    {
        std::ofstream out(executable, std::ios::binary);
        out << "game";
    }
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
        0.001,
        executable.u8string(),
        "es",
    };
    return std::make_unique<rca::Client>(std::move(settings));
}

rca::session::State sample_state() {
    rca::session::State state;
    rca::session::set_toggle(state, "infinite_health", false);
    state.mods.push_back({"hd-textures", "2.1.0"});
    return state;
}

std::optional<rca_event> next_event_of(rca::Client& client, rca_event_type type) {
    for (int i = 0; i < 10; ++i) {
        const std::optional<rca_event> event = next_event(client);
        if (!event || event->type == type) {
            return event;
        }
    }
    return std::nullopt;
}

bool wait_until(const std::function<bool()>& condition) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        if (condition()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

} // namespace

TEST_CASE("a session starts with the game's state and makes its achievements readable") {
    FakeServer server;
    server.on(kSessions, {FakeServer::json(201, kSessionStarted)});
    server.on("POST " + kSessionPath + "/heartbeat", {Reply{204, {}, {}, {}}});
    TemporaryFolder folder;
    auto client = make_linked_client(server, folder);

    CHECK(client->achievements().empty());
    REQUIRE(client->session_start(sample_state(), std::string(kSessionId)) == RCA_OK);
    CHECK(client->session_start(sample_state(), std::nullopt) == RCA_ERROR_INVALID_STATE);

    const std::optional<rca_event> started = next_event(*client);
    REQUIRE(started.has_value());
    REQUIRE(started->type == RCA_EVENT_SESSION_STARTED);
    CHECK(started->data.session_started.hardcore == 1);
    CHECK(started->data.session_started.softcore_reasons == 0);
    CHECK(std::string(started->data.session_started.username) == "hunter");

    REQUIRE(client->achievements().size() == 2);
    CHECK(client->achievements()[1].rarity == RCA_RARITY_EPIC);
    CHECK(client->unlock_state_of("TEST_TWO") == RCA_UNLOCK_SOFTCORE);
    CHECK(client->unlock_state_of("TEST_ONE") == RCA_UNLOCK_NONE);
    CHECK(client->unlock_state_of("NOPE") == RCA_UNLOCK_NONE);

    const rca::HttpRequest start = server.requests().front();
    CHECK(header(start, "Authorization") == "Bearer rca_pt_session-token");
    const rca::Sha256Digest game = rca::sha256("game");
    CHECK(start.body.find(R"("buildHash":")" + rca::hex_encode(game.data(), game.size()) + "\"") !=
          std::string::npos);
    CHECK(start.body.find(R"("toggles":{"infinite_health":false})") != std::string::npos);
    CHECK(start.body.find(R"("mods":[{"id":"hd-textures","version":"2.1.0"}])") !=
          std::string::npos);
    CHECK(start.body.find(std::string(R"("partyId":")") + kSessionId + "\"") != std::string::npos);
    CHECK(start.body.find(R"("locale":"es")") != std::string::npos);
    CHECK(start.body.find(R"("gameVersion":"1.0-test")") != std::string::npos);

    // Heartbeats follow at the server's interval and carry the latest presence.
    REQUIRE(client->presence_set({"exploring", {{"area", "Cathedral Ward"}}}) == RCA_OK);
    const std::string with_presence =
        R"({"presence":{"key":"exploring","values":{"area":"Cathedral Ward"}}})";
    CHECK(wait_until([&] {
        for (const rca::HttpRequest& request : server.requests()) {
            if (FakeServer::route_of(request) == "POST " + kSessionPath + "/heartbeat" &&
                request.body == with_presence) {
                return true;
            }
        }
        return false;
    }));
    CHECK(server.all_signed_correctly());
}

TEST_CASE("an assist toggle sends an update and reports lost hardcore") {
    FakeServer server;
    server.on(kSessions, {FakeServer::json(201, kSessionStarted)});
    server.on("PATCH " + kSessionPath,
              {FakeServer::problem(503, ""),
               FakeServer::json(200, R"({"hardcore":false,"softcoreReasons":["assist_on"]})")});
    server.on("POST " + kSessionPath + "/end", {Reply{204, {}, {}, {}}});
    TemporaryFolder folder;
    auto client = make_linked_client(server, folder);
    REQUIRE(client->session_start(sample_state(), std::nullopt) == RCA_OK);
    REQUIRE(next_event(*client)->type == RCA_EVENT_SESSION_STARTED);

    REQUIRE(client->session_set_toggle("infinite_health", true) == RCA_OK);
    const std::optional<rca_event> changed = next_event_of(*client, RCA_EVENT_HARDCORE_CHANGED);
    REQUIRE(changed.has_value());
    CHECK(changed->data.hardcore_changed.hardcore == 0);
    CHECK(changed->data.hardcore_changed.softcore_reasons == RCA_SOFTCORE_ASSIST_ON);
    CHECK(server.count("PATCH " + kSessionPath) == 2); // The 503 was retried.
    for (const rca::HttpRequest& request : server.requests()) {
        if (request.method == "PATCH") {
            CHECK(request.body.find(R"("infinite_health":true)") != std::string::npos);
        }
    }

    REQUIRE(client->session_set_mods({}) == RCA_OK);
    REQUIRE(client->session_end() == RCA_OK);
    REQUIRE(wait_until([&] { return server.count("POST " + kSessionPath + "/end") == 1; }));
    CHECK(client->session_end() == RCA_OK);
    CHECK(client->session_set_toggle("infinite_health", false) == RCA_ERROR_INVALID_STATE);
}

TEST_CASE("each way a session can fail to start gives its reason") {
    struct Case {
        const char* name;
        Reply reply;
        rca_session_failure reason;
    };
    const std::vector<Case> cases = {
        {"no confirmed email", FakeServer::problem(403, "cannot_collect"),
         RCA_SESSION_FAILURE_CANNOT_COLLECT},
        {"set not live", FakeServer::problem(409, "set_not_active"),
         RCA_SESSION_FAILURE_SET_NOT_ACTIVE},
        {"unknown game", FakeServer::problem(404, "unknown_game"), RCA_SESSION_FAILURE_ERROR},
        {"malformed", FakeServer::json(201, R"({"sessionId":"x"})"), RCA_SESSION_FAILURE_ERROR},
        {"key revoked", FakeServer::problem(401, "key_revoked"),
         RCA_SESSION_FAILURE_UPDATE_REQUIRED},
        {"SDK outdated", FakeServer::problem(426, "sdk_outdated"),
         RCA_SESSION_FAILURE_UPDATE_REQUIRED},
    };
    for (const Case& test : cases) {
        CAPTURE(test.name);
        FakeServer server;
        server.on(kSessions, {test.reply});
        TemporaryFolder folder;
        auto client = make_linked_client(server, folder);
        REQUIRE(client->session_start(sample_state(), std::nullopt) == RCA_OK);
        const std::optional<rca_event> failed = next_event_of(*client, RCA_EVENT_SESSION_FAILED);
        REQUIRE(failed.has_value());
        CHECK(failed->data.session_failed.reason == test.reason);
        CHECK(client->is_linked());
        CHECK(client->session_start(sample_state(), std::nullopt) == RCA_OK); // It can try again.
    }
}

TEST_CASE("a revoked token signs the player out and forgets the saved link") {
    FakeServer server;
    server.on(kSessions, {FakeServer::problem(401, "invalid_token")});
    TemporaryFolder folder;
    auto client = make_linked_client(server, folder);
    REQUIRE(client->session_start(sample_state(), std::nullopt) == RCA_OK);
    const std::optional<rca_event> signed_out = next_event(*client);
    REQUIRE(signed_out.has_value());
    CHECK(signed_out->type == RCA_EVENT_SIGNED_OUT);
    CHECK_FALSE(client->is_linked());
    CHECK_FALSE(fs::exists(folder.token_file()));
    CHECK(client->session_start(sample_state(), std::nullopt) == RCA_ERROR_NOT_LINKED);
}

TEST_CASE("a session keeps trying to start through outages") {
    FakeServer server;
    Reply busy = FakeServer::problem(429, "");
    busy.headers.push_back({"Retry-After", "3"});
    server.on(kSessions,
              {FakeServer::failure(rca::TransportError::network), FakeServer::problem(503, ""),
               busy, FakeServer::json(201, kSessionStarted)});
    TemporaryFolder folder;
    auto client = make_linked_client(server, folder);
    REQUIRE(client->session_start(sample_state(), std::nullopt) == RCA_OK);
    // Changed while it waits: the start that succeeds carries the new value.
    REQUIRE(client->session_set_toggle("infinite_health", true) == RCA_OK);
    REQUIRE(next_event_of(*client, RCA_EVENT_SESSION_STARTED).has_value());
    CHECK(server.count(kSessions) == 4);
    std::string last_start;
    for (const rca::HttpRequest& request : server.requests()) {
        if (FakeServer::route_of(request) == kSessions) {
            last_start = request.body;
        }
    }
    CHECK(last_start.find(R"("infinite_health":true)") != std::string::npos);
    CHECK(server.count("PATCH " + kSessionPath) == 0);
}

TEST_CASE("a session the platform lost is started again") {
    FakeServer server;
    server.on(kSessions, {FakeServer::json(201, kSessionStarted)});
    server.on("POST " + kSessionPath + "/heartbeat",
              {FakeServer::problem(404, "unknown_session"), Reply{204, {}, {}, {}}});
    TemporaryFolder folder;
    auto client = make_linked_client(server, folder);
    REQUIRE(client->session_start(sample_state(), std::nullopt) == RCA_OK);
    REQUIRE(next_event(*client)->type == RCA_EVENT_SESSION_STARTED);
    REQUIRE(next_event_of(*client, RCA_EVENT_SESSION_STARTED).has_value());
    CHECK(server.count(kSessions) == 2);
}

TEST_CASE("sessions need a linked player") {
    FakeServer server;
    TemporaryFolder folder;
    auto client = make_client(server, folder);
    CHECK(client->session_start(sample_state(), std::nullopt) == RCA_ERROR_NOT_LINKED);
    CHECK(client->session_set_toggle("x", true) == RCA_ERROR_INVALID_STATE);
    CHECK(client->presence_set({}) == RCA_ERROR_INVALID_STATE);
    CHECK(client->session_end() == RCA_OK);
    CHECK(server.requests().empty());
}

TEST_CASE("unlinking or exiting ends the session first") {
    for (const bool unlink : {true, false}) {
        CAPTURE(unlink);
        FakeServer server;
        server.on(kSessions, {FakeServer::json(201, kSessionStarted)});
        server.on("POST " + kSessionPath + "/end", {Reply{204, {}, {}, {}}});
        server.on("POST " + kSessionPath + "/heartbeat", {Reply{204, {}, {}, {}}});
        server.on(kRevoke, {Reply{204, {}, {}, {}}});
        TemporaryFolder folder;
        auto client = make_linked_client(server, folder);
        REQUIRE(client->session_start(sample_state(), std::nullopt) == RCA_OK);
        REQUIRE(next_event(*client)->type == RCA_EVENT_SESSION_STARTED);
        if (unlink) {
            REQUIRE(client->unlink() == RCA_OK);
        }
        client.reset();

        // Heartbeats may come at any moment (5 ms apart at this time scale); what matters is that
        // the session ends before the token is revoked, with the token it still had.
        std::vector<rca::HttpRequest> requests;
        std::string routes;
        for (const rca::HttpRequest& request : server.requests()) {
            routes += FakeServer::route_of(request) + "; ";
            if (FakeServer::route_of(request).find("/heartbeat") == std::string::npos) {
                requests.push_back(request);
            }
        }
        CAPTURE(routes);
        REQUIRE(requests.size() == (unlink ? 3U : 2U));
        CHECK(FakeServer::route_of(requests[0]) == kSessions);
        CHECK(FakeServer::route_of(requests[1]) == "POST " + kSessionPath + "/end");
        CHECK(header(requests[1], "Authorization") == "Bearer rca_pt_session-token");
        if (unlink) {
            CHECK(FakeServer::route_of(requests[2]) == kRevoke);
        }
    }
}

// Unlocks ------------------------------------------------------------------------------------

namespace {

const std::string kUnlocks = "POST " + kSessionPath + "/unlocks";
constexpr const char* kOffline = "POST /api/sdk/v1/offline-sessions";

Reply unlock_reply(const std::string& name, const std::string& result, const std::string& mode) {
    return FakeServer::json(200, R"({"apiKeyName":")" + name + R"(","result":")" + result +
                                     R"(","mode":")" + mode + R"("})");
}

// A linked client whose session has started (heartbeats answered), ready for unlocks.
std::unique_ptr<rca::Client> started_client(FakeServer& server, const TemporaryFolder& folder,
                                            Captured* captured = nullptr) {
    server.on(kSessions, {FakeServer::json(201, kSessionStarted)});
    server.on("POST " + kSessionPath + "/heartbeat", {Reply{204, {}, {}, {}}});
    server.on("POST " + kSessionPath + "/end", {Reply{204, {}, {}, {}}});
    auto client = make_linked_client(server, folder, captured);
    REQUIRE(client->session_start(sample_state(), std::nullopt) == RCA_OK);
    REQUIRE(next_event_of(*client, RCA_EVENT_SESSION_STARTED).has_value());
    return client;
}

// The requests of one route, in order (heartbeats and others filtered out).
std::vector<rca::HttpRequest> requests_to(const FakeServer& server, const std::string& route) {
    std::vector<rca::HttpRequest> matching;
    for (const rca::HttpRequest& request : server.requests()) {
        if (FakeServer::route_of(request) == route) {
            matching.push_back(request);
        }
    }
    return matching;
}

// Every route except heartbeats, in order, for checking what was sent when.
std::vector<std::string> routes_without_heartbeats(const FakeServer& server) {
    std::vector<std::string> routes;
    for (const rca::HttpRequest& request : server.requests()) {
        const std::string route = FakeServer::route_of(request);
        if (route.find("/heartbeat") == std::string::npos) {
            routes.push_back(route + (request.method == "PATCH" ? " " + request.body : ""));
        }
    }
    return routes;
}

} // namespace

TEST_CASE("an unlock is sent with when it was earned, and its result updates the progress") {
    FakeServer server;
    server.on(kUnlocks, {unlock_reply("TEST_ONE", "unlocked", "hardcore")});
    TemporaryFolder folder;
    auto client = started_client(server, folder);

    REQUIRE(client->unlock("TEST_ONE") == RCA_OK);
    const std::optional<rca_event> result = next_event_of(*client, RCA_EVENT_UNLOCK_RESULT);
    REQUIRE(result.has_value());
    CHECK(std::string(result->data.unlock_result.api_key_name) == "TEST_ONE");
    CHECK(result->data.unlock_result.outcome == RCA_UNLOCK_OUTCOME_UNLOCKED);
    CHECK(result->data.unlock_result.state == RCA_UNLOCK_HARDCORE);
    CHECK(client->unlock_state_of("TEST_ONE") == RCA_UNLOCK_HARDCORE);

    const std::vector<rca::HttpRequest> sent = requests_to(server, kUnlocks);
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].body.rfind(R"({"apiKeyName":"TEST_ONE","earnedAt":")", 0) == 0);
    CHECK(sent[0].body.size() ==
          std::string(R"({"apiKeyName":"TEST_ONE","earnedAt":"2026-11-29T18:04:05Z"})").size());
    CHECK(header(sent[0], "Authorization") == "Bearer rca_pt_session-token");
    CHECK(server.all_signed_correctly());

    // Already hardcore: answered at once, without a request.
    REQUIRE(client->unlock("TEST_ONE") == RCA_OK);
    const std::optional<rca_event> again = next_event_of(*client, RCA_EVENT_UNLOCK_RESULT);
    REQUIRE(again.has_value());
    CHECK(again->data.unlock_result.outcome == RCA_UNLOCK_OUTCOME_ALREADY);
    CHECK(requests_to(server, kUnlocks).size() == 1);

    CHECK(client->unlock("NOT_IN_THE_SET") == RCA_ERROR_UNKNOWN_ACHIEVEMENT);
}

TEST_CASE("an unlock that earns a medal reports it right after its result") {
    FakeServer server;
    server.on(kUnlocks, {FakeServer::json(200, R"({"apiKeyName":"TEST_ONE","result":"unlocked",)"
                                               R"("mode":"hardcore","medal":"gold"})")});
    TemporaryFolder folder;
    auto client = started_client(server, folder);

    REQUIRE(client->unlock("TEST_ONE") == RCA_OK);
    REQUIRE(next_event_of(*client, RCA_EVENT_UNLOCK_RESULT).has_value());
    // Both come from the same answer, so nothing can come between them.
    const std::optional<rca_event> medal = next_event(*client);
    REQUIRE(medal.has_value());
    CHECK(medal->type == RCA_EVENT_MEDAL_EARNED);
    CHECK(std::string(medal->data.medal_earned.api_key_name) == "TEST_ONE");
    CHECK(medal->data.medal_earned.tier == RCA_MEDAL_GOLD);
}

TEST_CASE("an exception on the worker is logged, and the unlock is still delivered") {
    FakeServer server;
    server.on(kUnlocks,
              {FakeServer::exception(), unlock_reply("TEST_ONE", "unlocked", "hardcore")});
    TemporaryFolder folder;
    Captured captured;
    auto client = started_client(server, folder, &captured);

    REQUIRE(client->unlock("TEST_ONE") == RCA_OK);
    const std::optional<rca_event> result = next_event_of(*client, RCA_EVENT_UNLOCK_RESULT);
    REQUIRE(result.has_value());
    CHECK(result->data.unlock_result.outcome == RCA_UNLOCK_OUTCOME_UNLOCKED);
    CHECK(requests_to(server, kUnlocks).size() == 2);
    CAPTURE(captured.logs.size());
    CHECK(std::any_of(captured.logs.begin(), captured.logs.end(), [](const std::string& line) {
        return line == "internal error, continuing: the transport failed";
    }));
}

TEST_CASE("a softcore unlock is sent again in a hardcore session, to upgrade it") {
    FakeServer server;
    server.on(kUnlocks, {unlock_reply("TEST_TWO", "upgraded", "hardcore")});
    TemporaryFolder folder;
    auto client = started_client(server, folder);
    CHECK(client->unlock_state_of("TEST_TWO") == RCA_UNLOCK_SOFTCORE);
    REQUIRE(client->unlock("TEST_TWO") == RCA_OK);
    const std::optional<rca_event> result = next_event_of(*client, RCA_EVENT_UNLOCK_RESULT);
    REQUIRE(result.has_value());
    CHECK(result->data.unlock_result.outcome == RCA_UNLOCK_OUTCOME_UPGRADED);
    CHECK(client->unlock_state_of("TEST_TWO") == RCA_UNLOCK_HARDCORE);
}

TEST_CASE("unlocks and toggle changes reach the platform in the order they happened") {
    FakeServer server;
    server.on(kUnlocks, {unlock_reply("TEST_ONE", "unlocked", "hardcore"),
                         unlock_reply("TEST_TWO", "already", "softcore")});
    server.on("PATCH " + kSessionPath,
              {FakeServer::json(200, R"({"hardcore":false,"softcoreReasons":["assist_on"]})")});
    TemporaryFolder folder;
    auto client = started_client(server, folder);

    REQUIRE(client->unlock("TEST_ONE") == RCA_OK);
    REQUIRE(client->session_set_toggle("infinite_health", true) == RCA_OK);
    REQUIRE(client->session_set_toggle("infinite_health", false) == RCA_OK); // On and off again.
    REQUIRE(client->unlock("TEST_TWO") == RCA_OK);
    REQUIRE(wait_until([&] { return requests_to(server, kUnlocks).size() == 2; }));

    const std::vector<std::string> routes = routes_without_heartbeats(server);
    CAPTURE(routes.size());
    REQUIRE(routes.size() == 5);
    CHECK(routes[1] == kUnlocks);
    CHECK(routes[2].find(R"("infinite_health":true)") != std::string::npos);
    CHECK(routes[3].find(R"("infinite_health":false)") != std::string::npos);
    CHECK(routes[4] == kUnlocks);
    CHECK(requests_to(server, kUnlocks)[0].body.find("TEST_ONE") != std::string::npos);
    CHECK(requests_to(server, kUnlocks)[1].body.find("TEST_TWO") != std::string::npos);
}

TEST_CASE("unlocks wait through outages, keeping their order") {
    FakeServer server;
    Reply busy = FakeServer::problem(429, "");
    busy.headers.push_back({"Retry-After", "2"});
    server.on(kUnlocks,
              {FakeServer::failure(rca::TransportError::network), FakeServer::problem(503, ""),
               busy, unlock_reply("TEST_ONE", "unlocked", "hardcore"),
               unlock_reply("TEST_TWO", "upgraded", "hardcore")});
    TemporaryFolder folder;
    auto client = started_client(server, folder);
    REQUIRE(client->unlock("TEST_ONE") == RCA_OK);
    REQUIRE(client->unlock("TEST_TWO") == RCA_OK);

    std::vector<std::string> results;
    for (int i = 0; i < 2; ++i) {
        const std::optional<rca_event> result = next_event_of(*client, RCA_EVENT_UNLOCK_RESULT);
        REQUIRE(result.has_value());
        results.emplace_back(result->data.unlock_result.api_key_name);
    }
    CHECK(results == std::vector<std::string>{"TEST_ONE", "TEST_TWO"});
    const std::vector<rca::HttpRequest> sent = requests_to(server, kUnlocks);
    REQUIRE(sent.size() == 5);
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK(sent[i].body.find("TEST_ONE") != std::string::npos); // Retried until it went through.
    }
}

TEST_CASE("unlocks the platform refuses are reported, and the rest go on") {
    FakeServer server;
    server.on(kUnlocks, {FakeServer::problem(404, "unknown_achievement"),
                         unlock_reply("TEST_TWO", "upgraded", "hardcore")});
    TemporaryFolder folder;
    auto client = started_client(server, folder);
    REQUIRE(client->unlock("TEST_ONE") == RCA_OK);
    REQUIRE(client->unlock("TEST_TWO") == RCA_OK);
    const std::optional<rca_event> rejected = next_event_of(*client, RCA_EVENT_UNLOCK_REJECTED);
    REQUIRE(rejected.has_value());
    CHECK(std::string(rejected->data.unlock_rejected.api_key_name) == "TEST_ONE");
    CHECK(rejected->data.unlock_rejected.reason == RCA_UNLOCK_REJECTED_UNKNOWN_ACHIEVEMENT);
    REQUIRE(next_event_of(*client, RCA_EVENT_UNLOCK_RESULT).has_value());
}

TEST_CASE("an expired session's unlocks go out as an offline session, and a new one starts") {
    FakeServer server;
    server.on(kUnlocks, {FakeServer::problem(409, "session_expired")});
    server.on(
        kOffline,
        {FakeServer::json(
            200,
            R"({"unlocks":[{"apiKeyName":"TEST_ONE","result":"unlocked","mode":"softcore"}]})")});
    TemporaryFolder folder;
    auto client = started_client(server, folder);
    REQUIRE(client->unlock("TEST_ONE") == RCA_OK);

    const std::optional<rca_event> result = next_event_of(*client, RCA_EVENT_UNLOCK_RESULT);
    REQUIRE(result.has_value());
    CHECK(std::string(result->data.unlock_result.api_key_name) == "TEST_ONE");
    CHECK(result->data.unlock_result.state == RCA_UNLOCK_SOFTCORE);
    REQUIRE(wait_until([&] { return server.count(kSessions) == 2; })); // The first, a new one.

    const std::vector<rca::HttpRequest> offline = requests_to(server, kOffline);
    CAPTURE(routes_without_heartbeats(server).size());
    REQUIRE(offline.size() == 1);
    CHECK(offline[0].body.find(R"("apiKeyName":"TEST_ONE")") != std::string::npos);
    CHECK(offline[0].body.find(R"("startedAt":")") != std::string::npos);
    CHECK(header(offline[0], "Authorization") == "Bearer rca_pt_session-token");
    CHECK(requests_to(server, kUnlocks).size() == 1);
    CHECK(server.all_signed_correctly());
}

TEST_CASE("unlocks earned before the platform accepts the session go out as an offline session") {
    FakeServer server;
    // The first start waits (50 ms at this time scale), so the unlock is earned before any
    // session is accepted, however slow the machine.
    Reply busy = FakeServer::problem(503, "");
    busy.headers.push_back({"Retry-After", "50"});
    server.on(kSessions, {busy, FakeServer::json(201, kSessionStarted)});
    server.on("POST " + kSessionPath + "/heartbeat", {Reply{204, {}, {}, {}}});
    server.on(
        kOffline,
        {FakeServer::json(
            200, R"({"unlocks":[{"apiKeyName":"TEST_ONE","result":"unlocked","mode":"softcore",)"
                 R"("medal":"silver"}]})")});
    server.on(kUnlocks, {unlock_reply("TEST_TWO", "unlocked", "hardcore")});
    TemporaryFolder folder;
    auto client = make_linked_client(server, folder);
    REQUIRE(client->session_start(sample_state(), std::nullopt) == RCA_OK);
    REQUIRE(client->unlock("TEST_ONE") == RCA_OK);
    REQUIRE(next_event_of(*client, RCA_EVENT_SESSION_STARTED).has_value());
    const std::optional<rca_event> offline_result = next_event_of(*client, RCA_EVENT_UNLOCK_RESULT);
    REQUIRE(offline_result.has_value());
    CHECK(offline_result->data.unlock_result.state == RCA_UNLOCK_SOFTCORE);
    // The medal the offline batch earned follows the result of the unlock that carries it.
    const std::optional<rca_event> medal = next_event(*client);
    REQUIRE(medal.has_value());
    CHECK(medal->type == RCA_EVENT_MEDAL_EARNED);
    CHECK(std::string(medal->data.medal_earned.api_key_name) == "TEST_ONE");
    CHECK(medal->data.medal_earned.tier == RCA_MEDAL_SILVER);

    // Earned once the session is accepted: online, and it can be hardcore.
    REQUIRE(client->unlock("TEST_TWO") == RCA_OK);
    const std::optional<rca_event> online_result = next_event_of(*client, RCA_EVENT_UNLOCK_RESULT);
    REQUIRE(online_result.has_value());
    CHECK(online_result->data.unlock_result.state == RCA_UNLOCK_HARDCORE);

    const std::vector<rca::HttpRequest> offline = requests_to(server, kOffline);
    REQUIRE(offline.size() == 1);
    CHECK(offline[0].body.find(R"("apiKeyName":"TEST_ONE")") != std::string::npos);
    const std::vector<rca::HttpRequest> online = requests_to(server, kUnlocks);
    REQUIRE(online.size() == 1);
    CHECK(online[0].body.find(R"("apiKeyName":"TEST_TWO")") != std::string::npos);
}

TEST_CASE("unlocks earned while a session can't start go offline once the account can earn them") {
    FakeServer server;
    server.on(kSessions,
              {FakeServer::problem(403, "cannot_collect"), FakeServer::json(201, kSessionStarted)});
    server.on("POST " + kSessionPath + "/heartbeat", {Reply{204, {}, {}, {}}});
    server.on(
        kOffline,
        {FakeServer::json(
            200,
            R"({"unlocks":[{"apiKeyName":"TEST_ONE","result":"unlocked","mode":"softcore"}]})")});
    TemporaryFolder folder;
    auto client = make_linked_client(server, folder);

    REQUIRE(client->session_start(sample_state(), std::nullopt) == RCA_OK);
    REQUIRE(client->unlock("TEST_ONE") == RCA_OK);
    REQUIRE(next_event_of(*client, RCA_EVENT_SESSION_FAILED).has_value());
    CHECK(client->unlock("TEST_ONE") == RCA_ERROR_INVALID_STATE); // No session now.
    CHECK(server.count(kOffline) == 0); // It would be refused the same way: it waits.

    // The player confirms their email; the game starts again and the unlock goes out, softcore.
    REQUIRE(client->session_start(sample_state(), std::nullopt) == RCA_OK);
    const std::optional<rca_event> result = next_event_of(*client, RCA_EVENT_UNLOCK_RESULT);
    REQUIRE(result.has_value());
    CHECK(std::string(result->data.unlock_result.api_key_name) == "TEST_ONE");
    CHECK(result->data.unlock_result.state == RCA_UNLOCK_SOFTCORE);
    CHECK(server.count(kUnlocks) == 0);
}

TEST_CASE("ending the session, unlinking, or exiting sends waiting unlocks first") {
    for (const bool unlink : {true, false}) {
        CAPTURE(unlink);
        FakeServer server;
        server.on(kUnlocks, {unlock_reply("TEST_ONE", "unlocked", "hardcore")});
        server.on(kRevoke, {Reply{204, {}, {}, {}}});
        TemporaryFolder folder;
        auto client = started_client(server, folder);
        REQUIRE(client->unlock("TEST_ONE") == RCA_OK);
        if (unlink) {
            REQUIRE(client->unlink() == RCA_OK);
        }
        client.reset();

        std::vector<std::string> routes = routes_without_heartbeats(server);
        CAPTURE(routes.size());
        REQUIRE(routes.size() == (unlink ? 4U : 3U));
        CHECK(routes[1] == kUnlocks);
        CHECK(routes[2] == "POST " + kSessionPath + "/end");
        CHECK(header(requests_to(server, kUnlocks)[0], "Authorization") ==
              "Bearer rca_pt_session-token");
        if (unlink) {
            CHECK(routes[3] == kRevoke);
        }
    }
}

TEST_CASE("earnedAt uses the clock corrected from the server") {
    FakeServer server;
    Reply stale = FakeServer::problem(401, "stale_request");
    stale.headers.push_back({"Date", "Sun, 29 Nov 2037 18:00:00 GMT"});
    server.on(kSessions, {stale, FakeServer::json(201, kSessionStarted)});
    server.on(kUnlocks, {unlock_reply("TEST_ONE", "unlocked", "hardcore")});
    server.on("POST " + kSessionPath + "/heartbeat", {Reply{204, {}, {}, {}}});
    TemporaryFolder folder;
    auto client = make_linked_client(server, folder);
    REQUIRE(client->session_start(sample_state(), std::nullopt) == RCA_OK);
    REQUIRE(next_event_of(*client, RCA_EVENT_SESSION_STARTED).has_value());
    REQUIRE(client->unlock("TEST_ONE") == RCA_OK);
    REQUIRE(next_event_of(*client, RCA_EVENT_UNLOCK_RESULT).has_value());
    CHECK(requests_to(server, kUnlocks)[0].body.find(R"("earnedAt":"2037-11-29T)") !=
          std::string::npos);
}

TEST_CASE("unlocks need a session") {
    FakeServer server;
    TemporaryFolder folder;
    auto client = make_linked_client(server, folder);
    CHECK(client->unlock("TEST_ONE") == RCA_ERROR_INVALID_STATE);
}

// The unlock queue on disk ------------------------------------------------------------------

namespace {

bool logged(const Captured& captured, const std::string& text) {
    for (const std::string& line : captured.logs) {
        if (line.find(text) != std::string::npos) {
            return true;
        }
    }
    return false;
}

const Reply kOfflineOk = FakeServer::json(
    200, R"({"unlocks":[{"apiKeyName":"TEST_ONE","result":"unlocked","mode":"softcore"}]})");

} // namespace

TEST_CASE("unlocks still waiting when the game exits are sent to their session at the next run") {
    TemporaryFolder folder;
    {
        FakeServer offline;
        offline.on(kUnlocks, {FakeServer::failure(rca::TransportError::network)});
        auto client = started_client(offline, folder);
        REQUIRE(client->unlock("TEST_ONE") == RCA_OK);
        REQUIRE(wait_until([&] { return offline.count(kUnlocks) >= 1; }));
    }
    CHECK(fs::exists(folder.queue_file()));

    FakeServer online;
    online.on(kUnlocks, {unlock_reply("TEST_ONE", "unlocked", "hardcore")});
    auto client = make_linked_client(online, folder);
    const std::optional<rca_event> result = next_event_of(*client, RCA_EVENT_UNLOCK_RESULT);
    REQUIRE(result.has_value());
    CHECK(result->data.unlock_result.state == RCA_UNLOCK_HARDCORE); // Still its own session.
    const std::vector<rca::HttpRequest> sent = requests_to(online, kUnlocks);
    REQUIRE(sent.size() == 1);
    CHECK(header(sent[0], "Authorization") == "Bearer rca_pt_session-token");
    REQUIRE(wait_until([&] { return !fs::exists(folder.queue_file()); }));
}

TEST_CASE("a session the platform never accepted syncs as an offline session at the next run") {
    TemporaryFolder folder;
    {
        FakeServer unreachable;
        unreachable.on(kSessions, {FakeServer::failure(rca::TransportError::network)});
        auto client = make_linked_client(unreachable, folder);
        REQUIRE(client->session_start(sample_state(), std::nullopt) == RCA_OK);
        REQUIRE(client->unlock("TEST_ONE") == RCA_OK);
        REQUIRE(wait_until([&] { return fs::exists(folder.queue_file()); }));
    }

    FakeServer online;
    online.on(kOffline, {kOfflineOk});
    auto client = make_linked_client(online, folder);
    const std::optional<rca_event> result = next_event_of(*client, RCA_EVENT_UNLOCK_RESULT);
    REQUIRE(result.has_value());
    CHECK(result->data.unlock_result.state == RCA_UNLOCK_SOFTCORE);
    const std::vector<rca::HttpRequest> sent = requests_to(online, kOffline);
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].body.find(R"("apiKeyName":"TEST_ONE")") != std::string::npos);
    CHECK(sent[0].body.find(R"("infinite_health":false)") != std::string::npos);
    CHECK(online.all_signed_correctly());
}

TEST_CASE("an offline session is sent once, with the same session ID when retried") {
    TemporaryFolder folder;
    {
        FakeServer unreachable;
        unreachable.on(kSessions, {FakeServer::failure(rca::TransportError::network)});
        auto client = make_linked_client(unreachable, folder);
        REQUIRE(client->session_start(sample_state(), std::nullopt) == RCA_OK);
        REQUIRE(client->unlock("TEST_ONE") == RCA_OK);
        REQUIRE(wait_until([&] { return fs::exists(folder.queue_file()); }));
    }
    FakeServer flaky;
    flaky.on(kOffline, {FakeServer::problem(503, ""), kOfflineOk});
    auto client = make_linked_client(flaky, folder);
    REQUIRE(next_event_of(*client, RCA_EVENT_UNLOCK_RESULT).has_value());
    const std::vector<rca::HttpRequest> sent = requests_to(flaky, kOffline);
    REQUIRE(sent.size() == 2);
    const auto session_id = [](const std::string& body) {
        return body.substr(body.find(R"("sessionId":")"), 52);
    };
    CHECK(session_id(sent[0].body) == session_id(sent[1].body));
}

TEST_CASE("a recovered session the platform no longer takes goes out as an offline session") {
    TemporaryFolder folder;
    {
        FakeServer offline;
        offline.on(kUnlocks, {FakeServer::failure(rca::TransportError::network)});
        auto client = started_client(offline, folder);
        REQUIRE(client->unlock("TEST_ONE") == RCA_OK);
        REQUIRE(wait_until([&] { return offline.count(kUnlocks) >= 1; }));
    }
    FakeServer online;
    online.on(kUnlocks, {FakeServer::problem(409, "session_expired")});
    online.on(kOffline, {kOfflineOk});
    auto client = make_linked_client(online, folder);
    const std::optional<rca_event> result = next_event_of(*client, RCA_EVENT_UNLOCK_RESULT);
    REQUIRE(result.has_value());
    CHECK(result->data.unlock_result.state == RCA_UNLOCK_SOFTCORE);
    CHECK(requests_to(online, kOffline).size() == 1);
}

TEST_CASE("a revoked link discards what it earned instead of sending it with another link") {
    TemporaryFolder folder;
    FakeServer server;
    server.on(kUnlocks, {FakeServer::failure(rca::TransportError::network)});
    auto client = started_client(server, folder);
    REQUIRE(client->unlock("TEST_ONE") == RCA_OK);
    REQUIRE(wait_until([&] { return server.count(kUnlocks) >= 1; }));
    server.on("POST " + kSessionPath + "/heartbeat", {FakeServer::problem(401, "invalid_token")});
    REQUIRE(next_event_of(*client, RCA_EVENT_SIGNED_OUT).has_value());
    REQUIRE(wait_until([&] { return !fs::exists(folder.queue_file()); }));
    client.reset();
    CHECK_FALSE(fs::exists(folder.queue_file()));
    CHECK(server.count(kOffline) == 0);
}

TEST_CASE("unlinking tries to send what's waiting once, then discards the rest") {
    TemporaryFolder folder;
    Captured captured;
    FakeServer server;
    server.on(kUnlocks, {FakeServer::failure(rca::TransportError::network)});
    server.on(kRevoke, {Reply{204, {}, {}, {}}});
    server.on(kSessions, {FakeServer::json(201, kSessionStarted)});
    server.on("POST " + kSessionPath + "/heartbeat", {Reply{204, {}, {}, {}}});
    auto client = make_linked_client(server, folder, &captured);
    REQUIRE(client->session_start(sample_state(), std::nullopt) == RCA_OK);
    REQUIRE(next_event_of(*client, RCA_EVENT_SESSION_STARTED).has_value());
    REQUIRE(client->unlock("TEST_ONE") == RCA_OK);
    REQUIRE(wait_until([&] { return server.count(kUnlocks) >= 1; }));
    const int attempts_before = server.count(kUnlocks);
    REQUIRE(client->unlink() == RCA_OK);
    REQUIRE(wait_until([&] { return server.count(kRevoke) == 1; }));
    CHECK(wait_until([&] {
        drain_logs(*client);
        return logged(captured, "discarded");
    }));
    client.reset();
    CHECK(server.count(kUnlocks) > attempts_before);
    CHECK_FALSE(fs::exists(folder.queue_file()));
}

TEST_CASE("a damaged unlock queue is set aside and the client starts empty") {
    TemporaryFolder folder;
    FakeServer server;
    {
        auto first = make_linked_client(server, folder); // Creates the game's folder.
    }
    {
        std::ofstream out(folder.queue_file(), std::ios::binary);
        out << "RCAQ 1\n{\"clockOffset\":0}\n0000\n";
    }
    Captured captured;
    auto client = make_linked_client(server, folder, &captured);
    REQUIRE(wait_until([&] {
        drain_logs(*client);
        return logged(captured, "damaged");
    }));
    client.reset();
    CHECK(fs::exists(folder.queue_file().parent_path() / "unlock_queue.corrupt"));
    CHECK_FALSE(fs::exists(folder.queue_file()));
    CHECK(server.requests().empty());
}

TEST_CASE("a second copy of the game keeps its unlocks in memory") {
    TemporaryFolder folder;
    FakeServer server;
    auto first = make_linked_client(server, folder);
    REQUIRE(wait_until(
        [&] { return fs::exists(folder.queue_file().parent_path() / "unlock_queue.lock"); }));
    Captured captured;
    auto second = make_linked_client(server, folder, &captured);
    REQUIRE(wait_until([&] {
        drain_logs(*second);
        return logged(captured, "another copy of the game");
    }));
}

TEST_CASE("an offline session dated ahead of the server's clock is moved back to end now") {
    TemporaryFolder folder;
    FakeServer server;
    {
        auto first = make_linked_client(server, folder); // Creates the game's folder.
    }
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    rca::journal::OfflineSession ahead;
    ahead.session_id = "0193f2b7-1d3e-7a4c-8b6f-0e9d2c1a5b48";
    ahead.token = "rca_pt_session-token";
    ahead.game_version = "1.0-test";
    ahead.build_hash = std::string(64, 'a');
    ahead.started_at = now + 86400;
    ahead.ended_at = now + 86400 + 600;
    ahead.unlocks.push_back({"TEST_ONE", rca::protocol::format_rfc3339(now + 86400 + 300)});
    rca::journal::Contents contents;
    contents.offline.push_back(ahead);
    {
        std::ofstream out(folder.queue_file(), std::ios::binary);
        out << rca::journal::write(contents);
    }
    server.on(kOffline, {kOfflineOk});
    auto client = make_linked_client(server, folder);
    REQUIRE(next_event_of(*client, RCA_EVENT_UNLOCK_RESULT).has_value());
    const std::string body = requests_to(server, kOffline).at(0).body;
    const auto time_of = [&](const std::string& field) {
        const std::size_t at = body.find("\"" + field + "\":\"") + field.size() + 4;
        return rca::protocol::parse_rfc3339(body.substr(at, 20)).value_or(0);
    };
    const std::int64_t after = static_cast<std::int64_t>(std::time(nullptr));
    CHECK(time_of("endedAt") <= after);
    CHECK(time_of("endedAt") - time_of("startedAt") == 600);
    CHECK(time_of("endedAt") - time_of("earnedAt") == 300);
}
