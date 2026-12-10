# HVDA Editor for Logic: tutorial

An insert plugin for vocal tracks. It listens as the track plays, finds the notes, and lets you retune them.
With auto-lead, several instances on different vocal tracks also find each other, pick the lead vocal, and
pull the other vocals' timing into line with it. It adds no latency, so there is no delay compensation to set.

Status: written from the code and the test hosts. It has not yet been checked in a real Logic session.

## 1. Install and first load

1. The AU "HVDA Editor for Logic" is installed in `~/Library/Audio/Plug-Ins/Components` (a VST3 is built too).
2. Put it on an audio track's insert slot. Mono or stereo both work. The sidechain input is optional and unused for normal work.
3. Nothing to arm and no record button. The plugin captures by itself.

## 2. Capture: play the track once

- It starts empty and says "Play the track once to load it".
- Press play in Logic. The plugin records what passes through it, placed by the host's playhead position. Audio you never play stays uncaptured.
- It analyses as it goes. The status line shows per-region progress ("0:00.5-0:42.0 ready · 0:51.2-1:10.4 analysing 43%").
- Captures are WAV files in `~/Music/HVDA/Captures`. The Logic project stores only a reference and your edits, never audio.
- Playing a region again re-captures it. If the playhead leaves the captured range, the status line says so.

## 3. The editor window

- **Top bar:** STACK / EDIT view tabs, UNDO / REDO, A ORIGINAL / B PROCESSED, SETTINGS.
- **Stack view:** the track lane with its waveform, and the pitch editor below it. **Edit view:** a large pitch editor.
- **Lane header:** track name, M (mute), S (solo) and the sync badge (section 5).
- **Right panel:** two tabs, NOTE and LEAD.
- **Status bar:** capture progress, warnings and the peer list.
- **Zoom:** the − and + buttons zoom around the cursor. SETTINGS has "Fit view to all tracks", ghost sibling tracks and pitch curves.

## 4. Retuning notes (NOTE tab)

1. Click a note blob. The NOTE tab shows its sung pitch, start, length, level and track.
2. Drag the note up or down, or turn the knob. Type a value or double-click the knob to reset it (range ±1200 cents).
3. **Reset pitch** puts the selected note back.
4. Each change is one undo step on that track.
5. **A ORIGINAL** plays the unprocessed source, **B PROCESSED** plays your edits. Compare often.

## 5. Auto-lead and alignment (LEAD tab)

For a lead vocal plus doubles or harmonies of the same part.

**Setup**
1. Put the plugin on every vocal track: the lead, the doubles, the harmonies.
2. Play the song through once so each instance captures its track.
3. Open the LEAD tab on any instance. The instances find each other within a few seconds.

**How the lead is chosen:** each track is scored on how much of it is voiced, how steady it is, its level, how dry it is
and how long it is. A track needs at least 2 s of voiced audio to be a candidate. The highest score leads, and a challenger
has to win by a clear margin so the lead does not flip back and forth.

**Controls**
- **LEAD row:** the current lead ("this track", a track name, or "none yet"). "(chosen)" means you picked it.
- **Align to lead:** on lines this track up with the lead. Off leaves it exactly as recorded. The lead itself is never moved.
- **Tightness (default 85%):** 0 leaves the timing as sung, 100 puts it right on the lead.
- **Feel (default 35%):** how much of the singer's own looseness is kept. 0 follows every small move of the lead, 100 keeps
  the natural drift and corrects only the slow, overall offset.
- **Make lead:** forces this track to be the lead. Saved with the project; it beats the automatic pick. The button then reads
  **Use auto lead**, which hands the choice back to the automatic election.
- **Status sentence**, always shown in full (amber when something failed): "Waiting for other vocals…", "Waiting for a lead…",
  "Aligning to …", "Aligned to … (moves it up to N ms)", "Already in time with …", "Could not align: <reason>".

**Lane badge:** LEAD (this track leads), ALIGNING (working or settling), ALIGNED (an aligned version is really playing),
IN TIME (already in time, left alone), NOT ALIGNED (failed: the LEAD tab says why).

**Timing:** after a change (new capture, new lead, different settings) it waits about 1.5 s for things to settle, or about
0.4 s when only Tightness or Feel moved, then works in the background. It never blocks playback.

**Hearing it:** the aligned audio replaces the track's output only where the alignment is valid. A ORIGINAL plays the
untouched take. If you edit pitch afterwards, the alignment is rebuilt from your edited version.

## 6. Automation and saving

- Align to lead, Tightness and Feel are host parameters, so you can automate them in Logic. A drag records as one gesture.
- The project saves your edits, the sync settings and the manual lead choice. Older projects still open.
- After a crash the plugin offers "Restore the recovery copy" or "Keep the current session" in the top bar.

## 7. Suggested workflow

1. Comp or clean the lead first. Put the plugin on every vocal and play the song once.
2. Check each lane's badge. Fix the lead if the automatic pick is wrong (**Make lead**).
3. Start with Tightness 70–85% and Feel 30–50%. Raise Tightness for tight stacked doubles; raise Feel for a looser, human sound.
4. A/B to confirm the double sits with the lead without sounding stiff.
5. Retune wrong notes in the NOTE tab.

## 8. When something is off

| You see | Meaning |
|---|---|
| "Nothing captured yet" | Play this track through once. |
| "Waiting for other vocals" | Only one instance, or the others have not been played yet. |
| "Waiting for a lead" | No track has 2 s of voiced audio yet. |
| "Could not align: …" | The reason is in the sentence. It retries by itself if the cause may be temporary. |
| Badge stays ALIGNING | Settling or working. Check that the lead has been played and analysed. |
| "Captured at X Hz…" | The project sample rate differs from the capture. Set it back to hear the edits. |
| "Captured audio is missing…" | The capture file was moved or changed. Play the track to re-capture it. |

## 9. Limits

- Timing alignment only. Pitch alignment to the lead is not built.
- Not yet tested in a real Logic session.

Design notes for the auto-lead feature: `docs/superpowers/specs/2026-12-09-auto-lead-design.md`.
