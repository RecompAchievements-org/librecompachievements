#include "storage.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#else
#include <cstdlib>
#endif

namespace rca::storage {
namespace {

namespace fs = std::filesystem;

constexpr const char* kFolderName = "RecompAchievements";
constexpr const char* kTokenFile = "player_token";
constexpr const char* kTemporaryTokenFile = "player_token.tmp";

// Paths are UTF-8 in the SDK; on Windows they become UTF-16 file names.
fs::path from_utf8(std::string_view text) {
    return fs::u8path(text.begin(), text.end());
}

#ifdef _WIN32
/** An environment variable as a path. Read in UTF-16, so folders with non-ASCII names (such as
 *  C:\Users\José) come out right, which getenv's legacy code page would not.
**/
std::optional<fs::path> environment_path(const wchar_t* name) {
    const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (size <= 1) {
        return std::nullopt;
    }
    std::wstring value(size, L'\0');
    const DWORD length = GetEnvironmentVariableW(name, value.data(), size);
    if (length == 0 || length >= size) {
        return std::nullopt;
    }
    value.resize(length);
    return fs::path(value);
}
#else
std::optional<fs::path> environment_path(const char* name) {
    const char* value = std::getenv(name); // NOLINT(concurrency-mt-unsafe): read-only use.
    if (value == nullptr || *value == '\0') {
        return std::nullopt;
    }
    return from_utf8(value);
}
#endif

fs::path game_folder(const std::string& data_folder, const std::string& game_id) {
    return from_utf8(data_folder) / from_utf8(game_id);
}

} // namespace

std::optional<std::string> data_folder(std::string_view configured) {
    if (!configured.empty()) {
        return std::string(configured);
    }
#ifdef _WIN32
    const std::optional<fs::path> base = environment_path(L"LOCALAPPDATA");
    if (!base) {
        return std::nullopt;
    }
    return (*base / kFolderName).u8string();
#elif defined(__APPLE__)
    const std::optional<fs::path> home = environment_path("HOME");
    if (!home) {
        return std::nullopt;
    }
    return (*home / "Library" / "Application Support" / kFolderName).u8string();
#else
    if (const std::optional<fs::path> data_home = environment_path("XDG_DATA_HOME")) {
        return (*data_home / kFolderName).u8string();
    }
    const std::optional<fs::path> home = environment_path("HOME");
    if (!home) {
        return std::nullopt;
    }
    return (*home / ".local" / "share" / kFolderName).u8string();
#endif
}

std::optional<std::string> load_token(const std::string& data_folder, const std::string& game_id) {
    const std::ifstream file(game_folder(data_folder, game_id) / kTokenFile, std::ios::binary);
    if (!file) {
        return std::nullopt;
    }
    std::ostringstream contents;
    contents << file.rdbuf();
    std::string token = contents.str();
    while (!token.empty() && (token.back() == '\n' || token.back() == '\r')) {
        token.pop_back();
    }
    if (token.empty()) {
        return std::nullopt;
    }
    return token;
}

bool save_token(const std::string& data_folder, const std::string& game_id,
                const std::string& token) {
    std::error_code error;
    const fs::path folder = game_folder(data_folder, game_id);
    fs::create_directories(folder, error);
    if (error) {
        return false;
    }
    fs::permissions(folder, fs::perms::owner_all, fs::perm_options::replace, error);

    const fs::path temporary = folder / kTemporaryTokenFile;
    {
        // Create it empty, restrict it to the user, and only then write the token.
        const std::ofstream create(temporary, std::ios::binary | std::ios::trunc);
        if (!create) {
            return false;
        }
    }
    fs::permissions(temporary, fs::perms::owner_read | fs::perms::owner_write,
                    fs::perm_options::replace, error);
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file << token;
        file.flush();
        if (!file) {
            fs::remove(temporary, error);
            return false;
        }
    }
    fs::rename(temporary, folder / kTokenFile, error);
    if (error) {
        fs::remove(temporary, error);
        return false;
    }
    return true;
}

void delete_token(const std::string& data_folder, const std::string& game_id) {
    std::error_code error;
    fs::remove(game_folder(data_folder, game_id) / kTokenFile, error);
}

} // namespace rca::storage
