#include "storage.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace rca::storage {
namespace {

namespace fs = std::filesystem;

constexpr const char* kFolderName = "RecompAchievements";
constexpr const char* kTokenFile = "player_token";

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

// The game's folder, created if needed and restricted to the current user.
std::optional<fs::path> ensure_game_folder(const std::string& data_folder,
                                           const std::string& game_id) {
    std::error_code error;
    fs::path folder = game_folder(data_folder, game_id);
    fs::create_directories(folder, error);
    if (error) {
        return std::nullopt;
    }
    fs::permissions(folder, fs::perms::owner_all, fs::perm_options::replace, error);
    return folder;
}

#ifdef _WIN32
// Writes the whole file and flushes it to the disk before returning.
bool write_durably(const fs::path& path, std::string_view contents) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    bool ok = true;
    std::size_t written = 0;
    while (ok && written < contents.size()) {
        const DWORD chunk =
            static_cast<DWORD>(std::min<std::size_t>(contents.size() - written, 1U << 30U));
        DWORD done = 0;
        ok = WriteFile(file, contents.data() + written, chunk, &done, nullptr) != FALSE;
        written += done;
    }
    ok = ok && FlushFileBuffers(file) != FALSE;
    CloseHandle(file);
    return ok;
}

bool replace_file(const fs::path& from, const fs::path& to) {
    return MoveFileExW(from.c_str(), to.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
}
#else
int full_sync(int descriptor) {
#ifdef __APPLE__
    // On macOS fsync only reaches the drive's cache; F_FULLFSYNC asks the drive to write it out.
    if (fcntl(descriptor, F_FULLFSYNC) == 0) {
        return 0;
    }
#endif
    return fsync(descriptor);
}

bool write_durably(const fs::path& path, std::string_view contents) {
    const int file =
        open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, S_IRUSR | S_IWUSR);
    if (file < 0) {
        return false;
    }
    bool ok = fchmod(file, S_IRUSR | S_IWUSR) == 0;
    std::size_t written = 0;
    while (ok && written < contents.size()) {
        const ssize_t done = write(file, contents.data() + written, contents.size() - written);
        if (done < 0 && errno == EINTR) {
            continue;
        }
        ok = done > 0;
        written += ok ? static_cast<std::size_t>(done) : 0;
    }
    ok = ok && full_sync(file) == 0;
    ok = close(file) == 0 && ok;
    return ok;
}

bool replace_file(const fs::path& from, const fs::path& to) {
    if (std::rename(from.c_str(), to.c_str()) != 0) {
        return false;
    }
    // The rename itself is only durable once the folder is flushed too.
    const int folder = open(to.parent_path().c_str(), O_RDONLY | O_CLOEXEC);
    if (folder >= 0) {
        full_sync(folder);
        close(folder);
    }
    return true;
}
#endif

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

bool write_file_atomically(const std::string& data_folder, const std::string& game_id,
                           std::string_view name, std::string_view contents) {
    const std::optional<fs::path> folder = ensure_game_folder(data_folder, game_id);
    if (!folder) {
        return false;
    }
    const fs::path target = *folder / from_utf8(name);
    fs::path temporary = target;
    temporary += ".tmp";
    if (!write_durably(temporary, contents) || !replace_file(temporary, target)) {
        std::error_code error;
        fs::remove(temporary, error);
        return false;
    }
    return true;
}

std::optional<std::string> read_file(const std::string& data_folder, const std::string& game_id,
                                     std::string_view name) {
    const std::ifstream file(game_folder(data_folder, game_id) / from_utf8(name), std::ios::binary);
    if (!file) {
        return std::nullopt;
    }
    std::ostringstream contents;
    contents << file.rdbuf();
    return contents.str();
}

void remove_file(const std::string& data_folder, const std::string& game_id,
                 std::string_view name) {
    std::error_code error;
    fs::remove(game_folder(data_folder, game_id) / from_utf8(name), error);
}

bool rename_file(const std::string& data_folder, const std::string& game_id, std::string_view from,
                 std::string_view to) {
    const fs::path folder = game_folder(data_folder, game_id);
    return replace_file(folder / from_utf8(from), folder / from_utf8(to));
}

std::optional<FileLock> FileLock::acquire(const std::string& data_folder,
                                          const std::string& game_id, std::string_view name) {
    const std::optional<fs::path> folder = ensure_game_folder(data_folder, game_id);
    if (!folder) {
        return std::nullopt;
    }
    const fs::path path = *folder / from_utf8(name);
#ifdef _WIN32
    // Opened without sharing: a second open fails until this handle closes.
    HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    return FileLock(handle);
#else
    const int descriptor = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, S_IRUSR | S_IWUSR);
    if (descriptor < 0) {
        return std::nullopt;
    }
    // flock belongs to this open file, so even a second lock in the same process is refused.
    if (flock(descriptor, LOCK_EX | LOCK_NB) != 0) {
        close(descriptor);
        return std::nullopt;
    }
    return FileLock(descriptor);
#endif
}

#ifdef _WIN32
FileLock::FileLock(FileLock&& other) noexcept : handle_(other.handle_) {
    other.handle_ = nullptr;
}

FileLock& FileLock::operator=(FileLock&& other) noexcept {
    if (this != &other) {
        if (handle_ != nullptr) {
            CloseHandle(handle_);
        }
        handle_ = other.handle_;
        other.handle_ = nullptr;
    }
    return *this;
}

FileLock::~FileLock() {
    if (handle_ != nullptr) {
        CloseHandle(handle_);
    }
}
#else
FileLock::FileLock(FileLock&& other) noexcept : descriptor_(other.descriptor_) {
    other.descriptor_ = -1;
}

FileLock& FileLock::operator=(FileLock&& other) noexcept {
    if (this != &other) {
        if (descriptor_ >= 0) {
            close(descriptor_);
        }
        descriptor_ = other.descriptor_;
        other.descriptor_ = -1;
    }
    return *this;
}

FileLock::~FileLock() {
    if (descriptor_ >= 0) {
        close(descriptor_); // Closing releases the lock.
    }
}
#endif

std::optional<std::string> load_token(const std::string& data_folder, const std::string& game_id) {
    std::optional<std::string> token = read_file(data_folder, game_id, kTokenFile);
    if (!token) {
        return std::nullopt;
    }
    while (!token->empty() && (token->back() == '\n' || token->back() == '\r')) {
        token->pop_back();
    }
    if (token->empty()) {
        return std::nullopt;
    }
    return token;
}

bool save_token(const std::string& data_folder, const std::string& game_id,
                const std::string& token) {
    return write_file_atomically(data_folder, game_id, kTokenFile, token);
}

void delete_token(const std::string& data_folder, const std::string& game_id) {
    std::error_code error;
    fs::remove(game_folder(data_folder, game_id) / kTokenFile, error);
}

} // namespace rca::storage
