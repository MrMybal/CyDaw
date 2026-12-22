#pragma once

#include "AudioTrackController.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

// What the arrangement does to a MIDI clip as it does to an audio one: cut in
// two, its left edge moved. The notes keep their place in the song; one that
// the cut goes through sounds on each side of it, its curves with it. The
// notes past the right edge stay in the clip, as they do when it is shortened.

namespace cydaw::v2::midi_clip_edits {

using MidiClip = app::AudioTrackController::MidiClip;
using MidiNote = app::AudioTrackController::MidiNote;
using NotePoint = app::AudioTrackController::NoteExpressionPoint;

// The engine's shortest note, its shortest clip (beats).
inline constexpr double shortestNote = 0.03125;
inline constexpr double shortestClip = 0.25;

// The part of a note's curve between two places along it (0..1).
[[nodiscard]] inline std::vector<NotePoint> curvePart(const std::vector<NotePoint>& curve, const double from, const double to)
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

// What a note plays between two beats of its clip, still in the clip's beats;
// none when it is not there, or too short to be a note.
[[nodiscard]] inline std::optional<MidiNote> notePart(const MidiNote& note, const double from, const double to)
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

// Its play range and its loop inside its length, as the engine keeps them.
inline void keepBounds(MidiClip& clip)
{
    const auto within = [](const double low, const double high, const double value) { return std::clamp(value, low, std::max(low, high)); };
    clip.lengthBeats = std::max(shortestClip, clip.lengthBeats);
    clip.playStartBeats = within(0.0, clip.lengthBeats - shortestNote, clip.playStartBeats);
    if (clip.playEndBeats > 0.0)
        clip.playEndBeats = within(clip.playStartBeats + shortestNote, clip.lengthBeats, clip.playEndBeats);
    const auto end = clip.playEndBeats > 0.0 ? clip.playEndBeats : clip.lengthBeats;
    clip.loopStartBeats = within(clip.playStartBeats, end - shortestNote, clip.loopStartBeats);
    if (clip.loopEndBeats > 0.0)
        clip.loopEndBeats = within(clip.loopStartBeats + shortestNote, end, clip.loopEndBeats);
}

// A clip that goes round its loop, its turns written out: the same sound, no
// loop any more (the notes added have no number yet).
[[nodiscard]] inline MidiClip unrolled(MidiClip clip)
{
    if (clip.turnBeats() <= 0.0)
        return clip;
    std::vector<MidiNote> notes;
    const MidiNote* of = nullptr;
    clip.eachHeard([&](const MidiNote& note, const double start, const double end) {
        const auto first = std::exchange(of, &note) != &note;
        const auto offset = start - std::max(0.0, note.startBeats);
        if (auto part = notePart(note, start - offset, end - offset)) {
            part->startBeats = start;
            if (!first)
                part->id = 0;
            notes.push_back(std::move(*part));
        }
    });
    clip.notes = std::move(notes);
    clip.looping = false;
    clip.loopStartBeats = 0.0;
    clip.loopEndBeats = 0.0;
    clip.playEndBeats = 0.0;
    return clip;
}

// Its left edge moved by `beats` (before the clip's start when negative: room
// is made for it), `seconds` the same in time (its automation's unit).
[[nodiscard]] inline MidiClip withLeftEdgeMoved(MidiClip clip, double beats, const double seconds)
{
    beats = std::clamp(beats, -clip.startBeats, std::max(0.0, clip.lengthBeats - shortestClip));
    // Cut inside its loop, or room made before it: what its turns play stays
    // where it is in the song.
    if (beats < 0.0 || beats > clip.loopStartBeats)
        clip = unrolled(std::move(clip));
    std::vector<MidiNote> notes;
    for (const auto& note : clip.notes)
        if (auto part = notePart(note, beats, 1.0e12)) {
            part->startBeats = std::max(0.0, part->startBeats - beats);
            notes.push_back(std::move(*part));
        }
    clip.notes = std::move(notes);
    clip.startBeats += beats;
    clip.lengthBeats -= beats;
    // Where it played from the start, it still does.
    const auto shift = [beats](double& bound) {
        if (bound > 0.0)
            bound = std::max(0.0, bound - beats);
    };
    shift(clip.playStartBeats);
    shift(clip.playEndBeats);
    shift(clip.loopStartBeats);
    shift(clip.loopEndBeats);
    // The automation: the value it had at the cut, then what follows.
    auto points = clip.automation;
    std::sort(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.timeSeconds < b.timeSeconds; });
    clip.automation.clear();
    for (std::size_t index = 0; index < points.size(); ++index) {
        auto point = points[index];
        if (point.timeSeconds < seconds) {
            if (index + 1 < points.size() && points[index + 1].timeSeconds <= seconds)
                continue;
            if (index + 1 < points.size()) {
                const auto& next = points[index + 1];
                const auto part = (seconds - point.timeSeconds) / std::max(1.0e-9, next.timeSeconds - point.timeSeconds);
                point.valueDb = static_cast<float>(point.valueDb + (next.valueDb - point.valueDb) * part);
            }
            point.timeSeconds = seconds;
        }
        point.timeSeconds -= seconds;
        clip.automation.push_back(point);
    }
    keepBounds(clip);
    return clip;
}

