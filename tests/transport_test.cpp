#include "transport/transport.hpp"

#include <doctest/doctest.h>

#include <string>
#include <vector>

TEST_CASE("only HTTPS, or plain HTTP to this computer, is allowed") {
    CHECK(rca::is_allowed_url("https://api.recompachievements.org/api/sdk/v1/sessions"));
    CHECK(rca::is_allowed_url("HTTPS://api.recompachievements.org"));
    CHECK(rca::is_allowed_url("https://example.com:8443/x?y=1"));
    CHECK(rca::is_allowed_url("http://localhost:5080/api/sdk/v1/link/start"));
    CHECK(rca::is_allowed_url("http://127.0.0.1:41234/"));
    CHECK(rca::is_allowed_url("http://[::1]:8080/"));
    CHECK(rca::is_allowed_url("http://LOCALHOST"));

    CHECK_FALSE(rca::is_allowed_url("http://example.com/"));
    CHECK_FALSE(rca::is_allowed_url("http://api.recompachievements.org/"));
    CHECK_FALSE(rca::is_allowed_url("http://localhost.example.com/"));
    CHECK_FALSE(rca::is_allowed_url("http://127.0.0.1.example.com/"));
    CHECK_FALSE(rca::is_allowed_url("http://localhost@example.com/"));
    CHECK_FALSE(rca::is_allowed_url("https://user@example.com/"));
    CHECK_FALSE(rca::is_allowed_url("ftp://example.com/"));
    CHECK_FALSE(rca::is_allowed_url("https://"));
    CHECK_FALSE(rca::is_allowed_url("https://:443/"));
    CHECK_FALSE(rca::is_allowed_url("http://[::1/"));
    CHECK_FALSE(rca::is_allowed_url(""));
    CHECK_FALSE(rca::is_allowed_url("https://example.com/a b"));
    CHECK_FALSE(rca::is_allowed_url("https://example.com/\r\nX-Injected: 1"));
    CHECK_FALSE(rca::is_allowed_url("http://localhost/\x7f"));
}

TEST_CASE("response headers are found without regard to case") {
    rca::HttpResponse response;
    response.headers = {{"Date", "Sun, 29 Nov 2026 18:00:00 GMT"}, {"retry-after", "7"}};
    CHECK(response.header("date") == "Sun, 29 Nov 2026 18:00:00 GMT");
    CHECK(response.header("Retry-After") == "7");
    CHECK_FALSE(response.header("Content-Type").has_value());
}

namespace {

struct FakeTransport {
    rca_result result = RCA_OK;
    std::string method;
    std::string url;
    std::vector<std::string> headers;
    std::string body;
    unsigned int timeout_ms = 0;
    int freed = 0;
    std::string large_body; // Answered instead of kResponseBody when set.
};

const rca_http_header kResponseHeaders[] = {{"Date", "Sun, 29 Nov 2026 18:00:00 GMT"}};
const char kResponseBody[] = R"({"ok":true})";

rca_result fake_send(void* user_data, const rca_http_request* request,
                     rca_http_response* response) {
    auto* fake = static_cast<FakeTransport*>(user_data);
    fake->method = request->method;
    fake->url = request->url;
    for (std::size_t i = 0; i < request->header_count; ++i) {
        fake->headers.push_back(std::string(request->headers[i].name) + ": " +
                                request->headers[i].value);
    }
    fake->body.assign(reinterpret_cast<const char*>(request->body), request->body_size);
    fake->timeout_ms = request->timeout_ms;
    if (fake->result != RCA_OK) {
        return fake->result;
    }
    response->status = 201;
    response->headers = kResponseHeaders;
    response->header_count = 1;
    if (fake->large_body.empty()) {
        response->body = reinterpret_cast<const unsigned char*>(kResponseBody);
        response->body_size = sizeof(kResponseBody) - 1;
    } else {
        response->body = reinterpret_cast<const unsigned char*>(fake->large_body.data());
        response->body_size = fake->large_body.size();
    }
    return RCA_OK;
}

void fake_free(void* user_data, rca_http_response* /*response*/) {
    ++static_cast<FakeTransport*>(user_data)->freed;
}

rca::HttpRequest sample_request() {
    rca::HttpRequest request;
    request.method = "POST";
    request.url = "https://api.recompachievements.org/api/sdk/v1/link/start";
    request.headers = {{"Content-Type", "application/json"}, {"X-RCA-Nonce", "abc"}};
    request.body = R"({"deviceName":"Steam Deck"})";
    request.timeout = std::chrono::milliseconds(1500);
    return request;
}

} // namespace

