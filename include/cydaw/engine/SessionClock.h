#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// Where the song is, in quarter notes, for anything that follows the beat: an
// LFO, a delay, an arpeggiator, a hosted plug-in. Seconds times the current
// tempo is only right while the tempo never changes; whoever renders publishes
// its tempo map here for the block (CyDAW its own, an exported plug-in the
// position its host gives), and everybody asks the same question.
//
// Per render thread, as the session's tempo and transport are: two plug-in
// instances may have different hosts, an offline render goes on beside the
// live one. Published at the start of a block and valid until the next; no
// lock, no allocation. A thread that renders part of another's block takes
// that thread's snapshot() first.
namespace cydaw::engine {

class SessionClock final {
public:
    using BeatMapper = double (*)(const void* context, double seconds) noexcept;
    // The bar a quarter note is in: where it starts, and how many came before.
    struct Bar {
        double start {};
        int number {};
    };
    using BarMapper = Bar (*)(const void* context, double beat) noexcept;
    // What is played over and over, in quarter notes.
    struct Loop {
        bool on {};
        double start {};
        double end {};
    };

    struct Snapshot {
        BeatMapper mapper {};
        const void* context {};
        BarMapper bars {}; // asked with the same context
        Loop loop;
        std::uint16_t numerator { 4 };
        std::uint16_t denominator { 4 };
    };

    static void setBeatMapper(const BeatMapper mapper, const void* const context, const BarMapper bars = nullptr) noexcept
    {
        current_.mapper = mapper;
        current_.context = context;
        current_.bars = bars;
    }
    static void setLoop(const Loop& loop) noexcept { current_.loop = loop; }
    [[nodiscard]] static Loop loop() noexcept { return current_.loop; }
    static void clearBeatMapper() noexcept { setBeatMapper(nullptr, nullptr); }

    static void setMetre(const int numerator, const int denominator) noexcept
    {
        current_.numerator = static_cast<std::uint16_t>(std::clamp(numerator, 1, 64));
        current_.denominator = static_cast<std::uint16_t>(std::clamp(denominator, 1, 64));
    }
    [[nodiscard]] static std::uint16_t numerator() noexcept { return current_.numerator; }
    [[nodiscard]] static std::uint16_t denominator() noexcept { return current_.denominator; }

    [[nodiscard]] static Snapshot snapshot() noexcept { return current_; }
    static void restore(const Snapshot& snapshot) noexcept { current_ = snapshot; }

    // The quarter note at a time of the song; with no map published, the
    // tempo given is taken as the song's only one.
    [[nodiscard]] static double beatAt(const double seconds, const double fallbackBpm) noexcept
    {
        if (!std::isfinite(seconds))
            return 0.0;
        const auto at = std::max(0.0, seconds);
        if (current_.mapper != nullptr)
            if (const auto beat = current_.mapper(current_.context, at); std::isfinite(beat))
                return std::max(0.0, beat);
        return at * std::max(1.0, fallbackBpm) / 60.0;
    }
    // Without a map of them: every bar as the metre has it, from the start.
    [[nodiscard]] static Bar barAt(const double beat) noexcept
    {
        if (current_.bars != nullptr)
            return current_.bars(current_.context, beat);
        const auto length = 4.0 * current_.numerator / std::max<int>(1, current_.denominator);
        const auto number = std::floor(std::max(0.0, beat) / length);
        return { number * length, static_cast<int>(number) };
    }

private:
    // (Defined past the class: its own initialisers are not known before.)
    static thread_local Snapshot current_;
};

inline thread_local SessionClock::Snapshot SessionClock::current_ {};

} // namespace cydaw::engine
