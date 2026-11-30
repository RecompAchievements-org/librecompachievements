#include "client.hpp"

#include "build_hash.hpp"
#include "crypto/hmac.hpp"
#include "json.hpp"
#include "protocol.hpp"
#include "random.hpp"
#include "storage.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <ctime>
#include <utility>

namespace rca {
namespace {

constexpr std::chrono::milliseconds kRequestTimeout{15000};
constexpr std::chrono::seconds kSlowDownStep{5};
constexpr std::chrono::seconds kMaxBackoff{60};

const std::string* string_field(const json::Value& object, std::string_view name) {
    const json::Value* value = object.find(name);
    return value != nullptr ? value->as_string() : nullptr;
}

std::optional<std::int64_t> integer_field(const json::Value& object, std::string_view name) {
    const json::Value* value = object.find(name);
    return value != nullptr ? value->as_integer() : std::nullopt;
}

} // namespace

Client::Client(ClientSettings settings) : settings_(std::move(settings)) {
    if (settings_.data_folder) {
        if (std::optional<std::string> token =
                storage::load_token(*settings_.data_folder, settings_.game_id)) {
            token_ = std::move(*token);
            linked_ = true;
        }
    } else {
        log(RCA_LOG_WARNING, "no data folder found: a link will last only until the game exits");
    }
    worker_ = std::thread([this] { run(); });
}

Client::~Client() {
    {
        const std::scoped_lock lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    worker_.join();
    secure_zero(token_.data(), token_.size());
}

rca_result Client::link_begin(std::string device_name) {
    if (linked_ || linking_) {
        return RCA_ERROR_INVALID_STATE;
    }
    linking_ = true;
    {
        const std::scoped_lock lock(mutex_);
        commands_.emplace_back(CommandType::link_begin, std::move(device_name));
    }
    wake_.notify_all();
    return RCA_OK;
}

rca_result Client::link_cancel() {
    if (!linking_) {
        return RCA_OK;
    }
    linking_ = false;
    {
        const std::scoped_lock lock(mutex_);
        commands_.emplace_back(CommandType::link_cancel);
    }
    wake_.notify_all();
    return RCA_OK;
}

rca_result Client::unlink() {
    link_cancel();
    if (!linked_) {
        return RCA_OK;
    }
    std::string token;
    {
        const std::scoped_lock lock(mutex_);
        token = std::move(token_);
        token_.clear();
        linked_ = false;
        if (session_requested_) {
            commands_.emplace_back(CommandType::session_end, token);
        }
        commands_.emplace_back(CommandType::revoke_token, std::move(token));
    }
    session_requested_ = false;
    if (settings_.data_folder) {
        storage::delete_token(*settings_.data_folder, settings_.game_id);
    }
    wake_.notify_all();
    return RCA_OK;
}

bool Client::poll(rca_event& out) {
    std::deque<LogLine> logs;
    std::optional<Event> event;
    {
        const std::scoped_lock lock(mutex_);
        logs.swap(logs_);
        if (!events_.empty()) {
            event = std::move(events_.front());
            events_.pop_front();
        }
    }
    if (settings_.log != nullptr) {
        for (const LogLine& line : logs) {
            if (line.level >= settings_.log_level) {
                settings_.log(settings_.log_user_data, line.level, line.message.c_str());
            }
        }
    }
    if (!event) {
        return false;
    }

    current_event_ = std::move(*event);
    std::memset(&out, 0, sizeof(out));
    out.type = current_event_.type;
    switch (current_event_.type) {
    case RCA_EVENT_LINK_CODE:
        out.data.link_code.user_code = current_event_.user_code.c_str();
        out.data.link_code.verification_uri = current_event_.verification_uri.c_str();
        out.data.link_code.verification_uri_complete =
            current_event_.verification_uri_complete.c_str();
        out.data.link_code.expires_in_seconds = current_event_.number;
        break;
    case RCA_EVENT_LINKED:
        out.data.linked.username = current_event_.username.c_str();
        break;
    case RCA_EVENT_LINK_FAILED:
        out.data.link_failed.reason = static_cast<rca_link_failure>(current_event_.number);
        break;
    case RCA_EVENT_UPDATE_REQUIRED:
        out.data.update_required.reason = static_cast<rca_update_reason>(current_event_.number);
        break;
    case RCA_EVENT_SESSION_STARTED:
        achievements_ = std::move(current_event_.achievements);
        out.data.session_started.hardcore = current_event_.hardcore ? 1 : 0;
        out.data.session_started.softcore_reasons = current_event_.softcore_reasons;
        out.data.session_started.username = current_event_.username.c_str();
        break;
    case RCA_EVENT_SESSION_FAILED:
        session_requested_ = false;
        out.data.session_failed.reason = static_cast<rca_session_failure>(current_event_.number);
        break;
    case RCA_EVENT_HARDCORE_CHANGED:
        out.data.hardcore_changed.hardcore = current_event_.hardcore ? 1 : 0;
        out.data.hardcore_changed.softcore_reasons = current_event_.softcore_reasons;
        break;
    case RCA_EVENT_SIGNED_OUT:
        session_requested_ = false;
        break;
    case RCA_EVENT_TYPE_MAX_ENUM:
        break;
    }
    return true;
}

rca_result Client::session_start(session::State state, std::optional<std::string> party_id) {
    if (!linked_) {
        return RCA_ERROR_NOT_LINKED;
    }
    if (session_requested_) {
        return RCA_ERROR_INVALID_STATE;
    }
    session_requested_ = true;
    Command command(CommandType::session_start);
    command.state = std::move(state);
    command.party_id = std::move(party_id);
    queue(std::move(command));
    return RCA_OK;
}

rca_result Client::session_set_toggle(std::string key, bool enabled) {
    if (!session_requested_) {
        return RCA_ERROR_INVALID_STATE;
    }
    Command command(CommandType::session_toggle, std::move(key));
    command.enabled = enabled;
    queue(std::move(command));
    return RCA_OK;
}

rca_result Client::session_set_mods(std::vector<session::Mod> mods) {
    if (!session_requested_) {
        return RCA_ERROR_INVALID_STATE;
    }
    Command command(CommandType::session_mods);
    command.state.mods = std::move(mods);
    queue(std::move(command));
    return RCA_OK;
}

rca_result Client::presence_set(session::Presence presence) {
    if (!session_requested_) {
        return RCA_ERROR_INVALID_STATE;
    }
    Command command(CommandType::presence);
    command.presence = std::move(presence);
    queue(std::move(command));
    return RCA_OK;
}

rca_result Client::session_end() {
    if (!session_requested_) {
        return RCA_OK;
    }
    session_requested_ = false;
    queue(Command(CommandType::session_end));
    return RCA_OK;
}

rca_unlock_state Client::unlock_state_of(std::string_view api_key_name) const {
    for (const session::Achievement& achievement : achievements_) {
        if (achievement.api_key_name == api_key_name) {
            return achievement.state;
        }
    }
    return RCA_UNLOCK_NONE;
}

void Client::queue(Command command) {
    {
        const std::scoped_lock lock(mutex_);
        commands_.push_back(std::move(command));
    }
    wake_.notify_all();
}

void Client::log(rca_log_level level, std::string message) {
    const std::scoped_lock lock(mutex_);
    logs_.push_back({level, std::move(message)});
}

void Client::push_event(Event event) {
    const std::scoped_lock lock(mutex_);
    events_.push_back(std::move(event));
}

// Worker thread ------------------------------------------------------------------------------

void Client::run() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        if (stopping_) {
            std::deque<Command> pending;
            pending.swap(commands_);
            lock.unlock();
            shut_down(pending);
            return;
        }
        if (!commands_.empty()) {
            const Command command = std::move(commands_.front());
            commands_.pop_front();
            lock.unlock();
            handle(command);
            lock.lock();
            continue;
        }
        const std::optional<Clock::time_point> due = next_due();
        if (due && Clock::now() >= *due) {
            lock.unlock();
            do_due_work();
            lock.lock();
            continue;
        }
        if (due) {
            wake_.wait_until(lock, *due);
        } else {
            wake_.wait(lock);
        }
    }
}

