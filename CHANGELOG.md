# Changelog

All notable changes to librecompachievements are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project
follows [Semantic Versioning](https://semver.org/spec/v2.0.0.html). From 1.0.0, every 1.x release
keeps games built against an earlier one working; the alpha versions (`1.0.0-alpha.N`) could change
the API between releases.

## [Unreleased]

## [1.1.0] - 2026-12-21

Completion medals reach the game. The API and ABI changed only compatibly and the unlock queue
format is unchanged, so games built against 1.0 keep working.

### Added

- Completion medals: `RCA_EVENT_MEDAL_EARNED` follows the result of an unlock that earned or raised
  the player's medal for the game, with its tier in `data.medal_earned` (`rca_medal_tier`: Silver,
  Gold, or Platinum), for online and offline unlocks alike. Games built against 1.0 keep working:
  they ignore the new event, and `rca_event` keeps its size.
- The mock server awards medals over its test achievements, by the platform's rules.

## [1.0.0] - 2026-12-10

The first stable release. From now on every 1.x release keeps games built against an earlier one
working: the C API and ABI change only compatibly, later versions read the unlock queue that
earlier ones wrote, and the platform API it calls (`/api/sdk/v1`) stays served. Games built
against the alpha versions keep working too: the API and the unlock queue format are unchanged
since alpha.2, and their unlocks are kept.

### Added

- A Stability section in the README: what every 1.x release promises.

### Fixed

- An exception on the SDK's thread (running out of memory, or one thrown by a game's own
  transport) no longer ends the game: it's logged and the SDK carries on.
- A response far larger than the platform sends now fails as a network error instead of using up
  memory, for the built-in transports and a game's own.
- Link answers with an impossible polling interval or code lifetime, and session answers whose
  session ID isn't a UUID, are refused as malformed.
- libcurl's certificate checks are now set explicitly instead of relying on its defaults.

### Changed

- `rca_client_create` refuses a `game_version` containing control characters such as line breaks
  (it's sent in a header), and URLs with spaces or control characters are never requested.
- A custom `rca_transport` is accepted at its 1.0 size or larger, so a later 1.x can add fields to
  it without refusing games built against 1.0.
- CI's ABI check now fails on any change that could break games built against the latest release;
  new functions, new enum values, and fields added at the end of the structs the game sizes with
  `struct_size` still pass.

## [1.0.0-alpha.3] - 2026-12-09

Ready for integrators: a step-by-step integration guide, a browsable API reference attached to
every release, and an issue form for feedback. The public API and the unlock queue format are
unchanged from alpha.2, so games built against it keep working.

### Added

- An API reference built with Doxygen from the public headers, with the integration guide and the
  console example, attached to every release as `librecompachievements-<version>-docs.zip`. Every
  function now lists its parameters and results.
- An integration guide for recomp developers, `docs/integrating.md`: setting up the game on the
  platform, adding the SDK to the build, the code a recomp needs (link screen, sessions, unlocks,
  co-op), offline play, testing (with the mock server or a local copy of the platform), shipping a
  release build, and troubleshooting. The README keeps a short quick start.

## [1.0.0-alpha.2] - 2026-12-09

Offline play and resilience: unlocks now survive the game exiting or crashing, and a game started
without a connection plays a fully offline session that syncs later as softcore. Both
limitations of alpha.1 are gone.

### Added

- Unsent unlocks are kept on disk in the data folder (`unlock_queue`, written atomically and
  checked on load) and sent when the game runs again, so they survive the game exiting or
  crashing. Unlocks of a session the platform accepted are replayed to it and can stay hardcore.
  A damaged queue file is set aside as `unlock_queue.corrupt`; a second copy of the game running
  at once keeps its unlocks in memory.
- Fully offline play: unlocks earned before the platform accepts the session (a game started
  without a connection, a slow start, a refused start) sync later as an offline session
  (softcore). Offline sessions are resent with the same ID, so a retry never counts twice, and
  are moved back in time if the computer's clock ran ahead of the platform's.
- Fuzzing: libFuzzer targets for the JSON reader and the unlock queue reader (`tests/fuzz`, the
  `RCA_BUILD_FUZZERS` option and the `fuzz` preset), run over their seed corpus and fuzzed for a
  fixed time on every pull request.

### Changed

- Unlocks belong to the account they were earned with: a revoked link deletes the ones still
  waiting, and `rca_unlink()` tries once to send them and deletes the rest. Both are logged with
  the count. Earlier, they were kept for whichever account linked next.
- Unlocks earned before the platform accepted the session go to an offline session instead of
  the online one, as the protocol now requires.
- The README explains where a game's ID, key, set, and verified builds come from (the platform's
  developer portal), and how to test without the release key, now that the platform API is live.

