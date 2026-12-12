# Vinyl 33

A worn-record effect for the Akai MPC Sample (as a Knob FX) and the other
standalone MPCs: an upward compressor, hiss and crackle, and wow and
flutter.

| Knob | Parameter | Range |
|---|---|---|
| 1 | Press | 0..100. Lifts quiet sound: very quiet passages by about +12 dB at 0, up to about +36 dB at 100. Just above 0 it also takes loud sound down a little (about 2 to 3 dB); from about 25 up it lifts loud sound too. At 100 it pulls everything towards about -13 dBFS. |
| 2 | Dust | 0..100. Hiss and crackle. |
| 3 | Warp | 0..100. Pitch wobble; depth grows with the square of the knob (about 5% peak at 100). |
| SHIFT + 1 | Level | -24..+12 dB output level. |
| SHIFT + 2 | Peak | Meter (read-only): the output peak in dB, or `CLIP` for 2 s after the output goes over full scale. |
| SHIFT + 3 | Lift | Meter (read-only): how much the compressor changes the level right now, e.g. `+12dB` when it lifts quiet sound, `-6dB` when it pulls loud sound down. |

The two meters update about 4 times a second while you hold SHIFT. Turning
their knobs does nothing; the plugin sets them.

Latency: about 11 ms (the centre of the wow delay), reported to the host.
At high Press settings the output can go above full scale; turn Level down
if it clips.

The hiss and crackle keep going through pauses, like a record does. After a
double press on Stop (which resets the MPC's effects) they stay silent until
sound comes through the effect again, then fade back in.

## Install on an MPC Sample
Needs firmware 1.4.0 or later.
1. In **MIDI Config**, turn on **Dev Enhancements (Beta)** and **Custom
   Plug-In Support**.
2. Enter **SD Card Access** mode and copy the folder
   `uniqid - VST - Vinyl 33` into a folder named `VST2 Plugins` at the top
   of the microSD card.
3. Eject the card on the computer, then leave SD Card Access mode.
   **Vinyl 33** is at the bottom of the FX Select list.

## Build
With the [MPC Plugin Builder SDK](https://github.com/inmusic-software/mpc-plugin-builder-sdk)
(tested with SDK 1.1 and Zig 0.17.1), run from the SDK's folder:

```
python3 tools/build.py path/to/vinyl33
```

The MPC version is written to `build/uniqid - VST - Vinyl 33/` in this
folder. Add `--target desktop` for a macOS VST2 bundle
(`build/desktop/Vinyl 33.vst`) to try in a desktop host.

## Disclaimer
This is an independent project. It is not affiliated with, endorsed by or
sponsored by Akai Professional, inMusic or any other hardware
manufacturer. All product names and trademarks
belong to their owners. "VST" is a trademark of Steinberg Media
Technologies GmbH.

## License
MIT; see [LICENSE](LICENSE). The compiled plugin includes the MPC Plugin
Builder SDK's framework, which is MIT-licensed by inMusic Brands, Inc.; see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
