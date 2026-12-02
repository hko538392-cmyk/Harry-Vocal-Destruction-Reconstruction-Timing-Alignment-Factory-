# M0 listening gate

Harry's job: listen, record, fill `FINDINGS.md`. Nothing here is committed with audio: `tools/spike/out/`,
`tests/corpus.local.json` and `tools/spike/preview_inputs.local.txt` are git-ignored, and committed files use
anonymised ids (`p01`...) only.

## 1. Choose phrases (before listening)

The phrase set is fixed by Harry before any listening (12-15 phrases, at least 7 lossless; see the plan).

- Quick route: one absolute WAV path per line in `tools/spike/preview_inputs.local.txt`
  (`#` comments allowed). Line N is phrase `pNN` (so the order is the id; do not reorder after listening).
- Corpus route: `tests/corpus.local.json` (`{"real_voice": {"p01": "/abs/path.wav", ...}}`); the schema is unchanged.
- Non-WAV sources: `afconvert -f WAVE -d LEI24 in.mp3 out.wav`, then pass `--lossless no` for them.
- Mono and stereo are both fine.

## 2. Build the packs

    scripts/build.sh                      # builds build/tools/spike/hvda_spike
    SPIKE=build/tools/spike/hvda_spike
    # one phrase, one condition; --seconds 30 keeps the first 30 s after leading digital silence
    $SPIKE pitch --in /abs/p01.wav --mode correct --strength 1.0 --seconds 30 --lossless yes \
         --blind --seed 1001 --out-dir tools/spike/out/m0/p01/correct
    $SPIKE pitch --in /abs/p01.wav --mode shift --semitones 3 --seconds 30 --lossless yes \
         --blind --seed 1002 --out-dir tools/spike/out/m0/p01/shift_+3

Conditions: `correct` (primary, strength 1.0; try 0.5 as well), `shift` at +-3, +-5, +-7 st (stress).
`--lossless yes|no|unknown` is written to `metrics.json` (the sibilant gate only binds lossless sources).

Each out-dir holds `A_hvda.wav`, `B_signalsmith.wav` (formant compensation on), `C_original.wav`,
`segments.csv`, `pitch.csv`, `metrics.json` (`sibilant_lsd_db`, gate 1 dB), and for `correct` also `notes.csv`
(the crude notes and the shift applied to each).

## 3. Blind pairs

`--blind` also writes `X1.wav` / `X2.wav`: HVDA and Signalsmith in a random order, both loudness-matched to the
original within 0.5 LU (BS.1770-4 K-weighted integrated loudness with gating), and `key.json` (which is which,
the seed, the gains). Listen to X1/X2 first and only then open `key.json`. The seed is recorded in `key.json`;
pass `--seed N` to reproduce an order. For an anchor, render the same edit in Flex Pitch / Melodyne, export the
same excerpt (same start, same length, same rate and channel count as `C_original.wav`), and run with
`--blind --against anchor.wav` to get an HVDA-vs-anchor pair.

Alignment: `$SPIKE align --guide g.wav --dub d.wav --tolerance-ms 25 --out-dir tools/spike/out/m0/align_x`
writes `aligned.wav`, `timemap.csv`, `metrics.json`; add `--blind --against flextime.wav` for a pair against a
Flex Time / VocAlign render.

## 4. Record

Each pair solo and over the beat; preference (X1 / X2 / tie) and "consonant damage y/n" in the git-ignored
`tools/spike/out/results.csv`, one row per (phrase, condition, comparison). Then count into `FINDINGS.md`.

## 5. Tracker error log

See the "Tracker error log" section of `FINDINGS.md`: mark reference spots, then
`$SPIKE trackerr --in excerpt.wav --ref ref.csv`.
