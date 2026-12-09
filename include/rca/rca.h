/** Public C API of librecompachievements, the RecompAchievements client SDK.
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

/** Result of an SDK call. The numbers never change; new results get new numbers.
 *  rca_result_string() gives a short English description for logs.
**/
typedef enum rca_result {
    RCA_OK = 0,
    RCA_ERROR_INVALID_ARGUMENT = 1, /* A required value is missing or malformed */
    RCA_ERROR_OUT_OF_MEMORY = 2,    /* An allocation failed */
    RCA_ERROR_NETWORK = 3,          /* The request couldn't reach the platform */
    RCA_ERROR_TIMEOUT = 4,          /* The platform didn't answer in time */
    RCA_ERROR_UNSUPPORTED = 5,      /* No way to send requests on this system (e.g. no libcurl) */
    RCA_ERROR_INVALID_STATE = 6,    /* Not possible right now (e.g. linking while already linked) */
    RCA_ERROR_NOT_LINKED = 7,       /* Needs a linked player: see rca_link_begin() */
    RCA_ERROR_UNKNOWN_ACHIEVEMENT = 8, /* No achievement of the game has this name */

    /** Not a result: keeps rca_result 32 bits wide on every compiler, so any value a caller passes
     *  is valid for the type and the ABI never changes size.
    **/
    RCA_RESULT_MAX_ENUM = 0x7FFFFFFF,
} rca_result;

// Returns a static English description of `result`, for logs. Never NULL.
RCA_API const char* rca_result_string(rca_result result);

/* ---------------------------------------------------------------------------------------------
 * Client
 * ------------------------------------------------------------------------------------------- */

/** One SDK client per running game. All functions taking an rca_client must be called from the
 *  same thread (normally the game's main thread). The SDK does its networking on a thread of its
 *  own and never calls back into the game except from rca_poll().
**/
typedef struct rca_client rca_client;

struct rca_transport; /* rca/transport.h */

typedef enum rca_log_level {
    RCA_LOG_DEBUG = 0,
    RCA_LOG_INFO = 1,
    RCA_LOG_WARNING = 2,
    RCA_LOG_ERROR = 3,
    RCA_LOG_LEVEL_MAX_ENUM = 0x7FFFFFFF, /* Not a level: keeps the type 32 bits wide */
} rca_log_level;

/** Receives one log line (UTF-8, no trailing newline). Called only from rca_poll(), on the game's
 *  thread. Messages never contain the player token or the game key.
**/
typedef void (*rca_log_callback)(void* user_data, rca_log_level level, const char* message);

/** Settings for rca_client_create(). Always start with rca_config_init(), which sets
 *  `struct_size` and the defaults, then fill in the fields you need. Later SDK versions only add
 *  fields at the end, so a game built against an older header keeps working.
**/
typedef struct rca_config {
    size_t struct_size;

    const char* game_id;      /* Required: the game's ID from the platform (a UUID) */
    const char* game_key;     /* Required: the game's key ("rca_gk_..."); never commit it */
    const char* game_version; /* The game's own version, e.g. "1.09.3"; sent for diagnostics */

    /** Optional: the platform's address, for development and tests. NULL means
     *  https://api.recompachievements.org. Must be HTTPS, or plain HTTP to this computer.
    **/
    const char* api_base_url;

    /** Optional: folder for the SDK's files (the player token and unsent unlocks). NULL means the per-user folder of
     *  the operating system: %LOCALAPPDATA%\RecompAchievements on Windows,
     *  $XDG_DATA_HOME/RecompAchievements or ~/.local/share/RecompAchievements on Linux,
     *  ~/Library/Application Support/RecompAchievements on macOS.
    **/
    const char* data_dir;

    rca_log_callback log; /* Optional */
    void* log_user_data;
    rca_log_level log_level; /* Lowest level passed to `log`; RCA_LOG_INFO by default */

    const struct rca_transport*
        transport; /* Optional: the game's own HTTP client; must outlive the client */

    /** Optional: the game's executable, whose SHA-256 identifies the build (verified builds can
     *  earn hardcore unlocks). NULL means the running process's own executable.
    **/
    const char* executable_path;

    /** Optional: language of achievement text, "en", "es", or "pt" (a longer tag such as
     *  "pt-BR" works too). NULL or anything else means English.
    **/
    const char* locale;
} rca_config;

