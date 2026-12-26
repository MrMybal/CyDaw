#pragma once

#include "AudioTrackController.h"

#include <cydaw/midi/Controllers.h>

#include <cstdint>
#include <optional>
#include <vector>

// The MIDI controllers of a clip: its lanes (MidiClip::lanes) named after
// what they send its track's instrument beside the notes, "cc.1" to "cc.119"
// (0 to 127), "pitchbend" (-1 to 1) and "pressure" (0 to 127). Everything a
// lane knows is theirs: it is cut, copied, looped, undone and saved as they
// are. What is here is what they mean to an instrument.

namespace cydaw::app::clip_controllers {

using AutomationPoint = AudioTrackController::AutomationPoint;
using LanePoints = std::vector<AutomationPoint>;
namespace midi = cydaw::midi::controllers;

[[nodiscard]] base::Text laneFor(int what);
// What a lane of that name sends (midi::exists); none: another lane.
[[nodiscard]] std::optional<int> sentBy(const base::Text& lane);

// ---- From messages to a curve, and back ------------------------------------

using midi::Sample;
// The curve through what a controller sent, in time order: the fewest points
// that play the same, by ear. Values that follow each other closely (within
// `closely`, or by next to nothing) are a line; the others steps. A pedal is
// steps only.
[[nodiscard]] LanePoints curveThrough(int what, const std::vector<Sample>& samples, double closely);
// What goes back to a rest (a pedal, a bend) is there until its first point,
// where a curve would have it at that point's value: a point at 0 says so.
[[nodiscard]] LanePoints fromRest(int what, LanePoints points);
// `points` with what is between two times given over to `fresh`; outside, the
// curve is where it was.
[[nodiscard]] LanePoints replaced(const LanePoints& points, double from, double to, LanePoints fresh);
// What a lane sends from 0 to `until`: each value it takes, looked at every
// `step` and where its points are.
struct Sent {
    double time {};
    int value {};
};
[[nodiscard]] std::vector<Sent> messagesOf(int what, const LanePoints& points, double until, double step);

// ---- What a track's player reads -------------------------------------------

// What a controller does over a part, in the part's seconds: over each of its
// clips a curve. Between two of them it stays where the last one left it, or
// goes back to its rest (midi::restOf); before the first, it is where that
// one starts.
struct Span {
    double start {};
    double end {};
    LanePoints points;
};
struct Lane {
    int what {};
    std::vector<Span> spans; // by their start, none empty
};
using Lanes = std::vector<Lane>;

// (Both on the audio thread.)
[[nodiscard]] int valueAt(const Lane& lane, double seconds) noexcept;
// The first frame from `from` on where its curve may turn: a point, an end of
// a clip. The highest number there is when none is left.
[[nodiscard]] std::int64_t nextTurn(const Lane& lane, std::int64_t from, double rate) noexcept;

} // namespace cydaw::app::clip_controllers
