# librecompachievements

C/C++ client SDK for [RecompAchievements](https://recompachievements.org/): achievement tracking
for native static recompilations.

> 🚧 **Status: in development, heading to Alpha v1.0.** Linking a player's account and sessions
> (achievements, hardcore status, presence, co-op parties) work; unlocks come next, then offline
> play. The API may change during the alpha.

The SDK is written in C++17 and exposes a plain C API (`include/rca/rca.h`), so any C or C++
recomp can use it. It builds on Windows, Linux (including the Steam Deck), and macOS. It talks to
the platform through the protocol in
[`docs/sdk-protocol.md`](https://github.com/RecompAchievements-org/recompachievements-web/blob/main/docs/sdk-protocol.md)
in recompachievements-web; recomps only call the SDK's C functions.

## Building

Requirements: **CMake 3.21+**, **Ninja**, and a C++17 compiler (GCC 10+, Clang, Apple Clang, or
Visual Studio 2022+).

```bash
cmake --preset debug          # configure into build/debug
cmake --build --preset debug  # build the library, tests, and example
ctest --preset debug          # run the tests
./build/debug/examples/rca_example_minimal
```

On Windows, use the `msvc` preset (Visual Studio) for all three commands.

| Preset | Purpose |
|---|---|
| `debug`, `release` | Everyday builds |
| `ci` | Debug build with warnings as errors, as CI runs it |
| `asan`, `tsan` | AddressSanitizer + UndefinedBehaviorSanitizer, and ThreadSanitizer (GCC or Clang) |
| `tidy` | Builds the library with `clang-tidy` checks as errors (`clang-tidy` on `PATH`) |
| `msvc` | Visual Studio on Windows |

Add `-DBUILD_SHARED_LIBS=ON` to the configure step for a shared library instead of a static one.
Format C and C++ files with `clang-format` 23 (`.clang-format`) before opening a pull request.

The tests include a networking test against a mock of the platform's API
([`tools/mock-server/mock_server.py`](tools/mock-server/mock_server.py), Python 3.8+ standard
library only); CMake skips it when Python isn't found. To run the mock server on its own, for
example while trying the SDK by hand:

```bash
python3 tools/mock-server/mock_server.py --port 8080   # serves http://127.0.0.1:8080/api/sdk/v1
```

## Using the SDK in a recomp

With CMake, add the SDK as a subdirectory (or with `FetchContent`) and link its target:

```cmake
add_subdirectory(third_party/librecompachievements)
target_link_libraries(my_recomp PRIVATE rca::rca)
```

Or install it (`cmake --install build/release --prefix <dir>`) and use
`find_package(librecompachievements 1 REQUIRED)` with the same `rca::rca` target.

### The client and the event loop

A game creates one client at startup, calls `rca_poll()` once per frame, and destroys the client
at exit. Every SDK call returns at once; the SDK does its networking on a thread of its own and
reports back through events, on the game's thread:

```c
#include <rca/rca.h>

rca_config config;
rca_config_init(&config);
config.game_id = "0193f19c-4a2b-7e10-8c3d-5f6a7b8c9d0e"; /* From the platform */
config.game_key = MYGAME_RCA_GAME_KEY;                 /* Injected by the release build */
config.game_version = "1.09.3";

rca_client* client = NULL;
if (rca_client_create(&config, &client) != RCA_OK) {
    /* Malformed settings: play on without achievements. */
}

/* When the player turns achievements on (e.g. in the launcher): */
if (!rca_is_linked(client)) {
    rca_link_begin(client, "Steam Deck");
}

/* Every frame: */
rca_event event;
while (rca_poll(client, &event)) {
    switch (event.type) {
    case RCA_EVENT_LINK_CODE:
        /* Show event.data.link_code.user_code and .verification_uri ("recompachievements.org/link"). */
        break;
    case RCA_EVENT_LINKED:
        /* Linked to event.data.linked.username; the link is saved for later runs. */
        break;
    case RCA_EVENT_LINK_FAILED:
        /* See event.data.link_failed.reason; offer to try again. */
        break;
    case RCA_EVENT_UPDATE_REQUIRED:
        /* This build can no longer use achievements: ask the player to update the game. */
        break;
    default:
        break;
    }
}

/* At exit: */
rca_client_destroy(client);
```

- **Linking:** the player connects their account once, by approving a short code on the website;
  no password ever goes through the game. The SDK saves the resulting player token in the per-user
  data folder (see `rca_config.data_dir`), so later runs start linked. `rca_unlink()` signs out.
- **Threads:** call every SDK function from the same thread. The log callback
  (`rca_config.log`) also runs only inside `rca_poll()`, and never receives the token or the key.
- **Game key:** never commit it. Pass it in from your release pipeline's secrets (for example a
  CMake option set from a CI secret), and use a development key for local builds.

### Sessions

Once the player is linked, start a session when gameplay begins, with every toggle the game has
and the mods that are active. The SDK identifies the build by the SHA-256 of the game's
executable (`rca_config.executable_path`, or the running process):

```c
const rca_toggle toggles[] = {{"infinite_health", 0}, {"uncapped_fps", 1}};
rca_session_options options;
rca_session_options_init(&options);
options.toggles = toggles;
options.toggle_count = 2;
rca_session_start(client, &options);

/* In the event loop: */
case RCA_EVENT_SESSION_STARTED:
    /* rca_achievement_count() / rca_achievement_at() now list the game's achievements, in
     * rca_config.locale, with the player's progress. If data.session_started.hardcore is 0,
     * data.session_started.softcore_reasons says why. */
    break;
case RCA_EVENT_SESSION_FAILED:   /* data.session_failed.reason, e.g. no confirmed email */
case RCA_EVENT_HARDCORE_CHANGED: /* e.g. after an assist was turned on */
case RCA_EVENT_SIGNED_OUT:       /* The link was revoked on the website: offer to link again */
    break;

/* During play: */
rca_session_set_toggle(client, "infinite_health", 1); /* The rest of the session is softcore */
const rca_presence_value area = {"area", "Cathedral Ward"};
rca_presence_set(client, "exploring", &area, 1);      /* Shown on the player's profile */

/* When gameplay ends (rca_client_destroy() also ends it): */
rca_session_end(client);
```

- While the platform can't be reached, the session keeps trying to start; the game plays on.
- **Co-op:** the host calls `rca_party_id_generate()` and shares the ID through the game's own
  networking; every player passes it in `rca_session_options.party_id`. Each player still has
  their own session and unlocks.

Unlocks come next.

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
instead through `rca_transport` in `include/rca/transport.h`. Either way, the SDK only sends
requests over HTTPS (plain HTTP only to `localhost`, for development), checks certificates, and
never follows redirects.

## Repository structure

```
librecompachievements/
├── include/rca/        # Public C API (the only binary interface)
├── src/                # Implementation (C++17)
├── cmake/              # Build helpers, version header, and package config templates
├── tests/              # Unit tests (doctest), a C header test, and an install test (tests/package)
├── examples/           # Example programs that use the SDK
├── third_party/        # Vendored libraries, listed with versions and licenses in its README
├── tools/mock-server/  # Mock of the platform's SDK API, for tests and local development
├── CMakePresets.json   # Build, test, sanitizer, and lint presets
└── .github/workflows/  # CI
```

Release notes are in [CHANGELOG.md](CHANGELOG.md).

## Contributing

The project is in its early stages. Issues and ideas are welcome; please open an issue to discuss
larger changes before a pull request. Write code, comments, docs, and commit messages in English,
and update any documentation your change affects in the same pull request. AI-assisted
contributions should follow [`AGENTS.md`](AGENTS.md).

**On AI assistance:** AI tools are used in the development of this project. Every change is
reviewed and committed by a human maintainer, and only people are credited as contributors.

Security vulnerabilities: please **do not** open a public issue; see [SECURITY.md](SECURITY.md).
General questions:
[contact@recompachievements.org](mailto:contact@recompachievements.org).

## License

Licensed under either of

- Apache License, Version 2.0 ([LICENSE-APACHE](LICENSE-APACHE) or
  <https://www.apache.org/licenses/LICENSE-2.0>)
- MIT license ([LICENSE-MIT](LICENSE-MIT) or <https://opensource.org/licenses/MIT>)

at your option.

SPDX-License-Identifier: `MIT OR Apache-2.0`

The MIT option keeps the SDK usable from GPL-2.0 projects such as
[bbport](https://github.com/deadinside28/bloodborne_pc). Apache-2.0 alone is not compatible with
GPL-2.0.

### Contribution

Unless you explicitly state otherwise, any contribution intentionally submitted for inclusion in
this work by you, as defined in the Apache-2.0 license, shall be dual licensed as above, without
any additional terms or conditions.
