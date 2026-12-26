#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace cydaw::engine {

// Compact telemetry passed from the real-time audio thread to the UI. It is
// intentionally trivially copyable so it can use the lock-free SPSC queue.
// Peaks and mean squares gathered over several blocks: a screen shows sixty a
// second, a small block comes a thousand times.
class LevelGatherer final {
public:
    static constexpr std::size_t maximumChannels = 8;

    void add(const float* samples, const int count, const std::size_t channel) noexcept
    {
        auto peak = peak_[channel];
        double squares {};
        for (int index = 0; index < count; ++index) {
            const auto value = samples[index];
            peak = std::max(peak, std::abs(value));
            squares += static_cast<double>(value) * value;
        }
        peak_[channel] = peak;
        squares_[channel] += squares;
    }
    // After every channel's: whether there is enough for the screen.
    [[nodiscard]] bool enough(const int count, const double sampleRate) noexcept
    {
        frames_ += count;
        return static_cast<double>(frames_) >= sampleRate / 90.0;
    }
    template <typename Levels>
    void take(Levels& peak, Levels& rms, const std::size_t channels) noexcept
    {
        for (std::size_t channel = 0; channel < channels; ++channel) {
            peak[channel] = peak_[channel];
            rms[channel] = static_cast<float>(std::sqrt(squares_[channel] / std::max<double>(1.0, static_cast<double>(frames_))));
        }
        peak_.fill(0.0f);
        squares_.fill(0.0);
        frames_ = 0;
    }

private:
    std::array<float, maximumChannels> peak_ {};
    std::array<double, maximumChannels> squares_ {};
    std::int64_t frames_ {};
};

// What a level meter shows: the loudest sample and the mean level of each
// channel since the frame before.
struct LevelFrame final {
    std::array<float, LevelGatherer::maximumChannels> peak {};
    std::array<float, LevelGatherer::maximumChannels> rms {};
    std::uint32_t channelCount {};
};

struct AudioAnalysisFrame final {
    // Consecutive samples, the most recent last — not a decimated block. A
    // spectrum drawn in hertz behind an EQ curve has to be calibrated, and
    // has to resolve the low end: two thousand and forty-eight samples at
    // forty-eight kilohertz separate frequencies twenty-three hertz apart.
    static constexpr std::size_t waveformCapacity = 2'048;
    static constexpr std::size_t maximumChannels = 8;

    std::array<float, waveformCapacity> waveform {};
    std::array<float, maximumChannels> peak {};
    std::array<float, maximumChannels> rms {};
    std::uint32_t waveformCount {};
    std::uint32_t channelCount {};
    float sampleRate { 48'000.0f };
    std::uint64_t sequence {};
};

// The level at each of `count` frequencies spaced logarithmically from
// `minimumHz` to `maximumHz`, as 0..1 over an eighty-decibel range. One
// Goertzel per bin: a two-term recurrence per sample rather than a sine and
// a cosine, and it accepts any frequency, so the bins can sit exactly where
// an EQ plot draws them. This is the one place a spectrum is computed;
// the graph cards, the module editor and the EQ curve all read it.
void computeLogSpectrum(const AudioAnalysisFrame& frame, double minimumHz,
                        double maximumHz, float* bins, std::size_t count);

} // namespace cydaw::engine