RCA_API void rca_config_init(rca_config* config);

/** Creates a client and starts its thread. Returns RCA_ERROR_INVALID_ARGUMENT when a required
 *  field is missing or malformed (a malformed game key, an http:// address that isn't local).
 *  Succeeds even when no HTTP stack is available: requests then fail with events, and the game
 *  keeps running without achievements.
**/
RCA_API rca_result rca_client_create(const rca_config* config, rca_client** out_client);

/** Stops the client's thread and frees it. Waits for a request already in flight to finish or
 *  time out. Passing NULL does nothing.
**/
RCA_API void rca_client_destroy(rca_client* client);

/* ---------------------------------------------------------------------------------------------
 * Events
 * ------------------------------------------------------------------------------------------- */

typedef enum rca_event_type {
    RCA_EVENT_LINK_CODE = 1,       /* Show data.link_code to the player */
    RCA_EVENT_LINKED = 2,          /* The player approved: the game is linked to data.linked */
    RCA_EVENT_LINK_FAILED = 3,     /* The link ended without approval: see data.link_failed */
    RCA_EVENT_UPDATE_REQUIRED = 4, /* This build can't use achievements any more: see data */
    RCA_EVENT_SESSION_STARTED = 5, /* The platform accepted the session: see data.session_started */
    RCA_EVENT_SESSION_FAILED = 6,  /* The session couldn't start: see data.session_failed */
    RCA_EVENT_HARDCORE_CHANGED =
        7,                       /* The session's hardcore status changed: data.hardcore_changed */
    RCA_EVENT_SIGNED_OUT = 8,    /* The player's link was revoked: link again to continue */
    RCA_EVENT_UNLOCK_RESULT = 9, /* The platform recorded an unlock: see data.unlock_result */
    RCA_EVENT_UNLOCK_REJECTED = 10, /* The platform refused an unlock: see data.unlock_rejected */
    RCA_EVENT_TYPE_MAX_ENUM = 0x7FFFFFFF,
} rca_event_type;

typedef enum rca_link_failure {
    RCA_LINK_FAILURE_EXPIRED = 1,         /* The code expired before the player approved */
    RCA_LINK_FAILURE_DENIED = 2,          /* The player denied it on the website */
    RCA_LINK_FAILURE_NETWORK = 3,         /* The platform couldn't be reached */
    RCA_LINK_FAILURE_UPDATE_REQUIRED = 4, /* See RCA_EVENT_UPDATE_REQUIRED */
    RCA_LINK_FAILURE_ERROR = 5,           /* Refused for another reason (details in the log) */
    RCA_LINK_FAILURE_MAX_ENUM = 0x7FFFFFFF,
} rca_link_failure;

typedef enum rca_update_reason {
    RCA_UPDATE_KEY_REVOKED = 1,  /* The game key in this build was replaced */
    RCA_UPDATE_SDK_OUTDATED = 2, /* This SDK version is no longer supported */
    RCA_UPDATE_REASON_MAX_ENUM = 0x7FFFFFFF,
} rca_update_reason;

typedef enum rca_session_failure {
    RCA_SESSION_FAILURE_CANNOT_COLLECT = 1,  /* The account has no confirmed email yet */
    RCA_SESSION_FAILURE_SET_NOT_ACTIVE = 2,  /* The game's achievements aren't live yet */
    RCA_SESSION_FAILURE_UPDATE_REQUIRED = 3, /* See RCA_EVENT_UPDATE_REQUIRED */
    RCA_SESSION_FAILURE_ERROR = 4,           /* Refused for another reason (details in the log) */
    RCA_SESSION_FAILURE_MAX_ENUM = 0x7FFFFFFF,
} rca_session_failure;

