#include "ClipWindow.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace cydaw::app::clip_window {

namespace {

constexpr double longest = 86'400.0;
using Mode = AudioTrackController::StretchMode;

// How fast a sound (a clip's own, or an event) goes through its file at its
// start and at its end: up to its first stretch point, from its last one.
struct Speeds {
    double first { 1.0 };
    double last { 1.0 };
};
template <class Sound>
Speeds speedsOf(const Sound& sound)
{
    const auto length = std::max(1.0e-6, sound.durationSeconds);
    const auto sourceEnd = sound.sourceOffsetSeconds + sound.sourceDurationSeconds;
    const auto whole = std::max(1.0e-6, sound.sourceDurationSeconds / length);
    Speeds speeds { whole, whole };
    auto early = length;
    auto late = 0.0;
    for (const auto& marker : sound.stretchMarkers) {
        if (marker.timelineSeconds <= 0.0005 || marker.timelineSeconds >= length - 0.0005)
            continue;
        if (marker.timelineSeconds < early) {
            early = marker.timelineSeconds;
            speeds.first = std::max(1.0e-6, (marker.sourceSeconds - sound.sourceOffsetSeconds) / early);
        }
        if (marker.timelineSeconds > late) {
            late = marker.timelineSeconds;
            speeds.last = std::max(1.0e-6, (sourceEnd - marker.sourceSeconds) / (length - late));
        }
    }
    return speeds;
}

template <class Sound>
void keepMarkersInside(Sound& sound)
{
    std::erase_if(sound.stretchMarkers, [&sound](const auto& marker) {
        return marker.timelineSeconds <= 0.0005 || marker.timelineSeconds >= sound.durationSeconds - 0.0005
               || marker.sourceSeconds <= sound.sourceOffsetSeconds + 0.0005
               || marker.sourceSeconds >= sound.sourceOffsetSeconds + sound.sourceDurationSeconds - 0.0005;
    });
}

void shiftPoints(std::vector<AutomationPoint>& points, const double by)
{
    for (auto& point : points)
        point.timeSeconds += by;
}

// The curves on the clip's own time, and its loop.
void shiftCurves(AudioClip& clip, const double by)
{
    shiftPoints(clip.automation, by);
    for (auto& [name, points] : clip.lanes)
        shiftPoints(points, by);
    clip.loopStartSeconds += by;
    clip.loopEndSeconds += by;
}

void shiftContent(AudioClip& clip, const double by)
{
    for (auto& event : clip.events)
        event.startSeconds += by;
    shiftCurves(clip, by);
}

[[nodiscard]] bool loopIsWhole(const AudioClip& clip) noexcept
{
    return !clip.looping && std::abs(clip.loopStartSeconds) < 1.0e-6 && std::abs(clip.loopEndSeconds - clip.durationSeconds) < 1.0e-6;
}

void edgesDone(AudioClip& clip, const bool wholeLoop)
{
    clip.playStartSeconds = 0.0;
    clip.playEndSeconds = clip.durationSeconds;
    if (wholeLoop) {
        clip.loopStartSeconds = 0.0;
        clip.loopEndSeconds = clip.durationSeconds;
    }
    clip.fadeInSeconds = std::clamp(clip.fadeInSeconds, 0.0, clip.durationSeconds);
    clip.fadeOutSeconds = std::clamp(clip.fadeOutSeconds, 0.0, clip.durationSeconds);
}

[[nodiscard]] engine::CurveKnot knotOf(const AutomationPoint& point) noexcept
{
    return { point.timeSeconds, point.valueDb, static_cast<int>(point.curve), point.curveAmount, point.handles };
}

} // namespace

bool canHoldSounds(const AudioClip& clip) noexcept
{
    return clip.usesEventTimeline || (clip.takes.size() < 2 && clip.comp.empty());
}

bool holdSounds(AudioClip& clip)
{
    if (clip.usesEventTimeline)
        return true;
    if (!canHoldSounds(clip))
        return false;
    if (clip.sourceFile != base::File {}) {
        AudioEvent sound;
        sound.id = clip.id;
        sound.name = clip.name;
        sound.sourceOffsetSeconds = clip.sourceOffsetSeconds;
        sound.durationSeconds = clip.durationSeconds;
        sound.sourceDurationSeconds = clip.sourceDurationSeconds > 0.0 ? clip.sourceDurationSeconds : clip.durationSeconds;
        sound.colour = clip.colour;
        sound.sourceFile = clip.sourceFile;
        sound.sourceLengthSeconds = clip.sourceLengthSeconds;
        sound.sourceTempoBpm = clip.sourceTempoBpm;
        sound.stretchMode = clip.stretchMode;
        sound.stretchMarkers = clip.stretchMarkers;
        sound.pitchSemitones = clip.pitchSemitones;
        // What the edges hid of the file stays behind them.
        const auto speeds = speedsOf(sound);
        const auto before = std::min(longest, sound.sourceOffsetSeconds / speeds.first);
        const auto sourceAfter = sound.sourceLengthSeconds - sound.sourceOffsetSeconds - sound.sourceDurationSeconds;
        const auto after = std::min(longest, sourceAfter / speeds.last);
        if (before > 1.0e-6) {
            sound.startSeconds = -before;
            sound.durationSeconds += before;
            sound.sourceDurationSeconds += sound.sourceOffsetSeconds;
            sound.sourceOffsetSeconds = 0.0;
            for (auto& marker : sound.stretchMarkers)
                marker.timelineSeconds += before;
        }
        if (after > 1.0e-6) {
            sound.durationSeconds += after;
            sound.sourceDurationSeconds += sourceAfter;
        }
        clip.events.push_back(std::move(sound));
    }
    clip.usesEventTimeline = true;
    return true;
}

