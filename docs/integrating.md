# Integrating a recomp

This guide takes a recomp from nothing to a release that earns achievements on
[RecompAchievements](https://recompachievements.org/). It is written for the recomp's developers:
you integrate the SDK yourselves, and this page covers each step in order. The API itself is
documented in
[`include/rca/rca.h`](https://github.com/RecompAchievements-org/librecompachievements/blob/main/include/rca/rca.h)
and in the API reference attached to each [release](#prebuilt-packages), and
[`examples/console/main.c`](https://github.com/RecompAchievements-org/librecompachievements/blob/main/examples/console/main.c)
shows every call working together.

1. [Your game on the platform](#1-your-game-on-the-platform)
2. [Adding the SDK to your build](#2-adding-the-sdk-to-your-build)
3. [Integrating it in code](#3-integrating-it-in-code)
4. [Offline play and what players see](#4-offline-play-and-what-players-see)
5. [Testing without the real platform](#5-testing-without-the-real-platform)
6. [Shipping a release build](#6-shipping-a-release-build)
7. [Checklist and troubleshooting](#7-checklist-and-troubleshooting)

## 1. Your game on the platform

A recomp's developers manage its game in the developer portal,
[recompachievements.org/dev](https://recompachievements.org/dev). Developers are invited: write to
[contact@recompachievements.org](mailto:contact@recompachievements.org) to be added to your game.
In the portal:

- **Game ID:** shown in the Game Keys section; the game passes it as `rca_config.game_id`. It
  never changes and isn't secret.
- **Game key:** issued in the Game Keys section and shown once. It goes only into release builds
  (see [section 6](#6-shipping-a-release-build)); never commit it.
- **Achievement set:** written as a draft (by hand, or imported from a CSV file) and sent for
  review; unlocks count only once a moderator publishes it. Each achievement has an
  `apiKeyName` (e.g. `BOSS_FIRST`), the name your code reports; it never changes once the set is
  published. Titles, descriptions, and icons must be your own, not copied from the original
  game's trophies or another achievement service.
- **Verified builds:** register the SHA-256 of each official build's executable. Only verified
  builds can earn hardcore unlocks.
- **Toggles and mods:** classify every option the game reports as an assist or allowed (an option
  that's on but not classified counts as an assist), and list the mods allowed in hardcore.
- **Presence:** the line shown on a player's profile and the home page while they play, such as
  "Exploring {area}", is a template the game fills in with `rca_presence_set()`. Write one per
  key in the portal's Presence section, in English (required), Spanish, and Portuguese; a key
  without a template, or a missing value, shows "Playing <game>".

## 2. Adding the SDK to your build

### From source (recommended)

Add the SDK as a Git submodule or with CMake's `FetchContent`, and link the `rca::rca` target.
Pin a release tag, and update it when you choose to:

```cmake
include(FetchContent)
FetchContent_Declare(librecompachievements
    GIT_REPOSITORY https://github.com/RecompAchievements-org/librecompachievements.git
    GIT_TAG v1.0.0)
FetchContent_MakeAvailable(librecompachievements)

target_link_libraries(my_recomp PRIVATE rca::rca)
```

With a submodule, `add_subdirectory(third_party/librecompachievements)` does the same. Built this
way the SDK is a static library by default (add `-DBUILD_SHARED_LIBS=ON` for a shared one), and its
tests and examples are left out. It needs CMake 3.21 or newer and a C++17 compiler; the game itself
can be C or C++.

The SDK is licensed `MIT OR Apache-2.0`, so it can be used from GPL-2.0 and GPL-3.0 projects (under
the MIT option) as well as permissive or closed ones.

### Prebuilt packages

Each [release](https://github.com/RecompAchievements-org/librecompachievements/releases) carries
the SDK as a shared library, built and tested on each platform:

| Package | Contents |
|---|---|
| `librecompachievements-<version>-windows-x64.zip` | `recompachievements.dll` (with Microsoft's runtime built in, so players need no redistributable), its import `.lib`, the `.pdb` debug symbols |
| `librecompachievements-<version>-linux-x86_64.tar.gz` | `librecompachievements.so`, built in the Steam Runtime for SteamOS, the Steam Deck, and the Linux systems Steam supports |
| `librecompachievements-<version>-macos-universal.tar.gz` | `librecompachievements.dylib` for Apple Silicon and Intel, macOS 11 or newer |
| `librecompachievements-<version>-docs.zip` | The API reference as HTML (open `html/index.html`), with this guide |

Every library package also has the headers, the CMake package files, and the licenses: unpack it, point
`CMAKE_PREFIX_PATH` at it, and use `find_package(librecompachievements 1 REQUIRED)` with the same
`rca::rca` target. Ship the library next to your executable.

Check a download against the release's `SHA256SUMS.txt`, and that it was built by this repository's
release workflow from that release:

```bash
sha256sum --check --ignore-missing SHA256SUMS.txt
gh attestation verify librecompachievements-<version>-linux-x86_64.tar.gz \
  --repo RecompAchievements-org/librecompachievements
```

### Networking

The SDK sends HTTPS requests with what the operating system already has, so a recomp bundles no
TLS library:

| Platform | HTTP stack |
|---|---|
| Windows | WinHTTP (part of Windows) |
| Linux, Steam Deck | The system libcurl (`libcurl.so.4` or `libcurl-gnutls.so.4`), loaded when first needed |
| macOS | The system libcurl (part of macOS), loaded when first needed |

The SDK never links libcurl at build time: a game starts and plays normally on a Linux system
without it, only without achievements. A game that already has an HTTP client can supply its own
instead through `rca_transport` in [`include/rca/transport.h`](https://github.com/RecompAchievements-org/librecompachievements/blob/main/include/rca/transport.h). Either
way, the SDK only sends requests over HTTPS (plain HTTP only to this computer, for development),
checks certificates, and never follows redirects.

## 3. Integrating it in code

### Ground rules

- **Opt-in.** Achievements are a setting the player turns on (in your launcher or options menu),
  off by default. When it's off, don't create the client at all: the game must play exactly the
  same without achievements.
- **One thread.** Call every SDK function from the same thread, normally the game's main thread.
  Every call returns at once; the SDK does its networking on a thread of its own.
- **One poll per frame.** `rca_poll()` hands you events and log lines, on your thread. Nothing
  reaches the game any other way, and the SDK never calls into the game from its own thread.
- **Never block on it.** No game logic waits for the platform: show your own unlock popup at once,
  and treat everything from the SDK as information that arrives later.

### Create the client at startup

```c
#include <rca/rca.h>

rca_client* client = NULL;

void achievements_start(void) {
    rca_config config;
    rca_config_init(&config);                 /* Always first: sets the size and defaults */
    config.game_id = "0193f19c-4a2b-7e10-8c3d-5f6a7b8c9d0e"; /* From the portal */
    config.game_key = MYGAME_RCA_GAME_KEY;    /* Injected by the release build (section 6) */
    config.game_version = MYGAME_VERSION;     /* Your own version, for diagnostics */
    config.locale = "es";                     /* Achievement text: "en", "es", or "pt" */
    config.log = my_log;                      /* Optional: SDK log lines, in your log */

    if (rca_client_create(&config, &client) != RCA_OK) {
        client = NULL; /* Malformed settings (e.g. no key in a dev build): play on without */
    }
}
```

- `rca_config.data_dir` chooses where the SDK keeps the player's link and unsent unlocks; by
  default it's the operating system's per-user folder (`%LOCALAPPDATA%\RecompAchievements` on
  Windows, `~/.local/share/RecompAchievements` on Linux, `~/Library/Application
  Support/RecompAchievements` on macOS). Keep it writable; a portable build can point it at its
  own folder.
- `rca_config.executable_path` is the file whose SHA-256 identifies the build. By default it's
  the running process; set it when the program that runs isn't the one you register (for
  example, when a launcher starts the game through a wrapper).
- Every SDK function accepts a NULL client safely: it does nothing and returns an error (or 0),
  so the rest of your code needn't check whether achievements are on.

### The event loop

```c
void achievements_frame(void) {
    rca_event event;
    while (rca_poll(client, &event)) {
        switch (event.type) {
        case RCA_EVENT_LINK_CODE:          /* Show the link screen (below) */
        case RCA_EVENT_LINKED:             /* Linked: close it, start a session if playing */
        case RCA_EVENT_LINK_FAILED:        /* event.data.link_failed.reason: offer to retry */
        case RCA_EVENT_SESSION_STARTED:    /* Achievements list ready; hardcore or not */
        case RCA_EVENT_SESSION_FAILED:     /* event.data.session_failed.reason */
        case RCA_EVENT_HARDCORE_CHANGED:   /* e.g. after an assist was turned on */
        case RCA_EVENT_UNLOCK_RESULT:      /* The platform recorded an unlock */
        case RCA_EVENT_UNLOCK_REJECTED:    /* The platform refused one */
        case RCA_EVENT_MEDAL_EARNED:       /* An unlock earned or raised a completion medal */
        case RCA_EVENT_SIGNED_OUT:         /* The link was revoked on the website */
        case RCA_EVENT_UPDATE_REQUIRED:    /* This build can't use achievements any more */
        default:
            break;
        }
    }
}
```

Strings in an event stay valid until the next `rca_poll()` call: copy what you keep. Later 1.x
versions may add event types: ignore the ones you don't handle, as the `default:` case does.

### The link screen

The player connects their account once, by approving a short code on the website; no password
ever goes through the game. When they turn achievements on and the game isn't linked yet:

```c
if (!rca_is_linked(client)) {
    rca_link_begin(client, "Steam Deck"); /* Shown to the player when they approve */
}
```

Then, on `RCA_EVENT_LINK_CODE`, show a screen with:

- the code, `event.data.link_code.user_code` (e.g. `BDFH-KLMN`), in large letters;
- where to enter it, `event.data.link_code.verification_uri` (recompachievements.org/link);
- optionally a QR code of `event.data.link_code.verification_uri_complete`, which has the code
  filled in, for players on a handheld or a TV;
- a Cancel button (`rca_link_cancel()`), and a countdown from `expires_in_seconds` if you like.

`RCA_EVENT_LINKED` closes the screen ("Linked as *username*"). The link is saved, so later runs
start linked. On `RCA_EVENT_LINK_FAILED`, say why (expired, denied, no connection) and offer to try
again. Give players a way to sign out in the same settings, with `rca_unlink()`.

### Sessions

A session is one player playing your game, from when gameplay starts (a save loaded, a new game)
until they quit to the menu or exit. It records what decides whether unlocks are hardcore: the
build, the toggles, and the mods.

```c
const rca_toggle toggles[] = {
    {"infinite_health", cheats.infinite_health}, /* Every toggle the game has, on or off */
    {"uncapped_fps", settings.uncapped_fps},
};
rca_session_options options;
rca_session_options_init(&options);
options.toggles = toggles;
options.toggle_count = 2;
options.mods = active_mods;          /* rca_mod {id, version} for each active mod */
options.mod_count = active_mod_count;
rca_session_start(client, &options);
```

- **Toggle keys** are your own names, registered in the portal, where each is classified as an
  assist or allowed. Report every toggle, on or off, at start, and each change while playing
  with `rca_session_set_toggle()`. Turning an assist on makes the rest of the session softcore,
  even if it's turned off again.
- **Mods:** report the full list after any change with `rca_session_set_mods()`.
- **`RCA_EVENT_SESSION_STARTED`** means the platform accepted the session. From then on,
  `rca_achievement_count()` and `rca_achievement_at()` list the game's achievements in the
  player's language, with their progress, and `rca_unlock_state_of()` gives one achievement's
  progress. When `data.session_started.hardcore` is 0, `softcore_reasons` says why: an unverified
  build, an assist, or a mod that isn't allowed. Tell the player, so they know how to earn
  hardcore unlocks.
- **`RCA_EVENT_SESSION_FAILED`**: the account can't earn achievements yet (no confirmed email),
  the set isn't published yet, or this build needs an update. Show a short notice; the game plays
  on.
- **Presence:** `rca_presence_set(client, "exploring", &area, 1)` reports the presence key
  `exploring` with values such as `{"area", "Old Harbor"}`, which fill in that key's template. Call it when the player's situation
  changes, not every frame; it goes out with the next heartbeat.
- **End:** `rca_session_end()` when gameplay ends. `rca_client_destroy()` also ends it.

**Co-op.** The host calls `rca_party_id_generate()` and shares the ID through the game's own
networking; every player passes it in `rca_session_options.party_id`. Each player still has their
own session and unlocks; the party groups them on the platform.

### Unlocks

When the player earns an achievement, report it by its `apiKeyName`, and show your own popup **at
once** from `rca_achievement_at()`. Don't wait for the platform:

```c
rca_unlock(client, "BOSS_FIRST");
```

**Where to call it in a recomp.** Report the moment the game itself decides the player earned it:

- **A hook on the game's own function**: the recompiled function that records a boss defeat,
  awards an item, or marks a chapter cleared. Most recomp runtimes can override or wrap a
  function; call `rca_unlock()` there, after the original runs.
- **A check of the game's state once per frame**: a flag in the save data or a counter in memory.
  Unlock on the change you see while the player plays (the flag going from 0 to 1), not because a
  loaded save already has it set.
- **The game's own trophy or achievement calls**, if the original platform had them and your
  runtime implements them: map each trophy to your own achievement in the set.

Then, in the event loop:

- `RCA_EVENT_UNLOCK_RESULT`: `data.unlock_result.outcome` (unlocked, upgraded from softcore, or
  already had it) and `state`, the player's progress now (softcore or hardcore).
- `RCA_EVENT_UNLOCK_REJECTED`: the platform refused it, usually a name that isn't in the published
  set. Log it; the player already saw your popup, so don't take it back.
- `RCA_EVENT_MEDAL_EARNED`: right after the result of the unlock that earned it, the player's
  completion medal for the game went up: `data.medal_earned.tier` is now `RCA_MEDAL_SILVER`
  (every progression achievement and a win condition), `RCA_MEDAL_GOLD` (the same, all hardcore),
  or `RCA_MEDAL_PLATINUM` (every achievement hardcore). It comes once per medal, so it's a good
  moment for a celebration screen. Medals only go up through play, and a tier can be skipped (a
  hardcore finish goes straight to Gold). Ignore tiers your build doesn't know: later versions add
  some for subsets. Which achievements are progression steps and win conditions is set in the
  developer portal.

`rca_unlock()` works from `rca_session_start()` on, even before `RCA_EVENT_SESSION_STARTED`.
Without a session it returns `RCA_ERROR_INVALID_STATE`. When the achievement list is known and the
name isn't in it, it returns `RCA_ERROR_UNKNOWN_ACHIEVEMENT` at once, which catches typos during
development.

### At exit

```c
rca_client_destroy(client); /* Ends the session and sends what it can in time */
```

## 4. Offline play and what players see

- **Hardcore** unlocks come from a session the platform accepted while online, on a verified
  build, with no assists and only allowed mods. Everything else is **softcore**. Softcore unlocks
  still count on the player's profile, and earning one again in hardcore upgrades it.
- **No connection:** the game plays the same. The session keeps trying to start, and unlocks wait.
  Those earned before the platform accepts the session sync later as an offline session
  (softcore); those earned after it go to the session and can count as hardcore.
- **Unsent unlocks are kept on disk** in the data folder, so they survive the game exiting or
  crashing, and are sent the next time the game runs. Their results arrive then as ordinary
  `RCA_EVENT_UNLOCK_RESULT` events (and `RCA_EVENT_MEDAL_EARNED`, after the one that completed a
  medal). A session the platform accepted keeps its hardcore status for those late unlocks.
- **Unlocks belong to the account they were earned with.** If the player unlinks, the SDK tries
  once to send what's waiting and then deletes the rest; if the link is revoked on the website, the
  waiting unlocks are deleted. They're never sent to another account.
- **One copy at a time:** a second copy of the game running at once keeps its unlocks in memory
  only (the log says so).

## 5. Testing without the real platform

Never use your release key during development: the platform records every real unlock. Instead:

- **The mock server**, [`tools/mock-server/mock_server.py`](https://github.com/RecompAchievements-org/librecompachievements/blob/main/tools/mock-server/mock_server.py)
  (Python 3.8+, standard library only), is the platform's SDK API in memory, with the protocol's
  public example key. It approves link codes by itself, and its `/__mock/*` controls simulate
  outages and problems:

  ```bash
  python3 tools/mock-server/mock_server.py --port 8080   # serves http://127.0.0.1:8080
  ```

  Point your game at it with `config.api_base_url = "http://127.0.0.1:8080"` and the example key
  from [`examples/console/main.c`](https://github.com/RecompAchievements-org/librecompachievements/blob/main/examples/console/main.c). Running the console example
  against it is a quick way to see the whole flow.
- **A local copy of the platform**,
  [recompachievements-web](https://github.com/RecompAchievements-org/recompachievements-web), runs
  the real website and API on your computer: your own achievement set, key, verified builds,
  toggles, and mods, end to end. See [Testing against a local platform](#testing-against-a-local-platform).

### Testing against a local platform

Everything here stays on your computer: accounts, keys, and unlocks on the local platform are
separate from recompachievements.org.

1. **Run the platform.** Follow "Getting started" in the recompachievements-web README: the
   database (`docker compose up -d`), the API (on `http://localhost:5080`), and the website
   (`npm run dev`, on `http://localhost:3000`). The local platform sends no email: confirmation
   links are printed in the API's console instead.
2. **Create two accounts** on `http://localhost:3000`: one for you as the game's developer, and one
   as the reviewer who publishes your set. A set only goes live once someone who doesn't develop
   the game approves it, locally too. Confirm both with the links from the API's console.
3. **Make the reviewer an admin.** A new local database has no admin yet, so give the role once,
   directly in the local database:

   ```bash
   docker compose exec postgres psql -U recomp -d recompachievements \
     -c "UPDATE users SET role = 'admin' WHERE username = 'your-reviewer-name';"
   ```

4. **Create your game.** Signed in as the reviewer, open `/admin`, create the game, and add your
   developer account to it.
5. **Set it up as the developer.** In the developer portal (`/dev`), the same steps as on the real
   platform ([section 1](#1-your-game-on-the-platform)): write the achievement set (or import your
   CSV file) and send it for review, issue a game key, register the SHA-256 of your build, and
   classify your toggles and mods. Note the game ID and the key: they only work on this local
   platform.
6. **Publish the set.** Signed in as the reviewer, open `/moderation/sets` and approve it.
7. **Point your game at it:** `config.api_base_url = "http://localhost:5080"`, with the local game
   ID and key. Link it as a player would: the game shows a code, and you approve it at
   `http://localhost:3000/link`, signed in with either account.

To test a lost connection, stop the API while you play and start it again; to test a fully offline
session, start the game while the API is stopped. Your unlocks show up on your profile on the
local website, with a Hardcore badge on the hardcore ones.

Things worth testing before a release: linking and unlinking; an unlock while online; an unlock
with the network unplugged, then reconnecting; starting the game offline; quitting right after an
unlock; turning an assist on mid-session; and every achievement's trigger at least once.

## 6. Shipping a release build

The game key goes only into the builds players download, and never into a repository. For a recomp
built on GitHub Actions:

1. Store the key from the portal as a repository secret, e.g. `RCA_GAME_KEY`.
2. Pass it to CMake in the release workflow, from the secret:

   ```yaml
   - run: cmake --preset release -DMYGAME_RCA_GAME_KEY="${{ secrets.RCA_GAME_KEY }}"
   ```

3. Turn the option into a constant the game passes as `rca_config.game_key`:

   ```cmake
   set(MYGAME_RCA_GAME_KEY "" CACHE STRING "RecompAchievements game key (release builds only)")
   target_compile_definitions(my_recomp PRIVATE MYGAME_RCA_GAME_KEY="${MYGAME_RCA_GAME_KEY}")
   ```

   ```c
   config.game_key = MYGAME_RCA_GAME_KEY; /* Empty in builds without the secret */
   ```

   An empty key makes `rca_client_create()` fail, and the game plays on without achievements, so
   builds from a plain checkout never need a key.

4. After the release is built, register the SHA-256 of its executable in the portal, so it counts
   as a verified build:

   ```bash
   sha256sum my_recomp            # Linux and Steam Deck
   certutil -hashfile my_recomp.exe SHA256   # Windows
   ```

If players build the game themselves from their own copy (so each executable is different), talk
to us at [contact@recompachievements.org](mailto:contact@recompachievements.org) before release
about how your builds get verified.

If a key ever leaks, replace it in the portal and ship a build with the new one; builds with the
old key get `RCA_EVENT_UPDATE_REQUIRED`.

## 7. Checklist and troubleshooting

### Before your first release

- [ ] Achievements are off by default, and the game plays the same with them off.
- [ ] The link screen shows the code, the address, and a way to cancel; players can sign out.
- [ ] Every toggle is reported at session start and on change, with the same keys as in the
      portal, and every one is classified there.
- [ ] Every achievement in the set is triggered by the game, by its exact `apiKeyName`.
- [ ] Your popup appears at once, without waiting for the platform.
- [ ] `RCA_EVENT_SESSION_FAILED`, `RCA_EVENT_SIGNED_OUT`, and `RCA_EVENT_UPDATE_REQUIRED` each show
      the player a short notice.
- [ ] The release key comes from your CI secrets, and nothing in the repository contains it.
- [ ] The release executable's SHA-256 is registered, and the set is published.

### Troubleshooting

Set `rca_config.log` and `log_level = RCA_LOG_DEBUG` while integrating: the SDK explains in its
log what it does and why a request failed. Log lines never contain the game key or the player
token, so they're safe to share in bug reports.

| What you see | Why, and what to do |
|---|---|
| `rca_client_create()` returns `RCA_ERROR_INVALID_ARGUMENT` | A missing or malformed game ID or key (an empty key in a build without the secret), or an `http://` address that isn't this computer |
| No events at all | `rca_poll()` isn't called every frame, or from another thread than the other calls |
| Requests fail on Linux, and the log says "no HTTP stack available" | libcurl isn't installed (`libcurl.so.4`). Most systems and the Steam Runtime have it |
| `RCA_EVENT_SESSION_FAILED` with `CANNOT_COLLECT` | The player's account has no confirmed email yet; the website tells them how |
| `RCA_EVENT_SESSION_FAILED` with `SET_NOT_ACTIVE` | The achievement set isn't published yet |
| Every session is softcore | Check `softcore_reasons`: an unregistered build hash, a toggle that's on but unclassified or an assist, or a mod that isn't allowed |
| `RCA_ERROR_UNKNOWN_ACHIEVEMENT` or `RCA_EVENT_UNLOCK_REJECTED` | The name isn't in the published set: check its spelling against the portal |
| `RCA_EVENT_UPDATE_REQUIRED` | The game key in this build was replaced, or this SDK version is too old: ship an update |

Questions and ideas: [Discussions](https://github.com/RecompAchievements-org/librecompachievements/discussions).
How your integration went, good or bad:
[integration feedback](https://github.com/RecompAchievements-org/librecompachievements/issues/new?template=integration-feedback.yml).
Bugs in the SDK: [issues](https://github.com/RecompAchievements-org/librecompachievements/issues).
Security problems: see [SECURITY.md](https://github.com/RecompAchievements-org/librecompachievements/blob/main/SECURITY.md).
