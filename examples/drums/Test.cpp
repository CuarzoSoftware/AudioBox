/*
 * AudioBox Drums' tests: the engine with a made-up kit (sines whose level says which hit played and
 * whose microphones say which piece), then, when DRSKit is installed, with it.
 *
 *   drums-test             the tests
 *   drums-test --download  downloads and prepares the kit first (to Kit::DefaultDirectory())
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Drums.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace Drums;

namespace
{

constexpr double Pi { 3.14159265358979323846 };
constexpr double Rate { 48000.0 };
constexpr int HitsEach { 12 }, SynthFrames { 8192 };
int failures { 0 }, checks { 0 };

void Check(bool ok, const char *what, double value = 0.0)
{
    checks++;

    if (!ok)
        failures++;

    std::printf("%s  %-66s %g\n", ok ? "ok  " : "FAIL", what, value);
}

/* The made-up kit: each articulation's hits from -36 to -3 dB; a 1 kHz sine, on the piece's own
   microphones at full level, on the overheads and room at 0.4, on the other close ones at 0.15. Closed
   hi-hats are short, open ones ring. */
float SynthPower(int hit) { return -36.f + 3.f * float(hit % HitsEach); }

float SynthGenerate(int hit, int mic, int64_t frame)
{
    const int articulation { hit / HitsEach };
    const Articulation &a { ArticulationInfo[articulation] };
    const double amplitude { std::pow(10.0, SynthPower(hit) / 20.0) };
    const double level { !CloseMic(mic) ? 0.4 : OwnMic(a.piece, mic) ? 1.0 : 0.15 };
    const double tau { a.hatClosing ? 0.01 : a.hatOpen ? 2.0 : 0.15 };
    const double t { double(frame) / SourceRate };
    return float(amplitude * level * std::sin(2.0 * Pi * 1000.0 * t) * std::exp(-t / tau));
}

std::shared_ptr<Kit> SynthKit()
{
    static std::shared_ptr<Kit> kit { Kit::Synthetic(SynthGenerate, SynthPower, HitsEach, SynthFrames) };
    return kit;
}

struct Rig
{
    Params params;
    Engine engine;
    int ports;
    std::vector<std::vector<float>> out; ///< Each port's left and right

    Rig(std::shared_ptr<Kit> kit, int ports, bool untrimmed = true) :
        engine(params, std::move(kit)),
        ports(ports),
        out(size_t(ports * 2))
    {
        if (untrimmed)
            params.set(Param::Volume, -Trim);

        engine.setOffline(true);
        engine.activate(Rate, 512);
    }

    ~Rig() { engine.deactivate(); }

    /// @p seconds more.
    void run(double seconds, int block = 256)
    {
        const int frames { int(seconds * Rate) };
        const size_t from { out[0].size() };

        for (auto &channel : out)
            channel.resize(from + size_t(frames));

        float *outs[Ports * 2];

        for (int at = 0; at < frames; at += block)
        {
            const int n { std::min(block, frames - at) };

            for (int c = 0; c < ports * 2; c++)
                outs[c] = out[size_t(c)].data() + from + size_t(at);

            engine.process(outs, ports, n);
        }
    }

    double seconds() const { return double(out[0].size()) / Rate; }

    /// A port's energy (both channels) from @p from to @p to seconds.
    double energy(int port, double from, double to) const
    {
        double sum { 0.0 };

        for (int c = 0; c < 2; c++)
        {
            const std::vector<float> &x { out[size_t(port * 2 + c)] };
            const size_t a { size_t(from * Rate) }, b { std::min(x.size(), size_t(to * Rate)) };

            for (size_t i = a; i < b; i++)
                sum += double(x[i]) * double(x[i]);
        }

        return sum;
    }

    double rms(double from, double to) const
    {
        double sum { 0.0 };

        for (int p = 0; p < ports; p++)
            sum += energy(p, from, to);

        return std::sqrt(sum / std::max(1.0, (to - from) * Rate * 2.0));
    }

    /// The mix's peak (the ports summed).
    double peak(double from = 0.0, double to = 1e9) const
    {
        const size_t a { size_t(from * Rate) }, b { std::min(out[0].size(), size_t(std::min(to, 1e6) * Rate)) };
        double best { 0.0 };

        for (size_t i = a; i < b; i++)
            for (int c = 0; c < 2; c++)
            {
                double sum { 0.0 };

                for (int p = 0; p < ports; p++)
                    sum += out[size_t(p * 2 + c)][i];

                best = std::max(best, std::abs(sum));
            }

        return best;
    }