double hiddenBefore(const AudioClip& clip) noexcept
{
    if (!clip.usesEventTimeline)
        return clip.sourceOffsetSeconds / speedsOf(clip).first;
    auto first = 0.0;
    for (std::size_t index = 0; index < clip.events.size(); ++index)
        first = index == 0 ? clip.events[index].startSeconds : std::min(first, clip.events[index].startSeconds);
    return 0.0 - first;
}

double shiftFor(const AudioClip& clip, const double by) noexcept
{
    return engine::contentShift(clip.looping, clip.loopStartSeconds, clip.loopEndSeconds, shortestTurn, by, hiddenBefore(clip));
}

bool moveLeftEdge(AudioClip& clip, double by)
{
    by = std::clamp(by, -clip.startSeconds, std::max(0.0, clip.durationSeconds - shortestAudio));
    if (std::abs(by) < 1.0e-9)
        return false;
    const auto whole = loopIsWhole(clip);
    if (!clip.usesEventTimeline) {
        const auto speed = speedsOf(clip).first;
        const auto room = clip.sourceOffsetSeconds / speed;
        const auto withinFile = by > 0.0 || -by <= room + 1.0e-9;
        if ((!withinFile || (clip.looping && by < 0.0)) && !holdSounds(clip)) {
            // Its takes keep it on its file.
            by = std::max(by, -room);
            if (by > -1.0e-9)
                return false;
        }
        if (!clip.usesEventTimeline) {
            if (by > 0.0) {
                const auto source = AudioTrackController::clipSourceTime(clip, by);
                clip.sourceDurationSeconds = std::max(1.0e-9, clip.sourceDurationSeconds - (source - clip.sourceOffsetSeconds));
                clip.sourceOffsetSeconds = source;
            } else {
                const auto more = std::min(clip.sourceOffsetSeconds, -by * speed);
                clip.sourceOffsetSeconds -= more;
                clip.sourceDurationSeconds += more;
            }
            for (auto& marker : clip.stretchMarkers)
                marker.timelineSeconds -= by;
            const auto fromStart = !clip.comp.empty() && clip.comp.front().startSeconds <= 1.0e-6;
            for (auto& passage : clip.comp) {
                passage.startSeconds -= by;
                passage.endSeconds -= by;
            }
            if (fromStart && by < 0.0)
                clip.comp.front().startSeconds = 0.0;
            shiftCurves(clip, -by);
        }
    }
    if (clip.usesEventTimeline)
        shiftContent(clip, shiftFor(clip, by));
    clip.startSeconds += by;
    clip.durationSeconds -= by;
    if (!clip.usesEventTimeline)
        keepMarkersInside(clip);
    edgesDone(clip, whole);
    return true;
}

bool moveRightEdge(AudioClip& clip, double duration)
{
    duration = std::clamp(duration, shortestAudio, longest);
    const auto whole = loopIsWhole(clip);
    if (!clip.usesEventTimeline) {
        const auto speed = speedsOf(clip).last;
        const auto room = std::max(0.0, clip.sourceLengthSeconds - clip.sourceOffsetSeconds - clip.sourceDurationSeconds) / speed;
        const auto withinFile = duration <= clip.durationSeconds + room + 1.0e-9;
        const auto repeats = clip.looping && clip.loopEndSeconds < duration - 1.0e-6;
        if ((!withinFile || repeats) && !holdSounds(clip))
            duration = std::min(duration, clip.durationSeconds + room);
        if (!clip.usesEventTimeline && std::abs(duration - clip.durationSeconds) >= 1.0e-9) {
            const auto toEnd = !clip.comp.empty() && clip.comp.back().endSeconds >= clip.durationSeconds - 1.0e-6;
            if (duration < clip.durationSeconds)
                clip.sourceDurationSeconds = std::max(1.0e-9, AudioTrackController::clipSourceTime(clip, duration) - clip.sourceOffsetSeconds);
            else
                clip.sourceDurationSeconds = std::min(clip.sourceLengthSeconds - clip.sourceOffsetSeconds,
                                                      clip.sourceDurationSeconds + (duration - clip.durationSeconds) * speed);
            if (toEnd && duration > clip.durationSeconds)
                clip.comp.back().endSeconds = duration;
        }
    }
    if (std::abs(duration - clip.durationSeconds) < 1.0e-9)
        return false;
    clip.durationSeconds = duration;
    if (!clip.usesEventTimeline)
        keepMarkersInside(clip);
    edgesDone(clip, whole);
    return true;
}

