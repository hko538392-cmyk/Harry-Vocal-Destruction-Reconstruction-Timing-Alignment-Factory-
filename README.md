# HVDA (Harry Vocal Destruction Agency)

JUCE 8 + ARA 2 vocal-editing plugins for macOS (HVDA Editor, HVDA Live). AU first, VST3 second.
Design and plan: `docs/superpowers/`.

## Getting started

```sh
git clone --recursive <repo>            # or: git submodule update --init --recursive
ln -sf ../../scripts/check_no_audio.sh .git/hooks/pre-commit   # corpus hygiene hook
scripts/build.sh                        # Release, universal arm64+x86_64, runs ctest
scripts/ci.sh                           # all CI configs locally (universal, ASan/UBSan, TSan)
```

Toolchain: Apple Command Line Tools (no full Xcode), CMake >= 3.22, Unix Makefiles (or Ninja if installed).
Options: `HVDA_BUILD_PLUGIN` (ON; no-op until `plugin/` exists), `HVDA_BUILD_SPIKE` (OFF),
`HVDA_SANITIZE=none|asan|tsan` (sanitizers require a single-arch `-DCMAKE_OSX_ARCHITECTURES=$(uname -m)`).

## Dependencies (all permissive, built from source)

| Dependency | How | Pin |
|---|---|---|
| JUCE | submodule `JUCE/` | `8.0.17-security` |
| ARA SDK | submodule `third_party/ARA_SDK` (recursive) | `releases/2.2.0` |
| pluginval | submodule `third_party/pluginval` (source) | `v1.0.4` |
| dr_wav | vendored `third_party/dr_libs` | dr_libs `dfbebc3` |
| signalsmith-stretch | vendored `third_party/signalsmith-stretch` | `1.4.0` |
| signalsmith-linear (stretch's FFT dependency) | vendored `third_party/signalsmith-linear` | `0.6.6` |
| Catch2 | CMake FetchContent | `v3.7.1` |

Note: signalsmith-stretch 1.4.0 depends on `signalsmith-linear`, not the older `signalsmith-dsp`, so the former is vendored.

Never commit audio. `scripts/check_no_audio.sh` (pre-commit and CI) rejects RIFF/WAVE, FORM/AIFF, ID3 and files over 1 MB.

## Toolchain proof (Command Line Tools only, no Xcode)

### pluginval: builds and runs

```sh
git submodule update --init --recursive third_party/pluginval   # then: git -C third_party/pluginval checkout v1.0.4 (if not on the pin)
cmake -S third_party/pluginval -B /tmp/pluginval-build -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/pluginval-build --parallel 8        # ~30 s on an M-series Mac
/tmp/pluginval-build/pluginval_artefacts/Release/pluginval.app/Contents/MacOS/pluginval --version   # pluginval - 1.0.4
```

Build out of tree; the submodule's own tree stays clean.

### ARA SDK `ARA_Examples/TestHost`: BLOCKED without full Xcode

```sh
cmake -S third_party/ARA_SDK/ARA_Examples -B /tmp/ara-examples -G "Unix Makefiles"
# CMake Error at CMakeLists.txt:38 (message):
#   CMake support for Apple platforms is currently limited to Xcode, add '-G Xcode'.
cmake -S third_party/ARA_SDK/ARA_Examples -B /tmp/ara-examples-x -G Xcode
# -- The C compiler identification is unknown
# CMake Error at CMakeLists.txt:153 (project): No CMAKE_C_COMPILER could be found.
```

The ARA examples' CMake hard-requires the Xcode generator on Apple platforms, and `xcode-select -p`
points at `/Library/Developer/CommandLineTools`. No workaround applied. Decision for full Xcode is Harry's.
