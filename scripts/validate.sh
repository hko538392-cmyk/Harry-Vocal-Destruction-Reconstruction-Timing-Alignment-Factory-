#!/usr/bin/env bash
# Validates the built plug-ins (run scripts/build.sh first; it builds them universal by default):
#   pluginval  strictness 5 on every VST3 (built from the vendored source in third_party/pluginval)
#   auval      killall -9 AudioComponentRegistrar; auval -a; auval -v aufx Hved Hvda / aufx Hvlv Hvda /
#              aufx Hvlg Hvda (HVDA Editor for Logic, the non-ARA auto-capture plug-in)
#              (HVDA Live, aufx Hvlv, is only validated with HVDA_BUILD_LIVE=ON, matching scripts/build.sh)
#              (the AUs are ad-hoc signed by the build and installed into ~/Library/Audio/Plug-Ins here)
#   auhost     build/tools/auhost/hvda_auhost: HVDA Editor for Logic loaded OUT OF PROCESS (as native Logic
#              hosts AUs), played with a running transport: pass-through, capture file written from the
#              hosting process, references-only state
#   validator  Steinberg VST3 validator on every VST3, if a binary is available (VST3_VALIDATOR or PATH);
#              its source is not vendored (JUCE ships only the hosting subset of the VST3 SDK) and nothing
#              is downloaded, so otherwise SKIP
#   arahost    tests/plugin/arahost_roundtrip.sh (ARA TestHost: SKIP when unavailable; adapter-level part must pass)
# Prints one PASS / FAIL / SKIP line per validator; exits 1 if any FAILED.
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"
PV_BUILD="${PLUGINVAL_BUILD_DIR:-$ROOT/build-pluginval}"
ART="$BUILD_DIR/plugin"
EDITOR_VST3="$ART/HvdaEditor_artefacts/Release/VST3/HVDA Editor.vst3"
LIVE_VST3="$ART/HvdaLive_artefacts/Release/VST3/HVDA Live.vst3"
EDITOR_AU="$ART/HvdaEditor_artefacts/Release/AU/HVDA Editor.component"
LIVE_AU="$ART/HvdaLive_artefacts/Release/AU/HVDA Live.component"
LOGIC_VST3="$ART/HvdaLogic_artefacts/Release/VST3/HVDA Editor for Logic.vst3"
LOGIC_AU="$ART/HvdaLogic_artefacts/Release/AU/HVDA Editor for Logic.component"
LOG_DIR="$BUILD_DIR/validate-logs"
mkdir -p "$LOG_DIR"

declare -a RESULTS=()
FAILED=0
record() { # name status detail
  RESULTS+=("$(printf '%-28s %-4s %s' "$1" "$2" "$3")")
  [[ "$2" == "FAIL" ]] && FAILED=1
  return 0
}

# Bundles to check, install and validate. HVDA Live is a placeholder: included only when the build was
# configured with HVDA_BUILD_LIVE=ON (read from the build's CMake cache unless set in the environment).
BUILD_LIVE="${HVDA_BUILD_LIVE:-$(sed -n 's/^HVDA_BUILD_LIVE:BOOL=//p' "$BUILD_DIR/CMakeCache.txt" 2>/dev/null)}"
AUS=("$EDITOR_AU" "$LOGIC_AU")
VST3S=("$EDITOR_VST3" "$LOGIC_VST3")
AU_CODES=("aufx Hved Hvda" "aufx Hvlg Hvda")
if [[ "$BUILD_LIVE" == "ON" ]]; then
  AUS+=("$LIVE_AU")
  VST3S+=("$LIVE_VST3")
  AU_CODES+=("aufx Hvlv Hvda")
fi

for b in "${VST3S[@]}" "${AUS[@]}"; do
  if [[ ! -d "$b" ]]; then
    echo "missing $b: run scripts/build.sh (HVDA_BUILD_PLUGIN=ON) first" >&2
    exit 1
  fi
done

# ---- install (ditto keeps the ad-hoc signatures) ----
COMP_DIR="$HOME/Library/Audio/Plug-Ins/Components"
VST3_DIR="$HOME/Library/Audio/Plug-Ins/VST3"
mkdir -p "$COMP_DIR" "$VST3_DIR"
for b in "${AUS[@]}"; do
  rm -rf "$COMP_DIR/$(basename "$b")" && ditto "$b" "$COMP_DIR/$(basename "$b")"
done
for b in "${VST3S[@]}"; do
  rm -rf "$VST3_DIR/$(basename "$b")" && ditto "$b" "$VST3_DIR/$(basename "$b")"
done

# ---- pluginval ----
PLUGINVAL="${PLUGINVAL:-}"
if [[ -z "$PLUGINVAL" ]]; then
  PLUGINVAL="$(find "$PV_BUILD" -path '*pluginval.app/Contents/MacOS/pluginval' -type f 2>/dev/null | head -1)"
