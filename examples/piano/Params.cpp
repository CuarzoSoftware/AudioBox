/*
 * AudioBox Piano: the parameters (names, ranges, texts) and the presets.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Piano.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>

namespace Piano
{

namespace
{

constexpr ParamInfo Infos[Param::Count] {
    { "Volume", "Performance", -40.0, 12.0, 0.0, false },
    { "Dynamics", "Performance", 20.0, 60.0, 38.0, false },
    { "Touch", "Performance", -1.0, 1.0, 0.0, false },

    { "Tune", "Tuning", 415.0, 466.0, 440.0, false },
    { "Octave Stretching", "Tuning", 0.0, 2.0, 1.0, false },
    { "Temperament", "Tuning", 0.0, int(Temperament::Count) - 1, 0.0, true },
    { "Unison Width", "Tuning", 0.0, 5.0, 1.0, false },
    { "Condition", "Tuning", 0.0, 1.0, 0.05, false },

    { "Hammer Hardness", "Hammers", -1.0, 1.0, 0.0, false },
    { "Hardness at Forte", "Hammers", -1.0, 1.0, 0.0, false },
    { "Strike Point", "Hammers", 0.5, 2.0, 1.0, false },
    { "Hammer Noise", "Hammers", 0.0, 3.0, 1.0, false },
    { "Brightness", "Hammers", -6.0, 6.0, 0.0, false },
    { "Una Corda", "Hammers", 0.0, 1.0, 0.8, false },
    { "Felt", "Hammers", 0.0, 1.0, 0.0, false },

    { "Model", "Design", 0.0, int(Model::Count) - 1, 0.0, true },
    { "Sustain", "Design", 0.2, 3.0, 1.0, false },
    { "Direct Sound", "Design", 0.25, 3.0, 1.0, false },
    { "Aftersound", "Design", -20.0, 10.0, 0.0, false },
    { "Inharmonicity", "Design", 0.1, 4.0, 1.0, false },
    { "Sympathetic Resonance", "Design", 0.0, 3.0, 1.0, false },
    { "Duplex Scale", "Design", 0.0, 3.0, 1.0, false },
    { "Phantom Partials", "Design", 0.0, 3.0, 1.0, false },
    { "Soundboard Size", "Design", 0.5, 1.5, 1.0, false },

    { "Damper Position", "Action", 0.03, 0.5, 0.143, false },
    { "Damping Time", "Action", 0.03, 2.0, 0.3, false },
    { "Last Damper", "Action", 80.0, 108.0, 89.0, true },
    { "Release Noise", "Action", 0.0, 3.0, 1.0, false },
    { "Pedal Noise", "Action", 0.0, 3.0, 1.0, false },
    { "Key Noise", "Action", 0.0, 3.0, 1.0, false },

    { "Perspective", "Room", 0.0, 1.0, 0.0, true },
    { "Stereo Width", "Room", 0.0, 1.5, 1.0, false },
    { "Lid", "Room", 0.0, 1.0, 1.0, false },
    { "Reverb", "Room", -60.0, 0.0, -15.0, false },
    { "Room Size", "Room", 0.0, 1.0, 0.4, false },

    { "Quality", "Processing", 0.0, 2.0, 1.0, true },
};

const char *const ModelNames[int(Model::Count)] { "Grand", "Concert Grand", "Upright", "Fortepiano" };
const char *const TemperamentNames[int(Temperament::Count)] { "Equal", "Werckmeister III", "Kirnberger III", "Meantone", "Young" };
const char *const QualityNames[3] { "Eco", "Normal", "High" };
const char *const PerspectiveNames[2] { "Player", "Audience" };

bool IsLog(int index) noexcept
{
    return index == Param::DampingTime || index == Param::Sustain || index == Param::DirectSound || index == Param::Inharmonicity;
}

bool IsPercent(int index) noexcept
{
    return index == Param::UnisonWidth || index == Param::Condition || index == Param::HammerNoise || index == Param::SoftLevel
        || index == Param::Felt || index == Param::Sustain || index == Param::DirectSound || index == Param::Inharmonicity
        || index == Param::Sympathetic || index == Param::Duplex || index == Param::Longitudinal || index == Param::BoardSize
        || index == Param::ReleaseNoise || index == Param::PedalNoise || index == Param::ActionNoise || index == Param::Width
        || index == Param::Lid || index == Param::Room || index == Param::Stretch || index == Param::StrikePoint;
}

const char *const NoteNames[12] { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };

/* --------------------------------------------- Presets ------------------------------------------- */

