# Changelog

All notable changes are listed here. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and versions follow [Semantic Versioning](https://semver.org/). Nothing has been released yet.

## [Unreleased]

### Changed

- **JUCE 9.0.7:** the JUCE submodule moves from 8.0.17 to the upstream 9.0.7 tag. No source changes were needed;
  plug-in ids and state formats are unchanged.

### Added

- **Licence:** HVDA is source-available under the PolyForm Noncommercial License 1.0.0 (see `LICENSE`): free for
  noncommercial use; commercial use needs the author's permission. Third-party licences are listed in `NOTICE`.
- `HVDA_BUILD_LIVE` CMake option (default OFF). The HVDA Live placeholder is no longer built, validated or
  installed unless it is on.
- **Auto-lead and alignment** in HVDA Editor for Logic. Instances on different vocal tracks find each other, pick
  the lead vocal automatically and line the other vocals up to it (timing only).
  - Lead tab in the inspector: lead, Align to lead, Tightness, Feel, Make lead / Use auto lead, and a status
    sentence that is always shown in full.
  - Lane badge: LEAD, ALIGNING, ALIGNED, IN TIME or NOT ALIGNED, shown only when true.
  - Align to lead, Tightness and Feel are host-automatable parameters.
  - Saved state now carries the sync settings and the manual lead choice; projects saved earlier still open.
  - Aligned audio is rendered offline and played with a short crossfade; the audio thread does not allocate or lock.
- Peer heartbeat files carry the extra fields auto-lead needs; older heartbeats still decode.
- Documentation: tutorial, install guide, FAQ, developer guide and the auto-lead design note.
- Issue and pull request templates, contributing and security guides.

### Fixed

- Aligned audio no longer clicks when it switches on or off during playback, after a locate, or when Align is
  turned off: a short decaying offset bridges the step.
- A re-recorded lead over the same time range is re-estimated instead of reusing the previous take's alignment.
- Overlaps longer than 20 minutes now say so plainly instead of failing as a retried "bad range" read error.
- Another instance's capture is read only from inside the captures folder, and a link named `capture.wav` is
  never followed.
- Tightness and Feel sliders keep exactly one host automation gesture around a double-click reset.
- Where an aligned section starts or ends in the middle of the follower's audio, the shift now fades to nothing
  at the edge so the crossfade does not mix two copies of the voice that are offset from each other.
- HVDA Editor (ARA) did not compile: `ui::recoveryNotice` was used without its namespace.
- The out-of-process AU host test reads the engine state through the new state wrapper.

### Known limitations

- Not yet tested in a real Logic Pro session.
- Alignment moves timing only; pitch alignment to the lead is not built.
- HVDA Live is a placeholder that passes audio through; it is not built by default.
- Builds are not signed or notarised for distribution.