bool slideContent(AudioClip& clip, double by)
{
    if (std::abs(by) < 1.0e-9)
        return false;
    const auto whole = loopIsWhole(clip);
    if (!clip.usesEventTimeline) {
        // Inside its file: only where it is read from.
        const auto speed = speedsOf(clip).first;
        const auto offset = clip.sourceOffsetSeconds - by * speed;
        const auto inside = clip.stretchMarkers.empty() && offset >= 0.0
                            && offset + clip.sourceDurationSeconds <= clip.sourceLengthSeconds + 1.0e-9;
        if (inside && clip.comp.empty() && !clip.looping) {
            clip.sourceOffsetSeconds = offset;
            shiftCurves(clip, by);
            edgesDone(clip, whole);
            return true;
        }
        if (!holdSounds(clip))
            return false;
    }
    // Looping, by whole turns it is the same: its loop's end stays in reach.
    shiftContent(clip, shiftFor(clip, -by));
    edgesDone(clip, whole);
    return true;
}

bool setLoop(AudioClip& clip, const bool looping, const double start, const double end)
{
    const auto before = clip;
    clip.looping = looping;
    clip.loopStartSeconds = end - start >= shortestTurn - 1.0e-9 ? start : 0.0;
    clip.loopEndSeconds = end - start >= shortestTurn - 1.0e-9 ? end : clip.durationSeconds;
    if (loopOf(clip).turn > 0.0 && !holdSounds(clip)) {
        clip = before;
        return false;
    }
    return true;
}

void stretch(AudioClip& clip, const double duration)
{
    const auto length = std::clamp(duration, shortestAudio, longest);
    const auto factor = length / std::max(1.0e-6, clip.durationSeconds);
    const auto scalePoints = [factor](std::vector<AutomationPoint>& points) {
        for (auto& point : points) {
            point.timeSeconds *= factor;
            point.handles.inTime = static_cast<float>(point.handles.inTime * factor);
            point.handles.outTime = static_cast<float>(point.handles.outTime * factor);
        }
    };
    const auto scaleMarkers = [factor](auto& sound) {
        for (auto& marker : sound.stretchMarkers)
            marker.timelineSeconds *= factor;
    };
    for (auto& event : clip.events) {
        event.startSeconds *= factor;
        // Never stretched: moved, as long as it is.
        if (event.stretchMode == Mode::raw)
            continue;
        event.durationSeconds *= factor;
        scaleMarkers(event);
        for (auto& [name, points] : event.lanes)
            scalePoints(points);
    }
    scaleMarkers(clip);
    for (auto& passage : clip.comp) {
        passage.startSeconds *= factor;
        passage.endSeconds *= factor;
    }
    scalePoints(clip.automation);
    for (auto& [name, points] : clip.lanes)
        scalePoints(points);
    clip.loopStartSeconds *= factor;
    clip.loopEndSeconds *= factor;
    clip.durationSeconds = length;
    edgesDone(clip, false);
}

AudioClip part(AudioClip clip, const double from, const double to)
{
    const auto start = clip.startSeconds;
    if (to < clip.durationSeconds - 1.0e-9 && moveRightEdge(clip, to))
        clip.fadeOutSeconds = 0.0;
    if (from > 1.0e-9 && moveLeftEdge(clip, from)) {
        clip.fadeInSeconds = 0.0;
        // (Said by whoever cuts: exactly there.)
        clip.startSeconds = start + from;
    }
    return clip;
}

AudioEvent partOf(const AudioEvent& event, const double from, const double to)
{
    const auto a = std::clamp(from, 0.0, event.durationSeconds);
    const auto b = std::clamp(to, a, event.durationSeconds);
    if (a <= 1.0e-9 && b >= event.durationSeconds - 1.0e-9)
        return event;
    auto part = event;
    const auto sourceFrom = AudioTrackController::eventSourceTime(event, a);
    const auto sourceTo = AudioTrackController::eventSourceTime(event, b);
    part.startSeconds = event.startSeconds + a;
    part.sourceOffsetSeconds = sourceFrom;
    part.sourceDurationSeconds = std::max(1.0e-9, sourceTo - sourceFrom);
    part.durationSeconds = std::max(1.0e-9, b - a);
    if (a > 1.0e-9)
        part.fadeInSeconds = 0.0;
    if (b < event.durationSeconds - 1.0e-9)
        part.fadeOutSeconds = 0.0;
    for (auto& marker : part.stretchMarkers)
        marker.timelineSeconds -= a;
    keepMarkersInside(part);
    for (auto& [name, points] : part.lanes)
        points = pointsBetween(std::move(points), a, b);
    return part;
}

