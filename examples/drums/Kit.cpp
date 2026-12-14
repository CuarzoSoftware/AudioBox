/*
 * AudioBox Drums: its sounds (see Kit.h).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Kit.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wcast-function-type"
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_WCHAR
#include <dr_flac.h>
#pragma GCC diagnostic pop

extern char **environ;

namespace Drums
{

/* --------------------------------------------- The kit ------------------------------------------- */

namespace
{

const char *const PieceNames[Piece::Count] { "Kick", "Snare", "Tom 1", "Tom 2", "Tom 3", "Hi-Hat", "Ride", "Crash 1", "Crash 2" };

struct KeyInfo
{
    int key;
    const char *articulation; // Manifest folder
    const char *name;
};

// General MIDI first, then the kit's own articulations, then the brushes (DRSKit's whiskers)
const KeyInfo Keys[] {
    { 35, "Kdrum_with_contact", "Kick Muted" },
    { 36, "Kdrum_without_contact", "Kick" },
    { 37, "Snare_rim", "Side Stick" },
    { 38, "Snare", "Snare" },
    { 40, "Snare_rest", "Snare Muted" },
    { 41, "Tom3", "Tom 3" },
    { 43, "Tom3", "Tom 3" },
    { 45, "Tom2", "Tom 2" },
    { 47, "Tom2", "Tom 2" },
    { 48, "Tom1", "Tom 1" },
    { 50, "Tom1", "Tom 1" },
    { 42, "Hihat_closed", "Hi-Hat Closed" },
    { 22, "Hihat_closed_shank", "Hi-Hat Closed Edge" },
    { 44, "Hihat_foot", "Hi-Hat Pedal" },
    { 23, "Hihat_semi_open", "Hi-Hat Half Open" },
    { 46, "Hihat_open", "Hi-Hat Open" },
    { 26, "Hihat_open_tip", "Hi-Hat Open Tip" },
    { 51, "Ride_tip", "Ride" },
    { 59, "Ride_shank", "Ride Edge" },
    { 53, "Ride_tip_bell", "Ride Bell" },
    { 66, "Ride_shank_bell", "Ride Bell Edge" },
    { 63, "Ride_rest", "Ride Muted" },
    { 73, "Ride_tip_chain", "Ride Chain" },
    { 70, "Ride_tip_bell_chain", "Ride Bell Chain" },
    { 49, "Crash_left_shank", "Crash 1" },
    { 55, "Crash_left_tip", "Crash 1 Tip" },
    { 57, "Crash_right_shank", "Crash 2" },
    { 52, "Crash_right_tip", "Crash 2 Tip" },
    { 71, "Snare_whisker", "Snare Brush" },
    { 69, "Snare_circle_whisker", "Snare Brush Swirl" },
    { 72, "Tom1_whisker", "Tom 1 Brush" },
    { 74, "Tom2_whisker", "Tom 2 Brush" },
    { 76, "Tom3_whisker", "Tom 3 Brush" },
    { 64, "Hihat_closed_whisker", "Hi-Hat Closed Brush" },
    { 65, "Hihat_open_whisker", "Hi-Hat Open Brush" },
    { 67, "Ride_whisker", "Ride Brush" },
    { 60, "Crash_left_whisker", "Crash 1 Brush" },
    { 62, "Crash_right_whisker", "Crash 2 Brush" },
};

struct KeyTable
{
    int articulation[128];
    const char *name[128];
    int firstKey[Articulations];
    std::vector<int> played;

    KeyTable()
    {
        std::fill(std::begin(articulation), std::end(articulation), -1);
        std::fill(std::begin(name), std::end(name), nullptr);
        std::fill(std::begin(firstKey), std::end(firstKey), -1);

        for (const KeyInfo &k : Keys)
            for (int a = 0; a < Articulations; a++)
                if (!std::strcmp(ArticulationInfo[a].file, k.articulation))
                {
                    articulation[k.key] = a;
                    name[k.key] = k.name;

                    if (firstKey[a] < 0) // Keys lists each articulation's main key first
                        firstKey[a] = k.key;

                    break;
                }

        for (int key = 0; key < 128; key++)
            if (articulation[key] >= 0)
                played.push_back(key);
    }
};

const KeyTable &Table()
{
    static const KeyTable table;
    return table;
}

}

