# Vinyl 33: notes for Claude

## What this is
A worn-record effect for Akai's standalone MPCs, mainly the **MPC Sample**,
where it runs as a Knob FX. It is a VST 2.4-ABI plugin built with inMusic's
MIT-licensed [MPC Plugin Builder SDK](https://github.com/inmusic-software/mpc-plugin-builder-sdk).

Signal chain (both channels get identical processing; the compressor uses
one gain for both, from (L+R)/2):
input → upward compressor → wow/flutter delay → fixed tone (low shelf +
2 low-passes) → + hiss + crackle → Level.

## Files
- `src/Vinyl33.cpp`: all the DSP and the plugin definition.
- `src/HissFir.h`: **generated**, don't edit by hand. 255-tap FIR tables
  (44.1 and 48 kHz) that colour white noise into the hiss spectrum.
- `src/PressCurves.h`: **generated**, don't edit by hand. The compressor's
  gain curves (one per Press point, blended between points) and its
  detector timing.
- `plugin.json`: name, vendor, uid, version, Knob FX mapping (`knobs`,
  `shiftKnobs`, by parameter **index**).
- `ui.json`: screen layout for the touchscreen MPCs.
- `README.md`, `LICENSE` (MIT), `THIRD_PARTY_NOTICES.md` (the SDK's MIT
  notice; it must ship with every binary release).
- `build/`, `dist/`: build output and release zips, git-ignored.

## Build and test
Run from the SDK's folder. Always pass `--zig` with a pinned Zig: without it
the SDK's `build.py` runs an unpinned `pip install ziglang`.

```
python3 tools/build.py path/to/vinyl33 --zig /path/to/zig            # MPC (arm32+arm64) + native test build
python3 tools/build.py path/to/vinyl33 --target desktop --zig ...    # macOS VST2: build/desktop/Vinyl 33.vst
.sdk-tools/host_sim path/to/vinyl33/build/native/vinyl-33.dylib test --sr 44100   # also --sr 48000
```

- `build.py` must report `0 errors, 0 warnings`. `host_sim test` must PASS
  with **0 warnings** at both 44.1 and 48 kHz. The MPC runs at 44.1 kHz.
- To listen on a Mac, load the desktop `.vst` in a VST2 host (Audacity 3.x
  works; it shows its own sliders).
- Sound changes are checked with tooling that lives outside this repo
  (see `CLAUDE.local.md` if you have it). Without it, say that a change
  is unverified rather than guessing.

## Rules that must not break
- **Identity:** vendor `uniqid` and uid `SHwa` must match between
  `plugin.json` and the code, and never change: the MPC and saved projects
  identify the plugin by them.
- **Parameters:** order and ids are fixed and saved in projects:
  0 `level` (dB), 1 `comp`, 2 `noise`, 3 `wowflut` (0..100),
  4 `peakmeter`, 5 `compmeter` (read-only meters, 0..1). Shown on the
  MPC as Level, Press, Dust, Warp, Peak and Lift; the ids differ from
  these display names, and saved projects look parameters up by id. The Knob FX
  mapping refers to these indices. Never reorder; only append. All six
  Knob FX slots are now used.
- **Meters** (`updateMeters()`, `formatValue()`): measured on the audio
  thread, shared through atomics, shown as value text. About 4 times a
  second, only when the shown text changes, the plugin sets the meter
  parameter and calls `notifyHostParameterChanged()`. The MPC Sample then
  redraws the knob live (confirmed on the device, 2026-12-11). Keep the
  update rate low; the DSP must never read the meter parameters.
- **Parameter 0 nudge:** the MPC host sets parameter 0 to 1.0 or 0.0 and
  straight back on every prepare. That's why it is Level, and why Level is
  held for 50 ms after `reset()`.
- **Resets** (a double press on Stop makes the MPC suspend and resume, so
  the framework calls `prepare()`/`reset()`). After a reset:
  - the compressor's detector starts as if it had just heard a moderate
    level (-20 dB), not silence: silence gets up to +36 dB of gain, and
    audio resuming mid-stream would otherwise burst to full scale (a pop);
  - the input to the wow delay fades in over 5 ms;
  - hiss and crackle stay **off** until input above about -90 dBFS arrives,
    then fade in over 50 ms (users expect a double Stop to silence
    everything).
- **Latency is fixed on purpose:** the wow delay's centre is sized for
  Warp 100 (11.3 ms, 499 samples at 44.1 kHz) and reported to the host.
  A knob-dependent centre would cut latency at low settings, but would make
  the timing slide (and the pitch bend) while the knob turns; the owner
  chose fixed (2026-12-11).
- **Audio thread:** no allocation, locks, logging or file access in
  `process()`. The host processes **in place** (inputs and outputs share
  memory): read a frame's inputs before writing its outputs. Handle any
  block size up to the announced maximum.
- **Compressor:** a power detector on (L+R)/2 whose time constants follow
  the level (slower when quiet, in both directions), plus a peak path with
  an instant attack, so a lone loud sample after silence isn't given the
  full silence gain. The gain is read straight off the curve, with no
  further smoothing. Coefficients come from per-level tables built in
  `prepare()`.
- **Tuning constants** (compressor curves and detector timing,
  wow/flutter, hiss level and rotation depth, crackle
  statistics, tone filters) are deliberate; don't retune them by ear.
  If you change one, say so and say how it was checked.
- **Version:** bump both `plugin.json` `"version"` and `info.version`
  (1.4.0 = 1400) together.
- **Public repo hygiene:** no other manufacturers' product names,
  trademarks, code, firmware, audio or data in files, comments or commit
  messages, and nothing about how the sound was designed or what it was
  compared with. Keep the README disclaimer.

## Releases
1. Bump the version (both places), build all targets, run `host_sim` at
   44.1 and 48 kHz.
2. Annotated tag `vX.Y.Z`: what changed, the SDK and Zig versions, and the
   SHA-256 of `VST/vinyl-33-arm64.so`.
3. Zips (no macOS `._*` metadata; use `ditto --norsrc --noextattr`):
   - `Vinyl33-X.Y.Z-MPC.zip`: the `uniqid - VST - Vinyl 33/` build folder
     plus README, LICENSE, THIRD_PARTY_NOTICES.md;
   - `Vinyl33-X.Y.Z-macOS-VST2.zip`: `Vinyl 33.vst` plus the same three
     files. It is ad-hoc signed, not notarized: release notes should
     mention `xattr -dr com.apple.quarantine`.
4. GitHub release from the tag, with both zips.

## Installing on an MPC Sample
Firmware 1.4.0+, with **Dev Enhancements (Beta)** and **Custom Plug-In
Support** on in MIDI Config. In SD Card Access mode, copy the build folder
into `VST2 Plugins` at the top of the card, remove macOS `._*` files from
it, eject, then leave SD Card Access mode and re-add the effect. Never use
the SDK's network tools (`mpc_remote.py`, `mpc_firmware.py`) for the MPC
Sample; it installs through the card only.

