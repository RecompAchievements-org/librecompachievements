#ifndef RCA_BUILD_HASH_HPP
#define RCA_BUILD_HASH_HPP

#include <optional>
#include <string>

namespace rca {

// The running process's executable as a UTF-8 path; nothing if the system won't say.
std::optional<std::string> current_executable_path();

/** The lowercase hex SHA-256 of a file, read in 64 KiB pieces so large executables don't need
 *  memory of their size. Nothing if the file can't be read.
**/
std::optional<std::string> file_sha256(const std::string& path);

} // namespace rca

#endif
