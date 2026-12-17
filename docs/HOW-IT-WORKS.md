# How Mac and Cheese works

Matchering takes a finished track and a reference and returns one master. Mac and Cheese splits that process into parts you can hear and control live, and adds a "fix the mix" step in front.

```
your track ─► 1 FIX THE MIX ───────────────► 2 MATCH ──────────────► 3 LOUDNESS ─────────────────► out
              Mono bass → Unclump → Tame   Match EQ (Mid / Side)   Clip → Gain → Limiter
              (live, per band)           + loudness match        (each Auto or manual)
                    ▲                          ▲                        ▲
                    └── Fix: a standard slope and your track itself; Match and Loudness: the reference ──┘
```

Everything runs in Mid / Side: **Mid** is what both speakers share (vocals, kick, bass), **Side** is what differs between them (width, reverb, wide guitars).

## Learn: measuring your track

The plugin can't see the whole song in advance, so it listens once.

- **Press Learn and play your track.** The audio is recorded in memory (up to about 3 minutes).
- **"Enough"** appears when the sound has stopped changing. The recording is cut into fixed 15 s slices and measured in 1/3-octave bands. It is enough once the loudest slice hasn't been beaten by more than 1 dB for 30 s, or the average spectrum has moved less than 1 dB twice in a row.
- **Press Stop.** Your track is analysed and matched against every loaded reference (A, B, C), so switching references afterwards is instant.

References are analysed the moment you drop them in, from the whole file.

## 1 Fix the mix

**Mono bass.** A 24 dB/octave high-pass on the Side signal: below the chosen frequency, the low end becomes mono. Off below 20 Hz.

**Tame** (resonances, soothe-style). Some notes ring out: a whistling guitar, a harsh vocal at 3 kHz, a boomy room note. Tame finds them and dips just those frequencies, only while they ring.

1. Every ~11 ms, Mid and Side are analysed with a 2048-point FFT (sqrt-Hann windows, 75 % overlap; 4096 at 88.2/96 kHz).
2. Each frequency's level is followed over a few frames (one frame of noise has random spikes), then compared with the *average power* of its neighbourhood (about 0.6 octave around it). Anything more than 3 dB above it is a resonance.
3. A resonance 6 dB or more above its neighbourhood is cut by the full **Tame** depth (smaller ones proportionally), times the band's weight, with a fixed attack (about 20 ms) and release (about 160 ms). The cut is smoothed across neighbouring frequencies, so it never digs a single razor-thin notch (those smear in time and sound watery).

- **Tame** (main window): depth, 0–24 dB. Around 6–9 dB a resonance sits level with its neighbours; above that Tame cuts past them, and pushed hard the sound goes hollow and dull. That is on purpose: turn it up until you hear it, then back off.
- **Per band** (Details): where Tame works harder (up to 2×) or softer (0 % = off in that band). 50 % = normal.
- **Δ**: hear only what Tame removes. It should sound like ringing, not music.
- Adds about 43 ms of latency, always (even at 0 %), so automating Tame never makes the DAW re-align tracks mid-song.
- Unlike Unclump and Match, Tame doesn't use the reference yet (see the [roadmap](../ROADMAP.md)), and the match is computed without it.

