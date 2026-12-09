# librecompachievements API reference

This is the reference for the public C API of librecompachievements, the client SDK of
[RecompAchievements](https://recompachievements.org/). A recomp includes `rca/rca.h` (and
`rca/transport.h` only to send requests through its own HTTP client) and links the SDK.

New to the SDK? Start with the [integration guide](integrating.md), which takes a recomp from
nothing to a release that earns achievements. The console example (see Examples) shows every call
working together.

## Contents

| Group | What it covers |
|---|---|
| @ref api_client | Creating and destroying the client, its settings, and logging |
| @ref api_events | The events rca_poll() hands the game once per frame |
| @ref api_linking | Connecting the game to a player's account with a short code |
| @ref api_sessions | Starting and ending a session: toggles, mods, presence, and co-op parties |
| @ref api_achievements | The game's achievements, and reporting the ones the player earns |
| @ref api_results | What every call returns |
| @ref api_information | The library's version |
| @ref api_transport | Sending requests through the game's own HTTP client |

## Ground rules

- **One thread.** Call every function taking an rca_client from the same thread, normally the
  game's main thread. The SDK does its networking on a thread of its own and calls the game back
  only from rca_poll().
- **Nothing blocks.** Calls only queue work and return at once; results arrive later as events.
  The one exception is rca_client_destroy(), which waits for a request already in flight.
- **Strings** are UTF-8. Strings the SDK returns are owned by it; each type says how long they
  stay valid.
- **Compatibility.** Settings structs start with `struct_size`, set by their `_init()` function,
  and only grow at the end, so a game built against an older header keeps working. Enum values
  never change, and every enum ends with a `_MAX_ENUM` member that keeps it 32 bits wide.

@example console/main.c
A small console "game" that uses every part of the API against the SDK's mock server.
