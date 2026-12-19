#ifndef RCA_CLIENT_HPP
#define RCA_CLIENT_HPP

#include "journal.hpp"
#include "rca/rca.h"
#include "session.hpp"
#include "signing.hpp"
#include "storage.hpp"
#include "transport/transport.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace rca {

// Everything a client needs, already validated by rca_client_create().
struct ClientSettings {
    std::string game_id;
    GameKey game_key;
    std::string game_version;
    std::string api_base_url;
    std::optional<std::string> data_folder; // Nothing: the token is kept in memory only.
    rca_log_callback log = nullptr;
    void* log_user_data = nullptr;
    rca_log_level log_level = RCA_LOG_INFO;
    std::unique_ptr<Transport> transport;
    /** Multiplies every wait (link polling, retries). Tests use a small value so waits of seconds
     *  take milliseconds; it is always 1 in the SDK.
    **/
    double time_scale = 1.0;
    std::optional<std::string> executable_path; // Nothing: the running process's executable.
    std::string locale = "en";
};

/** The SDK client behind the C API. Public functions run on the game's thread and only queue
 *  commands; one worker thread does all networking and queues events and log lines, which
 *  poll() hands to the game.
**/
class Client {
  public:
    explicit Client(ClientSettings settings);
    Client(const Client&) = delete;
    Client(Client&&) = delete;
    Client& operator=(const Client&) = delete;
    Client& operator=(Client&&) = delete;
    ~Client();

    rca_result link_begin(std::string device_name);
    rca_result link_cancel();
    rca_result unlink();
    [[nodiscard]] bool is_linked() const {
        return linked_.load();
    }
    bool poll(rca_event& out);

    rca_result session_start(session::State state, std::optional<std::string> party_id);
    rca_result session_set_toggle(std::string key, bool enabled);
    rca_result session_set_mods(std::vector<session::Mod> mods);
    rca_result presence_set(session::Presence presence);
    rca_result session_end();
    rca_result unlock(const std::string& api_key_name);

    // The achievement list from the latest SESSION_STARTED that poll() returned (game thread).
    [[nodiscard]] const std::vector<session::Achievement>& achievements() const {
        return achievements_;
    }
    [[nodiscard]] rca_unlock_state unlock_state_of(std::string_view api_key_name) const;

    // Queues a log line for the next poll(); usable from any thread.
    void log(rca_log_level level, std::string message);

  private:
    using Clock = std::chrono::steady_clock;

    enum class CommandType : std::uint8_t {
        link_begin,
        link_cancel,
        revoke_token,
        session_start,
        session_toggle,
        session_mods,
        presence,
        session_end,
        unlock,
    };
    struct Command {
        explicit Command(CommandType command_type, std::string command_text = {})
            : type(command_type), text(std::move(command_text)) {}

        CommandType type;
        std::string text; // Device name, token, or toggle key.
        bool enabled = false;
        session::State state;
        std::optional<std::string> party_id;
        session::Presence presence;
        session::Unlock unlock;
    };

    struct Event {
        rca_event_type type = RCA_EVENT_LINK_CODE;
        std::string user_code;
        std::string verification_uri;
        std::string verification_uri_complete;
        std::string username;
        int number = 0; // expires_in_seconds, the failure / update reason, or the medal tier.
        bool hardcore = false;
        unsigned softcore_reasons = 0;
        std::vector<session::Achievement> achievements;
        std::string api_key_name;
        rca_unlock_state state = RCA_UNLOCK_NONE;
    };

    struct LogLine {
        rca_log_level level;
        std::string message;
    };

    struct Link {
        std::string device_code;
        std::chrono::seconds interval{5};
        Clock::time_point expires_at;
        Clock::time_point next_poll;
        int failed_attempts = 0;
    };

    // Not due again until the next start or the next session the platform accepts.
    static constexpr Clock::time_point kHeld = Clock::time_point::max();

    // The worker's view of the running session.
    struct Session {
        /** The player token the session was started with. Every request of the session uses it,
         *  so signing out affects only later sessions, never what was already earned.
        **/
        std::string token;
        session::State state;
        std::optional<std::string> party_id;
        session::Presence presence;
        bool hardcore = false;
        unsigned softcore_reasons = 0;
        bool refused = false; // The platform refused to start it: no more attempts.
        std::chrono::seconds heartbeat_interval{45};
        Clock::time_point next_start; // While not accepted: the next attempt.
        Clock::time_point next_heartbeat;
        int failed_attempts = 0;

        /** Unlocks earned before the platform accepted the session. The platform never saw that
         *  part of it, so they are sent as an offline session (softcore).
        **/
        journal::OfflineSession before;

        /** Once accepted (`accepted.session_id` set): unlocks and toggle/mod updates in the order
         *  they happened in the game. They are sent in that order, so the platform judges each
         *  unlock against the state it was earned in; each update keeps the state of its moment.
        **/
        journal::AcceptedSession accepted;
        Clock::time_point next_send;
        int send_attempts = 0;

