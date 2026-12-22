#pragma once
#include <algorithm>
#include <cstddef>
#include <cydsp/core/CircularHistory.h>
#include <limits>
#include <new>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>
namespace cydaw::engine
{
// The delay line of every effect and synth, read sample by sample inside their
// feedback loops. The contract and the arithmetic, to the last bit, are
// cydsp::CircularHistory's (age zero is the last frame pushed, what was never
// pushed reads as zero, a frame that is not finite is refused); the code is
// here, inline and without a division, because that is where a reverb spends
// its time: the SDK's generic read is a call and takes a modulo for each of
// the four samples of a cubic, some two hundred of them a frame in ReverbPro.
//
// Copying, like the old vector, is control-thread work; push/read/reset keep
// all storage while rendering.
template <class T> class DspHistory
{
  public:
    DspHistory() = default;
    DspHistory(const DspHistory&) = default;
    DspHistory& operator=(const DspHistory&) = default;
    DspHistory(DspHistory&& other) noexcept { swap(other); }
    DspHistory& operator=(DspHistory&& other) noexcept
    {
        if (this != &other)
        {
            DspHistory taken(std::move(other));
            swap(taken);
        }
        return *this;
    }
    void prepare(std::size_t channels, std::size_t frames)
    {
        if (!channels || channels > 64 || !frames || frames > (1u << 24) || frames * channels > (1u << 27))
            throw std::invalid_argument("DSP history preparation");
        storage_.assign(channels * frames, T{});
        channels_ = channels;
        capacity_ = frames;
        head_ = filled_ = 0;
    }
    void reset() noexcept
    {
        std::fill(storage_.begin(), storage_.end(), T{});
        head_ = filled_ = 0;
    }
    void push(std::span<const T> frame) noexcept
    {
        if (frame.size() != channels_ || !capacity_)
            return;
        for (const T value : frame)
            if (!cydsp::isFinite(value))
                return;
        for (std::size_t channel = 0; channel < channels_; ++channel)
            storage_[channel * capacity_ + head_] = frame[channel];
        if (++head_ == capacity_)
            head_ = 0;
        if (filled_ < capacity_)
            ++filled_;
    }
    T read(std::size_t channel, double age, cydsp::HistoryInterpolation interpolation = cydsp::HistoryInterpolation::linear) const noexcept
    {
        if (!capacity_ || channel >= channels_ || !(age >= 0) || age > double(capacity_ - 1))
            return T{};
        const auto j = std::ptrdiff_t(age);
        const double t = age - double(j);
        const T* const line = storage_.data() + channel * capacity_;
        // Where the sample of age j is, when it and its neighbours on both
        // sides were all pushed and lie side by side (nearly always).
        const auto at = std::ptrdiff_t(head_) - 1 - j + (std::ptrdiff_t(head_) - 1 - j < 0 ? std::ptrdiff_t(capacity_) : 0);
        const bool together = j >= 1 && std::size_t(j) + 2 < filled_ && at >= 2 && std::size_t(at) + 1 < capacity_;
        const auto sample = [&](const std::ptrdiff_t offset) noexcept {
            return together ? double(line[at - offset]) : integer(line, j + offset);
        };
        if (interpolation == cydsp::HistoryInterpolation::nearest)
            return T(integer(line, j + (t >= .5 ? 1 : 0)));
        const double b = sample(0), c = sample(1);
        if (interpolation == cydsp::HistoryInterpolation::linear)
            return T(b + (c - b) * t);
        const double a = sample(-1), d = sample(2);
        if (interpolation == cydsp::HistoryInterpolation::lagrange3)
            return T(-a * t * (t - 1) * (t - 2) / 6 + b * (t + 1) * (t - 1) * (t - 2) / 2 - c * (t + 1) * t * (t - 2) / 2
                     + d * (t + 1) * t * (t - 1) / 6);
        return T(b + .5 * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a))));
    }
    std::size_t capacity() const noexcept { return capacity_; }
    std::size_t channels() const noexcept { return channels_; }

  private:
    void swap(DspHistory& other) noexcept
    {
        storage_.swap(other.storage_);
        std::swap(channels_, other.channels_);
        std::swap(capacity_, other.capacity_);
        std::swap(head_, other.head_);
        std::swap(filled_, other.filled_);
    }
    double integer(const T* line, std::ptrdiff_t age) const noexcept
    {
        if (age < 0 || std::size_t(age) >= filled_)
            return 0;
        auto at = std::ptrdiff_t(head_) - 1 - age;
        if (at < 0)
            at += std::ptrdiff_t(capacity_);
        return double(line[at]);
    }
    std::vector<T> storage_;
    std::size_t channels_{}, capacity_{}, head_{}, filled_{};
};
} // namespace cydaw::engine
