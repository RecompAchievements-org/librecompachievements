#ifndef RCA_STORAGE_HPP
#define RCA_STORAGE_HPP

#include <optional>
#include <string>
#include <string_view>

// The SDK's files on disk: one folder per game inside the data folder.
namespace rca::storage {

/** The per-user data folder: `configured` when given, else the operating system's default
 *  (see rca_config.data_dir). Nothing when no default can be found (no HOME, no LOCALAPPDATA).
**/
std::optional<std::string> data_folder(std::string_view configured);

/** Writes `contents` to the file `name` in the game's folder so that, even if the process or the
 *  computer stops midway, the file holds either its old or its new contents: a temporary file is
 *  written, flushed to the disk, and renamed over it. Readable only by the current user. False when
 *  it couldn't be written.
**/
bool write_file_atomically(const std::string& data_folder, const std::string& game_id,
                           std::string_view name, std::string_view contents);

// The contents of the file `name` in the game's folder; nothing when it doesn't exist.
std::optional<std::string> read_file(const std::string& data_folder, const std::string& game_id,
                                     std::string_view name);

// Deletes the file `name` in the game's folder, if it exists.
void remove_file(const std::string& data_folder, const std::string& game_id, std::string_view name);

// Renames the file `from` in the game's folder to `to`, replacing any older `to`.
bool rename_file(const std::string& data_folder, const std::string& game_id, std::string_view from,
                 std::string_view to);

/** An exclusive lock on the file `name` in the game's folder, held until it's destroyed. Another
 *  process (a second copy of the game) or another lock in this one can't take it meanwhile.
**/
class FileLock {
  public:
    // Nothing when another holder has it or the file can't be opened.
    static std::optional<FileLock> acquire(const std::string& data_folder,
                                           const std::string& game_id, std::string_view name);
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
    FileLock(FileLock&& other) noexcept;
    FileLock& operator=(FileLock&& other) noexcept;
    ~FileLock();

  private:
#ifdef _WIN32
    explicit FileLock(void* handle) : handle_(handle) {}
    void* handle_ = nullptr;
#else
    explicit FileLock(int descriptor) : descriptor_(descriptor) {}
    int descriptor_ = -1;
#endif
};

// Reads the player token saved for `game_id`; nothing when there is none.
std::optional<std::string> load_token(const std::string& data_folder, const std::string& game_id);

/** Saves the player token for `game_id`, readable only by the current user, replacing any older
 *  one atomically. False when it couldn't be written.
**/
bool save_token(const std::string& data_folder, const std::string& game_id,
                const std::string& token);

// Deletes the saved token, if any.
void delete_token(const std::string& data_folder, const std::string& game_id);

} // namespace rca::storage

#endif
