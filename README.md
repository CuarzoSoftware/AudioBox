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

`examples/eq`: AudioBox EQ, a parametric equalizer with up to 24 bands, its curve drawn over a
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

`examples/comp`: AudioBox Comp, a compressor laid out like FabFilter Pro-C 3. Its level display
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
  - a six band EQ made of AudioBox EQ's filters;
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

The examples' interfaces share `examples/common`:

- fonts, text, icons, knobs, the pop-up menu and modifier keys (`Ui.h`);
- the queue of parameter edits sent to the host, and the state's stream helpers (`Clap.h`).

## Building

Needs Meson, a C++20 compiler and, for the examples, Kay (`cz-kay`). CLAP's headers come from the
system (`clap-devel`, `clap-dev`...) or, without them, from `third_party/clap`.

```sh
meson setup build
meson compile -C build
meson install -C build     # the examples go to <libdir>/clap
```

Or copy `build/examples/gain/audiobox-gain.clap`, `build/examples/eq/audiobox-eq.clap` and
`build/examples/comp/audiobox-comp.clap` to `~/.clap`.

Plug-ins find the header through pkg-config (`cz-audiobox`). In the
[Cuarzo](https://github.com/CuarzoSoftware/Cuarzo) tree AudioBox is `subprojects/cz-audiobox`
(`with_audiobox`), built against the Kay built with it.

Hosts: [Levels Pro](https://github.com/CuarzoSoftware/Levels-Pro).

## License

AudioBox is licensed under the GNU Lesser General Public License 2.1 (see `LICENSE`). CLAP's
headers in `third_party/clap` are MIT licensed (see `third_party/clap/LICENSE`), PFFFT
(`third_party/pffft`) is under a BSD-like license (see `third_party/pffft/LICENSE.txt`) and HIIR
(`third_party/hiir`) under the WTFPL (see `third_party/hiir/hiir/license.txt`).
