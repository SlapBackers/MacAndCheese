# Mac and Cheese roadmap

Mac and Cheese is built in public. This is where it's going and why. Releases and their notes are on the [Releases page](https://github.com/SlapBackers/MacAndCheese/releases); details of what shipped are in the [CHANGELOG](CHANGELOG.md).

**The idea:** fix your mix against a simple standard, then let Mac and Cheese listen to it once and get a live, non-destructive master that sounds like a well-mastered reference song. Nothing is a black box, and no knob stops at a "correct" amount: the goal is to help you use your ears.

**The flow it is growing into:**

1. **Listen** to your mix.
2. **Unclump** (optional): levels each band toward a standard tilt (the pink-noise idea, 3–6 dB per octave). Works without any reference.
3. **Tame**: cuts resonances while they ring.
4. **Match** a reference song (Learn listens to your track *after* steps 2–3, so Match only corrects what is left).
5. **Loudness**: Clipper → Gain → Limiter.

```
FIX (repair the mix, live)                 MASTER (match and polish)
Mono bass → Unclump → Tame          →     Match EQ → Character → Clipper → Gain → Limiter
```

---

## Done

| Version | What |
|---|---|
| v1.0 | Matchering's algorithm ported to C++ and running live as a VST3: reference → Learn → Match knob |
| v2.0 | Three reference profiles A/B/C, true-peak limiter with ceiling (−1 dBTP), limiter on/off, EQ smoothing, max correction, Linear/Natural EQ |
| v2.1 | Knobs respond while turning, ClipOnly2 clipper before the limiter, references and match saved with the project |
| v2.1.1 | Clipper → Gain → Limiter shown as separate stages with CLIP and LIM meters, **Level match** monitor (hear the EQ match at your track's loudness), **Learn quality** indicator (tells you when the spectrum is stable enough) |
| v2.1.x | Rename to Mac and Cheese, Learn quality on fixed slices, design template |
| **v2.2** | **Fix the mix**: Unclump (5-band dynamic match vs the reference) + Mono bass; three-column layout; Clip/Gain/Limiter with Auto; loudness and true-peak fixes |
| v2.2.1 | Per-band Unclump (50 % = match), band meters show boosts, signal levels checked stage by stage |
| v2.2.2 | Smaller window (fits laptop screens), one clearly named download, leaner code |
| v2.2.3 | Windows and Linux builds (GitHub Actions), Max boost, Clip up to 9 dB, How it works page |
| v2.3 *(pre-release)* | **Tame** (soothe-style resonance cuts, 0–24 dB, per-band detail, Δ listen), **Unclump as a slow spectral leveller** (ratio and range), EQ smoothing in octaves, **knobs you have to dial back**: Match 0–100 %, everything else in plain units |

**Design rule**: no knob stops at a "correct" amount. Match stays 0–100 %; the rest is in plain units (dB, ratio, octaves, Hz) and, pushed hard, must clearly sound wrong, so you have to listen.

## Next

### v2.4: Fix against a standard, then match
- **Unclump levels toward a slope**, not toward the reference: a **Slope** setting from 3 dB/oct (pink noise) to 6 dB/oct, **default 4.5** (the tilt analysers such as Voxengo SPAN use for modern masters). Rounded off below 40 Hz and above 12 kHz, so it never lifts sub rumble or hiss. Works without a reference; still optional.
- **No more double correction**: Learn records your track *after* Unclump and Tame, so Match only corrects what Fix left. If you move a Fix knob after Learn, the plugin says "Fix changed: Learn again". (Today Learn records before Fix, so Unclump and Match can both correct the same band.)
- **Order in Fix becomes Mono bass → Unclump → Tame**: set the tone first, then cut what still rings.
- **Tame, more control**: separate **Mid depth** and **Side depth** (dB), to cut harsh cymbals and reverb in the sides without touching the vocal; a **focus range** (Low and High limits in Hz) so Tame only works where you point it.
- **No reference loaded?** The slot says "Load a reference track to match" instead of silently doing nothing.

### v2.5: Character
- **Character stage** (Airwindows), with each stage fed at the right level: **Point** (punch), **PowerSag**, **Channel9** (console colour, drive), **Acceleration2 / Slew** (tame harshness or add grit), **Stonefire** (Air / Fire / Stone tone after the match).

### v2.6: Presets and references
- **Your own presets** as starting points.
- **A+B+C average** profile: match the average of your three references, which is more robust than one song.
- **Vinyl preset**: ToVinyl4 with the limiter off.
- Load a new reference after reopening a project without re-learning (store a compact version of the learned track).

### v2.7: Metering
- Metering inspired by bx_meter: a moving dynamic-range readout that turns from green to red, plus LUFS and true peak.
- Spectrum overlay: your track vs the reference and the Unclump slope.

### v3.0: New GUI
- A designed interface (by the author). The spec is in [docs/GUI.md](docs/GUI.md). Resizable window.
- Fun names back as hover explanations on every control.

## Later / ideas
- **One spectral engine for Tame and the Match EQ**: a single FFT analysis per frame would detect resonances, apply Tame's cuts and the Match curve at once, and replace the current EQ engine (less code). Costs: Natural EQ mode (10 ms latency) would go, latency fixed around 85 ms, and the knob response would need re-testing. Worth it once Tame is proven.
- **Low-frequency relax** for Clip and limiter (as in Kotelnikov): the bass doesn't drive the detectors, so it isn't pushed down.
- **More Unclump bands** (Lens uses up to 64), if 5 turn out too coarse.
- Loudness target selector (match the reference, or "loudest sections at −10 LUFS"). Matching stays the default.
- Streaming loudness preview.
- Mix health check (hum, clipped source, DC offset, mono compatibility).
- Notarised macOS build, signed Windows build, AU format.

## Known limits today
- After reopening a project, loading a *new* reference needs a new Learn.
- Learn quality thresholds are first guesses and will be tuned on real songs.
- Unclump and Match can correct the same band twice (fixed in v2.4).
- VST3 only. macOS build not notarised (see the README for the one-line install fix). Windows and Linux builds are untested in a DAW.

Suggestions are welcome: open an issue on GitHub.
