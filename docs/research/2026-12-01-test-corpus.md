# HVDA Test Corpus — Inventory (round 1)

Found on Harry's Mac, 2026-12-01. **Nothing has been copied or modified**; files are referenced in place.

**Rights:** most sets are client sessions from VOID (sonny, Wil, Yashi, valencii, alex valentine). Use them for **internal testing only**: never commit them to a repository, ship them, publish them or use them in demos without the artist's permission. The test harness reads them from their original paths through a local, git-ignored manifest.

## Best sets (separated lead / doubles / takes)

| Set | Path (under `~`) | Contents | Format | Use |
|---|---|---|---|---|
| **go to work** | `Desktop/audio/void/nov/stems gotowork/` | MAIN, DUBS, ALL VOX buses; raw `vox 1` (6 parts), `vox 2` (2), `vox 3`; plus FX returns, beat | 48 kHz; raw vox mono 16-bit; buses stereo | **Primary guide/dub set**: MAIN as guide, DUBS / vox 2 as dubs |
| **suit and tie fly** | `Desktop/audio/void/nov/suitieflystems/` | Same layout: MAIN, DUBS, vox 1 (2), vox 2 (5), vox 3 | 48 kHz | Guide/dub, many doubles |
| **time and time** | `Desktop/audio/void/nov/suitieflystems/timeandtime/` | MAIN, DUBS, ALL VOX, vox 1 (6 parts) | 48 kHz | Guide/dub |
| **sonny (several songs)** | `Documents/VOID/void 2026/ARTIST (BOUNCES)/sonny/stems /` | MAIN + DUBS (never lay down, new classic); vox 1/2/3 per song (go, speakeasy, universe…) | 48 kHz, 24-bit mono | Different singer; guide/dub + pitch |
| **Wil — first song** | `Documents/VOID/void 2026/SESSIONS/Wil/first song.logicx/Media/Audio Files/` | `TRACKING #01–#09` raw takes (~3.5 min each) | 48 kHz, 24-bit mono | Raw sung takes, comping tests, R&B-style melody |
| **Harry sessions (homecoming, cominofage, Project 2)** | `Desktop/Logic/<project>.logicx/Media/Audio Files/` | `vox 1 #01–#16` raw takes | 48 kHz, 24-bit (some stereo) | Raw takes, rap delivery, consonant-heavy |
| **Sample-pack vocals** | `Downloads/Have You Ever Changes [Stems]/` | 3 vocal loops (C, G) | — | Clean melodic material; likely royalty-free (check pack licence) |

Other Logic projects with a few vocal files: `Music/Logic/*` (yass, severed hand, beluki, vomit oct, cut me loose, lcdpeaks, yesturday), `Documents/VOID/.../sonny/*.logicx`, `.../valencii/prove it to me`, `Desktop/audio/alex valentine/life insurance 921`.

## Coverage vs the brief's test list