    bool finite() const
    {
        for (const auto &channel : out)
            for (float v : channel)
                if (!std::isfinite(v))
                    return false;

        return true;
    }

    /// The mix's frequency (its zero crossings) from @p from to @p to seconds.
    double frequency(double from, double to) const
    {
        const size_t a { size_t(from * Rate) }, b { size_t(to * Rate) };
        int crossings { 0 };
        double first { -1.0 }, last { 0.0 };

        for (size_t i = a + 1; i < b; i++)
        {
            const double x0 { out[0][i - 1] }, x1 { out[0][i] };

            if (x0 < 0.0 && x1 >= 0.0)
            {
                const double at { double(i - 1) + x0 / (x0 - x1) };

                if (first < 0.0)
                    first = at;
                else
                    crossings++;

                last = at;
            }
        }

        return crossings > 0 ? double(crossings) * Rate / (last - first) : 0.0;
    }
};

double Db(double x) { return 20.0 * std::log10(std::max(x, 1e-12)); }

void SyntheticTests()
{
    std::printf("Made-up kit (%d hits each, %d frames)\n", HitsEach, SynthFrames);
    auto kit { SynthKit() };
    const int snare { ArticulationOfKey(38) };

    // A snare hit is mostly on the snare's top microphone
    {
        Rig rig { kit, Ports };
        rig.engine.noteOn(38, 1.0);
        rig.run(0.3);
        double best { 0.0 };
        int bestPort { -1 };

        for (int p = 0; p < Ports; p++)
            if (rig.energy(p, 0.0, 0.3) > best)
            {
                best = rig.energy(p, 0.0, 0.3);
                bestPort = p;
            }

        Check(bestPort == 3, "snare: loudest on Snare Top (port 3)", bestPort);
        Check(rig.energy(1, 0.0, 0.3) < best * 0.05, "snare: little on Kick In (leak)", rig.energy(1, 0.0, 0.3) / best);

        Rig kick { kit, Ports };
        kick.engine.noteOn(36, 1.0);
        kick.run(0.3);
        Check(kick.energy(1, 0.0, 0.3) > kick.energy(3, 0.0, 0.3) * 10.0, "kick: on Kick In, not on Snare Top", kick.energy(1, 0.0, 0.3));

        Rig hat { kit, Ports };
        hat.engine.noteOn(42, 1.0);
        hat.run(0.1);
        const double left { [&] { double s { 0.0 }; for (float v : hat.out[8 * 2]) s += double(v) * v; return s; }() };
        const double right { [&] { double s { 0.0 }; for (float v : hat.out[8 * 2 + 1]) s += double(v) * v; return s; }() };
        Check(left > right * 1.5, "hi-hat: its microphone panned left", left / std::max(right, 1e-20));
    }

    // The multi-output ports add up to the stereo mix
    {
        Rig mix { kit, 1 }, multi { kit, Ports };

        for (int i = 0; i < 24; i++)
        {
            const int key { PlayedKeys()[size_t(i * 7) % PlayedKeys().size()] };
            const double velocity { 0.3 + 0.7 * double((i * 37) % 10) / 9.0 };
            mix.engine.noteOn(key, velocity);
            multi.engine.noteOn(key, velocity);
            mix.run(0.05);
            multi.run(0.05);
        }

        mix.run(0.5);
        multi.run(0.5);
        double worst { 0.0 }, top { 0.0 };

        for (size_t i = 0; i < mix.out[0].size(); i++)
            for (int c = 0; c < 2; c++)
            {
                double sum { 0.0 };

                for (int p = 0; p < Ports; p++)
                    sum += multi.out[size_t(p * 2 + c)][i];

                worst = std::max(worst, std::abs(sum - double(mix.out[size_t(c)][i])));
                top = std::max(top, std::abs(double(mix.out[size_t(c)][i])));
            }

        Check(top > 0.01 && worst < top * 1e-4, "the ports' sum is the stereo mix (largest difference)", worst);
    }

    // Velocity picks louder hits
    {
        Rig rig { kit, 1 };
        double previous { -1e9 }, previousRms { 0.0 };
        bool monotonic { true }, louder { true };

        for (double velocity : { 0.1, 0.4, 0.7, 1.0 })
        {
            double power { 0.0 }, energy { 0.0 };

            for (int i = 0; i < 12; i++)
            {
                const double from { rig.seconds() };
                rig.engine.noteOn(38, velocity);
                rig.run(0.2);
                power += kit->hits()[size_t(rig.engine.lastHit(snare))].power / 12.0;
                energy += rig.rms(from, from + 0.1) / 12.0;
            }

            monotonic &= power > previous;
            louder &= energy > previousRms;
            previous = power;
            previousRms = energy;
        }

        Check(monotonic, "velocity: the hits picked get louder");
        Check(louder, "velocity: the output gets louder");

        // Dynamics 0: every velocity sounds the same hit's loudness
        Rig flat { kit, 1 };
        flat.params.set(Param::Dynamics, 0.0);
        flat.engine.noteOn(38, 0.1);
        flat.run(0.25);
        const double soft { flat.rms(0.0, 0.1) };
        flat.engine.noteOn(38, 1.0);
        flat.run(0.25);
        const double hard { flat.rms(0.25, 0.35) };
        Check(std::abs(Db(hard) - Db(soft)) < 4.0, "Dynamics 0: soft and hard alike (dB apart)", Db(hard) - Db(soft));
    }

    // Round robin: the same hit never twice in a row
    {
        Rig rig { kit, 1 };
        int last { -1 }, repeats { 0 }, different { 0 };
        std::vector<int> seen;

        for (int i = 0; i < 40; i++)
        {
            rig.engine.noteOn(38, 0.6);
            rig.run(0.02);
            const int hit { rig.engine.lastHit(snare) };
            repeats += hit == last;

            if (std::find(seen.begin(), seen.end(), hit) == seen.end())
            {
                seen.push_back(hit);
                different++;
            }

            last = hit;
        }

        Check(repeats == 0, "round robin: no hit twice in a row", repeats);
        Check(different >= 2, "round robin: several hits used", different);
    }

    // The hi-hat closing chokes the open one
    {
        Rig open { kit, 1 }, closed { kit, 1 };
        open.engine.noteOn(46, 1.0);
        closed.engine.noteOn(46, 1.0);
        open.run(0.04);
        closed.run(0.04);
        closed.engine.noteOn(42, 0.2);
        open.run(0.16);
        closed.run(0.16);
        const double ringing { open.rms(0.12, 0.17) }, choked { closed.rms(0.12, 0.17) };
        Check(choked < ringing * 0.01, "hi-hat: closing it chokes the open one (dB)", Db(choked) - Db(ringing));

        // A note choke too (and polyphonic aftertouch through it)
        Rig grabbed { kit, 1 };
        grabbed.engine.noteOn(49, 1.0);
        grabbed.run(0.03);
        grabbed.engine.choke(49);
        grabbed.run(0.15);
        Check(grabbed.rms(0.12, 0.17) < 1e-4, "choke: a crash grabbed goes quiet", grabbed.rms(0.12, 0.17));
    }

    // Resampling: 44.1 kHz recordings at 48 kHz keep their pitch; Tune moves it
    {
        Rig rig { kit, 1 };
        rig.engine.noteOn(38, 1.0);
        rig.run(0.2);
        const double f { rig.frequency(0.01, 0.16) };
        Check(std::abs(f - 1000.0) < 2.0, "resampling: 1 kHz stays 1 kHz (Hz)", f);

        Rig up { kit, 1 };
        up.params.set(Param::Tune + int(Piece::Snare), 12.0);
        up.engine.noteOn(38, 1.0);
        up.run(0.2);
        const double f2 { up.frequency(0.01, 0.08) };
        Check(std::abs(f2 - 2000.0) < 4.0, "Tune +12: an octave up (Hz)", f2);

        Rig down { kit, 1 };
        down.params.set(Param::Tune + int(Piece::Snare), -7.0);
        down.engine.noteOn(38, 1.0);
        down.run(0.3);
        const double f3 { down.frequency(0.01, 0.2) };
        Check(std::abs(f3 - 1000.0 * std::exp2(-7.0 / 12.0)) < 2.0, "Tune -7: a fifth down (Hz)", f3);

        // Dampen shortens it
        Rig damp { kit, 1 };
        damp.params.set(Param::Dampen + int(Piece::Snare), 1.0);
        damp.engine.noteOn(38, 1.0);
        damp.run(0.4);
        Rig loose { kit, 1 };
        loose.engine.noteOn(38, 1.0);
        loose.run(0.4);
        Check(damp.rms(0.12, 0.17) < loose.rms(0.12, 0.17) * 0.1, "Dampen: the hit shortened", damp.rms(0.12, 0.17) / loose.rms(0.12, 0.17));
    }

    // Anything at all: nothing but numbers
    {
        Rig rig { kit, Ports };
        uint32_t random { 12345u };
        auto next = [&] { random = random * 1664525u + 1013904223u; return random >> 8; };

        for (int round = 0; round < 60; round++)
        {
            for (int i = 0; i < Param::Count; i++)
                if (next() % 4 == 0)
                {
                    const ParamInfo &info { Info(i) };
                    rig.params.set(i, info.min + (info.max - info.min) * double(next() % 1000) / 999.0);
                }

            for (int n = int(next() % 6); n > 0; n--)
                rig.engine.noteOn(int(next() % 128), double(next() % 1000) / 999.0);

            if (next() % 10 == 0)
                rig.engine.choke(int(next() % 128));

            rig.run(0.02 + double(next() % 100) / 2000.0, 1 + int(next() % 512));
        }

        Check(rig.finite(), "random notes and parameters: no NaN nor infinity");
        Check(rig.peak() < 20.0, "random notes and parameters: bounded", rig.peak());
    }

    // The voices are limited
    {
        Rig rig { kit, 1 };

        for (int i = 0; i < 200; i++)
            rig.engine.noteOn(PlayedKeys()[size_t(i) % PlayedKeys().size()], 1.0);

        rig.run(0.05);
        const int voices { rig.engine.voicesNow.load() };
        Check(voices <= MaxVoices && voices > 8, "voices: at most MaxVoices", voices);
        Check(rig.finite(), "voices: stolen without NaN");

        rig.engine.controller(120, 0.0);
        rig.run(0.2);
        Check(rig.rms(0.2, 0.25) < 1e-5, "All Sound Off: silence", rig.rms(0.2, 0.25));
    }
}

