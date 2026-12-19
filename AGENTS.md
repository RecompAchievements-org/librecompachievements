# AGENTS.md — librecompachievements

Shared rules for any AI coding agent working in this repository. Agent rules live only in
`AGENTS.md` files: don't create tool-specific files or folders such as `CLAUDE.md` or `.claude/`.

## Project context

`librecompachievements` is the C/C++ client SDK of [RecompAchievements](https://recompachievements.org/),
a community achievement-tracking platform for **native static recompilations and PC ports**. Recomps
embed the SDK and call the platform's game-client API (`/api/sdk/v1/...`), which lives in
[recompachievements-web](https://github.com/RecompAchievements-org/recompachievements-web). Two
documents there are the SDK's references, and it must follow both:

- [`docs/sdk-protocol.md`](https://github.com/RecompAchievements-org/recompachievements-web/blob/main/docs/sdk-protocol.md) — **the contract the SDK implements**: every endpoint,
  request and response field, request signing, error code (with the SDK's action for each), and
  versioning. A change the SDK needs goes into that document first, in its own web PR, before the
  SDK code (RULE-002).
- [`docs/achievement-system.md`](https://github.com/RecompAchievements-org/recompachievements-web/blob/main/docs/achievement-system.md) — the rules behind it: sets, hardcore and softcore,
  offline play, and scoring.

**Launch target: bbport** (Bloodborne, `bbport-pc` in the catalog) is the first recomp expected to
use the SDK, and a typical one: its developers integrate the SDK themselves. Check every SDK
decision against it:

- It builds as a C++ project on Windows, Linux, and the Steam Deck.
- It is licensed GPL-2.0, so the SDK must stay usable from GPL-2.0 code (the MIT option allows that).
- It has online co-op, so co-op unlocks and sessions with other players are first-class cases.

**Offline play.** Achievements are opt-in in the recomp (a launcher toggle), and the game plays the
same without them. The SDK queues unlocks on disk and sends them later: unlocks from an interrupted
online session can stay hardcore; unlocks from a session played fully offline sync as softcore.

## Hard guardrails (never break these)

- **No copyrighted game content in the repo.** Never add game binaries, ROMs, recompiled
  executables, ripped assets, game logos, or official trophy/achievement icons. Samples and tests
  use original or generated content.
- **No secrets in the repo.** Per-game secrets, API keys, and credentials never appear in code,
  samples, tests, or docs. Tests use dummy fixtures.
- **No infrastructure details.** Docs, code, and comments never include DNS records, IP addresses,
  hosting account, project, or plan names, or provider dashboard settings. The SDK talks only to
  the public API URL.
- **No personal or account email addresses.** The only public addresses are
  `contact@recompachievements.org` (general, legal, takedowns) and
  `security@recompachievements.org` (vulnerabilities).
- **Unlocks must not be forgeable.** Every SDK request is signed with the game key and checked by
  the server. Never weaken, skip, or make the signing optional, even for testing; use test fixtures
  instead. Sign each request when it is sent, never when it is queued, so a replaced key doesn't
  strand queued unlocks.
- **No defense details in docs.** Docs never describe how abuse protection works: no limits,
  thresholds, time windows, queue acceptance rules, anti-cheat methods, or heuristics. Say only
  that a feature is protected (e.g. "signed"); the details live in code and private notes. The
  signing format itself is protocol and is documented in `docs/sdk-protocol.md`; security never
  relies on it being secret.
- **License is `MIT OR Apache-2.0`.** Every dependency must allow the SDK to be shipped under
  both licenses and inside GPL-2.0 recomps: no copyleft, proprietary, "non-commercial only", or
  Apache-2.0-only dependencies. Flag any dependency before adding it.

## Layout and commands

| Path | Purpose |
|---|---|
| `include/rca/` | Public C API. Only plain C types and functions, marked `RCA_API`; no C++ types cross it |
| `src/` | Implementation in C++17, in namespace `rca`: `crypto/` (SHA-256, HMAC-SHA256), `encoding` (base64url, hex), `json` (strict RFC 8259 reader and writer), `random` (OS secure randomness, nonces, UUIDs), `signing` (game keys and request signatures), `transport/` (HTTP: WinHTTP on Windows, libcurl loaded at runtime elsewhere, and the adapter for a game's own `rca_transport`), `protocol` (paths, user agent, problem codes, HTTP dates), `storage` (data folder, player token file, atomic file writes, and the queue's file lock), `journal` (the on-disk unlock queue's format: versioned, checksummed, read strictly), `session` (session request bodies and responses), `build_hash` (find and hash the game's executable), `client` (the client and its worker thread: device link, sessions, heartbeats, retries, events), `api.cpp` (the public C functions). Everything but the public API is built as the `rca_core` object library, linked into the SDK and directly into the tests (a shared SDK exports only `rca_*`) |
| `cmake/` | Warning flags, the `version.h` template, and the package config template |
| `tests/` | doctest unit tests (`client_test.cpp` drives the client against `fake_server.hpp`, a scripted platform, at 1/1000 time scale), the journal tests (including a crash mid-write on POSIX), the C API tests, a C header test, the mock-server integration tests, `tests/package` (an installed-package consumer), and `tests/fuzz` (libFuzzer targets for the JSON and unlock queue readers, built with `RCA_BUILD_FUZZERS`, a seed corpus per target, and `json.dict`) |
| `docs/` | `integrating.md`, the step-by-step integration guide for recomp developers (keep it in step with the public API and the platform's developer portal), and the API reference: `Doxyfile` (Doxygen settings, run from the repository root into `build/docs/html`) and `reference.md` (its front page) |
| `examples/` | `console/main.c`: a C99 console "game" using the whole API against the mock server (public example key only); CTest runs it through `mock_server.py --run` with `{url}` |
| `third_party/` | Vendored libraries, each listed with version and license in `third_party/README.md` |
| `tools/mock-server/` | `mock_server.py`: the platform's SDK API in memory (Python 3.8+ standard library only), with signature checks and test-only `/__mock/*` controls. CTest runs the integration tests through `--run` |
| `CMakePresets.json` | `debug`, `release`, `ci`, `asan`, `tsan`, `fuzz` (Clang on Linux), `tidy`, `msvc` |
| `.github/ISSUE_TEMPLATE/` | `integration-feedback.yml`, the issue form for recomp developers reporting how an integration went (it reminds them never to paste keys or tokens), and `config.yml`, which sends questions to Discussions and vulnerabilities to private reports |
| `.github/workflows/ci.yml` | CI on PRs into `develop`/`main`, summarized by the `CI result` check; its `docs` job builds the API reference and fails on any Doxygen warning, and its `abi` job compares the shared library's public ABI with the newest `v*` release tag (`abidiff`, from the CI-only abigail-tools, judged by `.github/abi-check.py`), reports changes in the job summary, and fails on an incompatible one |
| `.github/workflows/release.yml` | On a published GitHub release: checks the tag against the SDK version, builds and tests the shared library on Windows, Linux (Steam Runtime), and macOS (universal), attaches the packages, the API reference (`librecompachievements-<version>-docs.zip`), and `SHA256SUMS.txt`, and signs build provenance (`actions/attest`). Run by hand, it's a dry run that attaches nothing |

Before handing work back, run `cmake --preset ci`, `cmake --build --preset ci`, and
`ctest --preset ci`, plus `clang-format --dry-run --Werror` on the changed C and C++ files. Run
the `asan`, `tsan`, and `tidy` presets when changing threads, memory handling, or many sources,
and the `fuzz` preset (each target for a few minutes) when changing the JSON or unlock queue
reader; add a seed to `tests/fuzz/corpus/` for each new input shape that its target accepts.
When changing a public header or a doc page, run `mkdir -p build/docs && RCA_VERSION=dev doxygen docs/Doxyfile`
(Doxygen 1.9.8, as on CI's Ubuntu 24.04; any warning fails it).

- The version is set in the root `CMakeLists.txt` (`project(VERSION …)` and
  `RCA_VERSION_PRERELEASE`); `rca/version.h` and `rca/export.h` are generated into the build
  folder's `generated/rca/` (outside any `include/rca/` path, so clang-tidy skips them), never
  committed.
- The oldest supported toolchain is the Steam Runtime's (GCC 10, CMake 3.25; CI checks it). C++17
  only: no C++20 features. Public headers stay valid C99.
- **Public header documentation:** every declaration in `include/rca/` is documented in Doxygen
  form: a `/** @brief … **/` block (with `@param` for every parameter and `@return` unless it
  returns `void`) before each function and type, `/**< … */` after each struct field and enum
  value, and each section inside an `@defgroup api_<name>` with `@{`/`@}`. Doxygen is a CI-only
  tool (GPL): it never ships or links.
- Internal headers are `.hpp` files with include guards (`RCA_<PATH>_HPP`); new sources go into
  `rca_core` in the root `CMakeLists.txt`.
- **Threading model:** public C functions run on the game's thread and only queue commands; one
  worker thread per client does all networking and queues events and log lines, which
  `rca_poll()` hands to the game. Never call the game's callbacks from the worker. Each worker
  step runs through `guarded`: an exception (out of memory, or one from the game's own transport)
  is logged and the worker rests briefly, so nothing on the worker can end the game.
- **Session order and tokens:** unlocks earned before the platform accepts a session go into its
  pending segment (`Session::before`), sent later as an offline session; after acceptance, unlocks
  and toggle/mod updates go through one ordered outbox (`Session::accepted.items`), each update
  with its own state snapshot, so the platform sees them in the order they happened. Every request
  of a session uses the token the session was started with (`Session::token`), never the client's
  current one; shutdown handles pending commands in the order the game gave them.
- **Unlock queue on disk:** every worker step that changes queued unlocks ends with `persist()`,
  which rewrites `<data folder>/<game_id>/unlock_queue` atomically. Unsent unlocks belong to the
  token they were earned with and are deleted, never resent, when it's signed out. The queue
  format is a shipped contract once a release carries it (RULE-004): later versions read or
  migrate it.
- **Game-thread reads:** what the game reads synchronously (`rca_achievement_at`,
  `rca_unlock_state_of`) belongs to the game's thread: the worker builds it and passes it through
  an event, and `rca_poll()` adopts it. Never let the game read data the worker is changing.
- **Config compatibility:** `rca_config` and other input structs only grow at the end; read each
  field through `has_field`/`field_or` (or `has_option` for `rca_session_options`) in `api.cpp`, so
  a game built with an older, smaller struct keeps working.
- **Public enums** have explicit values that never change and end with a `…_MAX_ENUM =
  0x7FFFFFFF` member, so any value a C caller passes is valid and the type stays 32 bits wide.
- **Networking rules:** requests go only to `https://`, or plain `http://` to `localhost`,
  `127.0.0.1`, or `[::1]` (`is_allowed_url`, which also refuses spaces and control characters);
  certificates are always checked, set explicitly even where it's the default; redirects are never
  followed; TLS 1.2 or newer; every transport, the game's own included, refuses a response body
  over `kMaxResponseBytes`; values from the server that end up in waits or request paths are
  checked before use (link timing, session IDs); a request's timeout is a total deadline (libcurl's
  `CURLOPT_TIMEOUT_MS`; WinHTTP runs asynchronously with the SDK's own deadline, because its
  synchronous timeouts didn't fire reliably in CI). The SDK never links libcurl at build time;
  its declarations are in `src/transport/curl_abi.hpp`, checked against `<curl/curl.h>` by
  `tests/curl_abi_test.cpp`.
- When the mock server changes, keep it matching recompachievements-web's `docs/sdk-protocol.md`;
  test-only endpoints stay under `/__mock/`.
- **JSON:** the SDK has its own reader and writer (`src/json.hpp`) instead of a vendored library,
  whose global C symbols could clash with one the game links. It is strict (RFC 8259, valid UTF-8,
  nesting capped at 32) and locale-independent; whole numbers are exact, others approximate (the
  protocol only uses whole numbers).
- **Cryptography:** the SDK implements only SHA-256 and HMAC-SHA256 (`src/crypto/`), each tested
  against the official NIST and RFC 4231 vectors and the protocol's worked signing example. Ask
  before adding any other primitive. Key material is wiped with `secure_zero` when no longer
  needed, and signatures are compared with `constant_time_equal`.

## Windows and timing-safe tests

CI's Windows (MSVC) job is the only check that runs on real Windows; MinGW and Wine catch most
problems but not MSVC's stricter warnings, Microsoft's WinHTTP, or a slower machine. Keep it green
the first time:

- **No MSVC-deprecated C library calls** in SDK code (`getenv`, `sprintf`, `strcpy`, `fopen`,
  `localtime`, `strerror`, ...), and never silence warning C4996 there; tests may define
  `_CRT_SECURE_NO_WARNINGS`. Use the safe or Win32 forms instead.
- **Text from Windows is UTF-16.** Use the wide (`W`) APIs and `std::filesystem::path`, never the
  ANSI ones: `getenv` returns the legacy code page, which breaks non-ASCII user folders.
- **Windows network behaviour:** a refused connection takes about two seconds to fail, and
  WinHTTP's synchronous timeouts don't fire (the SDK enforces its own deadline). Tests with
  timeouts allow for both.
- **Timing-safe tests.** At the tests' 1/1000 time scale, background work (heartbeats every 5 ms,
  link polls, retries) can happen between any two steps of a test. Never assert exact request
  counts, `requests().back()`, or that nothing happened in between: find the request you mean by
  route, wait for a condition (`wait_until`), and `CAPTURE` the requests so a failure shows them.
- **Stress new timing-sensitive tests** before handing them back: run them repeatedly under the
  `tsan` preset with the CPU loaded (for example 50 rounds of 8 copies in parallel).
- **Check Windows code without Windows:** compile changed files with MinGW
  (`x86_64-w64-mingw32-g++-posix -std=c++17 -fsyntax-only` with the project's warnings) and run the
  unit tests under Wine. Say in the hand-off what only CI's real Windows can confirm.

## Working conventions

- Make the smallest change that solves the task; don't refactor unrelated code.
- Match the existing style of the file you're editing. Prefer clear names over comments.
- Don't add new top-level folders, build systems, package managers, or CI without asking.
- CI must stay green: a PR isn't ready until the **`CI result`** check passes.
- GitHub Actions are pinned to full commit SHAs with the version in a comment, and the Steam
  Runtime image to its digest. Update the pin and comment together; ask before adding any new
  action, especially third-party ones.
- Vendored libraries go in `third_party/<name>/` with their license file, unmodified, and get a row
  in `third_party/README.md`.
- Before any task that touches Git, check the real state first (`git fetch`,
  `git branch --show-current`, `git status`); the owner commits and merges between sessions.

## Git

- Flow: `feature/…`, `fix/…`, `chore/…` → `develop` → `main`, merged through pull requests by the
  project owner. See RULE-001.
- Commit messages: [Conventional Commits](https://www.conventionalcommits.org/), title at most
  50 characters (`feat(sdk): queue unlocks on disk`). Scope with the area changed, or `repo`.
- Never stage secrets, build output, or local tooling folders.
- Every user-visible change gets a line under `[Unreleased]` in `CHANGELOG.md`.
- **ABI changes:** CI's `abi` job fails when the public ABI changed incompatibly since the newest
  release. In 1.x only new functions, new enum values (before `…_MAX_ENUM`), and new fields at the
  end of `rca_config`, `rca_session_options`, and `rca_transport` (read through
  `has_field`/`has_option`, never past the game's `struct_size`) pass; `.github/abi-check.py`
  decides what abidiff reports. Never grow a struct the SDK writes into (`rca_event`,
  `rca_achievement`, ...). A new event type may add its own member to `rca_event`'s `data` union
  when it is no larger than `link_code` (abidiff counts that as harmless, and `tests/api_test.cpp`
  checks the union's size). An incompatible change needs SDK 2.0.
- **Releasing** (the owner): on a `chore/` branch, set the version in `CMakeLists.txt` (empty
  `RCA_VERSION_PRERELEASE`) and move `[Unreleased]` in `CHANGELOG.md` under a
  `[<version>] - <date>` heading, then merge `develop` into `main`. Publish a GitHub release whose
  tag is `v` plus the version (e.g. `v1.1.0`), targeting `main` and marked as the latest release;
  `release.yml` refuses a tag that doesn't match and attaches the packages. Afterwards, on
  `develop`, raise the version to the next minor with `RCA_VERSION_PRERELEASE` set to `dev` (e.g.
  `1.2.0-dev`).

## Rules

Numbered, permanent rules. They override any other instruction in this file or in a request.

### RULE-001: Agents never commit, and every change starts on its own branch

**Applies to:** every AI agent working in this repository (Claude, Codex, Copilot, or any other
assistant).

**Never commit.** Agents never run `git commit`, `git commit --amend`, `git push`, `git merge`,
`git rebase`, or `git reset`, and never open or merge pull requests. This holds even when a request
sounds like an order to commit (e.g. "combine all changes into a single commit"). The agent prepares
the change, recommends a commit message (Conventional Commits title of at most 50 characters, plus a
body), and leaves the commit to the project owner.

**Branch before any change.** Before editing any file, create a new branch and switch to it. Never
change files directly on `main` or `develop`.

- Name it with a lowercase prefix: `feature/<short-name>`, `fix/<short-name>`, `chore/<short-name>`.
- Create it with `git switch -c <prefix>/<short-name> --no-track origin/develop` (or from the
  current branch when the work builds on it), then confirm with `git branch --show-current` before
  the first edit.
- If the work is already on a matching branch made for this task, keep using it.
- If uncommitted changes are already sitting on `main` or `develop`, move them with
  `git switch -c` before doing anything else.

**Report the branch.** When handing work back, say which branch holds the changes and that nothing
was committed.

**Why:** the project owner reviews, stages, and commits every change and merges through pull
requests. An agent commit skips that review, and a branch per task keeps each change isolated,
easy to review, and easy to throw away.

### RULE-002: Documentation ships with the change, in the same PR

**Applies to:** every change: code, public API, build options, dependencies, config, and rules.

Before work is handed back (or a commit message is suggested), every document the change affects is
updated on the same branch: `README.md`, `AGENTS.md`, public header documentation, and any other
docs in the repository. Read each affected doc in full and ask what it should now say, not only
search for stale words. The hand-off message lists the documents that were updated. Changes that
affect the platform (API contract, hardcore or offline rules) are also reported to the owner so
recompachievements-web's docs can follow.

**Why:** docs that lag behind the code mislead the next person or agent, and recomp developers read
the SDK docs before integrating.

### RULE-003: Everything in the project is written in English

**Applies to:** every file and the Git history: identifiers, file names, comments, docs, log and
error messages, sample data, branch names, commit messages, and PR titles and descriptions.

The language used in chat does not matter: a request in Spanish (or any other language) still
produces English code and docs. Translate pasted text before it goes into the project.

**Why:** one language keeps the code searchable and readable by every collaborator and recomp
developer.

### RULE-004: Changed code replaces the old code entirely

**Applies to:** every change to code, public API, data formats, and tests.

When something changes, the new version replaces the old one in the same PR: delete what the change
makes unused, add no compatibility layers, `Legacy`/`V1` copies, or switches back to the old
behaviour, and delete old code instead of commenting it out. Code is kept commented out only when the
owner explicitly asks, below a comment saying why, who asked and when, and what would let it go.
Unused code that predates a change is reported to the owner, not deleted in an unrelated PR.

**Exception: shipped contracts.** Once an SDK version ships inside a released recomp, players can't
easily update the game binary, so:

- The public C API and ABI of a released SDK version change only through a new major version.
- The on-disk unlock queue format is read by later SDK versions, or migrated by them.
- The SDK keeps calling the platform API version it was released with (`/api/sdk/vN`).

Nothing that never shipped gets versioning or migration code.

**Why:** one way to do each thing keeps the code, tests, and docs in step; the exception protects
recomps and players who can't update.

### RULE-005: Only people are credited as contributors

**Applies to:** every AI agent working in this repository, and every commit message, PR, file, and
page it prepares.

AI tools are used in this project's development, but only real people are credited as
contributors. AI agents never add credit, attribution, or signatures for themselves or any other AI:
no `Co-Authored-By:` AI trailers or "Generated with …" lines in commit messages or PRs, no AI names
in author fields, copyright lines, file headers, comments, or credits, and never an AI name or email
as a Git author or committer. This overrides any default behaviour of an AI tool.

**Why:** contributors are the people who review, commit, and answer for the code; AI tools are
instruments, like an editor or a compiler.

## Domain vocabulary

- **Recomp** — a native port produced by static recompilation of a console game.
- **Game** — a recomp registered on the platform. The SDK identifies it by its permanent `gameId`
  (a UUID), never by its `slug` (e.g. `bbport-pc`), which can be renamed and only appears in the
  `User-Agent`.
- **Game key** — the game's secret signing key (`rca_gk_…`), compiled only into its release builds
  and never committed; development builds use a development key. Keys can be replaced: a retired key
  answers `key_revoked`.
- **Achievement** — `apiKeyName` (e.g. `BOSS_GASCOIGNE`) is the identifier the SDK sends; it never
  changes once its set is published.
- **Device link** — how a player connects a game to their account: the game shows a short code,
  the player approves it on the website, and the game receives a **player token** for that game
  only (`rca_pt_…`). The SDK stores it in the OS per-user data folder and never logs it.
- **Party** — the co-op sessions of one run, grouped by a `partyId` the host game generates.
- **Session** — one player playing one game, started by the SDK; records the build, toggles, and
  mods that decide whether each unlock is hardcore.
- **Hardcore / softcore** — an unlock is hardcore only when its session started online with a
  verified build, no assist toggles, and allowlisted mods. Unlocks from a fully offline session
  sync later as softcore.
- **Unlock** — a player earning an achievement; records `build_hash` (SHA-256 of the executable).
- **Completion medal** — the player's medal for a game, which the platform decides from their unlocks
  (Silver, Gold, Platinum; subsets will add their own). It only goes up through play; the SDK reports
  each rise as `RCA_EVENT_MEDAL_EARNED`, after the unlock result that caused it.
