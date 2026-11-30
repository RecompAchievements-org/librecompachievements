#include "transport/transport.hpp"

#include <windows.h>
// windows.h must come first.
#include <winhttp.h>

#include <string>
#include <utility>

namespace rca {
namespace {

std::wstring widen(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int size =
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), size);
    return wide;
}

std::string narrow(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    std::string narrowed(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), narrowed.data(),
                        size, nullptr, nullptr);
    return narrowed;
}

class Handle {
  public:
    explicit Handle(HINTERNET handle) : handle_(handle) {}
    Handle(const Handle&) = delete;
    Handle(Handle&&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle& operator=(Handle&&) = delete;
    ~Handle() {
        if (handle_ != nullptr) {
            WinHttpCloseHandle(handle_);
        }
    }

    [[nodiscard]] HINTERNET get() const {
        return handle_;
    }

  private:
    HINTERNET handle_;
};

TransportError last_error() {
    return GetLastError() == ERROR_WINHTTP_TIMEOUT ? TransportError::timeout
                                                   : TransportError::network;
}

std::wstring_view trim(std::wstring_view text) {
    const std::size_t first = text.find_first_not_of(L" \t");
    if (first == std::wstring_view::npos) {
        return {};
    }
    const std::size_t last = text.find_last_not_of(L" \t");
    return text.substr(first, last - first + 1);
}

std::vector<HttpHeader> read_headers(HINTERNET request) {
    DWORD size = 0;
    WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                        WINHTTP_NO_OUTPUT_BUFFER, &size, WINHTTP_NO_HEADER_INDEX);
    std::wstring raw(size / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                             raw.data(), &size, WINHTTP_NO_HEADER_INDEX)) {
        return {};
    }
    raw.resize(size / sizeof(wchar_t));

    std::vector<HttpHeader> headers;
    std::wstring_view rest(raw);
    while (!rest.empty()) {
        const std::size_t end = rest.find(L"\r\n");
        const std::wstring_view line = rest.substr(0, end);
        rest = end == std::wstring_view::npos ? std::wstring_view() : rest.substr(end + 2);
        const std::size_t colon = line.find(L':');
        if (colon != std::wstring_view::npos) { // The status line has none.
            headers.push_back(
                {narrow(trim(line.substr(0, colon))), narrow(trim(line.substr(colon + 1)))});
        }
    }
    return headers;
}

class WinHttpTransport final : public Transport {
  public:
    WinHttpTransport()
        : session_(WinHttpOpen(L"librecompachievements", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)) {
        if (session_.get() == nullptr) {
            return;
        }
        // TLS 1.2 or newer; older Windows versions that don't know TLS 1.3 get TLS 1.2 only.
        DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
        DWORD with_tls13 = protocols | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
        if (!WinHttpSetOption(session_.get(), WINHTTP_OPTION_SECURE_PROTOCOLS, &with_tls13,
                              sizeof(with_tls13)))
#endif
        {
            WinHttpSetOption(session_.get(), WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols,
                             sizeof(protocols));
        }
    }

    [[nodiscard]] bool available() const {
        return session_.get() != nullptr;
    }

    TransportResult send(const HttpRequest& request) override {
        if (!is_allowed_url(request.url)) {
            return {TransportError::invalid_url, {}};
        }

        const std::wstring url = widen(request.url);
        URL_COMPONENTS parts{};
        parts.dwStructSize = sizeof(parts);
        parts.dwSchemeLength = static_cast<DWORD>(-1);
        parts.dwHostNameLength = static_cast<DWORD>(-1);
        parts.dwUrlPathLength = static_cast<DWORD>(-1);
        parts.dwExtraInfoLength = static_cast<DWORD>(-1);
        if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts)) {
            return {TransportError::invalid_url, {}};
        }
        const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
        std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
        path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
        if (path.empty()) {
            path = L"/";
        }

        const Handle connection(WinHttpConnect(session_.get(), host.c_str(), parts.nPort, 0));
        if (connection.get() == nullptr) {
            return {TransportError::network, {}};
        }
        const DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
        const std::wstring method = widen(request.method);
        const Handle handle(WinHttpOpenRequest(connection.get(), method.c_str(), path.c_str(),
                                               nullptr, WINHTTP_NO_REFERER,
                                               WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
        if (handle.get() == nullptr) {
            return {TransportError::network, {}};
        }

        const int timeout_ms = static_cast<int>(request.timeout.count());
        WinHttpSetTimeouts(handle.get(), timeout_ms, timeout_ms, timeout_ms, timeout_ms);
        // Waiting for the response headers has its own timeout, 90 seconds unless set.
        DWORD response_timeout_ms = static_cast<DWORD>(timeout_ms);
        WinHttpSetOption(handle.get(), WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT,
                         &response_timeout_ms, sizeof(response_timeout_ms));
        DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(handle.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirects,
                         sizeof(redirects));

        std::wstring headers;
        for (const HttpHeader& header : request.headers) {
            headers += widen(header.name) + L": " + widen(header.value) + L"\r\n";
        }
        if (!headers.empty() &&
            !WinHttpAddRequestHeaders(handle.get(), headers.c_str(), static_cast<DWORD>(-1),
                                      WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
            return {TransportError::network, {}};
        }

        const auto body_size = static_cast<DWORD>(request.body.size());
        LPVOID body =
            body_size == 0 ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(request.body.data());
        if (!WinHttpSendRequest(handle.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, body, body_size,
                                body_size, 0) ||
            !WinHttpReceiveResponse(handle.get(), nullptr)) {
            return {last_error(), {}};
        }

        TransportResult result;
        DWORD status = 0;
        DWORD status_size = sizeof(status);
        if (!WinHttpQueryHeaders(
                handle.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX)) {
            return {TransportError::network, {}};
        }
        result.response.status = static_cast<int>(status);
        result.response.headers = read_headers(handle.get());

        for (;;) {
            DWORD available = 0;
            if (!WinHttpQueryDataAvailable(handle.get(), &available)) {
                return {last_error(), {}};
            }
            if (available == 0) {
                break;
            }
            const std::size_t offset = result.response.body.size();
            result.response.body.resize(offset + available);
            DWORD read = 0;
            if (!WinHttpReadData(handle.get(), result.response.body.data() + offset, available,
                                 &read)) {
                return {last_error(), {}};
            }
            result.response.body.resize(offset + read);
        }
        return result;
    }

  private:
    Handle session_;
};

class UnavailableTransport final : public Transport {
  public:
    TransportResult send(const HttpRequest& /*request*/) override {
        return {TransportError::unsupported, {}};
    }
};

} // namespace

std::unique_ptr<Transport> make_builtin_transport() {
    auto transport = std::make_unique<WinHttpTransport>();
    if (!transport->available()) {
        return std::make_unique<UnavailableTransport>();
    }
    return transport;
}

} // namespace rca
