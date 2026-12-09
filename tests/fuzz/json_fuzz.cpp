/** libFuzzer target for the JSON reader, which reads every response from the network.
 *  Any input must parse or be refused without a crash, and whatever parses must serialize to
 *  JSON that the reader accepts again.
**/

#include "json.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    const std::optional<rca::json::Value> value = rca::json::parse(text);
    if (!value) {
        return 0;
    }
    const std::string written = rca::json::serialize(*value);
    if (!rca::json::parse(written)) {
        std::abort(); // The SDK wrote JSON its own reader refuses.
    }
    return 0;
}
