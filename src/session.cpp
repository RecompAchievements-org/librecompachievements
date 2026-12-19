#include "session.hpp"

#include "protocol.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <utility>

namespace rca::session {
namespace {

const std::string* string_field(const json::Value& object, std::string_view name) {
    const json::Value* value = object.find(name);
    return value != nullptr ? value->as_string() : nullptr;
}

rca_rarity rarity_from(const std::string* text) {
    if (text == nullptr) {
        return RCA_RARITY_UNKNOWN;
    }
    if (*text == "common") {
        return RCA_RARITY_COMMON;
    }
    if (*text == "uncommon") {
        return RCA_RARITY_UNCOMMON;
    }
    if (*text == "rare") {
        return RCA_RARITY_RARE;
    }
    if (*text == "epic") {
        return RCA_RARITY_EPIC;
    }
    if (*text == "legendary") {
        return RCA_RARITY_LEGENDARY;
    }
    return RCA_RARITY_UNKNOWN;
}

// softcoreReasons as rca_softcore_reason flags; reasons this SDK doesn't know are left out.
unsigned reasons_from(const json::Value* list) {
    unsigned flags = 0;
    const std::vector<json::Value>* items = list != nullptr ? list->as_array() : nullptr;
    if (items == nullptr) {
        return flags;
    }
    for (const json::Value& item : *items) {
        const std::string* reason = item.as_string();
        if (reason == nullptr) {
            continue;
        }
        if (*reason == "unverified_build") {
            flags |= RCA_SOFTCORE_UNVERIFIED_BUILD;
        } else if (*reason == "assist_on") {
            flags |= RCA_SOFTCORE_ASSIST_ON;
        } else if (*reason == "mod_not_allowed") {
            flags |= RCA_SOFTCORE_MOD_NOT_ALLOWED;
        }
    }
    return flags;
}

bool read_achievements(const json::Value& response, std::vector<Achievement>& out) {
    const json::Value* sets = response.find("sets");
    const std::vector<json::Value>* set_list = sets != nullptr ? sets->as_array() : nullptr;
    if (set_list == nullptr) {
        return false;
    }
    for (const json::Value& set : *set_list) {
        const std::string* kind = string_field(set, "kind");
        const std::string* subset_type = string_field(set, "subsetType");
        const json::Value* achievements = set.find("achievements");
        const std::vector<json::Value>* list =
            achievements != nullptr ? achievements->as_array() : nullptr;
        if (kind == nullptr || list == nullptr) {
            return false;
        }
        for (const json::Value& item : *list) {
            const std::string* name = string_field(item, "apiKeyName");
            const std::string* title = string_field(item, "title");
            const std::string* description = string_field(item, "description");
            const json::Value* points_value = item.find("points");
            const std::optional<std::int64_t> points =
                points_value != nullptr ? points_value->as_integer() : std::nullopt;
            if (name == nullptr || title == nullptr || description == nullptr || !points) {
                return false;
            }
            Achievement achievement;
            achievement.api_key_name = *name;
            achievement.title = *title;
            achievement.description = *description;
            achievement.points = static_cast<int>(std::clamp<std::int64_t>(*points, 0, 1000));
            achievement.rarity = rarity_from(string_field(item, "rarityTier"));
            achievement.set_kind = *kind == "core" ? RCA_SET_CORE : RCA_SET_SUBSET;
            if (achievement.set_kind == RCA_SET_SUBSET && subset_type != nullptr) {
                achievement.subset_type = *subset_type;
            }
            out.push_back(std::move(achievement));
        }
    }
    return true;
}

void apply_unlocks(const json::Value& response, std::vector<Achievement>& achievements) {
    const json::Value* unlocks = response.find("unlocks");
    const std::vector<json::Value>* list = unlocks != nullptr ? unlocks->as_array() : nullptr;
    if (list == nullptr) {
        return;
    }
    for (const json::Value& unlock : *list) {
        const std::string* name = string_field(unlock, "apiKeyName");
        if (name == nullptr) {
            continue;
        }
        const bool hardcore = string_field(unlock, "hardcoreAt") != nullptr;
        const bool softcore = string_field(unlock, "softcoreAt") != nullptr;
        for (Achievement& achievement : achievements) {
            if (achievement.api_key_name != *name) {
                continue;
            }
            if (hardcore) {
                achievement.state = RCA_UNLOCK_HARDCORE;
            } else if (softcore) {
                achievement.state = RCA_UNLOCK_SOFTCORE;
            }
        }
    }
}

} // namespace

std::string normalize_locale(std::string_view tag) {
    std::string language(tag.substr(0, tag.find_first_of("-_.")));
    std::transform(language.begin(), language.end(), language.begin(), [](char c) {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    });
    return language == "es" || language == "pt" ? language : "en";
}

void set_toggle(State& state, std::string_view key, bool enabled) {
    for (Toggle& toggle : state.toggles) {
        if (toggle.key == key) {
            toggle.enabled = enabled;
            return;
        }
    }
    state.toggles.push_back({std::string(key), enabled});
}

json::Value toggles_json(const State& state) {
    json::Value toggles = json::Value::object();
    for (const Toggle& toggle : state.toggles) {
        toggles.set(toggle.key, toggle.enabled);
    }
    return toggles;
}

json::Value mods_json(const State& state) {
    json::Value mods = json::Value::array();
    for (const Mod& mod : state.mods) {
        mods.push(json::Value::object().set("id", mod.id).set("version", mod.version));
    }
    return mods;
}

std::string start_body(std::string_view game_id, std::string_view game_version,
                       std::string_view build_hash, const State& state,
                       const std::optional<std::string>& party_id, std::string_view locale) {
    json::Value body = json::Value::object();
    body.set("gameId", game_id)
        .set("gameVersion", game_version)
        .set("platform", protocol::platform_name())
        .set("arch", protocol::architecture_name())
        .set("buildHash", build_hash)
        .set("toggles", toggles_json(state))
        .set("mods", mods_json(state))
        .set("partyId", party_id ? json::Value(*party_id) : json::Value())
        .set("locale", locale);
    return json::serialize(body);
}

std::string update_body(const State& state) {
    json::Value body = json::Value::object();
    body.set("toggles", toggles_json(state)).set("mods", mods_json(state));
    return json::serialize(body);
}

std::string heartbeat_body(const Presence& presence) {
    json::Value body = json::Value::object();
    if (!presence.key.empty()) {
        json::Value values = json::Value::object();
        for (const PresenceValue& value : presence.values) {
            values.set(value.name, value.value);
        }
        body.set("presence",
                 json::Value::object().set("key", presence.key).set("values", std::move(values)));
    }
    return json::serialize(body);
}

std::string unlock_body(const Unlock& unlock) {
    json::Value body = json::Value::object();
    body.set("apiKeyName", unlock.api_key_name).set("earnedAt", unlock.earned_at);
    return json::serialize(body);
}

std::string offline_body(std::string_view session_id, std::string_view game_id,
                         std::string_view game_version, std::string_view build_hash,
                         const State& state, std::string_view started_at, std::string_view ended_at,
                         const std::vector<Unlock>& unlocks) {
    json::Value list = json::Value::array();
    for (const Unlock& unlock : unlocks) {
        list.push(json::Value::object()
                      .set("apiKeyName", unlock.api_key_name)
                      .set("earnedAt", unlock.earned_at));
    }
    json::Value body = json::Value::object();
    body.set("sessionId", session_id)
        .set("gameId", game_id)
        .set("gameVersion", game_version)
        .set("platform", protocol::platform_name())
        .set("arch", protocol::architecture_name())
        .set("buildHash", build_hash)
        .set("toggles", toggles_json(state))
        .set("mods", mods_json(state))
        .set("startedAt", started_at)
        .set("endedAt", ended_at)
        .set("unlocks", std::move(list));
    return json::serialize(body);
}

namespace {

// Medals a later platform version adds (for subsets) are skipped until the SDK knows them.
std::optional<rca_medal_tier> medal_tier(const std::string* name) {
    if (name == nullptr) {
        return std::nullopt;
    }
    if (*name == "silver") {
        return RCA_MEDAL_SILVER;
    }
    if (*name == "gold") {
        return RCA_MEDAL_GOLD;
    }
    if (*name == "platinum") {
        return RCA_MEDAL_PLATINUM;
    }
    return std::nullopt;
}

std::optional<UnlockResult> read_unlock_result(const json::Value& row) {
    const std::string* name = string_field(row, "apiKeyName");
    const std::string* result = string_field(row, "result");
    if (name == nullptr || result == nullptr) {
        return std::nullopt;
    }
    const std::string* mode = string_field(row, "mode");
    return UnlockResult{
        *name,
        *result,
        mode != nullptr && *mode == "hardcore" ? RCA_UNLOCK_HARDCORE : RCA_UNLOCK_SOFTCORE,
        medal_tier(string_field(row, "medal")),
    };
}

} // namespace

std::optional<UnlockResult> parse_unlock_result(std::string_view body) {
    const std::optional<json::Value> response = json::parse(body);
    if (!response) {
        return std::nullopt;
    }
    return read_unlock_result(*response);
}

std::optional<std::vector<UnlockResult>> parse_offline_results(std::string_view body) {
    const std::optional<json::Value> response = json::parse(body);
    const json::Value* unlocks = response ? response->find("unlocks") : nullptr;
    const std::vector<json::Value>* rows = unlocks != nullptr ? unlocks->as_array() : nullptr;
    if (rows == nullptr) {
        return std::nullopt;
    }
    std::vector<UnlockResult> results;
    for (const json::Value& row : *rows) {
        std::optional<UnlockResult> result = read_unlock_result(row);
        if (!result) {
            return std::nullopt;
        }
        results.push_back(std::move(*result));
    }
    return results;
}

std::optional<Started> parse_started(std::string_view body) {
    const std::optional<json::Value> response = json::parse(body);
    if (!response) {
        return std::nullopt;
    }
    const std::string* session_id = string_field(*response, "sessionId");
    const json::Value* hardcore_value = response->find("hardcore");
    const std::optional<bool> hardcore =
        hardcore_value != nullptr ? hardcore_value->as_bool() : std::nullopt;
    const json::Value* player = response->find("player");
    const std::string* username = player != nullptr ? string_field(*player, "username") : nullptr;
    if (session_id == nullptr || !protocol::is_uuid(*session_id) || !hardcore ||
        username == nullptr) {
        return std::nullopt;
    }
    Started started;
    started.session_id = *session_id;
    started.hardcore = *hardcore;
    started.softcore_reasons = reasons_from(response->find("softcoreReasons"));
    started.username = *username;
    const json::Value* interval_value = response->find("heartbeatInterval");
    const std::optional<std::int64_t> interval =
        interval_value != nullptr ? interval_value->as_integer() : std::nullopt;
    if (interval && *interval >= 5 && *interval <= 3600) {
        started.heartbeat_interval = std::chrono::seconds(*interval);
    }
    if (!read_achievements(*response, started.achievements)) {
        return std::nullopt;
    }
    apply_unlocks(*response, started.achievements);
    return started;
}

std::optional<HardcoreStatus> parse_hardcore(std::string_view body) {
    const std::optional<json::Value> response = json::parse(body);
    if (!response) {
        return std::nullopt;
    }
    const json::Value* hardcore_value = response->find("hardcore");
    const std::optional<bool> hardcore =
        hardcore_value != nullptr ? hardcore_value->as_bool() : std::nullopt;
    if (!hardcore) {
        return std::nullopt;
    }
    return HardcoreStatus{*hardcore, reasons_from(response->find("softcoreReasons"))};
}

} // namespace rca::session