// The order of ManifestArticulations
const Articulation ArticulationInfo[Articulations] {
    { "Kdrum_without_contact", "Kick", Piece::Kick, false, false, false },
    { "Kdrum_with_contact", "Kick Muted", Piece::Kick, false, false, false },
    { "Snare", "Snare", Piece::Snare, false, false, false },
    { "Snare_rest", "Snare Muted", Piece::Snare, false, false, false },
    { "Snare_rim", "Side Stick", Piece::Snare, false, false, false },
    { "Snare_whisker", "Snare Brush", Piece::Snare, false, false, true },
    { "Snare_circle_whisker", "Snare Brush Swirl", Piece::Snare, false, false, true },
    { "Tom1", "Tom 1", Piece::Tom1, false, false, false },
    { "Tom2", "Tom 2", Piece::Tom2, false, false, false },
    { "Tom3", "Tom 3", Piece::Tom3, false, false, false },
    { "Tom1_whisker", "Tom 1 Brush", Piece::Tom1, false, false, true },
    { "Tom2_whisker", "Tom 2 Brush", Piece::Tom2, false, false, true },
    { "Tom3_whisker", "Tom 3 Brush", Piece::Tom3, false, false, true },
    { "Hihat_closed", "Hi-Hat Closed", Piece::HiHat, false, true, false },
    { "Hihat_closed_shank", "Hi-Hat Closed Edge", Piece::HiHat, false, true, false },
    { "Hihat_closed_whisker", "Hi-Hat Closed Brush", Piece::HiHat, false, true, true },
    { "Hihat_foot", "Hi-Hat Pedal", Piece::HiHat, false, true, false },
    { "Hihat_semi_open", "Hi-Hat Half Open", Piece::HiHat, true, false, false },
    { "Hihat_open", "Hi-Hat Open", Piece::HiHat, true, false, false },
    { "Hihat_open_tip", "Hi-Hat Open Tip", Piece::HiHat, true, false, false },
    { "Hihat_open_whisker", "Hi-Hat Open Brush", Piece::HiHat, true, false, true },
    { "Ride_tip", "Ride", Piece::Ride, false, false, false },
    { "Ride_shank", "Ride Edge", Piece::Ride, false, false, false },
    { "Ride_tip_bell", "Ride Bell", Piece::Ride, false, false, false },
    { "Ride_shank_bell", "Ride Bell Edge", Piece::Ride, false, false, false },
    { "Ride_rest", "Ride Muted", Piece::Ride, false, false, false },
    { "Ride_tip_chain", "Ride Chain", Piece::Ride, false, false, false },
    { "Ride_tip_bell_chain", "Ride Bell Chain", Piece::Ride, false, false, false },
    { "Ride_whisker", "Ride Brush", Piece::Ride, false, false, true },
    { "Crash_left_shank", "Crash 1", Piece::Crash1, false, false, false },
    { "Crash_left_tip", "Crash 1 Tip", Piece::Crash1, false, false, false },
    { "Crash_left_whisker", "Crash 1 Brush", Piece::Crash1, false, false, true },
    { "Crash_right_shank", "Crash 2", Piece::Crash2, false, false, false },
    { "Crash_right_tip", "Crash 2 Tip", Piece::Crash2, false, false, false },
    { "Crash_right_whisker", "Crash 2 Brush", Piece::Crash2, false, false, true },
};

const char *PieceName(int piece) noexcept { return piece >= 0 && piece < Piece::Count ? PieceNames[piece] : ""; }

bool CloseMic(int mic) noexcept
{
    return mic != Mic::OHL && mic != Mic::OHR && mic != Mic::RoomL && mic != Mic::RoomR;
}

bool OwnMic(int piece, int mic) noexcept
{
    if (!CloseMic(mic))
        return true;

    switch (piece)
    {
    case Piece::Kick: return mic == Mic::KickIn || mic == Mic::KickOut;
    case Piece::Snare: return mic == Mic::SnareTop || mic == Mic::SnareBottom;
    case Piece::Tom1: return mic == Mic::Tom1;
    case Piece::Tom2: return mic == Mic::Tom2;
    case Piece::Tom3: return mic == Mic::Tom3;
    case Piece::HiHat: return mic == Mic::HiHat;
    case Piece::Ride: return mic == Mic::Ride;
    default: return false;
    }
}

int ArticulationOfKey(int key) noexcept { return key >= 0 && key < 128 ? Table().articulation[key] : -1; }
const char *KeyName(int key) noexcept { return key >= 0 && key < 128 ? Table().name[key] : nullptr; }
const std::vector<int> &PlayedKeys() { return Table().played; }
int KeyOfArticulation(int articulation) noexcept
{
    return articulation >= 0 && articulation < Articulations ? Table().firstKey[articulation] : -1;
}

/* ------------------------------------------ Files, network --------------------------------------- */

namespace
{

constexpr char IndexMagic[8] { 'A', 'B', 'D', 'R', 'U', 'M', 'S', '1' };
constexpr double TrimDb { -72.0 }; // A file's tail is cut this far below its hit's loudest microphone
constexpr int FadeFrames { 256 };
constexpr int PowerFrames { 1323 }; // 30 ms: a hit's loudness is measured over its start

struct IndexHeader
{
    char magic[8];
    char commit[40];
    uint32_t hits, mics;
    uint64_t cacheFrames;
};

struct IndexTrack
{
    int64_t offset;
    int32_t frames;
    float scale;
};

int64_t FileSize(const std::string &path) noexcept
{
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) ? int64_t(st.st_size) : -1;
}

bool MakeDirectories(const std::string &path)
{
    for (size_t at = 1; at <= path.size(); at++)
        if (at == path.size() || path[at] == '/')
        {
            const std::string part { path.substr(0, at) };

            if (::mkdir(part.c_str(), 0755) != 0 && errno != EEXIST)
                return false;
        }

    return true;
}

/// A file to download: where it goes (under the kit's directory), where it comes from, its size.
struct Download
{
    std::string path, remote;
    int64_t size;
};

