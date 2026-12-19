/** @file rca/rca.h
 *  @brief Public C API of librecompachievements, the RecompAchievements client SDK.
 *
 *  This header is the SDK's only binary interface: it declares plain C functions and types
 *  so any C or C++ recomp can use it, whatever compiler built the library.
**/
#ifndef RCA_RCA_H
#define RCA_RCA_H

#include "rca/export.h"
#include "rca/version.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @defgroup api_results Results
 *  @brief What every SDK call returns.
 *  @{
**/

/** @brief Result of an SDK call.
 *
 *  The numbers never change; new results get new numbers. rca_result_string() gives a short
 *  English description for logs.
 *
 *  Every function returns RCA_ERROR_INVALID_ARGUMENT when given a NULL client or another required
 *  value is missing or malformed, and RCA_ERROR_OUT_OF_MEMORY when an allocation fails; each
 *  function's documentation lists only its other results. Functions that return no rca_result do
 *  nothing with a NULL client and return 0.
**/
typedef enum rca_result {
    RCA_OK = 0,                     /**< The call succeeded */
    RCA_ERROR_INVALID_ARGUMENT = 1, /**< A required value is missing or malformed */
    RCA_ERROR_OUT_OF_MEMORY = 2,    /**< An allocation failed */
    RCA_ERROR_NETWORK = 3,          /**< The request couldn't reach the platform */
    RCA_ERROR_TIMEOUT = 4,          /**< The platform didn't answer in time */
    RCA_ERROR_UNSUPPORTED = 5,      /**< No way to send requests on this system (e.g. no libcurl) */
    RCA_ERROR_INVALID_STATE = 6, /**< Not possible right now (e.g. linking while already linked) */
    RCA_ERROR_NOT_LINKED = 7,    /**< Needs a linked player: see rca_link_begin() */
    RCA_ERROR_UNKNOWN_ACHIEVEMENT = 8, /**< No achievement of the game has this name */

    /** Not a result: keeps rca_result 32 bits wide on every compiler, so any value a caller passes
     *  is valid for the type and the ABI never changes size.
    **/
    RCA_RESULT_MAX_ENUM = 0x7FFFFFFF,
} rca_result;

/** @brief Describes a result, for logs.
 *  @param result Any result, known or not.
 *  @return A static English description. Never NULL.
**/
RCA_API const char* rca_result_string(rca_result result);

/** @} **/

/** @defgroup api_client Client
 *  @brief Creating and destroying the SDK client.
 *  @{
**/

/** @brief One SDK client per running game.
 *
 *  All functions taking an rca_client must be called from the same thread (normally the game's
 *  main thread). The SDK does its networking on a thread of its own and never calls back into the
 *  game except from rca_poll().
**/
typedef struct rca_client rca_client;

struct rca_transport; /* rca/transport.h */

/** @brief Importance of a log line. **/
typedef enum rca_log_level {
    RCA_LOG_DEBUG = 0,                   /**< Details for debugging the integration */
    RCA_LOG_INFO = 1,                    /**< Normal activity */
    RCA_LOG_WARNING = 2,                 /**< Something failed, and the SDK will retry or go on */
    RCA_LOG_ERROR = 3,                   /**< Something failed and needs attention */
    RCA_LOG_LEVEL_MAX_ENUM = 0x7FFFFFFF, /**< Not a level: keeps the type 32 bits wide */
} rca_log_level;

/** @brief Receives one log line.
 *
 *  Called only from rca_poll(), on the game's thread. Messages never contain the player token or
 *  the game key.
 *  @param user_data The config's `log_user_data`.
 *  @param level The line's importance.
 *  @param message The line, in UTF-8, without a trailing newline.
**/
typedef void (*rca_log_callback)(void* user_data, rca_log_level level, const char* message);

/** @brief Settings for rca_client_create().
 *
 *  Always start with rca_config_init(), which sets `struct_size` and the defaults, then fill in
 *  the fields you need. Later SDK versions only add fields at the end, so a game built against an
 *  older header keeps working.
**/
typedef struct rca_config {
    size_t struct_size; /**< Set by rca_config_init() */

    const char* game_id;  /**< Required: the game's ID from the platform (a UUID) */
    const char* game_key; /**< Required: the game's key ("rca_gk_..."); never commit it */

    /** The game's own version, e.g. "1.09.3"; sent for diagnostics. It must not contain control
     *  characters such as line breaks.
    **/
    const char* game_version;

    /** Optional: the platform's address, for development and tests. NULL means
     *  https://api.recompachievements.org. Must be HTTPS, or plain HTTP to this computer.
    **/
    const char* api_base_url;

    /** Optional: folder for the SDK's files (the player token and unsent unlocks). NULL means the
     *  per-user folder of the operating system: `%LOCALAPPDATA%\RecompAchievements` on Windows,
     *  `$XDG_DATA_HOME/RecompAchievements` or `~/.local/share/RecompAchievements` on Linux,
     *  `~/Library/Application Support/RecompAchievements` on macOS.
    **/
    const char* data_dir;

    rca_log_callback log;    /**< Optional: receives the SDK's log lines */
    void* log_user_data;     /**< Passed to `log` as is */
    rca_log_level log_level; /**< Lowest level passed to `log`; RCA_LOG_INFO by default */

    /** Optional: the game's own HTTP client (see rca/transport.h); must outlive the client. **/
    const struct rca_transport* transport;

    /** Optional: the game's executable, whose SHA-256 identifies the build (verified builds can
     *  earn hardcore unlocks). NULL means the running process's own executable.
    **/
    const char* executable_path;

    /** Optional: language of achievement text, "en", "es", or "pt" (a longer tag such as
     *  "pt-BR" works too). NULL or anything else means English.
    **/
    const char* locale;
} rca_config;

/** @brief Sets `struct_size` and the defaults; every other field becomes NULL or 0.
 *  @param config The settings to initialize.
**/
RCA_API void rca_config_init(rca_config* config);

/** @brief Creates a client and starts its thread.
 *
 *  Succeeds even when no HTTP stack is available: requests then fail with events, and the game
 *  keeps running without achievements.
 *  @param config Settings, started with rca_config_init(). Read during the call only.
 *  @param out_client Receives the new client.
 *  @return RCA_OK, or RCA_ERROR_INVALID_ARGUMENT when a required field is missing or malformed (a
 *          malformed game key, an http:// address that isn't local).
**/
RCA_API rca_result rca_client_create(const rca_config* config, rca_client** out_client);

/** @brief Stops the client's thread and frees it.
 *
 *  Waits for a request already in flight to finish or time out. A running session ends.
 *  @param client The client, or NULL to do nothing.
**/
RCA_API void rca_client_destroy(rca_client* client);

/** @} **/

/** @defgroup api_events Events
 *  @brief What the SDK reports back to the game, once per frame through rca_poll().
 *  @{
**/

/** @brief Kind of an rca_event, which says which member of its `data` is set. **/
typedef enum rca_event_type {
    RCA_EVENT_LINK_CODE = 1,       /**< Show `data.link_code` to the player */
    RCA_EVENT_LINKED = 2,          /**< The player approved: the game is linked to `data.linked` */
    RCA_EVENT_LINK_FAILED = 3,     /**< The link ended without approval: see `data.link_failed` */
    RCA_EVENT_UPDATE_REQUIRED = 4, /**< This build can't use achievements any more: see `data` */
    RCA_EVENT_SESSION_STARTED = 5, /**< The platform accepted the session: `data.session_started` */
    RCA_EVENT_SESSION_FAILED = 6,  /**< The session couldn't start: see `data.session_failed` */
    RCA_EVENT_HARDCORE_CHANGED = 7, /**< The hardcore status changed: `data.hardcore_changed` */
    RCA_EVENT_SIGNED_OUT = 8,       /**< The player's link was revoked: link again to continue */
    RCA_EVENT_UNLOCK_RESULT = 9,    /**< The platform recorded an unlock: `data.unlock_result` */
    RCA_EVENT_UNLOCK_REJECTED = 10, /**< The platform refused an unlock: `data.unlock_rejected` */
    RCA_EVENT_MEDAL_EARNED = 11,    /**< An unlock earned or raised a medal: `data.medal_earned` */
    RCA_EVENT_TYPE_MAX_ENUM = 0x7FFFFFFF, /**< Not an event: keeps the type 32 bits wide */
} rca_event_type;

/** @brief Why a link ended without approval. **/
typedef enum rca_link_failure {
    RCA_LINK_FAILURE_EXPIRED = 1,           /**< The code expired before the player approved */
    RCA_LINK_FAILURE_DENIED = 2,            /**< The player denied it on the website */
    RCA_LINK_FAILURE_NETWORK = 3,           /**< The platform couldn't be reached */
    RCA_LINK_FAILURE_UPDATE_REQUIRED = 4,   /**< See RCA_EVENT_UPDATE_REQUIRED */
    RCA_LINK_FAILURE_ERROR = 5,             /**< Refused for another reason (details in the log) */
    RCA_LINK_FAILURE_MAX_ENUM = 0x7FFFFFFF, /**< Not a reason: keeps the type 32 bits wide */
} rca_link_failure;

/** @brief Why this build can't use achievements any more. **/
typedef enum rca_update_reason {
    RCA_UPDATE_KEY_REVOKED = 1,              /**< The game key in this build was replaced */
    RCA_UPDATE_SDK_OUTDATED = 2,             /**< This SDK version is no longer supported */
    RCA_UPDATE_REASON_MAX_ENUM = 0x7FFFFFFF, /**< Not a reason: keeps the type 32 bits wide */
} rca_update_reason;

/** @brief Why a session couldn't start. **/
typedef enum rca_session_failure {
    RCA_SESSION_FAILURE_CANNOT_COLLECT = 1,  /**< The account has no confirmed email yet */
    RCA_SESSION_FAILURE_SET_NOT_ACTIVE = 2,  /**< The game's achievements aren't live yet */
    RCA_SESSION_FAILURE_UPDATE_REQUIRED = 3, /**< See RCA_EVENT_UPDATE_REQUIRED */
    RCA_SESSION_FAILURE_ERROR = 4,           /**< Refused for another reason (details in the log) */
    RCA_SESSION_FAILURE_MAX_ENUM = 0x7FFFFFFF, /**< Not a reason: keeps the type 32 bits wide */
} rca_session_failure;

/** @brief Why a session's unlocks count as softcore, as bit flags (0 means hardcore).
 *
 *  Tell the player, so they know how to earn hardcore unlocks.
**/
typedef enum rca_softcore_reason {
    RCA_SOFTCORE_UNVERIFIED_BUILD =
        1,                      /**< This executable isn't one of the game's official builds */
    RCA_SOFTCORE_ASSIST_ON = 2, /**< An assist toggle is (or was) on in this session */
    RCA_SOFTCORE_MOD_NOT_ALLOWED = 4, /**< A mod that isn't allowed for hardcore is active */
    RCA_SOFTCORE_REASON_MAX_ENUM = 0x7FFFFFFF, /**< Not a reason: keeps the type 32 bits wide */
} rca_softcore_reason;

/** @brief The player's progress on an achievement. **/
typedef enum rca_unlock_state {
    RCA_UNLOCK_NONE = 0,                    /**< Not unlocked */
    RCA_UNLOCK_SOFTCORE = 1,                /**< Unlocked in softcore; can still be upgraded */
    RCA_UNLOCK_HARDCORE = 2,                /**< Unlocked in hardcore */
    RCA_UNLOCK_STATE_MAX_ENUM = 0x7FFFFFFF, /**< Not a state: keeps the type 32 bits wide */
} rca_unlock_state;

/** @brief What an unlock changed. **/
typedef enum rca_unlock_outcome {
    RCA_UNLOCK_OUTCOME_UNLOCKED = 1,          /**< Unlocked for the first time */
    RCA_UNLOCK_OUTCOME_UPGRADED = 2,          /**< A softcore unlock is now hardcore */
    RCA_UNLOCK_OUTCOME_ALREADY = 3,           /**< Nothing changed: the player already had it */
    RCA_UNLOCK_OUTCOME_MAX_ENUM = 0x7FFFFFFF, /**< Not an outcome: keeps the type 32 bits wide */
} rca_unlock_outcome;

/** @brief A completion medal, from lowest to highest. Later versions may add tiers (for subsets):
 *  ignore the ones the game doesn't know.
**/
typedef enum rca_medal_tier {
    RCA_MEDAL_SILVER = 1,                 /**< Every progression achievement and a win condition */
    RCA_MEDAL_GOLD = 2,                   /**< The same, all in hardcore */
    RCA_MEDAL_PLATINUM = 3,               /**< Every achievement in hardcore */
    RCA_MEDAL_TIER_MAX_ENUM = 0x7FFFFFFF, /**< Not a tier: keeps the type 32 bits wide */
} rca_medal_tier;

/** @brief Why the platform refused an unlock. **/
typedef enum rca_unlock_rejection {
    RCA_UNLOCK_REJECTED_UNKNOWN_ACHIEVEMENT = 1, /**< The platform doesn't know this name */
    RCA_UNLOCK_REJECTED_ERROR = 2, /**< Refused for another reason (details in the log) */
    RCA_UNLOCK_REJECTION_MAX_ENUM = 0x7FFFFFFF, /**< Not a reason: keeps the type 32 bits wide */
} rca_unlock_rejection;

/** @brief An event from rca_poll().
 *
 *  Strings are UTF-8, owned by the SDK, and valid until the next rca_poll() or
 *  rca_client_destroy() call.
**/
typedef struct rca_event {
    rca_event_type type; /**< Says which member of `data` is set */

    union {
        struct {
            const char* user_code;        /**< The code to show, e.g. "BDFH-KLMN" */
            const char* verification_uri; /**< Where to enter it */
            const char*
                verification_uri_complete; /**< Same with the code filled in (for a QR code) */
            int expires_in_seconds;        /**< How long the code stays valid */
        } link_code;                       /**< For RCA_EVENT_LINK_CODE */

        struct {
            const char* username; /**< The player's name on the platform */
        } linked;                 /**< For RCA_EVENT_LINKED */

        struct {
            rca_link_failure reason; /**< Why the link ended */
        } link_failed;               /**< For RCA_EVENT_LINK_FAILED */

        struct {
            rca_update_reason reason; /**< Why this build needs an update */
        } update_required;            /**< For RCA_EVENT_UPDATE_REQUIRED */

        struct {
            int hardcore;              /**< 1 if unlocks in this session can count as hardcore */
            unsigned softcore_reasons; /**< rca_softcore_reason flags; 0 when hardcore */
            const char* username;      /**< The linked player */
        } session_started;             /**< For RCA_EVENT_SESSION_STARTED */

        struct {
            rca_session_failure reason; /**< Why the session couldn't start */
        } session_failed;               /**< For RCA_EVENT_SESSION_FAILED */

        struct {
            int hardcore; /**< 1 if still hardcore; once lost, only a new session regains it */
            unsigned softcore_reasons; /**< rca_softcore_reason flags; 0 when hardcore */
        } hardcore_changed;            /**< For RCA_EVENT_HARDCORE_CHANGED */

        struct {
            const char* api_key_name;   /**< The achievement, as passed to rca_unlock() */
            rca_unlock_outcome outcome; /**< What the unlock changed */
            rca_unlock_state state;     /**< The player's progress now: softcore or hardcore */
        } unlock_result;                /**< For RCA_EVENT_UNLOCK_RESULT */

        struct {
            const char* api_key_name;    /**< The achievement, as passed to rca_unlock() */
            rca_unlock_rejection reason; /**< Why the platform refused it */
        } unlock_rejected;               /**< For RCA_EVENT_UNLOCK_REJECTED */

        struct {
            const char* api_key_name; /**< The unlock that earned it; its result came just before */
            rca_medal_tier tier;      /**< The player's medal for the game now */
        } medal_earned;               /**< For RCA_EVENT_MEDAL_EARNED */
    } data;                           /**< The event's details */
} rca_event;

/** @brief Hands the game its log lines and the next event.
 *
 *  Delivers pending log lines to the log callback, then fills `out_event` with the next event.
 *  Call it once per frame:
 *  @code
 *  rca_event event;
 *  while (rca_poll(client, &event)) {
 *      // Handle event.type; ignore types the game doesn't know (later versions add some)
 *  }
 *  @endcode
 *  @param client The client.
 *  @param out_event Receives the event.
 *  @return 1 when `out_event` holds an event, 0 when there is none.
**/
RCA_API int rca_poll(rca_client* client, rca_event* out_event);

/** @} **/

/** @defgroup api_linking Linking the player's account
 *  @brief Connecting the game to a player's account with a short code.
 *  @{
**/

/** @brief Starts linking this game to a player's account.
 *
 *  Soon after, RCA_EVENT_LINK_CODE gives a short code for the player to approve on the website;
 *  RCA_EVENT_LINKED or RCA_EVENT_LINK_FAILED ends it.
 *  @param client The client.
 *  @param device_name Shown to the player when approving, e.g. "Steam Deck".
 *  @return RCA_OK, or RCA_ERROR_INVALID_STATE if the game is already linked or a link is in
 *          progress.
**/
RCA_API rca_result rca_link_begin(rca_client* client, const char* device_name);

/** @brief Stops a link in progress, without an event. Does nothing if none is in progress.
 *  @param client The client.
 *  @return RCA_OK.
**/
RCA_API rca_result rca_link_cancel(rca_client* client);

/** @brief Signs the game out.
 *
 *  Forgets the player token at once and asks the platform to revoke it. Unlocks earned with that
 *  token get one try to be sent first; any still waiting are deleted (the log says how many),
 *  never sent with another account. Does nothing if the game isn't linked.
 *  @param client The client.
 *  @return RCA_OK.
**/
RCA_API rca_result rca_unlink(rca_client* client);

/** @brief Says whether the game holds a player token (a link was approved earlier).
 *  @param client The client.
 *  @return 1 if linked, else 0.
**/
RCA_API int rca_is_linked(const rca_client* client);

/** @} **/

/** @defgroup api_sessions Sessions
 *  @brief One player playing this game: toggles, mods, presence, and co-op parties.
 *  @{
**/

/** @brief A game toggle by the key its developer registered, e.g. {"infinite_health", 0}. **/
typedef struct rca_toggle {
    const char* key; /**< The toggle's key, as registered in the developer portal */
    int enabled;     /**< 1 if on, 0 if off */
} rca_toggle;

/** @brief An active mod, e.g. {"hd-textures", "2.1.0"}. **/
typedef struct rca_mod {
    const char* id;      /**< The mod's ID, as registered in the developer portal */
    const char* version; /**< The mod's version */
} rca_mod;

/** @brief Settings for rca_session_start().
 *
 *  Start with rca_session_options_init(). The arrays are copied during the call.
**/
typedef struct rca_session_options {
    size_t struct_size;        /**< Set by rca_session_options_init() */
    const rca_toggle* toggles; /**< Every toggle the game has, on or off */
    size_t toggle_count;       /**< Number of `toggles` */
    const rca_mod* mods;       /**< The mods active now */
    size_t mod_count;          /**< Number of `mods` */
    const char* party_id;      /**< Optional co-op party (see rca_party_id_generate()), else NULL */
} rca_session_options;

/** @brief Sets `struct_size`; every other field becomes NULL or 0.
 *  @param options The settings to initialize.
**/
RCA_API void rca_session_options_init(rca_session_options* options);

/** @brief Starts a session: one player playing this game, from now until rca_session_end() or
 *         rca_client_destroy().
 *
 *  RCA_EVENT_SESSION_STARTED follows once the platform accepts it, with the game's achievements
 *  available through rca_achievement_at(); RCA_EVENT_SESSION_FAILED if it can't. While the
 *  platform is unreachable the SDK keeps trying, and the game plays on: unlocks earned before the
 *  platform accepts the session sync later as an offline session (softcore).
 *  @param client The client.
 *  @param options Settings, started with rca_session_options_init().
 *  @return RCA_OK, RCA_ERROR_NOT_LINKED without a linked player, or RCA_ERROR_INVALID_STATE if a
 *          session is already running.
**/
RCA_API rca_result rca_session_start(rca_client* client, const rca_session_options* options);

/** @brief Reports that a toggle changed.
 *
 *  Turning on an assist makes the rest of the session softcore, even if it's turned off again.
 *  @param client The client.
 *  @param key The toggle's key.
 *  @param enabled 1 if it's on now, 0 if off.
 *  @return RCA_OK, or RCA_ERROR_INVALID_STATE without a session.
**/
RCA_API rca_result rca_session_set_toggle(rca_client* client, const char* key, int enabled);

/** @brief Reports the full list of active mods after a change.
 *  @param client The client.
 *  @param mods The mods active now (may be NULL when `count` is 0). Copied during the call.
 *  @param count Number of `mods`.
 *  @return RCA_OK, or RCA_ERROR_INVALID_STATE without a session.
**/
RCA_API rca_result rca_session_set_mods(rca_client* client, const rca_mod* mods, size_t count);

/** @brief One value of a presence template, e.g. {"area", "Cathedral Ward"}. **/
typedef struct rca_presence_value {
    const char* name;  /**< The placeholder's name in the template, without braces */
    const char* value; /**< The text to put in its place */
} rca_presence_value;

/** @brief Sets what the player is doing.
 *
 *  Shown on the player's profile through the presence template the developer defined for `key`
 *  (e.g. "Exploring {area}"). Sent with the next heartbeat.
 *  @param client The client.
 *  @param key The template's key, or NULL to clear the presence.
 *  @param values The template's values. Copied during the call.
 *  @param count Number of `values`.
 *  @return RCA_OK, or RCA_ERROR_INVALID_STATE without a session.
**/
RCA_API rca_result rca_presence_set(rca_client* client, const char* key,
                                    const rca_presence_value* values, size_t count);

/** @brief Ends the session. Does nothing if none is running.
 *  @param client The client.
 *  @return RCA_OK.
**/
RCA_API rca_result rca_session_end(rca_client* client);

/** @brief Makes a new random party ID for the host of a co-op run.
 *
 *  The host shares it with the other players through the game's own networking; each passes it
 *  in rca_session_options.party_id.
 *  @param out_party_id Receives the ID, "xxxxxxxx-xxxx-4xxx-xxxx-xxxxxxxxxxxx" and a NUL.
**/
RCA_API void rca_party_id_generate(char out_party_id[37]);

/** @} **/

/** @defgroup api_achievements Achievements and unlocks
 *  @brief The game's achievements, and reporting the ones the player earns.
 *  @{
**/

/** @brief How rare an achievement is among players. **/
typedef enum rca_rarity {
    RCA_RARITY_UNKNOWN = 0,           /**< A tier this SDK version doesn't know */
    RCA_RARITY_COMMON = 1,            /**< Common */
    RCA_RARITY_UNCOMMON = 2,          /**< Uncommon */
    RCA_RARITY_RARE = 3,              /**< Rare */
    RCA_RARITY_EPIC = 4,              /**< Epic */
    RCA_RARITY_LEGENDARY = 5,         /**< Legendary */
    RCA_RARITY_MAX_ENUM = 0x7FFFFFFF, /**< Not a tier: keeps the type 32 bits wide */
} rca_rarity;

/** @brief Which of the game's sets an achievement belongs to. **/
typedef enum rca_set_kind {
    RCA_SET_CORE = 1,   /**< The base game */
    RCA_SET_SUBSET = 2, /**< DLC, a mod, a randomizer, or challenges: see subset_type */
    RCA_SET_KIND_MAX_ENUM = 0x7FFFFFFF, /**< Not a kind: keeps the type 32 bits wide */
} rca_set_kind;

/** @brief One of the game's achievements, in the player's language.
 *
 *  Strings are owned by the SDK and valid until rca_poll() returns the next
 *  RCA_EVENT_SESSION_STARTED, or rca_client_destroy().
**/
typedef struct rca_achievement {
    const char* api_key_name; /**< The name the game reports, e.g. "BOSS_GASCOIGNE" */
    const char* title;        /**< The title shown to the player */
    const char* description;  /**< What earns it */
    int points;               /**< 1 to 10 */
    rca_rarity rarity;        /**< How rare it is among players */
    rca_set_kind set_kind;    /**< The set it belongs to */
    const char* subset_type;  /**< "dlc", "mod", "randomizer", "challenge"; NULL for the core set */
    rca_unlock_state state;   /**< The player's progress when the session started */
} rca_achievement;

/** @brief Number of the game's achievements from the latest RCA_EVENT_SESSION_STARTED.
 *
 *  Read them on the game's thread, like every other call.
 *  @param client The client.
 *  @return The number of achievements; 0 before the first RCA_EVENT_SESSION_STARTED.
**/
RCA_API size_t rca_achievement_count(const rca_client* client);

/** @brief Reads one of the game's achievements.
 *  @param client The client.
 *  @param index From 0 to rca_achievement_count() - 1.
 *  @param out Receives the achievement.
 *  @return RCA_OK, or RCA_ERROR_INVALID_ARGUMENT when `index` is out of range.
**/
RCA_API rca_result rca_achievement_at(const rca_client* client, size_t index, rca_achievement* out);

/** @brief The player's progress on one achievement.
 *  @param client The client.
 *  @param api_key_name The achievement's name.
 *  @return Its unlock state; RCA_UNLOCK_NONE if the name is unknown.
**/
RCA_API rca_unlock_state rca_unlock_state_of(const rca_client* client, const char* api_key_name);

/** @brief Reports that the player earned an achievement at this moment.
 *
 *  Returns at once: show the game's own unlock popup right away from rca_achievement_at(),
 *  without waiting. The SDK sends it in order with the time it was earned, retries while the
 *  platform can't be reached, and reports RCA_EVENT_UNLOCK_RESULT (or RCA_EVENT_UNLOCK_REJECTED),
 *  followed by RCA_EVENT_MEDAL_EARNED when the unlock earned or raised the game's completion medal.
 *  When the player already has it in a way this session can't improve, the result (outcome
 *  "already") comes without a request.
 *
 *  Works from rca_session_start() on, even before RCA_EVENT_SESSION_STARTED. Unlocks earned
 *  before the platform accepts the session are sent later as an offline session (softcore); those
 *  earned after it go to the session and can count as hardcore. Unsent unlocks are kept on disk
 *  in the data folder (rca_config.data_dir) and sent when the game runs again, results arriving
 *  as ordinary events; they're deleted if the player signs out first.
 *  @param client The client.
 *  @param api_key_name The achievement's name.
 *  @return RCA_OK, RCA_ERROR_INVALID_STATE without a session, or RCA_ERROR_UNKNOWN_ACHIEVEMENT
 *          when the session's achievement list is known and the name isn't in it.
**/
RCA_API rca_result rca_unlock(rca_client* client, const char* api_key_name);

/** @} **/

/** @defgroup api_information Information
 *  @brief About the SDK itself.
 *  @{
**/

/** @brief The version of the linked library.
 *
 *  Compare it with RCA_VERSION_STRING (from rca/version.h) to detect a game built against
 *  different headers than the library it loads.
 *  @return "MAJOR.MINOR.PATCH" or "MAJOR.MINOR.PATCH-PRERELEASE". The string is static; never free
 *          it.
**/
RCA_API const char* rca_version(void);

/** @} **/

#ifdef __cplusplus
}
#endif

#endif
