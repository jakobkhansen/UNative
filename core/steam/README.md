# core/steam -- a game's Steam achievements and stats, for every runtime

A game asks Steam about achievements through Steamworks, in one of its ABIs.
There is no Steam client on the device, so each runtime answers that ABI with
a small adapter, and every adapter answers from the same core. A new runtime
writes an adapter; it never writes achievements again.

```
steam_core.h/.cpp      the state: what the game has unlocked and its stats,
                       read from the launcher's game.txt, written to local.json;
                       the callbacks Steam would send (UserStatsReceived_t, ...),
                       laid out for the game's ABI (4- or 8-byte packing)
steam_flat.cpp         adapter: Steam's flat C exports (SteamAPI_ISteamUserStats_*,
                       ManualDispatch, RegisterCallback/RunCallbacks), for code
                       that loads a native libsteam_api.so -- IL2CPP's
                       Steamworks.NET or Facepunch, a native port. Linked into
                       the APK's Steam stub (src/UNative.Launcher/app/src/main/cpp)
steam_interfaces.inc   the method order of every version of ISteamClient,
                       ISteamUser, ISteamUserStats, ISteamUtils and ISteamApps,
                       for adapters that hand a program C++ interface objects
                       (a recompiled program, core/x86-recomp). Generated:
                       python core/steam/gen_interfaces.py > core/steam/steam_interfaces.inc
```

The core is written without the C++ library (no STL, no exceptions), so the
same files build into the stub, which a game loads on its own, and into a
recompiled game by its on-device build.

## The contract with the launcher

In `$UNATIVE_GAME_FILES/achievements` (see `Achievements.kt`):

- `game.txt` -- written by the launcher before every launch: the app, the
  callback packing (8 for a Windows build, 4 for Linux and macOS), the account,
  and the schema with what Steam and this device already have, so a game sees
  its earlier unlocks and does not earn them again. Without it Steam is "not
  running" and the game copes as it does on a PC without Steam.
- `local.json` -- written here whenever the game unlocks an achievement or
  stores its stats: every unlock (with its time) and every stat. The launcher
  sends what Steam does not have yet, as soon as it can (`AchievementSync`).

Before the launcher has the schema (a first launch offline) every achievement
name is taken; the sync keeps the ones Steam knows.

## What a game gets

- Its achievements and stats, unlocking and storing as on Steam, with the
  callbacks Steam sends (stats received, stored, achievement stored).
- Display names and descriptions in English, the language the stub reports.
- No other users' stats, leaderboards or global stats: those need Steam's
  servers, and every call says there is nothing.
- `ResetAllStats` refuses: the launcher only ever adds to the account's
  progress.
