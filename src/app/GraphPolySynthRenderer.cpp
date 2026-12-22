#include <cydaw/base/File.h>
#include "MidiEffectsHost.h"
#include "GraphPolySynthRenderer.h"
#include "NativeDspRuntime.h"
#include "PlanSynthVoice.h"
#include "SamplerMapFile.h"
#include "SoundModelFile.h"

#include <cydaw/realtime/RtPublisher.h>

#include <cydaw/engine/BuiltinProcessors.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <vector>

namespace cydaw::app {
struct GraphPolySynthRenderer::Impl {
    Impl()
    {
        published.store(
            std::make_shared<const cydaw::engine::PolySynthGraphPlan>());
        for (auto voice = 0; voice < 32; ++voice)
            synthesiser.addVoice(new PlanSynthVoice(heard, synthesiser.context, PlanSynthVoice::Channels::notes));
        synthesiser.addSound(new PlanSynthSound());
        synthesiser.voicing = [this] {
            return heard != nullptr ? PlanSynthesiser::voicingOf(*heard) : PlanSynthesiser::Voicing {};
        };
        synthesiser.noteInfo = [this](const int note, const float velocity) {
            return heard != nullptr ? PlanSynthesiser::noteInfoOf(*heard, note, velocity, synthesiser.context.sampler)
                                    : PlanSynthesiser::NoteInfo {};
        };
    }

    cydaw::realtime::RtPublisher<cydaw::engine::PolySynthGraphPlan> published;
    // The plan of the block being rendered, the audio thread's: borrowed once
    // from `published`, or the copy a host's automation changed.
    const cydaw::engine::PolySynthGraphPlan* heard {};
    PlanSynthesiser synthesiser;
    // The plan's MIDI effects, free-running at the session's tempo.
    MidiEffectsHost midiEffects;
    cydaw::midi::EventBuffer notes;

    // The block's notes through the plan's MIDI effects.
    const cydaw::midi::EventBuffer& throughEffects(const cydaw::midi::EventBuffer& midi, const int startSample, const int numSamples,
                                           const cydaw::engine::PolySynthGraphPlan* current) noexcept
    {
        notes.clear();
        notes.addEvents(midi, 0, -1, 0);
        cydaw::engine::MidiEffectClock clock;
        clock.sampleRate = std::max(1.0, synthesiser.getSampleRate());
        clock.beatsPerMinute = NativeDspRuntime::sessionTempo();
        midiEffects.apply(notes, startSample, numSamples, current != nullptr ? current->midiEffects.get() : nullptr, clock);
        return notes;
    }

    void render(cydaw::audio::SampleBuffer<float>& output, const cydaw::midi::EventBuffer& midi, const int startSample,
                const int numSamples, const cydaw::engine::PolySynthGraphPlan* current) noexcept
    {
        heard = current;
        synthesiser.advance(static_cast<double>(numSamples) / std::max(1.0, synthesiser.getSampleRate()),
                            NativeDspRuntime::sessionTempo(), current);
        synthesiser.renderNextBlock(output, throughEffects(midi, startSample, numSamples, current), startSample, numSamples);
        heard = nullptr;
    }
};

GraphPolySynthRenderer::GraphPolySynthRenderer()
    : impl_(std::make_unique<Impl>()) {}
GraphPolySynthRenderer::~GraphPolySynthRenderer() = default;

void GraphPolySynthRenderer::prepare(const double sampleRate)
{
    impl_->synthesiser.setCurrentPlaybackSampleRate(std::max(1.0, sampleRate));
    impl_->midiEffects.prepare(std::max(1.0, sampleRate));
    impl_->notes.ensureSize(4'096);
}

void GraphPolySynthRenderer::release()
{
    impl_->synthesiser.allNotesOff(0, false);
}

void GraphPolySynthRenderer::setPlan(cydaw::engine::PolySynthGraphPlan plan)
{
    impl_->published.store(
        std::make_shared<const cydaw::engine::PolySynthGraphPlan>(
            sanitisePolySynthGraphPlan(plan)));
}

cydaw::engine::PolySynthGraphPlan GraphPolySynthRenderer::plan() const
{
    const auto current = impl_->published.current();
    return current != nullptr ? *current
                              : cydaw::engine::PolySynthGraphPlan {};
}

bool GraphPolySynthRenderer::enabled() const noexcept
{
    const auto current = impl_->published.read();
    return current != nullptr && current->enabled;
}

void GraphPolySynthRenderer::render(cydaw::audio::SampleBuffer<float>& output,
                                    const cydaw::midi::EventBuffer& midi,
                                    const int startSample,
                                    const int numSamples) noexcept
{
    const auto current = impl_->published.read();
    impl_->render(output, midi, startSample, numSamples, current.get());
}

void GraphPolySynthRenderer::renderChanged(cydaw::audio::SampleBuffer<float>& output, const cydaw::midi::EventBuffer& midi,
                                           const int startSample, const int numSamples, const PlanChange change,
                                           const void* context) noexcept
{
    // Declared first, so released last: the copies below go while it holds.
    const auto current = impl_->published.read();
    if (current == nullptr)
        return;
    auto plan = *current;
    if (change != nullptr)
        change(plan, context);
    const auto sanitised = sanitisePolySynthGraphPlan(plan);
    impl_->render(output, midi, startSample, numSamples, &sanitised);
}

void GraphPolySynthRenderer::renderWithPlan(
    cydaw::audio::SampleBuffer<float>& output, const cydaw::midi::EventBuffer& midi,
    const int startSample, const int numSamples,
    const cydaw::engine::PolySynthGraphPlan& plan) noexcept
{
    const auto sanitised = sanitisePolySynthGraphPlan(plan);
    impl_->render(output, midi, startSample, numSamples, &sanitised);
}

} // namespace cydaw::app
