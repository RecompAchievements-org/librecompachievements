#include "random.hpp"

#include "encoding.hpp"

#include <array>
#include <cstdint>

#ifdef _WIN32
#include <windows.h>
// windows.h must come first.
#include <bcrypt.h>
#elif defined(__APPLE__)
#include <cstdlib>
#elif defined(__linux__)
#include <cerrno>
#include <fcntl.h>
#include <sys/random.h>
#include <unistd.h>
#else
#error "librecompachievements: no secure random generator for this platform"
#endif

namespace rca {
namespace {

#ifdef __linux__
bool read_dev_urandom(std::uint8_t* bytes, std::size_t size) {
    const int file = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (file < 0) {
        return false;
    }
    while (size > 0) {
        const ssize_t count = read(file, bytes, size);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            close(file);
            return false;
        }
        bytes += count;
        size -= static_cast<std::size_t>(count);
    }
    close(file);
    return true;
}
#endif

} // namespace

bool random_bytes(void* data, std::size_t size) {
#ifdef _WIN32
    auto* bytes = static_cast<PUCHAR>(data);
    while (size > 0) {
        const ULONG chunk = size > 0xFFFFFFFFU ? 0xFFFFFFFFU : static_cast<ULONG>(size);
        if (!BCRYPT_SUCCESS(
                BCryptGenRandom(nullptr, bytes, chunk, BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
            return false;
        }
        bytes += chunk;
        size -= chunk;
    }
    return true;
#elif defined(__APPLE__)
    arc4random_buf(data, size);
    return true;
#else
    auto* bytes = static_cast<std::uint8_t*>(data);
    while (size > 0) {
        const ssize_t count = getrandom(bytes, size, 0);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count < 0 && errno == ENOSYS) {
            return read_dev_urandom(bytes, size);
        }
        if (count <= 0) {
            return false;
        }
        bytes += count;
        size -= static_cast<std::size_t>(count);
    }
    return true;
#endif
}

std::optional<std::string> random_nonce() {
    std::array<std::uint8_t, 16> bytes{};
    if (!random_bytes(bytes.data(), bytes.size())) {
        return std::nullopt;
    }
    return base64url_encode(bytes.data(), bytes.size());
}

std::optional<std::string> random_uuid_v4() {
    std::array<std::uint8_t, 16> bytes{};
    if (!random_bytes(bytes.data(), bytes.size())) {
        return std::nullopt;
    }
    bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0FU) | 0x40U); // version 4
    bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3FU) | 0x80U); // RFC 4122 variant

    const std::string hex = hex_encode(bytes.data(), bytes.size());
    return hex.substr(0, 8) + "-" + hex.substr(8, 4) + "-" + hex.substr(12, 4) + "-" +
           hex.substr(16, 4) + "-" + hex.substr(20);
}

} // namespace rca
