# TS3 EasyDeNoise Handoff

Last reviewed: 2026-09-24

## Project Status

The project builds a native Windows x64 TeamSpeak 3 Client plugin using Plugin API 26. RNNoise is compiled into the plugin DLL, so installation does not require a separate RNNoise runtime.

Current plugin metadata:

- Name: `TS3 EasyDeNoise`
- Version: `0.11.0`
- Author: `yzzz272 and Codex`
- Description: `A simple TeamSpeak 3 denoise plugin with blacklist and whitelist routing plus natural, standard, and strong suppression modes.`
- Command keyword: `/rnnoise`
- DLL filename: `teamspeak_rnoise_win64.dll` inside the install package
- Original-code license: `Apache-2.0 with Commons-Clause-1.0`

The ignored local package below is the previous `0.10.0` build and must be
rebuilt before distributing the current source:

```text
dist/teamspeak_rnoise.ts3_plugin
```

`dist/` is intentionally ignored by Git. Publish this file as a GitHub Release
asset instead of committing generated binaries to the source history.

## Current Behavior

All three processing switches default to enabled:

- Global processing: on
- Microphone capture denoise: on
- Remote playback denoise master switch: on

Suppression strength defaults to `standard`, preserving the exact RNNoise
output used by version 0.9.0. `natural` restores a small amount of dry detail
only during detected speech; `strong` adds a smoothed residual-noise gate.

Playback list mode defaults to `blacklist`. Both UID sets coexist, are kept separately, and are restored after plugin or TeamSpeak restarts.

| Active mode | UID in active list | Playback result |
| --- | --- | --- |
| Blacklist | Yes | Denoise |
| Blacklist | No | Bypass |
| Whitelist | Yes | Bypass |
| Whitelist | No | Denoise |

An empty blacklist therefore means that no remote users are denoised. Capture denoise remains enabled independently.

UID is the only matching key. A nickname is used only to resolve a currently visible TeamSpeak client to its UID.

## Audio Flow

### Capture

`ts3plugin_onEditCapturedVoiceDataEvent` passes interleaved PCM16 samples to the single capture `StreamDenoiser`.

When samples are actually changed, the callback performs:

```cpp
*edited |= 1;
```

Do not replace this with assignment to zero or unconditional assignment. Earlier versions caused TeamSpeak voice activation to stop working when this flag was handled incorrectly.

### Playback

`ts3plugin_onEditPlaybackVoiceDataEvent` applies the active blacklist/whitelist rule before audio processing. Client UIDs are cached by server/client ID; the TeamSpeak property API is queried only on a cache miss. Only selected audio reaches `AudioProcessor::process_playback`.

Playback RNNoise state is isolated with this key:

```text
serverConnectionHandlerID + clientID
```

This prevents different remote speakers from sharing an RNNoise model or sample buffer.

### RNNoise Framing

`StreamDenoiser` creates one RNNoise state per channel. PCM16 samples are converted to float, processed in RNNoise's fixed 480-sample frames, clamped, and converted back to PCM16.

Each stream buffers one additional frame (10 ms) on top of RNNoise's own overlap-add delay. Two preallocated dry slots alternate between input and history, so arbitrary callback chunk sizes stay chronological without copying a dry frame. Version 0.7.1 passed through startup chunks and later replayed their processed audio, which could duplicate early content; 0.8.0 replaces the initial delayed frame with silence and never replays dry samples.

### Suppression Strength

- `standard`: strict post-processing no-op; output remains the original
  RNNoise result.
- `natural`: uses smoothed RNNoise voice probability to mix back up to 12% of
  the matching delayed dry frame. Linear interpolation between mix levels
  smooths speech transitions without introducing another frame of latency.
- `strong`: uses the same smoothed voice probability to drive an
  attack/release soft gate, with a minimum gain of 0.18 (about -15 dB), so
  residual noise falls between words without a hard cutoff.

The post-processor is per-channel, allocation-free on the audio path, and adds
no extra buffering or latency. Changing strength resets active streams so
samples processed under different policies never share a delay line.

The code assumes TeamSpeak raw audio is 48 kHz. There is no resampler and the callback signature does not provide a sample-rate value.

## Settings UI

The UI is a native Win32 window opened from either plugin settings or:

```text
Plugins -> TS3 EasyDeNoise -> EasyDeNoise Settings
```

It contains:

- Separate microphone and playback denoising switches
- A playback rule selector labeled `Listed speakers only` / `Everyone except listed speakers`
- A Natural/Standard/Strong suppression selector with a live explanation
- A searchable, sorted list of currently visible remote clients
- One active UID list with mode-specific labeling
- Add, Remove, Clear, Refresh, and Close actions
- Double-click shortcuts for adding and removing entries
- DPI-aware layout, Segoe UI typography, native Windows colors, and keyboard navigation

