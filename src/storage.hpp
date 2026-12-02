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