## [1.0.0-alpha.1] - 2026-12-01

The first alpha, for testing against the platform's SDK protocol. Known limitations: unlocks
waiting to be sent live in memory, so any not sent before the game exits are lost, and a game
started without a connection can't play a fully offline session yet. Both come with a later alpha.

### Added

- The client: `rca_config_init()`, `rca_client_create()`, `rca_client_destroy()`, and the event
  loop `rca_poll()`, with networking on the SDK's own thread and log lines delivered on the
  game's thread. `rca_result`, `rca_result_string()`, `rca_version()`, and the `RCA_VERSION_*`
  macros, to check that a game's headers match the library it loads.
- Linking a player's account with a short code approved on the website: `rca_link_begin()`,
  `rca_link_cancel()`, `rca_unlink()`, `rca_is_linked()`, and the `RCA_EVENT_LINK_CODE`,
  `RCA_EVENT_LINKED`, `RCA_EVENT_LINK_FAILED`, and `RCA_EVENT_UPDATE_REQUIRED` events. The player
  token is saved per user, readable only by them.
- Sessions: `rca_session_start()` with the game's toggles, mods, and an optional co-op party
  (`rca_party_id_generate()`), `rca_session_set_toggle()`, `rca_session_set_mods()`,
  `rca_presence_set()`, and `rca_session_end()`; heartbeats at the platform's pace; the game's
  achievements in its language through `rca_achievement_count()`, `rca_achievement_at()`, and
  `rca_unlock_state_of()`; the `RCA_EVENT_SESSION_STARTED`, `RCA_EVENT_SESSION_FAILED`,
  `RCA_EVENT_HARDCORE_CHANGED`, and `RCA_EVENT_SIGNED_OUT` events. The build is identified by the
  SHA-256 of the game's executable. Config fields `executable_path` and `locale`.
- Unlocks: `rca_unlock()` with `RCA_EVENT_UNLOCK_RESULT` and `RCA_EVENT_UNLOCK_REJECTED`, sent
  in order with toggle and mod changes and the time they were earned, retried while the platform
  can't be reached, kept for the next session when one fails to start, and sent as an offline
  session when the platform considers the session expired.
- Every request signed with the game key, as the protocol requires.
- HTTPS through the operating system: WinHTTP on Windows, the system libcurl on Linux, the Steam
  Deck, and macOS (loaded at runtime, never linked). Games can supply their own HTTP client with
  `rca_transport` (`rca/transport.h`).
- CMake build with presets, static and shared libraries, and an installable CMake package
  (`find_package(librecompachievements)`, target `rca::rca`).
- Prebuilt shared libraries on each release for Windows x64, Linux x86_64 (Steam Runtime), and
  macOS (universal), with `SHA256SUMS.txt` and signed build provenance; the Windows package
  includes debug symbols.
- The console example game (`examples/console`), run against the mock server in CI.
- CI on Linux (GCC and Clang), the Steam Runtime, macOS, and Windows, with sanitizers, clang-tidy,
  and clang-format checks.

[Unreleased]: https://github.com/RecompAchievements-org/librecompachievements/compare/v1.1.0...HEAD
[1.1.0]: https://github.com/RecompAchievements-org/librecompachievements/compare/v1.0.0...v1.1.0
[1.0.0]: https://github.com/RecompAchievements-org/librecompachievements/compare/v1.0.0-alpha.3...v1.0.0
[1.0.0-alpha.3]: https://github.com/RecompAchievements-org/librecompachievements/compare/v1.0.0-alpha.2...v1.0.0-alpha.3
[1.0.0-alpha.2]: https://github.com/RecompAchievements-org/librecompachievements/compare/v1.0.0-alpha.1...v1.0.0-alpha.2
[1.0.0-alpha.1]: https://github.com/RecompAchievements-org/librecompachievements/releases/tag/v1.0.0-alpha.1