/** Why a session's unlocks count as softcore, as bit flags (0 means hardcore). Tell the player, so
 *  they know how to earn hardcore unlocks.
**/
typedef enum rca_softcore_reason {
    RCA_SOFTCORE_UNVERIFIED_BUILD = 1, /* This executable isn't one of the game's official builds */
    RCA_SOFTCORE_ASSIST_ON = 2,        /* An assist toggle is (or was) on in this session */
    RCA_SOFTCORE_MOD_NOT_ALLOWED = 4,  /* A mod that isn't allowed for hardcore is active */
    RCA_SOFTCORE_REASON_MAX_ENUM = 0x7FFFFFFF,
} rca_softcore_reason;

// The player's progress on an achievement.
typedef enum rca_unlock_state {
    RCA_UNLOCK_NONE = 0,
    RCA_UNLOCK_SOFTCORE = 1, /* Unlocked in softcore; can still be upgraded */
    RCA_UNLOCK_HARDCORE = 2,
    RCA_UNLOCK_STATE_MAX_ENUM = 0x7FFFFFFF,
} rca_unlock_state;

typedef enum rca_unlock_outcome {
    RCA_UNLOCK_OUTCOME_UNLOCKED = 1, /* Unlocked for the first time */
    RCA_UNLOCK_OUTCOME_UPGRADED = 2, /* A softcore unlock is now hardcore */
    RCA_UNLOCK_OUTCOME_ALREADY = 3,  /* Nothing changed: the player already had it */
    RCA_UNLOCK_OUTCOME_MAX_ENUM = 0x7FFFFFFF,
} rca_unlock_outcome;

typedef enum rca_unlock_rejection {
    RCA_UNLOCK_REJECTED_UNKNOWN_ACHIEVEMENT = 1, /* The platform doesn't know this name */
    RCA_UNLOCK_REJECTED_ERROR = 2, /* Refused for another reason (details in the log) */
    RCA_UNLOCK_REJECTION_MAX_ENUM = 0x7FFFFFFF,
} rca_unlock_rejection;

/** An event from rca_poll(). Strings are UTF-8, owned by the SDK, and valid until the next
 *  rca_poll() or rca_client_destroy() call.
**/
typedef struct rca_event {
    rca_event_type type;
    union {
        struct {
            const char* user_code;        /* e.g. "BDFH-KLMN" */
            const char* verification_uri; /* Where to enter it */
            const char*
                verification_uri_complete; /* Same with the code filled in (for a QR code) */
            int expires_in_seconds;
        } link_code;
        struct {
            const char* username;
        } linked;
        struct {
            rca_link_failure reason;
        } link_failed;
        struct {
            rca_update_reason reason;
        } update_required;
        struct {
            int hardcore;              /* 1 if unlocks in this session can count as hardcore */
            unsigned softcore_reasons; /* rca_softcore_reason flags; 0 when hardcore */
            const char* username;      /* The linked player */
        } session_started;
        struct {
            rca_session_failure reason;
        } session_failed;
        struct {
            int hardcore; /* Once lost, hardcore returns only with a new session */
            unsigned softcore_reasons;
        } hardcore_changed;
        struct {
            const char* api_key_name;
            rca_unlock_outcome outcome;
            rca_unlock_state state; /* The player's progress now: softcore or hardcore */
        } unlock_result;
        struct {
            const char* api_key_name;
            rca_unlock_rejection reason;
        } unlock_rejected;
    } data;
} rca_event;

/** Delivers pending log lines to the log callback, then fills `out_event` with the next event and
 *  returns 1, or returns 0 when there is none. Call it once per frame:
 *  while (rca_poll(client, &event)) { ... }
**/
RCA_API int rca_poll(rca_client* client, rca_event* out_event);

/* ---------------------------------------------------------------------------------------------
 * Linking the player's account
 * ------------------------------------------------------------------------------------------- */

