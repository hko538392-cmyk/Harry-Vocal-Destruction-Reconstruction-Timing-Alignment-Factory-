# Contributing

Thanks for helping. This is audio software, so a few rules are firmer than usual.

## Before you start

Open an issue for anything bigger than a small fix, so we can agree on the approach first. For bugs, use the bug
report form and include your host, versions and log.

## Set up

Follow [docs/DEVELOPING.md](docs/DEVELOPING.md): clone with `--recursive`, install the pre-commit hook, and build
with `scripts/build.sh`.

## The rules

1. **Never commit audio.** No WAV, AIFF or MP3 files, and nothing over 1 MB. `scripts/check_no_audio.sh` enforces
   it. Tests build synthetic voices (see `tests/support`) instead.
2. **Real-time safety.** Code that runs on the audio thread must not allocate, lock, wait or call into the
   operating system. If you touch it, add or extend a test that proves it.
3. **Tests first.** A new behaviour or a bug fix starts with a failing test.
4. **Run the sanitizers.** `scripts/ci.sh` runs Release, AddressSanitizer and ThreadSanitizer builds. It must end
   with `=== all CI configs passed ===`.
5. **Check it in a real host.** Passing unit tests is not the same as working in Logic. Say in your pull request
   what you tried in a host and what you could not.
6. **No GPL code.** HVDA is under the PolyForm Noncommercial License 1.0.0. Do not add code under GPL or other copyleft or proprietary terms, or code of unclear origin. Permissive code (MIT, BSD, Apache 2.0) is fine if its licence file travels with it.
7. **Say what is not verified.** An honest "not tested in X" is welcome. A claim without a check is not.

## Pull requests

- Keep each pull request to one change. Describe what it does, how you verified it, and what you did not verify.
- Use clear commit messages (`feat(...)`, `fix(...)`, `docs:`, `test:`).
- Update the [changelog](CHANGELOG.md) for anything a user would notice.
- User-facing text must be plain and honest. Status messages say what is true, in full sentences.

## Conduct

Be kind and be specific. Critique the work, not the person.

## Licence of contributions

By opening a pull request you agree that your contribution is licensed under the same terms as the project, the
[PolyForm Noncommercial License 1.0.0](LICENSE). Harry is the sole author so far.