Clearing the active list asks for confirmation. Add/Remove/Clear actions are disabled when they are not applicable. Reopening the manager focuses the existing window instead of creating a duplicate. A dedicated UI thread owns the window and its message loop, so both TeamSpeak menu paths return immediately. Closing the window keeps the UI thread ready for a later reopen; plugin shutdown closes any window, exits the thread, and joins it before the DLL can unload. `WM_DPICHANGED` recreates fonts and relayouts controls for the destination monitor.

Only the active mode's list is displayed:

- Listed speakers only: show blacklist UIDs under `Speakers to denoise`
- Everyone except listed speakers: show whitelist UIDs under `Speakers to bypass`

Switching modes does not delete the inactive list.

The remote-client context menu toggles that client in whichever list mode is currently active.

## Commands

```text
/rnnoise status
/rnnoise toggle
/rnnoise enable on|off
/rnnoise capture on|off
/rnnoise playback on|off
/rnnoise strength natural|standard|strong
/rnnoise reset
/rnnoise mode blacklist|whitelist
/rnnoise blacklist status
/rnnoise blacklist add <nickname-or-uniqueID>
/rnnoise blacklist remove <nickname-or-uniqueID>
/rnnoise blacklist clear
/rnnoise whitelist status
/rnnoise whitelist add <nickname-or-uniqueID>
/rnnoise whitelist remove <nickname-or-uniqueID>
/rnnoise whitelist clear
```

The final command argument preserves spaces, so currently visible nicknames such as `Alice The Second` can be resolved intact.

## State Cleanup

- Plugin shutdown: reset capture and all playback RNNoise states.
- Server disconnect: erase playback states for that server connection.
- Remote client leave/kick/timeout: erase that client's playback state.
- Changing a global/capture/playback switch: reset affected RNNoise states.
- Changing suppression strength: reset capture and playback RNNoise states.
- Changing playback mode or clearing a UID list: reset all playback RNNoise states so delayed samples never cross routing decisions.
- Adding or removing one UID: reset only cached clients mapped to that UID, leaving unrelated speakers uninterrupted.

The suppression strength, routing mode, switches, blacklist, and whitelist are
stored in `teamspeak_rnoise.ini` under TeamSpeak's configuration directory.
Version 0.9.0 files without `suppression_mode` load as `standard`. UID values
are hex-encoded, writes use a temporary file plus atomic replacement, and
malformed or unsupported files leave the in-memory defaults unchanged.

## Source Map

- `src/plugin_entry.cpp`: TeamSpeak exports, callbacks, menus, commands, configuration wiring, UID routing, and client prewarming.
- `src/playback_list_window.h/.cpp`: dedicated Win32 UI thread, window lifecycle,
  channel switches, responsive/DPI-aware layout, and playback-list interactions.
- `src/config_store.h/.cpp`: versioned configuration parsing and atomic persistence.
- `src/audio_processor.h`: settings, stream state, and playback key declarations.
- `src/audio_processor.cpp`: allocation-free steady-state RNNoise framing, PCM conversion, per-stream synchronization, and state cleanup.
- `src/suppression_mode.h/.cpp`: suppression mode enum, stable names, and command/config parsing.
- `src/suppression_post_processor.h/.cpp`: lightweight Natural dry mix and Strong VAD-driven soft gate.
- `src/playback_router.h/.cpp`: thread-safe blacklist/whitelist policy and client UID cache.
- `src/command_parser.h/.cpp`: allocation-free command tokenization with a space-preserving final argument.
- `tests/audio_processor_tests.cpp`: exact frame delay and Standard RNNoise output, fragmented chronology, stereo isolation, invalid-input bypass, mode/switch resets, per-client/concurrent playback, routing truth table/cache, and command parsing tests.
- `tests/suppression_post_processor_tests.cpp`: strict Standard no-op, Natural speech-only mixing, Strong gate smoothing/reset, and mode parsing.
- `tests/config_store_tests.cpp`: configuration round trip, legacy Standard fallback, UID escaping, corruption fallback, and path joining.
- `tests/plugin_integration_tests.cpp`: dynamically loaded DLL exports with mocked TeamSpeak functions, callbacks, menus, cache lifecycle, strength command, and persisted reload.
- `tests/plugin_ui_smoke_tests.cpp`: Win32 control presence, responsive geometry,
  channel/routing/strength switching, duplicate-window reuse, close/reopen,
  non-blocking open, and clean shutdown.