const Preset Presets[] {
    { "Studio Grand", "The measured grand, as it was recorded: a small room, the lid open", { { -1, 0 } } },
    { "Concert Grand", "A bigger instrument in a hall: longer bass strings, a bigger soundboard",
      { { Param::Model, 1 }, { Param::Room, 0.68 }, { Param::Reverb, -11.0 }, { Param::Hardness, 0.1 }, { Param::Dynamics, 42.0 }, { -1, 0 } } },
    { "Classical Hall", "The concert grand from the tenth row",
      { { Param::Model, 1 }, { Param::Perspective, 1 }, { Param::Room, 0.85 }, { Param::Reverb, -7.0 }, { Param::Dynamics, 44.0 },
        { Param::Width, 0.8 }, { -1, 0 } } },
    { "Bright Pop", "Hard hammers voiced for a band: present, even, close",
      { { Param::Hardness, 0.45 }, { Param::HardnessVelocity, 0.3 }, { Param::Brightness, 1.5 }, { Param::Dynamics, 30.0 },
        { Param::Reverb, -17.0 }, { Param::Room, 0.3 }, { Param::Width, 1.2 }, { -1, 0 } } },
    { "Warm Ballad", "Soft hammers, a darker voice, a generous room",
      { { Param::Hardness, -0.4 }, { Param::Brightness, -1.0 }, { Param::Reverb, -10.0 }, { Param::Room, 0.6 }, { Param::Sympathetic, 1.4 },
        { -1, 0 } } },
    { "Jazz Club", "A grand in a small club, a little brighter",
      { { Param::Hardness, 0.15 }, { Param::Brightness, 0.4 }, { Param::Room, 0.22 }, { Param::Reverb, -18.0 }, { Param::Dynamics, 36.0 },
        { -1, 0 } } },
    { "Close Mic Rock", "Under the lid: hard, bright, hammers and all",
      { { Param::Hardness, 0.65 }, { Param::HardnessVelocity, 0.4 }, { Param::Brightness, 2.0 }, { Param::HammerNoise, 1.4 },
        { Param::Dynamics, 28.0 }, { Param::Reverb, -26.0 }, { Param::Width, 1.3 }, { -1, 0 } } },
    { "Dry Studio", "The grand with no room at all",
      { { Param::Reverb, -60.0 }, { -1, 0 } } },
    { "Upright", "A good upright piano against the wall",
      { { Param::Model, 2 }, { Param::Room, 0.3 }, { Param::Reverb, -18.0 }, { -1, 0 } } },
    { "Old Upright", "An upright that saw better days: out of tune, worn hammers, noisy",
      { { Param::Model, 2 }, { Param::Condition, 0.35 }, { Param::UnisonWidth, 2.5 }, { Param::Hardness, 0.3 }, { Param::Sustain, 0.8 },
        { Param::ActionNoise, 1.7 }, { Param::ReleaseNoise, 1.5 }, { Param::Room, 0.25 }, { Param::Reverb, -20.0 }, { -1, 0 } } },
    { "Honky-Tonk", "Strings far out of tune with each other, bright hammers",
      { { Param::Model, 2 }, { Param::UnisonWidth, 5.0 }, { Param::Condition, 0.45 }, { Param::Hardness, 0.5 }, { Param::Brightness, 1.0 },
        { Param::Reverb, -20.0 }, { Param::Room, 0.3 }, { -1, 0 } } },
    { "Felt Piano", "The felt strip down between hammers and strings: hushed, intimate",
      { { Param::Model, 2 }, { Param::Felt, 0.85 }, { Param::Dynamics, 30.0 }, { Param::Brightness, -0.5 }, { Param::ActionNoise, 2.0 },
        { Param::ReleaseNoise, 2.0 }, { Param::PedalNoise, 1.6 }, { Param::Reverb, -12.0 }, { Param::Room, 0.5 }, { -1, 0 } } },
    { "Ambient Felt", "A felted grand in a big space, the strings ringing along",
      { { Param::Felt, 0.7 }, { Param::Sympathetic, 2.0 }, { Param::Sustain, 1.4 }, { Param::Reverb, -5.0 }, { Param::Room, 1.0 },
        { Param::ActionNoise, 1.4 }, { -1, 0 } } },
    { "Una Corda Nocturne", "Soft hammers on two of three strings, for night music",
      { { Param::Hardness, -0.5 }, { Param::SoftLevel, 1.0 }, { Param::Reverb, -10.0 }, { Param::Room, 0.6 }, { -1, 0 } } },
    { "Fortepiano 1800", "A Viennese fortepiano: leather hammers, light strings, tuned low",
      { { Param::Model, 3 }, { Param::Tune, 430.0 }, { Param::Temperament, 4 }, { Param::Room, 0.45 }, { Param::Reverb, -14.0 },
        { Param::Dynamics, 32.0 }, { Param::DampingTime, 0.5 }, { -1, 0 } } },
    { "Well-Tempered", "The grand in Kirnberger III at baroque pitch",
      { { Param::Temperament, 2 }, { Param::Tune, 415.0 }, { Param::Room, 0.5 }, { Param::Reverb, -12.0 }, { -1, 0 } } },
    { "Meantone", "Pure thirds in the near keys, wolves in the far ones",
      { { Param::Temperament, 3 }, { Param::Room, 0.5 }, { Param::Reverb, -12.0 }, { -1, 0 } } },
    { "Bell Piano", "Stiff strings struck near the end: bells and gongs",
      { { Param::Inharmonicity, 4.0 }, { Param::StrikePoint, 0.6 }, { Param::Hardness, 0.6 }, { Param::Sustain, 1.6 },
        { Param::Reverb, -9.0 }, { Param::Room, 0.75 }, { -1, 0 } } },
};

}

