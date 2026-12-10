#include "transport/curl_abi.hpp"
#include "transport/transport.hpp"

#include <dlfcn.h>

#include <array>
#include <cstddef>
#include <mutex>
#include <new>
#include <string>
#include <utility>

namespace rca {
namespace {

#ifdef __APPLE__
constexpr std::array<const char*, 2> kLibraryNames = {
    "/usr/lib/libcurl.4.dylib",
    "libcurl.4.dylib",
};
#else
constexpr std::array<const char*, 2> kLibraryNames = {
    "libcurl.so.4",
    "libcurl-gnutls.so.4",
};
#endif

struct CurlApi {
    curl::EasyInitFunction easy_init = nullptr;
    curl::EasySetoptFunction easy_setopt = nullptr;
    curl::EasyPerformFunction easy_perform = nullptr;
    curl::EasyGetinfoFunction easy_getinfo = nullptr;
    curl::EasyCleanupFunction easy_cleanup = nullptr;
    curl::SlistAppendFunction slist_append = nullptr;
    curl::SlistFreeAllFunction slist_free_all = nullptr;
};

template <typename Function> bool load_symbol(void* library, const char* name, Function& out) {
    // dlsym returns an object pointer; POSIX guarantees it converts to a function pointer.
    out = reinterpret_cast<Function>(dlsym(library, name));
    return out != nullptr;
}

/** Loads libcurl once per process and keeps it loaded. Returns nullptr when no libcurl is
 *  installed; the SDK then has no transport and the game runs without achievements.
**/
const CurlApi* load_curl() {
    static std::once_flag once;
    static CurlApi api;
    static bool loaded = false;
    std::call_once(once, [] {
        for (const char* name : kLibraryNames) {
            void* library = dlopen(name, RTLD_NOW | RTLD_LOCAL);
            if (library == nullptr) {
                continue;
            }
            curl::GlobalInitFunction global_init = nullptr;
            const bool complete = load_symbol(library, "curl_global_init", global_init) &&
                                  load_symbol(library, "curl_easy_init", api.easy_init) &&
                                  load_symbol(library, "curl_easy_setopt", api.easy_setopt) &&
                                  load_symbol(library, "curl_easy_perform", api.easy_perform) &&
                                  load_symbol(library, "curl_easy_getinfo", api.easy_getinfo) &&
                                  load_symbol(library, "curl_easy_cleanup", api.easy_cleanup) &&
                                  load_symbol(library, "curl_slist_append", api.slist_append) &&
                                  load_symbol(library, "curl_slist_free_all", api.slist_free_all);
            if (complete && global_init(curl::kGlobalDefault) == curl::kOk) {
                loaded = true;
                return;
            }
            dlclose(library);
            api = CurlApi{};
        }
    });
    return loaded ? &api : nullptr;
}

struct Transfer {
    HttpResponse response;
    bool out_of_memory = false;
};

// NOLINTNEXTLINE(misc-const-correctness): the signature must match curl's callback type.
std::size_t write_body(char* data, std::size_t size, std::size_t count, void* user_data) {
    auto* transfer = static_cast<Transfer*>(user_data);
    if (size * count > kMaxResponseBytes - transfer->response.body.size()) {
        return 0; // Too large: stops the transfer, which then fails as a network error.
    }
    try {
        transfer->response.body.append(data, size * count);
    } catch (const std::bad_alloc&) {
        transfer->out_of_memory = true;
        return 0; // Stops the transfer.
    }
    return size * count;
}

std::string_view trim(std::string_view text) {
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return {};
    }
    const std::size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

// NOLINTNEXTLINE(misc-const-correctness): the signature must match curl's callback type.
std::size_t write_header(char* data, std::size_t size, std::size_t count, void* user_data) {
    auto* transfer = static_cast<Transfer*>(user_data);
    const std::string_view line(data, size * count);
    try {
        if (line.substr(0, 5) == "HTTP/") {
            transfer->response.headers.clear(); // A new response, e.g. after 100 Continue.
        } else if (const std::size_t colon = line.find(':'); colon != std::string_view::npos) {
            transfer->response.headers.push_back({
                std::string(trim(line.substr(0, colon))),
                std::string(trim(line.substr(colon + 1))),
            });
        }
    } catch (const std::bad_alloc&) {
        transfer->out_of_memory = true;
        return 0;
    }
    return size * count;
}

class CurlTransport final : public Transport {
  public:
    explicit CurlTransport(const CurlApi& api) : api_(api) {}

