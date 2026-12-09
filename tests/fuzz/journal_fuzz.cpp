/** libFuzzer target for the unlock queue reader, which reads a file from the player's disk.
 *  Any input must be read or refused without a crash, and whatever is read must be written
 *  back to a file that reads the same way. An input that doesn't start like a queue file is
 *  wrapped in a valid header and checksum, so the fuzzer also reaches the field checks that a
 *  random checksum would hide.
**/

#include "crypto/sha256.hpp"
#include "encoding.hpp"
#include "journal.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace {

std::string as_queue_file(std::string_view body) {
    const rca::Sha256Digest digest = rca::sha256(body);
    std::string text = "RCAQ 1\n";
    text.append(body).append("\n").append(rca::hex_encode(digest.data(), digest.size()));
    text.append("\n");
    return text;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view input(reinterpret_cast<const char*>(data), size);
    const std::string text =
        input.rfind("RCAQ", 0) == 0 ? std::string(input) : as_queue_file(input);
    const std::optional<rca::journal::Contents> contents = rca::journal::read(text);
    if (!contents) {
        return 0;
    }
    const std::string written = rca::journal::write(*contents);
    const std::optional<rca::journal::Contents> again = rca::journal::read(written);
    if (!again || rca::journal::write(*again) != written) {
        std::abort(); // What the SDK wrote doesn't read back the same.
    }
    return 0;
}
