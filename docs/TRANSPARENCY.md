# What HVDA does on your Mac

HVDA is pre-release software from one person. This page says plainly what the plugins touch, what has and
has not been checked, and how you can check it yourself instead of trusting this page.

## What it reads and writes

| Where | What | When |
|---|---|---|
| `~/Music/HVDA/Captures/<id>/capture.wav` | A copy of the audio each HVDA Editor for Logic instance heard, as uncompressed 32-bit float WAV, up to a 20-minute window per track (about 23 MB per stereo minute at 48 kHz) | While a track plays |
| `~/Music/HVDA/Peers/*.json` | A small status file per running instance: instance id, process id, track name, capture file path, capture length. Lets instances on the same Mac find each other | Every second while the plugin is loaded; stale files are ignored |
| `~/Music/HVDA/Logs/peers.log` | A text log of the above, for troubleshooting | While loaded |
| `~/Library/Application Support/HVDA/Sessions/` | A crash-recovery copy of your edits (notes and edits, not audio) | After edits |
| Your host project | The plugin's saved state: references to the capture files and your edits, never the audio itself | When the host saves |

Nothing is written outside your home folder (the one exception is a last-resort fallback to `/tmp` if macOS cannot
report your home folder). To remove everything HVDA stored, quit your DAW and delete
`~/Music/HVDA` and `~/Library/Application Support/HVDA`. Your edits stay in your project; play a track once to
capture it again.

## What it does not do (and how to check)

- **No network code.** HVDA's own source (`plugin/`, `dsp/`, `tools/`) contains no networking, process launching,
  browser, scripting or analytics code, and sends nothing anywhere. Check it yourself:
  `grep -rnE "WebInputStream|URL\(|curl|NSURLSession|socket\(|StreamingSocket|ChildProcess|popen\(|system\(|WebBrowserComponent|osascript|telemetry" plugin dsp tools`
  prints nothing on the current source. The JUCE framework HVDA is built on contains networking classes and links
  system frameworks such as WebKit; HVDA's code does not call them.
- **Watch it yourself.** Use a firewall such as Little Snitch, or `nettop -m tcp` / `lsof -i` while it runs, and look at
  the process that hosts the plugin: for HVDA Editor for Logic that is `AUHostingServiceXPC_arrow` (Logic hosts
  Audio Units out of process); for a VST3 it is your DAW. HVDA should never appear with a connection. (A
  `sandbox-exec` wrapper only restricts the process it launches, so it does not test a plugin hosted out of process.)
- **No telemetry, accounts, licence servers or update checks.**
- **No microphone or camera access.** It processes the audio your DAW hands it.

## What is and is not verified

- Verified by automated tests on the author's Macs: DSP, state saving, alignment, the editor window rendering,
  pluginval (strictness 5) and `auval`. The test count is in the README.
- **Not verified:** use in a real Logic Pro session beyond the author's own tests, any other DAW, any Intel Mac
  (builds are universal but only an arm64 Mac was used for runtime checks), and GitHub's hosted CI (not available
  to this account, so the README badge was removed). The real check is `scripts/ci.sh` run on a Mac.
- HVDA Live is a placeholder and is not built by default.

## Releases

- Built from the commit named in the release notes, with the exact toolchain listed in `BUILD-INFO.txt`.
- Each release has `SHA256SUMS`. Check with `shasum -a 256 -c SHA256SUMS`.
- Builds are **ad-hoc signed, not notarised** (`codesign -dv <plugin>` shows `Signature=adhoc`, `TeamIdentifier=not set`).
  macOS will block a downloaded copy until you clear its quarantine flag with `xattr -dr com.apple.quarantine <plugin>`.
  Only do that for a file whose checksum matches. You can also build from source (see the README) and skip this.
- Inspect a build before loading it: `lipo -info`, `otool -L`, `codesign -dv --verbose=4`, `strings`.

## Third-party code and licences

See [NOTICE](../NOTICE). HVDA itself is under the PolyForm Noncommercial licence (see [LICENSE](../LICENSE)).

## Reporting a problem

Security issues: see [SECURITY.md](../SECURITY.md) (private reporting). Everything else: open an issue.
