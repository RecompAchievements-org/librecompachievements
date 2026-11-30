#ifndef RCA_SESSION_HPP
#define RCA_SESSION_HPP

#include "json.hpp"
#include "rca/rca.h"

#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Sessions in the SDK protocol: request bodies and responses (docs/sdk-protocol.md, "Sessions").
namespace rca::session {

struct Toggle {
    std::string key;
    bool enabled = false;
};

struct Mod {
    std::string id;
    std::string version;
};

struct PresenceValue {
    std::string name;
    std::string value;
};

struct Presence {
    std::string key; // Empty: no presence.
    std::vector<PresenceValue> values;
};

// One achievement as the game reads it; strings back rca_achievement.
struct Achievement {
    std::string api_key_name;
    std::string title;
    std::string description;
    int points = 0;
    rca_rarity rarity = RCA_RARITY_UNKNOWN;
    rca_set_kind set_kind = RCA_SET_CORE;
    std::string subset_type; // Empty for the core set.
    rca_unlock_state state = RCA_UNLOCK_NONE;
};

// What the game's toggles and mods are now; sent when the session starts and when they change.
struct State {
    std::vector<Toggle> toggles;
    std::vector<Mod> mods;
};

struct Started {
    std::string session_id;
    std::chrono::seconds heartbeat_interval{45};
    bool hardcore = false;
    unsigned softcore_reasons = 0;
    std::string username;
    std::vector<Achievement> achievements;
};

struct HardcoreStatus {
    bool hardcore = false;
    unsigned softcore_reasons = 0;
};

// "en", "es", or "pt" from a language tag ("pt-BR" gives "pt"); anything else gives "en".
std::string normalize_locale(std::string_view tag);

// Applies one toggle change, adding the toggle if the game didn't list it.
void set_toggle(State& state, std::string_view key, bool enabled);

json::Value toggles_json(const State& state);
json::Value mods_json(const State& state);

std::string start_body(std::string_view game_id, std::string_view game_version,
                       std::string_view build_hash, const State& state,
                       const std::optional<std::string>& party_id, std::string_view locale);
std::string update_body(const State& state);
std::string heartbeat_body(const Presence& presence);

// Parses a 201 answer to POST /sessions; nothing if it's malformed.
std::optional<Started> parse_started(std::string_view body);

// Parses a 200 answer to PATCH /sessions/{id}; nothing if it's malformed.
std::optional<HardcoreStatus> parse_hardcore(std::string_view body);

} // namespace rca::session

#endif
