# Install and first launch

There are no pre-built downloads yet, so you build the plugins on your own Mac. This takes about half an hour the
first time, most of it waiting. You need an internet connection for the first build.

Because you build the plugins yourself, macOS does not block them. If you instead copy a built plugin from
another Mac, macOS may quarantine it; clear that with `xattr -dr com.apple.quarantine "<path to the plugin>"`.

## 1. Tools (once)

Check Apple's developer tools:

```sh
xcode-select -p
```

If it prints a path, continue. If it complains, run `xcode-select --install` and wait for it to finish.

Check for CMake (3.22 or newer):

```sh
cmake --version
```

If the command is not found, install it with `brew install cmake` (needs [Homebrew](https://brew.sh)).

## 2. Get the code

Use a normal folder such as `~/Developer`. Do not use iCloud Drive or a folder that syncs.

```sh
mkdir -p ~/Developer && cd ~/Developer
git clone --recursive https://github.com/hko538392-cmyk/Harry-Vocal-Destruction-Reconstruction-Timing-Alignment-Factory-.git HVDA
cd HVDA
```

`--recursive` also downloads JUCE and the other libraries. It is a large download.

## 3. Build

```sh
bash scripts/build.sh
```

This builds both plugins (HVDA Editor for Logic and HVDA Editor) for Apple Silicon and Intel and runs the tests. Leave it running until it finishes
with no errors. The Mac will get warm.

## 4. Install

```sh
bash scripts/validate.sh
```

Besides checking the plugins, this copies them to:

- Audio Units: `~/Library/Audio/Plug-Ins/Components`
- VST3: `~/Library/Audio/Plug-Ins/VST3`

Expect lines starting `PASS`. `SKIP` lines are checks that need tools you do not have (for example the Steinberg
validator). Any `FAIL` line means something is wrong: please [open an issue](https://github.com/hko538392-cmyk/Harry-Vocal-Destruction-Reconstruction-Timing-Alignment-Factory-/issues/new/choose) with the
text of that line.

## 5. Use it in Logic Pro

1. Open Logic Pro. If the plugins do not appear, open **Logic Pro > Settings > Plug-in Manager**, select the
   HVDA entries (or everything) and choose **Reset & Rescan Selection**.
2. On an audio track, open an insert slot, choose **Audio Units**, then the manufacturer
   **Harry Vocal Destruction Agency**, then **HVDA Editor for Logic**.
3. Press play. The plugin starts by itself. Follow the [tutorial](TUTORIAL.md).

Use **HVDA Editor for Logic** in Logic. **HVDA Editor** is the ARA version for hosts that support ARA.
**HVDA Live** is a placeholder in the source tree and is not built or installed by default.

## Uninstall

```sh
rm -rf "$HOME/Library/Audio/Plug-Ins/Components/HVDA"*.component
rm -rf "$HOME/Library/Audio/Plug-Ins/VST3/HVDA"*.vst3
```

Captured audio and settings are kept separately; see [where files live](FAQ.md#where-does-it-store-things) if you
want to remove them too.

## Updating

```sh
cd ~/Developer/HVDA
git pull
git submodule update --init --recursive
bash scripts/build.sh && bash scripts/validate.sh
```

Then rescan in Logic's Plug-in Manager.
