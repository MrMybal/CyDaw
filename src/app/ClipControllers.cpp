#include "ClipControllers.h"

#include "ClipWindow.h"

#include <cydaw/engine/AutomationCurve.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace cydaw::app::clip_controllers {
namespace {

constexpr double here = 1.0e-9;

engine::CurveKnot knotOf(const AutomationPoint& point) noexcept
{
    return { point.timeSeconds, point.valueDb, static_cast<int>(point.curve), point.curveAmount, point.handles };
}

double curveAt(const LanePoints& points, const double time) noexcept
{
    return engine::curveValueAt(points, knotOf, time);
}

AutomationPoint pointAt(const double time, const double value, const bool holds = false)
{
    AutomationPoint point;
    point.timeSeconds = time;
    point.valueDb = static_cast<float>(value);
    point.curve = holds ? AudioTrackController::AutomationCurve::hold : AudioTrackController::AutomationCurve::linear;
    return point;
}

// How far a line may pass from what was sent, and what is next to nothing:
// a step of a controller (a line through whole numbers is that far from some
// of them), two of them.
double toleranceOf(const int what) noexcept { return what == midi::pitchBend ? 0.008 : 1.0; }
double nothingOf(const int what) noexcept { return what == midi::pitchBend ? 0.016 : 2.0; }

} // namespace

base::Text laneFor(const int what)
{
    if (what == midi::pitchBend)
        return "pitchbend";
    if (what == midi::pressure)
        return "pressure";
    return "cc." + base::Text(what);
}

std::optional<int> sentBy(const base::Text& lane)
{
    if (lane == "pitchbend")
        return midi::pitchBend;
    if (lane == "pressure")
        return midi::pressure;
    if (!lane.startsWith("cc."))
        return std::nullopt;
    const auto number = lane.substring(3);
    // (Written one way only: a lane has one name.)
    if (const auto what = number.getIntValue(); what >= 0 && what < midi::numbered && base::Text(what) == number)
        return what;
    return std::nullopt;
}

LanePoints curveThrough(const int what, const std::vector<Sample>& given, const double closely)
{
    // One value at a time: the last one said.
    std::vector<Sample> samples;
    samples.reserve(given.size());
    for (const auto& sample : given) {
        if (!samples.empty() && sample.time <= samples.back().time + here)
            samples.back().value = sample.value;
        else if (samples.empty() || !midi::isSwitch(what) || sample.value != samples.back().value)
            samples.push_back(sample);
    }
    LanePoints points;
    std::vector<char> kept(samples.size());
    // (A line is looked at by pieces: its cost stays that of its length.)
    constexpr std::size_t longest = 2'048;
    for (std::size_t first = 0; first < samples.size();) {
        auto last = first;
        while (last + 1 < samples.size() && last - first < longest && !midi::isSwitch(what)
               && (samples[last + 1].time - samples[last].time <= closely
                   || std::abs(samples[last + 1].value - samples[last].value) <= nothingOf(what)))
            ++last;
        engine::markLineThrough(
            first, last, [&samples](const std::size_t index) { return samples[index].time; },
            [&samples](const std::size_t index) { return samples[index].value; }, toleranceOf(what), kept);
        for (auto index = first; index <= last; ++index)
            if (kept[index] != 0)
                points.push_back(pointAt(samples[index].time, samples[index].value));
        const auto cutShort = last - first >= longest;
        if (last + 1 < samples.size() && !cutShort)
            points.back().curve = AudioTrackController::AutomationCurve::hold;
        // A piece cut only for its length goes on from its last sample.
        if (cutShort && last + 1 < samples.size()) {
            points.pop_back();
            first = last;
        } else {
            first = last + 1;
        }
    }
    return points;
}

LanePoints fromRest(const int what, LanePoints points)
{
    if (const auto rest = midi::restOf(what); rest >= 0 && !points.empty() && points.front().timeSeconds > here
                                              && midi::toMessage(what, points.front().valueDb) != rest)
        points.insert(points.begin(), pointAt(0.0, midi::fromMessage(what, rest), true));
    return points;
}

