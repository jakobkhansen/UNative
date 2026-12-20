# FTL: Faster Than Light

The first native game: FTL's Linux build (Steam depot 221002, `data/FTL.amd64`)
recompiled for the device. There is no engine to port: the program is lifted
to C++ on the device from the user's own copy (`tools/x86-recomp`), compiled
with `core/x86-recomp` into `libgame.so`, and run by `NativeGameActivity`
(see `games/README.md`, Native games). On an AYN Thor it runs at 60 fps on
about a third of one core.

## Why the Linux build

`FTL.amd64` is an x86-64 ELF built with GCC 4.8 that keeps its full symbol
table and DWARF. Its own engine, SIL, talks to the system through a small set
of APIs the runtime answers: libc/pthread/libm, X11 and GLX with OpenGL loaded
through `glXGetProcAddress`, ALSA, and Steamworks (`SteamClient019`,
`SteamUser020`, `STEAMUSERSTATS_INTERFACE_VERSION011`, `SteamUtils009`, answered
by `core/x86-recomp/linux/hle_steam.cpp` from `core/steam`, so its achievements
reach the player's Steam account).
The macOS build is x86-64 only, so it offers no shortcut. SIL is GPL: the
runtime answers SIL's system calls from their public documentation and
nothing is taken from its source.

## What this folder adds

- `recomp/replace.txt`: the game functions `panel.cpp` replaces --
  `CApp::OnLoop`, `CApp::OnRender`, `CombatControl::RenderTarget`.
- `recomp/fields.txt`: the fields and functions it uses, resolved from the
  user's binary at lift time; a game update that moves one fails the lift
  instead of reading the wrong bytes.
- `recomp/panel.cpp`: the second screen.

## The second screen

During combat the enemy's window -- the ship, its rooms, shields, crew and
the weapons' aim -- is drawn on the second screen by the game itself: it is
left out of the main frame, and after the frame `CombatControl::RenderTarget`
is called again with the game's own viewport and projection
(`CSurface::GL_SetViewPort`, `GL_OrthoProjection`) pointed at that window's
rectangle and the second screen current (`ds_render_begin`). Touching it
targets the room touched: the region is forwarded to the game as mouse input
at the window's own coordinates, so the game's targeting does the rest.

Beside it, and out of combat on the whole screen, buttons call what the
game's hotkeys call: `SystemBox::ForceMouseClick` (true powers a system up,
false down), `WeaponControl`/`DroneControl::SelectArmament` (power, or arm
for targeting) and `DeselectArmament`, `CommandGui::SetPaused`. Names come
from the game (`WeaponBox::Name`), state from its objects.

The launcher's Dual screen switch turns it off (`dualscreen_enabled`); with
no second screen the game is drawn exactly as on a PC.

## Saves and cloud

The Linux program keeps its saves in `~/.local/share/FasterThanLight`, and
its home on the device is `home/` in the game's folder. Steam's Auto-Cloud
rules for the app name `prof.sav`, `ae_prof.sav` and `continue.sav` under
`WinMyDocuments/My Games/FasterThanLight`, with a Linux override to
`LinuxXdgDataHome/FasterThanLight`; the launcher resolves that like the
desktop client (`SteamAutoCloud`), so there is no `cloud` section and the
saves sync with the PC and Mac versions.

## Known issues

- FTL writes `settings.ini` when it quits from its own menu, so a session
  ended by Android asks for the language again.
- With the enemy on the second screen, the main screen keeps the room the
  enemy's window had; the player's ship is not re-centred.
- A gamepad is not mapped to the mouse; play is by touch (and a mouse or
  keyboard, which work as on a PC).