    TransportResult send(const HttpRequest& request) override {
        if (!is_allowed_url(request.url)) {
            return {TransportError::invalid_url, {}};
        }
        curl::Handle* handle = api_.easy_init();
        if (handle == nullptr) {
            return {TransportError::out_of_memory, {}};
        }

        curl::StringList* headers = nullptr;
        bool has_content_type = false;
        for (const HttpHeader& header : request.headers) {
            has_content_type =
                has_content_type || equals_ignoring_case(header.name, "Content-Type");
            headers = api_.slist_append(headers, (header.name + ": " + header.value).c_str());
        }
        // No "Expect: 100-continue" round trip, and no form content type curl would add itself.
        headers = api_.slist_append(headers, "Expect:");
        if (!has_content_type) {
            headers = api_.slist_append(headers, "Content-Type:");
        }

        Transfer transfer;
        const long timeout_ms = static_cast<long>(request.timeout.count());
        api_.easy_setopt(handle, curl::kUrl, request.url.c_str());
        api_.easy_setopt(handle, curl::kHttpHeader, headers);
        api_.easy_setopt(handle, curl::kNoSignal, 1L);
        api_.easy_setopt(handle, curl::kFollowLocation, 0L);
        api_.easy_setopt(handle, curl::kProtocols, curl::kProtocolsHttpAndHttps);
        api_.easy_setopt(handle, curl::kSslVersion, curl::kSslVersionTls12);
        // libcurl's defaults already check certificates; set them anyway, never relying on a build.
        api_.easy_setopt(handle, curl::kSslVerifyPeer, 1L);
        api_.easy_setopt(handle, curl::kSslVerifyHost, curl::kSslVerifyHostName);
        api_.easy_setopt(handle, curl::kTimeoutMs, timeout_ms);
        api_.easy_setopt(handle, curl::kConnectTimeoutMs, timeout_ms);
        api_.easy_setopt(handle, curl::kNoProxy, "localhost,127.0.0.1,::1");
        api_.easy_setopt(handle, curl::kWriteFunction,
                         static_cast<curl::WriteCallback>(write_body));
        api_.easy_setopt(handle, curl::kWriteData, &transfer);
        api_.easy_setopt(handle, curl::kHeaderFunction,
                         static_cast<curl::WriteCallback>(write_header));
        api_.easy_setopt(handle, curl::kHeaderData, &transfer);
        if (request.method != "GET" && request.method != "POST") {
            api_.easy_setopt(handle, curl::kCustomRequest, request.method.c_str());
        }
        if (request.method == "POST" || !request.body.empty()) {
            api_.easy_setopt(handle, curl::kPostFields, request.body.data());
            api_.easy_setopt(handle, curl::kPostFieldSizeLarge,
                             static_cast<curl::OffT>(request.body.size()));
        }

        const curl::Code code = api_.easy_perform(handle);
        long status = 0;
        api_.easy_getinfo(handle, curl::kInfoResponseCode, &status);
        api_.easy_cleanup(handle);
        api_.slist_free_all(headers);

        if (transfer.out_of_memory) {
            return {TransportError::out_of_memory, {}};
        }
        if (code == curl::kOperationTimedOut) {
            return {TransportError::timeout, {}};
        }
        if (code != curl::kOk || status == 0) {
            return {TransportError::network, {}};
        }
        transfer.response.status = static_cast<int>(status);
        return {TransportError::none, std::move(transfer.response)};
    }

  private:
    const CurlApi& api_;
};

class UnavailableTransport final : public Transport {
  public:
    TransportResult send(const HttpRequest& /*request*/) override {
        return {TransportError::unsupported, {}};
    }
};

} // namespace

std::unique_ptr<Transport> make_builtin_transport() {
    if (const CurlApi* api = load_curl()) {
        return std::make_unique<CurlTransport>(*api);
    }
    return std::make_unique<UnavailableTransport>();
}

} // namespace rca
