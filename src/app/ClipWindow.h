#pragma once

#include "AudioTrackController.h"

#include <functional>
#include <map>
#include <optional>
#include <vector>

// A clip of the arrangement is a window on its content: its edges move over
// it, it slides under them, and nothing of it is lost. These work on a copy
// of a clip; the engine takes it back whole (replaceAudioClip,
// setArrangementMidiClips). Times are the clip's own: seconds for an audio
// clip, beats for a MIDI one.

namespace cydaw::app::clip_window {

using AudioClip = AudioTrackController::AudioClip;
using AudioEvent = AudioTrackController::AudioEvent;
using AutomationPoint = AudioTrackController::AutomationPoint;

// The shortest turn of an audio loop, the shortest audio clip.
inline constexpr double shortestTurn = 0.01;
inline constexpr double shortestAudio = 0.005;

[[nodiscard]] inline engine::ClipLoop loopOf(const AudioClip& clip) noexcept
{
    return engine::ClipLoop::of(clip.durationSeconds, clip.looping, clip.loopStartSeconds, clip.loopEndSeconds, shortestTurn);
}

// Whether a lane, by its name, is on a logarithmic scale (a frequency, a
// time): what a curve cut inside a segment is worth there. None: no lane is.
using Logarithmic = std::function<bool(const base::Text&)>;

// Whether its sound can become one of its sounds: with several takes, or
// passages from them, it is the clip itself.
[[nodiscard]] bool canHoldSounds(const AudioClip& clip) noexcept;
// Its own sound made one of its sounds, all that its file has on each side
// kept past the edges. Its fades stay on the clip's edges.
bool holdSounds(AudioClip& clip);

// How much of its content its left edge hides: how far before it the first of
// it is (negative: that much after it).
[[nodiscard]] double hiddenBefore(const AudioClip& clip) noexcept;
// By how much its content's times change when its left edge goes `by` further.
[[nodiscard]] double shiftFor(const AudioClip& clip, double by) noexcept;

// The left edge `by` further (back when negative): what is heard stays where
// it was in the song. False when it did not move.
bool moveLeftEdge(AudioClip& clip, double by);
// The right edge there: longer, more of its content (then nothing), or its
// loop again.
bool moveRightEdge(AudioClip& clip, double duration);
// The content `by` later under edges that stay.
bool slideContent(AudioClip& clip, double by);
// Its loop. Without one its bounds are kept for later.
bool setLoop(AudioClip& clip, bool looping, double start, double end);
// All of it slower or faster, to this length.
void stretch(AudioClip& clip, double duration);
// What it plays between two of its times, at its place in the song.
[[nodiscard]] AudioClip part(AudioClip clip, double from, double to);
// Its loop's turns written out and what its edges hide taken away: the same
// sound.
[[nodiscard]] AudioClip consolidated(AudioClip clip, const Logarithmic& logarithmic = {});
// Its content twice, one after the other, the clip as much longer.
[[nodiscard]] AudioClip doubled(AudioClip clip, const Logarithmic& logarithmic = {});

// The part of a sound between two of its own times, where it was.
[[nodiscard]] AudioEvent partOf(const AudioEvent& event, double from, double to);
// A sound whose edges were just moved over it, at its own speed (`before`: as
// it was): its stretch points and its lanes stay where they were in the song,
// and so does what is heard between stretch points. Moved or stretched whole:
// nothing.
void keepUnderEdges(AudioEvent& event, const AudioEvent& before);

// Points (by their time) between two times, moved so that `from` is 0: cut
// inside a segment, its value there.
[[nodiscard]] std::vector<AutomationPoint> pointsBetween(std::vector<AutomationPoint> points, double from, double to,
                                                         bool logarithmic = false);
// A lane as the clip's loop plays it, turns written out, from 0 to its length.
[[nodiscard]] std::vector<AutomationPoint> pointsHeard(const std::vector<AutomationPoint>& points, const engine::ClipLoop& loop,
                                                       bool logarithmic = false);
// The same content twice over: what is between `from` and `to`, then again
// from `to` on; what was past it is gone.
[[nodiscard]] std::vector<AutomationPoint> pointsTwice(const std::vector<AutomationPoint>& points, double from, double to,
                                                       bool logarithmic = false);

// ---- MIDI clips, in beats --------------------------------------------------
// (`beatSeconds`: a beat's length, for the gain curve a launched clip has,
// whose times are seconds.)

using MidiClip = AudioTrackController::MidiClip;
using MidiNote = AudioTrackController::MidiNote;
using NotePoint = AudioTrackController::NoteExpressionPoint;

// The engine's shortest note, its shortest clip.
inline constexpr double shortestNote = 0.03125;
inline constexpr double shortestMidi = 0.25;

// What a note plays between two beats of its clip, still in the clip's beats,
// its curves with it; none when it is not there, or too short to be a note.
[[nodiscard]] std::optional<MidiNote> notePart(const MidiNote& note, double from, double to);

[[nodiscard]] double hiddenBefore(const MidiClip& clip) noexcept;
[[nodiscard]] double shiftFor(const MidiClip& clip, double by) noexcept;
bool moveLeftEdge(MidiClip& clip, double by, double beatSeconds);
bool moveRightEdge(MidiClip& clip, double length);
bool slideContent(MidiClip& clip, double by, double beatSeconds);
void setLoop(MidiClip& clip, bool looping, double start, double end);
void stretch(MidiClip& clip, double length);
[[nodiscard]] MidiClip part(MidiClip clip, double from, double to, double beatSeconds);
[[nodiscard]] MidiClip consolidated(MidiClip clip, double beatSeconds, const Logarithmic& logarithmic = {});
// (A launcher's clip too: its loop, or from its start to its stop.)
[[nodiscard]] MidiClip doubled(MidiClip clip, double beatSeconds, const Logarithmic& logarithmic = {});
// A clip of the arrangement made one the launcher can hold: nothing of it
// before its first beat, which its start then hides.
void forLauncher(MidiClip& clip, double beatSeconds);

// The same clip to put elsewhere: every number to be given again.
[[nodiscard]] MidiClip copyOf(MidiClip clip);
// Whether two states of a clip are the same (an edit that changed nothing is
// no step of the history).
[[nodiscard]] bool same(const MidiClip& a, const MidiClip& b);
[[nodiscard]] bool sameLanes(const std::map<base::Text, std::vector<AutomationPoint>>& a,
                             const std::map<base::Text, std::vector<AutomationPoint>>& b);

} // namespace cydaw::app::clip_window