long RssKb()
{
    std::ifstream status { "/proc/self/status" };
    std::string line;

    while (std::getline(status, line))
        if (line.rfind("VmRSS:", 0) == 0)
            return std::atol(line.c_str() + 6);

    return 0;
}

/// A hard rock groove at 120 BPM: eighth hi-hats, kick on 1 and 3 (and the "and" of 3), snare on 2
/// and 4, a crash every 4 bars, a tom fill on the 8th bar, everything at full velocity.
void Groove(Rig &rig, double seconds)
{
    const double eighth { 0.25 };
    const int steps { int(seconds / eighth) };

    for (int s = 0; s < steps; s++)
    {
        const int beat { s % 8 }, bar { s / 8 };

        if (bar % 8 == 7 && beat >= 4)
        {
            rig.engine.noteOn(beat < 6 ? 48 : 43, 1.0);
            rig.engine.noteOn(36, 1.0);
        }
        else
        {
            rig.engine.noteOn(42, 1.0);

            if (beat == 0 || beat == 4 || beat == 5)
                rig.engine.noteOn(36, 1.0);

            if (beat == 2 || beat == 6)
                rig.engine.noteOn(38, 1.0);
        }

        if (beat == 0 && bar % 4 == 0)
            rig.engine.noteOn(49, 1.0);

        rig.run(eighth);
    }
}