/** Starts linking this game to a player's account. Soon after, RCA_EVENT_LINK_CODE gives a short
 *  code for the player to approve on the website; RCA_EVENT_LINKED or RCA_EVENT_LINK_FAILED ends
 *  it. `device_name` (e.g. "Steam Deck") is shown to the player when approving. Returns
 *  RCA_ERROR_INVALID_STATE if the game is already linked or a link is in progress.
**/
RCA_API rca_result rca_link_begin(rca_client* client, const char* device_name);

// Stops a link in progress, without an event. Does nothing if none is in progress.
RCA_API rca_result rca_link_cancel(rca_client* client);

/** Signs the game out: forgets the player token at once and asks the platform to revoke it.
 *  Unlocks earned with that token get one try to be sent first; any still waiting are deleted
 *  (the log says how many), never sent with another account. Does nothing if the game isn't
 *  linked.
**/
RCA_API rca_result rca_unlink(rca_client* client);

// 1 if the game holds a player token (a link was approved earlier), else 0.
RCA_API int rca_is_linked(const rca_client* client);

/* ---------------------------------------------------------------------------------------------
 * Sessions
 * ------------------------------------------------------------------------------------------- */

// A game toggle by the key its developer registered, e.g. {"infinite_health", 0}.
typedef struct rca_toggle {
    const char* key;
    int enabled;
} rca_toggle;

// An active mod, e.g. {"hd-textures", "2.1.0"}.
typedef struct rca_mod {
    const char* id;
    const char* version;
} rca_mod;

/** Settings for rca_session_start(). Start with rca_session_options_init(). The arrays are copied
 *  during the call.
**/
typedef struct rca_session_options {
    size_t struct_size;
    const rca_toggle* toggles; /* Every toggle the game has, on or off */
    size_t toggle_count;
    const rca_mod* mods; /* The mods active now */
    size_t mod_count;
    const char* party_id; /* Optional co-op party (see rca_party_id_generate()), else NULL */
} rca_session_options;

RCA_API void rca_session_options_init(rca_session_options* options);

/** Starts a session: one player playing this game, from now until rca_session_end() or
 *  rca_client_destroy(). RCA_EVENT_SESSION_STARTED follows once the platform accepts it, with the
 *  game's achievements available through rca_achievement_at(); RCA_EVENT_SESSION_FAILED if it
 *  can't. While the platform is unreachable the SDK keeps trying, and the game plays on: unlocks
 *  earned before the platform accepts the session sync later as an offline session (softcore).
 *  Returns RCA_ERROR_NOT_LINKED without a linked player, RCA_ERROR_INVALID_STATE if a session is
 *  already running.
**/
RCA_API rca_result rca_session_start(rca_client* client, const rca_session_options* options);

/** Reports that a toggle changed. Turning on an assist makes the rest of the session softcore,
 *  even if it's turned off again. Returns RCA_ERROR_INVALID_STATE without a session.
**/
RCA_API rca_result rca_session_set_toggle(rca_client* client, const char* key, int enabled);

// Reports the full list of active mods after a change (`mods` may be NULL when `count` is 0).
RCA_API rca_result rca_session_set_mods(rca_client* client, const rca_mod* mods, size_t count);

// One value of a presence template, e.g. {"area", "Cathedral Ward"}.
typedef struct rca_presence_value {
    const char* name;
    const char* value;
} rca_presence_value;

/** Sets what the player is doing, shown on their profile through the presence template the
 *  developer defined for `key` (e.g. "Exploring {area}"). Sent with the next heartbeat. A NULL
 *  `key` clears it.
**/
RCA_API rca_result rca_presence_set(rca_client* client, const char* key,
                                    const rca_presence_value* values, size_t count);

// Ends the session. Does nothing if none is running.
RCA_API rca_result rca_session_end(rca_client* client);

