# TS3 EasyDeNoise

TS3 EasyDeNoise is a TeamSpeak 3 denoise plugin with per-user playback routing
and three suppression strengths.

- playback audio with one RNNoise state per remote client,
- captured microphone audio before it is sent, with a separate on/off switch.

The plugin targets Windows x64 and TeamSpeak 3 Client Plugin API 26.

Processing switches, suppression strength, playback mode, blacklist, and
whitelist are persisted in `teamspeak_rnoise.ini` under the TeamSpeak
configuration directory. Writes use a temporary file followed by an atomic
replacement, and invalid files fall back to safe defaults.

## Build

Prerequisites:

- Visual Studio 2022 Build Tools or Visual Studio with the C++ desktop workload,
- CMake 3.20 or newer,
- TeamSpeak 3 Client Plugin SDK API 26 (download from the [official SDK repository](https://github.com/teamspeak/ts3client-pluginsdk)),
- a 64-bit TeamSpeak 3 client.

Place the SDK checkout in an ignored `sdk/` directory at the project root, or
pass its root directory using `-DTEAMSRN_TS3_SDK_ROOT=...`. The SDK headers are
not included in this repository.

From a Visual Studio Developer PowerShell:

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

The plugin DLL is generated as:

```text
build\Release\teamspeak_rnoise.dll
```

Copy it to the TeamSpeak 3 client plugins directory, then restart TeamSpeak and enable `TS3 EasyDeNoise` in the plugin dialog if needed.

## Commands

Use TeamSpeak chat commands with the `/rnnoise` keyword:

```text
/rnnoise status
/rnnoise toggle
/rnnoise enable on
/rnnoise enable off
/rnnoise capture on
/rnnoise capture off
/rnnoise playback on
/rnnoise playback off
/rnnoise strength natural
/rnnoise strength standard
/rnnoise strength strong
/rnnoise reset
/rnnoise mode blacklist
/rnnoise mode whitelist
/rnnoise blacklist status
/rnnoise blacklist add <nickname-or-uniqueID>
/rnnoise blacklist remove <nickname-or-uniqueID>
/rnnoise blacklist clear
/rnnoise whitelist status
/rnnoise whitelist add <nickname-or-uniqueID>
/rnnoise whitelist remove <nickname-or-uniqueID>
/rnnoise whitelist clear
```

The plugin dropdown contains one `EasyDeNoise Settings` action. The settings
panel provides separate microphone and playback denoising switches; both are
enabled by default. Playback RNNoise starts in blacklist mode, so remote users
are not denoised unless their UID is added to the playback blacklist.
It also adds a client context menu item named `Toggle EasyDeNoise Playback List`; it toggles the selected client in the currently active list. Blacklist entries are users to denoise. Whitelist entries are users to bypass when whitelist mode is active. Both lists store and check TeamSpeak unique IDs. Nicknames are only used to resolve currently visible clients when adding or removing entries.

## Settings Panel

The resizable native Windows panel separates microphone and playback controls
from the speaker lists. Playback applies to **Listed speakers only** (blacklist)
or **Everyone except listed speakers** (whitelist). The active list shows its
effect and entry count. Search filters connected speakers; use the buttons or
double-click to add or remove entries. Clearing the active list requires
confirmation. Tab moves between controls, arrow keys select radio options,
and Esc closes the panel. It runs on a dedicated UI thread, responds to
per-monitor DPI changes, and reuses an existing window instead of opening
duplicates. Opening it from either TeamSpeak menu path returns immediately and
does not start a nested message loop on a host callback thread.

## Audio Behavior

RNNoise processes fixed 480-sample frames at 48 kHz. TeamSpeak normally uses Opus at 48 kHz, which matches RNNoise. In addition to RNNoise's own overlap-add delay, the plugin buffers one frame (10 ms) so callbacks of any size keep exact sample order without replaying unprocessed startup audio. Capture and every remote client have independent stream state and synchronization.

Suppression defaults to Standard, which is the unmodified RNNoise output.
Natural mixes back at most 12% of the dry signal when smoothed RNNoise speech
probability is high. It uses the matching delayed dry frame and ramps the mix
across samples to preserve detail without a frame-boundary jump. Strong applies a
smoothed soft gate after RNNoise, attenuating residual noise by at most about
15 dB between speech while retaining word tails. Both extra modes are
allocation-free, add no latency, and operate independently per channel.

If processing cannot be initialized or the channel count is invalid, the plugin bypasses the original audio rather than interrupting voice.

Changing a processing switch, playback list mode, or playback list membership resets the affected queued audio. A single UID edit resets only streams mapped to that UID; a mode change or list clear resets all playback streams. Visible-client events pre-create lightweight playback stream entries, and remote client UIDs are cached outside the steady-state playback callback to avoid repeated TeamSpeak property queries and first-packet map allocation.

## Tests

The test suite covers exact Standard-mode compatibility, Natural dry-frame
alignment, RNNoise framing and concurrency, suppression smoothing, configuration round trips and legacy-file
compatibility, mocked TeamSpeak exports/callbacks/menu behavior/persistence,
and a real-DLL Win32 UI smoke test including channel and strength switching,
duplicate-window reuse, close/reopen, resizing, and clean thread shutdown.
`audio_processor_benchmark` provides a repeatable per-mode timing comparison.

Every push and pull request is also built and tested on Windows Server 2022 by
the workflow in `.github/workflows/windows.yml`.

## Releases

Pushing a version tag that matches the CMake project version creates a GitHub
Release automatically. For example, version `0.11.0` uses tag `v0.11.0`.
The release workflow rebuilds and tests the project, then publishes the
installable `.ts3_plugin`, the standalone Win64 DLL, and SHA-256 checksums.

## Third-Party Code

- TeamSpeak 3 Client Plugin SDK API 26 headers are obtained separately from
  the official repository and remain copyright TeamSpeak Systems GmbH.
  Place the checkout in the ignored `sdk/` directory for local builds.
- RNNoise is vendored under `third_party/rnnoise/` under its BSD-style terms.

See [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) and
[`third_party/rnnoise/COPYING`](third_party/rnnoise/COPYING) for attribution
and license details. Build products and the `.ts3_plugin` installer are
published separately through GitHub Releases.

## License

Original TS3 EasyDeNoise code is source-available under the
[Apache License 2.0 with Commons Clause 1.0](LICENSE). You may use, modify, and
redistribute it, but the combined license does not grant the right to sell the
software as defined by the Commons Clause. Because of that sales restriction,
this is not an OSI-approved open-source license.

Third-party files retain their own terms as documented in
[`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).