void Client::shut_down(const std::deque<Command>& pending) {
    // What the game already asked for still goes out: ending a session, revoking a token.
    for (const Command& command : pending) {
        if (command.type == CommandType::session_end) {
            end_session(command.text.empty() ? nullptr : &command.text);
        }
    }
    if (session_) {
        end_session(nullptr);
    }
    for (const Command& command : pending) {
        if (command.type == CommandType::revoke_token) {
            revoke_token(command.text);
        }
    }
}

std::optional<Client::Clock::time_point> Client::next_due() const {
    std::optional<Clock::time_point> due;
    const auto consider = [&](Clock::time_point when) {
        if (!due || when < *due) {
            due = when;
        }
    };
    if (link_) {
        consider(link_->next_poll);
    }
    if (session_) {
        if (session_->id.empty()) {
            consider(session_->next_start);
        } else {
            consider(session_->next_heartbeat);
            if (session_->update_pending) {
                consider(session_->next_update);
            }
        }
    }
    return due;
}

void Client::do_due_work() {
    const Clock::time_point now = Clock::now();
    if (link_ && now >= link_->next_poll) {
        poll_link();
        return;
    }
    if (!session_) {
        return;
    }
    if (session_->id.empty()) {
        if (now >= session_->next_start) {
            start_session();
        }
        return;
    }
    if (session_->update_pending && now >= session_->next_update) {
        send_update();
        return;
    }
    if (now >= session_->next_heartbeat) {
        send_heartbeat();
    }
}

