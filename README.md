# HVDA: Harry Vocal Destruction Agency

[![Licence: PolyForm Noncommercial 1.0.0](https://img.shields.io/badge/licence-PolyForm%20Noncommercial%201.0.0-blue.svg)](LICENSE)

Vocal editing plugins for macOS, built around one idea: tune and tighten a whole vocal stack (lead, doubles,
harmonies) in one place, without bouncing files or leaving your DAW.

> **What does it touch on my Mac?** See [docs/TRANSPARENCY.md](docs/TRANSPARENCY.md): files written, no network code, how to verify a build.

> **Status: pre-release (0.1.0).** The plugins build, pass `pluginval` (strictness 5) and `auval`, and the
> automated tests pass on two Macs. **They have not yet been tested in a real Logic Pro session.** See
> [Status and what is verified](#status-and-what-is-verified) before using them on paid work.

![Stack view: four vocal takes on one screen, pitch editor below](docs/images/editor-stack.png)

*Screenshots use synthetic example takes, not real recordings.*

## What is in the box

| Plugin | What it is | State |
|---|---|---|
| **HVDA Editor for Logic** | Works in native Logic Pro with no ARA. Put it on a vocal track and play the track once: it captures the audio, finds the notes, and lets you retune them. With several instances it also finds the lead vocal and lines the others up to it. | Working; not yet checked in Logic itself |
| **HVDA Editor** | The same editor as an ARA 2 plugin, for hosts that support ARA. | Working; verified with the ARA test host's adapter only |

**HVDA Live** (low-latency live correction) is only a placeholder in the source tree (`plugin/live/`). It passes
audio through and does nothing yet. It is not built or installed by default; to build it anyway, configure with
`-DHVDA_BUILD_LIVE=ON` (or run `HVDA_BUILD_LIVE=ON bash scripts/build.sh`).

Formats: Audio Unit (AU) and VST3. Mono and stereo. macOS 11 or later, Apple Silicon and Intel.

## What it does for a mix

- **Retune notes by ear and by eye.** Click a note, drag it, or turn the knob. Every change is one undo step.
  Press **A ORIGINAL** or **B PROCESSED** to compare. See the [tutorial](docs/TUTORIAL.md).
- **Auto-lead.** Instances on different vocal tracks find each other, score each track (how much is voiced, how
  steady, level, dryness, length) and pick the lead. You can override with **Make lead**.
- **Align doubles and harmonies to the lead.** Two controls: **Tightness** (how far the timing moves toward the
  lead) and **Feel** (how much of the singer's own looseness is kept). Both are host-automatable. Timing only for
  now; aligning pitch is not built.
- **Honest status.** The panel says what is happening: waiting for other vocals, aligning, aligned, already in
  time, or why it failed, in full sentences. A lane is marked ALIGNED only when an aligned take is really playing.
- **No latency.** The Logic plugin reports zero latency, so there is no delay compensation to set.
- **Your audio stays yours.** Captures are written to your own disk (see [where files live](docs/FAQ.md#where-does-it-store-things)).
  The plugin's own code opens no network connections.

![Lead page: aligned to the lead, with Tightness and Feel](docs/images/lead-aligned.png)

When something cannot work, it says so and changes nothing in your recording:

![Lead page showing a failure reason in full](docs/images/lead-failed.png)

## Status and what is verified

| Check | Result |
|---|---|
| Automated tests (291) in Release, AddressSanitizer and ThreadSanitizer builds | Pass, on two Macs |
| `pluginval` strictness 5 on both VST3 plugins | Pass |
| `auval` on both Audio Units | Pass |
| Logic plugin loaded out of process (how Logic hosts AUs): audio passes through, capture is written, saved state holds references only | Pass |
| Two instances discovering each other | Pass |
| Real-time safety of the audio thread (no allocation, no locks) in the new overlay | Tested |
| **Native Logic Pro session** | **Not yet tested** |
| Other DAWs (Ableton Live, Cubase, Reaper, Pro Tools) | Not tested |
| Steinberg VST3 validator | Not run |
| Builds are signed and notarised for distribution | No (build from source; see [install notes](docs/INSTALL.md)) |

Run the checks yourself: [docs/DEVELOPING.md](docs/DEVELOPING.md).

## Install from source

There are no downloads: you build the plugins on your own Mac. You need the Apple Command Line Tools
(`xcode-select --install`) and CMake 3.22 or newer (`brew install cmake`). The first build needs an internet
connection (it downloads the Catch2 test library) and takes about half an hour.

```sh
git clone --recursive https://github.com/hko538392-cmyk/Harry-Vocal-Destruction-Reconstruction-Timing-Alignment-Factory-.git ~/Developer/HVDA
cd ~/Developer/HVDA
# if you cloned without --recursive: git submodule update --init --recursive
bash scripts/build.sh      # builds the plugins (universal arm64 + x86_64) and runs the tests
bash scripts/validate.sh   # checks them with pluginval and auval, and installs them
```

- Clone into a normal folder such as `~/Developer`, not iCloud Drive or another synced folder.
- `scripts/build.sh` builds the plugins by default (`HVDA_BUILD_PLUGIN=ON`). Run it as
  `HVDA_BUILD_PLUGIN=OFF bash scripts/build.sh` to build and test the libraries only.
- `scripts/validate.sh` copies the plugins to `~/Library/Audio/Plug-Ins/Components` (Audio Units) and
  `~/Library/Audio/Plug-Ins/VST3`. Expect `PASS` lines; `SKIP` is fine, `FAIL` is not.
- Then rescan in your host. For Logic Pro, see [docs/INSTALL.md](docs/INSTALL.md).

**macOS note.** Plugins you build on your own Mac run as they are. If you instead copy a built plugin from another
Mac (or receive one as a download or in a zip), macOS may quarantine it and refuse to load it. Clear the flag with
`xattr -dr com.apple.quarantine "<path to the .component or .vst3>"`.

## Disk use

HVDA writes to three folders under `~/Music/HVDA`:

| Folder | What is in it | Size |
|---|---|---|
| `Captures/` | One folder per track instance, each holding `capture.wav`: the track's audio, uncompressed 32-bit float WAV. Covers a 20-minute window of the timeline; audio outside it is not captured. | About 23 MB (22 MiB) per minute for a stereo track at 48 kHz, half that for mono, double at 96 kHz. A full 20-minute stereo track at 48 kHz is about 460 MB. |
| `Peers/` | Tiny text files that let instances find each other. Removed when a plugin closes. | Negligible |
| `Logs/` | `peers.log`, a log of peer discovery problems. | Small |

The size per minute is 48,000 frames per second x 2 channels x 4 bytes x 60 seconds = 23.04 million bytes. A track
you only play part of takes less, because only the parts you played are written.

To clear it safely, quit Logic first, then delete what is inside `~/Music/HVDA/Captures` (and, if you like,
`Peers` and `Logs`). Your edits and settings live in the Logic project, not in these folders, so nothing you have
done is lost. The next time you open a project, each track shows that its captured audio is missing; play each
track once to capture it again. A separate crash-recovery copy of your edits is kept in
`~/Library/Application Support/HVDA/Sessions`; leave that alone unless you want to discard the recovery data too.

## Documentation

- [Tutorial: capture, retune, auto-lead and alignment](docs/TUTORIAL.md)
- [Install and first launch](docs/INSTALL.md)
- [FAQ and troubleshooting](docs/FAQ.md)
- [Developing and testing](docs/DEVELOPING.md)
- [Design: auto-lead and vocal sync](docs/superpowers/specs/2026-12-09-auto-lead-design.md)
- [Changelog](CHANGELOG.md)

## Reporting a problem

Use the [bug report form](https://github.com/hko538392-cmyk/Harry-Vocal-Destruction-Reconstruction-Timing-Alignment-Factory-/issues/new/choose).
It asks for your host, versions and the plugin's log, which is what makes a bug fixable. Please do not attach
vocal recordings to public issues unless they are yours to share.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Security issues: [SECURITY.md](SECURITY.md).

## Licence

HVDA is source-available under the [PolyForm Noncommercial License 1.0.0](LICENSE): free for noncommercial use;
commercial use needs the author's permission. It is not an open-source licence. Read the licence text for exactly
what noncommercial use covers.

Required Notice: Copyright (c) 2026 HVDA

HVDA builds on third-party software that keeps its own licences: [JUCE](https://juce.com), the ARA SDK,
signalsmith-stretch, signalsmith-linear, dr_libs, and pluginval for testing. See [NOTICE](NOTICE) for the list.
The build uses JUCE 9.0.7. JUCE 9 is dual-licensed (AGPLv3 or the JUCE 9 EULA), so anyone who distributes plugins
built from this source must comply with JUCE's licence terms or hold a JUCE licence.
