#pragma once

#include <cydaw/audio/Transport.h>
#include <cydaw/base/Text.h>
#include <cydaw/base/Thread.h>
#include <cydaw/engine/ExternalSynth.h>
#include <cydaw/engine/TempoMap.h>
#include <cydaw/midi/Devices.h>
#include <cydaw/realtime/SpscRing.h>

#include <array>
#include <atomic>
#include <bitset>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// What leaves for the hardware: the instrument tracks' notes, the knobs, bank
// and program of the external synths they play, the clock of the ports that
// follow the song. The audio thread says what and when, on the sound card's
// own time; a thread of its own sends it.

namespace cydaw::app {

// How a hardware synth is spoken to (the External Synth card's settings).
struct ExternalSynthSetup {
    // A knob: the control that hears it ("cc/<n>", "cc14/<n>", "nrpn/<n>",
    // "rpn/<n>", "bend", "pressure", "sysex/<bytes>": an address of Control.h
    // without its channel), and the course its 0..127 stands for.
    struct Knob {
        std::string address;
        double minimum {};
        double maximum { 127.0 };
        // The address's own last value (127, or 16383 for a fine one).
        double full { 127.0 };
        // What it goes by (128 for a parameter whose fine half stays 0).
        double step { 1.0 };
        int channel {}; // 0: the synth's
        bool operator==(const Knob&) const = default;
    };
    int channel { 1 };
    int programChannel {}; // 0: the synth's
    // -1: not sent.
    int bankHigh { -1 };
    int bankLow { -1 };
    int program { -1 };
    // Its port follows the song: the clock, and its start and stop.
    bool clock {};
    bool transport { true };
    // Its sound comes back through this input (0: heard outside CyDAW).
    std::uint64_t returnBus {};
    bool returnAfterEffects { true };
    // From a note sent to its sound heard here.
    double latencySeconds {};
    std::vector<Knob> knobs;
    // The knobs the user set: sent again with the program. The others are
    // left as the synth's program has them until they move.
    std::bitset<engine::external_synth::knobCount> touched;
    std::array<float, engine::external_synth::knobCount> values {};
    bool operator==(const ExternalSynthSetup&) const = default;
};

// A track's notes on their way to its MIDI output: the audio thread queues
// them, the outputs' thread sends them.
struct TrackMidiOut {
    struct Event {
        std::array<std::uint8_t, 3> bytes {};
        std::uint8_t size {};
        // Instead of a message: that knob of its external synth, at `value`.
        std::int8_t knob { -1 };
        float value {};
        std::uint64_t at {}; // when its frame is made, on the monotonic clock
    };
    realtime::SpscRing<Event, 2'048> ring;
    // Whether it goes anywhere (the outputs' owner's): nothing is queued else.
    std::atomic<bool> on {};
};

// The time of each block on the sound card's own clock, and the MIDI clock
// made from the song (24 pulses a beat, start, stop, where the song is). The
// callback calls it once a block, before anything renders.
class SongMidiClock {
public:
    struct Event {
        std::array<std::uint8_t, 3> bytes {};
        std::uint8_t size {};
        std::uint64_t at {};
    };

    void beginBlock(int frames, double rate) noexcept;
    // When the block's first frame is made: the callbacks' times smoothed, as
    // the system calls them early and late while the card goes on evenly.
    [[nodiscard]] std::uint64_t blockTime() const noexcept { return published_.load(std::memory_order_acquire); }

    void setOn(const bool on) noexcept { on_.store(on, std::memory_order_release); }
    void block(const audio::BlockTimeline& timeline, int frames, double rate, const engine::TempoMap* map) noexcept;

    realtime::SpscRing<Event, 1'024> ring;

private:
    void say(std::initializer_list<std::uint8_t> bytes, double frame, double rate) noexcept;
    void pulses(double beat, double end, double from, double frames, double rate) noexcept;
    void startAt(double beat) noexcept;

    std::atomic<std::uint64_t> published_ {};
    std::atomic<bool> on_ {};
    double steady_ {};
    std::uint64_t expectedFrame_ {};
    double rate_ {};
    // The clock's own state.
    bool sending_ {};
    bool running_ {};
    double expected_ {}; // where the song goes on, in seconds
    double idleBeat_ {};
    std::int64_t lastPulse_ { -1 };
    // Started at the next sixteenth: the pulse Start or Continue comes before.
    std::int64_t startPulse_ { -1 };
};

// The ports, each opened once, and the thread that sends what is due.
class MidiOuts final : base::Thread {
public:
    MidiOuts(std::atomic<std::uint32_t>& sent, SongMidiClock& clock);
    ~MidiOuts() override;

    struct Route {
        std::shared_ptr<TrackMidiOut> queue;
        base::Text port;
        std::optional<ExternalSynthSetup> synth;
    };
    void setRoutes(std::vector<Route> routes);
    // How long after it is made a sound leaves the sound card: the notes
    // leave with it, but for a synth whose sound comes back (they leave at
    // once then, and what comes back is put in its place).
    void setDelay(double seconds) noexcept;
    // Bank, program and the knobs set, sent again.
    void recall(const TrackMidiOut* queue);
    // The port is there and open.
    [[nodiscard]] bool isOpen(const base::Text& port) const;

private:
    struct Out {
        Route route;
        midi::Output* device {};
        std::optional<TrackMidiOut::Event> next;
        std::bitset<16 * 128> sounding;
        std::bitset<16> pedals; // the channels whose sustain pedal is down
        // Its synth's: what waits to be sent, and what it last said.
        std::array<float, engine::external_synth::knobCount> value {};
        std::bitset<engine::external_synth::knobCount> known;
        std::bitset<engine::external_synth::knobCount> waiting;
        std::array<std::vector<std::vector<std::uint8_t>>, engine::external_synth::knobCount> last;
        std::size_t turn {};
        double budget {};
        bool recall {};
        std::uint64_t knobsFrom {};
        std::uint32_t openings {};
    };
    struct Clocked {
        midi::Output* device {};
        bool transport {};
        bool atOnce {};
        std::uint64_t said {}; // the last clock event it was sent
    };

    void run() override;
    void serve(Out& out, std::uint64_t now, double elapsed);
    void sendNote(Out& out, const TrackMidiOut::Event& event);
    void sendKnobs(Out& out, std::uint64_t now, double elapsed);
    void sendProgram(Out& out, std::uint64_t now);
    void serveClock(std::uint64_t now);
    void silence(Out& out);
    void send(midi::Output& device, std::span<const std::uint8_t> bytes);

    std::atomic<std::uint32_t>& sent_;
    SongMidiClock& clock_;
    std::atomic<std::uint64_t> delay_ {};
    mutable base::CriticalSection lock_;
    std::vector<std::unique_ptr<Out>> outs_;
    std::map<base::Text, std::unique_ptr<midi::Output>> devices_;
    std::vector<Clocked> clocked_;
    std::deque<std::pair<std::uint64_t, SongMidiClock::Event>> pulses_;
    std::uint64_t pulseCount_ {};
};

} // namespace cydaw::app
