#pragma once

#include "MidiOuts.h"
#include "VirtualAudioBus.h"

#include <cydaw/audio/Sources.h>

#include <array>
#include <atomic>
#include <cstdint>

// A hardware synth's sound coming back: the input it is plugged into, read in
// the place of an instrument track's voices, and how long it takes from a note
// sent to its sound heard here (measured by playing it, or typed), which the
// track then declares as its latency so the others wait for it.

namespace cydaw::app {

struct ExternalSynthState {
    enum class Measure : std::uint8_t { none, running, done, silent };
    bool open {}; // its MIDI port is there
    Measure measure { Measure::none };
    double measuredSeconds {}; // the last one done
    double spreadSeconds {};   // between its notes' shortest and longest
    float level {};            // what comes back, its peak since last asked
};

class ExternalSynthReturn {
public:
    // The control thread's.
    void follow(const ExternalSynthSetup& setup) noexcept;
    void measure() noexcept;
    [[nodiscard]] ExternalSynthState state() const noexcept;

    [[nodiscard]] int latencySamples(double rate) const noexcept;

    // The audio thread's: what comes back this block, into the track's own
    // region; and the notes a measure plays, by `play(status, note, velocity)`
    // at the block's first frame. `card` holds the inputs.
    template <typename Play>
    void render(const VirtualBusRouter& card, const audio::AudioSourceChannelInfo& output, const double rate, Play&& play) noexcept
    {
        if (output.buffer == nullptr || output.numSamples <= 0)
            return;
        const auto order = order_.load(std::memory_order_acquire);
        if (order != taken_) {
            taken_ = order;
            begin();
        }
        if (shot_ >= 0 && wantsNote(output.numSamples, rate))
            play(std::uint8_t { 0x90 }, testNote, std::uint8_t { 110 });
        std::array<const float*, VirtualAudioBus::maximumChannels> channels {};
        auto count = 0;
        const auto bus = bus_.load(std::memory_order_acquire);
        if (bus != 0 && card.inputBusBlock(bus, afterEffects_.load(std::memory_order_relaxed), output.numSamples, channels, count))
            take(channels, count, output);
        else
            count = 0;
        if (shot_ >= 0 && listen(channels, count, output.numSamples, rate))
            play(std::uint8_t { 0x80 }, testNote, std::uint8_t { 0 });
    }

private:
    static constexpr std::uint8_t testNote = 60;
    static constexpr int shots = 5;

    void begin() noexcept;
    [[nodiscard]] bool wantsNote(int frames, double rate) noexcept;
    void take(const std::array<const float*, VirtualAudioBus::maximumChannels>& channels, int count,
              const audio::AudioSourceChannelInfo& output) noexcept;
    // True when the note played is to be let go.
    [[nodiscard]] bool listen(const std::array<const float*, VirtualAudioBus::maximumChannels>& channels, int count, int frames,
                              double rate) noexcept;
    void finish(ExternalSynthState::Measure how, double rate) noexcept;

    std::atomic<std::uint64_t> bus_ {};
    std::atomic<bool> afterEffects_ { true };
    std::atomic<double> latency_ {};
    mutable std::atomic<float> level_ {};
    // A measure asked, and how it went.
    std::atomic<std::uint32_t> order_ {};
    std::atomic<ExternalSynthState::Measure> measure_ { ExternalSynthState::Measure::none };
    std::atomic<double> measured_ {};
    std::atomic<double> spread_ {};
    // The audio thread's: the measure's notes, one after the other.
    std::uint32_t taken_ {};
    int shot_ { -1 };
    std::int64_t quiet_ {}; // frames since it was last heard, before a note
    std::int64_t waited_ {};
    std::int64_t since_ { -1 }; // frames since its note, -1 before it
    bool held_ {};
    bool heard_ {};
    float noise_ {};
    std::array<double, shots> found_ {};
};

} // namespace cydaw::app
