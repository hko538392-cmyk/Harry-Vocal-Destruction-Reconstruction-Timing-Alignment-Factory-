# Auto-lead and vocal sync (HVDA Editor for Logic): design

Goal: put the plug-in on every vocal track; the instances pick the lead vocal and align the others to it
(timing first, optional pitch later), with Tightness and Feel controls and a manual override.

## 1. What each instance publishes

The heartbeat JSON in `~/Music/HVDA/Peers/<instanceId>.json` (already atomic: temp file, rename; 1 s beat,
3 s stale) gains these fields. Old readers ignore unknown keys; the new reader treats every new field as
optional, so a heartbeat from an older build still decodes (it just has no stats and cannot be lead).

| field | meaning |
|---|---|
| `schema` | 2. A reader skips the new fields of a schema it does not know (> 2) and never ranks that peer. |
| `trackKey` | the session key (hex) of the capture: stable across reloads, unlike `instanceId`. Identity for "lead" |
| `stats` | `{coverage, steadiness, levelDb, dryness, seconds, rev}` (below), absent until analysed |
| `believedLead` | the `trackKey` this instance currently believes is lead (hysteresis, see 2) |
| `choice` | `{manual, key, at}`: the user's last Make lead / Auto, with a wall-clock time |
| `align` | `{state, detail}`: `idle`, `waiting`, `running`, `aligned`, `failed` plus a readable reason (shown by the lead badge row on other instances; informational) |

Peers read each other's captures read-only (`CaptureReader`: `open(O_RDONLY)`, no flock, `pread`, the WAV
header is valid at every moment and the data chunk length is clamped to the file size). A capture that is
still growing, missing, short or half-written yields a short read or an error string; callers treat that as
"not usable yet" and retry on the next change, never as a crash. Corrupt heartbeat files are already skipped
(`skippedBad`); a new field of the wrong type makes only that record unusable, not the scan.

## 2. Lead election

`VocalStats` is computed from analysis the plug-in already has (segments, pitch track, audio) over the
captured spans:

- coverage: voiced time / captured time (a lead sings most of the song);
- steadiness: 1 - normalised spread of the voiced RMS level (a steady performance, no wild dynamics);
- levelDb: RMS of voiced audio, scored as a hump (best near -20 dBFS; very quiet or clipping is penalised;
  clipped samples count against it);
- dryness: 1 - residual energy in Silence segments relative to voiced level (little room and tail);
- seconds: captured length (log scored; more material, better reference).

Score = 0.35 coverage + 0.15 steadiness + 0.15 level + 0.15 dryness + 0.20 length, each term in [0, 1].
Pure function of the stats; the same on every instance because every instance reads the same published
records.

Stability without shared mutable state:
- Candidates need `seconds >= 2` and a voiced coverage above 5 %; others are never lead.
- The **incumbent** is the `believedLead` most common among live peers (ties: smallest `trackKey`) if that
  peer is still a valid candidate. A challenger replaces it only when its score is higher by **0.08**.
  With no valid incumbent the best score wins; equal scores are broken by smaller `trackKey`.
  Because the rule reads only the published records, all instances converge on the same answer; because
  of the margin, a score that wobbles as a capture grows does not flap.
