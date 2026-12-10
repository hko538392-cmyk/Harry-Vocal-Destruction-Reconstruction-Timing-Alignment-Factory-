## What and why

<!-- One change per pull request. What does it do, and why? -->

## How it was verified

- [ ] `scripts/ci.sh` ends with `=== all CI configs passed ===` (Release, ASan, TSan)
- [ ] `scripts/validate.sh` has no `FAIL` lines (if plugins changed)
- [ ] New behaviour has a test that failed first
- [ ] Nothing on the audio thread allocates, locks or waits (tests added if it was touched)
- [ ] No audio files, client names or personal paths committed

## Not verified

<!-- What you could not check, for example "not tried in Logic". An honest list is welcome. -->

## Changelog

- [ ] `CHANGELOG.md` updated, or nothing a user would notice changed
