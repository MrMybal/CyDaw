#include <cydaw/engine/ChannelLayout.h>
#include "cydaw/engine/Loudness.h"
#include <array>
#include <cydsp/processors/Biquad.h>
#include <stdexcept>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

namespace cydaw::engine {

namespace {

struct Biquad {
    double b0 {}, b1 {}, b2 {}, a1 {}, a2 {};

};

// The two stages of the K-weighting at any rate (the standard gives them
// at 48 kHz; these are the analog prototypes it comes from).
std::pair<Biquad, Biquad> kWeighting(const double rate)
{
    Biquad shelf;
    {
        const auto f0 = 1681.974450955533;
        const auto gainDb = 3.999843853973347;
        const auto q = 0.7071752369554196;
        const auto k = std::tan(std::numbers::pi * f0 / rate);
        const auto vh = std::pow(10.0, gainDb / 20.0);
        const auto vb = std::pow(vh, 0.4996667741545416);
        const auto a0 = 1.0 + k / q + k * k;
        shelf.b0 = (vh + vb * k / q + k * k) / a0;
        shelf.b1 = 2.0 * (k * k - vh) / a0;
        shelf.b2 = (vh - vb * k / q + k * k) / a0;
        shelf.a1 = 2.0 * (k * k - 1.0) / a0;
        shelf.a2 = (1.0 - k / q + k * k) / a0;
    }
    Biquad highPass;
    {
        const auto f0 = 38.13547087602444;
        const auto q = 0.5003270373238773;
        const auto k = std::tan(std::numbers::pi * f0 / rate);
        const auto a0 = 1.0 + k / q + k * k;
        highPass.b0 = 1.0;
        highPass.b1 = -2.0;
        highPass.b2 = 1.0;
        highPass.a1 = 2.0 * (k * k - 1.0) / a0;
        highPass.a2 = (1.0 - k / q + k * k) / a0;
    }
    return { shelf, highPass };
}

double weightOf(const int channel, const int channelCount) noexcept
{
    // The speakers at the listener's sides count half as much again; the ones
    // right behind (a 7.1's back pair, before its sides) as the front.
    switch (speakerRole(channelCount, channel)) {
    case SpeakerRole::lfe: return 0.0;
    case SpeakerRole::surroundLeft:
    case SpeakerRole::surroundRight: return 1.41;
    default: return 1.0;
    }
}

} // namespace

struct LoudnessMeter::State {
    struct Channel {
        double weight {};
        cydsp::Biquad<double> shelf;
        cydsp::Biquad<double> highPass;
    };
    static constexpr int blockSize = 1024;
    std::int64_t step { 1 };
    std::int64_t frames {};
    std::vector<Channel> channels;
    // The weighted squares, summed over the channels, in steps of 100 ms.
    std::vector<double> sums;
};

LoudnessMeter::LoudnessMeter(const int channelCount, const double sampleRate) : state_(std::make_unique<State>())
{
    if (channelCount <= 0 || sampleRate <= 0.0)
        return;
    state_->step = std::max<std::int64_t>(1, static_cast<std::int64_t>(std::llround(sampleRate * 0.1)));
    const auto [shelf, highPass] = kWeighting(sampleRate);
    state_->channels = std::vector<State::Channel>(static_cast<std::size_t>(channelCount));
    for (int channel = 0; channel < channelCount; ++channel) {
        auto& filters = state_->channels[static_cast<std::size_t>(channel)];
        filters.weight = weightOf(channel, channelCount);
        const auto configure = [sampleRate](auto& processor, const Biquad& c) {
            if (processor.prepare({ sampleRate, State::blockSize, 1 }) != cydsp::Status::ok)
                throw std::bad_alloc();
            if (processor.setCoefficients({ c.b0, c.b1, c.b2, c.a1, c.a2 }) != cydsp::Status::ok)
                throw std::runtime_error("K weighting coefficients");
        };
        configure(filters.shelf, shelf);
        configure(filters.highPass, highPass);
    }
}

LoudnessMeter::~LoudnessMeter() = default;

void LoudnessMeter::add(const float* const* channels, const int frames)
{
    auto& state = *state_;
    if (channels == nullptr || frames <= 0 || state.channels.empty())
        return;
    state.sums.resize(static_cast<std::size_t>((state.frames + frames + state.step - 1) / state.step), 0.0);
    std::array<double, State::blockSize> scratch {};
    double* pointer = scratch.data();
    for (std::size_t channel = 0; channel < state.channels.size(); ++channel) {
        auto& filters = state.channels[channel];
        if (filters.weight <= 0.0 || channels[channel] == nullptr)
            continue;
        for (int at = 0; at < frames; at += State::blockSize) {
            const auto count = std::min(State::blockSize, frames - at);
            std::copy_n(channels[channel] + at, count, scratch.begin());
            const cydsp::AudioBlock<double> block(&pointer, 1, static_cast<std::size_t>(count));
            if (filters.shelf.process(block, block) != cydsp::Status::ok || filters.highPass.process(block, block) != cydsp::Status::ok)
                throw std::runtime_error("K weighting filter");
            for (int i = 0; i < count; ++i)
                state.sums[static_cast<std::size_t>((state.frames + at + i) / state.step)] += filters.weight * scratch[i] * scratch[i];
        }
    }
    state.frames += frames;
}

double LoudnessMeter::integrated() const
{
    const auto& sums = state_->sums;
    const auto steps = sums.size();
    const auto step = state_->step;
    const auto frames = state_->frames;
    if (frames <= 0)
        return -70.0;
    // Blocks of four steps (400 ms), one step apart; a sound shorter than a
    // block is one block of what there is.
    std::vector<double> blocks;
    if (steps < 4) {
        double total = 0.0;
        for (const auto value : sums)
            total += value;
        blocks.push_back(total / static_cast<double>(frames));
    } else {
        for (std::size_t first = 0; first + 4 <= steps; ++first) {
            const auto length = std::min<std::int64_t>(4 * step, frames - static_cast<std::int64_t>(first) * step);
            blocks.push_back((sums[first] + sums[first + 1] + sums[first + 2] + sums[first + 3])
                             / static_cast<double>(std::max<std::int64_t>(1, length)));
        }
    }
    const auto loudnessOf = [](const double power) { return -0.691 + 10.0 * std::log10(std::max(power, 1.0e-20)); };
    const auto meanAbove = [&](const double threshold, bool& any) {
        double total = 0.0;
        std::size_t count = 0;
        for (const auto power : blocks)
            if (loudnessOf(power) > threshold) {
                total += power;
                ++count;
            }
        any = count > 0;
        return count > 0 ? total / static_cast<double>(count) : 0.0;
    };
    bool any = false;
    const auto absolute = meanAbove(-70.0, any);
    if (!any)
        return -70.0;
    const auto relative = meanAbove(loudnessOf(absolute) - 10.0, any);
    return any ? loudnessOf(relative) : loudnessOf(absolute);
}

double integratedLoudness(const float* const* channels, const int channelCount, const std::int64_t frames,
                          const double sampleRate)
{
    if (channels == nullptr || channelCount <= 0 || frames <= 0 || sampleRate <= 0.0)
        return -70.0;
    LoudnessMeter meter(channelCount, sampleRate);
    constexpr std::int64_t piece = 1 << 20;
    std::vector<const float*> from(static_cast<std::size_t>(channelCount));
    for (std::int64_t at = 0; at < frames; at += piece) {
        for (int channel = 0; channel < channelCount; ++channel)
            from[static_cast<std::size_t>(channel)] = channels[channel] != nullptr ? channels[channel] + at : nullptr;
        meter.add(from.data(), static_cast<int>(std::min(piece, frames - at)));
    }
    return meter.integrated();
}

} // namespace cydaw::engine
