#include "client.hpp"
#include "protocol.hpp"
#include "random.hpp"
#include "rca/rca.h"
#include "rca/transport.h"
#include "session.hpp"
#include "storage.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <vector>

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

// True when text has a control character (such as a line break), which no header value may carry.
bool has_control_character(std::string_view text) {
    return std::any_of(text.begin(), text.end(), [](char character) {
        const auto byte = static_cast<unsigned char>(character);
        return byte < 0x20 || byte == 0x7F;
    });
}

/** The smallest rca_transport accepted: its 1.0 fields. A later SDK may add fields at the end and
 *  read them only when struct_size covers them, so games built against 1.0 keep working.
**/
constexpr std::size_t kMinTransportSize =
    offsetof(rca_transport, free_response) + sizeof(rca_transport::free_response);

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
    case RCA_ERROR_NOT_LINKED:
        return "no player is linked";
    case RCA_ERROR_UNKNOWN_ACHIEVEMENT:
        return "unknown achievement";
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
    if (config->game_id == nullptr || !rca::protocol::is_uuid(config->game_id)) {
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

    const auto* version = field_or<const char*>(config, config->game_version, nullptr);
    if (version != nullptr && has_control_character(version)) {
        return invalid(config, "rca_config.game_version must not contain control characters");
    }

    try {
        const auto* data_dir = field_or<const char*>(config, config->data_dir, nullptr);
        const auto* executable = field_or<const char*>(config, config->executable_path, nullptr);
        const auto* locale = field_or<const char*>(config, config->locale, nullptr);
        const auto* custom = field_or<const rca_transport*>(config, config->transport, nullptr);
        if (custom != nullptr &&
            (custom->struct_size < kMinTransportSize || custom->send == nullptr)) {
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
            executable != nullptr ? std::optional<std::string>(executable) : std::nullopt,
            rca::session::normalize_locale(locale != nullptr ? locale : "en"),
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

namespace {

/** True when `options` is large enough to contain `field` (see has_field for rca_config). */
template <typename Field> bool has_option(const rca_session_options* options, const Field* field) {
    const auto offset = static_cast<std::size_t>(reinterpret_cast<const char*>(field) -
                                                 reinterpret_cast<const char*>(options));
    // NOLINTNEXTLINE(bugprone-sizeof-expression): the field's own size, even when it's a pointer.
    return offset + sizeof(Field) <= options->struct_size;
}

std::optional<std::vector<rca::session::Mod>> copy_mods(const rca_mod* mods, std::size_t count) {
    if (count > 0 && mods == nullptr) {
        return std::nullopt;
    }
    std::vector<rca::session::Mod> copied;
    copied.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        if (mods[i].id == nullptr) {
            return std::nullopt;
        }
        copied.push_back({mods[i].id, mods[i].version != nullptr ? mods[i].version : ""});
    }
    return copied;
}

} // namespace

extern "C" void rca_session_options_init(rca_session_options* options) {
    if (options == nullptr) {
        return;
    }
    std::memset(options, 0, sizeof(*options));
    options->struct_size = sizeof(*options);
}

namespace {

// Copies the game's session options; RCA_ERROR_INVALID_ARGUMENT when they're malformed.
rca_result read_session_options(const rca_session_options* options, rca::session::State& state,
                                std::optional<std::string>& party_id) {
    if (options == nullptr) {
        return RCA_OK; // No toggles, no mods, no party.
    }
    if (options->struct_size < offsetof(rca_session_options, toggles)) {
        return RCA_ERROR_INVALID_ARGUMENT;
    }
    const rca_toggle* toggles = has_option(options, &options->toggles) ? options->toggles : nullptr;
    const std::size_t toggle_count =
        has_option(options, &options->toggle_count) ? options->toggle_count : 0;
    if (toggle_count > 0 && toggles == nullptr) {
        return RCA_ERROR_INVALID_ARGUMENT;
    }
    for (std::size_t i = 0; i < toggle_count; ++i) {
        if (toggles[i].key == nullptr) {
            return RCA_ERROR_INVALID_ARGUMENT;
        }
        rca::session::set_toggle(state, toggles[i].key, toggles[i].enabled != 0);
    }
    std::optional<std::vector<rca::session::Mod>> mods =
        copy_mods(has_option(options, &options->mods) ? options->mods : nullptr,
                  has_option(options, &options->mod_count) ? options->mod_count : 0);
    if (!mods) {
        return RCA_ERROR_INVALID_ARGUMENT;
    }
    state.mods = std::move(*mods);
    const char* party = has_option(options, &options->party_id) ? options->party_id : nullptr;
    if (party != nullptr) {
        if (!rca::protocol::is_uuid(party)) {
            return RCA_ERROR_INVALID_ARGUMENT;
        }
        party_id = party;
    }
    return RCA_OK;
}

} // namespace

extern "C" rca_result rca_session_start(rca_client* client, const rca_session_options* options) {
    if (client == nullptr) {
        return RCA_ERROR_INVALID_ARGUMENT;
    }
    try {
        rca::session::State state;
        std::optional<std::string> party_id;
        const rca_result read = read_session_options(options, state, party_id);
        if (read != RCA_OK) {
            return read;
        }
        return client->client->session_start(std::move(state), std::move(party_id));
    } catch (const std::bad_alloc&) {
        return RCA_ERROR_OUT_OF_MEMORY;
    }
}

extern "C" rca_result rca_session_set_toggle(rca_client* client, const char* key, int enabled) {
    if (client == nullptr || key == nullptr) {
        return RCA_ERROR_INVALID_ARGUMENT;
    }
    try {
        return client->client->session_set_toggle(key, enabled != 0);
    } catch (const std::bad_alloc&) {
        return RCA_ERROR_OUT_OF_MEMORY;
    }
}

extern "C" rca_result rca_session_set_mods(rca_client* client, const rca_mod* mods, size_t count) {
    if (client == nullptr) {
        return RCA_ERROR_INVALID_ARGUMENT;
    }
    try {
        std::optional<std::vector<rca::session::Mod>> copied = copy_mods(mods, count);
        if (!copied) {
            return RCA_ERROR_INVALID_ARGUMENT;
        }
        return client->client->session_set_mods(std::move(*copied));
    } catch (const std::bad_alloc&) {
        return RCA_ERROR_OUT_OF_MEMORY;
    }
}

extern "C" rca_result rca_presence_set(rca_client* client, const char* key,
                                       const rca_presence_value* values, size_t count) {
    if (client == nullptr || (count > 0 && values == nullptr)) {
        return RCA_ERROR_INVALID_ARGUMENT;
    }
    try {
        rca::session::Presence presence;
        if (key != nullptr) {
            presence.key = key;
            for (std::size_t i = 0; i < count; ++i) {
                if (values[i].name == nullptr) {
                    return RCA_ERROR_INVALID_ARGUMENT;
                }
                presence.values.push_back(
                    {values[i].name, values[i].value != nullptr ? values[i].value : ""});
            }
        }
        return client->client->presence_set(std::move(presence));
    } catch (const std::bad_alloc&) {
        return RCA_ERROR_OUT_OF_MEMORY;
    }
}

extern "C" rca_result rca_session_end(rca_client* client) {
    if (client == nullptr) {
        return RCA_ERROR_INVALID_ARGUMENT;
    }
    return client->client->session_end();
}

extern "C" void rca_party_id_generate(char out_party_id[37]) {
    if (out_party_id == nullptr) {
        return;
    }
    const std::optional<std::string> uuid = rca::random_uuid_v4();
    if (!uuid) {
        out_party_id[0] = '\0';
        return;
    }
    std::memcpy(out_party_id, uuid->c_str(), 37);
}

extern "C" size_t rca_achievement_count(const rca_client* client) {
    return client != nullptr ? client->client->achievements().size() : 0;
}

extern "C" rca_result rca_achievement_at(const rca_client* client, size_t index,
                                         rca_achievement* out) {
    if (client == nullptr || out == nullptr || index >= client->client->achievements().size()) {
        return RCA_ERROR_INVALID_ARGUMENT;
    }
    const rca::session::Achievement& achievement = client->client->achievements()[index];
    out->api_key_name = achievement.api_key_name.c_str();
    out->title = achievement.title.c_str();
    out->description = achievement.description.c_str();
    out->points = achievement.points;
    out->rarity = achievement.rarity;
    out->set_kind = achievement.set_kind;
    out->subset_type = achievement.subset_type.empty() ? nullptr : achievement.subset_type.c_str();
    out->state = achievement.state;
    return RCA_OK;
}

extern "C" rca_unlock_state rca_unlock_state_of(const rca_client* client,
                                                const char* api_key_name) {
    if (client == nullptr || api_key_name == nullptr) {
        return RCA_UNLOCK_NONE;
    }
    return client->client->unlock_state_of(api_key_name);
}

extern "C" rca_result rca_unlock(rca_client* client, const char* api_key_name) {
    if (client == nullptr || api_key_name == nullptr || *api_key_name == '\0') {
        return RCA_ERROR_INVALID_ARGUMENT;
    }
    try {
        return client->client->unlock(api_key_name);
    } catch (const std::bad_alloc&) {
        return RCA_ERROR_OUT_OF_MEMORY;
    }
}
