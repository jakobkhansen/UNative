# wwise-standin — a Wwise 2017.2 stand-in for Enter the Gungeon on Android

`libAkSoundEngine.so` (Android arm64-v8a, minSdk 26) implements the C API that the Wwise 2017.2
Unity integration calls through P/Invoke (`[DllImport("AkSoundEngine")]`, the SWIG `CSharp_*`
exports) and **plays the game's own sound banks** (`Init.bnk`, `SFX.bnk`: sound effects and
interactive music) through AAudio. It is written for Unity Native (IL2CPP builds of Unity PC games
on device); nothing of Audiokinetic's code is used.

- Banks are parsed at run time straight from the game's files (`SFX.bnk`, 177 MB, is `mmap`ed
  read-only); there is no conversion step.
- All **1008** `CSharp_*` P/Invoke entry points of the game's `AkSoundEnginePINVOKE` are
  exported, so no call can ever throw `EntryPointNotFoundException`; 149 are implemented by hand,
  592 are generated struct accessors / constructors (real storage), 267 are safe stubs.
- Exactly the `CSharp_*` symbols are exported (version script); everything else is local.

Running notes of the work (decisions, data facts, how to resume) are in `NOTES.md`; third-party
notices in `NOTICE.md`.

## Layout

| Path | What |
| --- | --- |
| `src/ak_api.c` | the hand-written exports: init/term, paths, banks, events, game syncs, objects, listeners, suspend, logger, `AkChannelConfig` |
| `src/ak_callbacks.c` | the callback serializer read by `AkCallbackManager.PostCallbacks` |
| `src/engine.c`, `engine.h` | the sound engine: game syncs, events/actions, containers, music, voices, 3D, mixer |
| `src/bank.c`, `bank.h` | BKHD v128 reader: HIRC objects, STMG, DIDX/DATA, WEM headers |
| `src/decode.c`, `decode.h` | Wwise IMA ADPCM and PCM decoding |
| `src/wvorbis.c` | Wwise Vorbis → standard Vorbis packets (ww2ogg's method) → `stb_vorbis` |
| `src/output_aaudio.c` | AAudio output (Android); `src/output_null.c` for hosts |
| `src/platform.c` | logging (logcat tag **`AkStandin`**), mutex, clock, file mapping |
| `gen/` | **generated**: `ak_generated.c` (accessors + stubs), `ak_structs.h`, `ak_exports.h` (every prototype), `exports.map`, `exports.txt`, `export_status.txt`, `pinvoke_signatures.json`, `codebooks_aotuv603.c` |
| `tools/gen_exports.py`, `tools/gen_codebooks.py` | the generators |
| `tools/build_android.ps1` | NDK build + export check → `out/arm64-v8a/libAkSoundEngine.so` |
| `test/host_test.c` | host harness: drives the exports like the game, renders `.wav`, checks the signal |
| `test/bank_dump.c` | bank reader / decoder smoke test, event tree dumps, export of media for comparison |
| `test/compare_vgmstream.py` | compares our decodes with `vgmstream-cli`'s |
| `integration/unitynative/CMakeLists.txt`, `tools/install_into_unitynative.ps1` | the drop-in for UnityNative's `akstub` directory, and the script that installs it |

## Architecture

```
 game thread (IL2CPP)                         AAudio callback thread
 ─────────────────────                        ──────────────────────
 CSharp_PostEvent/SetSwitch/...  ──┐           data_cb → eng_render(out, frames)
 CSharp_LoadBank (parse outside    │  one        └ per 256-frame block:
   the lock, then registered)      ├─ recursive    delayed actions → continuous containers →
 CSharp_AkCallbackSerializer_Lock ─┘  mutex        music scheduling → voices (decode, resample,
   (separate small queue lock)                     gain/pan ramps, LPF) → soft limiter
```

- **Threading.** All engine state is guarded by one recursive mutex; API calls hold it for
  microseconds, the mix holds it per callback. Bank parsing (≈5 ms for SFX.bnk) runs before the
  lock is taken. The callback queue has its own lock and `Lock()` *detaches* the queued list, so
  C# callbacks may call back into the engine (no lock inversion). `RenderAudio` is a no-op: the
  mix runs on the AAudio thread. Voices prefetch their media (`madvise(WILLNEED)`) when they start
  so page faults on the mapped bank stay off the audio thread.
- **Output.** AAudio, shared mode, `PERFORMANCE_MODE_LOW_LATENCY`, float stereo at the device's
  native rate, buffer = 2 bursts, grown by a burst after underruns (up to 8). A disconnect
  (headphones, Bluetooth) reopens the stream on another thread at the same rate.
- **Voices.** Each playing sound/clip is a voice: decoder state, a 512-frame decoded buffer,
  linear-interpolation resampling (source rate × pitch → output rate), per-block gain ramps,
  fades, an optional one-pole low-pass. 96 voices by default (`AKSTANDIN_VOICES`); over the cap
  the quietest voice is stolen. Per-node playback limits are honoured (per game object or global, as
  the node says; the oldest or the newest instance killed; "go virtual" is treated as kill).
- **Gain** of a voice = its node chain (node → parents → actor-mixers / music nodes: volume,
  make-up gain, output bus volume, randomizers, state offsets, RTPC curves, Set/Reset Volume and
  Mute actions) + its output bus chain (bus volume, bus RTPCs such as `VOL_MUS/VOL_SFX/VOL_UI`,
  bus states, SetBusVolume actions) + 3D attenuation. A master soft limiter prevents clipping.
- **Decoding** on the fly: IMA ADPCM (64 frames/block, low nibble first) and Vorbis (rebuilt
  headers cached per media; each audio packet is rebuilt — packet type and window flags restored
  for "modified" packets — wrapped in one Ogg page and pushed to `stb_vorbis`). Nothing is decoded
  ahead of time; music streams from the mapping. Vorbis decoders are pooled (16) with a snapshot of
  their state at the start of the audio, so replaying or looping a media does not parse its headers
  again (opening one costs ≈0.26 ms on the host). Seeking into a Vorbis media (music clips that start
  inside their media, "same time" transitions, loop points) walks the packets' sizes, computing each
  one's output from its block sizes exactly as stb_vorbis does, and primes the decoder with one
  packet: ≈0.1 ms instead of decoding everything before the target.

## Supported Wwise features

- **Init path** of `AkInitializer` / `AkSoundEngineController`: `GetDefault*Settings`, all
  settings structs (`AkMemSettings`, `AkDeviceSettings`, `AkStreamMgrSettings`, `AkInitSettings`,
  `AkPlatformInitSettings`, `AkMusicSettings`, `AkSpatialAudioInitSettings`, `AkChannelConfig`,
  `AkOutputSettings`, …: real storage behind every accessor, strings round-trip as UTF-16),
  `SetGameName`, `Init`, `Term`, `IsInitialized`, `SetBasePath`, `AddBasePath`,
  `SetDecodedBankPath`, `SetCurrentLanguage`/`GetCurrentLanguage`, `SetErrorLogger` (load errors
  are reported through it), `RenderAudio`, `Suspend`/`WakeupFromSuspend` (output paused, engine
  time frozen).
- **Banks**: `LoadBank` by name (sync, and async with an `AK_Bank` callback through the
  serializer — what sets `GameManager.AUDIO_ENABLED`), by id (finds the `.bnk` whose BKHD has it),
  from memory (copied); `UnloadBank` (sync/async), `ClearBanks`. Lookup:
  `<path>/<language>/<name>`, `<path>/<name>`, also `+".bnk"`, case-insensitively, over the base
  path and the added paths.
- **Events**: `PostEvent` by name (FNV-1 of the lower-cased name, = `GetIDFromString`) or id, with
  game object, flags, callback cookie and playing id; `AK_EndOfEvent` callbacks when the playing
  instance ends; `StopAll`, `StopPlayingID`, `ExecuteActionOnEvent` (stop / pause / resume /
  break), `CancelEventCallback*`.
- **Actions**: Play, Stop (E/E_O/ALL/ALL_O/AE/AE_O with exceptions and fades), Pause, Resume,
  Break, Mute/Unmute, SetState, SetSwitch, SetRTPC/ResetRTPC (game parameter), SetVolume /
  ResetVolume, SetPitch / ResetPitch, SetLPF / ResetLPF, SetBusVolume / ResetBusVolume, PlayEvent;
  action delays (with randomizer) and probabilities.
- **Actor-mixer hierarchy**: sounds (loop counts incl. infinite, WEM loop points, initial delay),
  random containers (weights, avoid-repeat, shuffle), sequence containers (positions and histories
  per game object or global, as the container's scope says), step and continuous
  modes (loop counts, *delay* and *trigger rate* transitions), initial delays (added up along the
  hierarchy), switch containers (per game object
  switches or states, default), layer containers, actor-mixers, probabilities, playback limits.
- **Game syncs**: states (global, transition times from STMG as gain glides), switches (per game
  object; RTPC-driven switch groups), RTPCs (global and per object; Init-bank defaults; curves on
  volume, bus volume, make-up gain, pitch, LPF; Wwise's curve shapes; dB scaling stored as
  linear−1). `GetRTPCValue`, `SetRTPCValueByPlayingID` (applied globally).
- **Interactive music**: music switch containers (multi-argument decision trees keyed by states or
  switches, default paths, nested switches), playlist containers (sequence/random, step/continuous,
  loop counts, weights, avoid-repeat), segments (entry/exit cues, pre-entry/post-exit overlap),
  tracks (clips with play-at/trim/loop, random/sequence/switch tracks), transition rules (source/
  destination matching incl. nested children and "any", fade-in/fade-out, sync on immediate / next
  grid / bar / beat (from the segment's tempo and time signature) / exit cue, "same time" entry);
  pause/resume freezes the music timeline. Music changes per floor as the game's state events
  drive it.
- **3D**: `SetObjectPosition` (+ `SetMultiplePositions`: first position), default listeners,
  per-emitter listeners, attenuation curves (dry volume, scaling factor), stereo panning from the
  azimuth in the listener's frame, `SetPanningRule` (speakers ±30°, headphones ±90°); 2D panning
  (`PAN_LR`) for 2D sounds; constant-power mono panning, balance for stereo sources.
- **Callbacks**: the serializer (`AkCallbackSerializer_Init/Term/Lock/Unlock`,
  `AkSerializedCallbackHeader_*`, `GetData`) delivering `AK_Bank` and `AK_EndOfEvent` with the
  game's cookie as `pPackage`.
- **Objects**: `RegisterGameObj(+name)`, `UnregisterGameObj` (what plays on it keeps playing, as in
  Wwise), `UnregisterAllGameObj`, aux sends / output bus volume / obstruction accepted as no-ops.

## Known gaps

- No effects: EQ, reverb (the Foyer aux bus), delay, compressor, peak limiter and the effect
  plug-ins are bypassed; aux sends (user and game-defined) are ignored. HDR is not modelled.
- Bus ducking is parsed but not applied (ETG's banks define none).
- Music: stingers, transition segments, "continue to play" on switch change, custom/next-cue sync
  (treated as next bar), exact fade curves (linear) and fade offsets are simplified; music sync,
  marker, duration and MIDI callbacks are never sent (only `AK_EndOfEvent` and `AK_Bank`).
- Containers: crossfade transitions play back to back; continuous switch containers do not
  re-evaluate while playing.
- RTPC interpolation times and state transitions are approximated by a common gain glide; only
  volume / pitch / LPF parameters are driven by RTPCs; SetRTPCValueByPlayingID applies globally.
- No virtual voices: over the voice cap the quietest voice is stopped. No spread/focus/cone/
  obstruction/occlusion, no rooms/portals (Spatial Audio calls are stubs).
- Only bank version 128 (Wwise 2017.2) is targeted; RIFX banks, streamed (`.wem` files) media and
  codecs other than IMA ADPCM / Wwise Vorbis / PCM are not supported. Stereo output only.
- Unloading a bank stops everything playing (the game only unloads at quit).
- Prepare/Unprepare*, external sources, MIDI, output devices, profiling calls are success stubs.

## The export list

`tools/gen_exports.py <decompiled Assembly-CSharp dir>` (default:
`../etg-analysis/decomp/Assembly-CSharp`) parses every `[DllImport("AkSoundEngine")] extern` of
`AkSoundEnginePINVOKE.cs` (1008) and the SWIG wrapper classes, and writes `gen/`:

- C types from IL2CPP's default marshalling on arm64: `LPWStr` strings → `const uint16_t*`
  (UTF-16), `LPStr` → `const char*`, a returned `string` → `char*` (returned as NULL: IL2CPP
  frees it), `bool` → 4-byte `int32_t` (Win32 BOOL), `IntPtr` → `void*`, `out`/`ref`/arrays →
  pointers, delegates → function pointers.
- One C struct per SWIG class that has field accessors (`ak_structs.h`), with embedded structs,
  base classes first (for `SWIGUpcast`) and UTF-16 string fields; `new_*` allocate it, `delete_*`
  free it, `_get`/`_set` access it, `GetSizeOf` returns its size. The layout is ours: C# only ever
  reaches fields through these accessors (the callback info structs included).
- A stub for every other export: `out` parameters zeroed; returns `AK_Success` (1) where the C#
  wrapper casts the result to `AKRESULT`, else 0 / NULL. The first call of each stub is logged.
- Hand-written exports are found by scanning `src/*.c` for `AKAPI(<type>) CSharp_<name>(`; every
  prototype is in `gen/ak_exports.h`, so the compiler checks hand-written signatures against the
  C# declarations.

Run it again after adding a hand-written export (so the stub disappears). `gen/` is committed.

## Building

**Android** (needs the NDK; the default is the newest in `%LOCALAPPDATA%\Android\Sdk\ndk`, and the
SDK's CMake/Ninja):

```powershell
powershell -File tools\build_android.ps1            # -> out\arm64-v8a\libAkSoundEngine.so
```

or directly:

```sh
cmake -S . -B build/android -G Ninja -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake \
      -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26 -DCMAKE_BUILD_TYPE=Release
cmake --build build/android
```

Links `aaudio`, `log`, `m`; `-Wl,--version-script=gen/exports.map`, `-z defs`, 16 KB page
alignment. The script strips the library, checks with `llvm-nm -D` that the dynamic symbol table
holds exactly the 1008 names of `gen/exports.txt` and nothing else, and prints `NEEDED`/`SONAME`.

**Host tests** (Windows, MSVC — the script finds Visual Studio Build Tools with `vswhere`):

```powershell
powershell -File test\build_host.ps1                 # out\host\host_test.exe, out\host\bank_dump.exe
$banks = '<game>\EtG_Data\StreamingAssets\Audio\GeneratedSoundBanks\Windows'
out\host\host_test.exe $banks out\host\wav           # renders .wav files, prints checks, exit code 0 = pass
out\host\bank_dump.exe $banks --decode               # every media decoded, lengths checked
out\host\bank_dump.exe $banks --event Play_MUS_Dungeon_Theme_01   # an event's node tree
out\host\bank_dump.exe $banks --export 10 out\host\cmp            # every 10th media: .wem + our .wav
python test\compare_vgmstream.py out\host\cmp <vgmstream-cli.exe> # vs vgmstream's decode
```

On Linux/macOS: `sh test/run_posix.sh <bank dir>` builds both programs with `cc` (C11 +
pthreads) and runs them; the CMake project builds the library there with the null output.

Environment variables: `AKSTANDIN_LOG` (0 debug … 3 errors only; default 1), `AKSTANDIN_VOICES`
(voice cap, default 96), `AKSTANDIN_RATE` (host null output rate, default 48000). On Android the
log goes to logcat with tag `AkStandin`.

## Test results (Enter the Gungeon banks, Windows ARM64 host)

- Bank reader: Init.bnk 36 HIRC objects, SFX.bnk 6007 objects (3247 nodes, 1487 actions, 1196
  events, 13 attenuations) — **0 objects that do not read to their exact size**; SFX.bnk parses
  in ≈5 ms (WEM headers are read lazily when a media first plays, so loading touches only the index:
  `LoadBank("SFX.bnk")` takes 2.5 ms here, 6 ms on a 9P-mounted copy where touching every
  header took 440 ms).
- Media: **1821/1821 decode** without error (1548 IMA ADPCM, 273 Wwise Vorbis), every decoded
  length equal to the WEM's sample count; 3.7 h of audio decode in ≈14 s on one core (≈950× real
  time). A restarted or pooled Vorbis decoder gives sample-identical output (273/273); seeking lands on
  exactly the samples a decode from the start gives (777/777 seeks: 3 per Vorbis media).
- Against `vgmstream-cli` r2168: every 10th media (183: 150 ADPCM, 33 Vorbis) identical within
  ±1 LSB (SNR 63–204 dB).
- `host_test`: **69/69 checks** (MSVC on Windows ARM64, and gcc 15 on aarch64 Linux under WSL) — the init path and its structs, the async `LoadBank` `AK_Bank`
  callback, FNV ids of all 1196 event names, gunshots with `WPN_Guns` switches, UI, pickups, 3D
  left/right/far, music (`Play_MUS_Dungeon_Theme_01` + Intro/LoopA/LoopB/Secret/Shop/Drone states:
  new segments and audible music after each), `VOL_MUS` 0/50/100, `Stop_MUS_All` +
  `AK_EndOfEvent` for the music event, Foyer and Rat themes, a 75 s segment looping with no gap and
  no click, Suspend/Wakeup, ExecuteActionOnEvent pause/resume, load (43 voices + music: 1.4 % of
  one host core, limiter: 0 clipped frames), an audio thread mixing while the game thread posts
  1000 events with callbacks (no deadlock, all callbacks delivered), **all 1196 events posted
  (0 failures, 0 decode errors)**, ClearBanks/Term. Rendered files: `out/host/wav/*.wav`.

## Integration contract (UnityNative)

- The library is `libAkSoundEngine.so`, placed in the game's native library directory next to
  `libil2cpp.so` (IL2CPP resolves `DllImport("AkSoundEngine")` to it).
- It reads the banks from the base path the game passes (`SetBasePath`:
  `<streamingAssets>/Audio/GeneratedSoundBanks/Windows`, which must be a real directory holding
  `Init.bnk` and `SFX.bnk`) and from the added paths. Nothing else to configure: no environment,
  no conversion step, no extra files. Output is AAudio; the log tag is `AkStandin`.

In UnityNative this copy lives in `games/enterthegungeon/native/akwwise/standin/`; the parent
`CMakeLists.txt` sets `AKSTANDIN_TARGET akwwise`, the APK carries `libakwwise.so`, and the
game's `nativeLibraries` entry has the `native-libs` recipe step install it as
`libAkSoundEngine.so`. Bump that entry's `version` when the library changes so installed
games pick it up. To refresh the copy, copy `CMakeLists.txt`, `src/`, `gen/`, `third_party/`,
`NOTICE.md` and `README.md` from the standalone project over it.

## License

The stand-in's own code is the owner's to license; it adapts MIT code (portmaster-unity-toolkit)
and contains BSD-3 (ww2ogg codebooks/method) and public-domain/MIT (stb_vorbis) parts whose
notices are in `NOTICE.md` and must be kept.
