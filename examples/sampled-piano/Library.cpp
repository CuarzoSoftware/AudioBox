/*
 * AudioBox Sampled Piano: its sounds (see Library.h).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Library.h"
#include "Manifest.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <signal.h>
#include <spawn.h>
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

namespace Piano
{

const int LayerTop[Layers] { 26, 34, 36, 43, 46, 50, 56, 64, 72, 80, 88, 96, 104, 112, 120, 127 };

const int AttackOffset[Layers][NoteRegions] {
    { 481, 1388, 1059, 971, 356, 682, 711, 995, 894, 918, 883, 698, 714, 695, 662, 515, 609, 569, 638, 610, 599, 1071, 633, 674, 760, 556, 528, 665, 1058, 650 },
    { 866, 2717, 1096, 940, 752, 812, 545, 863, 554, 874, 714, 656, 607, 708, 558, 581, 625, 677, 689, 586, 629, 1572, 778, 636, 685, 763, 687, 492, 723, 674 },
    { 1148, 1288, 1123, 1162, 479, 779, 686, 1000, 675, 1009, 785, 647, 596, 678, 620, 658, 576, 606, 577, 659, 642, 1364, 636, 693, 646, 700, 665, 635, 690, 606 },
    { 1026, 2272, 1369, 1357, 462, 945, 595, 808, 577, 693, 816, 818, 546, 709, 731, 525, 663, 587, 719, 692, 1122, 777, 594, 662, 619, 548, 694, 679, 665, 655 },
    { 1118, 1994, 1109, 1240, 509, 738, 465, 831, 723, 915, 719, 1016, 745, 562, 784, 587, 685, 595, 730, 636, 783, 624, 595, 712, 573, 524, 573, 639, 684, 659 },
    { 1678, 1928, 1344, 1233, 757, 677, 566, 921, 803, 971, 746, 867, 661, 786, 670, 669, 645, 676, 745, 664, 1065, 758, 604, 647, 668, 709, 461, 721, 632, 663 },
    { 866, 1825, 1233, 1246, 774, 813, 554, 709, 748, 895, 765, 767, 586, 798, 695, 687, 549, 668, 667, 690, 403, 598, 596, 633, 719, 595, 576, 686, 654, 608 },
    { 1206, 1771, 1268, 1281, 673, 761, 670, 618, 757, 796, 781, 814, 705, 723, 687, 725, 612, 498, 754, 712, 532, 780, 672, 669, 632, 608, 750, 727, 694, 708 },
    { 1191, 1794, 1237, 1390, 453, 751, 618, 832, 799, 935, 806, 815, 690, 754, 616, 732, 669, 677, 744, 733, 395, 524, 572, 625, 657, 631, 644, 569, 717, 579 },
    { 1788, 1382, 1152, 1008, 797, 811, 663, 813, 675, 775, 624, 658, 660, 822, 670, 571, 593, 702, 682, 680, 593, 542, 528, 773, 549, 616, 770, 591, 690, 632 },
    { 1231, 2351, 1221, 1315, 738, 813, 665, 712, 784, 857, 733, 748, 696, 671, 702, 619, 627, 815, 729, 754, 422, 644, 591, 567, 670, 616, 781, 838, 682, 616 },
    { 1127, 2135, 1151, 1248, 717, 648, 719, 812, 757, 856, 720, 743, 727, 691, 573, 654, 537, 814, 686, 709, 636, 614, 663, 632, 592, 655, 598, 650, 707, 579 },
    { 1861, 2402, 1320, 1187, 615, 716, 787, 931, 761, 849, 785, 752, 800, 783, 628, 474, 651, 600, 648, 644, 913, 635, 586, 573, 632, 722, 553, 599, 601, 661 },
    { 1361, 2418, 1264, 1217, 800, 630, 818, 1045, 838, 1041, 853, 820, 802, 662, 657, 570, 730, 732, 648, 767, 729, 524, 646, 601, 737, 597, 613, 634, 697, 596 },
    { 870, 2168, 1287, 1439, 743, 661, 793, 1067, 731, 908, 801, 638, 689, 796, 644, 643, 592, 720, 707, 695, 394, 636, 594, 578, 636, 572, 524, 534, 688, 679 },
    { 1754, 2163, 1318, 1134, 699, 820, 788, 975, 917, 935, 870, 879, 839, 727, 690, 602, 664, 720, 707, 693, 1522, 626, 621, 620, 635, 554, 524, 771, 688, 716 },
};

const int RetuneCents[NoteRegions] { 10, 13, 11, -3, -9, -9, -11, -7, -4, 0, -6, -3, -3, -6, -3, 0, -4, -8, -8, -5, -7, -8, -12, -13, -12, -17, -17, -27, -38, -38 };

int NoteRegion(int key) noexcept { return std::clamp((key - FirstKey + 1) / 3, 0, NoteRegions - 1); }
int RegionKey(int region) noexcept { return FirstKey + 3 * region; }

namespace
{

std::string NoteName(int key)
{
    static const char *const names[12] { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    return std::string(names[key % 12]) + std::to_string(key / 12 - 1);
}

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

std::string UrlOf(const char *path)
{
    std::string url { std::string(SourceUrl) + SourceCommit + "/" };

    for (const char *c = path; *c; c++)
    {
        const unsigned char ch { static_cast<unsigned char>(*c) };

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

/* ---------------------------------- libcurl, loaded at run time ---------------------------------- */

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

    /// The system's libcurl, or null.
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