- **Manual override wins**: among live peers' `choice` entries the newest `at` decides. `manual` with a
  `key` that is a live candidate-or-not peer (a user's choice needs only a capture) makes that peer lead;
  `manual=false` (Auto) newer than every manual choice returns to election. The choice is saved with the
  instance's state and republished after a reload with its original `at`, so the override persists.
- One instance only: it is lead of itself (nothing to align) and says so honestly ("waiting for other
  vocals").

## 3. Alignment

Per follower, on a background worker (never the audio thread), over each overlap of the follower's captured
spans with the lead's (timeline samples; both mixed to mono; same sample rate required, else a readable
failure):

1. **Coarse offset**: cross-correlation (FFT) of log-compressed spectral-flux envelopes on a 5 ms grid,
   searched over +/- 3 s, with a confidence (peak over the median of the correlation, sharpened by a
   parabolic fit). Low confidence means "unrelated material": nothing is applied and the reason is shown.
2. **Fine alignment**: the follower is pre-shifted by the coarse offset (so the existing DTW stays inside
   its +/- 500 ms search) and the existing `alignDub` (voiced-region DTW, onset snapping, rigidity rules)
   gives a monotone warp map (follower sample -> lead timeline), bounded by a tolerance. The two maps
   are composed into one `TimeMap` (the shared type in `engine/Maps.h`), so pitch alignment can later use
   the same map format.
3. **Tightness and Feel**: the needed shift d(t) = map(t) - t is split into a slow trend s(t) (Hann
   moving average, 1.5 s) and the fast part f(t) = d - s. Applied shift = Tightness x (s + (1 - Feel) x f).
   Tightness 0 returns the original timing; Tightness 1 with Feel 0 is the fully aligned map; Feel 1 keeps
   the singer's own syllable-level looseness and corrects only offset and slow drift. A vocal already in
   time has d ~ 0, so the map is identity within a tolerance and the follower is reported "already in time"
   and left untouched (no render, no layer).
4. Quality guard: a map whose median residual after alignment is not better than before is rejected
   ("alignment would not improve timing").

## 4. Where audio changes

Offline and cached. For a follower the worker reads the follower's **current edited render** (the render
cache, all channels, after pending renders finished; with no note edits it is the capture itself),
analyses it only when edits exist (otherwise it reuses the core's analysis), and renders the warped audio
with `GrainEngine` (TD-PSOLA, identity pitch, the blended `TimeMap`) for each overlap span. The result is
an immutable `AlignedLayer` (audio + spans + the buffer pointer and edit generation it was built from)
published through an `RtSlot`. The audio thread overlays it on the existing output where the layer is still
valid (same analysed buffer, same edit generation, not muted, the render is what plays) with a 10 ms
crossfade at span edges; otherwise the existing path plays untouched. Latency stays 0. The audio thread
adds no allocation, lock or file I/O: one `RtSlot` acquire, pointer and integer compares, a sample loop.
An edit or a re-capture invalidates the layer instantly (the unaligned render plays) and the worker
rebuilds it ("aligning ..." in the UI). Offline bounces use the layer when ready.

## 5. State and controls

- **Tightness** (default 85 %) and **Feel** (default 35 %) are real automatable plug-in parameters,
  also saved with the state. Changing them re-warps (debounced 400 ms; the cached alignment estimate is
  reused, only the cheap blend and the PSOLA render rerun).
- **Align to lead** on/off per instance (default on; the lead itself is never aligned).
- **Lead** choice (Auto or a specific track) per instance, saved with the state.
- Saved state wraps the engine blob (magic `HVDP`, version 1) with parameters and lead choice; a blob
  without the wrapper is the old format and still loads.

## 6. UI (right panel, same style as the Inspector)

Lead badge on the lead lane header; a "Make lead" button on every other lane (disabled with no peers);
Lead row (Auto / name); Tightness and Feel sliders; Align toggle; a status line that is one of: *Waiting
for other vocals*, *Nothing captured yet*, *Aligning to <lead> ...*, *Aligned to <lead>* (only when a
layer is published and valid), *Already in time with <lead>*, *Could not align: <reason>* (wrapped, never
truncated), *This is the lead*.

## 7. Tests

Synthetic vocals (a phrase with known shifts, stretches, level and noise), election tests, hostile
cases (single instance, equal scores, a vanishing peer, corrupt / half-written files, short, silent and
clipped captures), blend and stability tests, and an audio-thread test (no allocation, no locks) for the
overlay. `scripts/ci.sh` (Release, ASan, TSan) and `scripts/validate.sh` run it all.

## 8. Not verifiable here

Logic itself (computer-use was denied): real cross-process peer discovery under Logic's sandbox, parameter
automation, and how it sounds on real vocals. See the final report.
