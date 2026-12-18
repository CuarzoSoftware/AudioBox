/*
 * AudioBox Sampled Piano: its sounds, the Salamander Grand Piano V3 (a Yamaha C5 by Alexander Holm, CC-BY 3.0).
 *
 * The plug-in doesn't carry them: on request it downloads them (743 MB of FLAC files, pinned to one
 * commit of the sfzinstruments/SalamanderGrandPiano repository, every file's size checked) into
 * $XDG_DATA_HOME/audiobox/salamander-grand-piano-v3 (or $AUDIOBOX_PIANO_SAMPLES), through the
 * system's libcurl (loaded at run time) or, without it, the curl command. Interrupted downloads go
 * on where they stopped.
 *
 * Once every file is there the library loads: the first HeadFrames of each note (and the short
 * samples whole: hammer noises, string resonances, pedals) decoded into memory as 16-bit frames
 * scaled to each sample's peak (about 80 MB). The rest of each note streams from its file while it
 * plays (Engine's streaming thread, through a Reader).
 *
 * One library serves every instance of the plug-in in a process (Get()).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Piano
{

constexpr int FirstKey { 21 }, LastKey { 108 }; ///< A0 … C8
constexpr int Layers { 16 };                    ///< Velocity layers of the notes
constexpr int NoteRegions { 30 };               ///< Sampled in minor thirds: A0, C1, D#1 … C8
constexpr int HarmRegions { 23 };               ///< String resonances: A0 … D#6 (the keys with dampers)
constexpr int Hammers { 88 };                   ///< Key release noises, one per key
constexpr int HeadFrames { 16384 };             ///< In memory from each streamed note's start
constexpr int Pad { 4 };                        ///< Silent frames after every head (interpolation)
constexpr double SourceRate { 48000.0 };

/// The highest velocity of each layer (Salamander's mapping).
extern const int LayerTop[Layers];

/// Where each note sample's attack starts, in frames (the "Offset" of the SFZ, Jeff Learman's).
extern const int AttackOffset[Layers][NoteRegions];

/// The retuned version's corrections, in cents, per note region (Markus Fiedler's).
extern const int RetuneCents[NoteRegions];

/// The region that plays @p key (FirstKey … LastKey): its sample is pitched from RegionKey().
int NoteRegion(int key) noexcept;
int RegionKey(int region) noexcept;

enum class Kind : uint8_t { Note, Hammer, HarmL, HarmS, HarmV3, PedalDown, PedalUp };

struct Sample
{
    std::string file;          ///< Under Samples/
    Kind kind { Kind::Note };
    int region { 0 };          ///< Note and string resonance regions; the key (hammers); 0 or 1 (pedals)
    int layer { 0 };           ///< 0 … 15 (notes)
    int64_t frames { 0 };      ///< The whole sample
    int headFrames { 0 };      ///< In memory (== frames: all of it)
    float scale { 1.f };       ///< From 16-bit to float
    std::vector<int16_t> head; ///< Interleaved stereo, headFrames + Pad frames

    bool streamed() const noexcept { return headFrames < frames; }
};

/// Reads a streamed sample from where its head ends (on the streaming thread).
class Reader
{
public:
    virtual ~Reader() = default;
    virtual bool open(const Sample &sample, int64_t from) = 0;
    /// Up to @p count frames (interleaved stereo, the sample's scale): how many it read.
    virtual int read(int16_t *frames, int count) = 0;
    virtual void close() = 0;
};

class Library
{
public:
    enum class State { Missing, Downloading, Loading, Ready, Failed };

    /// The process's library (made when first needed, gone when no instance uses it).
    static std::shared_ptr<Library> Get();

    /// $AUDIOBOX_PIANO_SAMPLES, or $XDG_DATA_HOME (~/.local/share)/audiobox/salamander-grand-piano-v3.
    static std::string DefaultDirectory();

    /// A library in @p directory: loads (in the background) when it's complete.
    explicit Library(std::string directory, bool loadNow = true);

    /// For the tests: samples made up by @p generate (left and right of a frame), of @p frames each
    /// (notes), streamed through a reader that calls it.
    using Generator = std::function<void(const Sample &sample, int64_t frame, float &left, float &right)>;
    static std::shared_ptr<Library> Synthetic(Generator generate, int64_t noteFrames, int64_t otherFrames);

    ~Library();

    Library(const Library &) = delete;
    Library &operator=(const Library &) = delete;

    State state() const noexcept { return m_state.load(std::memory_order_acquire); }
    bool ready() const noexcept { return state() == State::Ready; }
    const std::string &directory() const noexcept { return m_directory; }

    /// Whether every file is on disk (with its size).
    bool complete() const;

    /// Starts downloading what's missing (main thread); then it loads.
    void download();
    /// The same, unless a download was started before in this process (the interface opening for
    /// the first time starts it; after a Cancel it waits to be asked).
    void downloadOnce();
    /// Stops a download (what came stays, it goes on from there next time).
    void cancel();

    /// Downloads and loads on this thread (the tests, a command line). @p progress: every half second.
    bool downloadNow(const std::function<void(int64_t done, int64_t total)> &progress = {});
    bool loadNow();

    /* Progress, for the user interface */
    int64_t bytesDone() const noexcept { return m_bytesDone.load(std::memory_order_relaxed); }
    int64_t bytesTotal() const noexcept;
    int filesLoaded() const noexcept { return m_loaded.load(std::memory_order_relaxed); }
    int filesTotal() const noexcept;
    std::string message() const;   ///< Why it failed
    int64_t memoryBytes() const noexcept { return m_memory; }

    /* Ready: what plays (never changes again) */
    const std::vector<Sample> &samples() const noexcept { return m_samples; }
    int note(int region, int layer) const noexcept { return m_note[region][layer]; }
    int hammer(int key) const noexcept { return key >= FirstKey && key <= LastKey ? m_hammer[key - FirstKey] : -1; }
    int harm(Kind kind, int region) const noexcept;
    int pedal(bool down, int which) const noexcept { return down ? m_pedalDown[which & 1] : m_pedalUp[which & 1]; }

    /// A reader for the streaming thread.
    std::unique_ptr<Reader> reader() const;

private:
    Library() = default;
    void catalog();
    void startLoading();
    bool load();
    bool fetch();
    void fail(const std::string &why);
    void join();

    std::string m_directory;
    std::atomic<State> m_state { State::Missing };
    std::atomic<bool> m_cancel { false };
    std::atomic<bool> m_started { false };
    std::atomic<int64_t> m_bytesDone { 0 };
    std::atomic<int> m_loaded { 0 };
    int64_t m_memory { 0 };
    mutable std::mutex m_mutex;
    std::string m_message;
    std::thread m_worker;

    std::vector<Sample> m_samples;
    int m_note[NoteRegions][Layers] {};
    int m_hammer[Hammers] {};
    int m_harm[3][HarmRegions] {};
    int m_pedalDown[2] { -1, -1 }, m_pedalUp[2] { -1, -1 };

    Generator m_generator; // Synthetic libraries
};

}