std::string SampleFile(int articulation, int hitInArticulation, int mic)
{
    const char *a { ManifestArticulations[articulation].name };
    return std::string("Samples/") + a + "/" + std::to_string(hitInArticulation + 1) + "-" + a + "-" + MicFiles[mic] + ".flac";
}

std::vector<Download> Downloads()
{
    std::vector<Download> files;

    for (int a = 0; a < ArticulationCount; a++)
        for (int h = 0; h < ManifestArticulations[a].hits; h++)
            for (int m = 0; m < MicCount; m++)
            {
                const std::string path { SampleFile(a, h, m) };
                files.push_back({ path, std::string(SourceDir) + path, ManifestSizes[ManifestArticulations[a].first + h][m] });
            }

    for (const ManifestFile &f : ManifestExtras)
        files.push_back({ f.path, f.path, f.size });

    return files;
}

std::string UrlOf(const std::string &path)
{
    std::string url { std::string(SourceUrl) + SourceCommit + "/" };

    for (const char c : path)
    {
        const unsigned char ch { static_cast<unsigned char>(c) };

        if (std::isalnum(ch) || ch == '/' || ch == '.' || ch == '-' || ch == '_')
            url += char(ch);
        else
        {
            char hex[4];
            std::snprintf(hex, sizeof(hex), "%%%02X", ch);
            url += hex;
        }
    }

    return url;
}

/* libcurl, loaded at run time */
struct Curl
{
    void *(*easyInit)();
    int (*easySetopt)(void *, int, ...);
    int (*easyPerform)(void *);
    void (*easyCleanup)(void *);
    const char *(*easyStrerror)(int);
    int (*easyGetinfo)(void *, int, ...);

    enum : int
    {
        OptWriteData = 10001, OptUrl = 10002, OptUserAgent = 10018, OptXferInfoData = 10057,
        OptWriteFunction = 20011, OptXferInfoFunction = 20219,
        OptLowSpeedLimit = 19, OptLowSpeedTime = 20, OptNoProgress = 43, OptFailOnError = 45, OptFollowLocation = 52,
        OptConnectTimeout = 78, OptNoSignal = 99, OptResumeFromLarge = 30116,
        InfoResponseCode = 0x200002
    };

    static const Curl *Get()
    {
        static const Curl *curl { [] () -> const Curl* {
            void *lib { nullptr };

            for (const char *name : { "libcurl.so.4", "libcurl.so", "libcurl-gnutls.so.4" })
                if ((lib = dlopen(name, RTLD_NOW | RTLD_LOCAL)))
                    break;

            if (!lib)
                return nullptr;

            auto *c { new Curl };
            auto globalInit { reinterpret_cast<int (*)(long)>(dlsym(lib, "curl_global_init")) };
            c->easyInit = reinterpret_cast<void *(*)()>(dlsym(lib, "curl_easy_init"));
            c->easySetopt = reinterpret_cast<int (*)(void *, int, ...)>(dlsym(lib, "curl_easy_setopt"));
            c->easyPerform = reinterpret_cast<int (*)(void *)>(dlsym(lib, "curl_easy_perform"));
            c->easyCleanup = reinterpret_cast<void (*)(void *)>(dlsym(lib, "curl_easy_cleanup"));
            c->easyStrerror = reinterpret_cast<const char *(*)(int)>(dlsym(lib, "curl_easy_strerror"));
            c->easyGetinfo = reinterpret_cast<int (*)(void *, int, ...)>(dlsym(lib, "curl_easy_getinfo"));

            if (!globalInit || !c->easyInit || !c->easySetopt || !c->easyPerform || !c->easyCleanup || !c->easyStrerror || !c->easyGetinfo
                || globalInit(3 /* CURL_GLOBAL_DEFAULT */) != 0)
            {
                delete c;
                return nullptr;
            }

            return c;
        }() };

        return curl;
    }
};

struct Sink
{
    FILE *file;
    std::atomic<int64_t> *done;
    std::atomic<bool> *cancel;
};

size_t Write(char *data, size_t size, size_t count, void *user)
{
    auto *sink { static_cast<Sink*>(user) };

    if (sink->cancel->load(std::memory_order_relaxed))
        return 0;

    const size_t written { std::fwrite(data, size, count, sink->file) };
    sink->done->fetch_add(int64_t(written * size), std::memory_order_relaxed);
    return written * size == size * count ? size * count : 0;
}

int Progress(void *user, int64_t, int64_t, int64_t, int64_t)
{
    return static_cast<Sink*>(user)->cancel->load(std::memory_order_relaxed) ? 1 : 0;
}

/// The microphones a piece's loudness is measured on (its own; the crashes: the overheads).
bool PowerMic(int piece, int mic) noexcept
{
    if (piece == Piece::Crash1 || piece == Piece::Crash2)
        return mic == Mic::OHL || mic == Mic::OHR;

    return CloseMic(mic) && OwnMic(piece, mic);
}

}

/* --------------------------------------------- Kit ----------------------------------------------- */

std::shared_ptr<Kit> Kit::Get()
{
    static std::mutex mutex;
    static std::weak_ptr<Kit> shared;
    std::lock_guard lock { mutex };

    if (auto kit { shared.lock() })
        return kit;

    auto kit { std::make_shared<Kit>(DefaultDirectory()) };
    shared = kit;
    return kit;
}

