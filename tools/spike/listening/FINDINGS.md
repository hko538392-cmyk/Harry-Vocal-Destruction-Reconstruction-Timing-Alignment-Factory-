# M0 gate findings

Status: **pending Harry's listening.** No result below has been measured; counts are blank on purpose.

## Gate criteria (verbatim from the plan)

- Pitch: HVDA preferred-or-tied vs **Flex Pitch >= 70%**; vs **Melodyne >= 40%** (raw engine, no editor finesse yet); vs Signalsmith >= 70%; no consonant damage reported at `correct` or +-3 st; sibilant metric pass.
- Align: HVDA preferred-or-tied vs Flex Time/VocAlign >= 50%; no audible consonant smearing.
- Sibilant metric: 4-12 kHz log-spectral distance between output and original over Unvoiced segments < 1 dB (lossless sources only).

Gate: Go -> M1. Pitch no-go -> amend Task 6 to a spectral-envelope phase vocoder (Signalsmith core + FormantCorrector), same interfaces/tests. Align no-go -> M3 plan revisits features/constraints before any UI work on Align.

## Phrase set

Anonymised ids only (`p01`...). Pending Harry's selection (12-15 phrases, at least 7 lossless).

| id | lossless | stereo/mono | notes |
|----|----------|-------------|-------|
| pending Harry's listening | | | |

## Pitch results (counts: HVDA preferred-or-tied / pairs)

| comparison | condition | preferred | tied | other preferred | total | rate | gate | pass |
|------------|-----------|-----------|------|-----------------|-------|------|------|------|
| HVDA vs Flex Pitch | correct | pending Harry's listening | | | | | >= 70% | |
| HVDA vs Melodyne | correct | pending Harry's listening | | | | | >= 40% | |
| HVDA vs Signalsmith | correct | pending Harry's listening | | | | | >= 70% | |
| HVDA vs Signalsmith | +-3 st | pending Harry's listening | | | | | >= 70% | |
| HVDA vs Signalsmith | +-5 st | pending Harry's listening | | | | | stress, no gate | |
| HVDA vs Signalsmith | +-7 st | pending Harry's listening | | | | | stress, no gate | |

Consonant damage reported at `correct` / +-3 st: pending Harry's listening (count of pairs with "damage y").

## Sibilant metric (`sibilant_lsd_db` in each `metrics.json`)

Computed by `hvda_spike pitch`; the per-phrase values at `correct` and +3 st are in the task report. Gate applies to lossless sources only; `metrics.json` records `source_lossless`.

| id | correct | +3 st | lossless | pass (< 1 dB) |
|----|---------|-------|----------|---------------|
| pending Harry's listening | | | | |

## Align results

| comparison | preferred | tied | other preferred | total | rate | gate | pass |
|------------|-----------|------|-----------------|-------|------|------|------|
| HVDA vs Flex Time / VocAlign | pending Harry's listening | | | | | >= 50% | |

Audible consonant smearing: pending Harry's listening.

## Tracker error log (Step 6)

Purpose: separate tracker faults from shifter faults.

Method: Harry marks reference spots on 3 rap takes (anonymised ids): `time_s,f0_hz` rows on a 10 ms grid over the marked
passages, `f0_hz = 0` where unvoiced. Then `hvda_spike trackerr --in take.wav --ref ref.csv` compares each
reference frame with the nearest tracker frame and reports

- `octave_error_rate`: both voiced, tracker an octave or more off (within 50 c of 1200 k, k != 0), over both-voiced frames;
- `gross_error_rate`: both voiced, off by more than 50 c and not an octave error;
- `voicing_error_rate`: voiced/unvoiced disagreement (`voicing_misses` + `voicing_false_alarms`) over reference frames;
- `median_abs_cents` over the remaining both-voiced frames.

No neural tracker has been run or downloaded (needs Harry's permission and a licence check). The subcommand is
tested on synthetic data with a known reference (`spike_cli_outputs`).

| take | ref frames | octave error rate | gross error rate | voicing error rate |
|------|------------|-------------------|------------------|--------------------|
| pending reference | | | | |

## Correct mode: short notes on fast delivery (task 6.9, product decision pending Harry)

Since task 6.9, correct mode (`hvda::humanizedCorrection`) scales each note's correction by a smoothstep of
the note's length:
- notes of 50 ms or less are not corrected;
- notes of 150 ms or more are corrected fully;
- a 100 ms note is corrected halfway.

What this changes on the rap takes:
- 16–56 % of crude notes are under 150 ms.
- Those notes used to be pulled 77–90 % of the way to the semitone. They are now pulled 21–53 % (means for p01–p05).
- This keeps fast delivery from sounding tuned, but it also means fast passages are corrected less.

Whether that is right is a listening call. Compare `m0_v2/pNN/correct` blind against `m0`, which uses the old map.

To change the curve for listening, use `hvda_spike pitch --mode correct --short-note-min S --short-note-full S`:
- the defaults are 0.05 and 0.15 seconds;
- `--short-note-min 0 --short-note-full 0` restores full correction of every note.
