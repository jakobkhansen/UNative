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
steam_signatures.inc   every method of every version of those interfaces and
                       of ISteamFriends, ISteamRemoteStorage, ISteamMatchmaking(Servers),
                       ISteamNetworking, ISteamGameServer, ISteamScreenshots
                       and ISteamHTTP, in MSVC's vtable order, with what it
                       returns and the size of each argument: a 32-bit Windows
                       method pops its own arguments, so an adapter must know
                       them even for a method it does not answer. Generated:
                       python core/steam/gen_interfaces.py --signatures > core/steam/steam_signatures.inc
```

The adapters that hand a recompiled program interface objects live with its
system: `core/x86-recomp/linux/hle_steam.cpp` (a Linux program, the Itanium
ABI) and `core/x86-recomp/windows/win_steam.cpp` (a Windows program: MSVC's
`thiscall`, the version its own `steam_api.dll` asks for, every method of it
answered or, when the core has no answer, returning zero, logged once).

The core is written without the C++ library (no STL, no exceptions), so the
same files build into the stub, which a game loads on its own, and into a
recompiled game by its on-device build.

## The contract with the launcher

In `$UNATIVE_GAME_FILES/achievements` (see `Achievements.kt`):

- `game.txt` -- written by the launcher before every launch: the app, the
  callback packing (8 for a Windows build, 4 for Linux and macOS), the account,
  and the schema with what Steam and this device already have, so a game sees
  its earlier unlocks and does not earn them again. Without it Steam is "not
  running" and the game copes as it does on a PC without Steam. Optional
  records `steamid` (the account's 64-bit SteamID) and `persona` (the name its
  friends see) are what `GetSteamID` and `GetPersonaName` answer; without them
  the SteamID is 0 and the persona is the account's name.
- `local.json` -- written here whenever the game unlocks an achievement or
  stores its stats: every unlock (with its time) and every stat. The launcher
  sends what Steam does not have yet, as soon as it can (`AchievementSync`).

Beside it, in `$UNATIVE_GAME_FILES`:

- `owned-dlc.txt` -- the DLC the account owns, as the launcher last confirmed
  them with Steam from the account's own licences (`DlcOwnership.kt`, the same
  file the APK's Steam stub reads). No file, no DLC.
- `remote/` -- the game's Steam Cloud files (`ISteamRemoteStorage`), one plain
  file per name, in lower case as Steam keeps them; written through a
  temporary name.

Before the launcher has the schema (a first launch offline) every achievement
name is taken; the sync keeps the ones Steam knows.

## What a game gets

- Its achievements and stats, unlocking and storing as on Steam, with the
  callbacks Steam sends (stats received, stored, achievement stored).
- The account: signed in, its SteamID and persona name, and ownership of the
  game and of exactly the DLC in `owned-dlc.txt`.
- Its Steam Cloud files through `ISteamRemoteStorage` (write, read, exist,
  size, timestamp, delete, list), kept in `remote/`.
- Display names and descriptions in English, the language the stub reports.
- No other users' stats, leaderboards or global stats: those need Steam's
  servers, and every call says there is nothing. No friends, lobbies or
  networking.
- `ResetAllStats` refuses: the launcher only ever adds to the account's
  progress.
