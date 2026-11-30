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

    /** Optional: folder for the SDK's files (the player token). NULL means the per-user folder of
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
 *  Does nothing if the game isn't linked.
**/
RCA_API rca_result rca_unlink(rca_client* client);

// 1 if the game holds a player token (a link was approved earlier), else 0.
RCA_API int rca_is_linked(const rca_client* client);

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
