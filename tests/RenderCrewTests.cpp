// The crew that renders the tracks beside each other, and what is measured of
// a master as it comes.
#include <cydaw/engine/Loudness.h>
#include <cydaw/realtime/RenderCrew.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <iostream>
#include <numbers>
#include <string_view>
#include <vector>

namespace {

int failures = 0;

void expect(const bool condition, const std::string_view message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

struct Work {
    std::vector<std::atomic<int>> done;
    std::atomic<int> helped {};
    int turns {};

    explicit Work(const std::size_t count) : done(count) {}
    static void piece(void* const context, const int index, const bool helper) noexcept
    {
        auto& work = *static_cast<Work*>(context);
        auto value = 1.0;
        for (int turn = 0; turn < work.turns; ++turn)
            value = std::sin(value + index);
        // (Never 2: the sum has to be kept.)
        work.done[static_cast<std::size_t>(index)].fetch_add(value < 1.5 ? 1 : 2);
        if (helper)
            work.helped.fetch_add(1);
    }
};

// Whatever the number of helpers and of pieces: each piece once, all of them
// over when run() returns.
void everyPieceIsDoneOnce()
{
    for (const auto helpers : { 0, 1, 3, 7 }) {
        cydaw::realtime::RenderCrew crew;
        crew.start(helpers);
        expect(crew.size() == helpers, "the crew has the helpers asked for");
        for (int run = 0; run < 4'000; ++run) {
            const auto count = 1 + run % 23;
            Work work(static_cast<std::size_t>(count));
            work.turns = run % 5 * 20;
            crew.run(&Work::piece, &work, count);
            // The work is gone at the next turn: a late helper would be seen
            // by the address sanitizer, a piece left out or done twice here.
            for (const auto& done : work.done)
                if (done.load() != 1) {
                    expect(false, "a piece was left out or done twice");
                    return;
                }
        }
    }
}

// With pieces long enough, the helpers do take their part.
void theHelpersHelp()
{
    cydaw::realtime::RenderCrew crew;
    crew.start(3);
    Work work(64);
    work.turns = 20'000;
    for (int run = 0; run < 20 && work.helped.load() == 0; ++run)
        crew.run(&Work::piece, &work, 64);
    expect(work.helped.load() > 0, "the helpers take pieces");
}

// Started, resized and stopped between blocks.
void theCrewChangesSize()
{
    cydaw::realtime::RenderCrew crew;
    for (int round = 0; round < 30; ++round) {
        crew.start(round % 4);
        Work work(9);
        work.turns = 50;
        crew.run(&Work::piece, &work, 9);
        for (const auto& done : work.done)
            expect(done.load() == 1, "every piece is done whatever the size");
    }
    crew.stop();
    expect(crew.size() == 0, "a stopped crew has no helper");
}

void loudnessComesTheSameInPieces()
{
    constexpr auto rate = 48'000.0;
    constexpr auto frames = 48'000 * 7;
    std::vector<float> left(frames), right(frames);
    for (int i = 0; i < frames; ++i) {
        const auto level = i < frames / 2 ? 0.1 : 0.4;
        left[static_cast<std::size_t>(i)] = static_cast<float>(level * std::sin(2.0 * std::numbers::pi * 997.0 * i / rate));
        right[static_cast<std::size_t>(i)] = static_cast<float>(level * 0.5 * std::sin(2.0 * std::numbers::pi * 311.0 * i / rate));
    }
    const float* whole[] = { left.data(), right.data() };
    const auto expected = cydaw::engine::integratedLoudness(whole, 2, frames, rate);
    cydaw::engine::LoudnessMeter meter(2, rate);
    for (int at = 0, step = 1; at < frames; step = step * 3 % 4'099 + 1) {
        const auto count = std::min(step, frames - at);
        const float* piece[] = { left.data() + at, right.data() + at };
        meter.add(piece, count);
        at += count;
    }
    expect(std::abs(meter.integrated() - expected) < 1.0e-9, "the loudness is the same in pieces");
    // A full-scale 997 Hz sine on one channel is -3.01 LUFS (BS.1770).
    for (int i = 0; i < frames; ++i) {
        left[static_cast<std::size_t>(i)] = static_cast<float>(std::sin(2.0 * std::numbers::pi * 997.0 * i / rate));
        right[static_cast<std::size_t>(i)] = 0.0f;
    }
    const auto reference = cydaw::engine::integratedLoudness(whole, 2, frames, rate);
    expect(std::abs(reference + 3.01) < 0.05, "a full-scale sine reads -3.01 LUFS");
}

} // namespace

int main()
{
    everyPieceIsDoneOnce();
    theHelpersHelp();
    theCrewChangesSize();
    loudnessComesTheSameInPieces();
    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "All render crew tests passed\n";
    return 0;
}
