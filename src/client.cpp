#include "client.hpp"

#include "build_hash.hpp"
#include "crypto/hmac.hpp"
#include "json.hpp"
#include "protocol.hpp"
#include "random.hpp"
#include "session.hpp"
#include "storage.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <utility>

namespace rca {
namespace {

constexpr std::chrono::milliseconds kRequestTimeout{15000};
constexpr std::chrono::seconds kSlowDownStep{5};
constexpr std::chrono::seconds kMaxBackoff{60};
// The link values the SDK accepts (in seconds); the platform's are well inside them.
constexpr std::int64_t kMaxLinkInterval = 3600;
constexpr std::int64_t kMaxLinkExpiresIn = 86400;
// How long the worker rests after a step failed with an exception, so a repeating failure can't spin.
constexpr std::chrono::seconds kFailurePause{1};

const std::string* string_field(const json::Value& object, std::string_view name) {
    const json::Value* value = object.find(name);
    return value != nullptr ? value->as_string() : nullptr;
}

std::optional<std::int64_t> integer_field(const json::Value& object, std::string_view name) {
    const json::Value* value = object.find(name);
    return value != nullptr ? value->as_integer() : std::nullopt;
}

// Times come from this computer's clock: if it was ahead, move the session back to end now.
journal::OfflineSession ending_by(journal::OfflineSession session, std::int64_t now) {
    if (session.ended_at <= now) {
        return session;
    }
    const std::int64_t shift = session.ended_at - now;
    session.started_at -= shift;
    session.ended_at = now;
    for (session::Unlock& unlock : session.unlocks) {
        unlock.earned_at = protocol::format_rfc3339(
            protocol::parse_rfc3339(unlock.earned_at).value_or(now + shift) - shift);
    }
    return session;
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
    worker_ = std::thread([this] {
        try {
            run();
            // NOLINTNEXTLINE(bugprone-empty-catch): nothing left to report to; the game goes on.
        } catch (...) {
        }
    });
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
            commands_.emplace_back(CommandType::session_end);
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
        session_hardcore_ = current_event_.hardcore;
        out.data.session_started.hardcore = current_event_.hardcore ? 1 : 0;
        out.data.session_started.softcore_reasons = current_event_.softcore_reasons;
        out.data.session_started.username = current_event_.username.c_str();
        break;
    case RCA_EVENT_SESSION_FAILED:
        session_requested_ = false;
        out.data.session_failed.reason = static_cast<rca_session_failure>(current_event_.number);
        break;
    case RCA_EVENT_HARDCORE_CHANGED:
        session_hardcore_ = current_event_.hardcore;
        out.data.hardcore_changed.hardcore = current_event_.hardcore ? 1 : 0;
        out.data.hardcore_changed.softcore_reasons = current_event_.softcore_reasons;
        break;
    case RCA_EVENT_SIGNED_OUT:
        session_requested_ = false;
        break;
    case RCA_EVENT_UNLOCK_RESULT:
        // The player's progress only ever goes up: never lower a hardcore unlock to softcore.
        for (session::Achievement& achievement : achievements_) {
            if (achievement.api_key_name == current_event_.api_key_name) {
                achievement.state = std::max(achievement.state, current_event_.state);
                current_event_.state = achievement.state;
            }
        }
        out.data.unlock_result.api_key_name = current_event_.api_key_name.c_str();
        out.data.unlock_result.outcome = static_cast<rca_unlock_outcome>(current_event_.number);
        out.data.unlock_result.state = current_event_.state;
        break;
    case RCA_EVENT_UNLOCK_REJECTED:
        out.data.unlock_rejected.api_key_name = current_event_.api_key_name.c_str();
        out.data.unlock_rejected.reason = static_cast<rca_unlock_rejection>(current_event_.number);
        break;
    case RCA_EVENT_MEDAL_EARNED:
        out.data.medal_earned.api_key_name = current_event_.api_key_name.c_str();
        out.data.medal_earned.tier = static_cast<rca_medal_tier>(current_event_.number);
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
    Command command(CommandType::session_start, current_token());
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

rca_result Client::unlock(const std::string& api_key_name) {
    if (!session_requested_) {
        return RCA_ERROR_INVALID_STATE;
    }
    const session::Achievement* known = nullptr;
    for (const session::Achievement& achievement : achievements_) {
        if (achievement.api_key_name == api_key_name) {
            known = &achievement;
        }
    }
    if (!achievements_.empty() && known == nullptr) {
        return RCA_ERROR_UNKNOWN_ACHIEVEMENT;
    }
    // Nothing this session could change: answer at once instead of asking the platform.
    if (known != nullptr && (known->state == RCA_UNLOCK_HARDCORE ||
                             (known->state == RCA_UNLOCK_SOFTCORE && !session_hardcore_))) {
        Event event;
        event.type = RCA_EVENT_UNLOCK_RESULT;
        event.api_key_name = api_key_name;
        event.number = RCA_UNLOCK_OUTCOME_ALREADY;
        event.state = known->state;
        push_event(std::move(event));
        return RCA_OK;
    }
    Command command(CommandType::unlock);
    command.unlock.api_key_name = api_key_name;
    command.unlock.earned_at = protocol::format_rfc3339(
        static_cast<std::int64_t>(std::time(nullptr)) + clock_offset_seconds_.load());
    queue(std::move(command));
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

void Client::push_events(std::vector<Event> events) {
    const std::scoped_lock lock(mutex_);
    for (Event& event : events) {
        events_.push_back(std::move(event));
    }
}

// Worker thread ------------------------------------------------------------------------------

template <typename Step> bool Client::guarded(const Step& step) noexcept {
    const auto report = [this](const char* what) noexcept {
        try {
            log(RCA_LOG_ERROR, std::string("internal error, continuing: ") + what);
        } catch (...) { // NOLINT(bugprone-empty-catch): out of memory even for the log line.
        }
    };
    try {
        step();
        return true;
    } catch (const std::exception& exception) {
        report(exception.what());
    } catch (...) {
        report("unknown exception");
    }
    return false;
}

void Client::run() {
    guarded([this] { load_queue(); });
    std::unique_lock<std::mutex> lock(mutex_);
    const auto rest_after_failure = [&](bool ok) {
        if (!ok) {
            wake_.wait_for(lock, scaled(kFailurePause), [this] { return stopping_; });
        }
    };
    for (;;) {
        if (stopping_) {
            std::deque<Command> pending;
            pending.swap(commands_);
            lock.unlock();
            guarded([&] { shut_down(pending); });
            return;
        }
        if (!commands_.empty()) {
            const Command command = std::move(commands_.front());
            commands_.pop_front();
            lock.unlock();
            const bool ok = guarded([&] {
                handle(command);
                persist();
            });
            lock.lock();
            rest_after_failure(ok);
            continue;
        }
        const std::optional<Clock::time_point> due = next_due();
        if (due && Clock::now() >= *due) {
            lock.unlock();
            const bool ok = guarded([this] {
                do_due_work();
                persist();
            });
            lock.lock();
            rest_after_failure(ok);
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
    /** What the game already asked for still goes out, in the order it asked: unlocks, state
     *  changes, ending the session, revoking a token. Nothing new starts (no link, no session).
    **/
    for (const Command& command : pending) {
        if (command.type != CommandType::link_begin && command.type != CommandType::link_cancel &&
            command.type != CommandType::session_start) {
            handle(command);
        }
    }
    if (session_) {
        end_session();
    }
    persist();
    const std::size_t waiting = waiting_unlocks();
    if (waiting == 0) {
        return;
    }
    if (queue_lock_) {
        log(RCA_LOG_INFO, std::to_string(waiting) +
                              " unlock(s) are kept on disk and sent the next time the game runs");
    } else {
        log(RCA_LOG_WARNING, std::to_string(waiting) + " unlock(s) couldn't be sent before the "
                                                       "game exited and were lost");
    }
}

std::optional<Client::Clock::time_point> Client::next_due() const {
    std::optional<Clock::time_point> due;
    const auto consider = [&](Clock::time_point when) {
        if (when != kHeld && (!due || when < *due)) {
            due = when;
        }
    };
    if (link_) {
        consider(link_->next_poll);
    }
    if (session_ && !session_->refused) {
        if (!session_->is_accepted()) {
            consider(session_->next_start);
        } else {
            consider(session_->next_heartbeat);
            if (!session_->accepted.items.empty()) {
                consider(session_->next_send);
            }
        }
    }
    for (const Replay& replay : replays_) {
        consider(replay.next_send);
    }
    for (const OfflineBatch& batch : offline_batches_) {
        consider(batch.next_try);
    }
    return due;
}

void Client::do_due_work() {
    const Clock::time_point now = Clock::now();
    if (link_ && now >= link_->next_poll) {
        poll_link();
        return;
    }
    for (OfflineBatch& batch : offline_batches_) {
        if (batch.next_try != kHeld && now >= batch.next_try) {
            send_offline_batch(batch);
            return;
        }
    }
    for (Replay& replay : replays_) {
        if (replay.next_send != kHeld && now >= replay.next_send) {
            send_replay(replay);
            return;
        }
    }
    if (!session_ || session_->refused) {
        return;
    }
    if (!session_->is_accepted()) {
        if (now >= session_->next_start) {
            start_session();
        }
        return;
    }
    if (!session_->accepted.items.empty() && now >= session_->next_send) {
        send_outbox();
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
        begin_session(command);
        break;
    case CommandType::session_toggle:
    case CommandType::session_mods:
        if (session_) {
            if (command.type == CommandType::session_toggle) {
                session::set_toggle(session_->state, command.text, command.enabled);
            } else {
                session_->state.mods = command.state.mods;
            }
            session_->before.state = session_->state;
            // Before the platform accepts the session, the start request carries the state.
            if (session_->is_accepted()) {
                session_->accepted.state = session_->state;
                session_->accepted.items.push_back({true, {}, session_->state});
            }
        }
        break;
    case CommandType::unlock:
        if (!session_) {
            log(RCA_LOG_DEBUG, "an unlock arrived after its session ended and was dropped");
        } else if (session_->is_accepted()) {
            session_->accepted.items.push_back({false, command.unlock, {}});
        } else {
            session_->before.unlocks.push_back(command.unlock);
        }
        break;
    case CommandType::presence:
        if (session_) {
            session_->presence = command.presence;
        }
        break;
    case CommandType::session_end:
        end_session();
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
        !interval || *expires_in < 1 || *expires_in > kMaxLinkExpiresIn || *interval < 1 ||
        *interval > kMaxLinkInterval) {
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
    event.number = static_cast<int>(*expires_in);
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
    std::string token;
    {
        const std::scoped_lock lock(mutex_);
        token = token_;
        secure_zero(token_.data(), token_.size());
        token_.clear();
    }
    linked_ = false;
    if (session_) {
        discard_token(session_->token, "its link was revoked");
    }
    discard_token(token, "its link was revoked");
    session_.reset();
    if (settings_.data_folder) {
        storage::delete_token(*settings_.data_folder, settings_.game_id);
    }
    secure_zero(token.data(), token.size());
    log(RCA_LOG_WARNING, "the player's link was revoked: link again to keep earning achievements");
    Event event;
    event.type = RCA_EVENT_SIGNED_OUT;
    push_event(std::move(event));
}

void Client::session_failed(rca_session_failure reason) {
    if (session_) {
        hold_accepted();
        session_->refused = true; // What it earns from now on goes offline when it ends.
    }
    Event event;
    event.type = RCA_EVENT_SESSION_FAILED;
    event.number = reason;
    push_event(std::move(event));
}

std::optional<Client::Answer> Client::session_problem(const HttpResponse& response,
                                                      const std::string& code) {
    if (code == "invalid_token") {
        return Answer::invalid_token;
    }
    if (code == "key_revoked" || response.status == 426) {
        require_update(code);
        return Answer::update_required;
    }
    if (code == "unknown_session" || code == "session_expired") {
        return Answer::gone;
    }
    if (code == "cannot_collect") {
        return Answer::cannot_collect;
    }
    return std::nullopt;
}

void Client::handle_live_problem(Answer answer) {
    switch (answer) {
    case Answer::invalid_token:
        sign_out();
        break;
    case Answer::update_required:
        session_failed(RCA_SESSION_FAILURE_UPDATE_REQUIRED);
        break;
    case Answer::gone:
        abandon_to_offline();
        break;
    case Answer::cannot_collect:
        log(RCA_LOG_WARNING, "the player must confirm their email on the website before earning "
                             "achievements");
        session_failed(RCA_SESSION_FAILURE_CANNOT_COLLECT);
        break;
    case Answer::sent:
    case Answer::retry:
        break;
    }
}

std::int64_t Client::server_now() const {
    return static_cast<std::int64_t>(std::time(nullptr)) + clock_offset_seconds_.load();
}

journal::OfflineSession Client::new_segment(const std::string& token, const session::State& state) {
    journal::OfflineSession segment;
    segment.session_id = random_uuid_v4().value_or("");
    segment.token = token;
    segment.game_version = settings_.game_version;
    segment.build_hash = build_hash();
    segment.state = state;
    segment.started_at = server_now();
    return segment;
}

void Client::begin_session(const Command& command) {
    if (session_) {
        end_session(); // A session the platform refused: what it earned goes offline.
    }
    Session started;
    started.token = command.text;
    started.state = command.state;
    started.party_id = command.party_id;
    started.before = new_segment(started.token, started.state);
    session_ = std::move(started);
    start_session();
}

void Client::queue_offline(journal::OfflineSession session, bool held) {
    if (session.unlocks.empty()) {
        return;
    }
    offline_batches_.push_back({std::move(session), held ? kHeld : Clock::now(), 0});
    wake_.notify_all();
}

void Client::close_before(std::int64_t ended_at) {
    if (!session_) {
        return;
    }
    journal::OfflineSession& before = session_->before;
    before.ended_at = ended_at;
    for (const session::Unlock& unlock : before.unlocks) {
        before.ended_at =
            std::max(before.ended_at, protocol::parse_rfc3339(unlock.earned_at).value_or(0));
    }
    // A refused session's unlocks would be refused the same way: they wait for a better moment.
    queue_offline(std::move(before), session_->refused);
    before = new_segment(session_->token, session_->state);
}

void Client::abandon_to_offline() {
    if (!session_) {
        return;
    }
    const journal::AcceptedSession& accepted = session_->accepted;
    journal::OfflineSession batch = new_segment(accepted.token, accepted.state);
    batch.game_version = accepted.game_version;
    batch.build_hash = accepted.build_hash;
    batch.started_at = accepted.started_at;
    batch.ended_at = server_now();
    for (const journal::Outgoing& item : accepted.items) {
        if (!item.is_update) {
            batch.unlocks.push_back(item.unlock);
        }
    }
    queue_offline(std::move(batch), false);
    // A new session starts; what's earned until the platform accepts it is offline again.
    session_->accepted = {};
    session_->before = new_segment(session_->token, session_->state);
    session_->next_start = Clock::now();
    log(RCA_LOG_INFO, "the platform no longer takes this session: starting a new one");
}

// What the running session still has to send waits for the next start, or the next session.
void Client::hold_accepted() {
    if (session_ && session_->is_accepted() && !session_->accepted.items.empty()) {
        replays_.push_back({std::move(session_->accepted), kHeld, 0});
    }
    if (session_) {
        session_->accepted = {};
    }
}

void Client::release_held() {
    const Clock::time_point now = Clock::now();
    for (Replay& replay : replays_) {
        if (replay.next_send == kHeld) {
            replay.next_send = now;
        }
    }
    for (OfflineBatch& batch : offline_batches_) {
        if (batch.next_try == kHeld) {
            batch.next_try = now;
        }
    }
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
    if (!session_ || session_->refused) {
        return;
    }
    const std::string token = session_->token;
    const std::string& hash = build_hash();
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
        update_clock_offset(response);
        // What was earned before this moment, the platform never saw: it goes offline.
        close_before(server_now());
        session_->accepted.session_id = started->session_id;
        session_->accepted.token = token;
        session_->accepted.game_version = settings_.game_version;
        session_->accepted.build_hash = hash;
        session_->accepted.state = session_->state;
        session_->accepted.started_at = server_now();
        session_->hardcore = started->hardcore;
        session_->softcore_reasons = started->softcore_reasons;
        session_->heartbeat_interval = started->heartbeat_interval;
        session_->next_heartbeat = Clock::now() + scaled(session_->heartbeat_interval);
        session_->next_send = Clock::now();
        session_->failed_attempts = 0;
        release_held(); // The account can earn achievements now: retry what was waiting.
        Event event;
        event.type = RCA_EVENT_SESSION_STARTED;
        event.hardcore = started->hardcore;
        event.softcore_reasons = started->softcore_reasons;
        event.username = std::move(started->username);
        event.achievements = std::move(started->achievements);
        push_event(std::move(event));
        return;
    }
    const std::optional<Answer> problem = session_problem(response, code);
    if (problem == Answer::invalid_token) {
        sign_out();
    } else if (problem == Answer::update_required) {
        session_failed(RCA_SESSION_FAILURE_UPDATE_REQUIRED);
    } else if (code == "cannot_collect") {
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
    const std::string path = "/sessions/" + session_->accepted.session_id + "/heartbeat";
    const std::string body = session::heartbeat_body(session_->presence);
    const std::string token = session_->token;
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
    if (const std::optional<Answer> problem = session_problem(result.response, code)) {
        handle_live_problem(*problem);
    } else {
        log(RCA_LOG_WARNING, "the platform refused a heartbeat (HTTP " +
                                 std::to_string(result.response.status) + ")");
    }
}

Client::Answer Client::deliver(journal::AcceptedSession& session, const journal::Outgoing& item,
                               bool live) {
    const std::string token = session.token;
    const std::string path = "/sessions/" + session.session_id;
    const TransportResult result =
        item.is_update ? send("PATCH", path, session::update_body(item.state), &token)
                       : send("POST", path + "/unlocks", session::unlock_body(item.unlock), &token);
    if (!result.ok()) {
        return Answer::retry;
    }
    const HttpResponse& response = result.response;
    if (response.status == 429 || response.status >= 500) {
        retry_after_ = protocol::retry_after(response);
        return Answer::retry;
    }
    const std::string code = protocol::problem_code(response);
    if (response.status == 200 && item.is_update) {
        const std::optional<session::HardcoreStatus> status =
            session::parse_hardcore(response.body);
        if (live && status && session_ &&
            (status->hardcore != session_->hardcore ||
             status->softcore_reasons != session_->softcore_reasons)) {
            session_->hardcore = status->hardcore;
            session_->softcore_reasons = status->softcore_reasons;
            Event event;
            event.type = RCA_EVENT_HARDCORE_CHANGED;
            event.hardcore = status->hardcore;
            event.softcore_reasons = status->softcore_reasons;
            push_event(std::move(event));
        }
        return Answer::sent;
    }
    if (response.status == 200) {
        if (const std::optional<session::UnlockResult> parsed =
                session::parse_unlock_result(response.body)) {
            report_unlock(*parsed);
        } else {
            log(RCA_LOG_ERROR, "the platform's unlock response was malformed");
            reject_unlock(item.unlock.api_key_name, RCA_UNLOCK_REJECTED_ERROR);
        }
        return Answer::sent;
    }
    if (code == "unknown_achievement" && !item.is_update) {
        log(RCA_LOG_WARNING,
            "the platform doesn't know the achievement " + item.unlock.api_key_name);
        reject_unlock(item.unlock.api_key_name, RCA_UNLOCK_REJECTED_UNKNOWN_ACHIEVEMENT);
        return Answer::sent;
    }
    if (const std::optional<Answer> problem = session_problem(response, code)) {
        return *problem;
    }
    if (item.is_update) {
        log(RCA_LOG_WARNING, "the platform refused a toggle or mod update (HTTP " +
                                 std::to_string(response.status) + ")");
    } else {
        log(RCA_LOG_ERROR, "the platform refused the unlock of " + item.unlock.api_key_name +
                               " (HTTP " + std::to_string(response.status) +
                               (code.empty() ? "" : ", " + code) + ")");
        reject_unlock(item.unlock.api_key_name, RCA_UNLOCK_REJECTED_ERROR);
    }
    return Answer::sent;
}

void Client::send_outbox() {
    if (!session_ || session_->accepted.items.empty()) {
        return;
    }
    const journal::Outgoing item = session_->accepted.items.front();
    retry_after_.reset();
    const Answer answer = deliver(session_->accepted, item, true);
    if (!session_) {
        return;
    }
    if (answer == Answer::sent) {
        session_->accepted.items.pop_front();
        session_->send_attempts = 0;
        session_->next_send = Clock::now();
    } else if (answer == Answer::retry) {
        ++session_->send_attempts;
        session_->next_send = Clock::now() + (retry_after_ ? scaled(*retry_after_)
                                                           : backoff(session_->send_attempts));
    } else {
        handle_live_problem(answer);
    }
}

void Client::send_replay(Replay& replay) {
    if (replay.session.items.empty()) {
        replay.next_send = kHeld;
        return;
    }
    const std::string session_id = replay.session.session_id;
    const std::string token = replay.session.token;
    const journal::Outgoing item = replay.session.items.front();
    retry_after_.reset();
    const Answer answer = deliver(replay.session, item, false);
    const auto found = std::find_if(replays_.begin(), replays_.end(), [&](const Replay& entry) {
        return entry.session.session_id == session_id;
    });
    if (found == replays_.end()) {
        return;
    }
    switch (answer) {
    case Answer::sent:
        found->session.items.pop_front();
        found->attempts = 0;
        found->next_send = Clock::now();
        if (found->session.items.empty()) {
            replays_.erase(found);
        }
        break;
    case Answer::retry:
        ++found->attempts;
        found->next_send =
            Clock::now() + (retry_after_ ? scaled(*retry_after_) : backoff(found->attempts));
        break;
    case Answer::gone: {
        // Too late for its session: what's left goes as an offline session (softcore).
        journal::OfflineSession batch = new_segment(token, found->session.state);
        batch.game_version = found->session.game_version;
        batch.build_hash = found->session.build_hash;
        batch.started_at = found->session.started_at;
        batch.ended_at = server_now();
        for (const journal::Outgoing& rest : found->session.items) {
            if (!rest.is_update) {
                batch.unlocks.push_back(rest.unlock);
            }
        }
        replays_.erase(found);
        queue_offline(std::move(batch), false);
        break;
    }
    case Answer::invalid_token:
        discard_token(token, "its link was revoked");
        if (token == current_token()) {
            sign_out();
        }
        break;
    case Answer::cannot_collect:
    case Answer::update_required:
        found->next_send = kHeld;
        break;
    }
}

void Client::send_offline_batch(OfflineBatch& batch) {
    const journal::OfflineSession session = ending_by(batch.session, server_now());
    const std::string body = session::offline_body(
        session.session_id, settings_.game_id, session.game_version, session.build_hash,
        session.state, protocol::format_rfc3339(session.started_at),
        protocol::format_rfc3339(session.ended_at), session.unlocks);
    const std::string token = session.token;
    const TransportResult result = send("POST", "/offline-sessions", body, &token);
    if (!result.ok() || result.response.status == 429 || result.response.status >= 500) {
        ++batch.attempts;
        const std::optional<std::chrono::seconds> delay =
            result.ok() ? protocol::retry_after(result.response) : std::nullopt;
        batch.next_try = Clock::now() + (delay ? scaled(*delay) : backoff(batch.attempts));
        return;
    }
    const HttpResponse& response = result.response;
    const std::string code = protocol::problem_code(response);
    if (code == "cannot_collect" || code == "set_not_active" || code == "key_revoked" ||
        response.status == 426) {
        if (code == "key_revoked" || response.status == 426) {
            require_update(code);
        }
        batch.next_try = kHeld; // It may be accepted later: keep it.
        return;
    }
    const std::string session_id = batch.session.session_id;
    const auto done = std::find_if(
        offline_batches_.begin(), offline_batches_.end(),
        [&](const OfflineBatch& entry) { return entry.session.session_id == session_id; });
    if (code == "invalid_token") {
        discard_token(token, "its link was revoked");
        if (token == current_token()) {
            sign_out();
        }
        return;
    }
    if (done == offline_batches_.end()) {
        return;
    }
    const std::vector<session::Unlock> unlocks = done->session.unlocks;
    offline_batches_.erase(done);
    if (response.status == 200 && report_offline_results(response.body)) {
        return;
    }
    log(RCA_LOG_ERROR, "the platform refused unlocks sent as an offline session (HTTP " +
                           std::to_string(response.status) + (code.empty() ? "" : ", " + code) +
                           ")");
    for (const session::Unlock& unlock : unlocks) {
        reject_unlock(unlock.api_key_name, RCA_UNLOCK_REJECTED_ERROR);
    }
}

bool Client::report_offline_results(const std::string& body) {
    const std::optional<std::vector<session::UnlockResult>> results =
        session::parse_offline_results(body);
    if (!results) {
        return false;
    }
    for (const session::UnlockResult& row : *results) {
        if (row.result == "unknown_achievement") {
            reject_unlock(row.api_key_name, RCA_UNLOCK_REJECTED_UNKNOWN_ACHIEVEMENT);
        } else {
            report_unlock(row);
        }
    }
    return true;
}

void Client::report_unlock(const session::UnlockResult& result) {
    Event event;
    event.type = RCA_EVENT_UNLOCK_RESULT;
    event.api_key_name = result.api_key_name;
    if (result.result == "unlocked") {
        event.number = RCA_UNLOCK_OUTCOME_UNLOCKED;
    } else if (result.result == "upgraded") {
        event.number = RCA_UNLOCK_OUTCOME_UPGRADED;
    } else {
        event.number = RCA_UNLOCK_OUTCOME_ALREADY;
    }
    event.state = result.mode;
    if (!result.medal) {
        push_event(std::move(event));
        return;
    }
    // The medal follows its unlock's result directly, as the API promises.
    Event medal;
    medal.type = RCA_EVENT_MEDAL_EARNED;
    medal.api_key_name = result.api_key_name;
    medal.number = *result.medal;
    std::vector<Event> events;
    events.push_back(std::move(event));
    events.push_back(std::move(medal));
    push_events(std::move(events));
}

void Client::reject_unlock(const std::string& api_key_name, rca_unlock_rejection reason) {
    Event event;
    event.type = RCA_EVENT_UNLOCK_REJECTED;
    event.api_key_name = api_key_name;
    event.number = reason;
    push_event(std::move(event));
}

void Client::end_session() {
    if (!session_) {
        return;
    }
    if (session_->is_accepted()) {
        /** One attempt each for what's still waiting, with the session's own token (after
         *  rca_unlink() the client has already forgotten it). The rest is sent later.
        **/
        while (session_ && session_->is_accepted() && !session_->accepted.items.empty()) {
            retry_after_.reset();
            const Answer answer =
                deliver(session_->accepted, session_->accepted.items.front(), true);
            if (!session_) {
                return;
            }
            if (answer == Answer::sent) {
                session_->accepted.items.pop_front();
            } else if (answer == Answer::retry) {
                break;
            } else {
                handle_live_problem(answer);
            }
        }
        if (!session_) {
            return;
        }
        if (session_->is_accepted()) {
            const std::string path = "/sessions/" + session_->accepted.session_id + "/end";
            const std::string token = session_->token;
            const TransportResult result = send("POST", path, {}, &token);
            if (!result.ok() || result.response.status != 204) {
                log(RCA_LOG_DEBUG, "couldn't confirm the session ended; the platform closes it "
                                   "after its heartbeats stop");
            }
        }
        if (session_ && session_->is_accepted() && !session_->accepted.items.empty()) {
            replays_.push_back({std::move(session_->accepted), Clock::now() + backoff(1), 0});
        }
    }
    if (session_) {
        close_before(server_now());
    }
    session_.reset();
}

// Sends what was earned with `token` once more, before that link goes away.
void Client::flush_token(const std::string& token) {
    std::vector<std::string> batches;
    for (const OfflineBatch& batch : offline_batches_) {
        if (batch.session.token == token) {
            batches.push_back(batch.session.session_id);
        }
    }
    for (const std::string& id : batches) {
        const auto found =
            std::find_if(offline_batches_.begin(), offline_batches_.end(),
                         [&](const OfflineBatch& batch) { return batch.session.session_id == id; });
        if (found != offline_batches_.end()) {
            send_offline_batch(*found);
        }
    }
    std::vector<std::string> sessions;
    for (const Replay& replay : replays_) {
        if (replay.session.token == token) {
            sessions.push_back(replay.session.session_id);
        }
    }
    for (const std::string& id : sessions) {
        for (;;) {
            const auto found =
                std::find_if(replays_.begin(), replays_.end(),
                             [&](const Replay& replay) { return replay.session.session_id == id; });
            if (found == replays_.end() || found->next_send == kHeld) {
                break;
            }
            const std::size_t before = found->session.items.size();
            send_replay(*found);
            const auto after =
                std::find_if(replays_.begin(), replays_.end(),
                             [&](const Replay& replay) { return replay.session.session_id == id; });
            if (after == replays_.end() || after->session.items.size() == before) {
                break; // Sent, or no progress (offline, held): stop here.
            }
        }
    }
}

// Deletes what was earned with `token`: it's never sent with another player's link.
void Client::discard_token(const std::string& token, const char* why) {
    if (token.empty()) {
        return;
    }
    std::size_t discarded = 0;
    const auto count_items = [&](const journal::AcceptedSession& session) {
        for (const journal::Outgoing& item : session.items) {
            discarded += item.is_update ? 0 : 1;
        }
    };
    for (auto replay = replays_.begin(); replay != replays_.end();) {
        if (replay->session.token == token) {
            count_items(replay->session);
            replay = replays_.erase(replay);
        } else {
            ++replay;
        }
    }
    for (auto batch = offline_batches_.begin(); batch != offline_batches_.end();) {
        if (batch->session.token == token) {
            discarded += batch->session.unlocks.size();
            batch = offline_batches_.erase(batch);
        } else {
            ++batch;
        }
    }
    if (session_ && session_->token == token) {
        count_items(session_->accepted);
        discarded += session_->before.unlocks.size();
        session_->accepted.items.clear();
        session_->before.unlocks.clear();
    }
    if (discarded > 0) {
        log(RCA_LOG_WARNING,
            std::to_string(discarded) + " unlock(s) not sent yet were discarded: " + why);
    }
}

void Client::revoke_token(const std::string& token) {
    flush_token(token);
    discard_token(token, "the player unlinked the game");
    const TransportResult result = send("DELETE", "/token", {}, &token);
    if (!result.ok() || (result.response.status != 204 && result.response.status != 401)) {
        log(RCA_LOG_DEBUG, "couldn't confirm the token was revoked; it was forgotten locally");
    }
}

// The unlock queue on disk -------------------------------------------------------------------

void Client::load_queue() {
    if (!settings_.data_folder) {
        return;
    }
    const std::string& folder = *settings_.data_folder;
    queue_lock_ = storage::FileLock::acquire(folder, settings_.game_id, journal::kLockFileName);
    if (!queue_lock_) {
        log(RCA_LOG_WARNING, "another copy of the game is using the unlock queue: this copy keeps "
                             "its unlocks in memory until it exits");
        return;
    }
    const std::string file_name(journal::kFileName);
    storage::remove_file(folder, settings_.game_id,
                         file_name + ".tmp"); // From an interrupted write.
    const std::optional<std::string> text =
        storage::read_file(folder, settings_.game_id, journal::kFileName);
    if (!text) {
        return;
    }
    std::optional<journal::Contents> contents = journal::read(*text);
    if (!contents) {
        storage::rename_file(folder, settings_.game_id, journal::kFileName,
                             journal::kCorruptFileName);
        log(RCA_LOG_WARNING, "the unlock queue on disk was damaged and was set aside; unlocks it "
                             "held can't be sent");
        return;
    }
    persisted_ = *text;
    persisted_offset_ = contents->clock_offset;
    clock_offset_seconds_ = contents->clock_offset;
    const Clock::time_point now = Clock::now();
    for (journal::AcceptedSession& session : contents->accepted) {
        replays_.push_back({std::move(session), now, 0});
    }
    for (journal::OfflineSession& session : contents->offline) {
        if (session.ended_at == 0) {
            // The game stopped before the platform accepted this session: it ends at its last unlock.
            session.ended_at = session.started_at;
            for (const session::Unlock& unlock : session.unlocks) {
                session.ended_at = std::max(session.ended_at,
                                            protocol::parse_rfc3339(unlock.earned_at).value_or(0));
            }
        }
        offline_batches_.push_back({std::move(session), now, 0});
    }
    const std::size_t waiting = waiting_unlocks();
    if (waiting > 0) {
        log(RCA_LOG_INFO, std::to_string(waiting) + " unlock(s) from an earlier run will be sent");
    }
}

void Client::persist() {
    if (!queue_lock_ || !settings_.data_folder) {
        return;
    }
    journal::Contents contents;
    for (const Replay& replay : replays_) {
        contents.accepted.push_back(replay.session);
    }
    for (const OfflineBatch& batch : offline_batches_) {
        contents.offline.push_back(batch.session);
    }
    if (session_) {
        if (session_->is_accepted() && !session_->accepted.items.empty()) {
            contents.accepted.push_back(session_->accepted);
        }
        if (!session_->before.unlocks.empty()) {
            contents.offline.push_back(session_->before); // ended_at 0: still open.
        }
    }
    const std::string& folder = *settings_.data_folder;
    if (contents.empty()) {
        if (!persisted_.empty()) {
            storage::remove_file(folder, settings_.game_id, journal::kFileName);
            persisted_.clear();
        }
        return;
    }
    // The clock offset alone changes with every answer: rewrite the file only when it moved far.
    const std::int64_t offset = clock_offset_seconds_.load();
    contents.clock_offset = persisted_offset_;
    if (journal::write(contents) == persisted_ && std::abs(offset - persisted_offset_) < 60) {
        return;
    }
    contents.clock_offset = offset;
    std::string text = journal::write(contents);
    if (!storage::write_file_atomically(folder, settings_.game_id, journal::kFileName, text)) {
        log(RCA_LOG_WARNING, "couldn't write the unlock queue to disk");
        return;
    }
    persisted_ = std::move(text);
    persisted_offset_ = offset;
}

std::size_t Client::waiting_unlocks() const {
    std::size_t count = 0;
    const auto count_items = [&](const journal::AcceptedSession& session) {
        for (const journal::Outgoing& item : session.items) {
            count += item.is_update ? 0 : 1;
        }
    };
    for (const Replay& replay : replays_) {
        count_items(replay.session);
    }
    for (const OfflineBatch& batch : offline_batches_) {
        count += batch.session.unlocks.size();
    }
    if (session_) {
        count_items(session_->accepted);
        count += session_->before.unlocks.size();
    }
    return count;
}
} // namespace rca