void keepUnderEdges(AudioEvent& event, const AudioEvent& before)
{
    constexpr auto same = 1.0e-6;
    const auto ratio = before.sourceDurationSeconds / std::max(1.0e-9, before.durationSeconds);
    auto left = event.startSeconds - before.startSeconds;
    const auto moved = std::abs(left) > 1.0e-9 || std::abs(event.durationSeconds - before.durationSeconds) > 1.0e-9;
    if (!moved || std::abs(event.sourceOffsetSeconds - before.sourceOffsetSeconds - left * ratio) > same
        || std::abs(event.sourceDurationSeconds - event.durationSeconds * ratio) > same)
        return;
    if (!before.stretchMarkers.empty() && before.stretchMode != Mode::raw) {
        // Not one speed throughout: where its new edges are in the file, its
        // first and last stretches going on past the ones it had.
        const auto speeds = speedsOf(before);
        const auto sourceAt = [&](const double time) {
            if (time <= 0.0)
                return before.sourceOffsetSeconds + time * speeds.first;
            if (time >= before.durationSeconds)
                return before.sourceOffsetSeconds + before.sourceDurationSeconds + (time - before.durationSeconds) * speeds.last;
            return AudioTrackController::eventSourceTime(before, time);
        };
        auto right = left + event.durationSeconds;
        if (const auto missing = -sourceAt(left); missing > 0.0)
            left += missing / speeds.first;
        if (const auto past = sourceAt(right) - before.sourceLengthSeconds; before.sourceLengthSeconds > 0.0 && past > 0.0)
            right -= past / speeds.last;
        event.startSeconds = before.startSeconds + left;
        event.durationSeconds = std::max(0.001, right - left);
        event.sourceOffsetSeconds = std::max(0.0, sourceAt(left));
        event.sourceDurationSeconds = std::max(0.001, sourceAt(right) - event.sourceOffsetSeconds);
    }
    if (std::abs(left) <= 1.0e-9)
        return;
    for (auto& marker : event.stretchMarkers)
        marker.timelineSeconds -= left;
    for (auto& [name, points] : event.lanes)
        points = pointsBetween(std::move(points), left, longest);
}

AudioClip consolidated(AudioClip clip, const Logarithmic& logarithmic)
{
    if (!clip.usesEventTimeline)
        return clip;
    const auto loop = loopOf(clip);
    std::vector<AudioEvent> events;
    loop.each([&](const double from, const double to, const double at) {
        for (const auto& event : clip.events) {
            const auto a = std::max(from, event.startSeconds);
            const auto b = std::min(to, event.startSeconds + event.durationSeconds);
            if (b - a < 0.001)
                continue;
            auto part = partOf(event, a - event.startSeconds, b - event.startSeconds);
            part.startSeconds = at + (a - from);
            if (at > 0.0)
                part.id = 0;
            events.push_back(std::move(part));
        }
    });
    clip.events = std::move(events);
    clip.automation = pointsHeard(clip.automation, loop);
    for (auto& [name, points] : clip.lanes)
        points = pointsHeard(points, loop, logarithmic && logarithmic(name));
    clip.looping = false;
    clip.loopStartSeconds = 0.0;
    clip.loopEndSeconds = clip.durationSeconds;
    edgesDone(clip, true);
    return clip;
}

AudioClip doubled(AudioClip clip, const Logarithmic& logarithmic)
{
    if (!holdSounds(clip))
        return clip;
    // What is doubled: its loop, or all that is heard.
    const auto loops = clip.looping && clip.loopEndSeconds - clip.loopStartSeconds >= shortestTurn;
    const auto from = loops ? clip.loopStartSeconds : 0.0;
    const auto to = loops ? clip.loopEndSeconds : clip.durationSeconds;
    const auto by = to - from;
    std::vector<AudioEvent> events;
    for (const auto& event : clip.events) {
        const auto end = event.startSeconds + event.durationSeconds;
        // What was past it makes room.
        if (event.startSeconds < to - 0.001)
            events.push_back(partOf(event, 0.0, to - event.startSeconds));
        const auto a = std::max(from, event.startSeconds);
        const auto b = std::min(to, end);
        if (b - a < 0.001)
            continue;
        auto again = partOf(event, a - event.startSeconds, b - event.startSeconds);
        again.startSeconds = a + by;
        again.id = 0;
        events.push_back(std::move(again));
    }
    clip.events = std::move(events);
    clip.automation = pointsTwice(clip.automation, from, to);
    for (auto& [name, points] : clip.lanes)
        points = pointsTwice(points, from, to, logarithmic && logarithmic(name));
    if (loops) {
        clip.loopEndSeconds += by;
    } else {
        const auto fadeOut = clip.fadeOutSeconds;
        (void) moveRightEdge(clip, clip.durationSeconds + by);
        clip.fadeOutSeconds = fadeOut;
    }
    return clip;
}