const ParamInfo &Info(int index) noexcept { return Infos[std::clamp(index, 0, Param::Count - 1)]; }

const char *ModelName(int model) noexcept { return ModelNames[std::clamp(model, 0, int(Model::Count) - 1)]; }

const char *TemperamentName(int temperament) noexcept
{
    return TemperamentNames[std::clamp(temperament, 0, int(Temperament::Count) - 1)];
}

/* -------------------------------------------- Params --------------------------------------------- */

Params::Params() noexcept
{
    for (int i = 0; i < Param::Count; i++)
        m_values[i].store(Infos[i].def, std::memory_order_relaxed);
}

void Params::set(int index, double value) noexcept
{
    if (index < 0 || index >= Param::Count || !std::isfinite(value))
        return;

    const ParamInfo &info { Infos[index] };
    value = std::clamp(value, info.min, info.max);

    if (info.stepped)
        value = std::round(value);

    if (m_values[index].exchange(value, std::memory_order_relaxed) != value)
        m_generation.fetch_add(1, std::memory_order_release);
}

/* --------------------------------------------- Texts --------------------------------------------- */

std::string ValueText(int index, double value)
{
    char text[64];

    switch (index)
    {
    case Param::Volume:
        std::snprintf(text, sizeof(text), "%+.1f dB", value);
        return text;
    case Param::Dynamics:
        std::snprintf(text, sizeof(text), "%.0f dB", value);
        return text;
    case Param::Aftersound:
        std::snprintf(text, sizeof(text), "%+.1f dB", value);
        return text;
    case Param::Reverb:
        if (value <= Infos[Param::Reverb].min + 1e-9)
            return "Off";
        std::snprintf(text, sizeof(text), "%.1f dB", value);
        return text;
    case Param::Brightness:
        std::snprintf(text, sizeof(text), "%+.1f dB/oct", value);
        return text;
    case Param::Touch:
        if (std::abs(value) < 0.005)
            return "Normal";
        std::snprintf(text, sizeof(text), "%s %.0f%%", value < 0.0 ? "Light" : "Heavy", std::abs(value) * 100.0);
        return text;
    case Param::Hardness:
    case Param::HardnessVelocity:
        if (std::abs(value) < 0.005)
            return "Normal";
        std::snprintf(text, sizeof(text), "%s %.0f%%", value < 0.0 ? "Softer" : "Harder", std::abs(value) * 100.0);
        return text;
    case Param::Tune:
        std::snprintf(text, sizeof(text), "%.1f Hz", value);
        return text;
    case Param::Temperament: return TemperamentName(int(std::lrint(value)));
    case Param::Model: return ModelName(int(std::lrint(value)));
    case Param::Quality: return QualityNames[std::clamp(int(std::lrint(value)), 0, 2)];
    case Param::Perspective: return PerspectiveNames[std::clamp(int(std::lrint(value)), 0, 1)];
    case Param::DampingTime:
        std::snprintf(text, sizeof(text), value < 1.0 ? "%.0f ms" : "%.2f s", value < 1.0 ? value * 1000.0 : value);
        return text;
    case Param::DamperPosition:
        std::snprintf(text, sizeof(text), "1/%.1f", 1.0 / std::max(value, 1e-6));
        return text;
    case Param::LastDamper:
    {
        const int key { int(std::lrint(value)) };
        std::snprintf(text, sizeof(text), "%s%d", NoteNames[key % 12], key / 12 - 1);
        return text;
    }
    default:
        break;
    }

    if (IsPercent(index))
    {
        std::snprintf(text, sizeof(text), "%.0f%%", value * 100.0);
        return text;
    }

    std::snprintf(text, sizeof(text), "%g", value);
    return text;
}

