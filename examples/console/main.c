/** A small console "game" that uses librecompachievements the way a recomp would: it links the
 *  player, starts a session, lists the achievements, earns two of them (the second after turning
 *  on an assist, so it's softcore), sets presence, and ends.
 *
 *  It runs against the SDK's mock server, never the real platform:
 *    python3 tools/mock-server/mock_server.py --port 8080
 *    rca_example_console http://127.0.0.1:8080 example-data
 *  The game key below is the protocol's public example key, which only the mock server accepts.
 *  A real game gets its key from its release pipeline's secrets and never commits it.
**/
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#define _POSIX_C_SOURCE 199309L
#include <time.h>
#endif

#include <rca/rca.h>

#include <stdio.h>
#include <string.h>

#define GAME_ID "0193f19c-4a2b-7e10-8c3d-5f6a7b8c9d0e"
#define EXAMPLE_GAME_KEY "rca_gk_AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8"

static void sleep_ms(unsigned milliseconds) {
#ifdef _WIN32
    Sleep(milliseconds);
#else
    struct timespec wait;
    wait.tv_sec = (time_t)(milliseconds / 1000U);
    wait.tv_nsec = (long)(milliseconds % 1000U) * 1000000L;
    nanosleep(&wait, NULL);
#endif
}

static void print_log(void* user_data, rca_log_level level, const char* message) {
    (void)user_data;
    printf("  [sdk %s] %s\n", level >= RCA_LOG_WARNING ? "warning" : "info", message);
}

static const char* state_name(rca_unlock_state state) {
    return state == RCA_UNLOCK_HARDCORE   ? "hardcore"
           : state == RCA_UNLOCK_SOFTCORE ? "softcore"
                                          : "locked";
}

static const char* medal_name(rca_medal_tier tier) {
    return tier == RCA_MEDAL_PLATINUM ? "Platinum"
           : tier == RCA_MEDAL_GOLD   ? "Gold"
           : tier == RCA_MEDAL_SILVER ? "Silver"
                                      : "a new kind of medal";
}

// Polls until an event of `type` arrives (printing every event), or `seconds` pass.
static int wait_for(rca_client* client, rca_event_type type, rca_event* out, int seconds) {
    int waited_ms = 0;
    while (waited_ms < seconds * 1000) {
        rca_event event;
        while (rca_poll(client, &event)) {
            switch (event.type) {
            case RCA_EVENT_LINK_CODE:
                printf("> Go to %s and enter %s\n", event.data.link_code.verification_uri,
                       event.data.link_code.user_code);
                break;
            case RCA_EVENT_LINKED:
                printf("> Linked to %s\n", event.data.linked.username);
                break;
            case RCA_EVENT_SESSION_STARTED:
                printf("> Session started (%s)\n",
                       event.data.session_started.hardcore ? "hardcore" : "softcore");
                break;
            case RCA_EVENT_HARDCORE_CHANGED:
                printf("> Hardcore is now %s\n",
                       event.data.hardcore_changed.hardcore ? "on" : "off");
                break;
            case RCA_EVENT_UNLOCK_RESULT:
                printf("> Unlocked %s (%s)\n", event.data.unlock_result.api_key_name,
                       state_name(event.data.unlock_result.state));
                break;
            case RCA_EVENT_UNLOCK_REJECTED:
                printf("> Refused: %s\n", event.data.unlock_rejected.api_key_name);
                break;
            case RCA_EVENT_MEDAL_EARNED:
                printf("> Medal earned: %s\n", medal_name(event.data.medal_earned.tier));
                break;
            default:
                printf("> Event %d\n", (int)event.type);
                break;
            }
            if (event.type == type) {
                *out = event;
                return 1;
            }
            if (event.type == RCA_EVENT_LINK_FAILED || event.type == RCA_EVENT_SESSION_FAILED ||
                event.type == RCA_EVENT_SIGNED_OUT || event.type == RCA_EVENT_UPDATE_REQUIRED) {
                return 0;
            }
        }
        sleep_ms(50);
        waited_ms += 50;
    }
    printf("> Timed out waiting for event %d\n", (int)type);
    return 0;
}

static int play(rca_client* client) {
    rca_event event;
    if (!rca_is_linked(client)) {
        if (rca_link_begin(client, "Console example") != RCA_OK ||
            !wait_for(client, RCA_EVENT_LINKED, &event, 30)) {
            return 0;
        }
    }

    const rca_toggle toggles[] = {{"infinite_health", 0}};
    rca_session_options options;
    rca_session_options_init(&options);
    options.toggles = toggles;
    options.toggle_count = 1;
    if (rca_session_start(client, &options) != RCA_OK ||
        !wait_for(client, RCA_EVENT_SESSION_STARTED, &event, 30)) {
        return 0;
    }
    for (size_t i = 0; i < rca_achievement_count(client); ++i) {
        rca_achievement achievement;
        if (rca_achievement_at(client, i, &achievement) == RCA_OK) {
            printf("  %-16s %2d points  %s: %s\n", achievement.api_key_name, achievement.points,
                   achievement.title, achievement.description);
        }
    }

    // Earned in a hardcore session: the game shows its own popup at once, then sends it.
    printf("* The player starts a new game\n");
    if (rca_unlock(client, "TEST_FIRST_STEP") != RCA_OK ||
        !wait_for(client, RCA_EVENT_UNLOCK_RESULT, &event, 30) ||
        event.data.unlock_result.state != RCA_UNLOCK_HARDCORE) {
        return 0;
    }

    printf("* The player turns on infinite health\n");
    if (rca_session_set_toggle(client, "infinite_health", 1) != RCA_OK ||
        !wait_for(client, RCA_EVENT_HARDCORE_CHANGED, &event, 30)) {
        return 0;
    }

    printf("* The player defeats the gate guardian\n");
    const rca_presence_value area = {"area", "Gate"};
    rca_presence_set(client, "exploring", &area, 1);
    if (rca_unlock(client, "TEST_GUARDIAN") != RCA_OK ||
        !wait_for(client, RCA_EVENT_UNLOCK_RESULT, &event, 30) ||
        event.data.unlock_result.state != RCA_UNLOCK_SOFTCORE) {
        return 0;
    }

    rca_session_end(client);
    rca_unlink(client); // Only so the example starts fresh next time.
    return 1;
}

int main(int argc, char** argv) {
    rca_config config;
    rca_config_init(&config);
    config.game_id = GAME_ID;
    config.game_key = EXAMPLE_GAME_KEY;
    config.game_version = "example";
    config.api_base_url = argc > 1 ? argv[1] : "http://127.0.0.1:8080";
    config.data_dir = argc > 2 ? argv[2] : "rca-example-data";
    config.log = print_log;

    printf("librecompachievements %s, platform %s\n", rca_version(), config.api_base_url);
    rca_client* client = NULL;
    if (rca_client_create(&config, &client) != RCA_OK) {
        printf("Couldn't create the client\n");
        return 1;
    }
    const int ok = play(client);
    rca_client_destroy(client);
    printf(ok ? "Done.\n" : "Failed.\n");
    return ok ? 0 : 1;
}