// Cut in two at a beat of the clip: what is before (it keeps its number) and
// what is after (new numbers, given by the engine for 0). None when a side
// would be shorter than a clip can be.
[[nodiscard]] inline std::optional<std::pair<MidiClip, MidiClip>> split(const MidiClip& clip, const double beat, const double seconds)
{
    if (beat < shortestClip || clip.lengthBeats - beat < shortestClip)
        return std::nullopt;
    auto right = withLeftEdgeMoved(clip, beat, seconds);
    right.id = 0;
    for (auto& note : right.notes)
        note.id = 0;
    for (auto& point : right.automation)
        point.id = 0;
    auto left = clip;
    left.notes.clear();
    for (const auto& note : clip.notes)
        if (auto part = notePart(note, 0.0, beat))
            left.notes.push_back(std::move(*part));
    // The curve goes on to the cut: the value the right half starts with.
    std::sort(left.automation.begin(), left.automation.end(), [](const auto& a, const auto& b) { return a.timeSeconds < b.timeSeconds; });
    if (const auto after = std::find_if(left.automation.begin(), left.automation.end(),
                                        [seconds](const auto& point) { return point.timeSeconds > seconds; });
        after != left.automation.end()) {
        if (after != left.automation.begin() && std::prev(after)->timeSeconds < seconds) {
            const auto& last = *std::prev(after);
            const auto part = (seconds - last.timeSeconds) / std::max(1.0e-9, after->timeSeconds - last.timeSeconds);
            auto end = last;
            end.id = 0;
            end.timeSeconds = seconds;
            end.valueDb = static_cast<float>(last.valueDb + (after->valueDb - last.valueDb) * part);
            *after = end;
            left.automation.erase(std::next(after), left.automation.end());
        } else {
            left.automation.erase(after, left.automation.end());
        }
    }
    left.lengthBeats = beat;
    keepBounds(left);
    return std::pair { std::move(left), std::move(right) };
}

// The same clip to put elsewhere: every number to be given again.
[[nodiscard]] inline MidiClip copyOf(MidiClip clip)
{
    clip.id = 0;
    clip.launcherScene = -1;
    for (auto& note : clip.notes)
        note.id = 0;
    for (auto& point : clip.automation)
        point.id = 0;
    return clip;
}

// Whether two states of a clip are the same (an edit that changed nothing is
// no step of the history).
[[nodiscard]] inline bool same(const MidiClip& a, const MidiClip& b)
{
    const auto notes = [](const MidiNote& x, const MidiNote& y) {
        return x.id == y.id && x.noteNumber == y.noteNumber && x.startBeats == y.startBeats && x.durationBeats == y.durationBeats
               && x.velocity == y.velocity && x.chance == y.chance;
    };
    return a.id == b.id && a.name == b.name && a.colour == b.colour && a.startBeats == b.startBeats && a.lengthBeats == b.lengthBeats
           && a.looping == b.looping && a.playStartBeats == b.playStartBeats && a.playEndBeats == b.playEndBeats
           && a.loopStartBeats == b.loopStartBeats && a.loopEndBeats == b.loopEndBeats && a.automation.size() == b.automation.size()
           && std::equal(a.notes.begin(), a.notes.end(), b.notes.begin(), b.notes.end(), notes);
}

} // namespace cydaw::v2::midi_clip_edits