/* ------------------------------------------- Readers --------------------------------------------- */

class FlacReader final : public Reader
{
public:
    explicit FlacReader(std::string directory) : m_directory(std::move(directory)) {}
    ~FlacReader() override { close(); }

    bool open(const Sample &sample, int64_t from) override
    {
        close();
        m_flac = drflac_open_file((m_directory + "/Samples/" + sample.file).c_str(), nullptr);

        if (!m_flac || m_flac->channels < 1)
        {
            close();
            return false;
        }

        if (from > 0 && !drflac_seek_to_pcm_frame(m_flac, drflac_uint64(from)))
        {
            close();
            return false;
        }

        m_factor = 1.f / (sample.scale * 2147483648.f);
        return true;
    }

    int read(int16_t *frames, int count) override
    {
        if (!m_flac)
            return 0;

        const int channels { int(m_flac->channels) };
        count = std::min(count, Chunk);
        const int n { int(drflac_read_pcm_frames_s32(m_flac, drflac_uint64(count), m_buffer)) };

        for (int i = 0; i < n; i++)
        {
            const int32_t l { m_buffer[i * channels] }, r { m_buffer[i * channels + (channels > 1 ? 1 : 0)] };
            frames[i * 2] = int16_t(std::clamp(std::lrint(float(l) * m_factor), -32767L, 32767L));
            frames[i * 2 + 1] = int16_t(std::clamp(std::lrint(float(r) * m_factor), -32767L, 32767L));
        }

        return n;
    }

    void close() override
    {
        if (m_flac)
            drflac_close(m_flac);

        m_flac = nullptr;
    }

private:
    static constexpr int Chunk { 4096 };
    std::string m_directory;
    drflac *m_flac { nullptr };
    float m_factor { 1.f };
    int32_t m_buffer[Chunk * 8];
};

class SyntheticReader final : public Reader
{
public:
    explicit SyntheticReader(const Library::Generator &generate) : m_generate(generate) {}

    bool open(const Sample &sample, int64_t from) override
    {
        m_sample = &sample;
        m_at = from;
        return true;
    }

    int read(int16_t *frames, int count) override
    {
        if (!m_sample)
            return 0;

        const int n { int(std::clamp<int64_t>(m_sample->frames - m_at, 0, count)) };

        for (int i = 0; i < n; i++, m_at++)
        {
            float l { 0.f }, r { 0.f };
            m_generate(*m_sample, m_at, l, r);
            frames[i * 2] = int16_t(std::clamp(std::lrint(l / m_sample->scale), -32767L, 32767L));
            frames[i * 2 + 1] = int16_t(std::clamp(std::lrint(r / m_sample->scale), -32767L, 32767L));
        }

        return n;
    }

