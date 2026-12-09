#include "journal.hpp"

#include "crypto/sha256.hpp"
#include "encoding.hpp"
#include "json.hpp"
#include "protocol.hpp"

#include <utility>

namespace rca::journal {
namespace {

constexpr std::string_view kHeader = "RCAQ 1";

std::string checksum(std::string_view text) {
    const Sha256Digest digest = sha256(text);
    return hex_encode(digest.data(), digest.size());
}

json::Value unlock_json(const session::Unlock& unlock) {
    return json::Value::object()
        .set("apiKeyName", unlock.api_key_name)
        .set("earnedAt", unlock.earned_at);
}

json::Value state_json(const session::State& state) {
    return json::Value::object()
        .set("toggles", session::toggles_json(state))
        .set("mods", session::mods_json(state));
}

// The fields every session shares; `state` holds the toggles and mods.
json::Value session_json(std::string_view session_id, std::string_view token,
                         std::string_view game_version, std::string_view build_hash,
                         const session::State& state, std::int64_t started_at) {
    return json::Value::object()
        .set("sessionId", session_id)
        .set("token", token)
        .set("gameVersion", game_version)
        .set("buildHash", build_hash)
        .set("state", state_json(state))
        .set("startedAt", started_at);
}

// Reading ------------------------------------------------------------------------------------

std::optional<std::string> string_of(const json::Value& object, std::string_view name) {
    const json::Value* value = object.find(name);
    const std::string* text = value != nullptr ? value->as_string() : nullptr;
    return text != nullptr ? std::optional<std::string>(*text) : std::nullopt;
}

std::optional<std::int64_t> integer_of(const json::Value& object, std::string_view name) {
    const json::Value* value = object.find(name);
    return value != nullptr ? value->as_integer() : std::nullopt;
}

const std::vector<json::Value>* array_of(const json::Value& object, std::string_view name) {
    const json::Value* value = object.find(name);
    return value != nullptr ? value->as_array() : nullptr;
}

std::optional<session::Unlock> read_unlock(const json::Value& value) {
    std::optional<std::string> name = string_of(value, "apiKeyName");
    std::optional<std::string> earned_at = string_of(value, "earnedAt");
    if (!name || name->empty() || !earned_at || !protocol::parse_rfc3339(*earned_at)) {
        return std::nullopt;
    }
    return session::Unlock{std::move(*name), std::move(*earned_at)};
}

std::optional<session::State> read_state(const json::Value& value) {
    const json::Value* toggles = value.find("toggles");
    const std::vector<json::Value::Member>* members =
        toggles != nullptr ? toggles->as_object() : nullptr;
    const std::vector<json::Value>* mods = array_of(value, "mods");
    if (members == nullptr || mods == nullptr) {
        return std::nullopt;
    }
    session::State state;
    for (const json::Value::Member& member : *members) {
        const std::optional<bool> enabled = member.value.as_bool();
        if (!enabled) {
            return std::nullopt;
        }
        state.toggles.push_back({member.key, *enabled});
    }
    for (const json::Value& mod : *mods) {
        std::optional<std::string> id = string_of(mod, "id");
        std::optional<std::string> version = string_of(mod, "version");
        if (!id || !version) {
            return std::nullopt;
        }
        state.mods.push_back({std::move(*id), std::move(*version)});
    }
    return state;
}

// The fields every session shares, into `session`; false when one is missing or wrong.
template <typename Session> bool read_session(const json::Value& value, Session& session) {
    std::optional<std::string> session_id = string_of(value, "sessionId");
    std::optional<std::string> token = string_of(value, "token");
    std::optional<std::string> game_version = string_of(value, "gameVersion");
    std::optional<std::string> build_hash = string_of(value, "buildHash");
    const json::Value* state_value = value.find("state");
    std::optional<session::State> state =
        state_value != nullptr ? read_state(*state_value) : std::nullopt;
    const std::optional<std::int64_t> started_at = integer_of(value, "startedAt");
    if (!session_id || session_id->empty() || !token || token->empty() || !game_version ||
        !build_hash || !state || !started_at) {
        return false;
    }
    session.session_id = std::move(*session_id);
    session.token = std::move(*token);
    session.game_version = std::move(*game_version);
    session.build_hash = std::move(*build_hash);
    session.state = std::move(*state);
    session.started_at = *started_at;
    return true;
}

std::optional<AcceptedSession> read_accepted(const json::Value& value) {
    AcceptedSession session;
    const std::vector<json::Value>* items = array_of(value, "items");
    if (!read_session(value, session) || items == nullptr) {
        return std::nullopt;
    }
    for (const json::Value& item : *items) {
        Outgoing outgoing;
        if (const json::Value* unlock = item.find("unlock")) {
            std::optional<session::Unlock> parsed = read_unlock(*unlock);
            if (!parsed) {
                return std::nullopt;
            }
            outgoing.unlock = std::move(*parsed);
        } else if (const json::Value* update = item.find("update")) {
            std::optional<session::State> parsed = read_state(*update);
            if (!parsed) {
                return std::nullopt;
            }
            outgoing.is_update = true;
            outgoing.state = std::move(*parsed);
        } else {
            return std::nullopt;
        }
        session.items.push_back(std::move(outgoing));
    }
    return session;
}

std::optional<OfflineSession> read_offline(const json::Value& value) {
    OfflineSession session;
    const std::optional<std::int64_t> ended_at = integer_of(value, "endedAt");
    const std::vector<json::Value>* unlocks = array_of(value, "unlocks");
    if (!read_session(value, session) || !ended_at || unlocks == nullptr) {
        return std::nullopt;
    }
    session.ended_at = *ended_at;
    for (const json::Value& unlock : *unlocks) {
        std::optional<session::Unlock> parsed = read_unlock(unlock);
        if (!parsed) {
            return std::nullopt;
        }
        session.unlocks.push_back(std::move(*parsed));
    }
    return session;
}

} // namespace

std::string write(const Contents& contents) {
    json::Value accepted = json::Value::array();
    for (const AcceptedSession& session : contents.accepted) {
        json::Value items = json::Value::array();
        for (const Outgoing& item : session.items) {
            items.push(item.is_update
                           ? json::Value::object().set("update", state_json(item.state))
                           : json::Value::object().set("unlock", unlock_json(item.unlock)));
        }
        accepted.push(session_json(session.session_id, session.token, session.game_version,
                                   session.build_hash, session.state, session.started_at)
                          .set("items", std::move(items)));
    }
    json::Value offline = json::Value::array();
    for (const OfflineSession& session : contents.offline) {
        json::Value unlocks = json::Value::array();
        for (const session::Unlock& unlock : session.unlocks) {
            unlocks.push(unlock_json(unlock));
        }
        offline.push(session_json(session.session_id, session.token, session.game_version,
                                  session.build_hash, session.state, session.started_at)
                         .set("endedAt", session.ended_at)
                         .set("unlocks", std::move(unlocks)));
    }
    json::Value document = json::Value::object();
    document.set("clockOffset", contents.clock_offset)
        .set("accepted", std::move(accepted))
        .set("offline", std::move(offline));
    const std::string body = json::serialize(document);
    std::string text(kHeader);
    text.append("\n").append(body).append("\n").append(checksum(body)).append("\n");
    return text;
}

std::optional<Contents> read(std::string_view text) {
    const std::size_t first = text.find('\n');
    const std::size_t second = first == std::string_view::npos ? first : text.find('\n', first + 1);
    if (second == std::string_view::npos || text.substr(0, first) != kHeader) {
        return std::nullopt;
    }
    const std::string_view body = text.substr(first + 1, second - first - 1);
    std::string_view sum = text.substr(second + 1);
    if (!sum.empty() && sum.back() == '\n') {
        sum.remove_suffix(1);
    }
    if (sum != checksum(body)) {
        return std::nullopt;
    }

    const std::optional<json::Value> document = json::parse(body);
    const std::optional<std::int64_t> clock_offset =
        document ? integer_of(*document, "clockOffset") : std::nullopt;
    const std::vector<json::Value>* accepted = document ? array_of(*document, "accepted") : nullptr;
    const std::vector<json::Value>* offline = document ? array_of(*document, "offline") : nullptr;
    if (!clock_offset || accepted == nullptr || offline == nullptr) {
        return std::nullopt;
    }
    Contents contents;
    contents.clock_offset = *clock_offset;
    for (const json::Value& value : *accepted) {
        std::optional<AcceptedSession> session = read_accepted(value);
        if (!session) {
            return std::nullopt;
        }
        contents.accepted.push_back(std::move(*session));
    }
    for (const json::Value& value : *offline) {
        std::optional<OfflineSession> session = read_offline(value);
        if (!session) {
            return std::nullopt;
        }
        contents.offline.push_back(std::move(*session));
    }
    return contents;
}

} // namespace rca::journal