std::string Kit::DefaultDirectory()
{
    if (const char *own { std::getenv("AUDIOBOX_DRUMS_SAMPLES") }; own && *own)
        return own;

    std::string base;

    if (const char *data { std::getenv("XDG_DATA_HOME") }; data && *data == '/')
        base = data;
    else if (const char *home { std::getenv("HOME") }; home && *home)
        base = std::string(home) + "/.local/share";
    else
        base = "/tmp";

    return base + "/audiobox/drskit";
}

Kit::Kit(std::string directory, bool loadNow) :
    m_directory(std::move(directory))
{
    if (!loadNow)
        return;

    if (prepared())
    {
        m_state.store(State::Loading, std::memory_order_release);
        m_worker = std::thread([this] { load(); });
    }
    else if (downloaded())
    {
        m_state.store(State::Preparing, std::memory_order_release);
        m_worker = std::thread([this] {
            if (prepare())
                load();
        });
    }
}

std::shared_ptr<Kit> Kit::Synthetic(Generator generate, Power power, int hitsEach, int frames)
{
    std::shared_ptr<Kit> kit { new Kit };
    const int total { Articulations * hitsEach };
    kit->m_hits.resize(size_t(total));
    kit->m_memoryData.assign(size_t(total) * Mic::Count * size_t(frames + Pad), 0);
    int64_t offset { 0 };

    for (int h = 0; h < total; h++)
    {
        Hit &hit { kit->m_hits[size_t(h)] };
        hit.articulation = h / hitsEach;
        hit.power = power(h);

        for (int m = 0; m < Mic::Count; m++)
        {
            Track &t { hit.mics[m] };
            std::vector<float> values(static_cast<size_t>(frames));
            float peak { 0.f };

            for (int i = 0; i < frames; i++)
            {
                values[size_t(i)] = generate(h, m, i);
                peak = std::max(peak, std::abs(values[size_t(i)]));
            }

            t.offset = offset;

            if (peak > 0.f)
            {
                t.frames = frames;
                t.scale = peak / 32767.f;

                for (int i = 0; i < frames; i++)
                    kit->m_memoryData[size_t(offset + i)] = int16_t(std::lrint(values[size_t(i)] / t.scale));
            }

            t.data = kit->m_memoryData.data() + offset;
            t.head = t.data;
            offset += frames + Pad;
        }

        kit->m_byPower[hit.articulation].push_back(h);
    }

    for (auto &list : kit->m_byPower)
        std::sort(list.begin(), list.end(), [&](int a, int b) { return kit->m_hits[size_t(a)].power < kit->m_hits[size_t(b)].power; });

    kit->m_cacheBytes = int64_t(kit->m_memoryData.size() * sizeof(int16_t));
    kit->m_state.store(State::Ready, std::memory_order_release);
    return kit;
}

Kit::~Kit()
{
    cancel();
    join();
    unmap();
}

std::string Kit::cachePath() const { return m_directory + "/drskit-" + std::string(SourceCommit).substr(0, 7) + ".raw"; }
std::string Kit::indexPath() const { return m_directory + "/drskit-" + std::string(SourceCommit).substr(0, 7) + ".index"; }

bool Kit::prepared() const
{
    FILE *f { std::fopen(indexPath().c_str(), "rb") };

    if (!f)
        return false;

    IndexHeader header {};
    const bool ok { std::fread(&header, sizeof(header), 1, f) == 1 && !std::memcmp(header.magic, IndexMagic, 8)
                    && !std::memcmp(header.commit, SourceCommit, 40) && header.hits == uint32_t(HitCount) && header.mics == uint32_t(Mic::Count)
                    && FileSize(cachePath()) == int64_t(header.cacheFrames * sizeof(int16_t))
                    && FileSize(indexPath()) == int64_t(sizeof(IndexHeader) + size_t(HitCount) * sizeof(float)
                                                        + size_t(HitCount) * Mic::Count * sizeof(IndexTrack)) };
    std::fclose(f);
    return ok;
}

bool Kit::downloaded() const
{
    for (const Download &d : Downloads())
        if (FileSize(m_directory + "/" + d.path) != d.size)
            return false;

    return true;
}

std::string Kit::message() const
{
    std::lock_guard lock { m_mutex };
    return m_message;
}

void Kit::fail(const std::string &why)
{
    {
        std::lock_guard lock { m_mutex };
        m_message = why;
    }

    m_state.store(State::Failed, std::memory_order_release);
}

void Kit::join()
{
    if (m_worker.joinable())
        m_worker.join();
}

void Kit::cancel() { m_cancel.store(true, std::memory_order_relaxed); }

void Kit::startWorker(bool fetchFirst)
{
    join();
    m_cancel.store(false, std::memory_order_relaxed);
    m_state.store(fetchFirst ? State::Downloading : State::Preparing, std::memory_order_release);

    m_worker = std::thread([this, fetchFirst] {
        if (fetchFirst && !fetch())
        {
            if (m_cancel.load(std::memory_order_relaxed))
                m_state.store(State::Missing, std::memory_order_release);

            return;
        }

        if (prepare())
            load();
    });
}