    void close() override { m_sample = nullptr; }

private:
    const Library::Generator &m_generate;
    const Sample *m_sample { nullptr };
    int64_t m_at { 0 };
};

}

/* ------------------------------------------- Library --------------------------------------------- */

std::shared_ptr<Library> Library::Get()
{
    static std::mutex mutex;
    static std::weak_ptr<Library> shared;
    std::lock_guard lock { mutex };

    if (auto library { shared.lock() })
        return library;

    auto library { std::make_shared<Library>(DefaultDirectory()) };
    shared = library;
    return library;
}

std::string Library::DefaultDirectory()
{
    if (const char *own { std::getenv("AUDIOBOX_PIANO_SAMPLES") }; own && *own)
        return own;

    std::string base;

    if (const char *data { std::getenv("XDG_DATA_HOME") }; data && *data == '/')
        base = data;
    else if (const char *home { std::getenv("HOME") }; home && *home)
        base = std::string(home) + "/.local/share";
    else
        base = "/tmp";

    return base + "/audiobox/salamander-grand-piano-v3";
}

Library::Library(std::string directory, bool loadNow) :
    m_directory(std::move(directory))
{
    catalog();

    if (loadNow && complete())
        startLoading();
}

std::shared_ptr<Library> Library::Synthetic(Generator generate, int64_t noteFrames, int64_t otherFrames)
{
    std::shared_ptr<Library> library { new Library };
    library->m_generator = std::move(generate);
    library->catalog();

    for (Sample &s : library->m_samples)
    {
        s.frames = s.kind == Kind::Note ? noteFrames : otherFrames;
        s.headFrames = int(s.kind == Kind::Note ? std::min<int64_t>(s.frames, HeadFrames) : s.frames);

        // The scale: the peak of what's in memory (the tests keep the rest below it)
        float peak { 1e-6f };
        std::vector<float> values(size_t(s.headFrames) * 2);

        for (int i = 0; i < s.headFrames; i++)
        {
            library->m_generator(s, i, values[size_t(i) * 2], values[size_t(i) * 2 + 1]);
            peak = std::max({ peak, std::abs(values[size_t(i) * 2]), std::abs(values[size_t(i) * 2 + 1]) });
        }

        s.scale = peak / 32767.f;
        s.head.assign(size_t(s.headFrames + Pad) * 2, 0);

        for (size_t i = 0; i < values.size(); i++)
            s.head[i] = int16_t(std::lrint(values[i] / s.scale));

        library->m_memory += int64_t(s.head.size() * sizeof(int16_t));
    }

    library->m_loaded = int(library->m_samples.size());
    library->m_state.store(State::Ready, std::memory_order_release);
    return library;
}

Library::~Library()
{
    cancel();
    join();
}

void Library::catalog()
{
    m_samples.clear();

    auto add = [this](std::string file, Kind kind, int region, int layer) {
        Sample s;
        s.file = std::move(file);
        s.kind = kind;
        s.region = region;
        s.layer = layer;
        m_samples.push_back(std::move(s));
        return int(m_samples.size()) - 1;
    };

    for (int r = 0; r < NoteRegions; r++)
        for (int l = 0; l < Layers; l++)
            m_note[r][l] = add(NoteName(RegionKey(r)) + "v" + std::to_string(l + 1) + ".flac", Kind::Note, r, l);

    for (int k = 0; k < Hammers; k++)
        m_hammer[k] = add("rel" + std::to_string(k + 1) + ".flac", Kind::Hammer, FirstKey + k, 0);

    const char *const harms[3] { "harmL", "harmS", "harmV3" };
    const Kind kinds[3] { Kind::HarmL, Kind::HarmS, Kind::HarmV3 };

    for (int h = 0; h < 3; h++)
        for (int r = 0; r < HarmRegions; r++)
            m_harm[h][r] = add(harms[h] + NoteName(RegionKey(r)) + ".flac", kinds[h], r, 0);

    for (int i = 0; i < 2; i++)
    {
        m_pedalDown[i] = add("pedalD" + std::to_string(i + 1) + ".flac", Kind::PedalDown, i, 0);
        m_pedalUp[i] = add("pedalU" + std::to_string(i + 1) + ".flac", Kind::PedalUp, i, 0);
    }
}

