#ifndef RCA_TESTS_FAKE_SERVER_HPP
#define RCA_TESTS_FAKE_SERVER_HPP

#include "crypto/hmac.hpp"
#include "encoding.hpp"
#include "signing.hpp"
#include "transport/transport.hpp"

#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

/** A scripted stand-in for the platform, used through the client's transport. Each
 *  "METHOD /path" answers with its replies in order (the last one repeats), records every
 *  request, and checks every signature against the example game key.
**/
class FakeServer {
  public:
    struct Reply {
        int status = 200;
        std::string body;
        std::vector<rca::HttpHeader> headers;
        rca::TransportError error = rca::TransportError::none;
        bool throws = false; // The transport throws instead of answering, as a game's own might.
    };

    static Reply json(int status, std::string body) {
        return {status, std::move(body), {{"Content-Type", "application/json"}}, {}};
    }
    static Reply problem(int status, const std::string& code) {
        return {status,
                R"({"status":)" + std::to_string(status) + R"(,"code":")" + code + R"("})",
                {{"Content-Type", "application/problem+json"}},
                {}};
    }
    static Reply failure(rca::TransportError error) {
        return {0, {}, {}, error};
    }
    static Reply exception() {
        return {0, {}, {}, {}, true};
    }

    void on(const std::string& route, std::vector<Reply> replies) {
        const std::lock_guard<std::mutex> lock(state_->mutex);
        state_->routes[route] = std::move(replies);
    }

    [[nodiscard]] std::vector<rca::HttpRequest> requests() const {
        const std::lock_guard<std::mutex> lock(state_->mutex);
        return state_->requests;
    }

    [[nodiscard]] int count(const std::string& route) const {
        int total = 0;
        for (const rca::HttpRequest& request : requests()) {
            total += route_of(request) == route ? 1 : 0;
        }
        return total;
    }

    [[nodiscard]] bool all_signed_correctly() const {
        const std::lock_guard<std::mutex> lock(state_->mutex);
        return state_->bad_signatures == 0;
    }

    // A transport for the client; the server's state outlives it.
    [[nodiscard]] std::unique_ptr<rca::Transport> transport() const {
        return std::make_unique<Endpoint>(state_);
    }

    static std::string route_of(const rca::HttpRequest& request) {
        const std::size_t path = request.url.find("/api/");
        return request.method + " " +
               (path == std::string::npos ? request.url : request.url.substr(path));
    }

  private:
    struct State {
        std::mutex mutex;
        std::map<std::string, std::vector<Reply>> routes;
        std::map<std::string, std::size_t> served;
        std::vector<rca::HttpRequest> requests;
        int bad_signatures = 0;
    };

    class Endpoint final : public rca::Transport {
      public:
        explicit Endpoint(std::shared_ptr<State> state) : state_(std::move(state)) {}

        rca::TransportResult send(const rca::HttpRequest& request) override {
            const std::lock_guard<std::mutex> lock(state_->mutex);
            state_->requests.push_back(request);
            if (!signature_valid(request)) {
                ++state_->bad_signatures;
            }
            const std::string route = route_of(request);
            const auto found = state_->routes.find(route);
            if (found == state_->routes.end() || found->second.empty()) {
                return {rca::TransportError::none, {404, {}, R"({"status":404})"}};
            }
            std::size_t& index = state_->served[route];
            const Reply& reply = found->second[std::min(index, found->second.size() - 1)];
            ++index;
            if (reply.throws) {
                throw std::runtime_error("the transport failed");
            }
            if (reply.error != rca::TransportError::none) {
                return {reply.error, {}};
            }
            return {rca::TransportError::none, {reply.status, reply.headers, reply.body}};
        }

      private:
        static bool signature_valid(const rca::HttpRequest& request) {
            const auto header = [&](const char* name) {
                for (const rca::HttpHeader& candidate : request.headers) {
                    if (rca::equals_ignoring_case(candidate.name, name)) {
                        return candidate.value;
                    }
                }
                return std::string();
            };
            const std::optional<rca::GameKey> key =
                rca::GameKey::parse("rca_gk_AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8");
            const std::size_t path = request.url.find("/api/");
            const std::string canonical = rca::canonical_string(
                request.method, request.url.substr(path), std::stoll(header("X-RCA-Timestamp")),
                header("X-RCA-Nonce"), request.body);
            const rca::Sha256Digest mac = rca::hmac_sha256(key->secret(), canonical);
            return header("X-RCA-Key-Id") == key->id() &&
                   header("X-RCA-Signature") == rca::base64url_encode(mac.data(), mac.size());
        }

        std::shared_ptr<State> state_;
    };

    std::shared_ptr<State> state_ = std::make_shared<State>();
};

#endif
