#!/usr/bin/env bash
# Corpus hygiene: fail if any tracked (or staged) file looks like audio or is larger than 1 MB.
#   magic: RIFF....WAVE, FORM....AIFF/AIFC, ID3 (mp3)
# Used as .git/hooks/pre-commit and in CI.
set -u
cd "$(git rev-parse --show-toplevel)"
MAX_BYTES=$((1024 * 1024))
bad=0

while IFS= read -r -d '' f; do
  [ -f "$f" ] && [ ! -L "$f" ] || continue   # skips submodule gitlinks, deleted files, symlinks
  size=$(wc -c < "$f" | tr -d ' ')
  if [ "$size" -gt "$MAX_BYTES" ]; then
    echo "check_no_audio: '$f' is $size bytes (> 1 MB)" >&2; bad=1
  fi
  b0=$(head -c 4 "$f" | LC_ALL=C tr -d '\000')
  b8=$(dd if="$f" bs=1 skip=8 count=4 2>/dev/null | LC_ALL=C tr -d '\000')
  case "$b0:$b8" in
    RIFF:WAVE|FORM:AIFF|FORM:AIFC)
      echo "check_no_audio: '$f' has audio magic ($b0/$b8)" >&2; bad=1 ;;
  esac
  case "$b0" in
    ID3*) echo "check_no_audio: '$f' has ID3 magic (mp3)" >&2; bad=1 ;;
  esac
done < <(git ls-files -z)

if [ "$bad" -ne 0 ]; then
  echo "check_no_audio: FAILED. No audio may be committed; use git-ignored test-audio/ or tools/spike/out/." >&2
  exit 1
fi
exit 0
