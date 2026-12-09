#ifndef RCA_PROTOCOL_HPP
#define RCA_PROTOCOL_HPP

#include "transport/transport.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// Details of the SDK protocol (recompachievements-web's docs/sdk-protocol.md).
namespace rca::protocol {

inline constexpr std::string_view kDefaultApiBaseUrl = "https://api.recompachievements.org";
inline constexpr std::string_view kPathPrefix = "/api/sdk/v1";

// "windows", "linux", or "macos": the operating system this SDK build targets.
std::string_view platform_name();
// "x86_64", "arm64", or "unknown".
std::string_view architecture_name();

// The User-Agent the SDK sends: SDK version, platform and architecture, then game ID and version.
std::string user_agent(std::string_view game_id, std::string_view game_version);

// True for a UUID in its 8-4-4-4-12 hexadecimal form.
bool is_valid_game_id(std::string_view text);

// Unix seconds from an HTTP date (IMF-fixdate, e.g. "Sun, 29 Nov 2026 18:00:00 GMT").
std::optional<std::int64_t> parse_http_date(std::string_view text);

// An RFC 3339 UTC timestamp ("2026-11-29T18:04:05Z") for Unix seconds; no gmtime, no locale.
std::string format_rfc3339(std::int64_t unix_seconds);

// Unix seconds from a timestamp in exactly the form format_rfc3339 writes; nothing otherwise.
std::optional<std::int64_t> parse_rfc3339(std::string_view text);

// The problem `code` of an error response, or an empty string.
std::string problem_code(const HttpResponse& response);

// The Retry-After delay in seconds, if the response has one.
std::optional<std::chrono::seconds> retry_after(const HttpResponse& response);

} // namespace rca::protocol

#endif
