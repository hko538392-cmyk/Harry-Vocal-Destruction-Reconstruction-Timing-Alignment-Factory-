#!/usr/bin/env bash
# Run the three CI configurations locally (mirrors .github/workflows/ci.yml):
#   1. Release, universal (arm64+x86_64) + lipo check
#   2. Debug, ASan+UBSan, native arch only
#   3. RelWithDebInfo, TSan, native arch only
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
NATIVE="$(uname -m)"   # arm64 or x86_64; sanitizers cannot run in a universal build
GEN=()
if command -v ninja >/dev/null 2>&1; then GEN=(-G Ninja); fi

run_config() { # name build-type sanitize archs
  local name="$1" type="$2" san="$3" archs="$4" dir="$ROOT/build-ci-$1"
  echo "=== CI config: $name ($type, sanitize=$san, archs=$archs) ==="
  local extra=()
  # Offline builds: HVDA_CATCH2_SOURCE_DIR points FetchContent at an existing Catch2 checkout.
  if [[ -n "${HVDA_CATCH2_SOURCE_DIR:-}" ]]; then
    extra=(-DFETCHCONTENT_SOURCE_DIR_CATCH2="$HVDA_CATCH2_SOURCE_DIR" -DFETCHCONTENT_FULLY_DISCONNECTED=ON)
  fi
  # The plug-in bundles are not built here (scripts/build.sh + validate.sh); the framework-free plug-in
  # core and its tests (tests/plugin) are, in all three configs.
  cmake -S "$ROOT" -B "$dir" ${GEN[@]+"${GEN[@]}"} \
    -DCMAKE_BUILD_TYPE="$type" -DHVDA_SANITIZE="$san" \
    -DCMAKE_OSX_ARCHITECTURES="$archs" -DHVDA_BUILD_PLUGIN=OFF ${extra[@]+"${extra[@]}"}
  cmake --build "$dir" --parallel
  # Parallel: serially, the Debug ASan config takes hours (the dsp segment tests run minutes each).
  ctest --test-dir "$dir" --output-on-failure --parallel "${HVDA_CTEST_JOBS:-$(sysctl -n hw.ncpu)}"
}

"$ROOT/scripts/check_no_audio.sh"

run_config release Release none "arm64;x86_64"
archs="$(lipo -archs "$ROOT/build-ci-release/dsp/libhvda_dsp.a")"
for a in arm64 x86_64; do
  case " $archs " in *" $a "*) ;; *) echo "lipo check FAILED: libhvda_dsp.a archs = '$archs'" >&2; exit 1;; esac
done
echo "lipo check OK: $archs"

ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0}" run_config asan Debug asan "$NATIVE"
run_config tsan RelWithDebInfo tsan "$NATIVE"
echo "=== all CI configs passed ==="
