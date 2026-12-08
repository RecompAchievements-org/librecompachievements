# Changelog

All notable changes to librecompachievements are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project
follows [Semantic Versioning](https://semver.org/spec/v2.0.0.html). Alpha versions
(`1.0.0-alpha.N`) may change the API between releases.

## [Unreleased]

### Changed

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

[Unreleased]: https://github.com/RecompAchievements-org/librecompachievements/compare/v1.0.0-alpha.1...HEAD
[1.0.0-alpha.1]: https://github.com/RecompAchievements-org/librecompachievements/releases/tag/v1.0.0-alpha.1
