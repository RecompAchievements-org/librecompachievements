#ifndef RCA_RANDOM_HPP
#define RCA_RANDOM_HPP

#include <cstddef>
#include <optional>
#include <string>

namespace rca {

// Fills `data` from the operating system's secure random generator; false only if it fails.
bool random_bytes(void* data, std::size_t size);

// A request nonce: 16 random bytes in base64url (22 characters).
std::optional<std::string> random_nonce();

// A random UUID (version 4) in lowercase, e.g. for party and offline session IDs.
std::optional<std::string> random_uuid_v4();

} // namespace rca

#endif
