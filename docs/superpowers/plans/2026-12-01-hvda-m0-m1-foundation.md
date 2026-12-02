# HVDA M0 + M1 (Engine Spike & Foundation) Implementation Plan — rev 2

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Prove the pitch *and* timing engines on Harry's real vocals (M0 go/no-go), then build a foundation Harry can hear: an ARA plugin in Logic/Reaper where one note can be dragged in a piano-roll view, rendered transparently, A/B'd, and survives save / reopen / re-comp (M1).

**Architecture:** Framework-free static library `hvda_dsp` (analysis, pitch marks, grain engine with pitch + time maps, alignment spike, edit/document model, persistence, render cache) with Catch2 tests, consumed by a JUCE 8 ARA plugin `HVDA Editor` and a registered pass-through `HVDA Live`. The audio thread reads only pre-rendered buffers; offline bounces wait for pending renders.

**Tech Stack:** C++20, CMake ≥ 3.22, JUCE 8 (pinned submodule), ARA SDK 2.2.0 (pinned, recursive submodule), Catch2 v3 (FetchContent), dr_wav (public domain), Signalsmith Stretch (MIT), pluginval (built from source), Steinberg VST3 validator (from JUCE's VST3 SDK), ARA SDK `TestHost`; macOS universal (arm64;x86_64), deployment target 11.0, Command Line Tools only.

**Spec:** `docs/superpowers/specs/2026-12-01-vocal-editor-design.md` (approved 2026-12-01). `#N` = requirement rows in `docs/research/2026-11-30-competitive-research.md`. Corpus: `docs/research/2026-12-01-test-corpus.md`.

**Scope:** M0 + M1 only. Capture mode (non-ARA) moved to M4 (committee: it doesn't serve Harry's Logic/Pro Tools ARA workflow, and M1 should end with an audible edit instead). M2–M5 get their own plans after each milestone report.

**Revision history:** rev 1 drafted; rev 2 merges a four-person review committee (DSP, JUCE/ARA, QA/reliability, product). Main changes: edits keyed to ARA audio modifications and anchored to sample ranges; grain engine takes pitch *and* time maps with separate cached pitch marks; alignment spike added to the M0 gate; M0 compares against Flex Pitch / Melodyne using note-level corrections; render cache serves last-good render and offline bounce waits; crash-durable mirror; plugin codes fixed to JUCE's rules; ARA test host for integration tests; M1 ends with an audible note edit in a real piano-roll view; dead UI controls removed.

## Global Constraints

- Project root: `~/Desktop/plugin builds/HVDA/` (git repo; the session moves there before Task 1).
- Names: "Harry Vocal Destruction Agency" / "HVDA"; plugins "HVDA Editor", "HVDA Live". Manufacturer code `Hvda`; plugin codes **`Hved`** (Editor), **`Hvlv`** (Live) (JUCE requires exactly one upper-case letter). Bundle IDs `com.hvda.editor`, `com.hvda.live`. **Pinned explicitly (never derived from bundle ID):** `ARA_DOCUMENT_ARCHIVE_ID "com.hvda.editor.ara.archive.v1"`, `ARA_FACTORY_ID "com.hvda.editor.ara.factory"`. Trademark check pending; IDs above stay even if the display name changes.
- Buses fixed from day one: HVDA Editor main in/out (mono, stereo) **plus an optional sidechain input** (needed for capture-mode Align in M4; adding later breaks saved sessions).
- ARA declarations: `ARA_CONTENT_TYPES` notes + pitch; `ARA_PLAYBACK_TRANSFORMATION_FLAGS` time-stretch (for Align).
- macOS only. `CMAKE_OSX_ARCHITECTURES "arm64;x86_64"` and `CMAKE_OSX_DEPLOYMENT_TARGET "11.0"` set **before `project()`**; hidden visibility; `-ffp-contract=off` on `hvda_dsp` (bit-identical renders across archs). A separate native-arch build config for TSan.
- Formats AU + VST3. No AAX in M1 — but **start Avid developer + PACE paperwork now** (Q4); Pro Tools' one-ARA-slot-per-track is where the "one slot" claim pays off.
- **No-record rule (Harry, binding):** the user never records, transfers or bounces audio into HVDA. In ARA hosts, inserting HVDA Editor is the whole setup: all regions on the track (incl. later takes/comps) analyse automatically in the background with per-region progress; no Transfer/Capture button is shown in ARA hosts. Non-ARA fallback (M4) captures automatically on first playback and accepts dropped files. Any step before the user can see and drag notes is a defect.
- No GPL dependencies (Rubber Band forbidden).
- Audio thread: no allocation, locks, file I/O, logging, exceptions.
- Edit positions in source-sample time (int64); no musical-time fields (#17). Note identity is derived from a sample range, never from analysis-generated IDs.
- Unvoiced/breath never pitch-shifted (#1); creak shifted with its note.
- Analysis cache never serialized into the host blob (#15).
- **Corpus hygiene:** no audio ever committed. `scripts/check_no_audio.sh` (pre-commit + CI) fails on tracked files with RIFF/WAVE, FORM/AIFF or ID3 magic, or > 1 MB. Corpus results go under git-ignored `tools/spike/out/`; only anonymised phrase IDs are committed. Tests touching corpus read `tests/corpus.local.json` (ignored) and SKIP when it's absent. Client vocals (VOID) are internal-only.
- Tests assert counted work, not wall-clock, except explicit perf tasks run locally.
- Save budget: < 50 ms p99 for 20 edited tracks under load.

## Review Focus

1. **Offline bounce right after an edit** — the bounce must contain the edit, never the unedited audio (#3). → Task 12 `playback_renderer_offline_waits_for_pending`.
2. **Host crash / SIGKILL seconds after an edit** — every edit older than the debounce window must be recoverable (#2). → Task 10 `mirror_sigkill_window`.
3. **Re-comp, copy-paste chorus, Make Unique** — edits follow the take; pasted copies share edits until made unique (#39). → Task 9 `docmodel_recomp_keeps_edits`, `docmodel_clone_shares_until_unique`; Task 15 host rows.
4. **Rap material: fry, half-spoken lines, voiced fricatives (z, v, zh), octave errors** — must not be mangled or mis-shifted. → Tasks 3–4 tests + M0 corpus error log.
5. **Stereo sources, 44.1/48/96 kHz, source rate ≠ host rate, odd block sizes** — identical results. → Tasks 5, 11, 12 parametrized tests.

---

## File Structure

```
HVDA/
  CMakeLists.txt  cmake/Dependencies.cmake  .gitignore  README.md
  JUCE/  third_party/{ARA_SDK (recursive), dr_wav, signalsmith-stretch, pluginval}
  dsp/include/hvda/
    io/Wav.h
    analysis/{PitchTrack.h, Segments.h, PitchMarks.h}
    engine/{Maps.h, GrainEngine.h, Formant.h}
    align/DtwSpike.h                 (M0b; becomes M3's starting point)
    model/{Edit.h, DocumentModel.h}
    persist/{StateCodec.h, SessionMirror.h, FileSystem.h}
    render/{RenderCache.h, RenderScheduler.h}
  dsp/src/... (one .cpp per header)
  tests/{support/Signals.*, analysis/, engine/, align/, model/, persist/, render/, plugin/, corpus/CorpusRunner.cpp}
  tools/spike/{main.cpp, listening/README.md, listening/FINDINGS.md}   (out/ ignored)
  plugin/editor/{PluginProcessor.*, DocumentController.*, PlaybackRenderer.*, EditorRenderer.*, EditorView.*,
                 ui/{Theme, TopBar, TrackHeaders, LaneView, Timeline, PianoRoll, NoteBlob, Inspector, Workspace}.*}
  plugin/live/PluginProcessor.*
  scripts/{build.sh, validate.sh, check_no_audio.sh, ci.sh}
  .github/workflows/ci.yml           (activated when a remote exists)
  docs/                              (moved from session folder)
```

---

## M0 — Engine Spike (pitch + timing)

### Task 1: Repository bootstrap and toolchain proof

**Files:** `CMakeLists.txt`, `cmake/Dependencies.cmake`, `dsp/CMakeLists.txt`, `tests/CMakeLists.txt`, `scripts/{build.sh,ci.sh,check_no_audio.sh}`, `.github/workflows/ci.yml`, `.gitignore`, `dsp/include/hvda/Version.h`, `tests/smoke_test.cpp`

**Interfaces:** Produces targets `hvda_dsp`, `hvda_tests`; options `HVDA_BUILD_PLUGIN`, `HVDA_BUILD_SPIKE`, `HVDA_SANITIZE={none,asan,tsan}`; `hvda::kVersionString`.

- [ ] **Step 1:** `git init`; submodules: `JUCE` (latest 8.0.x tag), `third_party/ARA_SDK` tag `releases/2.2.0` with `--recursive`; vendor dr_wav, signalsmith-stretch (+ LICENSEs); pluginval as a source submodule (no binary download).
- [ ] **Step 2:** `.gitignore`: `build*/`, `test-audio/`, `tests/corpus.local.json`, `tools/spike/out/`, `*.wav`, `*.mp3`, `*.aif*`. Install `check_no_audio.sh` as pre-commit hook.
- [ ] **Step 3: Failing test** `version_string_set`: `REQUIRE(std::string(hvda::kVersionString) == "0.1.0");` → `scripts/build.sh` FAILs.
- [ ] **Step 4:** Implement; `scripts/build.sh` → `100% tests passed`; `lipo -archs build/.../libhvda_dsp.a` prints `x86_64 arm64`.
- [ ] **Step 5: Toolchain proof (CLT only):** build ARA SDK `ARA_Examples/TestHost` and pluginval via CMake; record exact commands in README. If either fails with CLT only, stop and report (full Xcode decision goes to Harry).
- [ ] **Step 6:** `ci.yml`: macos-14 — Release universal + lipo check; Debug ASan/UBSan; native TSan; `check_no_audio.sh`.
- [ ] **Step 7:** Commit `chore: bootstrap HVDA repo, pinned deps, CLT toolchain proof`.

### Task 2: WAV I/O and synthetic signals

**Files:** `dsp/include/hvda/io/Wav.h`, `dsp/src/io/Wav.cpp`, `tests/support/Signals.*`, `tests/io/wav_test.cpp`

**Interfaces:** Produces `struct AudioBuffer { double sampleRate; int channels; std::vector<std::vector<float>> data; size_t frames() const; }`; `AudioBuffer readWav(path)` (throws `std::runtime_error`); `void writeWav(path, const AudioBuffer&, int bitDepth = 24)`; Signals: `sine(f,sec,sr,amp=0.5)`, `glide(f0,f1,sec,sr)`, `vibrato(f,depthCents,rateHz,sec,sr)`, `noiseBurst(sec,sr,amp,seed,highpassHz=0)`, `silence(sec,sr)`, `vowel(f0,{F1,F2,F3},sec,sr,jitterPct=0)`, `pulses(f0,sec,sr,ampPattern,jitterPct)` (fry / period-doubling), `harmonics(f0,from,to,sec,sr)` (missing fundamental), `concat(...)`, `withDcAndRumble(buf,dc,rumbleHz,rumbleDb)`.

- [ ] **Step 1: Failing test** `wav_roundtrip_24bit`: write `sine(440,1,48000)`, read back; max abs diff `< 2.0f / (1 << 23)`; channels and rate preserved.
- [ ] **Step 2–4:** FAIL → implement (dr_wav) → PASS. **Step 5:** Commit `feat(dsp): wav io and synthetic signals`.

### Task 3: Pitch tracker

**Files:** `dsp/include/hvda/analysis/PitchTrack.h`, `dsp/src/analysis/PitchTrack.cpp`, `tests/analysis/pitch_track_test.cpp`

**Interfaces:**
- `struct PitchFrame { int64_t samplePos; float hz; float confidence; bool voiced; };`
- `struct PitchTrackerConfig { float minHz = 40.f; float maxHz = 1400.f; int hopSamples = 0 /*0 → 5 ms*/; float voicingThreshold = 0.15f; int warmupHops = 40; };`
- `struct PitchTrack { double sampleRate; int hop; std::vector<PitchFrame> frames; float hzAt(int64_t) const; };`
- `PitchTrack trackPitch(const float* mono, size_t n, double sr, const PitchTrackerConfig& = {}, int64_t startSample = 0);` — requires `startSample % hop == 0` (global hop grid); reads `warmupHops` margin either side so sub-range results equal whole-file results.
- Approach: YIN CMND + parabolic interpolation + Viterbi with octave-jump penalty (pYIN-lite). Interface stays stable for the M2 neural tracker.

- [ ] **Step 1: Failing tests** (sr ∈ {44100, 48000, 96000}):
  - `tracker_vowel_accuracy`: `vowel(f,{700,1200,2600})`, f ∈ {82,110,220,440,880} → median cents error < 5; ≥ 95% voiced.
  - `tracker_octave_robust`: `vowel(110,…)` and `harmonics(150,2,8)` → gross pitch error (> 50 c) < 1%; zero ±1200 c frame jumps.
  - `tracker_period_doubling`: `pulses(200, amps {1.0,0.6})` → reports 200 Hz or confidence < 0.5; never confident 100 Hz.
  - `tracker_vibrato_follows`: `vibrato(330,50,5.5,2s)` → correlation with truth > 0.95.
  - `tracker_glide_monotonic`: ≥ 95% positive voiced deltas.
  - `tracker_noise_unvoiced`: ≥ 90% unvoiced. `tracker_silence_no_nan`: 5 s silence → all unvoiced, finite.
  - `tracker_level_independent` (#19): `vowel(220)` at −40 vs −6 dBFS → median error difference < 1 cent.
  - `tracker_dc_rumble`: `withDcAndRumble(vowel(220),0.2,25,-12)` → same accuracy bound.
  - `tracker_subrange_consistent`: frames from [10,12] s equal whole-file frames within [10.2,11.8] s.
- [ ] **Step 2–4:** FAIL → implement → PASS. **Step 5:** Commit `feat(dsp): pYIN-lite pitch tracker`.

### Task 4: Segment classifier

**Files:** `dsp/include/hvda/analysis/Segments.h`, `dsp/src/analysis/Segments.cpp`, `tests/analysis/segments_test.cpp`

**Interfaces:**
- `enum class SegmentClass : uint8_t { Silence, Breath, Unvoiced, Voiced, Creak };`
- `struct Segment { int64_t start, end; SegmentClass cls; float confidence; };`
- `std::vector<Segment> classifySegments(const float* mono, size_t n, double sr, const PitchTrack&, int64_t startSample = 0);`
- Voiced fricatives (periodic + HF noise) classify as `Voiced`. Creak (sub-60 Hz irregular pulses adjacent to voiced) is `Creak` and later shifted with its neighbour note's ratio. Thresholds are named constants; min segment 20 ms; hysteresis.

- [ ] **Step 1: Failing tests:**
  - `segments_basic_sequence`: `concat(silence(.3), vowel(220), noiseBurst(.15,amp .3,highpass 4000), vowel(220), silence(.3))` → `Silence, Voiced, Unvoiced, Voiced, Silence`; boundaries ±10 ms.
  - `segments_breath`: −45 dBFS broadband noise between vowels → `Breath`.
  - `segments_fry_in_note`: `vowel(220)` → `pulses(45, jitter 10%)` → `vowel(220)` → middle is `Creak` or `Voiced`, never `Unvoiced`.
  - `segments_voiced_fricative`: `vowel(150)` + `noiseBurst(highpass 4000)` mixed at −6 dB → `Voiced`.
  - `segments_subrange_only` (#16): sub-range call on a 600 s buffer reads ≤ range + 2·warmup hops samples (counted via instrumented reader).
- [ ] **Step 2–4:** FAIL → implement → PASS. **Step 5:** Commit `feat(dsp): segment classifier with creak and voiced fricatives`.

### Task 5: Pitch marks

**Files:** `dsp/include/hvda/analysis/PitchMarks.h`, `dsp/src/analysis/PitchMarks.cpp`, `tests/analysis/pitch_marks_test.cpp`

**Interfaces:** `struct PitchMarks { std::vector<int64_t> marks; };` `PitchMarks findPitchMarks(const float* mono, size_t n, double sr, const PitchTrack&, const std::vector<Segment>&);` — global, deterministic, cached with analysis (not serialized).

- [ ] **Step 1: Failing tests:** `pitchmarks_interval_consistency` (`vowel(150, jitter 1%)` → RMS(mark interval − true period) < 1% of period); `pitchmarks_glide_no_skip_or_double` (`glide(150,300)` → every interval within ±15% of local period); `pitchmarks_polarity_invariant` (inverted input → marks shift < 0.1 period or by a constant offset).
- [ ] **Step 2–4:** FAIL → implement → PASS. **Step 5:** Commit `feat(dsp): deterministic pitch marks`.

### Task 6: Grain engine with pitch and time maps

**Files:** `dsp/include/hvda/engine/{Maps.h,GrainEngine.h}`, `dsp/src/engine/GrainEngine.cpp`, `tests/engine/grain_engine_test.cpp`

**Interfaces:**
- `struct PitchMap { std::vector<std::pair<int64_t,float>> cents; float centsAt(int64_t) const; };` (piecewise-linear over source samples; empty = 0)
- `struct TimeMap { std::vector<std::pair<int64_t,int64_t>> srcToOut; int64_t outAt(int64_t src) const; int64_t srcAt(int64_t out) const; };` (monotonic; empty = identity)
- `class GrainEngine { public: explicit GrainEngine(double sr); void process(const AudioBuffer& in, const PitchMarks&, const std::vector<Segment>&, const PitchMap&, const TimeMap&, AudioBuffer& out, int64_t outStart, int64_t outEnd) const; };`
- Rules: TD-PSOLA in Voiced/Creak (Hann grains, 2 periods, window-sum normalisation, per-grain mean removal); Unvoiced/Breath/Silence copied and *moved* rigidly per TimeMap (never pitch-shifted, never stretched internally — stretch happens in voiced regions); a segment whose PitchMap is 0 everywhere and TimeMap identity is a bit-identical copy; 5 ms equal-power crossfades at class boundaries; stereo uses mid-derived marks, identical grains per channel; rendering any `[outStart,outEnd)` sub-range is bit-identical to the same samples of a whole render.

- [ ] **Step 1: Failing tests** (sr ∈ {44100,48000,96000}):
  - `grain_shift_accuracy`: `vowel(220)` at ±1, ±3, ±5, ±7 st → median within ±5 c of target.
  - `grain_zero_map_bit_identical` and `grain_1cent_transparent` (log-spectral distance < 0.5 dB).
  - `grain_unvoiced_untouched` (#1): Task 4 basic sequence, +700 c → Unvoiced samples (minus crossfades) bit-identical.
  - `grain_amplitude_flat`: `vowel(200)` at −12,−7,−5,+5,+7,+12 st → 10 ms RMS ripple within ±1 dB.
  - `grain_dc_rumble`: DC 0.1 + 25 Hz, +3 st → energy < 60 Hz within 1 dB of input.
  - `grain_no_clicks`: energy > 2 kHz in 2 ms windows at each boundary ≤ +3 dB vs surrounding 20 ms.
  - `grain_stereo_identical`: L == R → out L == R exactly; R = 0.5·L → out R == 0.5·out L ± 1e-6.
  - `grain_identity_timemap_length`; `grain_stretch_1_25_pitch_unchanged` (±5 c, output length 1.25× ± 1 period); `grain_consonant_moved_rigidly` (stretch 1.25 → Unvoiced burst bit-identical, shifted by mapped offset).
  - `grain_subrange_equals_whole`.
- [ ] **Step 2–4:** FAIL → implement → PASS. **Step 5:** Commit `feat(engine): PSOLA grain engine with pitch and time maps`.

### Task 7: Formant correction

**Files:** `dsp/include/hvda/engine/Formant.h`, `dsp/src/engine/Formant.cpp`, `tests/engine/formant_test.cpp`

**Interfaces:** `class FormantCorrector { public: FormantCorrector(double sr, int fftSize = 2048); void apply(const AudioBuffer& original, AudioBuffer& shifted, const PitchTrack&, const PitchMap& shift, const std::vector<Segment>&, const PitchMap& formantSemis) const; };` — cepstral true envelope; original order from f0, shifted order from ratio·f0; voiced/creak only. (PSOLA largely preserves formants; this corrects residual drift at large shifts and implements intentional formant moves.)

- [ ] **Step 1: Failing tests:**
  - `formant_preserved_after_shift`: `vowel(200,{700,1200,2600})` +7 st via GrainEngine + corrector → F1/F2 by LPC (order 2 + sr/1000, averaged over steady vowel) within 5%. Control: plain resampling +7 st deviates > 10% (proves the measurement has teeth).
  - `formant_intentional_shift`: formantSemis +2 → F1/F2 × 2^(2/12) ± 5%.
  - `formant_unvoiced_untouched`.
- [ ] **Step 2–4:** FAIL → implement → PASS. **Step 5:** Commit `feat(engine): true-envelope formant correction`.

### Task 8: Alignment spike (M0b)

**Files:** `dsp/include/hvda/align/DtwSpike.h`, `dsp/src/align/DtwSpike.cpp`, `tests/align/dtw_spike_test.cpp`

**Interfaces:** `struct AlignParams { int toleranceMs = 25; std::vector<std::pair<int64_t,int64_t>> hardAnchors; };` `TimeMap alignDub(const AudioBuffer& guide, const AudioBuffer& dub, const std::vector<Segment>& guideSeg, const std::vector<Segment>& dubSeg, const AlignParams&);` — DTW on per-10 ms features (MFCC-13 + voicing + onset strength + log-f0), Sakoe-Chiba band = tolerance, hard anchors at phrase onsets; warping confined to voiced segments (consonants rigid). Spike quality, not product API.

- [ ] **Step 1: Failing tests:** `dtw_recovers_known_warp` (dub = guide time-warped by a known smooth curve ±40 ms → recovered map error < 5 ms at onsets); `dtw_respects_tolerance` (offset 60 ms with tolerance 25 → map never moves > 25 ms); `dtw_hard_anchor_exact`; `dtw_consonant_rigid` (unvoiced burst duration unchanged).
- [ ] **Step 2–4:** FAIL → implement → PASS. **Step 5:** Commit `feat(align): constrained DTW spike`.

### Task 9 (M0 gate): Spike CLI, corpus error log, blind listening

**Files:** `tools/spike/main.cpp`, `tools/spike/CMakeLists.txt`, `tools/spike/listening/{README.md,FINDINGS.md}`, `tests/corpus/CorpusRunner.cpp`

**Interfaces:** `hvda_spike pitch --in x.wav --mode {shift --semitones N | correct --strength 0..1} --out-dir tools/spike/out/<id>/` writes `A_hvda.wav`, `B_signalsmith.wav` (formant compensation on), `C_original.wav`, `segments.csv`, `pitch.csv`, `metrics.json`; `hvda_spike align --guide g.wav --dub d.wav --tolerance-ms 25 --out-dir …` writes `aligned.wav`, `timemap.csv`; `--blind` writes randomized loudness-matched (±0.5 LU) `X1/X2.wav` + hidden `key.json`.
- `correct` mode: crude notes = voiced runs split at stable-pitch changes; move each note's pitch centre to nearest semitone by `strength`, keep drift/vibrato (the edit Harry actually makes: 20–80 cents).
- Sibilant metric (defined now): 4–12 kHz log-spectral distance between output and original over Unvoiced segments < 1 dB (lossless sources only).

- [ ] **Step 1: Failing test** `spike_cli_outputs`: on synthetic input, both subcommands produce all files, equal lengths (pitch), `metrics.json` has `sibilant_lsd_db`.
- [ ] **Step 2–4:** FAIL → implement → PASS.
- [ ] **Step 5: Phrase set (fixed before listening):** ≥ 7 lossless VOID phrases (Harry rap from `homecoming`/`cominofage`, Wil R&B `TRACKING`, sonny `vox 1`, one stacked double from `go to work`), plus Looperman #9 and the dry halves of #5/#6 verified by Harry's ear; 12–15 phrases total; anonymised IDs in `corpus.local.json`.
- [ ] **Step 6: Corpus error log:** run tracker on 3 VOID rap takes; log octave-error and voicing-error rates against a reference (Harry-marked spots, or an offline neural tracker run outside the product if licence permits) → `FINDINGS.md`, so tracker faults are separated from shifter faults.
- [ ] **Step 7: Anchors:** Harry renders the same `correct` edits in **Logic Flex Pitch** and, if available, **Melodyne**; same for alignment with **Flex Time / VocAlign** where available.
- [ ] **Step 8: Listening (Harry + any extra listeners):** each pair heard solo and over the beat; record preference + "consonant damage y/n" in ignored `out/results.csv`. Conditions: `correct` (primary), ±3/±5/±7 st (stress), alignment ("go to work" MAIN vs DUBS and vox 2).
- [ ] **Step 9: Gate criteria** (written in `FINDINGS.md` with counts):
  - Pitch: HVDA preferred-or-tied vs **Flex Pitch ≥ 70%**; vs **Melodyne ≥ 40%** (raw engine, no editor finesse yet); vs Signalsmith ≥ 70%; no consonant damage reported at `correct` or ±3 st; sibilant metric pass.
  - Align: HVDA preferred-or-tied vs Flex Time/VocAlign ≥ 50%; no audible consonant smearing.
- [ ] **Step 10:** Commit `feat(spike): M0 CLI, metrics and findings` (no audio, no client names).
- [ ] **GATE:** Go → M1. Pitch no-go → amend Task 6 to a spectral-envelope phase vocoder (Signalsmith core + FormantCorrector), same interfaces/tests. Align no-go → M3 plan revisits features/constraints before any UI work on Align.

---

## M1 — Foundation (ends with an audible edit)

### Task 10: Edit model and document model

**Files:** `dsp/include/hvda/model/{Edit.h,DocumentModel.h}`, `dsp/src/model/*.cpp`, `tests/model/{edit_test.cpp,document_model_test.cpp}`

**Interfaces:**
- `struct SampleRange { int64_t start, end; };`
- `struct NoteEdit { SampleRange anchor; float pitchCents = 0, drift = 1, modulation = 1, formantSemis = 0, gainDb = 0; int64_t timeOffset = 0; };` — identity = `anchor`; re-analysis re-binds edits to the note overlapping ≥ 50% of the anchor; unbound edits are kept and flagged, never dropped.
- `enum class OpType : uint8_t { SetNote, SplitNote, MergeNotes, SetTransition, AlignOffset /*reserved for M3 dub offsets*/ };`
- `struct EditOp { uint64_t seq; OpType type; SampleRange range; std::vector<uint8_t> payload; };` (payload schema per OpType, versioned)
- `class EditList { uint64_t append(EditOp); bool undo(); bool redo(); const std::vector<EditOp>& ops() const; uint64_t revision() const; std::vector<EditOp> diffSince(uint64_t) const; };`
- `struct ModificationState { std::string modPersistentId, sourcePersistentId, sharedGroupId; EditList edits; };` — copies created from a clone join the source's `sharedGroupId` ("take edits"); `makeUnique()` gives a fresh group with copied edits.
- `class DocumentModel { public: void onModificationCreated(id, sourceId, std::optional<id> cloneOf); void onModificationDestroyed(id); EditList& editsFor(id); void makeUnique(id); uint64_t revision() const; SessionState snapshot() const; void restore(const SessionState&, const IdRemap&); };` — framework-free; the ARA controller is a thin adapter over it.

- [ ] **Step 1: Failing tests:** `editlist_undo_redo`, `editlist_diff_since`, `editlist_redo_cleared_on_append`, `edit_rebinds_after_reanalysis` (shift note boundaries by 30 ms → edit still applies), `edit_unbound_kept_flagged`, `docmodel_clone_shares_until_unique`, `docmodel_recomp_keeps_edits` (destroy and recreate regions over same modification → edits intact), `docmodel_restore_remaps_ids`, `docmodel_partial_restore_filter`.
- [ ] **Step 2–4:** FAIL → implement → PASS. **Step 5:** Commit `feat(model): range-anchored edits and modification-level document model`.

### Task 11: State codec

**Files:** `dsp/include/hvda/persist/StateCodec.h`, `dsp/src/persist/StateCodec.cpp`, `tests/persist/state_codec_test.cpp`

**Interfaces:** `struct SessionState { uint32_t schemaVersion; uint64_t revision; std::array<uint8_t,16> sessionKey; std::vector<ModificationState> modifications; std::vector<std::pair<std::string,std::array<uint8_t,32>>> sourceHashes; std::vector<uint8_t> sessionBlob; };` `std::vector<uint8_t> encode(const SessionState&);` `enum class DecodeStatus { Ok, Migrated, ChecksumMismatch, FutureVersion, Truncated };` `struct DecodeResult { DecodeStatus status; std::optional<SessionState> state; };` `DecodeResult decode(std::span<const uint8_t>) noexcept;` `constexpr uint32_t kSchemaVersion = 1;` Format: magic `HVDA`, schema u32, length u64, payload, xxHash64 trailer.

- [ ] **Step 1: Failing tests:** `codec_roundtrip`, `codec_checksum_mismatch_detected`, `codec_truncated_every_prefix`, `codec_future_version_refused`, `codec_v0_migrates` (hand-built fixture), `codec_fuzz_10k` (random mutations never crash, never return Ok with wrong content).
- [ ] **Step 2–4:** FAIL → implement → PASS. **Step 5:** Commit `feat(persist): versioned checksummed codec with revision`.

### Task 12: Crash-durable session mirror

**Files:** `dsp/include/hvda/persist/{SessionMirror.h,FileSystem.h}`, `dsp/src/persist/*.cpp`, `tests/persist/session_mirror_test.cpp`

**Interfaces:**
- `class FileSystem { public: virtual ~FileSystem() = default; virtual void writeFile(path, std::span<const uint8_t>) = 0; virtual void fsyncFile(path) = 0; virtual void rename(path, path) = 0; virtual void fsyncDir(path) = 0; virtual std::optional<std::vector<uint8_t>> read(path) = 0; };` (real + fault-injecting fake)
- `class SessionMirror { public: SessionMirror(path root, FileSystem&, const Clock&, std::chrono::milliseconds debounce = 250ms); void noteChanged(const SessionState&); void flushNow(); std::optional<SessionState> recover(std::array<uint8_t,16> sessionKey) const; std::optional<uint64_t> latestRevision(key) const; };`
- Session key = hash of sorted source persistent IDs + content hashes (stable when host blob is missing). Write order: temp write → fsync(file) → rename → fsync(dir). Keep 3 generations. Default root `~/Library/Application Support/HVDA/Sessions/<key>/`; tests always use a temp dir.

- [ ] **Step 1: Failing tests:** `mirror_debounces_writes`, `mirror_flush_now`, `mirror_fsync_before_rename` (call log order), `mirror_crash_between_write_and_rename` (fault seam → previous generation recoverable), `mirror_sigkill_window` (child process: N edits, SIGKILL; parent recovers every edit older than debounce), `mirror_recover_latest_valid`, `mirror_saveas_sessions_isolated`, `mirror_tests_use_tempdir` (default root untouched).
- [ ] **Step 2–4:** FAIL → implement → PASS. **Step 5:** Commit `feat(persist): crash-durable session mirror`.

### Task 13: Render cache and scheduler

**Files:** `dsp/include/hvda/render/{RenderCache.h,RenderScheduler.h}`, `dsp/src/render/*.cpp`, `tests/render/render_cache_test.cpp`

**Interfaces:**
- `struct RenderRegion { std::string modId; int64_t start, end; uint64_t editRev, upstreamRev; };` (`upstreamRev` = guide revision, for M3 live-linking)
- `class RenderCache { public: void read(int64_t modificationPos, float* const* out, int ch, int n) const noexcept; bool isPending(int64_t s, int64_t e) const noexcept; uint64_t renderedRev(int64_t s, int64_t e) const noexcept; };` — serves the **last good render** while re-rendering; original only where no render ever existed.
- `class RenderScheduler { public: RenderScheduler(RenderCache&, int workers); void invalidate(RenderRegion); void setPriorityWindow(int64_t, int64_t); bool waitFor(int64_t s, int64_t e, std::chrono::milliseconds timeout); void cancelAll(); };`
- Render units snap to Voiced/Creak segment bounds + 50 ms using cached global marks → sub-range renders bit-identical to whole renders.

- [ ] **Step 1: Failing tests:** `render_passthrough_bit_identical`, `render_pending_plays_last_good` (edit→render→edit→read returns first render), `render_matches_offline` (GrainEngine + FormantCorrector, workers ∈ {1,4,8}, bit-identical), `render_subrange_equals_whole`, `render_block_size_invariant` (16/33/4096), `render_cancel_safe` (TSan), `render_read_no_alloc` (allocation hook = 0).
- [ ] **Step 2–4:** FAIL → implement → PASS under ASan and TSan configs. **Step 5:** Commit `feat(render): last-good render cache with deterministic sub-range renders`.

### Task 14: HVDA Editor ARA plugin + HVDA Live stub

**Files:** `plugin/CMakeLists.txt`, `plugin/editor/{PluginProcessor,DocumentController,PlaybackRenderer,EditorRenderer,EditorView}.*`, `plugin/live/PluginProcessor.*`, `scripts/validate.sh`, `tests/plugin/arahost_roundtrip.sh`

**Interfaces:**
- CMake: `juce_set_ara_sdk_path(third_party/ARA_SDK)` before `juce_add_plugin`; `IS_ARA_EFFECT TRUE`; IDs/buses/ARA flags per Global Constraints; post-build ad-hoc `codesign --force --sign -`.
- `PluginProcessor` uses `juce::AudioProcessorARAExtension` and `processBlockForARA`; non-ARA path is pass-through and does nothing when not playing (survives pluginval random runs).
- `HvdaDocumentController : juce::ARADocumentControllerSpecialisation`, factory via `juce::createARAFactory<HvdaDocumentController>()`. Adapter over `DocumentModel`: `doCreateAudioModification(…, cloneOf)` → `onModificationCreated`; store/restore honour the archive filters and remap IDs via archive IDs; `isAudioModificationPreservingAudioSourceSignal()` true when no edits; content hashes computed on a worker after `willEnableAudioSourceSamplesAccess(…, true)`, never during restore. On restore: decode non-Ok **or** mirror revision > blob revision **or** hash mismatch → keep edits, flag, `recoveryAvailable = true` (never drop). Store never depends on an editor.
- `PlaybackRenderer : juce::ARAPlaybackRenderer`: playback region → modification → `RenderCache`, handling region offsets and source rate ≠ host rate; in `isNonRealtime()` it calls `RenderScheduler::waitFor` before reading. Latency 0. Handles withdrawn sample access.
- `EditorRenderer : juce::ARAEditorRenderer` (audition hook for A/B).
- Debug flag `HVDA_DEBUG_CORRUPT_NEXT_STORE` for host testing.

- [ ] **Step 1: Failing check:** `scripts/validate.sh` → pluginval (strictness 5) on both VST3s, `killall -9 AudioComponentRegistrar; auval -a; auval -v aufx Hved Hvda` and `aufx Hvlv Hvda`, Steinberg `validator` on both VST3s, and `arahost_roundtrip.sh` (ARA TestHost: load a WAV, create modifications, make an edit through a debug hook, store, restore, compare) → FAIL.
- [ ] **Step 2:** Implement.
- [ ] **Step 3:** `validate.sh` → all pass.
- [ ] **Step 4: Failing tests** (`tests/plugin`, controller over `DocumentModel` + TestHost): `doc_controller_store_without_editor`, `doc_controller_older_blob_offers_mirror` (blob rev 5, mirror rev 9 → `recoveryAvailable`), `doc_controller_hash_mismatch_never_drops`, `doc_controller_store_during_edits_tsan` (4 edit threads, 1,000 stores; every blob decodes; revision monotonic), `doc_controller_store_20_tracks_under_load` (p99 < 50 ms, local perf run), `playback_renderer_null_no_edits` (non-zero region offset → bit-identical, latency 0), `playback_renderer_offline_waits_for_pending`, `playback_renderer_rate_mismatch` (44.1 source in 48 host), `doc_controller_source_changed_rerequests` (#30).
- [ ] **Step 5–6:** implement → PASS. **Step 7:** Commit `feat(plugin): HVDA Editor ARA plugin and HVDA Live stub`.

### Task 15: Workspace with Stack lanes and Pitch piano roll

**Files:** `plugin/editor/ui/{Theme,TopBar,TrackHeaders,LaneView,Timeline,PianoRoll,NoteBlob,Inspector,Workspace}.*`, `tests/plugin/workspace_test.cpp`

**Interfaces:**
- `class Workspace : juce::Component { enum class Mode { Stack, Pitch }; void setMode(Mode); void focusTrack(TrackId); };` shared `TimelineState { int64_t viewStart, viewEnd, cursor; }` across modes.
- **Only controls that work** (spec anti-goal: no fake features): mode tabs (Stack, Pitch), undo/redo, A/B (original vs processed via `EditorRenderer`), status, settings; track headers with name, S/M, colour. Preset, Guide/Dub, T/P/Tr readouts, confidence strip and Align tab arrive with their features (M2–M4).
- Stack (VocAlign 7 reference): colour lanes with waveform, lane expands to **Original / Output**, edited regions overlaid.
- Pitch (Melodyne reference): double-click a track → piano roll for that track, siblings ghosted; pitch scale on the left; **note blobs** (thickness = level, pitch curve through each blob) from Tasks 3–4 crude notes.
- Original visual identity in `Theme` (dark studio palette, custom typeface); resizable 1100×700 → 4K.

- [ ] **Step 1: Failing tests:** `workspace_mode_switch_preserves_timeline`; `workspace_zoom_anchored_to_cursor` (`zoom(2.0)` keeps cursor x ± 1 px) (#34); `pianoroll_blob_geometry` (blob y = pitch centre, height ∝ RMS).
- [ ] **Step 2–4:** FAIL → implement → PASS.
- [ ] **Step 5: Perf (local):** Pitch view, 5-min take, blobs + curves at 4K, scroll/zoom 10 s → frame time p95 < 16.7 ms; Stack view 8 lanes same bound.
- [ ] **Step 6:** Commit `feat(ui): workspace with stack lanes and pitch piano roll`.

### Task 16: End-to-end note edit (the M1 demo)

**Files:** `plugin/editor/ui/NoteBlob.*` (hot zone), `plugin/editor/DocumentController.*`, `tests/plugin/e2e_note_edit_test.cpp`

**Interfaces:** Body-drag hot zone on a blob = pitch (snaps to semitone with Alt for free; `NoteEdit.pitchCents`), committed via `DocumentModel` → `EditList` → `SessionMirror::noteChanged` → `RenderScheduler::invalidate`; playback via `RenderCache`.

- [ ] **Step 1: Failing test** `e2e_drag_note_renders`: TestHost with a synthetic vowel phrase; programmatic drag +100 c on note 2 → after `waitFor`, rendered note 2 median pitch +100 ± 5 c; notes 1/3 bit-identical; store → restore → same render; recreate playback regions (re-comp) → edit still applied.
- [ ] **Step 2–4:** FAIL → implement → PASS.
- [ ] **Step 5:** In Logic: drag a note on a VOID vocal, A/B, bounce; bounce equals playback (null test vs a second bounce).
- [ ] **Step 6:** Commit `feat: end-to-end note drag with transparent render`.

### Task 17: Host matrix and M1 report

**Files:** `docs/testing/host-matrix.md`, `docs/milestones/M1-report.md`

- [ ] **Step 1:** Run in **Logic (native and Rosetta)** and **Reaper** (bump `VERSION` per build or Reset & Rescan in Logic): insert on 3 vocal tracks; Stack lanes show regions; drag a note; save → quit → reopen identical; Save As identical; close editor then save identical; **re-comp** (Logic Quick Swipe / Reaper takes) → edits follow takes; **copy-paste chorus** shares edits until **Make Unique**; change tempo map → edits stay attached to the source audio (regions may move with tempo; edit-to-audio relationship unchanged); `HVDA_DEBUG_CORRUPT_NEXT_STORE` → recovery banner; delete mirror → host blob restores; offline bounce right after an edit contains the edit; null bounce with no edits == source; measure Reaper per-undo-point store cost.
- [ ] **Step 2:** `scripts/build.sh && scripts/validate.sh && scripts/check_no_audio.sh` → all green; outputs recorded.
- [ ] **Step 3:** `M1-report.md` in spec §9 format: implemented / works / incomplete / build results / test results / known limitations / next steps.
- [ ] **Step 4:** Commit `docs: M1 report and host matrix`.