void Kit::download()
{
    const State s { state() };

    if (!m_memoryData.empty() || s == State::Downloading || s == State::Preparing || s == State::Loading || s == State::Ready)
        return;

    m_started.store(true);
    startWorker(!downloaded());
}

void Kit::downloadOnce()
{
    if (state() == State::Missing && !m_started.load())
        download();
}

bool Kit::downloadNow(const std::function<void(int64_t, int64_t)> &progress)
{
    if (!m_memoryData.empty() || ready())
        return true;

    join();

    if (prepared())
        return loadNow();

    m_cancel.store(false, std::memory_order_relaxed);
    bool ok { true };

    if (!downloaded())
    {
        m_state.store(State::Downloading, std::memory_order_release);
        std::atomic<bool> finished { false };

        std::thread worker([&] {
            ok = fetch();
            finished.store(true);
        });

        while (!finished.load())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));

            if (progress)
                progress(bytesDone(), bytesTotal());
        }

        worker.join();
    }

    if (!ok)
    {
        if (state() != State::Failed)
            m_state.store(State::Missing, std::memory_order_release);

        return false;
    }

    m_state.store(State::Preparing, std::memory_order_release);
    return prepare() && load();
}

bool Kit::loadNow()
{
    if (ready())
        return true;

    join();

    if (!prepared())
    {
        if (!downloaded())
            return false;

        m_state.store(State::Preparing, std::memory_order_release);

        if (!prepare())
            return false;
    }

    return load();
}

/* -------------------------------------------- Download ------------------------------------------- */

bool Kit::fetch()
{
    const std::vector<Download> files { Downloads() };
    std::vector<size_t> missing;
    int64_t have { 0 };

    for (size_t i = 0; i < files.size(); i++)
    {
        const int64_t size { FileSize(m_directory + "/" + files[i].path) };

        if (size == files[i].size)
            have += size;
        else
            missing.push_back(i);
    }

    m_bytesDone.store(have, std::memory_order_relaxed);

    if (missing.empty())
        return true;

    for (int a = 0; a < ArticulationCount; a++)
        if (!MakeDirectories(m_directory + "/Samples/" + ManifestArticulations[a].name))
        {
            fail("Can't make " + m_directory + ": " + std::strerror(errno));
            return false;
        }

    const Curl *curl { Curl::Get() };
    std::atomic<size_t> next { 0 };
    std::atomic<bool> failed { false };
    std::mutex errorMutex;
    std::string error;

    auto worker = [&] {
        void *handle { curl ? curl->easyInit() : nullptr };

        for (;;)
        {
            const size_t n { next.fetch_add(1) };

            if (n >= missing.size() || failed.load() || m_cancel.load())
                break;

            const Download &file { files[missing[n]] };
            const std::string path { m_directory + "/" + file.path }, part { path + ".part" };
            const std::string url { UrlOf(file.remote) };
            int64_t partSize { FileSize(part) };

            if (partSize > file.size)
            {
                ::unlink(part.c_str());
                partSize = -1;
            }

            if (partSize > 0)
                m_bytesDone.fetch_add(partSize, std::memory_order_relaxed);

            std::string why;
            bool ok { false };

            for (int attempt = 0; attempt < 4 && !ok && !m_cancel.load(); attempt++)
            {
                if (attempt > 0)
                    std::this_thread::sleep_for(std::chrono::seconds(attempt));

                const int64_t from { std::max<int64_t>(FileSize(part), 0) };

                if (handle)
                {
                    FILE *out { std::fopen(part.c_str(), from > 0 ? "ab" : "wb") };

                    if (!out)
                    {
                        why = "Can't write " + part + ": " + std::strerror(errno);
                        break;
                    }

                    Sink sink { out, &m_bytesDone, &m_cancel };
                    curl->easySetopt(handle, Curl::OptUrl, url.c_str());
                    curl->easySetopt(handle, Curl::OptWriteFunction, &Write);
                    curl->easySetopt(handle, Curl::OptWriteData, &sink);
                    curl->easySetopt(handle, Curl::OptNoProgress, 0L);
                    curl->easySetopt(handle, Curl::OptXferInfoFunction, &Progress);
                    curl->easySetopt(handle, Curl::OptXferInfoData, &sink);
                    curl->easySetopt(handle, Curl::OptFollowLocation, 1L);
                    curl->easySetopt(handle, Curl::OptFailOnError, 1L);
                    curl->easySetopt(handle, Curl::OptNoSignal, 1L);
                    curl->easySetopt(handle, Curl::OptConnectTimeout, 30L);
                    curl->easySetopt(handle, Curl::OptLowSpeedLimit, 1024L);
                    curl->easySetopt(handle, Curl::OptLowSpeedTime, 30L);
                    curl->easySetopt(handle, Curl::OptUserAgent, "AudioBox-Drums/1.0");
                    curl->easySetopt(handle, Curl::OptResumeFromLarge, int64_t(from));
                    const int result { curl->easyPerform(handle) };
                    std::fclose(out);

                    if (result != 0)
                    {
                        long code { 0 };
                        curl->easyGetinfo(handle, Curl::InfoResponseCode, &code);
                        why = std::string(curl->easyStrerror(result)) + (code >= 400 ? " (HTTP " + std::to_string(code) + ")" : "");
                    }
                }
                else
                {
                    // No libcurl: the curl command
                    const char *argv[] { "curl", "-fsSL", "--connect-timeout", "30", "-y", "30", "-Y", "1024", "-C", "-", "-o", part.c_str(),
                                         url.c_str(), nullptr };
                    pid_t pid;

                    if (posix_spawnp(&pid, "curl", nullptr, nullptr, const_cast<char *const *>(argv), environ) != 0)
                    {
                        why = "Neither libcurl nor the curl command are installed";
                        break;
                    }

                    int64_t counted { from };
                    int status { 0 };

                    for (;;)
                    {
                        const pid_t done { ::waitpid(pid, &status, WNOHANG) };
                        const int64_t now { std::max<int64_t>(FileSize(part), 0) };
                        m_bytesDone.fetch_add(now - counted, std::memory_order_relaxed);
                        counted = now;

                        if (done == pid)
                            break;

                        if (m_cancel.load())
                            ::kill(pid, SIGTERM);

                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    }

                    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
                        why = "curl failed (" + std::to_string(WIFEXITED(status) ? WEXITSTATUS(status) : -1) + ")";
                }

                const int64_t size { FileSize(part) };

                if (size == file.size)
                    ok = ::rename(part.c_str(), path.c_str()) == 0;
                else if (size > file.size)
                {
                    // Not what the manifest says: from the start
                    m_bytesDone.fetch_sub(size, std::memory_order_relaxed);
                    ::unlink(part.c_str());
                    why = file.path + " isn't the expected file";
                }
            }

            if (!ok && !m_cancel.load())
            {
                std::lock_guard lock { errorMutex };

                if (error.empty())
                    error = "Downloading " + file.path + " failed: " + (why.empty() ? std::string("incomplete") : why);

                failed.store(true);
            }
        }

        if (handle)
            curl->easyCleanup(handle);
    };

    std::vector<std::thread> workers;

    for (size_t i = 0; i < std::min<size_t>(16, missing.size()); i++)
        workers.emplace_back(worker);

    for (std::thread &t : workers)
        t.join();

    if (m_cancel.load())
        return false;

    if (failed.load())
    {
        fail(error);
        return false;
    }

    if (!downloaded())
    {
        fail("The download is incomplete");
        return false;
    }

    return true;
}

