// How an arrangement clip goes through its content (ClipLoop.h): its loop's
// turns, its left edge moved. Included by EngineTests.cpp in its namespace.

void clipsTurnInTheirLoopAndKeepTheirPlace()
{
    using cydaw::engine::ClipLoop;
    constexpr auto shortest = 0.01;
    // What is before the loop once, then its turns, the last one cut.
    const auto loop = ClipLoop::of(5.0, true, 0.5, 1.5, shortest);
    std::vector<std::array<double, 3>> heard;
    loop.each([&heard](const double from, const double to, const double at) { heard.push_back({ from, to, at }); });
    expect(heard.size() == 5 && heard[0] == std::array<double, 3> { 0.0, 1.5, 0.0 } && heard[1] == std::array<double, 3> { 0.5, 1.5, 1.5 }
               && heard[4] == std::array<double, 3> { 0.5, 1.0, 4.5 },
           "a clip plays up to its loop's end, then its turns up to its own end");
    expect(ClipLoop::of(5.0, false, 0.5, 1.5, shortest).turn == 0.0 && ClipLoop::of(1.5, true, 0.5, 1.5, shortest).turn == 0.0
               && ClipLoop::of(5.0, true, 0.5, 0.505, shortest).turn == 0.0,
           "no turn without a loop, within its first pass, or for a loop too short to be one");

    // Whatever the loop and wherever the left edge goes, what is heard at a
    // time of the song stays what it was.
    std::mt19937 random(20261225);
    const auto between = [&random](const double from, const double to) { return std::uniform_real_distribution<double>(from, to)(random); };
    auto apart = 0;
    auto uneven = 0;
    for (auto round = 0; round < 4'000; ++round) {
        const auto length = between(0.5, 12.0);
        const auto turn = between(0.05, 4.0);
        const auto start = round % 4 == 0 ? 0.0 : between(-3.0, 4.0);
        const auto looping = round % 5 != 0;
        const auto clip = ClipLoop::of(length, looping, start, start + turn, shortest);
        // Every stretch says what contentAt says.
        auto next = 0.0;
        clip.each([&](const double from, const double to, const double at) {
            uneven += std::abs(at - next) > 1.0e-6 || to < from;
            next = at + (to - from);
            const auto middle = (from + to) * 0.5;
            uneven += to - from > 1.0e-4 && std::abs(clip.contentAt(at + (to - from) * 0.5) - middle) > 1.0e-6;
        });
        uneven += std::abs(next - length) > 1.0e-6;

        const auto by = between(-3.0, length * 0.95);
        const auto hidden = round % 3 == 0 ? 0.0 : between(0.0, 4.0);
        const auto shift = cydaw::engine::contentShift(looping, start, start + turn, shortest, by, hidden);
        const auto moved = ClipLoop::of(length - by, looping, start + shift, start + shift + turn, shortest);
        for (auto step = 0; step < 24; ++step) {
            const auto song = between(std::max(0.0, by), length);
            const auto before = clip.contentAt(song) + shift;
            const auto after = moved.contentAt(song - by);
            // The same place, or the same place of another turn.
            const auto difference = std::abs(before - after);
            const auto turns = looping ? std::round(difference / turn) : 0.0;
            const auto inLoop = turns == 0.0 || (before >= start + shift - 1.0e-6 && after < start + shift + turn + 1.0e-6);
            apart += std::abs(difference - turns * turn) > 1.0e-6 || !inLoop;
        }
    }
    // What an edge hid comes back when it goes back; then, the loop's turns.
    using cydaw::engine::contentShift;
    expect(std::abs(contentShift(true, -0.5, 0.5, shortest, -1.0, 1.0) - 1.0) < 1.0e-9
               && std::abs(contentShift(true, -0.5, 0.5, shortest, -2.0, 1.0)) < 1.0e-9,
           "a left edge moved back shows what it hid, then its loop's turns");
    expect(uneven == 0, "a clip's stretches follow each other, whole (" + std::to_string(uneven) + " do not)");
    expect(apart == 0, "a left edge moved leaves the music where it was (" + std::to_string(apart) + " times it is not)");
}
