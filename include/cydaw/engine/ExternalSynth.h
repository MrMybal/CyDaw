#pragma once

#include "EffectProcessors.h"

#include <memory>

// The External Synth card: a hardware synth played by an instrument track, as
// a device of its chain. Its sound comes back through a sound card's input and
// passes through the card (its level only); its knobs are the synth's own
// controllers, which the card hands, as they move, to whoever renders the
// track: they leave as MIDI with the notes. Being a card's knobs they are
// automated, modulated, learnt and kept as any other's.

namespace cydaw::engine {

namespace external_synth {

inline constexpr const char* typeKey = "external-synth";
inline constexpr int knobCount = 64;
// Its parameters: the level of what comes back, then the knobs.
inline constexpr int returnLevel = 0;
inline constexpr int firstKnob = 1;
// A knob goes from 0 to this, as a controller does (a fine one has decimals).
inline constexpr float knobMaximum = 127.0f;

// Who takes the knobs while a track renders (the audio thread's, for the
// time of a block).
class KnobSink {
public:
    virtual ~KnobSink() = default;
    virtual void synthKnob(int knob, float value, int frame) noexcept = 0;
};

class KnobScope {
    inline static thread_local KnobSink* current_ = nullptr;
    KnobSink* before_;

public:
    explicit KnobScope(KnobSink* sink) noexcept : before_(current_) { current_ = sink; }
    ~KnobScope() { current_ = before_; }
    KnobScope(const KnobScope&) = delete;
    KnobScope& operator=(const KnobScope&) = delete;
    [[nodiscard]] static KnobSink* current() noexcept { return current_; }
};

} // namespace external_synth

[[nodiscard]] std::unique_ptr<EffectProcessor> makeExternalSynthCard(const EffectDescriptor& descriptor);

} // namespace cydaw::engine
