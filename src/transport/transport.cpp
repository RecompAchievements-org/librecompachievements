#include "transport/transport.hpp"

#include <algorithm>
#include <array>

namespace rca {
namespace {

char to_lower_ascii(char character) {
    return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a')
                                                : character;
}

bool starts_with_ignoring_case(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() &&
           equals_ignoring_case(text.substr(0, prefix.size()), prefix);
}

// The host part of an authority ("host", "host:port", "[v6]:port"), or nothing if malformed.
std::optional<std::string_view> host_of(std::string_view authority) {
    if (authority.empty() || authority.find('@') != std::string_view::npos) {
        return std::nullopt;
    }
    if (authority.front() == '[') {
        const std::size_t end = authority.find(']');
        if (end == std::string_view::npos) {
            return std::nullopt;
        }
        const std::string_view rest = authority.substr(end + 1);
        if (!rest.empty() && rest.front() != ':') {
            return std::nullopt;
        }
        return authority.substr(0, end + 1);
    }
    const std::string_view host = authority.substr(0, authority.find(':'));
    if (host.empty()) {
        return std::nullopt;
    }
    return host;
}

class CustomTransport final : public Transport {
  public:
    explicit CustomTransport(const rca_transport& transport) : transport_(transport) {}

    TransportResult send(const HttpRequest& request) override {
        if (!is_allowed_url(request.url)) {
            return {TransportError::invalid_url, {}};
        }

        std::vector<rca_http_header> headers;
        headers.reserve(request.headers.size());
        for (const HttpHeader& header : request.headers) {
            headers.push_back({header.name.c_str(), header.value.c_str()});
        }

        rca_http_request c_request{};
        c_request.method = request.method.c_str();
        c_request.url = request.url.c_str();
        c_request.headers = headers.data();
        c_request.header_count = headers.size();
        c_request.body = reinterpret_cast<const unsigned char*>(request.body.data());
        c_request.body_size = request.body.size();
        c_request.timeout_ms = static_cast<unsigned int>(request.timeout.count());

        rca_http_response c_response{};
        const rca_result result = transport_.send(transport_.user_data, &c_request, &c_response);
        if (result != RCA_OK) {
            switch (result) {
            case RCA_ERROR_TIMEOUT:
                return {TransportError::timeout, {}};
            case RCA_ERROR_OUT_OF_MEMORY:
                return {TransportError::out_of_memory, {}};
            default:
                return {TransportError::network, {}};
            }
        }

        TransportResult converted;
        if (c_response.body_size > kMaxResponseBytes) {
            converted.error = TransportError::network;
        } else {
            converted.response.status = c_response.status;
            for (std::size_t i = 0; i < c_response.header_count; ++i) {
                const rca_http_header& header = c_response.headers[i];
                if (header.name != nullptr && header.value != nullptr) {
                    converted.response.headers.push_back({header.name, header.value});
                }
            }
            if (c_response.body != nullptr) {
                converted.response.body.assign(reinterpret_cast<const char*>(c_response.body),
                                               c_response.body_size);
            }
        }
        if (transport_.free_response != nullptr) {
            transport_.free_response(transport_.user_data, &c_response);
        }
        return converted;
    }

  private:
    const rca_transport& transport_;
};

} // namespace

bool equals_ignoring_case(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return to_lower_ascii(x) == to_lower_ascii(y);
           });
}

std::optional<std::string_view> HttpResponse::header(std::string_view name) const {
    for (const HttpHeader& candidate : headers) {
        if (equals_ignoring_case(candidate.name, name)) {
            return std::string_view(candidate.value);
        }
    }
    return std::nullopt;
}

bool is_allowed_url(std::string_view url) {
    constexpr std::string_view kHttps = "https://";
    constexpr std::string_view kHttp = "http://";
    if (std::any_of(url.begin(), url.end(), [](char character) {
            const auto byte = static_cast<unsigned char>(character);
            return byte <= 0x20 || byte == 0x7F; // Spaces and control characters, e.g. line breaks.
        })) {
        return false;
    }
    const bool https = starts_with_ignoring_case(url, kHttps);
    if (!https && !starts_with_ignoring_case(url, kHttp)) {
        return false;
    }

    const std::string_view rest = url.substr(https ? kHttps.size() : kHttp.size());
    const std::string_view authority = rest.substr(0, rest.find_first_of("/?#"));
    const std::optional<std::string_view> host = host_of(authority);
    if (!host) {
        return false;
    }
    if (https) {
        return true;
    }
    constexpr std::array<std::string_view, 3> kLoopbackHosts = {"localhost", "127.0.0.1", "[::1]"};
    return std::any_of(
        kLoopbackHosts.begin(), kLoopbackHosts.end(),
        [&](std::string_view loopback) { return equals_ignoring_case(*host, loopback); });
}

std::unique_ptr<Transport> make_custom_transport(const rca_transport& transport) {
    return std::make_unique<CustomTransport>(transport);
}

} // namespace rca
