#!/usr/bin/env bash
# ARA host round trip for HVDA Editor.
#
# Intended check (ARA SDK TestHost): load a WAV, create modifications, make an edit through a debug
# hook, store, restore, compare. The ARA TestHost cannot be built with the Apple Command Line Tools
# alone (it needs full Xcode plus the VST3 / AudioUnit SDKs; ledger ruling, Task 1), and nothing may
# be downloaded. So:
#   1. The same round trip runs at the controller-adapter level against a fake ARA host layer
#      (hvda_plugin_tests [plugin]: store without editor, archive-ID remap + filters, recovery paths,
#      content changes, playback). That part must PASS.
#   2. If a TestHost binary is supplied (ARA_TESTHOST=/path/to/ARATestHost), it also runs the TestHost's
#      Archiving / ContentReading / PlaybackRendering / ModificationCloning tests against the built
#      VST3 (with HVDA_TEST_WAV as the audio file if set). Otherwise that part is SKIPPED with this
#      message; the script then exits 77 (skip) after a passing step 1.
#
# Exit: 0 = everything ran and passed, 77 = adapter-level PASS but TestHost SKIPPED, 1 = failure.
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"
TESTS="${HVDA_PLUGIN_TESTS:-$BUILD_DIR/tests/hvda_plugin_tests}"
VST3="${HVDA_EDITOR_VST3:-$BUILD_DIR/plugin/HvdaEditor_artefacts/Release/VST3/HVDA Editor.vst3}"

echo "--- arahost_roundtrip: adapter-level round trip (fake ARA host layer) ---"
if [[ ! -x "$TESTS" ]]; then
  echo "FAIL: $TESTS not built (run scripts/build.sh)"
  exit 1
fi
if ! "$TESTS" "[plugin]" --reporter compact; then
  echo "FAIL: adapter-level round trip"
  exit 1
fi
echo "PASS: adapter-level round trip"

echo "--- arahost_roundtrip: ARA TestHost ---"
TESTHOST="${ARA_TESTHOST:-}"
if [[ -z "$TESTHOST" || ! -x "$TESTHOST" ]]; then
  echo "SKIP: ARA TestHost unavailable (needs full Xcode + VST3/AU SDKs; set ARA_TESTHOST=/path/to/ARATestHost to run it)."
  echo "      Gap: ARA-level behaviour (host call order, archive filters built by a real host) is covered only"
  echo "      by the fake host layer above and by manual Logic testing (Task 17)."
  exit 77
fi
if [[ ! -d "$VST3" ]]; then
  echo "FAIL: $VST3 not built"
  exit 1
fi
args=(-vst3 "$VST3" -test Archiving ContentReading ModificationCloning PlaybackRendering)
if [[ -n "${HVDA_TEST_WAV:-}" ]]; then
  args+=(-file "$HVDA_TEST_WAV")
fi
if "$TESTHOST" "${args[@]}"; then
  echo "PASS: ARA TestHost"
  exit 0
fi
echo "FAIL: ARA TestHost"
exit 1