void Client::handle(const Command& command) {
    switch (command.type) {
    case CommandType::link_begin:
        start_link(command.text);
        break;
    case CommandType::link_cancel:
        link_.reset();
        break;
    case CommandType::revoke_token:
        revoke_token(command.text);
        break;
    case CommandType::session_start:
        session_ = Session{};
        session_->state = command.state;
        session_->party_id = command.party_id;
        start_session();
        break;
    case CommandType::session_toggle:
        if (session_) {
            session::set_toggle(session_->state, command.text, command.enabled);
            session_->update_pending = !session_->id.empty();
            session_->next_update = Clock::now();
        }
        break;
    case CommandType::session_mods:
        if (session_) {
            session_->state.mods = command.state.mods;
            session_->update_pending = !session_->id.empty();
            session_->next_update = Clock::now();
        }
        break;
    case CommandType::presence:
        if (session_) {
            session_->presence = command.presence;
        }
        break;
    case CommandType::session_end:
        end_session(command.text.empty() ? nullptr : &command.text);
        break;
    }
}

Client::Clock::duration Client::scaled(Clock::duration duration) const {
    return std::chrono::duration_cast<Clock::duration>(duration * settings_.time_scale);
}

Client::Clock::duration Client::backoff(int attempt) const {
    // Exponential with full jitter: a random wait between 0 and 1, 2, 4, ... up to 60 seconds.
    constexpr std::array<int, 7> kCeilingSeconds = {1, 2, 4, 8, 16, 32, 64};
    const auto step = static_cast<std::size_t>(std::clamp(attempt, 0, 6));
    const auto ceiling = std::min<std::chrono::milliseconds>(
        std::chrono::seconds(kCeilingSeconds[step]), kMaxBackoff);
    std::array<std::uint8_t, 4> random{};
    random_bytes(random.data(), random.size());
    const std::uint32_t value = (static_cast<std::uint32_t>(random[0]) << 24U) |
                                (static_cast<std::uint32_t>(random[1]) << 16U) |
                                (static_cast<std::uint32_t>(random[2]) << 8U) | random[3];
    const auto jittered = std::chrono::milliseconds(
        static_cast<std::int64_t>(static_cast<double>(ceiling.count()) * (value / 4294967296.0)));
    return scaled(jittered);
}

void Client::update_clock_offset(const HttpResponse& response) {
    const std::optional<std::string_view> date = response.header("Date");
    if (!date) {
        return;
    }
    if (const std::optional<std::int64_t> server = protocol::parse_http_date(*date)) {
        clock_offset_seconds_ = *server - static_cast<std::int64_t>(std::time(nullptr));
    }
}