std::vector<AutomationPoint> pointsBetween(std::vector<AutomationPoint> points, const double from, const double to, const bool logarithmic)
{
    constexpr auto here = 1.0e-9;
    std::stable_sort(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.timeSeconds < b.timeSeconds; });
    const auto shifted = [from](AutomationPoint point) {
        point.timeSeconds -= from;
        return point;
    };
    std::vector<AutomationPoint> out;
    if (points.empty())
        return out;
    const auto cutBefore = points.front().timeSeconds < from - here;
    const auto cutAfter = points.back().timeSeconds > to + here;
    if (!cutBefore && !cutAfter) {
        for (const auto& point : points)
            out.push_back(shifted(point));
        return out;
    }
    const auto valueAt = [&](const double time) { return static_cast<float>(engine::curveValueAt(points, knotOf, time, logarithmic)); };
    using Shape = AudioTrackController::AutomationCurve;
    const auto smooth = [](const AutomationPoint& point) {
        return point.curve == Shape::spline || point.curve == Shape::tangent || point.curve == Shape::tangents;
    };
    const auto anySmooth = std::ranges::any_of(points, smooth);
    // Each stretch between points, cut to the window: straight and bent ones
    // cut exactly, the others followed by short straight ones.
    const auto push = [&](const double time, const AutomationPoint* own, const float value) {
        AutomationPoint point;
        if (own != nullptr)
            point = *own;
        point.timeSeconds = time - from;
        point.valueDb = value;
        out.push_back(point);
    };
    if (from <= points.front().timeSeconds + here) {
        // It holds its first value until there.
    } else if (from >= points.back().timeSeconds) {
        push(from, nullptr, points.back().valueDb);
        out.back().id = points.back().id;
        return out;
    }
    for (std::size_t index = 0; index < points.size(); ++index) {
        const auto& point = points[index];
        const auto last = index + 1 == points.size();
        const auto next = last ? point.timeSeconds : points[index + 1].timeSeconds;
        if (point.timeSeconds > to + here)
            break;
        if (!last && next <= from + here)
            continue;
        if (point.timeSeconds >= to - here) {
            push(point.timeSeconds, &point, valueAt(point.timeSeconds));
            break;
        }
        const auto a = std::max(from, point.timeSeconds);
        const auto b = last ? a : std::min(to, next);
        if (last) {
            if (point.timeSeconds >= from - here)
                push(point.timeSeconds, &point, point.valueDb);
            break;
        }
        const auto cut = a > point.timeSeconds + here || b < next - here;
        const auto span = next - point.timeSeconds;
        const auto bend = point.curve == AudioTrackController::AutomationCurve::bezier ? std::clamp(point.curveAmount, -1.0f, 1.0f) : 0.0f;
        const auto held = point.curve == Shape::hold;
        const auto exact = held || (!anySmooth && (!cut || std::abs(bend) <= 0.5f));
        push(a, a <= point.timeSeconds + here ? &point : nullptr, a <= point.timeSeconds + here && !smooth(point) ? point.valueDb : valueAt(a));
        if (held)
            out.back().curve = Shape::hold;
        if (exact) {
            if (cut && bend != 0.0f && span > here) {
                // A part of a parabola is one.
                const auto u0 = (a - point.timeSeconds) / span;
                const auto u1 = (b - point.timeSeconds) / span;
                const auto f = [bend](const double u) { return u + bend * 2.0 * u * (1.0 - u); };
                const auto rise = f(u1) - f(u0);
                out.back().curve = AudioTrackController::AutomationCurve::bezier;
                out.back().curveAmount
                    = std::abs(rise) > 1.0e-9
                          ? static_cast<float>(std::clamp(((u1 - u0) * (1.0 + 2.0 * bend - 4.0 * bend * u0) / rise - 1.0) * 0.5, -1.0, 1.0))
                          : 0.0f;
            }
        } else {
            out.back().curve = AudioTrackController::AutomationCurve::linear;
            constexpr auto steps = 24;
            for (auto step = 1; step < steps; ++step) {
                const auto time = a + (b - a) * step / steps;
                push(time, nullptr, valueAt(time));
            }
        }
        if (b < next - here) {
            push(b, nullptr, valueAt(b));
            break;
        }
    }
    // Every point is past it: the first one's value until there.
    if (out.empty())
        push(from, nullptr, points.front().valueDb);
    return out;
}

namespace {

// pointsBetween, with a point at each end: played again and again, each time
// starts and ends on its own values.
std::vector<AutomationPoint> wholeBetween(const std::vector<AutomationPoint>& points, const double from, const double to, const bool logarithmic)
{
    auto out = pointsBetween(points, from, to, logarithmic);
    if (out.empty())
        return out;
    if (out.front().timeSeconds > 1.0e-9) {
        AutomationPoint start;
        start.valueDb = out.front().valueDb;
        out.insert(out.begin(), start);
    }
    if (out.back().timeSeconds < to - from - 1.0e-9) {
        AutomationPoint end;
        end.timeSeconds = to - from;
        end.valueDb = out.back().valueDb;
        out.push_back(end);
    }
    return out;
}

} // namespace

