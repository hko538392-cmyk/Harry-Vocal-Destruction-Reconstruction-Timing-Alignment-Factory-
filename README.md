# HVDA: Harry Vocal Destruction Agency

[![Licence: AGPL-3.0](https://img.shields.io/badge/licence-AGPL--3.0-blue.svg)](LICENSE)
[![CI](https://github.com/hko538392-cmyk/Harry-Vocal-Destruction-Reconstruction-Timing-Alignment-Factory-/actions/workflows/ci.yml/badge.svg?branch=hvda%2Fm0-m1-foundation)](https://github.com/hko538392-cmyk/Harry-Vocal-Destruction-Reconstruction-Timing-Alignment-Factory-/actions/workflows/ci.yml)

*The CI badge reflects GitHub's hosted macOS runners, which are not available to this account yet, so it may show
queued or failing. The real check is `scripts/ci.sh` run on a Mac; see [docs/DEVELOPING.md](docs/DEVELOPING.md).*

Vocal editing plugins for macOS, built around one idea: tune and tighten a whole vocal stack (lead, doubles,
harmonies) in one place, without bouncing files or leaving your DAW.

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
| **HVDA Live** | Low-latency live correction. | Placeholder: passes audio through, does nothing yet |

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
| Automated tests (281) in Release, AddressSanitizer and ThreadSanitizer builds | Pass, on two Macs |
| `pluginval` strictness 5 on all three VST3 plugins | Pass |
| `auval` on all three Audio Units | Pass |
| Logic plugin loaded out of process (how Logic hosts AUs): audio passes through, capture is written, saved state holds references only | Pass |
| Two instances discovering each other | Pass |
| Real-time safety of the audio thread (no allocation, no locks) in the new overlay | Tested |
| **Native Logic Pro session** | **Not yet tested** |
| Other DAWs (Ableton Live, Cubase, Reaper, Pro Tools) | Not tested |
| Steinberg VST3 validator | Not run |
| Builds are notarised for distribution | No (see [install notes](docs/INSTALL.md)) |

Run the checks yourself: [docs/DEVELOPING.md](docs/DEVELOPING.md).

## Install

Pre-built downloads are not published yet. To build and install on your own Mac, follow
[docs/INSTALL.md](docs/INSTALL.md). It is written for people who have not used a compiler before.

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

HVDA is free software under the [GNU Affero General Public License v3.0](LICENSE) (AGPL-3.0-or-later).
You may use, study, change and share it, including the plug-ins you build from it. If you distribute a modified
version, or let people use one over a network, you must offer them its source under the same licence.

This matches the licence the project builds on: [JUCE](https://juce.com) is AGPLv3 or commercial, and HVDA uses it
under the AGPLv3 terms. The [ARA SDK](https://github.com/Celemony/ARA_SDK) (Apache 2.0), signalsmith-stretch (MIT)
and the other libraries listed in [docs/DEVELOPING.md](docs/DEVELOPING.md#dependencies) are permissive and keep
their own licences.

The build uses JUCE 9.0.7. JUCE 9 is dual-licensed (AGPLv3 / JUCE 9 EULA); see JUCE's own licence files in `JUCE/`.

Your own audio is yours. Using HVDA to process it puts no licence conditions on your recordings or mixes.

Copyright (C) 2026 HVDA contributors.