void RealTests()
{
    const std::string directory { Kit::DefaultDirectory() };
    auto kit { std::make_shared<Kit>(directory, false) };

    if (!kit->prepared())
    {
        std::printf("\nDRSKit isn't in %s: its tests skipped (drums-test --download)\n", directory.c_str());
        return;
    }

    std::printf("\nDRSKit (%s)\n", directory.c_str());
    const long rssBefore { RssKb() };
    const auto t0 { std::chrono::steady_clock::now() };
    const bool loaded { kit->loadNow() };
    const double loadSeconds { std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() };
    Check(loaded && kit->ready(), "loaded", loadSeconds);

    if (!kit->ready())
        return;

    std::printf("      cache %.0f MB, heads in memory %.1f MB, process memory +%.0f MB (resident, mapping included)\n",
                double(kit->cacheBytes()) / 1e6, double(kit->memoryBytes()) / 1e6, double(RssKb() - rssBefore) / 1e3);
    Check(int(kit->hits().size()) == HitCount, "every hit", double(kit->hits().size()));

    // Every key sounds, soft and hard; soft quieter
    {
        int silent { 0 }, louder { 0 }, bad { 0 };

        for (int key : PlayedKeys())
        {
            Rig soft { kit, 1 }, hard { kit, 1 };
            soft.engine.noteOn(key, 0.25);
            hard.engine.noteOn(key, 1.0);
            soft.run(0.4);
            hard.run(0.4);
            silent += hard.peak() < 1e-3;
            louder += hard.rms(0.0, 0.3) > soft.rms(0.0, 0.3);
            bad += !hard.finite() || !soft.finite();
        }

        const int keys { int(PlayedKeys().size()) };
        Check(silent == 0, "every key sounds", keys - silent);
        Check(louder == keys, "every key: hard louder than soft", louder);
        Check(bad == 0, "every key: numbers");
    }

    // The real snare is mostly on Snare Top, the kick on the kick's microphones
    {
        Rig rig { kit, Ports };
        rig.engine.noteOn(38, 0.9);
        rig.run(0.3);
        int best { 1 };

        for (int p = 2; p < Ports - 1; p++) // The close microphones (not the overheads nor the room)
            if (rig.energy(p, 0.0, 0.3) > rig.energy(best, 0.0, 0.3))
                best = p;

        Check(best == 3, "snare: loudest close microphone Snare Top", best);

        // The overheads: the hi-hat to the left, the ride to the right
        Rig hat { kit, Ports }, ride { kit, Ports };
        hat.engine.noteOn(42, 1.0);
        ride.engine.noteOn(51, 1.0);
        hat.run(0.3);
        ride.run(0.5);
        auto balance = [](const Rig &r, int port) {
            double l { 0.0 }, rr { 0.0 };

            for (size_t i = 0; i < r.out[0].size(); i++)
            {
                l += double(r.out[size_t(port * 2)][i]) * r.out[size_t(port * 2)][i];
                rr += double(r.out[size_t(port * 2 + 1)][i]) * r.out[size_t(port * 2 + 1)][i];
            }

            return Db(std::sqrt(l)) - Db(std::sqrt(rr));
        };
        const double hatBalance { balance(hat, 0) }, rideBalance { balance(ride, 0) };
        std::printf("      overheads: hi-hat L-R %+.1f dB, ride L-R %+.1f dB\n", hatBalance, rideBalance);
        Check(hatBalance > rideBalance, "overheads: the hi-hat left of the ride");
    }

    // The trim: a hard groove peaks near -3 dBFS
    {
        Rig rig { kit, 1, false };
        const auto start { std::chrono::steady_clock::now() };
        Groove(rig, 16.0);
        const double took { std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() };
        const double peak { Db(rig.peak()) };
        Check(peak > -6.0 && peak < -1.0, "a hard groove's peak (dBFS)", peak);
        Check(rig.finite(), "the groove: numbers");
        std::printf("      stereo: 16 s rendered in %.3f s (%.1f %% of one core)\n", took, took / 16.0 * 100.0);

        Rig multi { kit, Ports, false };
        const auto start2 { std::chrono::steady_clock::now() };
        Groove(multi, 16.0);
        const double took2 { std::chrono::duration<double>(std::chrono::steady_clock::now() - start2).count() };
        std::printf("      multi-output: 16 s rendered in %.3f s (%.1f %% of one core)\n", took2, took2 / 16.0 * 100.0);
        Check(std::abs(Db(multi.peak()) - peak) < 0.01, "multi-output: the same peak", Db(multi.peak()));
    }
}

}

int main(int argc, char **argv)
{
    if (argc > 1 && !std::strcmp(argv[1], "--download"))
    {
        Kit kit { Kit::DefaultDirectory(), false };
        std::printf("Downloading to %s\n", kit.directory().c_str());
        const auto start { std::chrono::steady_clock::now() };
        const bool ok { kit.downloadNow([](int64_t done, int64_t total) {
            std::printf("\r%.1f / %.1f MB", double(done) / 1e6, double(total) / 1e6);
            std::fflush(stdout);
        }) };
        const double took { std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() };
        std::printf("\n%s %s (%.1f s)\n", ok ? "Done." : "Failed:", kit.message().c_str(), took);

        if (!ok)
            return 1;
    }

    SyntheticTests();
    RealTests();
    std::printf("\n%d of %d checks passed\n", checks - failures, checks);
    return failures ? 1 : 0;
}