/* ------------------------------------------- Preparing ------------------------------------------- */

bool Kit::prepare()
{
    m_state.store(State::Preparing, std::memory_order_release);
    m_progress.store(0.0, std::memory_order_relaxed);

    const std::string cacheTemp { cachePath() + ".tmp" }, indexTemp { indexPath() + ".tmp" };
    FILE *cache { std::fopen(cacheTemp.c_str(), "wb") };

    if (!cache)
    {
        fail("Can't write " + cacheTemp + ": " + std::strerror(errno));
        return false;
    }

    std::vector<float> powers(static_cast<size_t>(HitCount), -100.f);
    std::vector<IndexTrack> tracks(static_cast<size_t>(HitCount) * Mic::Count);
    std::mutex writeMutex;
    int64_t written { 0 }; // Frames
    std::atomic<int> next { 0 }, done { 0 };
    std::atomic<bool> failed { false };
    std::string error;

    auto worker = [&] {
        std::vector<float> signal[Mic::Count];
        std::vector<int16_t> frames;

        for (;;)
        {
            const int h { next.fetch_add(1) };

            if (h >= HitCount || failed.load() || m_cancel.load())
                break;

            int articulation { 0 };

            while (articulation + 1 < ArticulationCount && ManifestArticulations[articulation + 1].first <= h)
                articulation++;

            const int piece { ArticulationInfo[articulation].piece };
            const int inArticulation { h - ManifestArticulations[articulation].first };
            float hitPeak { 0.f }, peaks[Mic::Count] {};

            for (int m = 0; m < Mic::Count; m++)
            {
                const std::string file { m_directory + "/" + SampleFile(articulation, inArticulation, m) };
                unsigned channels { 0 }, rate { 0 };
                drflac_uint64 count { 0 };
                float *data { drflac_open_file_and_read_pcm_frames_f32(file.c_str(), &channels, &rate, &count, nullptr) };

                if (!data || channels < 1)
                {
                    if (data)
                        drflac_free(data, nullptr);

                    std::lock_guard lock { writeMutex };
                    error = "Can't read " + file;
                    failed.store(true);
                    return;
                }

                signal[m].resize(size_t(count));

                for (drflac_uint64 i = 0; i < count; i++)
                {
                    signal[m][size_t(i)] = data[i * channels];
                    peaks[m] = std::max(peaks[m], std::abs(data[i * channels]));
                }

                drflac_free(data, nullptr);
                hitPeak = std::max(hitPeak, peaks[m]);
            }

            // Its loudness: the RMS of its own microphones' sum over its start
            {
                size_t length { 0 };

                for (int m = 0; m < Mic::Count; m++)
                    if (PowerMic(piece, m))
                        length = std::max(length, signal[m].size());

                std::vector<float> sum(length, 0.f);
                float peak { 0.f };

                for (int m = 0; m < Mic::Count; m++)
                    if (PowerMic(piece, m))
                        for (size_t i = 0; i < signal[m].size(); i++)
                            sum[i] += signal[m][i];

                for (float v : sum)
                    peak = std::max(peak, std::abs(v));

                size_t onset { 0 };

                while (onset < sum.size() && std::abs(sum[onset]) < peak * 0.2f)
                    onset++;

                double energy { 0.0 };
                size_t n { 0 };

                for (size_t i = onset; i < sum.size() && i < onset + PowerFrames; i++, n++)
                    energy += double(sum[i]) * double(sum[i]);

                powers[size_t(h)] = n ? float(10.0 * std::log10(std::max(energy / double(n), 1e-20))) : -100.f;
            }

            // Each microphone: cut where the hit has died away, faded out, scaled to its peak
            const float threshold { hitPeak * float(std::pow(10.0, TrimDb / 20.0)) };

            for (int m = 0; m < Mic::Count; m++)
            {
                std::vector<float> &s { signal[m] };
                IndexTrack &track { tracks[size_t(h) * Mic::Count + size_t(m)] };
                int64_t last { -1 };

                for (int64_t i = int64_t(s.size()) - 1; i >= 0; i--)
                    if (std::abs(s[size_t(i)]) > threshold)
                    {
                        last = i;
                        break;
                    }

                const int32_t length { last < 0 ? 0 : int32_t(std::min<int64_t>(int64_t(s.size()), last + 64)) };
                const int fade { std::min<int>(FadeFrames, length / 4) };
                float peak { 0.f };

                for (int i = 0; i < fade; i++)
                    s[size_t(length - fade + i)] *= float(0.5 + 0.5 * std::cos(3.14159265358979 * (i + 1) / fade));

                for (int i = 0; i < length; i++)
                    peak = std::max(peak, std::abs(s[size_t(i)]));

                track.frames = peak > 0.f ? length : 0;
                track.scale = peak > 0.f ? peak / 32767.f : 1.f;
                frames.assign(size_t(track.frames + Pad), 0);

                for (int i = 0; i < track.frames; i++)
                    frames[size_t(i)] = int16_t(std::lrint(s[size_t(i)] / track.scale));

                std::lock_guard lock { writeMutex };
                track.offset = written;

                if (std::fwrite(frames.data(), sizeof(int16_t), frames.size(), cache) != frames.size())
                {
                    error = "Can't write " + cacheTemp + ": " + std::strerror(errno);
                    failed.store(true);
                    return;
                }

                written += int64_t(frames.size());
            }

            m_progress.store(double(done.fetch_add(1) + 1) / HitCount, std::memory_order_relaxed);
        }
    };

    std::vector<std::thread> workers;
    const unsigned count { std::clamp(std::thread::hardware_concurrency(), 1u, 8u) };

    for (unsigned i = 0; i < count; i++)
        workers.emplace_back(worker);

    for (std::thread &t : workers)
        t.join();

    const bool closed { std::fclose(cache) == 0 };

    if (m_cancel.load() || failed.load() || !closed)
    {
        ::unlink(cacheTemp.c_str());

        if (m_cancel.load())
            m_state.store(State::Missing, std::memory_order_release);
        else
            fail(error.empty() ? "Can't write " + cacheTemp : error);

        return false;
    }

    // The index
    FILE *index { std::fopen(indexTemp.c_str(), "wb") };
    IndexHeader header {};
    std::memcpy(header.magic, IndexMagic, 8);
    std::memcpy(header.commit, SourceCommit, 40);
    header.hits = uint32_t(HitCount);
    header.mics = uint32_t(Mic::Count);
    header.cacheFrames = uint64_t(written);

    if (!index || std::fwrite(&header, sizeof(header), 1, index) != 1
        || std::fwrite(powers.data(), sizeof(float), powers.size(), index) != powers.size()
        || std::fwrite(tracks.data(), sizeof(IndexTrack), tracks.size(), index) != tracks.size()
        || std::fclose(index) != 0
        || ::rename(cacheTemp.c_str(), cachePath().c_str()) != 0
        || ::rename(indexTemp.c_str(), indexPath().c_str()) != 0)
    {
        ::unlink(cacheTemp.c_str());
        ::unlink(indexTemp.c_str());
        fail("Can't write the kit's index in " + m_directory);
        return false;
    }

    // The FLAC files aren't needed anymore
    for (int a = 0; a < ArticulationCount; a++)
    {
        for (int h = 0; h < ManifestArticulations[a].hits; h++)
            for (int m = 0; m < Mic::Count; m++)
                ::unlink((m_directory + "/" + SampleFile(a, h, m)).c_str());

        ::rmdir((m_directory + "/Samples/" + ManifestArticulations[a].name).c_str());
    }

    ::rmdir((m_directory + "/Samples").c_str());
    return true;
}