/** Writes a new random party ID ("xxxxxxxx-xxxx-4xxx-xxxx-xxxxxxxxxxxx" and a NUL) for the host of a
 *  co-op run, who shares it with the other players through the game's own networking; each passes
 *  it in rca_session_options.party_id.
**/
RCA_API void rca_party_id_generate(char out_party_id[37]);

/* ---------------------------------------------------------------------------------------------
 * Achievements
 * ------------------------------------------------------------------------------------------- */

typedef enum rca_rarity {
    RCA_RARITY_UNKNOWN = 0, /* A tier this SDK version doesn't know */
    RCA_RARITY_COMMON = 1,
    RCA_RARITY_UNCOMMON = 2,
    RCA_RARITY_RARE = 3,
    RCA_RARITY_EPIC = 4,
    RCA_RARITY_LEGENDARY = 5,
    RCA_RARITY_MAX_ENUM = 0x7FFFFFFF,
} rca_rarity;

typedef enum rca_set_kind {
    RCA_SET_CORE = 1,   /* The base game */
    RCA_SET_SUBSET = 2, /* DLC, a mod, a randomizer, or challenges: see subset_type */
    RCA_SET_KIND_MAX_ENUM = 0x7FFFFFFF,
} rca_set_kind;

/** One of the game's achievements, in the player's language. Strings are owned by the SDK and
 *  valid until rca_poll() returns the next RCA_EVENT_SESSION_STARTED, or rca_client_destroy().
**/
typedef struct rca_achievement {
    const char* api_key_name; /* e.g. "BOSS_GASCOIGNE" */
    const char* title;
    const char* description;
    int points; /* 1 to 10 */
    rca_rarity rarity;
    rca_set_kind set_kind;
    const char* subset_type; /* "dlc", "mod", "randomizer", "challenge"; NULL for the core set */
    rca_unlock_state state;  /* The player's progress when the session started */
} rca_achievement;

/** The game's achievements from the latest RCA_EVENT_SESSION_STARTED (0 before the first one).
 *  Read them on the game's thread, like every other call.
**/
RCA_API size_t rca_achievement_count(const rca_client* client);
RCA_API rca_result rca_achievement_at(const rca_client* client, size_t index, rca_achievement* out);

// The player's progress on one achievement; RCA_UNLOCK_NONE if the name is unknown.
RCA_API rca_unlock_state rca_unlock_state_of(const rca_client* client, const char* api_key_name);

/** Reports that the player earned an achievement, by its api_key_name, at this moment. Returns at
 *  once: show the game's own unlock popup right away from rca_achievement_at(), without waiting.
 *  The SDK sends it in order with the time it was earned, retries while the platform can't be
 *  reached, and reports RCA_EVENT_UNLOCK_RESULT (or RCA_EVENT_UNLOCK_REJECTED). When the player
 *  already has it in a way this session can't improve, the result (outcome "already") comes
 *  without a request.
 *
 *  Works from rca_session_start() on, even before RCA_EVENT_SESSION_STARTED. Unlocks earned
 *  before the platform accepts the session are sent later as an offline session (softcore); those
 *  earned after it go to the session and can count as hardcore. Unsent unlocks are kept on disk
 *  in the data folder (rca_config.data_dir) and sent when the game runs again, results arriving
 *  as ordinary events; they're deleted if the player signs out first. Returns
 *  RCA_ERROR_INVALID_STATE without a session, RCA_ERROR_UNKNOWN_ACHIEVEMENT when the session's
 *  achievement list is known and the name isn't in it.
**/
RCA_API rca_result rca_unlock(rca_client* client, const char* api_key_name);

/* ---------------------------------------------------------------------------------------------
 * Information
 * ------------------------------------------------------------------------------------------- */

/** Returns the version of the linked library as "MAJOR.MINOR.PATCH" or
 *  "MAJOR.MINOR.PATCH-PRERELEASE". Compare it with RCA_VERSION_STRING to detect a game built
 *  against different headers than the library it loads. The string is static; never free it.
**/
RCA_API const char* rca_version(void);

#ifdef __cplusplus
}
#endif

#endif
