/** Sends real requests through the built-in transport (WinHTTP or libcurl) to the mock server in
 *  tools/mock-server, which CTest starts and names in RCA_MOCK_SERVER_URL.
**/
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "random.hpp"
#include "signing.hpp"
#include "transport/transport.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <string>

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