- `tests/audio_processor_benchmark.cpp`: repeatable end-to-end timing for all three modes.
- `third_party/rnnoise/`: vendored RNNoise source.
- `sdk/`: local-only TeamSpeak 3 Client Plugin SDK checkout; ignored by Git and obtained separately from the official SDK repository.
- `external/jul14ns/`: local-only reference copy of `Gamer92000/JUL14Ns-Audio-Mods`; it is ignored by Git and is not part of the plugin build or public source tree.
- `.github/workflows/windows.yml`: clean Windows x64 configure, build, and test validation for pushes and pull requests.
- `THIRD_PARTY_NOTICES.md`: RNNoise and TeamSpeak SDK provenance, copyright, and license boundaries.
- `CMakeLists.txt`: CMake build definition.
- `dist/`: compiled DLL, installable package, and installation notes.

The internal namespace and DLL target still use the historical `teamspeak_rnoise` name. This does not affect the displayed plugin name.

## Build And Test

The documented build uses Visual Studio 2022 and CMake:

```powershell
git clone --depth 1 --branch 26 https://github.com/teamspeak/ts3client-pluginsdk.git sdk
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

This workspace also contains the portable LLVM MinGW MSVCRT toolchain used for the latest artifact:

```text
tools/msvcrt/llvm-mingw-20260616-msvcrt-x86_64/bin
```

The manually built test binaries are:

```text
build/msvcrt/audio_processor_tests_v0100.exe
build/msvcrt/config_store_tests_v0100.exe
build/msvcrt/suppression_post_processor_tests_v0100.exe
build/msvcrt/plugin_integration_tests_v0100.exe
build/msvcrt/plugin_ui_smoke_tests_v0100.exe
build/msvcrt/audio_processor_benchmark_v0100.exe
```

All five tests passed on 2026-09-12, including strict C++ warning checks
(`-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow`). The
integration test loads and reloads the built DLL against mocked TeamSpeak
functions. The UI smoke test opens, closes, reopens, and resizes the real Win32
manager, switches routing and suppression modes, verifies
non-blocking/duplicate behavior, and confirms clean thread shutdown. The
vendored RNNoise `rnn.c` emits two null-dereference trap warnings under Clang;
these are upstream warnings and did not fail the build.

The 4000-frame mono benchmark measured 267.6-271.9 microseconds per 10 ms frame
on this host (36.8x-37.4x real-time headroom). The three results were within
normal run-to-run variance, so the optional modes showed no measurable
end-to-end regression relative to RNNoise itself. This is a development-host
microbenchmark, not a guarantee for every CPU or concurrent-client count.

## Package Format

The `.ts3_plugin` file must be a standard ZIP archive, not a tar archive with a renamed extension. Its layout is:

```text
package.ini
plugins/teamspeak_rnoise_win64.dll
```

Current package metadata is:

```ini
Name = TS3 EasyDeNoise
Type = Plugin
Author = yzzz272 and Codex
Version = 0.11.0
Platforms = win64
Description = "A simple TeamSpeak 3 denoise plugin with blacklist and whitelist routing plus natural, standard, and strong suppression modes."
```

Previous local `0.10.0` artifact hashes (replace after rebuilding):

```text
dist/teamspeak_rnoise.dll
SHA256 39B77DB5E21F01B6921433A2C52AC6F6BC40466C12737BCE9D18BF8A1D0A9DF5

dist/teamspeak_rnoise.ts3_plugin
SHA256 27474D3D223C8FB497E6A749E6A68E9363C9ABDEA577E3682FEA9ABEB7FE8905
```

## Known Technical Risks

1. The plugin assumes 48 kHz and cannot validate or resample the callback audio.
2. Active streams intentionally add one RNNoise frame (10 ms) of latency. An incomplete final frame cannot be flushed by the TeamSpeak callback API when a stream ends.
3. Command-based addition accepts unmatched input as a UID. A misspelled or offline nickname can therefore be stored literally and never match a real user.
4. TeamSpeak integration is mocked; a long real-client voice-session soak test is still manual.
5. Playback uses a short shared lookup lock plus a per-client stream lock. This permits different clients and capture to run concurrently, but it is not a fully lock-free real-time design.
6. Client events pre-create the playback map entry, but the RNNoise per-channel state is still initialized on the first audio callback because the channel count is not available earlier.
7. Natural and Strong parameters are conservative heuristics validated by DSP
   invariants, not yet by a labeled speech/noise corpus or broad listening panel.

## Recommended Next Work

The safest next improvements, in order, are:

1. Run a real TeamSpeak soak test covering reconnects, rapid device changes, several concurrent speakers, and repeated plugin enable/disable cycles.
2. Run A/B listening tests for Natural and Strong across keyboard noise, fans,
   music leakage, weak microphones, consonants, and word tails; tune only from
   recorded evidence.
3. Extend the existing benchmark to multiple simultaneous playback streams
   before attempting lock-free playback lookup.
4. Separate unmatched nicknames from explicit offline UIDs in commands to prevent typo entries.

Before changing audio callbacks, retain fail-safe bypass behavior: invalid input or RNNoise initialization failure must leave the original TeamSpeak audio usable.
