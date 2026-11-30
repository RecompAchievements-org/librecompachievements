#include "client.hpp"
#include "protocol.hpp"
#include "rca/rca.h"
#include "rca/transport.h"
#include "storage.hpp"

#include <cstddef>
#include <cstring>
#include <memory>
#include <new>
#include <string>

// The C API: thin wrappers that validate arguments and call rca::Client.
struct rca_client {
    std::unique_ptr<rca::Client> client;
};

namespace {

/** True when `config` is large enough to contain `field`: games built against an older, smaller
 *  rca_config leave newer fields out, and they read as zero.
**/
template <typename Field> bool has_field(const rca_config* config, const Field* field) {
    const auto offset = static_cast<std::size_t>(reinterpret_cast<const char*>(field) -
                                                 reinterpret_cast<const char*>(config));
    // NOLINTNEXTLINE(bugprone-sizeof-expression): the field's own size, even when it's a pointer.
    return offset + sizeof(Field) <= config->struct_size;
}

template <typename Field>
Field field_or(const rca_config* config, const Field& field, Field fallback) {
    return has_field(config, &field) ? field : fallback;
}

void log_to(const rca_config* config, rca_log_level level, const char* message) {
    const auto log = field_or<rca_log_callback>(config, config->log, nullptr);
    if (log != nullptr && level >= field_or(config, config->log_level, RCA_LOG_INFO)) {
        log(field_or<void*>(config, config->log_user_data, nullptr), level, message);
    }
}

rca_result invalid(const rca_config* config, const char* message) {
    log_to(config, RCA_LOG_ERROR, message);
    return RCA_ERROR_INVALID_ARGUMENT;
}

} // namespace

extern "C" const char* rca_version(void) {
    return RCA_VERSION_STRING;
}

extern "C" const char* rca_result_string(rca_result result) {
    switch (result) {
    case RCA_OK:
        return "success";
    case RCA_ERROR_INVALID_ARGUMENT:
        return "invalid argument";
    case RCA_ERROR_OUT_OF_MEMORY:
        return "out of memory";
    case RCA_ERROR_NETWORK:
        return "network error";
    case RCA_ERROR_TIMEOUT:
        return "timed out";
    case RCA_ERROR_UNSUPPORTED:
        return "not supported on this system";
    case RCA_ERROR_INVALID_STATE:
        return "not possible in the current state";
    case RCA_RESULT_MAX_ENUM:
        break;
    }
    return "unknown result";
}

extern "C" void rca_config_init(rca_config* config) {
    if (config == nullptr) {
        return;
    }
    std::memset(config, 0, sizeof(*config));
    config->struct_size = sizeof(*config);
    config->log_level = RCA_LOG_INFO;
}

extern "C" rca_result rca_client_create(const rca_config* config, rca_client** out_client) {
    if (out_client == nullptr) {
        return RCA_ERROR_INVALID_ARGUMENT;
    }
    *out_client = nullptr;
    if (config == nullptr || config->struct_size < offsetof(rca_config, game_version)) {
        return RCA_ERROR_INVALID_ARGUMENT;
    }
    if (config->game_id == nullptr || !rca::protocol::is_valid_game_id(config->game_id)) {
        return invalid(config, "rca_config.game_id must be the game's ID (a UUID)");
    }
    std::optional<rca::GameKey> key =
        config->game_key != nullptr ? rca::GameKey::parse(config->game_key) : std::nullopt;
    if (!key) {
        return invalid(config, "rca_config.game_key must be the game's key (rca_gk_...)");
    }
    const auto* base_url = field_or<const char*>(config, config->api_base_url, nullptr);
    std::string api_base_url =
        base_url != nullptr ? base_url : std::string(rca::protocol::kDefaultApiBaseUrl);
    while (!api_base_url.empty() && api_base_url.back() == '/') {
        api_base_url.pop_back();
    }
    if (!rca::is_allowed_url(api_base_url + "/")) {
        return invalid(config, "rca_config.api_base_url must use https:// (or http:// to this "
                               "computer)");
    }

    try {
        const auto* version = field_or<const char*>(config, config->game_version, nullptr);
        const auto* data_dir = field_or<const char*>(config, config->data_dir, nullptr);
        const auto* custom = field_or<const rca_transport*>(config, config->transport, nullptr);
        if (custom != nullptr &&
            (custom->struct_size < sizeof(rca_transport) || custom->send == nullptr)) {
            return invalid(config, "rca_config.transport must have struct_size and send set");
        }

        rca::ClientSettings settings{
            config->game_id,
            std::move(*key),
            version != nullptr ? version : "",
            std::move(api_base_url),
            rca::storage::data_folder(data_dir != nullptr ? data_dir : ""),
            field_or<rca_log_callback>(config, config->log, nullptr),
            field_or<void*>(config, config->log_user_data, nullptr),
            field_or(config, config->log_level, RCA_LOG_INFO),
            custom != nullptr ? rca::make_custom_transport(*custom) : rca::make_builtin_transport(),
            1.0,
        };

        auto handle = std::make_unique<rca_client>();
        handle->client = std::make_unique<rca::Client>(std::move(settings));
        *out_client = handle.release();
        return RCA_OK;
    } catch (const std::bad_alloc&) {
        return RCA_ERROR_OUT_OF_MEMORY;
    } catch (const std::exception&) {
        return RCA_ERROR_OUT_OF_MEMORY; // e.g. the thread couldn't be started.
    }
}

// NOLINTNEXTLINE(misc-const-correctness): the C API takes the handle it frees as non-const.
extern "C" void rca_client_destroy(rca_client* client) {
    delete client; // NOLINT(cppcoreguidelines-owning-memory): the C API owns the handle.
}

// NOLINTNEXTLINE(misc-const-correctness): polling changes the client; the C API says so.
extern "C" int rca_poll(rca_client* client, rca_event* out_event) {
    if (client == nullptr || out_event == nullptr) {
        return 0;
    }
    return client->client->poll(*out_event) ? 1 : 0;
}

extern "C" rca_result rca_link_begin(rca_client* client, const char* device_name) {
    if (client == nullptr) {
        return RCA_ERROR_INVALID_ARGUMENT;
    }
    try {
        return client->client->link_begin(device_name != nullptr ? device_name : "");
    } catch (const std::bad_alloc&) {
        return RCA_ERROR_OUT_OF_MEMORY;
    }
}

extern "C" rca_result rca_link_cancel(rca_client* client) {
    if (client == nullptr) {
        return RCA_ERROR_INVALID_ARGUMENT;
    }
    return client->client->link_cancel();
}

extern "C" rca_result rca_unlink(rca_client* client) {
    if (client == nullptr) {
        return RCA_ERROR_INVALID_ARGUMENT;
    }
    try {
        return client->client->unlink();
    } catch (const std::bad_alloc&) {
        return RCA_ERROR_OUT_OF_MEMORY;
    }
}

extern "C" int rca_is_linked(const rca_client* client) {
    return client != nullptr && client->client->is_linked() ? 1 : 0;
}