int Library::harm(Kind kind, int region) const noexcept
{
    if (region < 0 || region >= HarmRegions)
        return -1;

    switch (kind)
    {
    case Kind::HarmL: return m_harm[0][region];
    case Kind::HarmS: return m_harm[1][region];
    case Kind::HarmV3: return m_harm[2][region];
    default: return -1;
    }
}

bool Library::complete() const
{
    if (m_generator)
        return true;

    for (const ManifestFile &f : Manifest)
        if (FileSize(m_directory + "/" + f.path) != f.size)
            return false;

    return true;
}

int64_t Library::bytesTotal() const noexcept { return ManifestBytes; }
int Library::filesTotal() const noexcept { return int(m_samples.size()); }

std::string Library::message() const
{
    std::lock_guard lock { m_mutex };
    return m_message;
}

void Library::fail(const std::string &why)
{
    {
        std::lock_guard lock { m_mutex };
        m_message = why;
    }

    m_state.store(State::Failed, std::memory_order_release);
}

void Library::join()
{
    if (m_worker.joinable())
        m_worker.join();
}

void Library::cancel()
{
    m_cancel.store(true, std::memory_order_relaxed);
}

void Library::download()
{
    const State s { state() };

    if (m_generator || s == State::Downloading || s == State::Loading || s == State::Ready)
        return;

    join();
    m_started.store(true);
    m_cancel.store(false, std::memory_order_relaxed);
    m_state.store(State::Downloading, std::memory_order_release);

    m_worker = std::thread([this] {
        if (fetch())
            load();
        else if (m_cancel.load(std::memory_order_relaxed))
            m_state.store(State::Missing, std::memory_order_release);
    });
}

void Library::downloadOnce()
{
    if (state() == State::Missing && !m_started.load())
        download();
}

void Library::startLoading()
{
    join();
    m_state.store(State::Loading, std::memory_order_release);
    m_worker = std::thread([this] { load(); });
}

bool Library::downloadNow(const std::function<void(int64_t, int64_t)> &progress)
{
    if (m_generator)
        return true;

    join();
    m_cancel.store(false, std::memory_order_relaxed);
    m_state.store(State::Downloading, std::memory_order_release);
    bool ok { false };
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

    if (!ok)
    {
        if (state() != State::Failed)
            m_state.store(State::Missing, std::memory_order_release);

        return false;
    }

    return load();
}

bool Library::loadNow()
{
    if (ready())
        return true;

    join();

    if (!complete())
        return false;

    m_state.store(State::Loading, std::memory_order_release);
    return load();
}

/* -------------------------------------------- Download ------------------------------------------- */

bool Library::fetch()
{
    if (!MakeDirectories(m_directory + "/Samples"))
    {
        fail("Can't make " + m_directory + ": " + std::strerror(errno));
        return false;
    }

    // What's there already counts
    std::vector<int> missing;
    int64_t have { 0 };

    for (int i = 0; i < ManifestCount; i++)
    {
        const int64_t size { FileSize(m_directory + "/" + Manifest[i].path) };

        if (size == Manifest[i].size)
            have += size;
        else
            missing.push_back(i);
    }

    m_bytesDone.store(have, std::memory_order_relaxed);

    if (missing.empty())
        return true;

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

            const ManifestFile &file { Manifest[missing[n]] };
            const std::string path { m_directory + "/" + file.path }, part { path + ".part" };
            const std::string url { UrlOf(file.path) };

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
                    curl->easySetopt(handle, Curl::OptUserAgent, "AudioBox-Piano/1.0");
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
                    why = std::string(file.path) + " isn't the expected file";
                }
            }

            if (!ok && !m_cancel.load())
            {
                std::lock_guard lock { errorMutex };

                if (error.empty())
                    error = std::string("Downloading ") + file.path + " failed: " + (why.empty() ? std::string("incomplete") : why);

                failed.store(true);
            }
        }

        if (handle)
            curl->easyCleanup(handle);
    };

    std::vector<std::thread> workers;

    for (size_t i = 0; i < std::min<size_t>(6, missing.size()); i++)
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

    if (!complete())
    {
        fail("The download is incomplete");
        return false;
    }

    return true;
}

