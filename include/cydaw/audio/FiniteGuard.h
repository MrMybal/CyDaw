#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>

// A sample that is not a number never goes away by itself: a filter, a delay
// or a meter that receives one repeats it for ever, and a sound card may turn
// it into the loudest noise it has. Whoever hands sound over (a hosted
// plug-in, a node of a graph, a track, the master) checks the block once and
// silences it when it is broken.
namespace cydaw::audio {

// Whether every sample is a number. One addition a sample, no branch: a sum
// that met an infinity or a NaN cannot come back from it, and doubles cannot
// overflow on floats.
[[nodiscard]] inline bool allFinite(const float* const samples, const std::size_t count) noexcept
{
    double a = 0.0, b = 0.0, c = 0.0, d = 0.0;
    std::size_t at = 0;
    for (; at + 4 <= count; at += 4) {
        a += static_cast<double>(samples[at]);
        b += static_cast<double>(samples[at + 1]);
        c += static_cast<double>(samples[at + 2]);
        d += static_cast<double>(samples[at + 3]);
    }
    for (; at < count; ++at)
        a += static_cast<double>(samples[at]);
    return std::isfinite(a + b + c + d);
}

// Silences the block if one of its samples is not a number (the whole of it:
// what stands around a NaN is the noise of the same accident). True when the
// block was sound. No allocation, no lock.
inline bool sanitise(float* const samples, const std::size_t count) noexcept
{
    if (samples == nullptr || count == 0 || allFinite(samples, count))
        return true;
    std::fill_n(samples, count, 0.0f);
    return false;
}

// The same over planar channels, all silenced when one is broken.
inline bool sanitise(float* const* const channels, const std::size_t channelCount, const std::size_t offset,
                     const std::size_t count) noexcept
{
    if (channels == nullptr)
        return true;
    auto sound = true;
    for (std::size_t channel = 0; channel < channelCount && sound; ++channel)
        sound = channels[channel] == nullptr || allFinite(channels[channel] + offset, count);
    if (!sound)
        for (std::size_t channel = 0; channel < channelCount; ++channel)
            if (channels[channel] != nullptr)
                std::fill_n(channels[channel] + offset, count, 0.0f);
    return sound;
}

} // namespace cydaw::audio