fi
if [[ -z "$PLUGINVAL" && -f "$ROOT/third_party/pluginval/CMakeLists.txt" ]]; then
  echo "=== building pluginval from third_party/pluginval ==="
  if cmake -S "$ROOT/third_party/pluginval" -B "$PV_BUILD" -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release \
       -DCMAKE_OSX_ARCHITECTURES="$(uname -m)" >"$LOG_DIR/pluginval-build.log" 2>&1 \
     && cmake --build "$PV_BUILD" --parallel >>"$LOG_DIR/pluginval-build.log" 2>&1; then
    PLUGINVAL="$(find "$PV_BUILD" -path '*pluginval.app/Contents/MacOS/pluginval' -type f | head -1)"
  fi
fi
if [[ -z "$PLUGINVAL" || ! -x "$PLUGINVAL" ]]; then
  record "pluginval" FAIL "could not build pluginval (see $LOG_DIR/pluginval-build.log)"
else
  for b in "${VST3S[@]}"; do
    name="pluginval $(basename "$b" .vst3)"
    log="$LOG_DIR/pluginval-$(basename "$b" .vst3 | tr ' ' '_').log"
    if "$PLUGINVAL" --strictness-level 5 --validate-in-process --timeout-ms 600000 --validate "$b" >"$log" 2>&1; then
      record "$name" PASS "strictness 5"
    else
      record "$name" FAIL "see $log"
    fi
  done
fi

# ---- auval ----
killall -9 AudioComponentRegistrar >/dev/null 2>&1 || true
# auval -a only refreshes the component registry; a third-party AU on this machine can stall it
# indefinitely, so it is bounded (perl alarm: coreutils timeout is not part of the CLT).
perl -e 'alarm shift; exec @ARGV' "${AUVAL_LIST_TIMEOUT:-120}" auval -a >"$LOG_DIR/auval-a.log" 2>&1 || true
for code in "${AU_CODES[@]}"; do
  log="$LOG_DIR/auval-$(echo "$code" | tr ' ' '_').log"
  # shellcheck disable=SC2086
  if auval -v $code >"$log" 2>&1 && grep -q "AU VALIDATION SUCCEEDED" "$log"; then
    record "auval $code" PASS ""
  else
    record "auval $code" FAIL "see $log"
  fi
done

# ---- out-of-process AU host (HVDA Editor for Logic) ----
AUHOST="$BUILD_DIR/tools/auhost/hvda_auhost"
log="$LOG_DIR/auhost-oop.log"
if [[ ! -x "$AUHOST" ]]; then
  record "auhost out-of-process" FAIL "missing $AUHOST (scripts/build.sh builds it)"
else
  perl -e 'alarm shift; exec @ARGV' 180 "$AUHOST" aufx Hvlg Hvda >"$log" 2>&1
  rc=$?
  case $rc in
    0) record "auhost out-of-process" PASS "aufx Hvlg Hvda: pass-through, capture written, refs-only state" ;;
    77) record "auhost out-of-process" SKIP "component not registered" ;;
    *) record "auhost out-of-process" FAIL "see $log" ;;
  esac
  # Peer discovery probe: two instances out of process must each see two peers.
  log="$LOG_DIR/auhost-peers.log"
  perl -e 'alarm shift; exec @ARGV' 180 "$AUHOST" --peers aufx Hvlg Hvda >"$log" 2>&1
  rc=$?
  case $rc in
    0) record "auhost two instances (peers)" PASS "each instance saw both peers" ;;
    77) record "auhost two instances (peers)" SKIP "component not registered" ;;
    *) record "auhost two instances (peers)" FAIL "see $log" ;;
  esac
fi

# ---- Steinberg validator ----
VALIDATOR="${VST3_VALIDATOR:-$(command -v validator 2>/dev/null || true)}"
if [[ -z "$VALIDATOR" || ! -x "$VALIDATOR" ]]; then
  record "Steinberg validator" SKIP "not installed and no vendored source (set VST3_VALIDATOR to run)"
else
  for b in "${VST3S[@]}"; do
    log="$LOG_DIR/validator-$(basename "$b" .vst3 | tr ' ' '_').log"
    if "$VALIDATOR" "$b" >"$log" 2>&1; then
      record "validator $(basename "$b" .vst3)" PASS ""
    else
      record "validator $(basename "$b" .vst3)" FAIL "see $log"
    fi
  done
fi

# ---- ARA host round trip ----
log="$LOG_DIR/arahost_roundtrip.log"
BUILD_DIR="$BUILD_DIR" "$ROOT/tests/plugin/arahost_roundtrip.sh" >"$log" 2>&1
rc=$?
case $rc in
  0) record "arahost_roundtrip" PASS "" ;;
  77) record "arahost_roundtrip" SKIP "TestHost unavailable; adapter-level round trip PASS (see $log)" ;;
  *) record "arahost_roundtrip" FAIL "see $log" ;;
esac

echo "=== validate.sh results ==="
printf '%s\n' "${RESULTS[@]}"
exit $FAILED