TransportResult Client::send(const std::string& method, const std::string& path,
                             const std::string& body, const std::string* token) {
    const std::string full_path = std::string(protocol::kPathPrefix) + path;
    for (int attempt = 0;; ++attempt) {
        const std::optional<std::string> nonce = random_nonce();
        if (!nonce) {
            log(RCA_LOG_ERROR, "the system's random generator failed");
            return {TransportError::network, {}};
        }
        const std::int64_t now =
            static_cast<std::int64_t>(std::time(nullptr)) + clock_offset_seconds_;
        const SignatureHeaders signature =
            sign_request(settings_.game_key, method, full_path, body, now, *nonce);

        HttpRequest request;
        request.method = method;
        request.url = settings_.api_base_url + full_path;
        request.body = body;
        request.timeout = kRequestTimeout;
        request.headers = {
            {"User-Agent", protocol::user_agent(settings_.game_id, settings_.game_version)},
            {"Accept", "application/json"},
            {"X-RCA-Key-Id", signature.key_id},
            {"X-RCA-Timestamp", signature.timestamp},
            {"X-RCA-Nonce", signature.nonce},
            {"X-RCA-Signature", signature.signature},
        };
        if (!body.empty()) {
            request.headers.push_back({"Content-Type", "application/json"});
        }
        if (token != nullptr) {
            request.headers.push_back({"Authorization", "Bearer " + *token});
        }

        TransportResult result = settings_.transport->send(request);
        if (result.ok()) {
            if (result.response.status == 401 && attempt == 0 &&
                protocol::problem_code(result.response) == "stale_request") {
                // Our clock is off: take the server's time from its Date header and sign again.
                update_clock_offset(result.response);
                continue;
            }
        } else if (result.error == TransportError::unsupported) {
            log(RCA_LOG_ERROR, "no HTTP stack available (on Linux, install libcurl)");
        }
        return result;
    }
}

void Client::require_update(const std::string& code) {
    Event event;
    event.type = RCA_EVENT_UPDATE_REQUIRED;
    event.number = code == "key_revoked" ? RCA_UPDATE_KEY_REVOKED : RCA_UPDATE_SDK_OUTDATED;
    log(RCA_LOG_ERROR, code == "key_revoked"
                           ? "this build's game key was replaced: the game needs an update"
                           : "this SDK version is no longer supported: the game needs an update");
    push_event(std::move(event));
}

void Client::finish_link_failed(rca_link_failure reason) {
    link_.reset();
    if (!linking_.exchange(false)) {
        return; // The game cancelled it: no event.
    }
    Event event;
    event.type = RCA_EVENT_LINK_FAILED;
    event.number = reason;
    push_event(std::move(event));
}

void Client::start_link(const std::string& device_name) {
    json::Value body = json::Value::object();
    body.set("gameId", settings_.game_id).set("deviceName", device_name);
    const TransportResult result = send("POST", "/link/start", json::serialize(body), nullptr);
    if (!result.ok()) {
        log(RCA_LOG_WARNING, "couldn't reach the platform to start a link");
        finish_link_failed(RCA_LINK_FAILURE_NETWORK);
        return;
    }

    const HttpResponse& response = result.response;
    const std::string code = protocol::problem_code(response);
    if (code == "key_revoked" || response.status == 426) {
        require_update(code);
        finish_link_failed(RCA_LINK_FAILURE_UPDATE_REQUIRED);
        return;
    }
    if (response.status == 429 || response.status >= 500) {
        log(RCA_LOG_WARNING,
            "the platform is busy or unavailable (HTTP " + std::to_string(response.status) + ")");
        finish_link_failed(RCA_LINK_FAILURE_NETWORK);
        return;
    }
    if (response.status != 201) {
        log(RCA_LOG_ERROR, "the platform refused to start a link (HTTP " +
                               std::to_string(response.status) + (code.empty() ? "" : ", " + code) +
                               "): check the game ID and key");
        finish_link_failed(RCA_LINK_FAILURE_ERROR);
        return;
    }

    const std::optional<json::Value> parsed = json::parse(response.body);
    const std::string* device_code = parsed ? string_field(*parsed, "deviceCode") : nullptr;
    const std::string* user_code = parsed ? string_field(*parsed, "userCode") : nullptr;
    const std::string* uri = parsed ? string_field(*parsed, "verificationUri") : nullptr;
    const std::string* uri_complete =
        parsed ? string_field(*parsed, "verificationUriComplete") : nullptr;
    const std::optional<std::int64_t> expires_in =
        parsed ? integer_field(*parsed, "expiresIn") : std::nullopt;
    const std::optional<std::int64_t> interval =
        parsed ? integer_field(*parsed, "interval") : std::nullopt;
    if (device_code == nullptr || user_code == nullptr || uri == nullptr || !expires_in ||
        !interval || *expires_in <= 0 || *interval < 0) {
        log(RCA_LOG_ERROR, "the platform's link response was malformed");
        finish_link_failed(RCA_LINK_FAILURE_ERROR);
        return;
    }
    if (!linking_) {
        return; // Cancelled while the request was in flight.
    }

    Link link;
    link.device_code = *device_code;
    link.interval = std::chrono::seconds(*interval);
    link.expires_at = Clock::now() + scaled(std::chrono::seconds(*expires_in));
    link.next_poll = Clock::now() + scaled(link.interval);
    link_ = std::move(link);

    Event event;
    event.type = RCA_EVENT_LINK_CODE;
    event.user_code = *user_code;
    event.verification_uri = *uri;
    event.verification_uri_complete = uri_complete != nullptr ? *uri_complete : *uri;
    event.number = static_cast<int>(std::min<std::int64_t>(*expires_in, 86400));
    push_event(std::move(event));
}