**Unclump** (a spectral leveller, the part Matchering doesn't have; it runs before Tame). A static EQ can't fix mud that only blooms in the chorus, or a thin verse next to a thick chorus. Unclump levels each band toward a standard tilt, slowly, in both directions. It needs no reference and no Learn:

1. Mid and Side are split into 5 bands with phase-aligned Linkwitz-Riley crossovers (they sum back flat): **Bottom** < 120 Hz < **Mud** < 500 Hz < **Body** < 2.5 kHz < **Bite** < 5 kHz < **Fizz**.
2. Each band's level is averaged slowly (about 0.25–0.4 s) **relative to the rest of its channel**. When the whole song gets louder, nothing happens; when one band swells or thins out against the others, it moves.
3. The target is where each band would sit if the spectrum fell by **Slope** dB per octave, rounded off below 40 Hz and above 12 kHz (so sub rumble and hiss are never lifted). 3 dB/oct is pink noise; 4.5 dB/oct is the tilt analysers such as Voxengo SPAN use for modern masters.
4. Live, each band is levelled toward it: pulled down when it sits above, lifted when it sits below. The sides are levelled against the sides' own total, so the stereo width stays as it is; the sides' Bottom band is left alone (bass belongs in the middle), and so is a nearly silent channel (a mono track's sides).

- **Unclump** (main window): the ratio. 1:1 = off, 2:1 = halfway to the slope, ∞:1 = every band glued to it. Pushed hard the mix goes flat and lifeless: turn it up until you hear that, then back off.
- **Slope** (Details): the tilt to level toward, 3–6 dB/oct (default 4.5). Lower is brighter, higher is darker.
- **Max boost** and **Max cut** (Details): the furthest a band may be lifted / pulled down, 0–12 dB each (default 6). Max boost 0 = cut only, Max cut 0 = boost only.
- **Per band** (Details): where it levels harder (up to 2×, never past the slope) or softer (0 % = off in that band). 50 % = normal.
- The band meters show each band's move live (lifts up, cuts down); **Δ** plays the difference.

The match (step 2) is computed on the **fixed** track, so the EQ doesn't try to correct what Unclump already handled.

## 2 Match (Matchering's algorithm, live)

This is a C++ port of [Matchering](https://github.com/sergree/matchering)'s processing:

1. **Loudest parts.** Both songs are cut into pieces, and the loudest ones are kept, so quiet intros don't skew the match.
2. **Average spectra.** Averaged FFT spectra of those pieces are taken, separately for Mid and Side.
3. **EQ curve** = reference ÷ your track, smoothed (LOWESS) so it follows the tonal balance, not every detail.
4. **Correction passes.** The EQ is applied, the level is re-measured and corrected, several times, until the loudness matches.

Mac and Cheese turns the curve into an FIR filter and runs it live (partitioned FFT convolution, rebuilt in the background while you turn a knob).

- **Match**: 0 % = your mix, 100 % = the full EQ and loudness match.
- **Details**:
  - **Mid EQ / Side EQ**: how much of the curve applies to each.
  - **EQ smoothing**: how wide the curve is smoothed, 1/12 octave (every detail) to 2 octaves (a broad tilt). Default 0.37 octave, Matchering's own.
  - **Max EQ**: the largest boost or cut allowed (the loudness is re-matched with the capped curve).
  - **Linear phase** (exact, about 95 ms latency) or **Natural** (minimum phase, no pre-echo, about 10 ms), plus Tame's 43 ms in both. Not automatable: it changes the latency.

## 3 Loudness

Matchering ends with its "Hyrax" limiter. Mac and Cheese splits that end into three stages, each with **Auto** (or set by hand; **Auto all** turns all three back on).

| Stage | What it does | Auto |
|---|---|---|
| **Clip** (0–9 dB) | Shaves the sharpest peaks with Airwindows [ClipOnly2](https://github.com/airwindows/airwindows): clean, no knee, gentler on transients than a limiter pushed hard. | Takes everything above the last ~1 dB the limiter should do. |
| **Gain** | Plain gain into the limiter. | Brings the track to the reference's loudness. |
| **Limiter** | Real-time port of Hyrax: ~5 ms lookahead, true-peak detection (4× oversampled), adjustable ceiling. | Ceiling −1 dBTP. |

- **Limiter off:** the output keeps its headroom, and the readout tells you how much gain to push into your own limiter.
- **Level match** (header): hear the EQ match at your track's own loudness. That is the fair comparison, because louder always sounds better.

## What is saved with your project

The references' analysis and the learned match are saved in the project, so everything sounds the same after reopening. The learned audio itself isn't stored, so loading a *new* reference needs a new Learn.

## Source map

| Part | File |
|---|---|
| Learn, slots, parameters, audio chain | [`Source/PluginProcessor.cpp`](../Source/PluginProcessor.cpp) |
| Matchering port (spectra, smoothing, EQ curve, correction passes) | [`Source/Core/Matcher.cpp`](../Source/Core/Matcher.cpp) |
| Mono bass, Unclump | [`Source/Core/Prep.h`](../Source/Core/Prep.h) |
| Tame | [`Source/Core/Tame.h`](../Source/Core/Tame.h) |
| Live EQ engine | [`Source/Core/PartitionedConvolver.h`](../Source/Core/PartitionedConvolver.h) |
| Clipper, limiter, true peak | [`ClipOnly2.h`](../Source/Core/ClipOnly2.h), [`HyraxLimiter.h`](../Source/Core/HyraxLimiter.h), [`TruePeak.h`](../Source/Core/TruePeak.h) |
| Tests (synthetic songs through the whole plugin) | [`Tools/flowtest.cpp`](../Tools/flowtest.cpp) |
