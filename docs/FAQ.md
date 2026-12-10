# FAQ and troubleshooting

## Where does it store things?

| What | Where |
|---|---|
| Captured audio (one folder per track instance, float32 WAV) | `~/Music/HVDA/Captures/` |
| Which instances are running (small text files, removed when the plugin closes) | `~/Music/HVDA/Peers/` |
| Log of peer discovery problems | `~/Music/HVDA/Logs/peers.log` |
| Crash-recovery copy of your edits | `~/Library/Application Support/HVDA/Sessions/` |

Your Logic project itself holds only a reference to the capture, plus your edits and settings. It never holds
audio. That keeps projects small, but it means the capture folder matters: if you move a project to another Mac,
play the tracks once there to capture them again.

Nothing is uploaded. The plugin's own code does not open network connections.

Captures are uncompressed 32-bit float WAV. One minute of a stereo track at 48 kHz is about 23 MB (22 MiB), and
mono is half that. You can delete old folders in `~/Music/HVDA/Captures/` when you no longer need those projects:
quit Logic first, and play each track once to capture it again. See "Disk use" in the README.

## Does it add latency?

HVDA Editor for Logic reports zero latency and does not delay your audio. There is nothing to compensate.

## It says "Play the track once to load it"

That is the normal first state. Press play in Logic and let the track run. The plugin captures what passes through
it and analyses as it goes. Nothing needs to be armed or recorded by hand.

## The Lead tab says "Waiting for other vocals"

Auto-lead needs at least two instances. Put HVDA Editor for Logic on the other vocal tracks and play them
through once. Instances find each other within a few seconds.

## It says "Waiting for a lead"

A track has to contain at least 2 seconds of voiced audio before it can lead. Play more of the song, or press
**Make lead** on the track you want to lead.

## The lane says ALIGNING for a long time

It waits about a second and a half for things to stop changing, then aligns in the background. Check that the
lead track has been played through and analysed (its status line says "ready"). If a failure is the cause, the Lead
tab says so in a sentence.

## "Could not align: ..."

The sentence says why. Common causes: the two tracks are not the same musical part, the lead's capture could not be
read yet (it retries by itself), or the tracks overlap too little. If it says "the two tracks barely sound at the
same time", only a small part of the other track's singing lines up with the lead's: play both tracks through the
whole song, or check that they are the same part. Nothing in your recording is changed when alignment fails.

## "Captured at 44100 Hz: set the project to that rate to hear the edits"

The project's sample rate changed after the capture. Set the project back to the captured rate, or play the track
again at the new rate to capture it afresh.

## "Captured audio is missing or was changed by another copy of this project"

The capture file was moved or deleted. Your edits are kept. Play the track once to capture it again.

## Will it work when I bounce?

Offline bounce is supported. If a bounce starts before processing is ready, the status line reports how many
blocks were rendered early ("Offline bounce: N block(s) ..."). To be safe, play the song through once, wait until
the status says "ready", then bounce.

## Which hosts does it work in?

Only native Logic Pro is the target for HVDA Editor for Logic, and that has not been tested in a real session yet.
Other hosts are untested. The ARA version, HVDA Editor, needs a host that supports ARA 2.

## Logic does not list the plugin

Open **Logic Pro > Settings > Plug-in Manager**, select the HVDA entries and choose **Reset & Rescan Selection**.
Check that `~/Library/Audio/Plug-Ins/Components` contains `HVDA Editor for Logic.component`. If Logic marks it as
failed validation, run the validator yourself:

```sh
auval -v aufx Hvlg Hvda
```

and include the end of its output in a bug report.

## How do I report a bug?

Use the [bug report form](https://github.com/hko538392-cmyk/Harry-Vocal-Destruction-Reconstruction-Timing-Alignment-Factory-/issues/new/choose). Include your Logic and macOS versions, the plugin version,
what you did, what you expected, and the contents of `~/Music/HVDA/Logs/peers.log` if the problem involves several
tracks. Please do not attach vocal recordings to a public issue unless they are yours to share.
