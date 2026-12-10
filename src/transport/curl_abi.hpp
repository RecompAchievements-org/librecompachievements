#ifndef RCA_TRANSPORT_CURL_ABI_HPP
#define RCA_TRANSPORT_CURL_ABI_HPP

/** The parts of libcurl's ABI the SDK uses, declared here so the SDK builds without curl's headers
 *  and loads libcurl at runtime. These numbers are part of libcurl's stable ABI (SONAME 4) and
 *  never change; tests/curl_abi_test.cpp checks them against <curl/curl.h> wherever it exists.
**/

#include <cstddef>
#include <cstdint>

namespace rca::curl {

struct Handle;
struct StringList;

using Code = int;
using Option = int;
using Info = int;
using OffT = std::int64_t;

inline constexpr long kGlobalDefault = 3; // CURL_GLOBAL_ALL

inline constexpr Code kOk = 0;
inline constexpr Code kOperationTimedOut = 28;

inline constexpr Option kOptionLong = 0;
inline constexpr Option kOptionObjectPoint = 10000;
inline constexpr Option kOptionFunctionPoint = 20000;
inline constexpr Option kOptionOffT = 30000;

inline constexpr Option kWriteData = kOptionObjectPoint + 1;
inline constexpr Option kUrl = kOptionObjectPoint + 2;
inline constexpr Option kWriteFunction = kOptionFunctionPoint + 11;
inline constexpr Option kPostFields = kOptionObjectPoint + 15;
inline constexpr Option kHttpHeader = kOptionObjectPoint + 23;
inline constexpr Option kHeaderData = kOptionObjectPoint + 29;
inline constexpr Option kSslVersion = kOptionLong + 32;
inline constexpr Option kCustomRequest = kOptionObjectPoint + 36;
inline constexpr Option kFollowLocation = kOptionLong + 52;
inline constexpr Option kSslVerifyPeer = kOptionLong + 64;
inline constexpr Option kHeaderFunction = kOptionFunctionPoint + 79;
inline constexpr Option kSslVerifyHost = kOptionLong + 81;
inline constexpr Option kNoSignal = kOptionLong + 99;
inline constexpr Option kPostFieldSizeLarge = kOptionOffT + 120;
inline constexpr Option kTimeoutMs = kOptionLong + 155;
inline constexpr Option kConnectTimeoutMs = kOptionLong + 156;
inline constexpr Option kNoProxy = kOptionObjectPoint + 177;
inline constexpr Option kProtocols = kOptionLong + 181;

inline constexpr long kProtocolsHttpAndHttps = 3; // CURLPROTO_HTTP | CURLPROTO_HTTPS
inline constexpr long kSslVersionTls12 = 6;       // CURL_SSLVERSION_TLSv1_2: TLS 1.2 or newer
inline constexpr long kSslVerifyHostName = 2;     // The certificate must name the host

inline constexpr Info kInfoLong = 0x200000;
inline constexpr Info kInfoResponseCode = kInfoLong + 2;

using GlobalInitFunction = Code (*)(long flags);
using EasyInitFunction = Handle* (*)();
using EasySetoptFunction = Code (*)(Handle* handle, Option option, ...);
using EasyPerformFunction = Code (*)(Handle* handle);
using EasyGetinfoFunction = Code (*)(Handle* handle, Info info, ...);
using EasyCleanupFunction = void (*)(Handle* handle);
using SlistAppendFunction = StringList* (*)(StringList* list, const char* text);
using SlistFreeAllFunction = void (*)(StringList* list);
using WriteCallback = std::size_t (*)(char* data, std::size_t size, std::size_t count,
                                      void* user_data);

} // namespace rca::curl

#endif
