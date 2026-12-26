#pragma once

#include "CurveEditor.h"
#include "Studio.h"
#include "UiState.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <vector>

// A clip's own automation, as the clip editors show it: rows of curves on
// the clip's timeline, each with its cell on the left (the value it
// automates). The audio editor has its own rows (a sound's too); these are a
// MIDI clip's, under its notes, in beats.

namespace cydaw::v2 {

namespace clip_lanes {

// "-1.3", "1.1", "2": bars and beats counted from the grid's start (the bar
// before it is -1, as Bitwig counts).
[[nodiscard]] cydaw::base::Text barsBeats(double beats, int numerator, bool withBeat);
[[nodiscard]] cydaw::base::Text panText(double value);
[[nodiscard]] cydaw::base::Text labelOf(const std::vector<Studio::MasterLaneChoice>& choices, const cydaw::base::Text& name);
// What a clip sends its instrument beside its notes, by its number
// (midi::controllers'): "Expression (CC 11)", or as the instrument's own map
// calls it.
[[nodiscard]] cydaw::base::Text controllerName(const std::vector<Studio::MasterLaneChoice>& choices, int what);
// A lane's name in `width`: the setting's own ("Cutoff") when its card's does
// not fit before it.
[[nodiscard]] cydaw::base::Text fitted(const cydaw::base::Text& label, float width);
// One of the track's values in a clip: its range, its scale, how it reads.
// (Not how its time does: that is the editor's.)
[[nodiscard]] curves::Lane describe(const std::vector<Studio::MasterLaneChoice>& choices, const cydaw::base::Text& name);

} // namespace clip_lanes

class MidiClipLanes final {
public:
    using MidiClip = app::AudioTrackController::MidiClip;

    // The notes' timeline, which the rows are on: beats of the clip.
    struct Timeline {
        std::function<float(double)> xOf;
        std::function<double(float)> beatAt;
        std::function<double(double)> snap;
        std::function<void(ImDrawList*, ImVec2, ImVec2)> drawGrid;
        double gridStep { 0.25 };
        double gridOrigin {};
        double beatSeconds { 0.5 };
        int beatsPerBar { 4 };
        // Where it plays now; what the clip lets hear, its loop.
        std::optional<double> playing;
        double from {};
        double to {};
        bool looping {};
        double loopStart {};
        double loopEnd {};
    };

    MidiClipLanes(Studio& studio, UiState& state) : studio_(studio), state_(state) {}

    // The rows shown: the volume's at least, those picked, and any with
    // points (no automation is ever hidden).
    [[nodiscard]] std::vector<cydaw::base::Text> rows(const MidiClip& clip) const;
    [[nodiscard]] static bool automated(const MidiClip& clip) noexcept { return !clip.lanes.empty(); }
    void draw(const TrackRef& track, const MidiClip& clip, const Timeline& timeline, ImVec2 headerMin, ImVec2 laneMin, ImVec2 laneMax);
    // The bar of the points picked, when a row has them: true when drawn.
    bool drawBar(const TrackRef& track, const MidiClip& clip, const Timeline& timeline);
    // Whether a row was clicked last: the keys are its points'.
    [[nodiscard]] bool focused() const noexcept { return !focused_.isEmpty(); }
    void release();
    // Another clip is shown.
    void forget();

private:
    [[nodiscard]] static std::vector<curves::Point> pointsOf(const MidiClip& clip, const cydaw::base::Text& name);
    bool setPoints(const TrackRef& track, const MidiClip& clip, const cydaw::base::Text& name, const std::vector<curves::Point>& points);
    [[nodiscard]] curves::Lane laneOf(const std::vector<Studio::MasterLaneChoice>& choices, const cydaw::base::Text& name,
                                      const Timeline& timeline) const;
    // The menu of what a lane can be: the track's values, the instrument's
    // MIDI controllers, the cards' knobs. What was picked, if anything; with
    // `adding`, a row already there cannot be.
    [[nodiscard]] static std::optional<cydaw::base::Text> choose(const std::vector<Studio::MasterLaneChoice>& choices, const MidiClip& clip,
                                                                 const std::vector<cydaw::base::Text>& shown, const cydaw::base::Text& current,
                                                                 bool adding);

    Studio& studio_;
    UiState& state_;
    std::map<std::uint64_t, std::vector<cydaw::base::Text>> rows_;
    std::map<cydaw::base::Text, curves::Editor> editors_;
    cydaw::base::Text focused_;
    // Where a row was clicked last: a paste goes there.
    double cursor_ {};
};

} // namespace cydaw::v2