/* --------------------------------------------- Loading ------------------------------------------- */

void Kit::unmap()
{
    if (m_map)
        ::munmap(m_map, m_mapSize);

    m_map = nullptr;
    m_mapSize = 0;
}

bool Kit::readIndex()
{
    FILE *f { std::fopen(indexPath().c_str(), "rb") };

    if (!f)
        return false;

    IndexHeader header {};
    std::vector<float> powers(static_cast<size_t>(HitCount));
    std::vector<IndexTrack> tracks(static_cast<size_t>(HitCount) * Mic::Count);
    const bool ok { std::fread(&header, sizeof(header), 1, f) == 1 && std::fread(powers.data(), sizeof(float), powers.size(), f) == powers.size()
                    && std::fread(tracks.data(), sizeof(IndexTrack), tracks.size(), f) == tracks.size() };
    std::fclose(f);

    if (!ok)
        return false;

    m_hits.assign(size_t(HitCount), {});

    for (int a = 0; a < ArticulationCount; a++)
        for (int h = 0; h < ManifestArticulations[a].hits; h++)
        {
            const int index { ManifestArticulations[a].first + h };
            Hit &hit { m_hits[size_t(index)] };
            hit.articulation = a;
            hit.power = powers[size_t(index)];

            for (int m = 0; m < Mic::Count; m++)
            {
                const IndexTrack &t { tracks[size_t(index) * Mic::Count + size_t(m)] };

                if (t.offset < 0 || t.frames < 0 || uint64_t(t.offset + t.frames + Pad) > header.cacheFrames)
                    return false;

                hit.mics[m].offset = t.offset;
                hit.mics[m].frames = t.frames;
                hit.mics[m].scale = t.scale;
            }
        }

    return true;
}

