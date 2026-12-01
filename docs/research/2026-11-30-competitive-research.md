# Vocal Editor — Competitive & Technical Research

*Working title for the product: TBD (we will not use any competitor's name). Research date: 2026-11-30.*

## How to read this

- **Evidence grade** is marked on every complaint: **[S] substantiated** (repeated across independent users, forums or reviews), **[A] anecdotal** (one or two reports), **[V] vendor claim** (marketing; not independently tested).
- **Gap in this round:** web search did not surface Reddit threads (r/audioengineering, r/mixingmastering) — those need a second, targeted pass (direct thread reads). Gearspace, Steinberg/Apple/Avid forums, Sound On Sound, MusicRadar, Attack and vendor docs were covered. YouTube demos were not reviewed. Treat this as round one.

---

## 1. Product-by-product

### Celemony Melodyne 5
- **Core:** offline note-blob editing (pitch center, drift, modulation, formant, amplitude, timing), polyphonic DNA, ARA 2 integration.
- **Best at:** transparency on small moves; polyphonic editing nobody else matches; the "blob" visual language is the industry's mental model for pitch editing.
- **Complaints:**
  - Sibilants damaged / "zipper" artifacts on hatched sibilants; users split esses off notes manually to stop it **[S]** (Gearspace M5 thread, multiple users).
  - Note detection in v5 felt less sensitive → users "chop everything up" by hand **[A]**.
  - Momentary playback dropouts when separating notes during playback **[A]**.
  - Preview artifacts that vanish after render (real-time preview quality ≠ render quality) **[A]**.
  - **ARA session recall loss** — projects unopenable after Logic updates, edits lost on Cubase "save as", "document was corrupted and repaired" **[S]** (Apple Discussions, Steinberg forums, many threads). Celemony's own Logic guide warns edits can be lost if you save without pressing Play.
- **Opportunity:** sibilant-aware processing by default; preview = render quality; recall that cannot silently lose edits.

### Synchro Arts VocAlign 7 (Standard / Pro) — current, per synchroarts.com product page (read 2026-12-01)
- **VocAlign 7 Pro, new:** multi-track workspace for a whole stack with flexible guide/dub assignment; timing and pitch control globally, per track or per clip; individual or global formant control ("vocal width"); per-track energy analysis; **edits made in RePitch 2 are reflected automatically in VocAlign 7**. Retained: SmartAlign, tightness, Sync Points, Protected Areas, Transpose, presets, SmartPitch (tune harmonies only where needed). **[V]**
- **Pricing:** Standard $149; Pro $199 (shown alongside $119 — likely a sale); Vocal Production Bundle $399; Synchro Arts Pro subscription $399. 2 activations per licence. Mac AU/VST3/AAX, Windows VST3/AAX; macOS 12+, Win 10+.
- **Not mentioned on the page:** sibilant/breath handling, AI/ML, AudioSuite (though R4 users run it as AudioSuite).
- **What this means for us:** Synchro Arts is converging on our thesis — pitch+timing linked across a stack — but as **two products** (VocAlign 7 + RePitch 2), two plugins/two ARA slots, $399 bundled. Our differentiation must therefore rest on: one plugin and one ARA slot; a Melodyne-depth note editor (RePitch lacks per-note formant and some editing depth per reviews); comp lanes + confidence map; recall reliability; natural-by-default correction; then the character chain. "Pitch and timing linked" alone is no longer unique.

### Synchro Arts VocAlign (Ultra / Pro 6) — earlier versions
- **Core:** guide/dub timing (and pitch) alignment, tightness control, sync points, ARA.
- **Complaints:** sync points not landing dub on the matching guide position **[A]**; "aligns less naturally than older Project version" **[A]** (contradicted by others); all-or-nothing behaviour before Ultra added tightness **[V]**.
- **Opportunity:** alignment that understands *intent* (deliberately late/early phrasing), reliable sync points, per-region tightness.

### Synchro Arts Revoice Pro 5
- **Core:** standalone app + Link plugins: APT (pitch & timing transfer), doubling, tuning, multitrack.
- **Strengths:** mature for doubles and stacks (Sound On Sound).
- **Complaints:** ARA broken/freezing in Cubase 14 and Reaper, unresolved by support **[A]**; aligned tracks not returning to Reaper via ARA **[A]**; separate "Link" app workflow friction **[S-ish]**; v5 installer overwrites v4, v5 ARA plugins dropped Cubase 11/12 support **[A]**; upgrade price **[A]**.
- **Opportunity:** Revoice's power without a separate app — everything inside one plugin with a stack view.

### Synchro Arts RePitch (1/2)
- **Strengths:** reviewers rate it very natural, preserves vibrato, fast **[S]** (Attack, LANDR, Thomann users).
- **Weaknesses:** SOS found Melodyne's Modulation/Drift tools *more* natural and easier on multiple selections; missing per-note formant **[S]**; "some editing features not yet implemented" (MusicRadar).
- **Opportunity:** RePitch-level naturalness + Melodyne-level depth, including per-note formant.

### Antares Auto-Tune Pro 11
- **Core:** real-time Auto mode + Graph mode, ARA, Flex-Tune, low-latency option.
- **Complaints:** licensing/subscription dependency, activation failures locking users out for days **[S]**; Graph mode "horrifically sluggish" on Apple Silicon **[A]**; lost audio data on reopen **[A]**; crashes **[A]**; Pro 11 publishes no latency figure.
- **Opportunity:** no-drama licensing; a fast graph editor; documented latency.

### Waves Tune Real-Time
- 0–4 ms latency (note-dependent) **[S]** (SOS, Music Connection). Praised for tracking; smoother transitions than Auto-Tune per some users **[A]**.
- **Benchmark to beat for Live Tune:** ≤ 4 ms algorithmic latency with stable tracking.

### iZotope Nectar 4
- All-in-one vocal chain with pitch module. Natural correction but no note-by-note editing **[S]**; Doubler and multi-instance CPU heavy **[S]**.
- **Lesson:** a chain is not an editor; doubler CPU must be budgeted.

### Logic Pro Flex Pitch
- **Best at:** zero round-trip, inline in the timeline, free. **Weak:** mono only, less clean than Melodyne, older stability complaints **[S]**.
- **Lesson:** inline-in-timeline editing is the workflow bar. Users tolerate worse sound for less friction — we must offer both.

### Mike Dean / Dean's List Plugins
- **MWA Vocal** (pre-release per dlp.audio): fader-strip chain — Pitch (tune to "full robot in under 6 ms", VIBE machine vibrato, MIDI target), Compress (opto/FET/VCA + parallel), SAMP (level-matched amp saturation), HARM (4 voices: level/pan/drift), Bass/Treble (auto mud-cut, presence, air, split-band de-esser), Delay (tape ping-pong, ducking), Reverb (6 rooms, reverse, 80s gate), MICRO widener; **drag faders to reorder the chain**; settings shared via QR code. No reviews or complaints exist yet (not released).
- **Gainstation 2 / Boost (Acustica):** character saturation; Boost = two controls, lower CPU **[S]**; Acustica's general reputation for high CPU **[S]**.
- **Smoke Mono 1:** free synth, signed & notarized, Mac VST3/AU (April 2026).
- **Philosophy:** few big controls, "finished vocal in one plugin", character over menus; Dean publicly argues against stacking many plugins on vocals.
- **Lesson:** the chain should be *one screen, one fader per job, level-matched*, reorderable — and it must sit **after** the editor in the signal flow, not replace it.

---

## 2. DAW / ARA landscape (critical constraint)

| Host | ARA 2 | Notes |
|---|---|---|
| Logic Pro | Yes (since 10.4) | Recall-loss history after updates; native Apple Silicon ARA now expected |
| Pro Tools | Yes (2022.9+) | AAX required → Avid SDK + PACE signing |
| Cubase / Nuendo | Yes | Save-as recall bugs reported with Melodyne |
| Studio One | Yes | Best-regarded ARA host |
| Reaper | Yes | Some ARA return issues reported (Revoice) |
| **Ableton Live** | **Live 13 adds ARA 2 (announced Nov 2026)** | Live 12 has none; scope of Live 13 support unclear — verify on release |
| FL Studio | **Not confirmed** | Image-Line staff: "on the list" (late 2024); no release found |

**Consequence:** Pitch/Align/Stack must work via ARA where available and via a first-class **capture workflow** elsewhere (FL Studio, Live 12, any host where ARA misbehaves). Live Tune / Double / Harmony / Chain are ordinary real-time inserts and work everywhere.

JUCE 8 supports ARA plugins (`IS_ARA_EFFECT TRUE`, `juce_set_ara_sdk_path`); ARA SDK is a separate free download; mismatched SDK versions break builds — pin the version JUCE documents.

---

## 3. DSP technique survey

| Task | Candidates | Finding | Lean |
|---|---|---|---|
| Pitch tracking (offline) | pYIN, CREPE, RMVPE | pYIN ~66–75% RPA on vocal sets vs ~96–97% for CREPE/RMVPE (RMVPE paper; authors' numbers). pYIN also over-labels voiced as unvoiced. | Neural tracker (CREPE-tiny/RMVPE-class via ONNX) offline, with pYIN/YIN fallback + confidence fusion |
| Pitch tracking (real-time) | YIN/MPM, small neural | No published latency data for neural trackers; must benchmark | YIN/MPM-family, short window, for Live Tune |
| Monophonic pitch shift | TD-PSOLA, phase vocoder, WORLD | PSOLA still state-of-the-art for moderate shifts on solo voice *if pitch marks are good*; PV smears attacks / phasiness; WORLD round-trip leaves artifacts | **PSOLA primary** for voiced segments, with spectral-envelope formant control |
| Formant control | LPC / cepstral "true envelope" | True-envelope (Röbel/Rodet) is the standard high-quality estimator | True-envelope spectral envelope |
| Time stretch | Signalsmith Stretch (MIT), Rubber Band (GPL/commercial), Bungee (open core + closed Pro) | Signalsmith is the only permissive high-quality option; Rubber Band needs paid licence | Signalsmith for general stretch; PSOLA-domain stretch for voiced vocal |
| Alignment | DTW on features (MFCC/chroma/onset), constrained | Standard approach; quality lives in the constraints | Constrained DTW + segment classes (vowel/consonant/breath/silence) |
| Sibilants/consonants | Unvoiced detection, HPSS | Root cause of Melodyne complaints: unvoiced energy fed through pitch processing | **Never pitch-shift unvoiced segments**; time-shift them rigidly |

Polyphonic editing (Melodyne DNA-class) is a research-grade problem. **Recommendation: out of scope for v1** — say so honestly rather than ship a weak version.

---

## 4. Complaint → requirement map (the differentiators)

| # | Complaint | Grade | Root cause | Our requirement | Verifying test |
|---|---|---|---|---|---|
| 1 | Sibilants/consonants damaged by tuning | S | Unvoiced frames pitch-processed; boundary misdetection | Segment classifier (voiced / unvoiced / breath / silence); unvoiced passed through unshifted; crossfaded boundaries | Sibilant-band (5–12 kHz) spectral distance before/after on sibilant-heavy corpus below threshold |
| 2 | Lost edits / unopenable sessions (ARA) | S | Edit state stored only in host blob; version/host mismatch | Versioned, checksummed state; mirror to local autosave keyed by audio-source hash; recover on mismatch, never silently drop | Fuzz: save/close/reopen/save-as across hosts; corrupted-blob recovery test |
| 3 | Preview ≠ render quality | A | Cheap real-time preview path | Background-rendered edits; playback reads rendered cache; same algorithm both paths | Null test preview vs bounce |
| 4 | Robotic / over-alignment | S | Unconstrained warping of every frame | Tightness per region; intent detection (consistent offset = phrasing, preserve); consonant-anchored, vowel-elastic warping | Corpus with deliberate late phrase: offset preserved at default tightness |
| 5 | Unreliable sync points | A | Sync point applied as soft hint | Sync points are hard DTW constraints | Unit test: dub landmark == guide landmark ± 1 ms |
| 6 | Separate app / Link friction | S | Architecture | Everything in one plugin; stack view across instances (ARA document) | — |
| 7 | Repetitive per-track work | S | One instance = one track | Group processing: one action applies to a stack | — |
| 8 | Licensing lockouts | S | Online activation / subscription | Offline-capable licence, no subscription gate on core | Activation works offline after first run |
| 9 | Sluggish graph UI | A | CPU rendering of dense data | GPU-backed (or cached-image) pitch/wave rendering; 60 fps target | Frame-time benchmark at 4K, 5-min take |
| 10 | Real-time latency undocumented | S | — | Publish latency; ≤ 4 ms algorithmic in low-latency mode; correct host latency reporting | Measured impulse latency per SR/buffer |
| 11 | CPU-heavy doublers/chains | S | Many full-band shifters | Doubler uses cheap modulated-delay + micro-pitch per voice; CPU budget per module | CPU benchmark per module, regression-gated |

---

## 5. What makes someone buy this instead of Melodyne + VocAlign

Not "both in one box". The pitch:

1. **Pitch and timing are one edit, in one plugin.** Align a double and its tuning follows the guide's *notes*; tune the lead and its aligned doubles update. *Update 2026-12-01:* VocAlign 7 Pro + RePitch 2 now link edits across two products ($399 bundle, two ARA slots) — so the claim is "one plugin, one ARA slot, Melodyne-depth editor", not "nobody links them".
2. **The stack is the unit of work.** Assign guide once, process the whole stack, tweak exceptions.
3. **It never eats your edits.** Recall reliability is a feature we market, because users have been burned.
4. **It doesn't damage consonants by default.**
5. **Then make it sound like a record** — a Dean-style one-screen character chain after the editor, so the same plugin goes from invisible correction to bold production.

---

## 6. Forum deep dive (round 2)

**Sources:** Gearspace, KVR, Avid DUC, Steinberg forums, Logic Pro Help, Apple Discussions, Sound On Sound — ~40 threads, 2012–2025, via search-indexed excerpts. **Reddit could not be read** (it blocks Anthropic's crawler on every route). Gearspace and Avid DUC also refuse direct page fetches (HTTP 403), so thread *bodies* there were read only as far as search excerpts go; one KVR thread was read in full. Older threads are flagged where the version matters.

### 6.1 New findings

**Pitch editing**
- **Flattening vibrato sounds robotic; pros keep some imperfection on purpose.** Expert-thread advice: don't zero the Modulation tool; chop a drifting note into pieces and snap, or let the natural wobble "straddle" the correct pitch **[S]** (Gearspace, multiple threads/users).
- **Note-centering ≠ correcting.** Users explain that double-click centers a blob's *average*, so notes can still sound sharp/flat ("Melodyne 5 'pitch-corrected' notes still sound sharp/flat") **[S]**.
- **Manual segmentation at sibilants and slides is mandatory** in both Melodyne and VariAudio for natural results **[S]** (Steinberg + Gearspace).
- **Transitions:** without a slur/transition tool, strong correction gives the "Cher effect"; VariAudio users chop each note into three and correct only the middle — called "clumsy, time-consuming" **[S]**. This is a direct description of the note model we should build.
- **Large shifts break down:** VariAudio artifacts beyond ~2 semitones; limited upper range **[A]**, older versions.
- **Flex Pitch:** loss of "air"/a veil over the vocal, clicks at note splits **[S]** (Logic Pro Help, Gearspace).

**Host integration and stability**
- **Pro Tools "Saving ARA Data" stalls** of 10–15 s, repeated, once several vocals are edited; insert (non-ARA) mode doesn't stall **[S]** (Avid DUC, multiple threads).
- **Analysis freezes** on long files; Pro Tools analyzes the *entire source file* behind a trimmed clip; Melodyne "chokes on silence" (user filled gaps with a sine tone!) **[S]**.
- **Tempo coupling bugs:** Melodyne ARA timing wrong with tempo changes (Avid DUC); "Melodyne ARA data SHIFTED by itself"; Logic Flex Pitch enabling Flex & Follow moves regions to the tempo map **[S]**.
- **Take folders reset Flex edits**; undo stops responding **[A]**.
- **Wish:** editor key commands / undo that behave like the host's **[A]**; open several tracks at once (as Melodyne 2 could) **[A]**.

**Real-time tuning**
- **Latency:** user-quoted 2,660 samples inherent delay for Auto-Tune Pro in a non-low-latency mode (~55 ms @ 48 kHz) on top of buffer **[A]**; tracking through UAD/hardware preferred **[A]**.
- **Warble on glides and certain vibratos** — the tuner "overcompensates" for slides into/out of notes **[S]**.
- **Poor tracking at low level / breathy input**; advice is to level the vocal *before* the tuner **[S]**.
- **Grainy artifacts on note tails, exposed by reverb/delay** **[A]**.
- **Monitoring confusion** (hearing tuned and untuned together) **[A]**.

**Doubling and alignment**
- **Randomness is what sells a fake double**; fixed delay+detune or chorus reads as modulation, not a second singer **[S]** (SOS, Gearspace, KVR).
- **Doubled transients give it away**; Sonnox VoxDoubler's "Depth" softens them and is singled out as most realistic **[S]** (SOS review).
- **Tight aligned doubles comb-filter** ("close but not in phase") **[S]**. Users ask for "VocAlign in reverse" or subtle pitch randomization to bring life back **[A]** — i.e. *controlled de-alignment* is a wanted feature.
- **Revoice "not user friendly" for simple two-track jobs** **[A]**; VocAlign Project's 120 s clip limit **[A]**.

### 6.2 New requirements from round 2

| # | Finding | Requirement | Verifying test |
|---|---|---|---|
| 12 | Flattening = robotic; centering ≠ correct | Correction moves the note's *perceived* pitch center (weighted to the stable part), keeps residual micro-variation by default; "naturalness" = % of original deviation retained | Listening panel + metric: corrected center within ±5 cents, residual variance ≥ set % |
| 13 | Chop-into-three workaround | Note model = **attack / body / release**; correction targets body; transitions have their own editable curve (slur time & shape) | Unit: attack/release pitch untouched at default; transition curve continuous (no step > 1 semitone per 5 ms) |
| 14 | Manual sibilant/slide cutting | Auto-split notes at unvoiced segments and at glides; user can override | Segmentation F-measure vs hand-labelled corpus |
| 15 | ARA save stalls | State saved as small incremental diffs; edit data separate from heavy analysis cache (cache rebuilt, never serialized into host blob) | Save of 20 edited tracks < 50 ms on host thread |
| 16 | Whole-file analysis, silence chokes | Analyze only regions used, lazily, silence-gated, in background with progress | 60-min source with 10 s clip analyzes only the clip; silence-only file analyzes without hang |
| 17 | Tempo-coupled edit drift | All edits anchored in source-sample time, never musical time; tempo-map changes cannot move edits | Change host tempo map → edits stay sample-locked |
| 18 | Live warble on glides/vibrato | Transition-aware retune: detect glide/vibrato and hold off; retune only stable segments | Synthetic glide + vibrato signals: output follows input shape, not stepped |
| 19 | Low-level/breathy tracking | Level-normalized detection path (detector sees gain-normalized signal, audio path untouched); unvoiced hold | Tracking accuracy constant across −40…0 dBFS input |
| 20 | Fake-sounding doubles | Smoothed-random (not LFO) timing & micro-pitch walks per voice; transient softening on generated voices | Blind ABX vs real double; spectral-flux check on transients |
| 21 | Tight doubles comb-filter | Aligner has **"Humanize/Loosen"** target: align to guide then re-introduce a set natural spread (ms, cents) | Measured residual offset distribution matches setting |
| 22 | Simple jobs too complex | One-click "align selection to lead" path; no clip-length limits | — |
| 23 | Host-inconsistent shortcuts/undo | Editor undo integrates with host where ARA allows; shortcuts remappable with host-like presets (Logic / Pro Tools / Cubase) | — |

### 6.3 What changed in my view after round 2
- The **note model (attack/body/release + transition curves)** is the single most valuable pitch-editor decision — two separate user communities describe hacking it in by hand.
- **ARA performance** (save stalls, lazy analysis) matters as much as ARA *reliability*; both go into Milestone 1, not "polish".
- **Controlled de-alignment** is a genuine, unclaimed feature slot between aligner and doubler.

---

## 7. Reddit threads (supplied by user, 2026-11-30)

Five threads pasted in by the user — the only Reddit material available (automated access is blocked). Small sample, but the comment sections contain many working engineers, so several points reach **[S]** within a thread.

| Thread | Sub | Age |
|---|---|---|
| R1 "Looking for opinions on Melodyne" (punk vocalist, producer over-tunes) | r/WeAreTheMusicMakers | 2 y, comments to 5 d ago |
| R2 Melodyne workflow (fragment) | r/musicproduction | 3 y |
| R3 Studio One 5 + Melodyne 5 frustration | r/musicproduction | 6 y, comments to 9 mo ago |
| R4 VocAlign 7 dropouts in Pro Tools ARA | r/audioengineering | ~26 days |
| R5 "Tried Melodyne instead of Flex Pitch and hated it" | r/Logic_Studio | 4 y, comments to 2 mo ago |

### 7.1 Findings

**"It doesn't sound like me" — over-correction is a workflow problem, not only a DSP one** (R1)
- Over-tuned vocals sound "autotune-ish"; ~10 commenters agree the tool *can* be transparent but transparent work is **slow**, so busy producers snap-to-grid **[S]**.
- How pros describe transparent tuning **[S]**: fix only notes that sound off; bring a badly-off note *closer*, not dead-on; leave few-cent errors; don't flatten within-note fluctuation; don't tune consonants or breaths.
- **Comp-back technique**: snap everything, then comp only the obvious fixes into the raw take, leaving the rest natural **[A, specialist editor]**.
- Some editors **detune on purpose** for emotion **[A]**. Being flat/sharp is expressive in punk **[A]**.
- Communication: artist asks for "remove the edit at 1:22" and with/without bounces **[A]**.
- Two-stage hack: gentle Auto-Tune first, Melodyne on what's left; or AT after drastic Melodyne moves as "tonal levelling", then formant fixes **[A ×2]**.

**Scale snap, tempo and amplitude bugs** (R1, Seanfir — pro, 3 major releases; very angry, single user)
- Scale snap moved a note ~30 c sharp of C to **C#** in C major **[A]** — snapping must never leave the chosen scale.
- Standalone tempo detection wrong; couldn't set bar 1; "lost the grid" four times; track ended ~10 s short **[A]**.
- Raising a note's level turned it to "mush, no attack" **[A]**.
- "Tweezed all parts until they sucked equally" on a live multitrack **[A]**.

**UI and navigation** (R2, R3)
- Steep learning curve / counter-intuitive UI **[S]** across R1–R3 ("six hours on a song that wasn't bad"; "frustrating, deep, really good").
- Melodyne 5 workflow harder than 4 **[S]** (R2, R3, several users).
- **Zoom/scroll lose your place**; Ctrl +/− clunky **[S]** (OP + agreeing reply).
- **Note separation hidden in another mode; tools need the mouse; no shortcuts for them** **[A–S]**; workaround is custom macros **[A]**.
- Spacebar plays from host playhead, not editor's **[A]**.
- **Wish: focus on a phrase (zoom + loop) and arrow phrase by phrase** **[A]**; "tab to transient" like Pro Tools **[A]**.
- **Tier-gating**: bundled Melodyne Essential removed manual drift/modulation tools **[A]**.
- Breath/sibilance not being tuned is a stated *purchase reason* **[A]**.

**VocAlign in the real world** (R4 — most current, mostly "Professional"-flaired)
- Dub audio drops out or glitches in Pro Tools ARA; sometimes won't capture until clip moved to a new track **[A]**.
- "Immensely artifacty"; **pros print the aligned version into a take folder beside the original and comp phrase by phrase**, hand-fixing the rest **[S — 3 pros]**.
- **ARA vs AudioSuite**: several pros prefer AudioSuite (highlight → capture → render), because it's quicker, has no fragile ARA data, and **doesn't use up the track's ARA slot they want for Melodyne** **[S]**. Counterpoint: ARA does multitrack in one go **[A]**.
- Work in **short sections**; **manually align each phrase start, let it do the rest** **[S]**.
- "Fully tight" is glitchy; use a **20–40 ms margin**; only feed it reasonably good takes **[A–S]**.
- Works on tight doubles with clear amplitude changes; struggles with **vocal fry** and large offsets **[A]**.
- Consensus: **fast, not precise — always check** **[S]**.

**Melodyne vs Flex Pitch in Logic** (R5)
- **ARA breaks comping**: Melodyne misses parts of Quick Swipe comps; users must flatten & merge, losing the ability to change the comp **[S — OP + reply]**.
- **Edits forgotten when switching between tracks** with ARA; workaround is bounce-in-place right after tuning **[S — OP + reply]**.
- Editor view jumps to the start instead of following playback **[S with R3]**.
- **Tool switching is the core UX complaint**; Flex Pitch puts fine pitch, vibrato, drift, formant and gain as **hot zones on each note** — faster **[S — OP; another user asks Celemony for "click zones"]**.
- **Experienced users avoid ARA entirely**: non-ARA insert, or Melodyne standalone as Logic's external sample editor ("overwrite original file") **[S — 4 users]**; "not second-guessing whether my edits saved" is the reason.
- Plugin plays its own audio copy → odd latency compensation **[A]**; Logic sometimes doesn't save plugin state unless the plugin window is frontmost at save **[A]**.
- The trade-off in users' own words: Flex Pitch = whole stack, change anytime, convenient; Melodyne = sound quality. **"If ARA ever becomes as stable and straightforward as Flex Pitch it will be a game changer"** **[S]** — this is our product.
- Flex Pitch "not clean enough for a final vocal" **[S]**; splitting notes sounds more natural than pulling vibrato down **[A]**.
- Typical order: record → comp → time → tune **[A]** — our tool should do time + tune together *after* comp, and survive comp changes.

### 7.2 New requirements from Reddit

| # | Finding | Requirement | Verifying test |
|---|---|---|---|
| 24 | Transparent tuning is slow, so people snap | **"Fix only what's off"** mode: correct notes beyond a cents threshold, pull them *toward* (not onto) pitch by %, leave the rest untouched; one control | Notes within threshold bit-identical; others moved by set % |
| 25 | Comp-back / take-folder workflow (both pitch and align) | **Built-in comp lanes**: original vs corrected (or aligned) per track; pick per phrase/note with one click; non-destructive | Switching lanes is sample-accurate, click-free (crossfade) |
| 26 | Hard to know which edits to check | **Confidence map**: flag notes/regions where detection or alignment is uncertain (low tracker confidence, fry, big offsets) so users review those, not everything | Flags recall ≥ 90% of hand-marked failures on test corpus |
| 27 | Phrase-start anchoring by hand | Phrase onsets auto-detected and used as hard anchors; user can drag them | Phrase-onset error ≤ 5 ms on corpus |
| 28 | Fully-tight = glitchy; 20–40 ms margin | Default tightness = tolerance window in ms (not %); default ~25 ms; tight mode only where confidence is high | — |
| 29 | Pro Tools: one ARA slot per track, users save it for Melodyne | **Pitch + timing in a single ARA slot** — a direct marketing point; also ship an **offline render/commit path** (AAX AudioSuite and a "render to new clip" in other hosts) that keeps a backup | Commit leaves original recoverable |
| 30 | Capture silently fails / dropouts | Per-track capture status, never silent failure; on mismatch, re-request audio from host automatically | Fault-injection: missing/changed audio source → visible state + recovery |
| 31 | Scale snap left the scale | Snap targets only in-scale notes; nearest in-scale by perceived center | Unit: every snapped note ∈ scale |
| 32 | Tempo inference broke edits | Never infer tempo silently; grid comes from host (ARA musical context) or user; edits sample-anchored (see #17) | — |
| 33 | Level edits smear attacks | Amplitude edits are gain envelopes on the original — never resynthesis | Null test: gain-only edit == original × envelope |
| 34 | Zoom/scroll lose place; tools need mouse | Zoom anchored to cursor/selection; minimap; **phrase focus (zoom + loop) and next/prev phrase keys**; tab-to-note; every tool on a remappable key; host-like presets | — |
| 35 | Spacebar plays from wrong place | Transport follows host; editor offers "play from selection" key that drives host transport where the API allows | — |
| 36 | Tier-gating bundled versions | No paywalled core editing tools in any edition | — |
| 37 | Deliberate detune / "imperfection" | Detune and humanize as first-class targets (e.g. "keep 30% of original deviation", "+8 c sharp here") | — |
| 38 | Need with/without bounces for artists | One-click export of corrected and uncorrected versions, plus an **edit list with timestamps** (per-edit bypass) | — |
| 39 | ARA breaks comping | Edits attach to the **audio source + source-sample time** (ARA audio modification), not to the playback region; changing a comp re-reveals other takes' own edits; only changed regions re-analyzed | Re-comp → edits on kept segments unchanged, new segments analyzed |
| 40 | Edits forgotten on track switch | Every edit committed to persistent state immediately; editor can switch tracks with no reload | Switch tracks 100× under load → zero lost edits |
| 41 | Saves depend on window being open | State flush never depends on editor visibility; host save always gets current state | Save with editor closed == save with it open |
| 42 | Tool switching | **On-note hot zones**: body drag = pitch, top edge = vibrato/modulation, center line = drift, ends = timing/transition, modifier = formant, side = gain; keys still available | — |
| 43 | Plugin plays its own copy → latency oddities | Report latency exactly; playback of edited audio sample-aligned with host; zero-latency path when no edit is active | Null test vs original with no edits |
| 44 | Pros fall back to file-based editing for trust | Offer an **external-editor mode** (open a file, edit, write back with backup) alongside ARA | — |

### 7.3 What Reddit changed
- **Comp lanes + confidence map** go into the core design for both Pitch and Align — the pros' own workaround in two separate communities is "process everything, then comp back".
- **Single ARA slot for pitch and timing** is a sharper selling point than I'd realised, specifically for Pro Tools.
- **Speed of *transparent* editing** is the real gap — the selling point is "the natural result is the fast result".
- R5 states the product thesis in a user's own words: **Melodyne's sound with Flex Pitch's convenience and stability.** Comp-safe edits (#39) and on-note hot zones (#42) are the two concrete ways to get there.
