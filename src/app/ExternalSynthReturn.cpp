#include "ExternalSynthReturn.h"

#include <cydaw/engine/ChannelLayout.h>

#include <algorithm>
#include <cmath>

namespace cydaw::app {

namespace {
// Between a measure's notes, the silence its noise is taken from.
constexpr auto quietSeconds = 0.2;
constexpr auto heldSeconds = 0.12;
// Nothing by then: it does not play, or its sound does not come back.
constexpr auto longestSeconds = 1.5;
// The softest start of a sound: -54 dB, or well over the noise.
constexpr auto softest = 0.002f;
constexpr auto overNoise = 5.0f;
// A noise this loud hides a note's start.
constexpr auto loudestNoise = 0.05f;
} // namespace

void ExternalSynthReturn::follow(const ExternalSynthSetup& setup) noexcept
{
    afterEffects_.store(setup.returnAfterEffects, std::memory_order_relaxed);
    latency_.store(setup.returnBus != 0 && std::isfinite(setup.latencySeconds) ? std::clamp(setup.latencySeconds, 0.0, 2.0) : 0.0,
                   std::memory_order_relaxed);
    bus_.store(setup.returnBus, std::memory_order_release);
}

void ExternalSynthReturn::measure() noexcept
{
    measure_.store(ExternalSynthState::Measure::running, std::memory_order_release);
    order_.fetch_add(1, std::memory_order_release);
}

ExternalSynthState ExternalSynthReturn::state() const noexcept
{
    ExternalSynthState state;
    state.measure = measure_.load(std::memory_order_acquire);
    state.measuredSeconds = measured_.load(std::memory_order_relaxed);
    state.spreadSeconds = spread_.load(std::memory_order_relaxed);
    state.level = level_.exchange(0.0f, std::memory_order_relaxed);
    return state;
}

int ExternalSynthReturn::latencySamples(const double rate) const noexcept
{
    return bus_.load(std::memory_order_acquire) == 0 || !(rate > 0.0)
               ? 0
               : static_cast<int>(std::lround(latency_.load(std::memory_order_relaxed) * rate));
}

void ExternalSynthReturn::begin() noexcept
{
    shot_ = 0;
    quiet_ = 0;
    waited_ = 0;
    since_ = -1;
    held_ = false;
    heard_ = false;
    noise_ = 0.0f;
}

bool ExternalSynthReturn::wantsNote(const int frames, const double rate) noexcept
{
    if (since_ >= 0 || static_cast<double>(quiet_) < quietSeconds * rate)
        return false;
    (void) frames;
    since_ = 0;
    held_ = true;
    heard_ = false;
    return true;
}

void ExternalSynthReturn::take(const std::array<const float*, VirtualAudioBus::maximumChannels>& channels, const int count,
                               const audio::AudioSourceChannelInfo& output) noexcept
{
    const auto width = std::min(output.buffer->getNumChannels(), VirtualAudioBus::maximumChannels);
    std::array<float*, VirtualAudioBus::maximumChannels> into {};
    for (int channel = 0; channel < width; ++channel)
        into[static_cast<std::size_t>(channel)] = output.buffer->getWritePointer(channel, output.startSample);
    engine::convertChannels(engine::channelConversion(count, width), channels.data(), into.data(), output.numSamples);
    auto peak = 0.0f;
    for (int channel = 0; channel < count; ++channel)
        for (int frame = 0; frame < output.numSamples; ++frame)
            peak = std::max(peak, std::abs(channels[static_cast<std::size_t>(channel)][frame]));
    if (peak > level_.load(std::memory_order_relaxed))
        level_.store(peak, std::memory_order_relaxed);
}

bool ExternalSynthReturn::listen(const std::array<const float*, VirtualAudioBus::maximumChannels>& channels, const int count, const int frames,
                                 const double rate) noexcept
{
    using Measure = ExternalSynthState::Measure;
    const auto loudest = [&](const int frame) {
        auto peak = 0.0f;
        for (int channel = 0; channel < count; ++channel)
            peak = std::max(peak, std::abs(channels[static_cast<std::size_t>(channel)][frame]));
        return peak;
    };
    if (since_ < 0) {
        // Waiting for the silence before a note: what is still there is its
        // noise once it no longer falls.
        waited_ += frames;
        auto peak = 0.0f;
        for (int frame = 0; frame < frames; ++frame)
            peak = std::max(peak, loudest(frame));
        if (peak > std::max(softest * 0.5f, noise_ * 1.5f)) {
            noise_ = peak;
            quiet_ = 0;
        } else {
            noise_ = std::max(peak, noise_ * 0.98f);
            quiet_ += frames;
        }
        // A synth that never falls silent: its noise is too loud to hear a
        // note start, or it goes on by itself.
        if (static_cast<double>(waited_) > 4.0 * rate) {
            if (noise_ > loudestNoise)
                finish(Measure::silent, rate);
            else
                quiet_ = static_cast<std::int64_t>(quietSeconds * rate) + 1;
        }
        return false;
    }
    if (!heard_) {
        const auto over = std::max(softest, noise_ * overNoise);
        for (int frame = 0; frame < frames; ++frame)
            if (loudest(frame) > over) {
                heard_ = true;
                found_[static_cast<std::size_t>(shot_)] = static_cast<double>(since_ + frame) / rate;
                break;
            }
    }
    since_ += frames;
    const auto letGo = held_ && static_cast<double>(since_) >= heldSeconds * rate;
    if (letGo)
        held_ = false;
    if (heard_ && !held_) {
        if (++shot_ >= shots) {
            finish(Measure::done, rate);
        } else {
            since_ = -1;
            quiet_ = 0;
            waited_ = 0;
        }
    } else if (!heard_ && static_cast<double>(since_) > longestSeconds * rate) {
        finish(Measure::silent, rate);
    }
    return letGo;
}

void ExternalSynthReturn::finish(const ExternalSynthState::Measure how, double) noexcept
{
    if (how == ExternalSynthState::Measure::done) {
        std::sort(found_.begin(), found_.end());
        measured_.store(found_[shots / 2], std::memory_order_relaxed);
        spread_.store(found_.back() - found_.front(), std::memory_order_relaxed);
    }
    shot_ = -1;
    measure_.store(how, std::memory_order_release);
}

} // namespace cydaw::app
