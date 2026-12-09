#include "protocol.hpp"

#include "json.hpp"
#include "rca/version.h"

#include <array>
#include <cctype>
#include <cstdio>

namespace rca::protocol {
namespace {

bool is_hex(char character) {
    return std::isxdigit(static_cast<unsigned char>(character)) != 0;
}

std::optional<int> parse_digits(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    int value = 0;
    for (const char character : text) {
        if (character < '0' || character > '9') {
            return std::nullopt;
        }
        value = (value * 10) + (character - '0');
    }
    return value;
}

// Days since 1970-01-01 for a civil date (Howard Hinnant's days_from_civil).
std::int64_t days_from_civil(std::int64_t year, int month, int day) {
    year -= month <= 2 ? 1 : 0;
    const std::int64_t era = (year >= 0 ? year : year - 399) / 400;
    const std::int64_t year_of_era = year - (era * 400);
    const std::int64_t day_of_year = (((153 * (month + (month > 2 ? -3 : 9))) + 2) / 5) + day - 1;
    const std::int64_t day_of_era =
        (year_of_era * 365) + (year_of_era / 4) - (year_of_era / 100) + day_of_year;
    return (era * 146097) + day_of_era - 719468;
}

} // namespace

std::string_view platform_name() {
#ifdef _WIN32
    return "windows";
#elif defined(__APPLE__)
    return "macos";
#else
    return "linux";
#endif
}

std::string_view architecture_name() {
#if defined(__x86_64__) || defined(_M_X64)
    return "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    return "arm64";
#else
    return "unknown";
#endif
}

std::string user_agent(std::string_view game_id, std::string_view game_version) {
    std::string agent = "librecompachievements/";
    agent.append(RCA_VERSION_STRING).append(" (");
    agent.append(platform_name()).append("; ").append(architecture_name()).append(") ");
    agent.append(game_id).append("/").append(game_version.empty() ? "unknown" : game_version);
    return agent;
}

bool is_valid_game_id(std::string_view text) {
    if (text.size() != 36) {
        return false;
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
        const bool dash_position = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash_position ? text[i] != '-' : !is_hex(text[i])) {
            return false;
        }
    }
    return true;
}

std::optional<std::int64_t> parse_http_date(std::string_view text) {
    // "Sun, 29 Nov 2026 18:00:00 GMT"
    if (text.size() != 29 || text.substr(3, 2) != ", " || text.substr(25) != " GMT") {
        return std::nullopt;
    }
    constexpr std::array<std::string_view, 12> kMonths = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };
    int month = 0;
    for (std::size_t i = 0; i < kMonths.size(); ++i) {
        if (text.substr(8, 3) == kMonths[i]) {
            month = static_cast<int>(i) + 1;
        }
    }
    const std::optional<int> day = parse_digits(text.substr(5, 2));
    const std::optional<int> year = parse_digits(text.substr(12, 4));
    const std::optional<int> hour = parse_digits(text.substr(17, 2));
    const std::optional<int> minute = parse_digits(text.substr(20, 2));
    const std::optional<int> second = parse_digits(text.substr(23, 2));
    if (month == 0 || !day || !year || !hour || !minute || !second || text[7] != ' ' ||
        text[11] != ' ' || text[16] != ' ' || text[19] != ':' || text[22] != ':' || *day < 1 ||
        *day > 31 || *hour > 23 || *minute > 59 || *second > 60) {
        return std::nullopt;
    }
    return (days_from_civil(*year, month, *day) * 86400) + (std::int64_t{*hour} * 3600) +
           (std::int64_t{*minute} * 60) + *second;
}

std::optional<std::int64_t> parse_rfc3339(std::string_view text) {
    // "2026-11-29T18:04:05Z", exactly as format_rfc3339 writes it.
    if (text.size() != 20 || text[4] != '-' || text[7] != '-' || text[10] != 'T' ||
        text[13] != ':' || text[16] != ':' || text[19] != 'Z') {
        return std::nullopt;
    }
    const std::optional<int> year = parse_digits(text.substr(0, 4));
    const std::optional<int> month = parse_digits(text.substr(5, 2));
    const std::optional<int> day = parse_digits(text.substr(8, 2));
    const std::optional<int> hour = parse_digits(text.substr(11, 2));
    const std::optional<int> minute = parse_digits(text.substr(14, 2));
    const std::optional<int> second = parse_digits(text.substr(17, 2));
    if (!year || !month || !day || !hour || !minute || !second || *month < 1 || *month > 12 ||
        *day < 1 || *day > 31 || *hour > 23 || *minute > 59 || *second > 60) {
        return std::nullopt;
    }
    return (days_from_civil(*year, *month, *day) * 86400) + (std::int64_t{*hour} * 3600) +
           (std::int64_t{*minute} * 60) + *second;
}

std::string format_rfc3339(std::int64_t unix_seconds) {
    // Howard Hinnant's civil_from_days, the inverse of days_from_civil.
    std::int64_t days = unix_seconds / 86400;
    std::int64_t seconds_of_day = unix_seconds % 86400;
    if (seconds_of_day < 0) {
        seconds_of_day += 86400;
        --days;
    }
    days += 719468;
    const std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const std::int64_t day_of_era = days - (era * 146097);
    const std::int64_t year_of_era =
        (day_of_era - (day_of_era / 1460) + (day_of_era / 36524) - (day_of_era / 146096)) / 365;
    const std::int64_t day_of_year =
        day_of_era - ((365 * year_of_era) + (year_of_era / 4) - (year_of_era / 100));
    const std::int64_t month_index = ((5 * day_of_year) + 2) / 153;
    const std::int64_t day = day_of_year - (((153 * month_index) + 2) / 5) + 1;
    const std::int64_t month = month_index < 10 ? month_index + 3 : month_index - 9;
    const std::int64_t year = (year_of_era + (era * 400)) + (month <= 2 ? 1 : 0);

    std::array<char, 32> text{};
    std::snprintf(text.data(), text.size(), "%04lld-%02lld-%02lldT%02lld:%02lld:%02lldZ",
                  static_cast<long long>(year), static_cast<long long>(month),
                  static_cast<long long>(day), static_cast<long long>(seconds_of_day / 3600),
                  static_cast<long long>((seconds_of_day % 3600) / 60),
                  static_cast<long long>(seconds_of_day % 60));
    return text.data();
}

std::string problem_code(const HttpResponse& response) {
    const std::optional<json::Value> body = json::parse(response.body);
    if (!body) {
        return {};
    }
    const json::Value* code = body->find("code");
    const std::string* text = code != nullptr ? code->as_string() : nullptr;
    return text != nullptr ? *text : std::string();
}

std::optional<std::chrono::seconds> retry_after(const HttpResponse& response) {
    const std::optional<std::string_view> header = response.header("Retry-After");
    if (!header || header->size() > 6) {
        return std::nullopt;
    }
    const std::optional<int> seconds = parse_digits(*header);
    return seconds ? std::optional<std::chrono::seconds>(*seconds) : std::nullopt;
}

} // namespace rca::protocol
