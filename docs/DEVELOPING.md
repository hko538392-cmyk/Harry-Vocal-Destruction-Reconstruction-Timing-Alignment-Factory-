# Developing and testing HVDA

## Get the code

```sh
git clone --recursive <repo>            # or: git submodule update --init --recursive
ln -sf ../../scripts/check_no_audio.sh .git/hooks/pre-commit   # corpus hygiene hook
```

Work in a normal folder such as `~/Developer`. Do not build inside iCloud Drive.

## Build and test

```sh
scripts/build.sh      # Release, universal arm64+x86_64, builds the plugins, runs ctest
scripts/ci.sh         # the three CI configs locally: Release, ASan+UBSan, TSan (slow)
scripts/validate.sh   # pluginval, auval, out-of-process AU host test; installs the AUs (run build.sh first)
```

Toolchain: Apple Command Line Tools (no full Xcode), CMake 3.22 or newer, Unix Makefiles (or Ninja if installed).

Options: `HVDA_BUILD_PLUGIN` (ON), `HVDA_BUILD_LIVE` (OFF: also build the HVDA Live placeholder; set it for both
`build.sh` and `validate.sh`), `HVDA_BUILD_SPIKE` (OFF), `HVDA_SANITIZE=none|asan|tsan`
(sanitizers need a single architecture: `-DCMAKE_OSX_ARCHITECTURES=$(uname -m)`).

Offline builds: set `HVDA_CATCH2_SOURCE_DIR` to an existing Catch2 checkout.

Some tests skip themselves because they need real voice recordings that are not stored in the repository.

## Layout

| Folder | What is in it |
|---|---|
| `dsp/` | Framework-free DSP: pitch analysis, segmentation, time and pitch rendering, alignment (`align/`), persistence |
| `plugin/core/` | Framework-free plugin core: capture, analysis jobs, edits, peers, vocal sync, aligned-layer playback |
| `plugin/editor/ui/` | The shared editor window (JUCE GUI) |
| `plugin/logic/` | HVDA Editor for Logic (non-ARA shell) |
| `plugin/editor/`, `plugin/ara_compat/` | HVDA Editor (ARA) |
| `plugin/live/` | HVDA Live (placeholder; only built with `HVDA_BUILD_LIVE=ON`) |
| `tests/` | Catch2 tests; `tests/support` builds synthetic voices, so no audio files are needed |
| `tools/` | Test hosts and helpers (`auhost`, spikes) |
| `docs/` | Documentation, design notes, research |

## Rules this project holds itself to

- **Never commit audio.** `scripts/check_no_audio.sh` rejects WAV, AIFF, ID3 and files over 1 MB, in the
  pre-commit hook and in CI. Tests generate synthetic voices instead.
- **Real-time safety.** Nothing on the audio thread allocates, locks or waits. There are tests that prove it
  for the aligned-layer overlay.
- **Tests first** for new behaviour, and run the sanitizer builds before claiming it works.
- **Verify in a real host.** Passing unit tests is not the same as working in Logic.
- **No GPL code** in the build. The project is under the PolyForm Noncommercial License 1.0.0 (see `LICENSE`); only add permissive dependencies (MIT, BSD, Apache 2.0) and keep their licence files. List each one in `NOTICE`.

## Dependencies

All built from source; permissive licences except JUCE (dual-licensed AGPLv3 or commercial; see `NOTICE`) and
pluginval (GPLv3, a test tool that is run, not linked into the plugins).

| Dependency | How | Pin |
|---|---|---|
| JUCE | submodule `JUCE/` | `8.0.17-security` |
| ARA SDK | submodule `third_party/ARA_SDK` (recursive) | `releases/2.2.0` |
| pluginval | submodule `third_party/pluginval` (source) | `v1.0.4` |
| dr_wav | vendored `third_party/dr_libs` | dr_libs `dfbebc3` |
| signalsmith-stretch | vendored `third_party/signalsmith-stretch` | `1.4.0` |
| signalsmith-linear (stretch's FFT dependency) | vendored `third_party/signalsmith-linear` | `0.6.6` |
| Catch2 | CMake FetchContent | `v3.7.1` |

signalsmith-stretch 1.4.0 depends on `signalsmith-linear`, not the older `signalsmith-dsp`, so the former is vendored.

## Continuous integration

`scripts/ci.sh` is the check: it runs the Release, ASan+UBSan and TSan configurations on your own Mac and must end
with `=== all CI configs passed ===`. `.github/workflows/ci.yml` describes the same three configurations for
GitHub Actions, but GitHub's hosted macOS runners are not available to this account, so that workflow does not
give a result. Do not read a missing or failing GitHub check as a verdict; run `scripts/ci.sh`.

## Notes on tooling without full Xcode

`pluginval` builds and runs with the Command Line Tools alone. The ARA SDK's `TestHost` example needs the Xcode
generator and full Xcode; without it `validate.sh` reports the ARA host round trip as skipped and runs the
adapter-level part only.

## Design documents

- [Product and technical design](superpowers/specs/2026-12-01-vocal-editor-design.md)
- [Auto-lead and vocal sync](superpowers/specs/2026-12-09-auto-lead-design.md)
- [Competitive research](research/2026-11-30-competitive-research.md)