void Client::poll_link() {
    if (!link_) {
        return;
    }
    if (Clock::now() >= link_->expires_at) {
        finish_link_failed(RCA_LINK_FAILURE_EXPIRED);
        return;
    }
    json::Value body = json::Value::object();
    body.set("deviceCode", link_->device_code);
    const TransportResult result = send("POST", "/link/poll", json::serialize(body), nullptr);
    if (!link_) {
        return;
    }

    const auto retry_later = [&](std::optional<std::chrono::seconds> delay) {
        ++link_->failed_attempts;
        link_->next_poll =
            Clock::now() + (delay ? scaled(*delay) : backoff(link_->failed_attempts));
    };
    if (!result.ok()) {
        retry_later(std::nullopt); // Keep trying until the code expires.
        return;
    }

    const HttpResponse& response = result.response;
    const std::string code = protocol::problem_code(response);
    if (response.status == 200) {
        complete_link(response);
        return;
    }
    if (code == "authorization_pending") {
        link_->failed_attempts = 0;
        link_->next_poll = Clock::now() + scaled(link_->interval);
        return;
    }
    if (code == "slow_down") {
        link_->interval += kSlowDownStep;
        link_->next_poll = Clock::now() + scaled(link_->interval);
        return;
    }
    if (code == "expired_token") {
        finish_link_failed(RCA_LINK_FAILURE_EXPIRED);
        return;
    }
    if (code == "access_denied") {
        finish_link_failed(RCA_LINK_FAILURE_DENIED);
        return;
    }
    if (code == "key_revoked" || response.status == 426) {
        require_update(code);
        finish_link_failed(RCA_LINK_FAILURE_UPDATE_REQUIRED);
        return;
    }
    if (response.status == 429 || response.status >= 500) {
        retry_later(protocol::retry_after(response));
        return;
    }
    log(RCA_LOG_ERROR, "the platform refused the link (HTTP " + std::to_string(response.status) +
                           (code.empty() ? "" : ", " + code) + ")");
    finish_link_failed(RCA_LINK_FAILURE_ERROR);
}

void Client::complete_link(const HttpResponse& response) {
    const std::optional<json::Value> parsed = json::parse(response.body);
    const std::string* token = parsed ? string_field(*parsed, "playerToken") : nullptr;
    const json::Value* player = parsed ? parsed->find("player") : nullptr;
    const std::string* username = player != nullptr ? string_field(*player, "username") : nullptr;
    if (token == nullptr || token->empty() || username == nullptr) {
        log(RCA_LOG_ERROR, "the platform's link approval was malformed");
        finish_link_failed(RCA_LINK_FAILURE_ERROR);
        return;
    }
    if (settings_.data_folder &&
        !storage::save_token(*settings_.data_folder, settings_.game_id, *token)) {
        log(RCA_LOG_WARNING, "couldn't save the player token: the link will last only until the "
                             "game exits");
    }
    {
        const std::scoped_lock lock(mutex_);
        token_ = *token;
    }
    link_.reset();
    linked_ = true;
    linking_ = false;
    log(RCA_LOG_INFO, "linked to " + *username);
    Event event;
    event.type = RCA_EVENT_LINKED;
    event.username = *username;
    push_event(std::move(event));
}

