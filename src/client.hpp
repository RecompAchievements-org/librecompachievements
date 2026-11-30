#ifndef RCA_CLIENT_HPP
#define RCA_CLIENT_HPP

#include "rca/rca.h"
#include "signing.hpp"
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

    // Queues a log line for the next poll(); usable from any thread.
    void log(rca_log_level level, std::string message);

  private:
    using Clock = std::chrono::steady_clock;

    enum class CommandType : std::uint8_t { link_begin, link_cancel, revoke_token };
    struct Command {
        CommandType type;
        std::string text; // Device name, or the token to revoke.
    };

    struct Event {
        rca_event_type type = RCA_EVENT_LINK_CODE;
        std::string user_code;
        std::string verification_uri;
        std::string verification_uri_complete;
        std::string username;
        int number = 0; // expires_in_seconds, or the failure / update reason.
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

    // Worker thread.
    void run();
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
    std::atomic<std::int64_t> clock_offset_seconds_{0};

    Event current_event_; // The event poll() last returned; its strings back the rca_event.
    std::thread worker_;
};

} // namespace rca

#endif
