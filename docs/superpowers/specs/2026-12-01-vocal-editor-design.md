# Harry Vocal Destruction Agency (HVDA) — Product & Technical Design

*Product name: **Harry Vocal Destruction Agency** (short form **HVDA**) — decided by Harry 2026-12-01; trademark/plugin-name check pending. Plugin entries: **HVDA Editor** and **HVDA Live**. Date: 2026-12-01.*

*Status: **Approved by Harry, 2026-12-01.***
*Companion: [competitive research](../../research/2026-11-30-competitive-research.md) — requirement numbers `#N` below refer to its tables.*

---

## 1. Intent

Build a premium ($199–399) vocal production plugin for working engineers, producers and serious home-studio musicians that replaces opening Melodyne, VocAlign/Revoice and Auto-Tune separately.

**Why it should exist** (from research, in users' own terms): people trade Melodyne's sound for Flex Pitch's convenience and stability, or the reverse. Pros distrust ARA because edits get lost, comps break and saves stall; they work around tools by "process everything, then comp back"; and transparent tuning is slow, so vocals end up over-tuned. Synchro Arts now links pitch and timing across VocAlign 7 + RePitch 2 — but as two products, two ARA slots, $399.

**Product thesis:** *Melodyne-grade sound with Flex Pitch-grade speed and stability — pitch and timing edited together across a whole vocal stack, in one plugin and one ARA slot — where the natural result is the fast result.* Later, a one-screen character chain takes the same vocal from invisible correction to a finished, bold production.

## 2. Goals, non-goals, anti-goals

**Goals (v1)**
1. Pitch editor with note-level depth: pitch center, drift, modulation/vibrato, transitions, formant, gain, timing — on a note model of attack / body / release (#12–14).
2. Guide/dub alignment of timing and pitch across many tracks, with tolerance in ms, sync points as hard anchors, protected regions, phrase anchoring, controlled de-alignment (#4, 5, 21, 27, 28).
3. Stack view: every vocal track in one place, groups, guide assignment once, batch/group actions (#6, 7).
4. Comp lanes (original vs processed per phrase/note) and a confidence map telling the user where to listen (#25, 26).
5. Reliability as a feature: edits never lost, comp-safe, no save stalls, sample-locked (#2, 15–17, 39–41).
6. Natural by default: unvoiced sounds and breaths never pitch-shifted; "fix only what's off" (#1, 24).
7. Works in every major DAW: ARA 2 where available, capture and external-file workflows elsewhere (#29, 30, 44).

**Later goals (v1.x / v2, designed for now, built later):** Live Tune (real-time), Double, Harmony, Character Chain (MWA-style reorderable faders), polyphonic editing (research track only).

**Non-goals for v1**
- Polyphonic (chord) editing — research-grade; a weak version would damage the brand.
- AAX/Pro Tools in the *first* beta (needs Avid SDK + PACE signing) — planned for v1.0 release, not M1.
- Windows for v1 (decided: macOS first).
- Cloud features, accounts, subscriptions.

**Anti-goals — failure even if it "works"**
- Any path where a user loses edits without a visible warning and recovery.
- Preview that sounds different from the render (#3).
- Consonant/sibilant damage at default settings.
- A UI that looks like a stock JUCE plugin or a copy of a competitor.
- Fake features: if something isn't at professional quality, it's hidden, not shipped.
- Licensing that can lock a paying user out (#8).

### 2.1 Bar to beat (Harry, 2026-12-02): surpass VocAlign 7 Pro on every axis, with Melodyne-depth pitch editing

HVDA must beat VocAlign 7 Pro (+ RePitch 2 where Synchro Arts links them) on **every** aspect below, and match or beat Melodyne's note editor on its core functions. Each row becomes a measurable acceptance test in the milestone that owns it; a row we can't beat is reported plainly, never hidden.

| Axis | VocAlign 7 Pro baseline | HVDA must |
|---|---|---|
| Timing alignment accuracy | SmartAlign, tightness, Sync Points | Lower onset/offset error vs guide on the corpus (ms, per phrase), incl. consonants and breaths; sync points and tightness equivalents |
| Pitch alignment / transfer | Pitch align to guide, SmartPitch (harmonies only where needed), Transpose | Note-aware pitch follow (per note, keeps the dub's own vibrato/scoops unless asked), harmony-safe, transpose — in the same edit as timing |
| Audio quality of aligned/tuned result | Industry-standard, artifacts at hard stretch | No robotic/phasey tone, no stutters, consonants/breaths untouched (#1), blind A/B ≥ VocAlign on the corpus |
| Formant | Individual or global formant ("vocal width") | Per-note and global formant, natural by default |
| Stack workflow | Multi-track workspace, flexible guide/dub, per track/clip control | Same, plus group actions, comp lanes, confidence map, auto re-align when guide edits change |
| Plugin footprint | Two products, two ARA slots ($399 bundle) | One plugin, one ARA slot |
| Ease of use | ARA, little setup | No-record rule (§6.5): insert and go; fewer clicks than VocAlign for a lead + 3 doubles |
| Protected areas / control | Protected Areas, per-region settings | Protected regions + per-note locks |
| Reliability / recall | Reported ARA dropouts in Pro Tools | Crash-durable recall, checksummed sessions, no dropouts in host matrix |
| Speed | Analysis on transfer | Background analysis, notes visible within seconds per region |
| Price / licensing | $399 bundle | $199–399 one product, no subscription gate |

**Melodyne functions that are first-class in HVDA's Pitch mode** (parity or better): note blobs with pitch drift, pitch centre / pitch modulation (vibrato) / pitch drift tools, note separation and joining, timing/stretch per note, amplitude per note, formant per note, sibilant/breath handling, scale/key snap and correction macro, multi-track note view, undo history. Quality bar: blind A/B ≥ Melodyne on corrected phrases.

## 3. Constraints

- **Toolchain (matches the user's existing plugins):** JUCE 8 + CMake, C++17/20, framework-free DSP core in its own static library with offline tests, universal binary (arm64 + x86_64), macOS 11+ deployment target, hidden symbol visibility (as in Shrimptech's CMakeLists).
- **Machine:** Command Line Tools only (no full Xcode). AU + VST3 build fine with CMake/Ninja; notarization/codesign need an Apple Developer ID (Q4). AAX needs Avid SDK + PACE (Q4).
- **ARA:** ARA SDK 2.x from Celemony (free, separate download), pinned to the version JUCE 8 documents; `IS_ARA_EFFECT TRUE`. ARA applies to VST3 and AU (and AAX in Pro Tools).
- **Host realities:** ARA 2 in Logic, Pro Tools, Cubase/Nuendo, Studio One, Reaper; Ableton Live 13 announced ARA 2 (Nov 2026, scope to verify); FL Studio unconfirmed. Pro Tools allows one ARA plugin per track.
- **Licences of dependencies must allow closed-source sale:** Signalsmith Stretch (MIT) yes; Rubber Band (GPL) only with paid licence — avoid; neural model weights must have permissive licences (verify per model).
- **Audio thread rules:** no allocation, locks, I/O or logging on the audio thread; it reads pre-rendered buffers only.

## 4. Approaches considered

| | Approach | Trade-off | Decision |
|---|---|---|---|
| **A** | **Editor first:** Pitch + Align on a shared Stack (ARA + capture), then Live Tune / Double / Harmony / Chain | Hardest, most distinctive part first; longest time to something sellable | **Chosen by the user** |
| B | Real-time first: Live Tune + Chain + Double + Harmony as standard inserts | Sellable sooner, works in every DAW; enters the most crowded segment; the hard editor work still has to happen | Rejected |
| C | All six modes at once, shallow | Fastest screenshots | Rejected — produces the "impressive prototype that falls apart" the brief forbids |

Within A, the DSP engine was chosen per task rather than one algorithm for everything (section 7).

## 5. User experience

### 5.1 UI design basis (user-specified)

Three references define layout and interaction; the visual identity is our own (palette, typography, iconography, waveform and note rendering are original — no copied assets or pixel-for-pixel layouts).

| Reference | What we take |
|---|---|
| **VocAlign 7 multitrack view** | Stack layout: left **track header column** (name, Capture, Solo/Mute, Guide/Dub assignment, compact Time / Pitch / Transpose values, "More"); horizontally stacked **colour-coded waveform lanes** sharing one timeline; each lane can expand to show **Original and Output**; processed regions shown as **labelled overlays** on the lane (e.g. "PITCH + TIMING"); top bar with **preset selector, Capture, undo/redo, status, bypass, settings**; slim **right icon rail** for switching panels; overview/scroll bar across the top of the timeline. |
| **VocAlign Pro single view** | Align editing: **Guide / Dub / Output** lanes on the left; **pitch curves overlaid on waveforms** in the main area; **right inspector** with **Match Timing** and **Match Pitch** sections — Loose↔Tight knobs, *Max Difference in ms* (timing) and % (pitch), alignment rule, max shift, target mode, smart-pitch rule, algorithm, transpose; bottom **mini-map** of guide vs dub waveforms. |
| **Melodyne note editor** | Pitch editing: **piano-roll** with pitch scale/keyboard on the left, bar ruler on top, **note blobs** whose thickness shows amplitude, pitch curve through each blob; compact top toolbar; global Pitch / Formant / Volume macro knobs at top right. |

**How they combine into one workspace**

```
┌ Top bar: [logo] [Mode tabs: Stack · Pitch · Align · (Live · Double · Harmony · Chain later)] [Preset ▾] [Capture] [⟲ ⟳] [A/B] [status ●] [⚙] ┐
├───────────┬──────────────────────────────────────────────────────────┬─────────────┬─┤
│ Track      │ Overview / scroll bar (whole song, selection)            │ Inspector    │R│
│ headers    ├──────────────────────────────────────────────────────────┤ (context:    │a│
│ name  S M  │                                                          │  Match Timing│i│
│ Guide/Dub  │   STACK: colour lanes, region overlays                    │  Match Pitch │l│
│ T  P  Tr   │   PITCH: piano-roll + blobs for focused track,            │  Note props  │ │
│ ⋯          │          other tracks ghosted behind                      │  Comp lanes) │ │
│            │   ALIGN: guide/dub/output with pitch curves               │              │ │
├───────────┴──────────────────────────────────────────────────────────┴─────────────┴─┤
│ Bottom: mini-map · confidence strip · zoom · phrase ◀ ▶                                 │
└─────────────────────────────────────────────────────────────────────────────────────────┘
```

- **One timeline, one selection, one zoom shared by all modes** — switching mode never loses place (brief: "move between sections without losing context").
- Stack is the home view; double-click a track → Pitch view focused on it with siblings ghosted; select a dub → Align view.
- Inspector is contextual and collapsible; right rail toggles inspector panels (history, presets, comp lanes, settings).

### 5.2 Interaction decisions (from research)

- **On-note hot zones, no tool modes** (#42): body drag = pitch, top edge = modulation/vibrato, centre line = drift, ends = transition/timing, Alt-drag = formant, side handle = gain. Every action also on a remappable key; Logic / Pro Tools / Cubase key presets (#23, 34).
- **Phrase focus**: one key zooms and loops the current phrase; ◀ ▶ moves phrase by phrase; Tab = next note (#34).
- **Zoom anchored to cursor/selection**, minimap always visible (#34). View follows host playhead (follow mode toggle) (#35, R5).
- **"Fix only what's off"**: one Naturalness control = cents threshold + pull-toward % + retained micro-variation (#24, 12).
- **Comp lanes**: per track, Original / Processed (and later alternative passes); click a phrase or note to choose; crossfaded switches (#25).
- **Confidence strip**: under the timeline and as tints on notes/regions where tracking or alignment is uncertain; ◀ ▶ jumps between flags (#26).
- **Edit list** with timestamps, per-edit bypass, export corrected/uncorrected bounces (#38).
- Undo/redo global; per-track history visible in the rail.
- Alignment tightness expressed as a **tolerance window in ms** (default ~25 ms) plus pitch %, matching how pros already work (#28).

## 6. Architecture

```
┌──────────────────────────── Plugin (JUCE 8) ───────────────────────────────┐
│ Host layer:  ARA DocumentController · PlaybackRenderer · EditorRenderer      │
│              Capture mode (non-ARA) · External-file mode                     │
│ UI layer:    Workspace · Timeline · Lanes · NoteEditor · Inspector · Rail    │
│ App layer:   Session (tracks, groups, guide/dub graph) · Commands/Undo       │
│              Persistence (edit store, autosave, recovery)                     │
│ Engine:      Analysis scheduler · Render scheduler · Render cache            │
└────────────────────────────────────────────────────────────────────────────┘
┌──────────────── tandem_dsp (framework-free static lib, unit-tested) ─────────┐
│ analysis/  pitch tracker · voicing & segment classifier · onset/phrase       │
│ model/     Note (attack/body/release, transitions) · EditList · CompLanes    │
│ pitch/     PSOLA voiced shifter · spectral-envelope formant · unvoiced pass  │
│ time/      constrained DTW aligner · stretch (PSOLA domain + Signalsmith)    │
│ render/    segment renderer, crossfades, deterministic offline render        │
└────────────────────────────────────────────────────────────────────────────┘
```

### 6.1 Data model

- **AudioSource** — identified by content hash + ARA persistent ID; owns no edits.
- **Analysis** (per source, rebuildable, *never serialized into the host blob* — #15): pitch track with confidence, voicing/segment classes (voiced / unvoiced / breath / silence), notes, onsets, phrases. Cached on disk keyed by source hash; recomputed lazily, only for regions used (#16).
- **EditList** (per source, serialized): ordered, versioned operations on notes and segments, all positioned in **source-sample time** (#17, 39). Small; diff-saved.
- **Track** — references playback regions → sources; holds comp lane choices, gain, colour, group, guide/dub role and per-track align settings.
- **AlignLink** — dub → guide (**live-linked, decided by Harry**: guide pitch/timing edits propagate to aligned dubs automatically; a dub's own hand edits are stored as offsets on top of the aligned result and survive re-alignment; the session keeps a dependency graph and the render scheduler cascades guide → dub work, visible region first), with tolerance, sync points (hard constraints), protected regions, humanize/loosen amount.
- Because edits live on sources, **re-comping in the host re-reveals each take's own edits** instead of losing them (#39).

### 6.2 Persistence & reliability (#2, 15, 40, 41)

- Host blob = small versioned header + EditLists + session; checksummed; schema-versioned with forward migration.
- **Every edit is committed immediately** to in-memory state and debounced to a local mirror (`~/Library/Application Support/HVDA/Sessions/<hash>/`) — so host save never depends on the editor window being open, and a missing/corrupt host blob is recoverable.
- On load mismatch (blob missing, older, hash differs): show a non-modal banner offering recovery from the mirror; **never silently drop edits**.
- Saves must cost < 50 ms on the host thread for 20 edited tracks (heavy data is analysis cache, which isn't saved).

### 6.3 Threads and rendering (#3, 43)

- Analysis and rendering run on a worker pool with priorities (visible region first), progress reporting and cancellation.
- Edits render **in the background with the same offline-quality algorithm** into a render cache; the audio thread plays cache or original only → preview == render, and no-edit regions are bit-identical passthrough.
- While a region is still rendering, playback uses the last good render (or original) and the UI marks it pending.
- Latency reported to host = 0 in ARA mode (pre-rendered); in capture mode, documented fixed latency.

### 6.4 Host modes

| Mode | Hosts | How it works |
|---|---|---|
| **ARA** | Logic, Pro Tools (AAX, v1.0), Cubase, Studio One, Reaper, Live 13 (verify) | Full stack view of all tracks with the plugin; one ARA slot does pitch + timing (#29) |
| **Capture** | FL Studio, Live 12, any host or user who prefers it | Plugin records audio on playback into a session file; edits play back in sync; clear per-track capture status (#30) |
| **External file** | Any (e.g. Logic "external sample editor") | Standalone app opens a file, edits, writes back with automatic backup (#44) |
| **Commit / render** | All | Render processed audio to a new file/clip, original kept recoverable (AudioSuite-style on Pro Tools) (#29) |

### 6.5 Decisions settled after builder review (Claude's calls — check these)

- **Edit ownership.** Pitch/note edits belong to an ARA *audio modification* (per clip copy). By default all copies of a take share one modification ("take edits"), so re-comping keeps edits (#39). "Make unique" splits a copy off so a pasted chorus can be edited differently. Edits are positioned in source-sample time either way.
- **Alignment ownership.** An AlignLink belongs to a (dub region, guide region) pair and stores its result relative to both regions' timeline positions. If either clip moves, or the guide's edits change, the link is marked **stale** (visible on the lane). Re-align is automatic when "Auto re-align" is on (default on for doubles), otherwise one click.
- **No-record rule (Harry, 2026-12-02): the user never has to record, transfer or bounce audio into the plugin.** In ARA hosts (Logic first) inserting HVDA Editor on a track is the whole setup: every region on that track (including takes recorded, comped, moved or edited later) is analysed automatically in the background and appears editable as soon as its notes are ready, with a per-region progress indicator. There is no Transfer or Capture button in ARA hosts; the Capture control is hidden, not greyed out. Edits follow the audio when regions move, and new or re-comped takes are picked up without user action. In non-ARA hosts the fallback must still need no button press: capture starts automatically on the first playback pass over unanalysed audio (with clear status), and dropping an audio file onto the plugin opens it directly. Ease of use is a hard requirement: any step a user must take before they can see and drag their notes is a defect to remove.
- **Capture mode (non-ARA hosts).** Per-instance pitch editing on that track, plus Align using the **guide fed by sidechain** into the dub's instance (the established non-ARA approach). No communication between instances. Stack view and group actions are ARA-only, and the UI says so plainly.
- **Plugin packaging.** One product, two plugin entries registered from day one: **HVDA Editor** (ARA: Stack/Pitch/Align, later Double, Harmony and Chain processing the edited audio in the same instance) and **HVDA Live** (real-time insert: Live Tune + Chain for tracking). Reason: a record-armed live input cannot be an ARA-edited source in Logic or Pro Tools. Melodyne and Auto-Tune split the same way. Plugin IDs are fixed in M1 so later modes never break saved sessions.
- **Channels.** Mono and stereo sources. Analysis runs on a mid (sum) signal; identical, phase-locked processing is applied to every channel, so the stereo image is preserved. Wider multichannel is out of scope.
- **M0 pass/fail.** Go if, on ≥ 10 test phrases shifted ±1, ±3 and ±5 semitones: (a) PSOLA + formant beats or ties Signalsmith-only in blind A/B for ≥ 70% of phrases; (b) no audible consonant damage at ±3 st; (c) passes the sibilant-band metric. Fallback if no-go: a spectral-envelope phase vocoder (Signalsmith core + true-envelope formant correction) for voiced audio, keeping the same unvoiced passthrough.
- **Licensing.** None in betas. The system is chosen before M5 (offline-capable, no subscription gate, #8). One edition with no paywalled core tools (#36); whether a cheaper edition exists is a pricing decision for later.

## 7. DSP decisions

| Task | Decision | Why |
|---|---|---|
| Voicing & segments | Classifier over frame features (periodicity, ZCR, spectral tilt, HF energy, energy) → voiced / unvoiced / breath / silence | Root cause of the #1 complaint is unvoiced audio fed through pitch shifting |
| Pitch tracking (offline) | pYIN-class tracker first, behind an interface; neural tracker (CREPE/RMVPE-class via ONNX Runtime) added in M2 if it beats it on our corpus and its weights are permissively licensed | Published RPA ~70% (pYIN) vs ~96% (neural) on vocal sets; prove it on our data before adding a dependency |
| Note segmentation | Notes from voiced runs split at stable-pitch changes, onsets and glides; each note = attack / body / release with transition curves | Matches how pros hand-edit (#13, 14) |
| Pitch shift (voiced) | TD-PSOLA with pitch marks from the tracker; formant handled by spectral-envelope (true-envelope / cepstral) correction | PSOLA is state-of-the-art for moderate shifts on solo voice; PV smears attacks |
| Unvoiced / breath | Never pitch-shifted; time-moved rigidly; crossfaded at boundaries | #1 |
| Time stretch | PSOLA-domain stretch for voiced; Signalsmith Stretch (MIT) for unvoiced/noisy and as fallback | Permissive licence, high quality |
| Large shifts (> ~4 st) | Same engine + stronger formant correction; quality gate in tests; flagged in UI if over threshold | Honest about limits |
| Alignment | DTW on multi-feature frames (MFCC + voicing + onset + pitch), constrained by tolerance window, sync points (hard), phrase anchors (hard), protected regions; warping concentrated in vowels, consonants moved rigidly | #4, 5, 27; avoids "robotic" |
| Pitch matching | Dub notes matched to guide notes (note-level, not curve-level), "match all / match only where off" rules, retained vibrato | Naturalness; SmartPitch-equivalent behaviour |
| Loosen / humanize | After aligning, re-introduce a target natural spread (ms, cents) with smoothed random walks | #21 — controlled de-alignment |
| Amplitude edits | Gain envelopes on original audio, never resynthesis | #33 |

## 8. Testing & quality

- **DSP unit/regression tests** (offline, CI): every requirement row with a verifying test in the research doc becomes a test.
- **Corpus**: synthetic signals (glides, vibrato, sibilant bursts, silence, fry-like noise) + permissively licensed public vocal sets (e.g. VocalSet, CC-BY 4.0 — verify per set) + Harry's sessions and VOID stems (see test-corpus.md; internal use only, never committed). Hand-labelled subset for segmentation/alignment ground truth.
- **Metrics**: pitch error (cents), segmentation F-measure, alignment landmark error (ms), sibilant-band spectral distance, transient spectral flux, null tests (no-edit = bit-identical), CPU per track, save time, analysis time per minute of audio.
- **Listening**: blind A/B against original for each milestone; results logged.
- **Plugin validation**: `pluginval` (strictness ≥ 5), `auval`, Steinberg VST3 validator; ARA host matrix (Logic, Reaper, Studio One, Cubase first; Pro Tools at AAX stage).
- **Reliability tests**: save/close/reopen/save-as loops, re-comp tests, tempo-map change tests, corrupted-blob recovery, track-switch stress.
- **Performance budgets**: 60 fps UI on a 5-min take at 4K; analysis ≤ 0.2× real time per track on M1; save < 50 ms.

## 9. Milestones

Each ends buildable, with a report: implemented / works / incomplete / build results / test results / known limitations / next steps.

| # | Milestone | Done when |
|---|---|---|
| **M0** | **DSP quality spike (throwaway)** — CLI tool: segment + PSOLA shift + formant on real vocals vs Signalsmith-only; listening test | Go/no-go on engine choice; written findings |
| **M1** | **Foundation** — CMake/JUCE/ARA project, framework-free DSP lib + tests, data model, persistence & recovery, render cache, ARA document controller in Logic + Reaper, capture mode skeleton, UI shell (top bar, track headers, lanes, timeline, rail) in our visual identity | Plugin loads in hosts, shows all ARA tracks, edits round-trip save/reopen, pluginval passes |
| **M2** | **Pitch engine + editor** — tracker, segmentation, note model, PSOLA/formant, hot zones, Naturalness control, comp lanes, confidence map | Pitch test suite green; blind A/B shows no consonant damage |
| **M3** | **Align engine** — guide/dub, constrained DTW, sync points, protected regions, phrase anchors, pitch matching, loosen | Align test suite green; deliberate-phrasing corpus preserved |
| **M4** | **Stack & workflow** — groups, batch/group actions, edit list, exports, key presets, phrase navigation, external-file standalone | A full song's vocal stack processed without per-track repetition |
| **M5** | **Polish & beta** — presets, performance, UI refinement, docs, signed/notarized installer, AAX (if Q4 resolved), wider host matrix | Beta to testers |
| later | Live Tune · Double · Harmony · Character Chain · polyphonic research | Separate design docs |

## 10. Left to the builder

- Exact UI palette, type, iconography and motion — within "dark professional studio, original identity, FabFilter-level clarity".
- Rendering backend for timeline/notes (cached images vs GPU) — must meet the 60 fps budget.
- Worker-pool design, cache formats, file layout of the local mirror.
- Classifier features/thresholds and tracker parameters — tuned against the corpus.
- Test harness structure and CI.
- Internal code naming.

## 11. Open questions (for the user)

- ~~Q1 Product name~~ — **decided: Harry Vocal Destruction Agency (HVDA).** Trademark/plugin-name check before bundle IDs are fixed.
- **Q2 Project folder** — this work currently lives in a temporary folder for this session; your other plugins live in `~/Desktop/plugin builds/`.
- ~~Q3 Platforms~~ — **decided: macOS for v1.** Windows later.
- **Q4 Accounts/SDKs** — Apple Developer ID (signing/notarization), Avid developer account + PACE (AAX).
- **Q5 Test audio** — Logic projects and VOID stem bounces inventoried in [test-corpus.md](../../research/2026-12-01-test-corpus.md). The guide/dub material is strong; sung vibrato, falsetto, breathy and register extremes are weak. Dropbox stems are still to get (not synced to this Mac). Client vocals are for internal testing only.
- **Q6 Listening panel** — who listens at the M0/M2 gates (Harry alone, or plus one or two others)?