bool Kit::load()
{
    m_state.store(State::Loading, std::memory_order_release);
    m_progress.store(0.0, std::memory_order_relaxed);
    unmap();

    if (!readIndex())
    {
        fail("The kit's index is damaged (delete " + m_directory + " and download it again)");
        return false;
    }

    const int fd { ::open(cachePath().c_str(), O_RDONLY | O_CLOEXEC) };
    const int64_t size { FileSize(cachePath()) };

    if (fd < 0 || size <= 0)
    {
        if (fd >= 0)
            ::close(fd);

        fail("Can't read " + cachePath());
        return false;
    }

    // Read through once: the processing must find it in memory
    {
        std::vector<char> buffer(static_cast<size_t>(4) << 20);
        int64_t at { 0 };

        while (at < size && !m_cancel.load(std::memory_order_relaxed))
        {
            const ssize_t n { ::read(fd, buffer.data(), buffer.size()) };

            if (n <= 0)
                break;

            at += n;
            m_progress.store(0.9 * double(at) / double(size), std::memory_order_relaxed);
        }

        if (m_cancel.load(std::memory_order_relaxed))
        {
            ::close(fd);
            m_state.store(State::Missing, std::memory_order_release);
            return false;
        }
    }

    void *map { ::mmap(nullptr, size_t(size), PROT_READ, MAP_SHARED, fd, 0) };
    ::close(fd);

    if (map == MAP_FAILED)
    {
        fail("Can't map " + cachePath() + ": " + std::strerror(errno));
        return false;
    }

    ::madvise(map, size_t(size), MADV_WILLNEED);
    m_map = map;
    m_mapSize = size_t(size);
    m_cacheBytes = size;
    const int16_t *base { static_cast<const int16_t*>(map) };

    // The heads, in the process's memory
    size_t headSize { 0 };

    for (const Hit &hit : m_hits)
        for (const Track &t : hit.mics)
            if (t.frames > 0)
                headSize += size_t(std::min(t.frames, HeadFrames) + Pad);

    m_heads.assign(headSize, 0);
    size_t at { 0 };

    for (Hit &hit : m_hits)
        for (Track &t : hit.mics)
        {
            t.data = base + t.offset;

            if (t.frames > 0)
            {
                const size_t n { size_t(std::min(t.frames, HeadFrames)) };
                std::memcpy(m_heads.data() + at, t.data, n * sizeof(int16_t));
                t.head = m_heads.data() + at;
                at += n + Pad;
            }
            else
                t.head = t.data;
        }

    m_memory = int64_t(m_heads.size() * sizeof(int16_t));

    for (auto &list : m_byPower)
        list.clear();

    for (int h = 0; h < int(m_hits.size()); h++)
        m_byPower[m_hits[size_t(h)].articulation].push_back(h);

    for (auto &list : m_byPower)
        std::sort(list.begin(), list.end(), [this](int a, int b) { return m_hits[size_t(a)].power < m_hits[size_t(b)].power; });

    m_progress.store(1.0, std::memory_order_relaxed);
    m_state.store(State::Ready, std::memory_order_release);
    return true;
}

void Kit::prefetch(const Track &track, int64_t from, int64_t count) const noexcept
{
    if (!m_map || track.frames <= 0)
        return;

    from = std::max<int64_t>(from, 0);
    const int64_t to { std::min<int64_t>(from + count, track.frames + Pad) };

    if (to <= from)
        return;

    constexpr int64_t PageFrames { 2048 }; // 4 KiB of 16-bit frames
    const volatile int16_t *data { track.data };
    int16_t sink { 0 };

    for (int64_t i = from; i < to; i += PageFrames)
        sink = int16_t(sink ^ data[i]);

    sink = int16_t(sink ^ data[to - 1]);
    (void)sink;
}

}
