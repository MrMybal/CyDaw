#include <cydaw/base/Text.h>
#pragma once
#include "../native_plugin/NativeRuntime.h"
#include "OfflineRender.h"
#include <atomic>
#include <cmath>
#include <limits>
namespace cydaw::app
{
// Desktop and exported plugins execute the same native runtime. Buffers are
// borrowed structurally: no GUI/audio framework ABI is required here.
using cydaw::native::isControlOnlyNativeKind;
class NativeDspRuntime final : public cydaw::native::NativeDspRuntime
{
    using Base = cydaw::native::NativeDspRuntime;

  public:
    [[nodiscard]] cydaw::base::Result setGraph(const engine::NativeDspGraph &graph);
    [[nodiscard]] cydaw::base::Result updateParameters(const engine::NativeDspGraph &graph);
    template<class Buffer>[[nodiscard]] bool process(Buffer& buffer,int start,int frames) noexcept {return process(buffer,start,frames,std::numeric_limits<double>::quiet_NaN());}
    template<class Buffer>[[nodiscard]] bool process(Buffer& buffer,int start,int frames,double seconds) noexcept {
        cydaw::native::PlanarBuffer view{buffer.getArrayOfWritePointers(),buffer.getNumChannels(),buffer.getNumSamples()};
        // Nothing came in for long, and nothing came out: the effects rest
        // until something does, or a setting is touched.
        const auto quiet = mayRest_.load(std::memory_order_acquire) && OfflineRender::current == nullptr
                           && silent(buffer, start, frames) && extrasSilent(frames);
        if (woken_.exchange(false, std::memory_order_acq_rel) || !quiet)
            quietFrames_ = 0;
        const auto enough = restAfter_.load(std::memory_order_relaxed);
        if (quiet && quietFrames_ >= enough) {
            resting_.store(true, std::memory_order_relaxed);
            for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
                std::fill_n(buffer.getArrayOfWritePointers()[channel] + start, frames, 0.0f);
            Base::setExtraInputs(nullptr, 0);
            extraCount_ = 0;
            return true;
        }
        resting_.store(false, std::memory_order_relaxed);
        // A render plays the graph as it is, from its first sample.
        if (OfflineRender::current != nullptr)
            Base::finishChange();
        const auto done = Base::process(view, start, frames, seconds);
        extraCount_ = 0;
        quietFrames_ = quiet && silent(buffer, start, frames) && Base::quietInside() ? quietFrames_ + frames : 0;
        return done;
    }
    // Whether it does nothing now (nothing comes in, nothing rings).
    [[nodiscard]] bool resting() const noexcept { return resting_.load(std::memory_order_relaxed); }
    void prepare(const double rate, const int block, const int channels)
    {
        wake(rate);
        Base::prepare(rate, block, channels);
    }
    void configure(const double rate, const int block, const int channels)
    {
        wake(rate);
        Base::configure(rate, block, channels);
    }
    [[nodiscard]] bool updateNodeParametersRealtime(const engine::NativeDspNode &node) noexcept
    {
        woken_.store(true, std::memory_order_release);
        return Base::updateNodeParametersRealtime(node);
    }
    void setAutomation(std::vector<AutomationLane> lanes)
    {
        automated_ = !lanes.empty();
        Base::setAutomation(std::move(lanes));
        allowRest();
    }
    // `first`: where the next process() starts in them (a block in pieces).
    template <class Buffer>
    void setExtraInputs(const Buffer *const *buses, std::size_t count, const int first = 0) noexcept
    {
        std::array<const cydaw::native::PlanarBuffer *, maximumExtraInputs> views{};
        extraCount_ = 0;
        for (std::size_t i = 0; i < std::min(count, maximumExtraInputs); ++i)
            if (buses != nullptr && buses[i] != nullptr && buses[i]->getNumSamples() > first)
            {
                const auto channels = std::min(buses[i]->getNumChannels(), maximumExtraChannels);
                for (int channel = 0; channel < channels; ++channel)
                    extraChannels_[i][static_cast<std::size_t>(channel)] =
                        const_cast<float *>(buses[i]->getReadPointer(channel, first));
                extraViews_[i] = {extraChannels_[i].data(), channels, buses[i]->getNumSamples() - first};
                views[i] = &extraViews_[i];
                extras_[extraCount_++] = {i, channels, buses[i]->getNumSamples() - first};
            }
        Base::setExtraInputs(views.data(), views.size());
    }
    void setExtraInputs(std::nullptr_t,std::size_t) noexcept {extraCount_=0;Base::setExtraInputs(nullptr,0);}

  private:
    static constexpr int maximumExtraChannels = 8;
    // Under -120 dB.
    static constexpr float inaudible = 1.0e-6f;
    static bool silent(const float *const samples, const int count) noexcept
    {
        for (int index = 0; index < count; ++index)
            if (!(std::abs(samples[index]) < inaudible))
                return false;
        return true;
    }
    template <class Buffer> static bool silent(Buffer &buffer, const int start, const int frames) noexcept
    {
        for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
            if (!silent(buffer.getArrayOfWritePointers()[channel] + start, frames))
                return false;
        return true;
    }
    [[nodiscard]] bool extrasSilent(const int frames) const noexcept
    {
        for (std::size_t index = 0; index < extraCount_; ++index)
            for (int channel = 0; channel < extras_[index].channels; ++channel)
                if (!silent(extraChannels_[extras_[index].bus][static_cast<std::size_t>(channel)], std::min(frames, extras_[index].frames)))
                    return false;
        return true;
    }
    // Longer than any effect here keeps a sound to itself (a delay's time).
    void wake(const double rate) noexcept
    {
        restAfter_.store(static_cast<std::int64_t>(std::max(8'000.0, rate) * 20.0), std::memory_order_relaxed);
        woken_.store(true, std::memory_order_release);
    }
    // Only a graph whose sound all comes from its input, with nothing that
    // moves it by itself.
    void allowRest() noexcept
    {
        woken_.store(true, std::memory_order_release);
        mayRest_.store(passive_ && !automated_, std::memory_order_release);
    }
    struct Extra
    {
        std::size_t bus{};
        int channels{};
        int frames{};
    };
    std::array<Extra, maximumExtraInputs> extras_{};
    std::size_t extraCount_{};
    std::int64_t quietFrames_{};
    std::atomic<std::int64_t> restAfter_{960'000};
    std::atomic<bool> mayRest_{};
    std::atomic<bool> woken_{};
    std::atomic<bool> resting_{};
    bool passive_{};
    bool automated_{};
    std::array<cydaw::native::PlanarBuffer, maximumExtraInputs> extraViews_{};
    std::array<std::array<float *, maximumExtraChannels>, maximumExtraInputs> extraChannels_{};
};
[[nodiscard]] inline engine::NativeDspGraph makePassthroughAudioGraph()
{
    return cydaw::native::makePassthroughAudioGraph();
}
} // namespace cydaw::app