std::string Client::current_token() {
    const std::scoped_lock lock(mutex_);
    return token_;
}

const std::string& Client::build_hash() {
    if (!build_hash_) {
        const std::optional<std::string> path =
            settings_.executable_path ? settings_.executable_path : current_executable_path();
        std::optional<std::string> hash = path ? file_sha256(*path) : std::nullopt;
        if (!hash) {
            log(RCA_LOG_WARNING, "couldn't read the game's executable to identify the build: "
                                 "unlocks will count as softcore");
            hash = std::string(64, '0');
        }
        build_hash_ = std::move(hash);
    }
    return *build_hash_;
}

void Client::sign_out() {
    {
        const std::scoped_lock lock(mutex_);
        secure_zero(token_.data(), token_.size());
        token_.clear();
    }
    linked_ = false;
    session_.reset();
    if (settings_.data_folder) {
        storage::delete_token(*settings_.data_folder, settings_.game_id);
    }
    log(RCA_LOG_WARNING, "the player's link was revoked: link again to keep earning achievements");
    Event event;
    event.type = RCA_EVENT_SIGNED_OUT;
    push_event(std::move(event));
}

void Client::session_failed(rca_session_failure reason) {
    session_.reset();
    Event event;
    event.type = RCA_EVENT_SESSION_FAILED;
    event.number = reason;
    push_event(std::move(event));
}

bool Client::handle_session_problem(const HttpResponse& response, const std::string& code) {
    if (code == "invalid_token") {
        sign_out();
        return true;
    }
    if (code == "key_revoked" || response.status == 426) {
        require_update(code);
        session_failed(RCA_SESSION_FAILURE_UPDATE_REQUIRED);
        return true;
    }
    if (code == "unknown_session" && session_) {
        // The platform lost the session (e.g. it ended long ago): start a new one.
        session_->id.clear();
        session_->next_start = Clock::now();
        log(RCA_LOG_INFO, "the platform no longer knows this session: starting a new one");
        return true;
    }
    return false;
}

void Client::retry_session_start(std::optional<std::chrono::seconds> delay) {
    if (!session_) {
        return;
    }
    ++session_->failed_attempts;
    session_->next_start =
        Clock::now() + (delay ? scaled(*delay) : backoff(session_->failed_attempts));
}

void Client::start_session() {
    if (!session_) {
        return;
    }
    const std::string token = current_token();
    const std::string& hash = build_hash();
    if (!session_) {
        return;
    }
    const std::string body =
        session::start_body(settings_.game_id, settings_.game_version, hash, session_->state,
                            session_->party_id, settings_.locale);
    const TransportResult result = send("POST", "/sessions", body, &token);
    if (!session_) {
        return;
    }
    if (!result.ok()) {
        retry_session_start(std::nullopt); // Keep trying while the game runs.
        return;
    }

    const HttpResponse& response = result.response;
    if (response.status == 429 || response.status >= 500) {
        retry_session_start(protocol::retry_after(response));
        return;
    }
    const std::string code = protocol::problem_code(response);
    if (response.status == 201) {
        std::optional<session::Started> started = session::parse_started(response.body);
        if (!started) {
            log(RCA_LOG_ERROR, "the platform's session response was malformed");
            session_failed(RCA_SESSION_FAILURE_ERROR);
            return;
        }
        session_->id = started->session_id;
        session_->hardcore = started->hardcore;
        session_->softcore_reasons = started->softcore_reasons;
        session_->heartbeat_interval = started->heartbeat_interval;
        session_->next_heartbeat = Clock::now() + scaled(session_->heartbeat_interval);
        session_->failed_attempts = 0;
        Event event;
        event.type = RCA_EVENT_SESSION_STARTED;
        event.hardcore = started->hardcore;
        event.softcore_reasons = started->softcore_reasons;
        event.username = std::move(started->username);
        event.achievements = std::move(started->achievements);
        push_event(std::move(event));
        return;
    }
    if (code != "unknown_session" && handle_session_problem(response, code)) {
        return;
    }
    if (code == "cannot_collect") {
        log(RCA_LOG_WARNING, "the player must confirm their email on the website before earning "
                             "achievements");
        session_failed(RCA_SESSION_FAILURE_CANNOT_COLLECT);
    } else if (code == "set_not_active") {
        log(RCA_LOG_INFO, "this game's achievements aren't live on the platform yet");
        session_failed(RCA_SESSION_FAILURE_SET_NOT_ACTIVE);
    } else {
        log(RCA_LOG_ERROR, "the platform refused the session (HTTP " +
                               std::to_string(response.status) + (code.empty() ? "" : ", " + code) +
                               "): check the game ID and key");
        session_failed(RCA_SESSION_FAILURE_ERROR);
    }
}

