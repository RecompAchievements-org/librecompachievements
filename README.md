# librecompachievements

[![Latest Release](https://img.shields.io/github/v/release/RecompAchievements-org/librecompachievements.svg?color=8a2be2)](https://github.com/RecompAchievements-org/librecompachievements/releases/latest)
[![CI](https://img.shields.io/github/actions/workflow/status/RecompAchievements-org/librecompachievements/ci.yml.svg?branch=develop&label=CI)](https://github.com/RecompAchievements-org/librecompachievements/actions/workflows/ci.yml)
[![License: MIT OR Apache-2.0](https://img.shields.io/badge/license-MIT%20OR%20Apache--2.0-d73a49.svg)](#license)
[![Platform: Windows | Linux | Steam Deck | macOS](https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20Steam%20Deck%20%7C%20macOS-blue.svg)](docs/integrating.md)
[![API: C99 | C++17](https://img.shields.io/badge/API-C99%20%7C%20C%2B%2B17-555.svg)](include/rca/rca.h)
[![Discord](https://img.shields.io/badge/chat-Discord-5865F2.svg?logo=discord&logoColor=white)](https://discord.gg/8pYJtzvN5j)

C/C++ client SDK for [RecompAchievements](https://recompachievements.org/): achievement tracking
for native static recompilations.

> **Status: stable (1.x).** Linking a player's account, sessions (achievements, hardcore status,
> presence, co-op parties), and unlocks (with the completion medals they earn) work against the
> live platform API (`https://api.recompachievements.org`, the default). Unsent unlocks are kept on
> disk and synced when the game runs again, so offline play works too. Every 1.x release keeps games built against
> an earlier one working: see [Stability](#stability).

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
```

On Windows, use the `msvc` preset (Visual Studio) for all three commands.

| Preset | Purpose |
|---|---|
| `debug`, `release` | Everyday builds |
| `ci` | Debug build with warnings as errors, as CI runs it |
| `asan`, `tsan` | AddressSanitizer + UndefinedBehaviorSanitizer, and ThreadSanitizer (GCC or Clang) |
| `tidy` | Builds the library with `clang-tidy` checks as errors (`clang-tidy` on `PATH`) |
| `fuzz` | libFuzzer targets with ASan + UBSan (Clang on Linux; Apple Clang lacks libFuzzer) |
| `msvc` | Visual Studio on Windows |

Add `-DBUILD_SHARED_LIBS=ON` to the configure step for a shared library instead of a static one.
Format C and C++ files with `clang-format` 23 (`.clang-format`) before opening a pull request.

The tests include networking tests against a mock of the platform's API
([`tools/mock-server/mock_server.py`](tools/mock-server/mock_server.py), Python 3.8+ standard
library only); CMake skips them when Python isn't found.

The two readers of outside input, the JSON reader (network responses) and the unlock queue reader
(a file on the player's disk), have libFuzzer targets in [`tests/fuzz/`](tests/fuzz/). CTest runs
each over its seed corpus; to fuzz one for a while:

```bash
cmake --preset fuzz && cmake --build --preset fuzz && ctest --preset fuzz
mkdir -p build/fuzz/corpus
./build/fuzz/tests/fuzz/rca_fuzz_json -max_total_time=300 -dict=tests/fuzz/json.dict \
    build/fuzz/corpus tests/fuzz/corpus/json   # or rca_fuzz_journal with corpus/journal
```

### The API reference

The public headers are documented in Doxygen form, and the HTML reference (the headers, the
[integration guide](docs/integrating.md), and the example) is built with
[Doxygen](https://www.doxygen.nl/) 1.9.8 or newer from the repository root:

```bash
mkdir -p build/docs && RCA_VERSION=dev doxygen docs/Doxyfile   # writes build/docs/html/index.html
```

Any warning fails the run, so every public declaration needs its documentation. CI builds it on
each pull request, and every release attaches it as `librecompachievements-<version>-docs.zip`.

### The example

[`examples/console/main.c`](examples/console/main.c) is a small console "game" in C that does
everything a recomp does: links the player, starts a session, lists the achievements, earns one in
hardcore, turns on an assist, earns another (softcore), sets presence, and ends. It runs against
the mock server, with the protocol's public example key (which only the mock accepts), and CTest
runs it on every platform:

```bash
python3 tools/mock-server/mock_server.py --port 8080   # serves http://127.0.0.1:8080/api/sdk/v1
./build/debug/examples/rca_example_console http://127.0.0.1:8080 example-data
```

## Using the SDK in a recomp

**[Integrating a recomp](docs/integrating.md)** walks through everything, in order: setting up your
game in the developer portal, adding the SDK to your build, the link screen, sessions, unlocks,
offline play, testing against the mock server, shipping the game key, and a release checklist.

In short, add the SDK with CMake (or use a [prebuilt package](docs/integrating.md#prebuilt-packages)):

```cmake
add_subdirectory(third_party/librecompachievements)   # or FetchContent
target_link_libraries(my_recomp PRIVATE rca::rca)
```

Then, when the player has turned achievements on:

```c
#include <rca/rca.h>

rca_config config;
rca_config_init(&config);
config.game_id = "0193f19c-4a2b-7e10-8c3d-5f6a7b8c9d0e"; /* From the developer portal */
config.game_key = MYGAME_RCA_GAME_KEY;                 /* Injected by the release build */

rca_client* client = NULL;
rca_client_create(&config, &client);
if (!rca_is_linked(client)) {
    rca_link_begin(client, "Steam Deck"); /* RCA_EVENT_LINK_CODE: show the code to the player */
}

rca_session_options options;          /* When gameplay starts */
rca_session_options_init(&options);
rca_session_start(client, &options);

rca_unlock(client, "BOSS_FIRST");     /* When the player earns one; show your popup at once */

rca_event event;                      /* Every frame, on the same thread */
while (rca_poll(client, &event)) { /* Linked, session started, unlock results... */ }

rca_client_destroy(client);           /* At exit */
```

The API is documented in [`include/rca/rca.h`](include/rca/rca.h) (browsable in the API
reference zip attached to each release), and [`examples/console/main.c`](examples/console/main.c)
uses all of it.

## Stability

From 1.0.0 the SDK follows [Semantic Versioning](https://semver.org/), and every 1.x release keeps
games built against an earlier 1.x release working, so a recomp can update the SDK (or ship a
newer shared library) without changing its code:

- **The C API and ABI** change only compatibly: new functions, new enum values, and new fields at
  the end of the structs the game fills in and sizes with `struct_size` (`rca_config`,
  `rca_session_options`, `rca_transport`). CI checks every change against the latest release. Games
  should ignore event types and other enum values they don't handle, since later versions add some.
- **The unlock queue on disk** written by any 1.x release is read by later ones, so unlocks not yet
  sent survive an update.
- **The platform API** the SDK calls (`/api/sdk/v1`) stays served for released SDKs.

A change that would break any of these needs SDK 2.0.

## Repository structure

```
librecompachievements/
├── include/rca/        # Public C API (the only binary interface)
├── src/                # Implementation (C++17)
├── cmake/              # Build helpers, version header, and package config templates
├── tests/              # Unit tests (doctest), a C header test, an install test (tests/package),
│                       #   and libFuzzer targets with their seed corpus (tests/fuzz)
├── docs/               # The integration guide, and the API reference's Doxyfile and front page
├── examples/           # The console example game (examples/console)
├── third_party/        # Vendored libraries, listed with versions and licenses in its README
├── tools/mock-server/  # Mock of the platform's SDK API, for tests and local development
├── CMakePresets.json   # Build, test, sanitizer, and lint presets
└── .github/            # CI and release workflows, and the integration feedback form
```

Release notes are in [CHANGELOG.md](CHANGELOG.md).

## Contributing

Issues and ideas are welcome; please open an issue to discuss larger changes before a pull
request. Write code, comments, docs, and commit messages in English, and update any documentation
your change affects in the same pull request. CI also compares the library's ABI with the newest
release and fails a change that would break games built against it (see [Stability](#stability)). AI-assisted contributions should follow [`AGENTS.md`](AGENTS.md).

Integrated the SDK into a recomp? Tell us how it went with the
[integration feedback](https://github.com/RecompAchievements-org/librecompachievements/issues/new?template=integration-feedback.yml)
form: what worked, what didn't, and what the docs were missing.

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
