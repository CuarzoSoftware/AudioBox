# AudioBox

A [CLAP](https://github.com/free-audio/clap) extension that lets audio plug-ins show their user
interface with [Kay](https://github.com/CuarzoSoftware/Kay), Cuarzo's GUI toolkit, inside the host's
own window.

CLAP plug-ins on Linux draw their interface in an X11 window the host gives them (CLAP's `gui`
extension). With `kay-ui` the host gives them a Kay node instead: the plug-in adds whatever nodes it
wants to it, and the host shows it surrounded by its own controls (title bar, bypass, presets...),
like Logic's plug-in windows. No X11, no second toolkit, the same look as the host.

It's an ordinary CLAP extension, so:

- A plug-in that has it is still a normal `.clap` file. Hosts that don't know `kay-ui` load it as
  usual and show its parameters themselves (or its `gui` interface, if it has one too).
- Hosts that know it load every other CLAP plug-in as usual: prebuilt packages from any
  distribution work unchanged.
- There's nothing to link: the extension is one C header, `include/audiobox/kay-ui.h`.

## How it works

```c
static const char CLAP_EXT_KAY_UI[] = "org.cuarzo.audiobox.kay-ui/1";

typedef struct clap_plugin_kay_ui {
   uint64_t kay_version;                                     // CZ_KAY_VERSION it was built with
   bool (*create)(const clap_plugin_t *, void *parent);      // parent: a CZ::AKNode*
   void (*destroy)(const clap_plugin_t *);
   bool (*get_size)(const clap_plugin_t *, uint32_t *w, uint32_t *h);
   bool (*can_resize)(const clap_plugin_t *);
} clap_plugin_kay_ui_t;

typedef struct clap_host_kay_ui {
   bool (*request_resize)(const clap_host_t *, uint32_t w, uint32_t h);
} clap_host_kay_ui_t;
```

1. The host asks the plug-in for the extension (`plugin->get_extension(plugin, CLAP_EXT_KAY_UI)`).
2. It checks that the plug-in was built with a Kay compatible with its own
   (`clap_kay_ui_compatible()`): Kay is C++ without a stable ABI yet.
3. It calls `create()` with a node of its window; the plug-in builds its interface in it. It calls
   `destroy()` before the window goes away.

Plug-ins run in the host's process, so they share its Kay: the same `libcz-kay`, `AKApp`, scene,
theme and event loop. A plug-in never creates an `AKApp` or runs a loop; timers (`CZTimer`) and
signals work as in any Kay app.

The interface talks to the audio processing as any CLAP plug-in's does: through the plug-in's own
state and its parameters. A parameter changed in the interface reaches the host as
`CLAP_EVENT_PARAM_VALUE` events from `process()` or `params.flush()`, between gesture begin and end
events while the user drags.

Every function of the extension is called on the main thread (the thread running Kay).

## Example: Gain

`examples/gain`: a stereo gain with a knob (drag it up and down, Shift for finer steps, the wheel,
a double click resets it) and a level meter, drawn with Skia in Kay nodes. Its one parameter is
automatable and saved with the host's project.

## Example: EQ

`examples/eq`: ABEQ, a parametric equalizer with up to 24 bands, its curve drawn over a
real-time spectrum analyzer.

- **Bands**: Bell, Low/High Shelf, Low/High Cut (6 to 96 dB/oct, and Brickwall in Linear Phase),
  Notch, Band Pass, Tilt Shelf, Flat Tilt and All Pass. Each one processes both channels, Left,
  Right, Mid or Side.
- **Processing**: Zero Latency (minimum phase IIR, optionally oversampled 2x, 4x or 8x), Natural
  Phase (the IIR plus a short FIR correcting its phase towards the analog prototype, 5 ms) or
  Linear Phase (FIR, Low to Maximum resolution: 4096 to 131072 taps). It reports its latency.
- Gain scale, Auto Gain, output gain and pan, polarity inversion and a bypass that keeps the
  latency.

The interface: double click the display to add a band, drag it (Shift for fine steps, Alt to keep
one axis), the wheel for its Q (its slope for cuts, Ctrl for its gain), Alt-click to bypass it, a
right click for its menu, Delete to remove it. The selected band's controls float under it.

How it's made:

- The IIR filters are cascades of analog prototypes (Butterworth cuts and shelves, RBJ-style bells)
  turned into biquads matched to the analog response, without the bilinear transform's cramping
  near Nyquist: Martin Vicanek, *Matched Second Order Digital Filters* (2016). They run in double
  precision, two channels per SIMD register, with coefficients that glide smoothly.
- Oversampling: Laurent de Soras' [HIIR](http://ldesoras.free.fr/prod.html) polyphase half-band
  filters (`third_party/hiir`, from [unevens/hiir](https://github.com/unevens/hiir)).
- Natural and Linear Phase design their FIRs off the audio thread from the bands' analog response
  and run them with a uniformly partitioned overlap-save convolution on
  [PFFFT](https://github.com/marton78/pffft) (`third_party/pffft`), its cost spread across blocks.
  Left/Right and Mid/Side bands form a single 2x2 filter, so mixing them costs no extra latency.

`meson test` (the `eq` test) measures every mode's response against the analog curves and reports
its CPU use.

## Example: Comp

`examples/comp`: ABComp, a compressor laid out like FabFilter Pro-C 3. Its level display
scrolls the input, the output and the gain change, next to a knee display and meters.

- **Fourteen styles**. Modern: Clean, Versatile, Smooth, Punch, Upward and TTM. Classic: Op-El,
  Vari-Mu, Classic and Opto. Utility: Vocal, Mastering, Bus and Pumping. Each style chooses:
  - peak or RMS detection;
  - feedforward or feedback;
  - how the knee, the attack and the release depend on the program;
  - opto or pumping releases.

  TTM splits the signal into three bands and compresses each of them up and down.
- **Threshold, ratio, knee and range**:
  - Threshold goes from -60 to 0 dB, and Auto Threshold follows the program's loudness.
  - Ratio goes up to ∞:1, the knee up to 72 dB, and Range limits the gain change.
- **Timing**: attack (0.005 to 250 ms), release (with Auto Release), lookahead up to 20 ms and hold.
- **Side chain**:
  - internal or external (a second, stereo input port), with its own level and audition;
  - a six band EQ made of ABEQ's filters;
  - stereo link from 0 to 100%, and beyond into mid/side (Mid, Side, M>S, S>M).
- **Character**: Tube, Diode or Bright saturation, with Drive, before or after the compression.
- **Output**:
  - wet gain, with a mid/side balance and Auto Gain;
  - dry gain for parallel compression, which stays in phase with the wet signal even when oversampled;
  - input and output gain;
  - oversampling (2x, 4x or 8x);
  - a bypass that keeps the latency.

The interface:

- Drag the knobs and sliders (Shift for fine steps), use the wheel, or double click for the default.
- Drag the threshold line. In the knee display, drag across for the threshold and up and down for
  the ratio.
- The ring around Wet Gain is its mid/side balance.
- In the side chain EQ, double click to add a band and drag it. Use the wheel for its Q, a right
  click for its shape and slope, Alt-click to bypass it, and Delete to remove it.

How it's made:

- The gain computer works in dB with a quadratic soft knee, and its ballistics run on the gain:
  Giannoulis, Massberg & Reiss, *Digital Dynamic Range Compressor Design — A Tutorial and Analysis*
  (JAES, 2012).
- Feedback styles detect on the output and keep their slope stable.
- Lookahead delays the audio and takes a moving minimum of the wanted gain.
- The oversampled gain is delayed to land with the upsampled audio, and the dry signal goes through
  the same oversampler as the wet signal.

`meson test` (the `comp` test) checks the static curves, the lookahead, the reported latency (and
that bypass nulls against the delayed input), the null between wet and dry, TTM's crossovers and
the stereo link modes, and that every style and character stays finite. It also reports their CPU
use.

## Example: Sat

`examples/sat`: ABSat, a multiband saturation laid out like FabFilter Saturn 2. Its display
shows the spectrum with the bands side by side, each with its level button, and the crossovers with
their slope buttons.

- **Bands**:
  - up to six, split by Linkwitz-Riley crossovers (6, 12, 24 or 48 dB/oct);
  - the bands below each crossover go through its all-pass, so the bands always add up flat;
  - solo, mute and bypass for each band.
- **25 styles**, each with its own filtering around the nonlinearity:
  - Tube: Subtle, Clean, Warm, Heavy;
  - Tape: Subtle, Clean, Warm, Worn (pre and de-emphasis, a head bump, high frequency loss,
    a lagging hysteresis-like loop, under-bias);
  - Saturation: Subtle, Gentle, Heavy;
  - Transformer: Subtle, Gentle, Warm (the lows saturate harder);
  - Amp: Clean, Crunchy, British, American, Screaming, Smooth Lead (two gain stages with a tone
    stack between them, and a cabinet);
  - FX: Smudge, Breakdown, Foldback, Rectify, Destroy.
- **Per band**:
  - Drive, with a left/right or mid/side balance ring. Its level change is compensated, so it
    changes the character more than the loudness.
  - Feedback, tuned by a frequency (it fades out once the input stops, unless Unrestricted
    Feedback is on).
  - Dynamics: pumping compression to the right, gating to the left.
  - Tone: bass, mid, treble and presence.
  - Level, with its own balance ring, and Mix.
- **Modulation**:
  - two LFOs (seven shapes, free or synced to the host's tempo, with a phase);
  - two envelope followers (attack, release, gain, envelope or transient mode);
  - 16 slots.
- **Global**: input, output, mix, stereo or mid/side processing, and 2x, 4x or 8x oversampling.
  Everything runs oversampled, crossovers and dry signal included, so mixing never shifts phases.
  A bypass that keeps the latency.

The interface:

- **Bands**: click a band for its controls. Drag its level button (Alt: its drive), or use the
  wheel over it. Drag a crossover or click its slope. Hover the top edge and click + to split a
  band there.
- **Modulation**: drag a source's handle onto a knob, a level button or a crossover. Alt-drag the
  target (or use Alt and the wheel) to set the amount. Right click it to invert or remove it.

`meson test` (the `sat` test) checks:

- the crossovers add up flat for every slope and number of bands;
- a band switched off, Mix at 0 % and Bypass null against the input delayed by the latency;
- a band's dry signal and the global dry signal stay in phase;
- the drive compensation, and that the subtle styles stay clean at 0 % drive;
- feedback stays bounded, and dies away once the input stops;
- an LFO on a band's level moves the output;
- every style stays finite, oversampled or not. It also reports their CPU use.

## Example: Verb

`examples/verb`: ABVerb, an algorithmic reverb laid out like FabFilter Pro-R 2. Its display
shows the spectrum, the decay rate EQ (blue) and the post EQ (yellow).

- **The reverb**: a feedback delay network of 16 modulated lines mixed by a Hadamard matrix. Each
  line's absorption filter removes exactly what the decay time asks for at each frequency. It is a
  gain and ten octave bells, fitted with an interaction matrix (after Välimäki and Liski's
  "Accurate Cascade Graphic Equalizer" and Prawda, Schlecht and Välimäki's "Improved Reverberation
  Time Control for Feedback Delay Networks"). The decay the display draws is the decay you hear.
- **Styles**: Modern (clean and dense), Vintage (band-limited, more modulation, a little grit) and
  Plate (allpasses in the loop, dense from the start, no early reflections).
- **Controls**:
  - Space: the room (from a small room to a cathedral) and its decay, from 0.2 to 10 seconds.
  - Decay Rate: 25 % to 400 % of that decay.
  - Predelay: up to 500 ms, or synced to the host's tempo (1/4 to 1/32), with an offset.
  - Character: from transparent to a chorus-like movement, with more early reflections.
  - Brightness: the balance between the low and the high decay.
  - Distance: close and bright early reflections, or a later, more diffuse build-up.
  - Thickness: denser diffusion and saturation in the loop.
  - Stereo Width (0 to 150 %), Ducking under the input, Auto Gate (with a hold time), Freeze and
    Mix.
- **Decay rate EQ**: six bands (bell, shelves, notch) that set the decay per frequency.
- **Post EQ**: six of ABEQ's bands on the reverb (cuts, shelves, bells and more, each on
  stereo, left, right, mid or side), with an optional automatic gain.
- **Analyzer**: the reverb and the output, or the input and the output. The reverb's spectrum falls
  as fast as the reverb decays at each frequency.
- **Global**: input and output gain, output pan, bypass. No latency.

The interface: click the blue line to add a decay rate band there, and double click elsewhere to
add a post EQ band. Drag a band's dot, use the wheel over it for its Q (a cut's slope), Alt click it
to switch it off, right click it for its shape, and press Delete to remove the selected band.

`meson test` (the `verb` test) checks:

- the decay time measured per frequency (Schroeder's backward integration) follows the one drawn,
  for each style, with Decay Rate, Brightness and decay rate EQ bands;
- Mix at 0 % and Bypass give the input back;
- the predelay, free and synced, delays the reverb's start;
- Freeze holds the tail, Width at 0 % is mono, ducking lowers the reverb under the input, and the
  auto gate cuts it after its hold time;
- extreme settings, moving while they play, stay finite. It also reports each style's CPU use.

## Example: Limit

`examples/limit`: ABLimit, a mastering limiter laid out like FabFilter Pro-L 2. Its display
scrolls the input, the output and the gain reduction (red, from the top, with its peaks labelled),
with the short-term loudness as a line.

- **The limiter**: two stages. A release stage follows the level with the style's attack and
  release, and a transient stage catches what is left within the lookahead: a running maximum over
  the lookahead window smoothed by two box filters, so its gain is already down when the peak
  arrives and the output never passes the ceiling (after Signalsmith Audio's article on lookahead
  limiters).
- **Styles**: Transparent, Punchy, Dynamic, Allround, Aggressive, Modern, Bus and Safe. Each sets
  how much each stage does, how fast it releases, whether the release adapts to the material and
  how much it clips.
- **Controls**: Gain (Alt dragging lowers Output by the same amount), Output (the ceiling), Lookahead
  (0 to 5 ms), Attack, Release, and Channel Link for transients and for the release.
- **True Peak Limiting**: a second limiter on the 4× interpolated signal (ITU-R BS.1770's filter),
  so the true peak a BS.1770 meter reads stays at the ceiling.
- **Oversampling** (off, 2×, 4×, 8×), Filter DC, Side Chain triggering from the second input,
  Unity Gain (listen at the input's level) and Audition (hear only what the limiter removes).
- **Dither**: TPDF dither to 24, 22, 20, 18 or 16 bits with Basic, Optimized or Weighted noise
  shaping.
- **Meters**: peak and RMS levels with holds, the gain reduction, the 16/32/48 dB or K-12/K-14/K-20
  scales, or loudness (BS.1770 and EBU Tech 3342): momentary, short term, integrated, range and
  true peak, against a target (-9, -14, -23 or -24 LUFS). Click a readout to reset it.
- **Global**: bypass. The latency is constant for each oversampling and true peak setting, and
  reported to the host.

`meson test` (the `limit` test) checks:

- the sample peak never passes the ceiling, for every style, oversampling and lookahead;
- with True Peak Limiting, the BS.1770 true peak stays at the ceiling, for loud and bright material
  and for a sine at a quarter of the sample rate;
- the reported latency is the measured one, and under the ceiling the output is the input;
- Unity Gain, Audition, Bypass and dither (on the 16-bit grid);
- the loudness meters against a known level, and the true peak meter against BS.1770's;
- extreme settings stay finite. It also reports each style's CPU use.

## Example: Delay

`examples/delay`: ABDelay, a tape delay laid out like FabFilter Timeless 3. Its delay display
shows the tape itself: what was written to each channel scrolls from the write head to the taps,
with the main tap and its repeats as bright lines. Its filter display shows up to six filters over
the wet signal's spectrum.

- **The delay**: two lines (left and right, or mid and side), free (5 ms to 2 s) or synced to the
  host's tempo (1/64 to 4 bars, with an offset from 50 % to 200 % that catches dotted and triplet
  values). The time can be panned, up to 400 % on one side. In Tape mode the read heads glide when
  the time changes, so the pitch bends like a tape echo. Stretch mode crossfades to a second head
  instead, so the pitch never changes.
- **Feedback**: up to 200 %, held by an internal saturation. Feedback pan, cross feedback, polarity
  per channel, ping-pong (from the left or the right), and Freeze, which loops what the tape holds.
- **In the loop**, before the signal goes back on the tape:
  - Drive (the input up to 18 dB hotter into the saturation; the loop's gain stays the
    feedback's);
  - Pitch, an octave down to an octave up, mirrored on the right if asked, in the loop (climbing
    with each repeat) or after it. Its grains are lined up by cross-correlation, as WSOLA does, so
    tones stay pure;
  - Diffuse, from a blur to a reverb-like wash;
  - Lo-Fi, a lower sample rate and fewer bits;
  - the filters, serial, parallel or per channel. Low pass, high pass and band pass are resonant,
    in ten styles that saturate; most can self-oscillate (Auto Mute Self-Osc stops that when the
    input goes silent). Bell, shelf and notch are clean.
- **Taps**: up to 15 more, each at a fraction of the delay time, with its own level and pan.
- **Output**: Dynamics on the wet signal (gating below 0, pumping compression above), stereo width,
  wet level and pan, mix, input and output gain and pan, bypass. No latency.
- **Modulation**:
  - two XLFOs, 16-step sequences with glide and curves, free or synced;
  - an envelope generator, triggered by the input, the side chain or MIDI notes;
  - an envelope follower (envelope or transient);
  - a MIDI source (velocity, pitch bend, mod wheel, aftertouch, any controller);
  - an XY pad or slider.

  They drive up to 32 slots, connected by dragging a source's handle onto a control.

The interface:
- **Delay display**: drag the main tap's line to set the delay time.
- **Taps**: with TAPS on, double click to add a tap, drag it (Ctrl: its pan), and Alt click to
  remove it.
- **Filter display**: double click to add a filter. Where you click sets the shape: a high pass at
  the left edge, a low pass at the right, a notch at the bottom, a bell elsewhere. Drag a filter's
  dot (Ctrl: its pan). The wheel sets its Q (low and high pass: the slope). Alt click switches it
  off, right click opens its menu, and Delete removes it.

`meson test` (the `delay` test) checks:

- echoes land at the delay time (free, synced with an offset, panned) at the feedback's level;
  ping-pong, cross feedback and polarity send them where they say;
- Freeze repeats the loop exactly; Mix at 0 % and Bypass give the input back; 200 % feedback stays
  bounded; Drive at 100 % leaves the loop's gain alone;
- Tape bends the pitch while the time changes and Stretch doesn't; Pitch shifts by its semitones;
  with Pitch on, the echo still lands at the delay time;
- each filter shape, measured in the loop, matches the response the display draws; a resonant style
  self-oscillates at the top of Q, and Auto Mute stops it;
- extra taps, an XLFO on the time, the EG from MIDI, mid/side and width;
- every effect on at once, while it moves, stays finite. It also reports the CPU use.

The examples share `examples/common`:

- what every plug-in does: its CLAP functions, parameter edits and saved state (`Plugin.h`);
- fonts, text, icons, knobs and the pop-up menu (`Ui.h`);
- the queue of parameter edits sent to the host, and the state's stream helpers (`Clap.h`).

## Example: Sampled Piano

`examples/sampled-piano`: ABSampledPiano, a sampled grand piano. It plays the
[Salamander Grand Piano V3](https://github.com/sfzinstruments/SalamanderGrandPiano): a Yamaha C5
recorded by Alexander Holm, sampled in minor thirds with 16 velocity layers, chromatic hammer
noises, three layers of string resonance and pedal noises. The samples are licensed under
[CC-BY 3.0](https://creativecommons.org/licenses/by/3.0/), and the interface credits them.

**The samples aren't part of AudioBox.** The first time its interface opens, the plug-in downloads them, with a progress bar on the piano: 641 FLAC
files, 748 MB, from the repository pinned to one commit, with every file's size checked. They go
into `$XDG_DATA_HOME/audiobox/salamander-grand-piano-v3` (or `$AUDIOBOX_PIANO_SAMPLES`), once for
every instance. The download uses the system's libcurl, loaded at run time, or the `curl` command
if libcurl is missing. If it's interrupted, the next one picks up where it stopped. FLAC is decoded
with [dr_flac](https://github.com/mackron/dr_libs) (`third_party/dr_libs`).

- **Streaming**: each note's first 16384 frames, and the short samples whole, are kept in memory as
  16-bit frames scaled to the sample's peak (about 73 MB). A thread decodes the rest of each playing
  note from its file into the voice's ring, ahead of it. If the disk falls behind, the voice waits
  and the underrun is counted. When the host renders offline (CLAP's render extension), the
  processing waits for the disk instead.
- **Touch**: the layer comes from the velocity, as in Salamander's SFZ. Dynamics is the SFZ's
  amp_veltrack (73 %) and Touch is a velocity curve. Fast Attack starts each sample at its attack
  (Jeff Learman's offsets), which removes up to 55 ms of lead-in.
- **Dampers**: a key's strings ring while it's held. The sustain pedal (CC 64) lifts all the
  dampers; between half and full pedal they touch the strings gradually (half pedaling). The
  sostenuto (CC 66) holds the dampers of the keys that were down when it went down. The keys from
  F#6 up have no dampers. When a damper falls, the strings stop over Release.
- **Una corda** (CC 67): softer, on a lower layer.
- **Noises**:
  - the key's mechanism as it comes up (Hammers);
  - the strings' resonance as their damper falls, in Salamander's three layers (Strings);
  - the sustain pedal going down and coming up (Pedals).

  Each one fades with how long the note was held (the SFZ's rt_decay).
- **Sympathetic resonance**: 88 string models whose dampers follow the keys and pedals. The rest of
  the piano's sound excites them; a string's own note doesn't.
- **Repeated notes**: the string's previous sound fades over half a second.
- **Polyphony**: when the limit is reached, the quietest notes give way.
- **Tuning**: A4 from 415 to 466 Hz, Transpose of up to an octave either way, and Natural or
  Retuned (Markus Fiedler's corrections).
- **Output**: Brightness (a high shelf), stereo width, the player's or the audience's perspective,
  and volume.

The interface draws a grand piano, seen from the bench: the case, the gilded plate, the strings
(the copper bass strings crossing over the rest) and the dampers. Strings glow and shake as their
notes sound, and the dampers lift with the keys and the sustain pedal. The knobs are grouped by
what they change: touch, dampers, noises, tone, tuning and output. The keys light up as they sound;
click a key to play it (lower on the key is louder) or drag across the keys. The lyre's pedals show
how far down they are; click one to hold it down.

`meson test` (the `sampled-piano` test) works on made-up samples: sines whose pitch and level show which
sample played. It checks:

- the pitch of every key (a region's sample pitched up to a semitone), at 48 and 44.1 kHz;
- that playback doesn't break where the stream takes over from memory;
- the velocity layers and Dynamics;
- the dampers, half pedaling, the sostenuto, and the undamped top keys;
- which noises play when;
- repeated notes, the polyphony limit, Tune, Transpose, Retuned, and Fast Attack;
- the stereo settings, Brightness, and the sympathetic resonance's level and decay;
- all 88 keys at once, with their CPU use.

When the samples are installed, it also loads them and plays the real piano, including a real-time
run with over 100 voices that must not underrun. `sampled-piano-test --download` downloads them first.

## Example: Drums

`examples/drums`: ABDrums, a sampled acoustic drum kit. It plays
[DRSKit](https://github.com/sfzinstruments/DrumGizmo.DRSKit), recorded by the
[DrumGizmo](https://drumgizmo.org) team with DRSDrums (Lars Muldjord, Bent Bisballe Nyeng and
others): a kick, a snare, three toms, a hi-hat, a ride and two crashes, 463 hits in 35 articulations
(sticks and brushes), each recorded by 13 microphones. The kit is licensed under
[CC-BY 4.0](https://creativecommons.org/licenses/by/4.0/), and the interface credits it.

One `audiobox-drums.clap` holds two plug-ins:

- **ABDrums** (`org.cuarzo.audiobox.drums`): one stereo output, the full mix.
- **ABDrums (Multi-Output)** (`org.cuarzo.audiobox.drums.multi`): 11 stereo outputs, one
  per microphone group, for mixing the kit on separate tracks: Overheads (the main port), Kick In,
  Kick Out, Snare Top, Snare Bottom, Tom 1, Tom 2, Tom 3, Hi-Hat, Ride and Room. Each close
  microphone is panned within its port where its piece is (hi-hat left, ride right, the toms from
  left to right), and the overheads and room are stereo, so the ports add up to the stereo mix.

**The kit isn't part of AudioBox.** The first time its interface opens, the plug-in downloads it,
with a progress bar on the kit: 6019 FLAC files, 754 MB, from the repository pinned to one commit,
with every file's size checked, into `$XDG_DATA_HOME/audiobox/drskit` (or
`$AUDIOBOX_DRUMS_SAMPLES`), once for every instance. As with the piano, it uses the system's libcurl
or the `curl` command, and an interrupted download picks up where it stopped. Then it prepares the
kit once: every file is decoded into one cache of 16-bit frames (each file scaled to its peak, its
silent tail cut), with an index that holds every hit's loudness. The FLAC files are deleted after
that; the kit's license and README stay. If the cache is missing or doesn't match, the kit is
downloaded again.

- **Playback**: loading reads the cache through once and maps it. The first 4096 frames of every
  file stay in memory, and a thread touches what each playing hit needs next. The kit's 44.1 kHz
  recordings are resampled to the host's rate (Hermite).
- **Velocity**, as in DrumGizmo: each hit's loudness is measured (the RMS of its first 30 ms on its
  own microphones, the overheads for the crashes). Velocity asks for a loudness between the
  articulation's softest and loudest hits. One of the few nearest hits is picked at random, never
  the one played last, and a gain of up to 3 dB brings it to the loudness asked for. Dynamics scales
  how far velocity reaches; Humanize varies it a little.
- **Pieces**: like Logic's Drum Kit Designer, each piece has its Tune (±12 semitones), Dampen
  (shortens its ring) and Gain. A piece hit again lets its previous sound go: quickly for the drums,
  slowly for the cymbals. Closing the hi-hat (closed or pedal) chokes an open one in about 40 ms.
  Note chokes and polyphonic aftertouch grab the cymbals.
- **Microphones**: the level of each close microphone group, the overheads and the room (with their
  width), and Leak: how much the close microphones hear of the other pieces.
- **Keys**: General MIDI. 36 kick (35 muted), 38 snare (40 muted, 37 side stick), 48/50 Tom 1,
  45/47 Tom 2, 41/43 Tom 3; hi-hat 42 closed, 22 closed edge, 44 pedal, 23 half open, 46 open,
  26 open tip; ride 51, 59 edge, 53 bell, 66 bell edge, 63 muted, 73 chain, 70 bell chain; crashes
  49 and 57 (55 and 52 their tips). Brushes: 71 snare, 69 swirl, 72/74/76 toms, 64/65 hi-hat
  closed/open, 67 ride, 60/62 crashes. The plug-in names its keys (CLAP's note-name extension).
- **Level**: a hard groove peaks near -3 dBFS at the default settings.

The interface draws the kit on a stage: the kick with its logo head, the snare, the toms, the
hi-hat, the ride and two crashes, with chrome hardware and bronze cymbals. Pieces light up and shake
as they sound. Click a piece to play it (the middle is louder; the snare's rim is a side stick, the
ride's bell its bell; Shift opens the hi-hat, Alt plays its pedal); the piece clicked is the one
the side panel edits, next to the microphones and the kit's settings.

`meson test` (the `drums` test) works on a made-up kit: sines whose level shows which hit played and
whose microphones show which piece. It checks the ports (a snare is mostly on Snare Top, the ports
add up to the stereo mix), that velocity picks louder hits, Dynamics, that the same hit never plays
twice in a row, the hi-hat's choke and note chokes, the pitch at 48 kHz and with Tune, Dampen, the
voice limit, and random notes and settings for NaNs. When the kit is installed, it also plays every
key of the real kit, checks the microphones, and renders a hard groove, timing it.
`drums-test --download` downloads and prepares the kit first.

## Example: Synth

`examples/synth`: ABSynth, a polyphonic synthesizer that makes its sounds itself (no samples). It
has three generators. Each one can be any of twelve engines, and they can be layered:

- **Analog**: band-limited waves (PolyBLEP) that morph from sine to triangle, saw and square, pulse
  width, hard sync, a sub oscillator, a wavefolder, drift and up to 16 unison voices. The Supersaw
  model follows the detune and mix curves Adam Szabo measured on the JP-8000.
- **Wavetable**: 16 built-in tables (made with PFFFT, mipmapped per octave) with phase warps.
- **FM**: four operators in eight algorithms, each with its own envelope, ratio and velocity, plus
  feedback and key scaling.
- **Harmonic**: additive synthesis, up to 64 partials shaped by tilt, odd/even, stretch, a formant
  and their own decay.
- **Organ**: tonewheel drawbars with percussion, key click and leakage; pipes; a transistor combo.
- **String**: plucked and struck strings. Extended Karplus-Strong waveguides with a pick position,
  dispersion (allpasses) and loss filters: guitars, bass, harp, harpsichord, clavinet, sitar, banjo
  and koto.
- **Bowed**: violin, viola, cello and double bass. A bowed waveguide with a friction curve and the
  body's main resonances, plus vibrato that starts late.
- **Wind**: flute and pan flute (a jet), clarinet, saxophone and oboe (reeds), trumpet, trombone and
  French horn (lips).
- **Mallet**: modal synthesis of bars, bells, membranes, tines and plates: marimba, vibraphone,
  xylophone, glockenspiel, celesta, tubular and church bells, steel drum, kalimba, music box,
  timpani, crystal, gong and wood block.
- **Piano**: a physical piano. Felt hammers with a nonlinear force, two or three strings per key
  in two polarizations, inharmonicity, dampers, and the noise of the action.
- **Electric Piano**: tines and reeds, with their pickups' nonlinearity (bark, symmetry, bell).
- **Noise**: white, pink, brown, crackle and digital, which can also be pitched.

Each generator has its octave, semitones, fine tuning, level, pan, unison (voices, detune, spread),
velocity and key tracking, and goes to Filter 1, Filter 2, both or neither. The two filters run in
series or in parallel. Each can be a 24 or 12 dB ladder, a diode ladder, a state variable filter
(low pass, band pass, high pass, notch), an MS-20-style low or high pass, a formant filter (vowels)
or a comb. The ladders are zero-delay feedback filters, and Drive saturates inside them.

- **Modulation**: three envelopes (Amp; Env 2 moves the filters' cutoff), three LFOs (seven shapes,
  synced to the host's tempo or free, per voice or global, with delay and smoothing), and a matrix
  of 16 slots. Each slot has a source, a destination, an amount and a "via" source that scales it.
  Sources include velocity, the key, the mod wheel, aftertouch (channel or polyphonic), pitch bend,
  breath, expression, CLAP note expressions, random values and four macros.
- **Playing**: poly, mono or legato, glide (constant time or rate), the bend range, transpose, an
  Analog amount (each voice a little off in pitch, cutoff and envelope times), velocity curve, and High quality, which runs
  the voices at twice the sample rate.
- **Effects**, in this order: body resonance (a synthetic soundboard or instrument body, convolved
  with no latency), drive, chorus (two Juno modes, both together, ensemble, chorus and flanger),
  phaser, rotary speaker, delay (synced, ping-pong), reverb (plate) and EQ.
- **Notes**: CLAP notes with note IDs, note expressions (tuning, volume, pan, brightness, pressure,
  vibrato, expression) and NOTE_END events. MIDI notes, pressure, bend and CCs 1, 2, 11, 64 and 74.

It comes with 142 factory presets in 15 categories: pianos, electric pianos, organs, keys, strings,
brass, woodwinds, mallets and bells, guitars and plucked strings, basses, leads, pads, plucks and
stabs, choirs and voices, and effects and drums. These include classic synthesizer sounds (string
machines, polysynth pads, acid and Reese basses, the Hoover, FM electric pianos and
bells, 808 kicks), each brought to a similar level. The state is saved by parameter name, so
parameters added later don't break saved songs.

The interface has three pages:

- **Synth**: the generators, which change with their type (drawbars for the organ, the four
  operators for FM), next to the filters, the envelopes (drawn as they are set) and the voice
  settings.
- **Modulation**: the LFOs (with their shapes), the macros and the matrix. Destinations are named
  by what the generator's type makes of them.
- **Effects**: one tile per effect.

The top bar has the preset browser (categories, then presets; click one to hear it while you
keep playing), the macros, the volume, a scope and the meter. At the bottom there are a pitch
wheel, a mod wheel and a keyboard. The computer's keyboard plays too: A W S E D F T G Y H U J K O
L, with Z and X to change octave.

`meson test` (the `synth` test) checks:

- the pitch of every model of every engine across its range (pianos within their stretch);
- that every model makes sound, at both qualities, without NaNs;
- legato, voice endings, polyphony and all sound off;
- that every parameter's text reads back;
- every preset: that it sounds and isn't too loud (`synth-test --render <dir>` writes them as WAV
  files);
- the CPU use of 16 voices of the heaviest presets.

## Example: Piano

`examples/piano`: ABPiano, a piano made of physics, no samples. It plays the whole instrument at
once: the 88 keys' strings, hammers and dampers on one soundboard. It follows Bank, Zambon and
Fontana's modal piano ("A Modal-Based Real-Time Piano Synthesizer", IEEE TASLP 2010) and the
coupled-mode description in Modartt's patent (US 7,915,515):

- **Strings as modes**: every partial of a key (n·f0·√(1 + B·n²)) is a decaying complex phasor. The
  one, two or three strings of a key are coupled through the bridge: each partial's coupled system
  is solved for its eigenmodes, so the beating, the two-stage decay (the prompt sound, then the
  aftersound) and una corda come out of the coupling. A second polarization adds to the
  aftersound.
- **Hammers**: a felt mass (F = K·u^p) against the strings' real motion at the strike point, four
  steps per sample while they touch. How loud and how bright a note is, and how long the hammer
  touches the strings, follow from the velocity. A key struck again hits a moving string.
- **Longitudinal vibrations**: the tension's variation drives longitudinal modes (the phantom
  partials and the bass's metallic attack), up to C6.
- **Dampers** per partial: a damper can't stop a partial with a node where it touches (Damper
  Position). The sustain pedal lifts the dampers gradually (half pedaling) and the sostenuto holds
  the ones that were up. The keys above Last Damper have none.
- **Sympathetic resonance**: every undamped string is driven by the bridge, and so are the duplex
  scale's short segments.
- **Soundboard**: the bridges' forces (bass, tenor, treble) go through a modal soundboard as a
  stereo convolution (uniformly partitioned, built on a worker thread). The hammer's knock goes
  through the action into it as well. After the soundboard come the lid, the microphones
  (Player or Audience) and the room (ABVerb's engine).

**Calibration.** The stretch, inharmonicity, decay times (prompt and aftersound, per frequency)
and partial levels were measured from the
[University of Iowa Electronic Music Studios](https://theremin.music.uiowa.edu/MISpiano.html)
recordings of a grand piano: every key at pp, mf and ff. Only numbers derived from the recordings
are part of AudioBox (`Calibration.h`), never the audio. The scripts in `examples/piano/calibration`
build it:

1. `analyze.py` measures each recording: f0 and B from a comb search, and each partial's level and
   two-exponential decay.
2. `build_tables.py` smooths those measurements into tables per key and half octave.
3. `make_header.py` writes `Calibration.h`.
4. `correct.py` closes the loop (analysis by synthesis). `piano-test --calibrate <dir>` renders
   every key as the recordings are named, `analyze.py` measures the renders the same way, and the
   differences become level corrections.

Four models (Grand, Concert Grand, Upright, Fortepiano) change the scale, hammers, soundboard and
case. Eighteen presets cover concert, pop, jazz, felt, honky-tonk, historical temperaments and
more. The parameters follow a modeled piano's usual set: Dynamics and Touch; Tune, Octave
Stretching, Temperament, Unison Width and Condition; Hammer Hardness (and at forte), Strike Point,
Felt, Brightness and the una corda's shift; Sustain, Direct Sound, Aftersound, Inharmonicity,
Sympathetic Resonance, Duplex Scale, Phantom Partials and Soundboard Size; Damper Position, Damping
Time and Last Damper; release, pedal and key noises; Perspective, Stereo Width, Lid, Reverb and
Room; Quality (Eco, Normal and High: how many partials, up to which frequency).

The interface shows the open grand from the bench, with six pages of knobs above it. Strings glow
while they sound, and dampers lift with the keys and pedals. Below it are the keyboard and the
three pedals (click one to hold it).

`meson test` (the `piano` test) checks:

- the tuning of every fifth key, and Tune;
- that every key sounds at three velocities, louder as it's struck harder, without NaNs or
  clipping;
- that harder strikes are brighter;
- dampers, the sustain pedal, half pedaling, the sostenuto and una corda;
- the sympathetic halo, restrikes and every key at once;
- every preset (`piano-test --render <dir>` writes them as WAV files);
- every parameter's text, and the CPU it takes.

## Building

Needs Meson, a C++20 compiler and, for the examples, Kay (`cz-kay`). CLAP's headers come from the
system (`clap-devel`, `clap-dev`...) or, without them, from `third_party/clap`.

```sh
meson setup build
meson compile -C build
meson install -C build     # the examples go to <libdir>/clap (lib/clap on Debian's multiarch)
```

Or copy `build/examples/gain/audiobox-gain.clap`, `build/examples/eq/audiobox-eq.clap`,
`build/examples/comp/audiobox-comp.clap`, `build/examples/sat/audiobox-sat.clap`,
`build/examples/verb/audiobox-verb.clap`, `build/examples/limit/audiobox-limit.clap`,
`build/examples/delay/audiobox-delay.clap`, `build/examples/sampled-piano/audiobox-sampled-piano.clap`,
`build/examples/drums/audiobox-drums.clap`, `build/examples/synth/audiobox-synth.clap` and
`build/examples/piano/audiobox-piano.clap` to `~/.clap`.

Plug-ins find the header through pkg-config (`cz-audiobox`). In the
[Cuarzo](https://github.com/CuarzoSoftware/Cuarzo) tree AudioBox is `subprojects/cz-audiobox`
(`with_audiobox`), built against the Kay built with it.

Hosts: [Levels Pro](https://github.com/CuarzoSoftware/Levels-Pro).

## License

AudioBox is licensed under the GNU Lesser General Public License 2.1 (see `LICENSE`). CLAP's
headers in `third_party/clap` are MIT licensed (see `third_party/clap/LICENSE`), PFFFT
(`third_party/pffft`) is under a BSD-like license (see `third_party/pffft/LICENSE.txt`), HIIR
(`third_party/hiir`) under the WTFPL (see `third_party/hiir/hiir/license.txt`) and dr_flac
(`third_party/dr_libs`) is public domain or MIT-0 (see the end of `dr_flac.h`). The Salamander Grand
Piano's samples, which ABSampledPiano downloads, are Alexander Holm's, under CC-BY 3.0. ABPiano's
calibration tables are measurements of the University of Iowa Electronic Music Studios' piano
recordings; the recordings themselves aren't included. DRSKit, which
ABDrums downloads, is by the DrumGizmo team and DRSDrums (drumgizmo.org), under CC-BY 4.0.