TEST_CASE("a custom transport gets the request and its response is copied back") {
    FakeTransport fake;
    const rca_transport transport{sizeof(rca_transport), &fake, fake_send, fake_free};
    const auto adapter = rca::make_custom_transport(transport);

    const rca::TransportResult result = adapter->send(sample_request());
    REQUIRE(result.ok());
    CHECK(fake.method == "POST");
    CHECK(fake.url == "https://api.recompachievements.org/api/sdk/v1/link/start");
    CHECK(fake.headers ==
          std::vector<std::string>{"Content-Type: application/json", "X-RCA-Nonce: abc"});
    CHECK(fake.body == R"({"deviceName":"Steam Deck"})");
    CHECK(fake.timeout_ms == 1500);
    CHECK(result.response.status == 201);
    CHECK(result.response.header("date") == "Sun, 29 Nov 2026 18:00:00 GMT");
    CHECK(result.response.body == R"({"ok":true})");
    CHECK(fake.freed == 1);
}

TEST_CASE("custom transport failures map to transport errors and nothing is freed") {
    FakeTransport fake;
    const rca_transport transport{sizeof(rca_transport), &fake, fake_send, fake_free};
    const auto adapter = rca::make_custom_transport(transport);

    fake.result = RCA_ERROR_TIMEOUT;
    CHECK(adapter->send(sample_request()).error == rca::TransportError::timeout);
    fake.result = RCA_ERROR_NETWORK;
    CHECK(adapter->send(sample_request()).error == rca::TransportError::network);
    fake.result = RCA_ERROR_OUT_OF_MEMORY;
    CHECK(adapter->send(sample_request()).error == rca::TransportError::out_of_memory);
    CHECK(fake.freed == 0);
}

TEST_CASE("a custom transport's response over the size limit is a network error, still freed") {
    FakeTransport fake;
    const rca_transport transport{sizeof(rca_transport), &fake, fake_send, fake_free};
    const auto adapter = rca::make_custom_transport(transport);

    fake.large_body.assign(rca::kMaxResponseBytes, 'x');
    const rca::TransportResult largest = adapter->send(sample_request());
    REQUIRE(largest.ok());
    CHECK(largest.response.body.size() == rca::kMaxResponseBytes);

    fake.large_body.push_back('x');
    CHECK(adapter->send(sample_request()).error == rca::TransportError::network);
    CHECK(fake.freed == 2);
}

TEST_CASE("a custom transport is never handed a URL the SDK doesn't allow") {
    FakeTransport fake;
    const rca_transport transport{sizeof(rca_transport), &fake, fake_send, fake_free};
    const auto adapter = rca::make_custom_transport(transport);

    rca::HttpRequest request = sample_request();
    request.url = "http://api.recompachievements.org/api/sdk/v1/link/start";
    CHECK(adapter->send(request).error == rca::TransportError::invalid_url);
    CHECK(fake.url.empty());
}

TEST_CASE("the built-in transport refuses disallowed URLs before sending anything") {
    const auto transport = rca::make_builtin_transport();
    rca::HttpRequest request = sample_request();
    request.url = "http://example.com/";
    const rca::TransportError error = transport->send(request).error;
    CHECK((error == rca::TransportError::invalid_url || error == rca::TransportError::unsupported));
}

TEST_CASE("every result has a description") {
    for (const rca_result result :
         {RCA_OK, RCA_ERROR_INVALID_ARGUMENT, RCA_ERROR_OUT_OF_MEMORY, RCA_ERROR_NETWORK,
          RCA_ERROR_TIMEOUT, RCA_ERROR_UNSUPPORTED, RCA_ERROR_INVALID_STATE}) {
        CHECK(std::string(rca_result_string(result)) != "unknown result");
    }
    CHECK(std::string(rca_result_string(static_cast<rca_result>(999))) == "unknown result");
    CHECK(std::string(rca_result_string(RCA_RESULT_MAX_ENUM)) == "unknown result");
    static_assert(sizeof(rca_result) == 4, "rca_result must stay 32 bits wide");
}