void Client::send_heartbeat() {
    if (!session_) {
        return;
    }
    const std::string path = "/sessions/" + session_->id + "/heartbeat";
    const std::string body = session::heartbeat_body(session_->presence);
    const std::string token = current_token();
    const TransportResult result = send("POST", path, body, &token);
    if (!session_) {
        return;
    }
    session_->next_heartbeat = Clock::now() + scaled(session_->heartbeat_interval);
    if (!result.ok() || result.response.status == 204 || result.response.status == 429 ||
        result.response.status >= 500) {
        return; // A missed heartbeat is retried at the next one.
    }
    const std::string code = protocol::problem_code(result.response);
    if (!handle_session_problem(result.response, code)) {
        log(RCA_LOG_WARNING, "the platform refused a heartbeat (HTTP " +
                                 std::to_string(result.response.status) + ")");
    }
}

void Client::send_update() {
    if (!session_) {
        return;
    }
    session_->update_pending = false;
    const std::string path = "/sessions/" + session_->id;
    const std::string body = session::update_body(session_->state);
    const std::string token = current_token();
    const TransportResult result = send("PATCH", path, body, &token);
    if (!session_) {
        return;
    }
    if (!result.ok() || result.response.status == 429 || result.response.status >= 500) {
        ++session_->failed_attempts;
        session_->update_pending = true;
        const std::optional<std::chrono::seconds> delay =
            result.ok() ? protocol::retry_after(result.response) : std::nullopt;
        session_->next_update =
            Clock::now() + (delay ? scaled(*delay) : backoff(session_->failed_attempts));
        return;
    }
    const std::string code = protocol::problem_code(result.response);
    if (result.response.status == 200) {
        session_->failed_attempts = 0;
        const std::optional<session::HardcoreStatus> status =
            session::parse_hardcore(result.response.body);
        if (status && (status->hardcore != session_->hardcore ||
                       status->softcore_reasons != session_->softcore_reasons)) {
            session_->hardcore = status->hardcore;
            session_->softcore_reasons = status->softcore_reasons;
            Event event;
            event.type = RCA_EVENT_HARDCORE_CHANGED;
            event.hardcore = status->hardcore;
            event.softcore_reasons = status->softcore_reasons;
            push_event(std::move(event));
        }
        return;
    }
    if (!handle_session_problem(result.response, code)) {
        log(RCA_LOG_WARNING, "the platform refused a toggle or mod update (HTTP " +
                                 std::to_string(result.response.status) + ")");
    }
}

void Client::end_session(const std::string* token) {
    if (!session_) {
        return;
    }
    if (!session_->id.empty()) {
        const std::string path = "/sessions/" + session_->id + "/end";
        const std::string current = token != nullptr ? *token : current_token();
        const TransportResult result = send("POST", path, {}, &current);
        if (!result.ok() || result.response.status != 204) {
            log(RCA_LOG_DEBUG, "couldn't confirm the session ended; the platform closes it "
                               "after its heartbeats stop");
        }
    }
    session_.reset();
}

void Client::revoke_token(const std::string& token) {
    const TransportResult result = send("DELETE", "/token", {}, &token);
    if (!result.ok() || (result.response.status != 204 && result.response.status != 401)) {
        log(RCA_LOG_DEBUG, "couldn't confirm the token was revoked; it was forgotten locally");
    }
}

} // namespace rca