| Needed | Covered? |
|---|---|
| Doubles / guide-dub pairs | **Yes, strong** (MAIN/DUBS + numbered vox parts) |
| Consonant- and sibilant-heavy | **Yes** (rap) |
| Out-of-tune / raw takes | Yes (TRACKING, vox 1 #NN) |
| Several singers | Yes (at least 4–5) |
| Stereo and mono | Yes |
| Harmonies | Probably, inside DUBS / vox 3. Check by listening |
| Heavy vibrato, sustained sung notes | **Weak**: need melodic/sung sources |
| Falsetto, whisper, very low/high register, breathy | **Unknown/weak** |
| Different sample rates | **No**: all 48 kHz. Resample copies for tests |
| Noisy recordings | Unknown |

## Gaps to fill
- Dropbox vox stems: not synced to this Mac (see design doc Q5).
- Public, permissively licensed singing data (e.g. VocalSet, CC-BY 4.0; verify) for vibrato, falsetto, breathy and register extremes.
- Synthetic signals for unit tests (glides, vibrato, sibilant bursts, silence).

## Looperman shortlist (round 2, not downloaded)

Looperman's minimum licence is free non-commercial use; that's fine for internal testing, but these files must never be shipped or demoed. **Caveat:** most Looperman acapellas are autotuned or have effects printed on them, and those are useless as "raw" test input. The list keeps only items described as dry, untouched or untuned, or that fill a gap no other source covers. Downloads need a Looperman login.

| Gap | Title (uploader) | Length / size | Why | Caveat |
|---|---|---|---|---|
| High register, sustained vowels | Sustained-falsetto-vocals-vowels (howowo) | 0:41 / 611 KB | Female, pure sustained "ah/oo/ee", high register | — |
| Falsetto (male) | Karussel (Pistacchioo) | 0:17 / 327 KB | Falsetto hook; free commercial licence | — |
| Range sweep | Dance Hook – Jump N Down (2nick8) | 0:51 / 1.17 MB | D4→A5 into falsetto | — |
| Falsetto, soft R&B | Project-97-1 Moody Male Rnb Falsetto (tjayboomin) | 0:31 / 1.20 MB | Soft falsetto | Tagged "Autotune"; check by ear |
| **Dry + autotuned of the same take** | Show Me Mad Love (2nick8) | 3:41 / 5.05 MB | Part 1 autotuned, part 2 dry raw: a reference pair for Live Tune | — |
| Dry + autotuned of the same take | This Is Not Me (2nick8) | 3:17 / 4.51 MB | Same layout | — |
| Wet + dry layers | Save My Soul For Another Life (2nick8) | 0:52 / 1.19 MB | Two layers of the same chorus | — |
| Soul, hums, long notes | No Gravity Extended Soul Version (2nick8) | 3:32 / 6.48 MB | Soulful, sustained notes, "mood hums"; wet and dry | — |
| **Female, untouched** | I Wont Give Up – Dry Edition (Lodderup) | 2:36 / 5.94 MB | Untouched female lead, three chorus variants (alignment between repeats) | Uploaded 2012 |
| Breathy | Tame Impala Pop Style Clean Breathy Lead Vocal (ksufus) | 0:36 / 1.10 MB | Breathy, no autotune | A little reverb |
| Aggressive rock, with backs | Pain – Dry Rock rapcore With Backs (ksufus) | 1:31 / 2.76 MB | Shouted delivery plus backing vocals | De-esser and plate reverb applied |
| Whisper | Auro – Gospel (AuroNegro) | 0:16 / 632 KB | Whispered male | Effects unknown |

Total: about 31 MB, 12 files.

**Still not covered by Looperman:** clean heavy vibrato, vocal fry, deliberate breathy-versus-straight comparisons. **Recommendation:** VocalSet (Wilkins et al., Zenodo, CC-BY 4.0). It has 20 professional singers recorded dry, each technique labelled: vibrato, straight, breathy, vocal fry, belt, trill and more. It fills every remaining gap with ground-truth labels. Size and licence to be confirmed before downloading.

### Looperman download links (approved by Harry 2026-12-01)

1. Sustained-falsetto-vocals-vowels: https://www.looperman.com/acapellas/detail/23784/sustained-falsetto-vocals-vowels-by-howowo-100bpm-ambient-acapella
2. Karussel: https://www.looperman.com/acapellas/detail/22985/karussel-by-pistacchioo-115bpm-dance-acapella
3. Dance Hook – Jump N Down: https://www.looperman.com/acapellas/detail/12080/dance-hook-jump-n-down-95bpm-spoken-word-acapella
4. Project-97-1 Moody Male Rnb Falsetto: https://www.looperman.com/acapellas/detail/24510/project-97-1-moody-male-rnb-falsetto-by-tjayboomin-92bpm-trap-acapella
5. Show Me Mad Love: https://www.looperman.com/acapellas/detail/17249/show-me-mad-love-87bpm-trap-acapella
6. This Is Not Me: https://www.looperman.com/acapellas/detail/17246/this-is-not-me-114bpm-trap-acapella
7. Save My Soul For Another Life: https://www.looperman.com/acapellas/detail/17158/save-my-soul-for-another-life-84bpm-rock-acapella
8. No Gravity Extended Soul Version: https://www.looperman.com/acapellas/detail/13263/no-gravity-extended-soul-version-104bpm-soul-acapella
9. I Wont Give Up – Dry Edition: https://www.looperman.com/acapellas/detail/3509/i-wont-give-up-dry-edition-by-lodderup-120bpm-hip-hop-acapella
10. Tame Impala Pop Style Clean Breathy Lead Vocal: https://www.looperman.com/acapellas/detail/13074/tame-impala-pop-style-clean-breathy-lead-vocal-100bpm-pop-acapella
11. Pain – Dry Rock rapcore With Backs: https://www.looperman.com/acapellas/detail/13010/pain-dry-rock-hardcore-rapcore-with-backs-95bpm-hardcore-acapella
12. Auro – Gospel: https://www.looperman.com/acapellas/detail/17392/auro-gospel-60bpm-electronic-acapella

### Looperman files received (2026-12-01)

**11 of 12** were downloaded; #8 "No Gravity Extended Soul Version" is missing. Copies are in `test-audio/looperman/` (originals stay in `~/Downloads`).

**Format:** all are **MP3** (Looperman serves MP3), 44.1 kHz, 122–320 kbps. Two consequences:
- They add a second sample rate to the corpus (the VOID stems are all 48 kHz).
- **Lossy files are excluded from the high-frequency metrics** (sibilant band, transients), because codec smearing above roughly 16 kHz would contaminate them. They're fine for pitch tracking, segmentation, alignment and listening tests.

**Automated check** (decoded to 11 kHz). L/R corr = stereo correlation: near 1 means effectively mono/dry, low or negative means stereo effects are printed. Floor = quietest 5% of frames relative to the peak; around −170 dB means true digital silence between phrases.

| # | File | Length | kbps | L/R corr | Floor dB | Verdict |
|---|---|---|---|---|---|---|
| 9 | I Wont Give Up – Dry Edition | 155.6 s | 320 | 0.97 | −175 | **Dry, clean. Use** (female lead) |
| 5 | Show Me Mad Love | 220.7 s | 192 | 0.99 | −177 | **Use**: split into the autotuned part 1 and dry part 2 by ear |
| 7 | Save My Soul For Another Life | 52.2 s | 192 | 0.98 | −175 | **Use** (wet + dry layers) |
| 6 | This Is Not Me | 196.9 s | 192 | 0.90 | −49 | **Use**: split autotuned / dry parts |
| 1 | Sustained-falsetto-vocals-vowels | 40.8 s | 123 | 1.00 (mono) | −43 | **Use** for high-register pitch; low bitrate |
| 10 | Tame Impala … Breathy Lead | 36.1 s | 256 | 0.99 | −50 | **Use** for breathy; uploader notes some reverb |
| 3 | Dance Hook – Jump N Down | 51.1 s | 192 | 0.78 | −57 | **Use** for range sweep; mild stereo content |
| 11 | Pain – Dry Rock w/ Backs | 90.6 s | 256 | 0.42 | −53 | **Stack test only**: backing vocals panned wide |
| 2 | Karussel | 16.7 s | 160 | 0.57 | −44 | **Limited**: stereo effects printed; mid channel only |
| 4 | Project-97-1 Moody Male Rnb Falsetto | 31.3 s | 320 | 0.22 | −15 | **Processed**: never goes quiet, strong stereo effects; listening reference only |
| 12 | Auro – Gospel (whisper) | 16.1 s | 320 | −0.14 | −48 | **Processed**: anti-correlated stereo effects; whisper reference only |

My reverb-tail estimate was unreliable (consonant gaps confuse it), so "dry" here rests on stereo correlation, the noise floor and the uploaders' notes. **Harry should audition #4, #5 and #6** to confirm which sections are autotuned.
