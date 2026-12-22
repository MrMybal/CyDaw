#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>

// What the plucked string's loop (the String card and the String voice) and
// the DC blockers share.
namespace cydaw::engine {

// A one-pole DC blocker's pole: its corner where 0.995 puts it at 48 kHz
// (about 38 Hz), whatever the rate. A fixed 0.995 moved it up an octave at
// 96 kHz and two at 192.
[[nodiscard]] inline double dcBlockerPole(const double sampleRate) noexcept
{
    return std::pow(0.995, 48'000.0 / std::max(8'000.0, sampleRate));
}

// The loss of one round trip of a string, for a level sixty decibels down
// after `decaySeconds`.
//
// The blocker inside the loop (y = x - x' + p y) is not neutral: well above
// its corner it gains up to 2 / (1 + p), 0.02 dB. Damped, the loop's own
// low-pass (a one-pole of coefficient `brightness`) takes more than that
// away. Undamped, a string whose loss is smaller (a high note, a long decay)
// gained level at every round trip and grew without end. What the two
// filters gain together at their loudest frequency is known, so where it is
// a gain the loss is kept above it, with enough left for that partial to die
// in at most twice the time asked. Every other string keeps its sound.
[[nodiscard]] inline float stringLoopFeedback(const double decaySeconds, const double sampleRate, const std::size_t length,
                                              const double brightness, const double blockerPole) noexcept
{
    const auto roundTrips = decaySeconds * sampleRate / static_cast<double>(std::max<std::size_t>(1, length));
    const auto asked = std::pow(0.001, 1.0 / std::max(1.0, roundTrips));
    // Both responses in c = 1 - cos(w): the blocker's 2c / (e^2 + 2pc), the
    // low-pass's b^2 / (b^2 + 2ac); their product peaks at c = e b / (2 sqrt(pa)).
    const auto e = 1.0 - blockerPole;
    const auto b = brightness;
    const auto a = 1.0 - brightness;
    const auto c = a > 0.0 ? std::min(2.0, e * b / (2.0 * std::sqrt(blockerPole * a))) : 2.0;
    const auto gain = std::sqrt(2.0 * c / (e * e + 2.0 * blockerPole * c) * b * b / (b * b + 2.0 * a * c));
    return static_cast<float>(gain > 1.0 ? std::min(asked, std::sqrt(asked) / gain) : asked);
}

} // namespace cydaw::engine
