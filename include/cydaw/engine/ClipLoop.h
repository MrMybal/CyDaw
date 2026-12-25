#pragma once

#include <algorithm>
#include <cmath>

// How a clip of the arrangement goes through its content, an audio one as a
// MIDI one (any unit of time). The content's time 0 is the clip's left edge;
// what the edges hide stays in the clip. Without a loop it is heard once, up
// to the right edge. With one, up to the loop's end, then from the loop's
// start again and again until the right edge. The loop may start before the
// left edge (a clip cut in the middle of a turn goes on from there).

namespace cydaw::engine {

struct ClipLoop {
    double length {};
    double start {};
    double end {};
    // A turn's length; 0: the content is heard once.
    double turn {};

    [[nodiscard]] static constexpr ClipLoop of(const double length, const bool looping, const double start, const double end,
                                               const double shortest) noexcept
    {
        const auto turns = looping && end - start >= shortest - 1.0e-9 && end > 1.0e-6 && end < length - 1.0e-6;
        return { length, start, end, turns ? end - start : 0.0 };
    }

    // The content heard at a time of the clip.
    [[nodiscard]] double contentAt(const double time) const noexcept
    {
        return turn <= 0.0 || time < end ? time : start + std::fmod(time - end, turn);
    }

    // Every stretch of content heard, in order: visit(from, to, at), `from`
    // and `to` in the content, `at` in the clip.
    template <class Visit>
    void each(Visit&& visit) const
    {
        if (turn <= 0.0) {
            visit(0.0, length, 0.0);
            return;
        }
        visit(0.0, end, 0.0);
        for (long long pass = 0;; ++pass) {
            const auto at = end + turn * static_cast<double>(pass);
            if (at >= length - 1.0e-6)
                return;
            visit(start, std::min(end, start + length - at), at);
        }
    }
};

// By how much the content moves in a clip whose left edge goes `by` further
// (back when negative), so that it stays where it was in the song. Going
// back, what the edge hid comes first (`hidden`: how much of it there is);
// further, an edge inside the loop stays inside it: what is heard there is
// one of its turns.
[[nodiscard]] inline double contentShift(const bool looping, const double loopStart, const double loopEnd, const double shortest,
                                         const double by, const double hidden) noexcept
{
    const auto turn = loopEnd - loopStart;
    if (!looping || turn < shortest - 1.0e-9 || (loopStart > 1.0e-6 && loopEnd - by > 1.0e-6) || (by < 0.0 && -by <= hidden + 1.0e-6))
        return -by;
    // The loop's end goes in (0, turn]: whole turns, never heard as a change.
    const auto end = loopEnd - by;
    return -by - turn * (std::ceil(end / turn - 1.0e-9) - 1.0);
}

} // namespace cydaw::engine
