#include "transport/transport.hpp"

#include <windows.h>
// windows.h must come first.
#include <winhttp.h>

#include <chrono>
#include <memory>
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

using Clock = std::chrono::steady_clock;

/** One request on the asynchronous WinHTTP session. Each step (send, receive, read) is started,
 *  then waited for until the request's deadline; WinHTTP's own timeouts aren't relied on.
 *  Closing the handle cancels whatever is pending, and the state is freed only after WinHTTP's
 *  last callback for the handle (HANDLE_CLOSING), so no callback can touch freed memory.
**/
class AsyncRequest {
  public:
    AsyncRequest(HINTERNET connection, const std::wstring& method, const std::wstring& path,
                 DWORD flags)
        : state_(std::make_unique<State>()) {
        state_->step_done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        state_->closed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (state_->step_done == nullptr || state_->closed == nullptr) {
            return;
        }
        handle_ = WinHttpOpenRequest(connection, method.c_str(), path.c_str(), nullptr,
                                     WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (handle_ == nullptr) {
            return;
        }
        auto context = reinterpret_cast<DWORD_PTR>(state_.get());
        if (WinHttpSetOption(handle_, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) &&
            WinHttpSetStatusCallback(handle_, &AsyncRequest::on_status,
                                     WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS |
                                         WINHTTP_CALLBACK_FLAG_HANDLES,
                                     0) != WINHTTP_INVALID_STATUS_CALLBACK) {
            callbacks_on_ = true;
        } else {
            WinHttpCloseHandle(handle_);
            handle_ = nullptr;
        }
    }

    AsyncRequest(const AsyncRequest&) = delete;
    AsyncRequest(AsyncRequest&&) = delete;
    AsyncRequest& operator=(const AsyncRequest&) = delete;
    AsyncRequest& operator=(AsyncRequest&&) = delete;

    ~AsyncRequest() {
        if (handle_ != nullptr) {
            WinHttpCloseHandle(handle_);
            if (callbacks_on_ &&
                WaitForSingleObject(state_->closed, kCloseWaitMs) != WAIT_OBJECT_0) {
                // WinHTTP never confirmed the close: keep the state alive for a late callback.
                static_cast<void>(state_.release());
                return;
            }
        }
        if (state_->step_done != nullptr) {
            CloseHandle(state_->step_done);
        }
        if (state_->closed != nullptr) {
            CloseHandle(state_->closed);
        }
    }

    [[nodiscard]] HINTERNET get() const {
        return handle_;
    }

    /** Waits for the step just started. `started` is what the WinHTTP call returned; a call that
     *  failed at once has nothing to wait for.
    **/
    TransportError wait(BOOL started, Clock::time_point deadline) {
        if (!started) {
            return error_from(GetLastError());
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
        const DWORD wait_ms = remaining.count() > 0 ? static_cast<DWORD>(remaining.count()) : 0;
        if (WaitForSingleObject(state_->step_done, wait_ms) != WAIT_OBJECT_0) {
            return TransportError::timeout;
        }
        return state_->error == 0 ? TransportError::none : error_from(state_->error);
    }

    // Bytes reported by the last DATA_AVAILABLE or READ_COMPLETE.
    [[nodiscard]] DWORD bytes() const {
        return state_->bytes;
    }

  private:
    static constexpr DWORD kCloseWaitMs = 10000;

    struct State {
        HANDLE step_done = nullptr;
        HANDLE closed = nullptr;
        DWORD error = 0;
        DWORD bytes = 0;
    };

    static TransportError error_from(DWORD error) {
        return error == ERROR_WINHTTP_TIMEOUT ? TransportError::timeout : TransportError::network;
    }

    static void CALLBACK on_status(HINTERNET /*handle*/, DWORD_PTR context, DWORD status,
                                   LPVOID info, DWORD info_length) {
        auto* state = reinterpret_cast<State*>(context);
        if (state == nullptr) {
            return;
        }
        switch (status) {
        case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
        case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
            SetEvent(state->step_done);
            break;
        case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:
            state->bytes = *static_cast<const DWORD*>(info);
            SetEvent(state->step_done);
            break;
        case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
            state->bytes = info_length;
            SetEvent(state->step_done);
            break;
        case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
            state->error = static_cast<const WINHTTP_ASYNC_RESULT*>(info)->dwError;
            SetEvent(state->step_done);
            break;
        case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
            SetEvent(state->closed);
            break;
        default:
            break;
        }
    }

    std::unique_ptr<State> state_;
    HINTERNET handle_ = nullptr;
    bool callbacks_on_ = false;
};

class WinHttpTransport final : public Transport {
  public:
    WinHttpTransport()
        : session_(WinHttpOpen(L"librecompachievements", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS,
                               WINHTTP_FLAG_ASYNC)) {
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
        AsyncRequest request_handle(connection.get(), widen(request.method), path, flags);
        const HINTERNET handle = request_handle.get();
        if (handle == nullptr) {
            return {TransportError::network, {}};
        }
        const Clock::time_point deadline = Clock::now() + request.timeout;

        DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(handle, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects));

        std::wstring headers;
        for (const HttpHeader& header : request.headers) {
            headers += widen(header.name) + L": " + widen(header.value) + L"\r\n";
        }
        if (!headers.empty() &&
            !WinHttpAddRequestHeaders(handle, headers.c_str(), static_cast<DWORD>(-1),
                                      WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
            return {TransportError::network, {}};
        }

        const auto body_size = static_cast<DWORD>(request.body.size());
        LPVOID body =
            body_size == 0 ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(request.body.data());
        TransportError error =
            request_handle.wait(WinHttpSendRequest(handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0, body,
                                                   body_size, body_size, 0),
                                deadline);
        if (error == TransportError::none) {
            error = request_handle.wait(WinHttpReceiveResponse(handle, nullptr), deadline);
        }
        if (error != TransportError::none) {
            return {error, {}};
        }

        TransportResult result;
        DWORD status = 0;
        DWORD status_size = sizeof(status);
        if (!WinHttpQueryHeaders(handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                                 WINHTTP_NO_HEADER_INDEX)) {
            return {TransportError::network, {}};
        }
        result.response.status = static_cast<int>(status);
        result.response.headers = read_headers(handle);

        for (;;) {
            error = request_handle.wait(WinHttpQueryDataAvailable(handle, nullptr), deadline);
            if (error != TransportError::none) {
                return {error, {}};
            }
            const DWORD available = request_handle.bytes();
            if (available == 0) {
                break;
            }
            const std::size_t offset = result.response.body.size();
            if (available > kMaxResponseBytes - offset) {
                return {TransportError::network, {}};
            }
            result.response.body.resize(offset + available);
            error = request_handle.wait(
                WinHttpReadData(handle, result.response.body.data() + offset, available, nullptr),
                deadline);
            if (error != TransportError::none) {
                return {error, {}};
            }
            result.response.body.resize(offset + request_handle.bytes());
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
