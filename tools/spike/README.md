# tools/spike

## hvda_render_preview

Early listening render: runs real vocal stems through analysis + the TD-PSOLA engine at fixed pitch offsets.

    scripts/build.sh
    build/tools/spike/hvda_render_preview tools/spike/preview_inputs.local.txt [--cents=-200,200] [--seconds=30] [--out=preview]

- List file: one absolute WAV path per line, `#` comments. Copy `preview_inputs.example.txt` to
  `preview_inputs.local.txt` (git-ignored). Convert non-WAV sources first, e.g.
  `afconvert -f WAVE -d LEI24 in.mp3 out.wav`.
- Takes the first `--seconds` (default 30) after leading digital silence.
- Output in `tools/spike/out/<out>/` (default `preview`; git-ignored, internal only): `pNN__orig.wav`, `pNN__<cents>c.wav`,
  `pNN__segments.txt` (start,end seconds and class), and `index.txt` (pNN to source path; local only).
- Never commit audio. Client vocals are internal-only.

## hvda_fastpass

Fast-delivery diagnostics (task 6.7): finds the fastest-delivery passages of each preview excerpt
(shiftable-run onsets per second, 2.5 s windows), reports per passage the segments, shifted<->rigid
switches, rigid gaps with their periodicity / high-band fraction / level / tracker voicing, marks and
level-match gains, and renders isolation variants (engine debug options or segment relabels) whole and
cut to each passage, plus the matching cut of `preview_v2` as `v2ref` when present.

    build/tools/spike/hvda_fastpass [--ids=p01,p02] [--cents=200] [--out=diag_v3] [--variants=base,grainCap]
                                    [--passages=3] [--at=12.75,15.25] [--probe=t0,t1]

- Reads `tools/spike/out/preview/pNN__orig.wav`; writes `fastpass.md` and WAVs under `tools/spike/out/<out>/`.
- `--at` fixes the passage starts (seconds) instead of searching; `--probe` prints per-frame tracker /
  periodicity data for [t0, t1] and renders nothing.

## hvda_spike (M0 gate)

`pitch` (shift / correct, blind pairs), `align`, `trackerr`. Usage, outputs and the listening procedure are in
`tools/spike/listening/README.md`; results go in `tools/spike/listening/FINDINGS.md`. The logic is the library
`hvda_spike_lib`, which `tests/spike/spike_cli_test.cpp` (`spike_cli_outputs`) drives directly.
Correct mode uses `hvda::humanizedCorrection` (`dsp/include/hvda/engine/Humanize.h`).

## hvda_humanize

Humanize diagnostics (task 6.9): renders each take at +/-200 c and in correct mode (legacy map, the
humanized map and map isolations) through the production chain and measures, over Voiced segments, the
output against its original: f0 error after the intended shift, mark-based and picker-independent jitter,
shimmer, vibrato / micro-pitch / drift, voiced level, aperiodicity per band (0-2 / 2-5 / 5-10 kHz), 2-8 kHz
period repetition, HF crest, spectral-flux spikes, and the correct-mode map's short-note pull and join
slope / curvature. Engine isolation variants: grain2, grain3, nolevel, noformant; Signalsmith reference.

    build/tools/spike/hvda_humanize [--list=tools/spike/preview_inputs.local.txt] [--out=diag_v6] [--seconds=30]
                                    [--ids=p01,p05] [--variants=base,grain2,signalsmith,identity] [--no-wav]

- Writes `humanize_pNN.md` (and WAVs unless `--no-wav`) under `tools/spike/out/<out>/` (git-ignored).
- `--engine=residual` (task 6.10, Phase A spike): residual-excited PSOLA against production at +/-200 c.
  Whole-take LPC (PitchMarks' conventions: pre-emphasis 0.97, 25 ms Hann, 5 ms hop, 100 Hz lag
  window, order 4 + sr/1000) kept as reflection coefficients interpolated per sample; FIR-lattice
  inverse filter, the production GrainEngine on the excitation, all-pole-lattice re-filter, gain staging,
  production's untouched samples copied from the source (Rule #1), then FormantCorrector. Writes
  `pNN_{p200,m200}_{prod,resid}.wav`, `blind/pNN_{p200,m200}/{X1,X2}.wav` + `key.json`,
  `residual_takes.md` and `residual_summary.md` (6.9-format tables, go/no-go arithmetic). Isolation
  variants via `--variants=`: resid, resid_o24, resid_o80, resid_hold, resid_nofc, resid_nogain,
  resid_smooth, resid_o24s.
- `--make-synth` writes four synthetic all-pole vowels (150 / 300 Hz, clean / breathy) and
  `synth_list.txt` under `tools/spike/out/<out>/`, a control for the residual hypothesis.
- `HVDA_PROBE=t0,t1` prints per-frame flux, `HVDA_SPIKES=1` flux-spike times, `HVDA_ACF=1` the
  consecutive-period-distance autocorrelation (stderr).
