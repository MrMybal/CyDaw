#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

#include <cydaw/audio/SampleBuffer.h>
#include <cydaw/engine/BiquadDesign.h>
#include <cydaw/engine/DspHistory.h>
#include <cydsp/math/DspMath.h>
#include <cydsp/math/Window.h>
#include <limits>

// The small parts the native effects' processors are made of (MixEffects.cpp,
// SuiteEffects.cpp): biquads and one-poles with their states, a delay line
// read between samples, an oversampler, and the conversions they share.
// Internal to the engine; nothing here allocates once prepared.

namespace cydaw::engine::dsp {

inline constexpr double kPi = std::numbers::pi;
inline constexpr std::size_t kChannels = 8;

// 2^x and log2(x) to a hundred-billionth, a third of the time the library's
// take: a compressor turns every sample into decibels and back, band by
// band, and the last digits of a double say nothing about a gain. Out of
// their range (or not a number), the library's.
inline double quickExp2(const double x) noexcept
{
    if (!(x > -1'000.0 && x < 1'000.0))
        return std::exp2(x);
    // The nearest whole power as an exponent, the rest (half an octave at
    // most) by the exponential's series.
    const auto whole = static_cast<int>(x + (x >= 0.0 ? 0.5 : -0.5));
    const auto r = (x - whole) * std::numbers::ln2;
    const auto r2 = r * r;
    const auto r4 = r2 * r2;
    const auto series = (1.0 + r) + r2 * (1.0 / 2.0 + r * (1.0 / 6.0)) + r4 * (1.0 / 24.0 + r * (1.0 / 120.0))
                        + r4 * r2 * (1.0 / 720.0 + r * (1.0 / 5'040.0)) + r4 * r4 * (1.0 / 40'320.0 + r * (1.0 / 362'880.0));
    return series * std::bit_cast<double>(static_cast<std::uint64_t>(whole + 1'023) << 52);
}
inline double quickLog2(const double x) noexcept
{
    if (!(x > 1.0e-300 && x < 1.0e300))
        return std::log2(x);
    constexpr std::uint64_t mantissa = (std::uint64_t { 1 } << 52) - 1;
    const auto bits = std::bit_cast<std::uint64_t>(x);
    auto exponent = static_cast<int>(bits >> 52) - 1'023;
    auto m = std::bit_cast<double>((bits & mantissa) | (std::uint64_t { 1'023 } << 52));
    if (m > std::numbers::sqrt2) {
        m *= 0.5;
        ++exponent;
    }
    // m between 0.707 and 1.414: twice the inverse hyperbolic tangent of
    // (m - 1) / (m + 1), a series that closes fast.
    const auto z = (m - 1.0) / (m + 1.0);
    const auto z2 = z * z;
    const auto z4 = z2 * z2;
    const auto series = (1.0 + z2 * (1.0 / 3.0)) + z4 * (1.0 / 5.0 + z2 * (1.0 / 7.0)) + z4 * z4 * (1.0 / 9.0 + z2 * (1.0 / 11.0))
                        + z4 * z4 * z4 * (1.0 / 13.0);
    return exponent + 2.0 * std::numbers::log2e * z * series;
}

inline double dbToGain(const double db) noexcept
{
    // 20 log10(2) decibels double an amplitude.
    return db == 0.0 ? 1.0 : quickExp2(db * 0.16609640474436813);
}

inline double gainToDb(const double gain) noexcept { return quickLog2(std::max(gain, 1.0e-12)) * 6.020599913279624; }

// The smallest of the last `length` values pushed, at a constant cost.
class SlidingMinimum {
public:
    void prepare(const std::size_t capacity)
    {
        values_.assign(capacity + 1, 1.0);
        times_.assign(capacity + 1, 0);
        clear();
    }
    void clear() noexcept
    {
        head_ = 0;
        size_ = 0;
        time_ = 0;
    }
    double push(const double value, const std::size_t length) noexcept
    {
        const auto capacity = values_.size();
        // Values behind that are not smaller can never be the minimum again.
        while (size_ > 0 && values_[(head_ + size_ - 1) % capacity] >= value)
            --size_;
        values_[(head_ + size_) % capacity] = value;
        times_[(head_ + size_) % capacity] = time_;
        ++size_;
        // Out of the window: gone.
        while (size_ > 0 && time_ - times_[head_] >= static_cast<std::uint64_t>(std::max<std::size_t>(1, length))) {
            head_ = (head_ + 1) % capacity;
            --size_;
        }
        ++time_;
        return values_[head_];
    }

private:
    std::vector<double> values_;
    std::vector<std::uint64_t> times_;
    std::size_t head_ {};
    std::size_t size_ {};
    std::uint64_t time_ {};
};

// The coefficient of a one-pole smoother of that many milliseconds.
inline double smoothing(const double milliseconds, const double rate) noexcept
{
    return quickExp2(-std::numbers::log2e / (std::max(0.001, milliseconds) * 0.001 * rate));
}

// A follower that covers `share` of the way a sample at 48 kHz
// (x += (target - x) * share), as fast in time at any other rate.
inline double followAt48k(const double share, const double rate) noexcept
{
    return rate == 48'000.0 ? share : 1.0 - std::pow(1.0 - share, 48'000.0 / std::max(1.0, rate));
}

inline int choice(const float value, const int count) noexcept
{
    return std::clamp(static_cast<int>(std::lround(value)), 0, count - 1);
}

// Fused feedback/sample path: retain until CyDSP exposes a prepared sample API.
struct Biquad {
    BiquadCoefficients c;
    double z1 {};
    double z2 {};
    void reset() noexcept { z1 = z2 = 0.0; }
    double operator()(const double x) noexcept
    {
        const auto y = c.b0 * x + z1;
        z1 = c.b1 * x - c.a1 * y + z2;
        z2 = c.b2 * x - c.a2 * y;
        return y;
    }
};

// One pole: its low-pass, and the high-pass that is what the low-pass leaves.
struct OnePole {
    double coefficient {};
    double state {};
    void design(const double hz, const double rate) noexcept
    {
        coefficient = std::exp(-2.0 * kPi * std::clamp(hz, 1.0, rate * 0.45) / rate);
    }
    double lowPass(const double x) noexcept
    {
        state = x + coefficient * (state - x);
        return state;
    }
    double highPass(const double x) noexcept { return x - lowPass(x); }
};

// A delay line read between samples (linear).
class Delay {
public:
  void prepare(std::size_t samples)
  {
      std::size_t size = 1;
      while (size < samples + 4)
          size <<= 1;
      history_.prepare(1, size);
  }
  void reset() noexcept { history_.reset(); }
  void push(double x) noexcept { history_.push({&x, 1}); }
  [[nodiscard]] double read(double delay) const noexcept
  {
      if (!history_.capacity())
          return 0;
      return history_.read(0, std::clamp(delay, 0.0, double(history_.capacity() - 3)));
  }

private:
  DspHistory<double> history_;
};

// Up and down by 2 or 4: a linear-phase windowed-sinc filter of 16 taps a
// factor and one, so the way there and back delays the sound 16 samples
// (the amp's, AmpEffects.cpp).
class Oversampler {
public:
    void prepare(const int factor)
    {
        factor_ = std::max(1, factor);
        if (factor_ > 16)
            throw std::invalid_argument("Oversampling factor");
        taps_ = 16 * factor_ + 1;
        coefficients_.assign(static_cast<std::size_t>(taps_), 0.0);
        const auto cutoff = 0.45 / static_cast<double>(factor_);
        const auto middle = (taps_ - 1) * 0.5;
        cydsp::WindowParameters windowOptions;
        windowOptions.type = cydsp::WindowType::kaiser;
        windowOptions.beta = 7;
        std::vector<double> windowValues(static_cast<std::size_t>(taps_));
        const auto status = cydsp::makeWindow(windowOptions, windowValues);
        if (status != cydsp::Status::ok)
            throw std::invalid_argument("Kaiser window");
        auto sum = 0.0;
        for (int n = 0; n < taps_; ++n) {
            const auto t = n - middle;
            const auto sinc = t == 0.0 ? 2.0 * cutoff : std::sin(2.0 * kPi * cutoff * t) / (kPi * t);
            const auto window = windowValues[static_cast<std::size_t>(n)];
            coefficients_[static_cast<std::size_t>(n)] = sinc * window;
            sum += sinc * window;
        }
        for (auto& c : coefficients_)
            c /= sum;
        const auto upTaps = static_cast<std::size_t>((taps_ + factor_ - 1) / factor_ + 1);
        upHistory_.prepare(upTaps);
        downHistory_.prepare(static_cast<std::size_t>(taps_));
        for (int phase = 0; phase < factor_; ++phase)
        {
            auto& taps = polyphase_[static_cast<std::size_t>(phase)];
            taps.assign(upTaps, 0.0);
            for (int k = 0, j = phase; j < taps_; ++k, j += factor_)
                taps[static_cast<std::size_t>(k)] = coefficients_[static_cast<std::size_t>(j)];
        }
    }
    void reset() noexcept
    {
        upHistory_.reset();
        downHistory_.reset();
    }
    [[nodiscard]] int factor() const noexcept { return factor_; }
    [[nodiscard]] int latency() const noexcept { return factor_ > 1 ? 16 : 0; }
    void up(const double x, double* out) noexcept
    {
        if (factor_ == 1) {
            out[0] = x;
            return;
        }
        upHistory_.push(x);
        const auto heard = upHistory_.latest();
        for (int phase = 0; phase < factor_; ++phase) {
            auto sum = 0.0;
            const auto status = audio::preparedBufferVectorOps().dot(polyphase_[static_cast<std::size_t>(phase)], heard, sum);
            assert(status == cydsp::Status::ok);
            (void)status;
            out[phase] = sum * factor_;
        }
    }
    double down(const double* in) noexcept
    {
        if (factor_ == 1)
            return in[0];
        for (int phase = 0; phase < factor_; ++phase)
            downHistory_.push(in[phase]);
        auto sum = 0.0;
        const auto status = audio::preparedBufferVectorOps().dot(coefficients_, downHistory_.latest(), sum);
        assert(status == cydsp::Status::ok);
        (void)status;
        return sum;
    }

private:
    // The last samples, the newest first and side by side, as the filters'
    // dot products read them: written backwards through a longer buffer and
    // moved to its end when it runs out, not shifted whole at every sample.
    class Window {
    public:
        void prepare(const std::size_t size)
        {
            size_ = size;
            samples_.assign(size + slack, 0.0);
            at_ = slack;
        }
        void reset() noexcept
        {
            std::fill(samples_.begin(), samples_.end(), 0.0);
            at_ = slack;
        }
        void push(const double x) noexcept
        {
            if (at_ == 0) {
                std::copy_backward(samples_.begin(), samples_.begin() + static_cast<std::ptrdiff_t>(size_ - 1), samples_.end());
                at_ = slack + 1;
            }
            samples_[--at_] = x;
        }
        [[nodiscard]] std::span<const double> latest() const noexcept { return { samples_.data() + at_, size_ }; }

    private:
        static constexpr std::size_t slack = 256;
        std::vector<double> samples_;
        std::size_t size_ {};
        std::size_t at_ {};
    };

    int factor_ { 1 };
    int taps_ { 1 };
    std::array<std::vector<double>, 16> polyphase_;
    std::vector<double> coefficients_;
    Window upHistory_;
    Window downHistory_;
};

} // namespace cydaw::engine::dsp
