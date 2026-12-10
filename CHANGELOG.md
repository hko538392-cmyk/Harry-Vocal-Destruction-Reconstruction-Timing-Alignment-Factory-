# Changelog

All notable changes are listed here. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and versions follow [Semantic Versioning](https://semver.org/). Nothing has been released yet.

## [Unreleased]

### Added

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

- HVDA Editor (ARA) did not compile: `ui::recoveryNotice` was used without its namespace.
- The out-of-process AU host test reads the engine state through the new state wrapper.

### Known limitations

- Not yet tested in a real Logic Pro session.
- Alignment moves timing only; pitch alignment to the lead is not built.
- HVDA Live is a placeholder that passes audio through.
- No licence has been chosen; builds are not signed or notarised for distribution.
