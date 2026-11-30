#ifndef RCA_ENCODING_HPP
#define RCA_ENCODING_HPP

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace rca {

// Base64url (RFC 4648 section 5) without padding, as the SDK protocol uses it.
std::string base64url_encode(const void* data, std::size_t size);
std::string base64url_encode(std::string_view data);

/** Decodes base64url without padding. Returns nothing for any other input: padding, characters
 *  outside the alphabet, an impossible length, or non-zero leftover bits.
**/
std::optional<std::string> base64url_decode(std::string_view text);

// Lowercase hexadecimal.
std::string hex_encode(const void* data, std::size_t size);

} // namespace rca

#endif
