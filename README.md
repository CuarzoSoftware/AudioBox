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

## Building

Needs Meson, a C++20 compiler and, for the examples, Kay (`cz-kay`). CLAP's headers come from the
system (`clap-devel`, `clap-dev`...) or, without them, from `third_party/clap`.

```sh
meson setup build
meson compile -C build
meson install -C build     # the examples go to <libdir>/clap
```

Or copy `build/examples/gain/audiobox-gain.clap` to `~/.clap`.

Plug-ins find the header through pkg-config (`cz-audiobox`). In the
[Cuarzo](https://github.com/CuarzoSoftware/Cuarzo) tree AudioBox is `subprojects/cz-audiobox`
(`with_audiobox`), built against the Kay built with it.

Hosts: [Levels Pro](https://github.com/CuarzoSoftware/Levels-Pro).

## License

AudioBox is licensed under the GNU Lesser General Public License 2.1 (see `LICENSE`). CLAP's
headers in `third_party/clap` are MIT licensed (see `third_party/clap/LICENSE`).