LanePoints replaced(const LanePoints& points, const double from, const double to, LanePoints fresh)
{
    std::erase_if(fresh, [&](const auto& point) { return point.timeSeconds < from - here || point.timeSeconds > to + here; });
    if (points.empty())
        return fresh;
    LanePoints out;
    const auto first = points.front().timeSeconds;
    if (first < from - here) {
        out = clip_window::pointsBetween(points, first, from);
        for (auto& point : out)
            point.timeSeconds += first;
        // Its last value holds until the new ones begin.
        if (!fresh.empty() && fresh.front().timeSeconds > out.back().timeSeconds + here)
            out.back().curve = AudioTrackController::AutomationCurve::hold;
    }
    if (!fresh.empty() && fresh.back().timeSeconds < to - here)
        fresh.back().curve = AudioTrackController::AutomationCurve::hold;
    out.insert(out.end(), fresh.begin(), fresh.end());
    // Then the curve that was there, from where it is by then.
    const auto last = points.back().timeSeconds;
    auto after = last > to + here ? clip_window::pointsBetween(points, to, last) : LanePoints {};
    for (auto& point : after)
        point.timeSeconds += to;
    if (after.empty() || after.front().timeSeconds > to + here)
        after.insert(after.begin(), pointAt(to, curveAt(points, to)));
    out.insert(out.end(), after.begin(), after.end());
    return out;
}

std::vector<Sent> messagesOf(const int what, const LanePoints& points, const double until, const double step)
{
    std::vector<Sent> sent;
    if (points.empty() || !(until >= 0.0) || !(step > 0.0))
        return sent;
    auto hint = std::size_t {};
    auto now = -1;
    const auto look = [&](const double time) {
        const auto value = midi::toMessage(what, engine::curveValueAt(points, knotOf, time, false, &hint));
        if (value != std::exchange(now, value))
            sent.push_back({ time, value });
    };
    look(0.0);
    auto next = std::size_t {};
    while (next < points.size() && points[next].timeSeconds <= 0.0)
        ++next;
    // (Counted, not added up: the steps stay on their grid.)
    for (std::int64_t place = 1;; ++place) {
        const auto time = static_cast<double>(place) * step;
        while (next < points.size() && points[next].timeSeconds < time && points[next].timeSeconds < until)
            look(points[next++].timeSeconds);
        if (time >= until || next >= points.size())
            break;
        // Nothing moves before the next point: straight to it.
        if (next == 0 || points[next - 1].curve == AudioTrackController::AutomationCurve::hold)
            place = std::max(place, static_cast<std::int64_t>(std::floor(std::min(points[next].timeSeconds, until) / step)));
        else
            look(time);
    }
    return sent;
}

int valueAt(const Lane& lane, const double seconds) noexcept
{
    if (lane.spans.empty())
        return -1;
    const auto after = std::ranges::partition_point(lane.spans, [seconds](const auto& span) { return span.start <= seconds; });
    if (after == lane.spans.begin())
        return midi::restOf(lane.what) >= 0 ? midi::restOf(lane.what) : midi::toMessage(lane.what, curveAt(after->points, after->start));
    const auto& span = *std::prev(after);
    if (seconds >= span.end && midi::restOf(lane.what) >= 0)
        return midi::restOf(lane.what);
    return midi::toMessage(lane.what, curveAt(span.points, std::min(seconds, span.end)));
}

std::int64_t nextTurn(const Lane& lane, const std::int64_t from, const double rate) noexcept
{
    const auto frameOf = [rate](const double seconds) { return static_cast<std::int64_t>(std::llround(seconds * rate)); };
    for (auto span = std::ranges::partition_point(lane.spans, [&](const auto& one) { return frameOf(one.end) < from; });
         span != lane.spans.end(); ++span) {
        if (const auto start = frameOf(span->start); start >= from)
            return start;
        const auto point = std::ranges::partition_point(span->points, [&](const auto& one) { return frameOf(one.timeSeconds) < from; });
        const auto end = frameOf(span->end);
        return point != span->points.end() ? std::min(end, frameOf(point->timeSeconds)) : end;
    }
    return std::numeric_limits<std::int64_t>::max();
}

} // namespace cydaw::app::clip_controllers
