/*
 * AudioBox Drums: its sounds, DRSKit (the DrumGizmo team and DRSDrums, CC-BY 4.0).
 *
 * The plug-in doesn't carry them: on request it downloads them (754 MB of FLAC files: 463 hits, each
 * recorded by 13 microphones, pinned to one commit of the sfzinstruments/DrumGizmo.DRSKit repository,
 * every file's size checked) into $XDG_DATA_HOME/audiobox/drskit (or $AUDIOBOX_DRUMS_SAMPLES), through
 * the system's libcurl (loaded at run time) or, without it, the curl command. Interrupted downloads go
 * on where they stopped.
 *
 * Then it prepares the kit once ("Preparing"): every file decoded into one cache file of 16-bit
 * frames (each file scaled to its peak, its tail cut where the hit has died away: 72 dB below its
 * loudest microphone), with an index (where each file is, its length and scale, and each hit's
 * loudness, measured on its own microphones). The FLAC files are deleted after it (the license and the
 * kit's README stay).
 *
 * Loading reads the cache through once (so it's in memory) and maps it; the first HeadFrames of every
 * file are also copied into the process's memory. The processing reads the rest straight from the
 * mapping, its streaming thread touching what each playing hit will need next (prefetch()).
 *
 * Velocity picks a hit by loudness (like DrumGizmo): the hits of each articulation are sorted by it.
 *
 * One kit serves every instance of the plug-in in a process (Get()).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Manifest.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Drums
{

constexpr double SourceRate { 44100.0 };
constexpr int HeadFrames { 4096 }; ///< In the process's memory from each file's start
constexpr int Pad { 4 };           ///< Silent frames after every file (interpolation)

/// The microphones (MicFiles' order).
namespace Mic
{
    enum : int { OHL, OHR, KickIn, KickOut, SnareTop, SnareBottom, Tom1, Tom2, Tom3, HiHat, Ride, RoomL, RoomR, Count };
}

/// The kit's pieces.
namespace Piece
{
    enum : int { Kick, Snare, Tom1, Tom2, Tom3, HiHat, Ride, Crash1, Crash2, Count };
}

/// A piece's name ("Kick", "Hi-Hat", "Crash 1"…).
const char *PieceName(int piece) noexcept;

/// Whether @p mic is one of @p piece's own (close) microphones. Overheads and room: every piece's.
bool OwnMic(int piece, int mic) noexcept;
/// Whether @p mic is a close microphone (not the overheads' nor the room's).
bool CloseMic(int mic) noexcept;

/// How a piece is played (what the keys pick).
struct Articulation
{
    const char *file;      ///< Its folder in the kit (Manifest)
    const char *name;      ///< "Hi-Hat Open"
    int piece;
    bool hatOpen;          ///< The hi-hat open (closing it chokes it)
    bool hatClosing;       ///< Closes the hi-hat (closed, pedal)
    bool brush;
};

constexpr int Articulations { ArticulationCount };
extern const Articulation ArticulationInfo[Articulations];

/// The articulation a key plays (-1: none), and a key's name.
int ArticulationOfKey(int key) noexcept;
const char *KeyName(int key) noexcept;
/// The keys that play something, in order (for the note names).
const std::vector<int> &PlayedKeys();
/// The key that plays an articulation first (the interface's clicks).
int KeyOfArticulation(int articulation) noexcept;

/// One microphone of one hit.
struct Track
{
    int64_t offset { 0 };     ///< In the cache, in frames
    int32_t frames { 0 };     ///< 0: silent (nothing kept)
    float scale { 1.f };      ///< From 16-bit to float
    const int16_t *head { nullptr }; ///< Its first min(frames, HeadFrames) + Pad frames, in memory
    const int16_t *data { nullptr }; ///< All of it (+ Pad), in the mapping
};

struct Hit
{
    int articulation { 0 };
    float power { -100.f };   ///< dB: its loudness on its own microphones
    Track mics[Mic::Count];
};

class Kit
{
public:
    enum class State { Missing, Downloading, Preparing, Loading, Ready, Failed };

    /// The process's kit (made when first needed, gone when no instance uses it).
    static std::shared_ptr<Kit> Get();

    /// $AUDIOBOX_DRUMS_SAMPLES, or $XDG_DATA_HOME (~/.local/share)/audiobox/drskit.
    static std::string DefaultDirectory();

    /// A kit in @p directory: loads (in the background) when it's prepared, prepares when it's downloaded.
    explicit Kit(std::string directory, bool loadNow = true);

    /**
     * For the tests: hits made up by @p generate (a microphone's frame), @p hits per articulation, of
     * @p frames each, with @p power (dB) as their loudness, in memory.
     */
    using Generator = std::function<float(int hit, int mic, int64_t frame)>;
    using Power = std::function<float(int hit)>;
    static std::shared_ptr<Kit> Synthetic(Generator generate, Power power, int hits, int frames);

    ~Kit();

    Kit(const Kit &) = delete;
    Kit &operator=(const Kit &) = delete;

    State state() const noexcept { return m_state.load(std::memory_order_acquire); }
    bool ready() const noexcept { return state() == State::Ready; }
    const std::string &directory() const noexcept { return m_directory; }

    /// Whether the cache is there and valid (or every FLAC file, with its size).
    bool prepared() const;
    bool downloaded() const;

    /// Starts downloading what's missing (main thread); then it prepares and loads.
    void download();
    /// The same, unless a download was started before in this process (the interface opening for
    /// the first time starts it; after a Cancel it waits to be asked).
    void downloadOnce();
    /// Stops a download (what came stays, it goes on from there next time).
    void cancel();

    /// Downloads, prepares and loads on this thread (the tests). @p progress: every half second.
    bool downloadNow(const std::function<void(int64_t done, int64_t total)> &progress = {});
    bool loadNow();

    /* Progress, for the user interface */
    int64_t bytesDone() const noexcept { return m_bytesDone.load(std::memory_order_relaxed); }
    int64_t bytesTotal() const noexcept { return ManifestBytes; }
    double progress() const noexcept { return m_progress.load(std::memory_order_relaxed); } ///< Preparing, loading: 0 … 1
    std::string message() const; ///< Why it failed
    int64_t memoryBytes() const noexcept { return m_memory; }  ///< The heads
    int64_t cacheBytes() const noexcept { return m_cacheBytes; }

    /* Ready: what plays (never changes again) */
    const std::vector<Hit> &hits() const noexcept { return m_hits; }
    /// An articulation's hits, softest first.
    const std::vector<int> &byPower(int articulation) const noexcept { return m_byPower[articulation]; }

    /// Brings frames [from, from + count) of a hit's microphone into memory (the streaming thread).
    void prefetch(const Track &track, int64_t from, int64_t count) const noexcept;

private:
    Kit() = default;
    void startWorker(bool fetchFirst);
    bool fetch();
    bool prepare();
    bool load();
    bool readIndex();
    void fail(const std::string &why);
    void join();
    void unmap();
    std::string cachePath() const;
    std::string indexPath() const;

    std::string m_directory;
    std::atomic<State> m_state { State::Missing };
    std::atomic<bool> m_cancel { false };
    std::atomic<bool> m_started { false };
    std::atomic<int64_t> m_bytesDone { 0 };
    std::atomic<double> m_progress { 0.0 };
    int64_t m_memory { 0 }, m_cacheBytes { 0 };
    mutable std::mutex m_mutex;
    std::string m_message;
    std::thread m_worker;

    std::vector<Hit> m_hits;
    std::vector<int> m_byPower[Articulations];
    std::vector<int16_t> m_heads;
    std::vector<int16_t> m_memoryData; // Synthetic kits: the "cache"
    void *m_map { nullptr };
    size_t m_mapSize { 0 };
};

}