std::vector<AutomationPoint> pointsHeard(const std::vector<AutomationPoint>& points, const engine::ClipLoop& loop, const bool logarithmic)
{
    if (points.empty())
        return {};
    if (loop.turn <= 0.0)
        return pointsBetween(points, 0.0, loop.length, logarithmic);
    std::vector<AutomationPoint> out;
    loop.each([&](const double from, const double to, const double at) {
        for (auto& point : wholeBetween(points, from, to, logarithmic)) {
            point.timeSeconds += at;
            if (at > 0.0)
                point.id = 0;
            out.push_back(point);
        }
    });
    return out;
}

std::vector<AutomationPoint> pointsTwice(const std::vector<AutomationPoint>& points, const double from, const double to, const bool logarithmic)
{
    if (points.empty())
        return {};
    const auto early = std::min(from, std::ranges::min(points, {}, &AutomationPoint::timeSeconds).timeSeconds);
    auto out = wholeBetween(points, early, to, logarithmic);
    shiftPoints(out, early);
    auto again = wholeBetween(points, from, to, logarithmic);
    shiftPoints(again, to);
    for (auto& point : again)
        point.id = 0;
    out.insert(out.end(), again.begin(), again.end());
    return out;
}

// ---- MIDI clips ------------------------------------------------------------

namespace {

// The part of a note's curve between two places along it (0..1).
std::vector<NotePoint> curvePart(const std::vector<NotePoint>& curve, const double from, const double to)
{
    if (curve.empty() || to <= from || (from <= 0.0 && to >= 1.0))
        return curve;
    const auto at = [&](const double position) { return NotePoint::valueAt(curve, static_cast<float>(position)); };
    // A bent segment that is cut keeps its bend: near enough by ear.
    auto bend = 0.0f;
    for (const auto& point : curve)
        if (point.position <= from)
            bend = point.bend;
    std::vector<NotePoint> part { { 0.0f, at(from), bend } };
    for (const auto& point : curve)
        if (point.position > from && point.position < to)
            part.push_back({ static_cast<float>((point.position - from) / (to - from)), point.value, point.bend });
    part.push_back({ 1.0f, at(to), 0.0f });
    return part;
}

// Its loop as it is, and whether it is only the whole clip.
[[nodiscard]] double loopEndOf(const MidiClip& clip) noexcept
{
    return clip.loopEndBeats > clip.loopStartBeats ? clip.loopEndBeats : clip.lengthBeats;
}
[[nodiscard]] bool loopIsWhole(const MidiClip& clip) noexcept
{
    return !clip.looping && std::abs(clip.loopStartBeats) < 1.0e-6 && std::abs(loopEndOf(clip) - clip.lengthBeats) < 1.0e-6;
}

void shiftContent(MidiClip& clip, const double by, const double beatSeconds)
{
    for (auto& note : clip.notes)
        note.startBeats += by;
    for (auto& [name, points] : clip.lanes)
        shiftPoints(points, by);
    shiftPoints(clip.automation, by * beatSeconds);
    clip.loopStartBeats += by;
    clip.loopEndBeats += by;
}

// Edge to edge, as the arrangement plays it.
void edgesDone(MidiClip& clip, const bool wholeLoop)
{
    clip.playStartBeats = 0.0;
    clip.playEndBeats = 0.0;
    if (wholeLoop) {
        clip.loopStartBeats = 0.0;
        clip.loopEndBeats = 0.0;
    }
}

[[nodiscard]] engine::ClipLoop inSeconds(engine::ClipLoop loop, const double beatSeconds) noexcept
{
    return { loop.length * beatSeconds, loop.start * beatSeconds, loop.end * beatSeconds, loop.turn * beatSeconds };
}

} // namespace

std::optional<MidiNote> notePart(const MidiNote& note, const double from, const double to)
{
    const auto end = note.startBeats + note.durationBeats;
    const auto start = std::max(from, note.startBeats);
    const auto stop = std::min(to, end);
    if (stop - start < shortestNote - 1.0e-9)
        return std::nullopt;
    if (start == note.startBeats && stop == end)
        return note;
    auto part = note;
    part.startBeats = start;
    part.durationBeats = stop - start;
    const auto a = (start - note.startBeats) / note.durationBeats;
    const auto b = (stop - note.startBeats) / note.durationBeats;
    for (auto* curve : { &part.pitch, &part.gain, &part.timbre, &part.pressure, &part.pan })
        *curve = curvePart(*curve, a, b);
    return part;
}

double hiddenBefore(const MidiClip& clip) noexcept
{
    auto first = 0.0;
    for (std::size_t index = 0; index < clip.notes.size(); ++index)
        first = index == 0 ? clip.notes[index].startBeats : std::min(first, clip.notes[index].startBeats);
    return 0.0 - first;
}

double shiftFor(const MidiClip& clip, const double by) noexcept
{
    return engine::contentShift(clip.looping, clip.loopStartBeats, loopEndOf(clip), shortestNote, by, hiddenBefore(clip));
}

