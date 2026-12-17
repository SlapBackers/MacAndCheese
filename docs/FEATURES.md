# Features

Every control on Mac and Cheese: what it does in one sentence, how it works, and plugins that do something similar (to give you an idea, not an endorsement). In depth: [How it works](HOW-IT-WORKS.md).

| On the plugin | TL;DR | Technical | Similar plugins |
|---|---|---|---|
| **Reference A / B / C** | Drop in up to 3 songs you'd like to sound like. | Each reference is analysed for its average Mid and Side spectrum and the loudness of its loudest parts (Matchering's method). | Matchering (open source), iZotope Ozone Match EQ, ADPTR Metric AB |
| **Learn** | Play your track once so the plugin knows how it sounds. | Records your track, analyses it the same way, and computes the match against every loaded reference. It says "Enough" when the spectrum stops changing. | Ozone Master Assistant, sonible smart:EQ (learning phase) |
| **Level match** | Hear the EQ change without being fooled by it getting louder. | Removes the loudness change the matching EQ causes, measured during Learn. | ADPTR Metric AB, MeldaProduction MCompare |
| **1 Fix the mix** | | | |
| **Mono bass** | Makes the low end mono below a chosen frequency. | 24 dB/oct high-pass on the Side channel. | Voxengo MSED (free), bx_digital Mono Maker, Ozone Imager |
| **Unclump** | Keeps each part of the spectrum steady and balanced over the song. | 5-band phase-aligned Linkwitz-Riley split, Mid and Side. Each band's slow average level, relative to the rest of its channel, is pulled toward a standard slope at the chosen ratio (1:1 off … ∞:1). No reference needed. | Soundtheory Gullfoss, sonible smart:EQ, TDR Nova (dynamic EQ), Auburn Sounds Lens |
| **Slope** (Details) | How bright or dark the standard is. | Target tilt from 3 dB/oct (pink noise) to 6 dB/oct, default 4.5, rounded off below 40 Hz and above 12 kHz. | The analyser tilt in Voxengo SPAN or FabFilter Pro-Q |
| **Max boost / Max cut** (Details) | How far Unclump may lift or pull down a band; 0 turns that direction off. | Caps on each band's gain, 0–12 dB each. | Range settings in dynamic EQs (TDR Nova, Pro-Q 3) |
| **Unclump per band** (Details) | Where Unclump works harder or softer. | Multiplies each band's ratio, 0–2×, never past the slope. | Per-band amounts in multiband dynamics (FabFilter Pro-MB) |
| **Tame** | Removes harsh or boomy ringing frequencies, only while they ring. | 2048-point STFT. Each frequency is compared with its ~0.6-octave neighbourhood; anything more than 3 dB above it is cut by up to the depth (0–24 dB), ~20 ms attack, ~160 ms release. | oeksound soothe2, Baby Audio Smooth Operator, Techivation M-Clarity |
| **Tame per band** (Details) | Where Tame works harder or softer. | Multiplies the depth per band, 0–2×. | soothe2's band controls |
| **Δ (delta)** | Hear only what Unclump or Tame removes. | Plays input minus output of that stage. | soothe2 delta, Pro-Q band solo |
| **2 Match** | | | |
| **Match** | How much of the reference's tone to apply. | Matchering's smoothed Mid/Side difference curve, applied as an EQ and scaled 0–100 %. | Matchering, Ozone Match EQ, Pro-Q EQ Match, Voxengo CurveEQ |
| **Mid EQ / Side EQ** (Details) | How much of the match to apply in the centre or on the sides. | Separate amounts for the Mid and Side curves. | Pro-Q Mid/Side mode |
| **EQ smoothing** (Details) | How detailed or broad the match EQ is. | Curve smoothing width, 1/12 to 2 octaves. | Ozone Match EQ smoothing, CurveEQ |
| **Max EQ** (Details) | The largest boost or cut the match may use. | Clamps the matching curve. | Ozone Match EQ amount limit |
| **EQ: Linear / Natural** (Details) | Pure sound, or low latency. | Linear-phase FIR (about 138 ms latency, no phase change) or minimum phase (about 52 ms, no pre-echo). | FabFilter Pro-Q phase modes |
| **3 Loudness** | | | |
| **Clip** | Shaves the loudest peaks before the limiter. | Airwindows ClipOnly2, up to 9 dB, with Auto. | Airwindows ClipOnly2 (open source), Kazrog KClip, StandardCLIP |
| **Gain** | How loud it goes. | With Auto: matches the reference's loudest-parts level. Otherwise set by hand. | Any gain plugin |
| **Limiter** | Stops anything going over the ceiling. | True-peak limiter, −1 dBTP ceiling, with Auto. Can be switched off to use your own. | FabFilter Pro-L 2, LoudMax (free), Limiter No6 (free) |
| **Auto all / True peak** | One click for sensible loudness; catch peaks between samples. | Auto sets Clip, Gain and Limiter together. True peak uses oversampled detection. | Ozone Maximizer, Pro-L 2 |
| **L / R / CLIP / LIM meters** | See the level and how hard the clipper and limiter work. | Peak meters plus clip and limiter reduction meters. | Brainworx bx_meter, Youlean Loudness Meter |
