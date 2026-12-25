#include <cydaw/engine/ExternalSynth.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace cydaw::engine {
namespace {

class ExternalSynthCard final : public EffectProcessor {
public:
    using EffectProcessor::EffectProcessor;

    void prepare(const ProcessSpec& spec) override
    {
        glide_ = 1.0f - static_cast<float>(std::exp(-1.0 / (0.005 * std::max(1.0, spec.sampleRate))));
        reset();
    }

    void reset() noexcept override
    {
        level_ = -1.0f;
        // Said again to whoever plays it next: they know what they sent.
        said_.fill(std::numeric_limits<float>::quiet_NaN());
        sink_ = nullptr;
    }

    void process(const AudioBlockView input, const AudioBlockView output, const ProcessContext&) noexcept override
    {
        namespace external = external_synth;
        if (auto* const sink = external::KnobScope::current(); sink != nullptr) {
            if (sink != sink_) {
                said_.fill(std::numeric_limits<float>::quiet_NaN());
                sink_ = sink;
            }
            for (int knob = 0; knob < external::knobCount; ++knob) {
                const auto now = value(static_cast<std::size_t>(external::firstKnob + knob));
                auto& said = said_[static_cast<std::size_t>(knob)];
                if (now != said) {
                    said = now;
                    sink->synthKnob(knob, now, 0);
                }
            }
        }
        clearAudio(output);
        const auto decibels = value(external::returnLevel);
        const auto wanted = decibels <= -60.0f ? 0.0f : static_cast<float>(std::pow(10.0, decibels / 20.0));
        if (level_ < 0.0f)
            level_ = wanted;
        const auto frames = std::min(input.frameCount, output.frameCount);
        const auto channels = std::min(input.channelCount, output.channelCount);
        for (std::uint32_t frame = 0; frame < frames; ++frame) {
            level_ += (wanted - level_) * glide_;
            for (std::uint32_t channel = 0; channel < channels; ++channel)
                output.channel(channel)[frame] = input.channel(channel)[frame] * level_;
        }
        if (std::abs(level_ - wanted) < 1.0e-6f)
            level_ = wanted;
    }

private:
    float level_ { -1.0f };
    float glide_ { 1.0f };
    std::array<float, external_synth::knobCount> said_ {};
    external_synth::KnobSink* sink_ {};
};

} // namespace

std::unique_ptr<EffectProcessor> makeExternalSynthCard(const EffectDescriptor& descriptor)
{
    return std::make_unique<ExternalSynthCard>(descriptor);
}

} // namespace cydaw::engine
