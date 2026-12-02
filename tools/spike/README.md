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