bool moveLeftEdge(MidiClip& clip, double by, const double beatSeconds)
{
    by = std::clamp(by, -clip.startBeats, std::max(0.0, clip.lengthBeats - shortestMidi));
    if (std::abs(by) < 1.0e-9)
        return false;
    const auto whole = loopIsWhole(clip);
    clip.loopEndBeats = loopEndOf(clip);
    shiftContent(clip, shiftFor(clip, by), beatSeconds);
    clip.startBeats += by;
    clip.lengthBeats -= by;
    edgesDone(clip, whole);
    return true;
}

bool moveRightEdge(MidiClip& clip, double length)
{
    length = std::clamp(length, shortestMidi, longest);
    if (std::abs(length - clip.lengthBeats) < 1.0e-9)
        return false;
    const auto whole = loopIsWhole(clip);
    clip.loopEndBeats = loopEndOf(clip);
    clip.lengthBeats = length;
    edgesDone(clip, whole);
    return true;
}

bool slideContent(MidiClip& clip, const double by, const double beatSeconds)
{
    if (std::abs(by) < 1.0e-9)
        return false;
    const auto whole = loopIsWhole(clip);
    clip.loopEndBeats = loopEndOf(clip);
    shiftContent(clip, shiftFor(clip, -by), beatSeconds);
    edgesDone(clip, whole);
    return true;
}

void setLoop(MidiClip& clip, const bool looping, const double start, const double end)
{
    const auto good = end - start >= shortestNote - 1.0e-9;
    clip.looping = looping;
    clip.loopStartBeats = good ? start : 0.0;
    clip.loopEndBeats = good ? end : clip.lengthBeats;
    if (loopIsWhole(clip))
        clip.loopEndBeats = 0.0;
}

void stretch(MidiClip& clip, const double length)
{
    const auto wanted = std::clamp(length, shortestMidi, longest);
    const auto factor = wanted / std::max(1.0e-6, clip.lengthBeats);
    const auto scalePoints = [factor](std::vector<AutomationPoint>& points) {
        for (auto& point : points) {
            point.timeSeconds *= factor;
            point.handles.inTime = static_cast<float>(point.handles.inTime * factor);
            point.handles.outTime = static_cast<float>(point.handles.outTime * factor);
        }
    };
    for (auto& note : clip.notes) {
        note.startBeats *= factor;
        note.durationBeats = std::max(shortestNote, note.durationBeats * factor);
    }
    for (auto& [name, points] : clip.lanes)
        scalePoints(points);
    scalePoints(clip.automation);
    clip.loopStartBeats *= factor;
    clip.loopEndBeats *= factor;
    clip.playStartBeats *= factor;
    clip.playEndBeats *= factor;
    clip.lengthBeats = wanted;
}

MidiClip part(MidiClip clip, const double from, const double to, const double beatSeconds)
{
    const auto start = clip.startBeats;
    if (to < clip.lengthBeats - 1.0e-9)
        (void) moveRightEdge(clip, to);
    if (from > 1.0e-9 && moveLeftEdge(clip, from, beatSeconds))
        clip.startBeats = start + from;
    return clip;
}

MidiClip consolidated(MidiClip clip, const double beatSeconds, const Logarithmic& logarithmic)
{
    const auto loop = clip.loop();
    std::vector<MidiNote> notes;
    const MidiNote* of = nullptr;
    clip.eachHeard([&](const MidiNote& note, const double start, const double end, const double from) {
        const auto first = std::exchange(of, &note) != &note;
        if (auto part = notePart(note, from, from + (end - start))) {
            part->startBeats = start;
            if (!first)
                part->id = 0;
            notes.push_back(std::move(*part));
        }
    });
    clip.notes = std::move(notes);
    for (auto& [name, points] : clip.lanes)
        points = pointsHeard(points, loop, logarithmic && logarithmic(name));
    clip.automation = pointsHeard(clip.automation, inSeconds(loop, beatSeconds));
    clip.looping = false;
    edgesDone(clip, true);
    return clip;
}