bool TextValue(int index, const char *text, double &value)
{
    if (index < 0 || index >= Param::Count || !text)
        return false;

    const ParamInfo &info { Infos[index] };

    // Names ("Concert Grand", "Audience", "Off", "F6"…)
    if (info.stepped || index == Param::Reverb)
        for (int v = int(info.min); v <= int(info.max); v++)
            if (!strcasecmp(ValueText(index, v).c_str(), text))
            {
                value = v;
                return true;
            }

    if (index == Param::Reverb && !strcasecmp(text, "Off"))
    {
        value = info.min;
        return true;
    }

    if (index == Param::Touch || index == Param::Hardness || index == Param::HardnessVelocity)
    {
        if (!strcasecmp(text, "Normal"))
        {
            value = 0.0;
            return true;
        }

        for (const char *word : { "Light", "Heavy", "Softer", "Harder" })
        {
            const size_t length { std::strlen(word) };

            if (!strncasecmp(text, word, length))
            {
                const double amount { std::strtod(text + length, nullptr) / 100.0 };
                value = (word[0] == 'L' || word[0] == 'S') ? -amount : amount;
                return true;
            }
        }
    }

    if (index == Param::DamperPosition && !strncmp(text, "1/", 2))
    {
        const double d { std::strtod(text + 2, nullptr) };

        if (d <= 0.0)
            return false;

        value = 1.0 / d;
        return true;
    }

    char *end { nullptr };
    const double number { std::strtod(text, &end) };

    if (end == text)
        return false;

    while (*end == ' ')
        end++;

    if (IsPercent(index))
        value = number / 100.0;
    else if (index == Param::DampingTime)
        value = (*end == 'm' || *end == 'M') ? number / 1000.0 : number;
    else
        value = number;

    return true;
}

double Norm(int index, double value) noexcept
{
    const ParamInfo &info { Info(index) };

    if (IsLog(index))
        return std::log(std::clamp(value, info.min, info.max) / info.min) / std::log(info.max / info.min);

    return (std::clamp(value, info.min, info.max) - info.min) / (info.max - info.min);
}

double Value(int index, double norm) noexcept
{
    const ParamInfo &info { Info(index) };
    norm = std::clamp(norm, 0.0, 1.0);

    if (IsLog(index))
        return info.min * std::pow(info.max / info.min, norm);

    const double value { info.min + norm * (info.max - info.min) };
    return info.stepped ? std::round(value) : value;
}

/* --------------------------------------------- Presets ------------------------------------------- */

int PresetCount() noexcept { return int(sizeof(Presets) / sizeof(Presets[0])); }

const Preset &PresetAt(int index) noexcept { return Presets[std::clamp(index, 0, PresetCount() - 1)]; }

void PresetValues(int index, double *values) noexcept
{
    for (int i = 0; i < Param::Count; i++)
        values[i] = Infos[i].def;

    for (const Preset::Value &v : PresetAt(index).values)
    {
        if (v.param < 0)
            break;

        values[v.param] = v.value;
    }
}

}