/* --------------------------------------------- Loading ------------------------------------------- */

bool Library::load()
{
    m_state.store(State::Loading, std::memory_order_release);
    m_loaded.store(0, std::memory_order_relaxed);
    std::atomic<size_t> next { 0 };
    std::atomic<bool> failed { false };
    std::atomic<int64_t> memory { 0 };
    std::mutex errorMutex;
    std::string error;

    auto worker = [&] {
        std::vector<int32_t> buffer;

        for (;;)
        {
            const size_t n { next.fetch_add(1) };

            if (n >= m_samples.size() || failed.load() || m_cancel.load())
                break;

            Sample &s { m_samples[n] };
            drflac *flac { drflac_open_file((m_directory + "/Samples/" + s.file).c_str(), nullptr) };

            if (!flac || flac->channels < 1 || flac->totalPCMFrameCount == 0)
            {
                if (flac)
                    drflac_close(flac);

                std::lock_guard lock { errorMutex };
                error = "Can't read " + s.file;
                failed.store(true);
                break;
            }

            const int channels { int(flac->channels) };
            s.frames = int64_t(flac->totalPCMFrameCount);
            s.headFrames = int(s.kind == Kind::Note ? std::min<int64_t>(s.frames, HeadFrames) : s.frames);
            buffer.resize(size_t(s.headFrames) * size_t(channels));
            const int got { int(drflac_read_pcm_frames_s32(flac, drflac_uint64(s.headFrames), buffer.data())) };
            drflac_close(flac);
            s.headFrames = got;

            if (s.kind != Kind::Note)
                s.frames = got;

            int64_t peak { 1 };

            for (int i = 0; i < got * channels; i++)
                peak = std::max<int64_t>(peak, std::abs(int64_t(buffer[size_t(i)])));

            s.scale = float(double(peak) / 2147483648.0 / 32767.0);
            const double factor { 32767.0 / double(peak) };
            s.head.assign(size_t(got + Pad) * 2, 0);

            for (int i = 0; i < got; i++)
            {
                s.head[size_t(i) * 2] = int16_t(std::lrint(double(buffer[size_t(i * channels)]) * factor));
                s.head[size_t(i) * 2 + 1] = int16_t(std::lrint(double(buffer[size_t(i * channels + (channels > 1 ? 1 : 0))]) * factor));
            }

            memory.fetch_add(int64_t(s.head.size() * sizeof(int16_t)));
            m_loaded.fetch_add(1, std::memory_order_relaxed);
        }
    };

    std::vector<std::thread> workers;
    const unsigned count { std::clamp(std::thread::hardware_concurrency(), 1u, 8u) };

    for (unsigned i = 0; i < count; i++)
        workers.emplace_back(worker);

    for (std::thread &t : workers)
        t.join();

    if (m_cancel.load())
    {
        m_state.store(State::Missing, std::memory_order_release);
        return false;
    }

    if (failed.load())
    {
        fail(error + " (delete " + m_directory + " and download it again)");
        return false;
    }

    m_memory = memory.load();
    m_state.store(State::Ready, std::memory_order_release);
    return true;
}

std::unique_ptr<Reader> Library::reader() const
{
    if (m_generator)
        return std::make_unique<SyntheticReader>(m_generator);

    return std::make_unique<FlacReader>(m_directory);
}

}
