#ifndef RCA_TRANSPORT_TRANSPORT_HPP
#define RCA_TRANSPORT_TRANSPORT_HPP

#include "rca/transport.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rca {

struct HttpHeader {
    std::string name;
    std::string value;
};

struct HttpRequest {
    std::string method;
    std::string url;
    std::vector<HttpHeader> headers;
    std::string body;
    std::chrono::milliseconds timeout{30000};
};

struct HttpResponse {
    int status = 0;
    std::vector<HttpHeader> headers;
    std::string body;

    // The first header with this name, compared without case, as HTTP requires.
    [[nodiscard]] std::optional<std::string_view> header(std::string_view name) const;
};

enum class TransportError : std::uint8_t {
    none,
    invalid_url, // Not HTTPS, and not plain HTTP to this computer
    network,     // No response: DNS, connection, TLS, a broken transfer, or one too large
    timeout,
    unsupported, // No HTTP stack available (e.g. libcurl missing)
    out_of_memory,
};

/** The largest response body a transport accepts; a larger one fails as a network error, so a
 *  misbehaving server can't use up the game's memory. The platform's answers are far smaller.
**/
constexpr std::size_t kMaxResponseBytes = std::size_t{4} * 1024 * 1024;

struct TransportResult {
    TransportError error = TransportError::none;
    HttpResponse response;

    [[nodiscard]] bool ok() const {
        return error == TransportError::none;
    }
};

class Transport {
  public:
    Transport() = default;
    Transport(const Transport&) = delete;
    Transport(Transport&&) = delete;
    Transport& operator=(const Transport&) = delete;
    Transport& operator=(Transport&&) = delete;
    virtual ~Transport() = default;

    // Sends one request and blocks until it finishes. Never follows redirects.
    virtual TransportResult send(const HttpRequest& request) = 0;
};

/** True for the only URLs the SDK sends to: https:// to any host, and plain http:// only to this
 *  computer (localhost, 127.0.0.1, [::1]) for development and tests.
**/
bool is_allowed_url(std::string_view url);

// The operating system's HTTP stack: WinHTTP on Windows, the system libcurl elsewhere.
std::unique_ptr<Transport> make_builtin_transport();

// Wraps a transport supplied by the game through rca_transport. `transport` must outlive it.
std::unique_ptr<Transport> make_custom_transport(const rca_transport& transport);

// Case-insensitive ASCII comparison, for header names.
bool equals_ignoring_case(std::string_view a, std::string_view b);

} // namespace rca

#endif