MidiClip doubled(MidiClip clip, const double beatSeconds, const Logarithmic& logarithmic)
{
    const auto stop = clip.playEndBeats > clip.playStartBeats ? clip.playEndBeats : clip.lengthBeats;
    const auto start = clip.launcherScene >= 0 ? clip.playStartBeats : 0.0;
    const auto whole = loopIsWhole(clip);
    const auto from = clip.looping ? clip.loopStartBeats : start;
    const auto to = clip.looping ? loopEndOf(clip) : clip.launcherScene >= 0 ? stop : clip.lengthBeats;
    const auto by = to - from;
    if (by < shortestNote)
        return clip;
    std::vector<MidiNote> notes;
    for (const auto& note : clip.notes) {
        // What was past it makes room.
        if (auto kept = notePart(note, -longest, to))
            notes.push_back(std::move(*kept));
        // (A turn begins with the notes that begin in it.)
        if (clip.looping && note.startBeats < from - 1.0e-9)
            continue;
        if (auto again = notePart(note, from, to)) {
            again->startBeats += by;
            again->id = 0;
            notes.push_back(std::move(*again));
        }
    }
    clip.notes = std::move(notes);
    for (auto& [name, points] : clip.lanes)
        points = pointsTwice(points, from, to, logarithmic && logarithmic(name));
    clip.automation = pointsTwice(clip.automation, from * beatSeconds, to * beatSeconds);
    if (clip.looping) {
        clip.loopEndBeats = to + by;
        // The launcher's loop is inside its clip.
        if (clip.launcherScene >= 0)
            clip.lengthBeats = std::max(clip.lengthBeats, to + by);
        if (clip.playEndBeats > 0.0)
            clip.playEndBeats = std::max(clip.playEndBeats, to + by);
    } else {
        clip.lengthBeats = std::max(clip.launcherScene >= 0 ? clip.lengthBeats : 0.0, to + by);
        if (clip.playEndBeats > 0.0)
            clip.playEndBeats = to + by;
        if (whole)
            clip.loopEndBeats = 0.0;
    }
    return clip;
}

void forLauncher(MidiClip& clip, const double beatSeconds)
{
    clip.playStartBeats = 0.0;
    clip.playEndBeats = 0.0;
    clip.loopEndBeats = loopEndOf(clip);
    if (clip.looping && clip.loopStartBeats < -1.0e-9 && clip.loopEndBeats > 1.0e-9) {
        // Its loop began before it: the same turn, told from its start.
        const auto start = clip.loopStartBeats;
        const auto end = clip.loopEndBeats;
        const auto turn = end - start;
        std::vector<MidiNote> notes;
        for (const auto& note : clip.notes) {
            if (auto heard = notePart(note, 0.0, end))
                notes.push_back(std::move(*heard));
            if (note.startBeats >= start - 1.0e-9)
                if (auto before = notePart(note, start, 0.0)) {
                    before->startBeats += turn;
                    before->id = 0;
                    notes.push_back(std::move(*before));
                }
        }
        clip.notes = std::move(notes);
        const auto turned = [](const std::vector<AutomationPoint>& points, const double low, const double high) {
            if (points.empty())
                return points;
            auto out = wholeBetween(points, 0.0, high, false);
            for (auto point : wholeBetween(points, low, 0.0, false)) {
                point.timeSeconds += high;
                point.id = 0;
                out.push_back(point);
            }
            return out;
        };
        for (auto& [name, points] : clip.lanes)
            points = turned(points, start, end);
        clip.automation = turned(clip.automation, start * beatSeconds, end * beatSeconds);
        clip.loopStartBeats = 0.0;
        clip.loopEndBeats = turn;
        clip.lengthBeats = std::max(clip.lengthBeats, turn);
    }
    auto early = std::min(0.0, clip.loopStartBeats);
    for (const auto& note : clip.notes)
        early = std::min(early, note.startBeats);
    if (early < 0.0) {
        shiftContent(clip, -early, beatSeconds);
        const auto length = clip.lengthBeats;
        clip.lengthBeats = length - early;
        clip.playStartBeats = -early;
        clip.playEndBeats = clip.lengthBeats;
    }
}

MidiClip copyOf(MidiClip clip)
{
    clip.id = 0;
    clip.launcherScene = -1;
    for (auto& note : clip.notes)
        note.id = 0;
    for (auto& point : clip.automation)
        point.id = 0;
    return clip;
}

bool sameLanes(const std::map<base::Text, std::vector<AutomationPoint>>& a, const std::map<base::Text, std::vector<AutomationPoint>>& b)
{
    const auto point = [](const AutomationPoint& x, const AutomationPoint& y) {
        return x.id == y.id && x.timeSeconds == y.timeSeconds && x.valueDb == y.valueDb && x.curve == y.curve
               && x.curveAmount == y.curveAmount && x.handles == y.handles;
    };
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [&](const auto& x, const auto& y) {
        return x.first == y.first && std::equal(x.second.begin(), x.second.end(), y.second.begin(), y.second.end(), point);
    });
}

bool same(const MidiClip& a, const MidiClip& b)
{
    const auto notes = [](const MidiNote& x, const MidiNote& y) {
        return x.id == y.id && x.noteNumber == y.noteNumber && x.startBeats == y.startBeats && x.durationBeats == y.durationBeats
               && x.velocity == y.velocity && x.chance == y.chance;
    };
    return a.id == b.id && a.name == b.name && a.colour == b.colour && a.startBeats == b.startBeats && a.lengthBeats == b.lengthBeats
           && a.looping == b.looping && a.playStartBeats == b.playStartBeats && a.playEndBeats == b.playEndBeats
           && a.loopStartBeats == b.loopStartBeats && a.loopEndBeats == b.loopEndBeats && a.automation.size() == b.automation.size()
           && sameLanes(a.lanes, b.lanes)
           && std::equal(a.notes.begin(), a.notes.end(), b.notes.begin(), b.notes.end(), notes);
}

} // namespace cydaw::app::clip_window
