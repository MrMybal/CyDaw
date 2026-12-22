#pragma once

#include "PlanSynthesiser.h"

#include <cydaw/engine/PolyVoice.h>

#include <algorithm>
#include <cmath>
#include <optional>

// A thin host around the engine's PolyVoice for whoever plays one plan with a
// PlanSynthesiser: the graph editor's preview and the exported plug-in. (A
// MIDI track's voice, in AudioTrackController, does more: its modulators.)

namespace cydaw::app {

class PlanSynthSound final : public cydaw::audio::VoiceSound {
public:
    bool appliesToNote(int) override { return true; }
    bool appliesToChannel(int) override { return true; }
};

class PlanSynthVoice final : public cydaw::audio::AllocatedVoice, public PlanVoice {
public:
    // What the channels after the first carry. In CyDAW, one note each, with
    // its own expression (a bend of 24 semitones each way, a gain in CC 11
    // and 43). In another host, whatever it says: each has its pitch wheel,
    // and it bends as far as the instrument's own setting.
    enum class Channels { notes, keyboards };

    // `plan` points at the plan the voices play in the block being rendered
    // (null outside of one). `only`: the one model of the synth family they
    // will play, when that never changes.
    PlanSynthVoice(const engine::PolySynthGraphPlan* const& plan, const engine::prism::Context& context, const Channels channels,
                   const std::optional<engine::synth::Model> only = std::nullopt)
        : plan_(plan), context_(context), channels_(channels), only_(only)
    {
        voice_.setPrismContext(&context);
    }

    [[nodiscard]] double voicePitch() const noexcept override { return voice_.currentPitch(); }
    [[nodiscard]] int chokedBy() const noexcept override { return plan_ != nullptr ? voice_.chokedBy(*plan_) : 0; }

    bool canPlaySound(cydaw::audio::VoiceSound* sound) override { return dynamic_cast<PlanSynthSound*>(sound) != nullptr; }

    void startNote(const int note, const float velocity, cydaw::audio::VoiceSound*, const int pitchWheel) override
    {
        const auto rate = std::max(1.0, getSampleRate());
        const auto started = plan_ != nullptr
                             && (legato ? voice_.retarget(*plan_, note, velocity, rate)
                                        : voice_.startNote(*plan_, note, velocity, rate, glideFrom, softAttack));
        legato = false;
        glideFrom = -1.0;
        softAttack = false;
        expressive_ = channels_ == Channels::notes && !isPlayingChannel(1);
        wheel_ = pitchWheel;
        gainDb_ = 0.0;
        gainLow_ = 0;
        express();
        if (!started)
            clearCurrentNote();
    }

    void stopNote(float, const bool allowTailOff) override
    {
        // Legato preserves the sounding voice across a new start.
        if (legato)
            return;
        if ((choke || quickRelease) && allowTailOff) {
            // Choked, or one note at a time: this one gives way, quickly.
            voice_.fadeOut(choke ? 0.006 : 0.03);
            choke = false;
            quickRelease = false;
        } else {
            voice_.stopNote(allowTailOff);
        }
        if (!voice_.isActive())
            clearCurrentNote();
    }

    void setCurrentPlaybackSampleRate(const double rate) override
    {
        cydaw::audio::AllocatedVoice::setCurrentPlaybackSampleRate(rate);
        // Off the audio thread: the string's delay line is sized here for the
        // lowest note it will ever play, and the wavetable bank is built here
        // rather than under the first note.
        voice_.prepare(std::max(1.0, rate), only_);
    }

    void pitchWheelMoved(const int value) override { wheel_ = value; }

    void controllerMoved(const int controller, const int value) override
    {
        if (!expressive_)
            return;
        if (controller == 43)
            gainLow_ = value;
        else if (controller == 11)
            gainDb_ = static_cast<double>((value << 7) | gainLow_) / 16'383.0 * 60.0 - 48.0;
    }

    void renderNextBlock(cydaw::audio::SampleBuffer<float>& output, const int start, const int count) override
    {
        if (!voice_.isActive() || plan_ == nullptr) {
            clearCurrentNote();
            return;
        }
        express();
        if (!voice_.render(*plan_, output.getArrayOfWritePointers(), output.getNumChannels(), start, count,
                           std::max(1.0, getSampleRate())))
            clearCurrentNote();
    }

private:
    // How far the wheel bends this instrument, in semitones.
    [[nodiscard]] static double wheelRange(const engine::PolySynthGraphPlan& plan) noexcept
    {
        if (plan.waveform == engine::PolyOscillatorWaveform::prism)
            return plan.prismValues[static_cast<std::size_t>(engine::prism::voiceBase + engine::prism::voiceBendRange)];
        if (plan.waveform == engine::PolyOscillatorWaveform::family && plan.synthModel != engine::synth::Model::none)
            return std::round(plan.synthValues[static_cast<std::size_t>(engine::synth::voicingBend)]);
        return engine::PolyVoice::wheelSemitones;
    }

    void express() noexcept
    {
        const auto wheel = std::clamp((static_cast<double>(wheel_) - 8'192.0) / 8'192.0, -1.0, 1.0);
        if (channels_ == Channels::notes) {
            // Channel 1's wheel reaches every voice through the context.
            voice_.setExpression(expressive_ ? wheel * 24.0 : 0.0, gainDb_);
            return;
        }
        // The context holds the wheel moved last, which the instrument reads
        // by itself: what is left is this channel's distance to it.
        const auto apart = wheel - static_cast<double>(context_.pitchBend);
        voice_.setExpression(apart != 0.0 && plan_ != nullptr ? apart * wheelRange(*plan_) : 0.0, 0.0);
    }

    const engine::PolySynthGraphPlan* const& plan_;
    const engine::prism::Context& context_;
    const Channels channels_;
    const std::optional<engine::synth::Model> only_;
    engine::PolyVoice voice_;
    bool expressive_ {};
    int wheel_ { 8'192 };
    double gainDb_ {};
    int gainLow_ {};
};

} // namespace cydaw::app