        [[nodiscard]] bool is_accepted() const {
            return !accepted.session_id.empty();
        }
    };

    // What an earlier session (or an earlier run) still has to send to its platform session.
    struct Replay {
        journal::AcceptedSession session;
        Clock::time_point next_send;
        int attempts = 0;
    };

    // A session sent with POST /offline-sessions (always softcore).
    struct OfflineBatch {
        journal::OfflineSession session;
        Clock::time_point next_try;
        int attempts = 0;
    };

    // How the platform answered one unlock or update of an accepted session.
    enum class Answer : std::uint8_t {
        sent,            // Done (recorded, or refused for good and reported): move on.
        retry,           // Not now: try again later, keeping the order.
        gone,            // The platform no longer takes the session: its unlocks go offline.
        invalid_token,   // The token was revoked.
        cannot_collect,  // The account can't earn achievements yet.
        update_required, // The game key or the SDK is no longer accepted.
    };

    void queue(Command command);

    // Worker thread.
    void shut_down(const std::deque<Command>& pending);
    [[nodiscard]] std::optional<Clock::time_point> next_due() const;
    void do_due_work();
    void begin_session(const Command& command);
    void start_session();
    void retry_session_start(std::optional<std::chrono::seconds> delay);
    void send_heartbeat();
    void send_outbox();
    void send_replay(Replay& replay);
    Answer deliver(journal::AcceptedSession& session, const journal::Outgoing& item, bool live);
    // The answer a refused session request stands for; nothing for other refusals.
    std::optional<Answer> session_problem(const HttpResponse& response, const std::string& code);
    void handle_live_problem(Answer answer);
    void send_offline_batch(OfflineBatch& batch);
    void queue_offline(journal::OfflineSession session, bool held);
    void close_before(std::int64_t ended_at);
    void abandon_to_offline();
    void hold_accepted();
    void release_held();
    // Reports each row of an offline session's 200 answer; false if the body is malformed.
    [[nodiscard]] bool report_offline_results(const std::string& body);
    void report_unlock(const session::UnlockResult& result);
    void reject_unlock(const std::string& api_key_name, rca_unlock_rejection reason);
    void end_session();
    void session_failed(rca_session_failure reason);
    void sign_out();
    void flush_token(const std::string& token);
    void discard_token(const std::string& token, const char* why);
    void load_queue();
    void persist();
    [[nodiscard]] std::size_t waiting_unlocks() const;
    [[nodiscard]] std::int64_t server_now() const;
    [[nodiscard]] journal::OfflineSession new_segment(const std::string& token,
                                                      const session::State& state);
    [[nodiscard]] std::string current_token();
    [[nodiscard]] const std::string& build_hash();
    void run();
    /** Runs one worker step. An exception it throws (out of memory, or one from the game's own
     *  transport) is logged instead of ending the game; false when that happened.
    **/
    template <typename Step> bool guarded(const Step& step) noexcept;
    void handle(const Command& command);
    void start_link(const std::string& device_name);
    void poll_link();
    void complete_link(const HttpResponse& response);
    void finish_link_failed(rca_link_failure reason);
    void revoke_token(const std::string& token);
    TransportResult send(const std::string& method, const std::string& path,
                         const std::string& body, const std::string* token);
    void require_update(const std::string& code);
    [[nodiscard]] Clock::duration scaled(Clock::duration duration) const;
    [[nodiscard]] Clock::duration backoff(int attempt) const;
    void push_event(Event event);
    // Queues events together, so the game thread's own events can't come between them.
    void push_events(std::vector<Event> events);
    void update_clock_offset(const HttpResponse& response);

    ClientSettings settings_;

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Command> commands_;
    std::deque<Event> events_;
    std::deque<LogLine> logs_;
    bool stopping_ = false;

    std::atomic<bool> linked_{false};
    std::atomic<bool> linking_{false};
    std::string token_; // Guarded by mutex_.

    // Owned by the worker thread.
    std::optional<Link> link_;
    std::optional<Session> session_;
    std::optional<std::string> build_hash_;
    std::deque<Replay> replays_;
    std::deque<OfflineBatch> offline_batches_;
    std::optional<std::chrono::seconds> retry_after_; // From the last answer that asked to wait.
    std::atomic<std::int64_t> clock_offset_seconds_{0};
    std::optional<storage::FileLock> queue_lock_; // Held while this client owns the unlock queue.
    std::string persisted_;                       // The unlock queue's text on disk.
    std::int64_t persisted_offset_ = 0;

    // Owned by the game's thread.
    Event current_event_; // The event poll() last returned; its strings back the rca_event.
    bool session_requested_ = false;
    bool session_hardcore_ = false;
    std::vector<session::Achievement> achievements_;

    std::thread worker_;
};

} // namespace rca

#endif
