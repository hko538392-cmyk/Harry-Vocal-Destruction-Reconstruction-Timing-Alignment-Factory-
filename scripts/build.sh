#!/usr/bin/env bash
# Configure (Release, universal arm64+x86_64), build, and run the test suite. Re-runnable.
# Builds the plug-ins too (HVDA_BUILD_PLUGIN=OFF in the environment skips them); scripts/validate.sh
# then validates them. HVDA Live (a placeholder) is left out unless HVDA_BUILD_LIVE=ON is set; set it the
# same way for validate.sh. Offline builds: HVDA_CATCH2_SOURCE_DIR=<existing Catch2 checkout>.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"
GEN=()
if command -v ninja >/dev/null 2>&1; then GEN=(-G Ninja); fi
EXTRA=()
if [[ -n "${HVDA_CATCH2_SOURCE_DIR:-}" ]]; then
  EXTRA=(-DFETCHCONTENT_SOURCE_DIR_CATCH2="$HVDA_CATCH2_SOURCE_DIR" -DFETCHCONTENT_FULLY_DISCONNECTED=ON)
fi

cmake -S "$ROOT" -B "$BUILD_DIR" ${GEN[@]+"${GEN[@]}"} \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" \
  -DHVDA_BUILD_PLUGIN="${HVDA_BUILD_PLUGIN:-ON}" \
  -DHVDA_BUILD_LIVE="${HVDA_BUILD_LIVE:-OFF}" \
  -DHVDA_BUILD_SPIKE=ON \
  ${EXTRA[@]+"${EXTRA[@]}"}
cmake --build "$BUILD_DIR" --parallel
ctest --test-dir "$BUILD_DIR" --output-on-failure
