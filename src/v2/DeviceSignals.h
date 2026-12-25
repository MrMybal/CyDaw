#pragma once

#include "DeviceVisuals.h"
#include "NativeDspRuntime.h"
#include "SignalAnalysis.h"
#include "StudioTypes.h"

#include <cydaw/engine/MidiEffects.h>

#include <functional>

#include <array>
#include <map>
#include <optional>
#include <vector>

// The sound of the selected track's devices, for the displays of both the
// device panel and the graph: which engine nodes to tap, their spectra and
// frames, and their levels over the last seconds. Updated once a frame,
// whichever view asks first.

namespace cydaw::v2 {

class DeviceSignals final {
public:
    // Five seconds of levels, sixty a second.
    static constexpr int historyLength = 300;
    using History = std::array<float, historyLength>;
    // What live() fills, oldest first; it must outlive the Live it returns.
    struct Histories {
        History inputs {};
        History outputs {};
        History differences {};
    };

    // Where the taps are read: a track's chain in the engine (or the
    // simulator's), or a plug-in's own graph. `simulation`: the workshop's
    // simulator rather than `track`.
    struct Source {
        using Taps = std::vector<app::NativeDspRuntime::TapRequest>;
        std::function<void(bool simulation, const TrackRef& track, const Taps& taps)> setTaps;
        std::function<bool(bool simulation, const TrackRef& track, std::uint64_t nodeId, bool input, engine::AudioAnalysisFrame& frame)>
            readTap;
        // What a node's processor shows of its work (a track's chain only).
        std::function<void(const TrackRef& track, std::uint64_t nodeId, std::vector<float>& readings)> readings;
        // The loudest each node gave out since the last time.
        std::function<void(bool simulation, const TrackRef& track, const std::vector<std::uint64_t>& nodes, std::vector<float>& left,
                           std::vector<float>& right)>
            peaks;
        std::function<double()> tempo;
        // The notes that go through a track's MIDI effects (engine::MidiTap):
        // the stages looked at, and those since `from`.
        std::function<void(bool simulation, const TrackRef& track, std::uint32_t stages)> wantNotes;
        std::function<std::uint64_t(bool simulation, const TrackRef& track, std::uint64_t from,
                                    std::vector<engine::MidiTap::Event>& into, std::uint32_t& now)>
            readNotes;
        // What each control node gives now, by the engine's ids.
        std::function<std::vector<std::pair<std::uint64_t, float>>(bool simulation, const TrackRef& track)> controls;
        // Whether taps left on a track are still to be taken off it (it is still there).
        std::function<bool(const TrackRef& track)> stillThere;
    };
    explicit DeviceSignals(Source source) : source_(std::move(source)) {}

    // The track's own cards, or those of a device opened inside it (`shown`,
    // `path` being the cards opened down to it).
    void update(const TrackRef& track, const GraphSlot& slot, const GraphSlot* shown = nullptr, const std::vector<std::uint64_t>& path = {});
    // The same for the workshop's device as the simulator plays it.
    void updateSimulation(const GraphSlot& slot, const GraphSlot* shown = nullptr, const std::vector<std::uint64_t>& path = {});
    // Signals looked at beside the cards' displays, for as long as they are
    // asked for each frame: served before the displays, no more than half of
    // what the engine keeps.
    static constexpr std::size_t mostWatched = app::NativeDspRuntime::tapCount / 2;
    void watch(std::vector<app::NativeDspRuntime::TapRequest> taps, std::uint32_t noteStages);
    [[nodiscard]] bool readWatched(std::uint64_t nodeId, bool input, engine::AudioAnalysisFrame& frame) const;
    std::uint64_t readNotes(std::uint64_t from, std::vector<engine::MidiTap::Event>& into, std::uint32_t& now) const;
    [[nodiscard]] std::vector<std::pair<std::uint64_t, float>> controls() const;
    // What the control cards of the device opened give now, to its graph.
    void carryControls(app::GraphDocument& shown) const;
    // Where a card runs in the engine, when it does.
    [[nodiscard]] const app::GraphDocument::EditorNativeSpan* span(std::uint64_t cardId) const;
    // A card's live data, its histories copied into `histories`.
    [[nodiscard]] visual::Live live(std::uint64_t cardId, Histories& histories) const;
    // How loud a card's sound comes out now (left, right; linear), falling
    // back as a meter's does; none for a card the engine does not run.
    struct Level {
        float left {};
        float right {};
    };
    [[nodiscard]] std::optional<Level> outputLevel(std::uint64_t cardId) const;
    // The instrument's (where its voices enter the effects), for its cards.
    [[nodiscard]] std::optional<Level> instrumentLevel() const;

private:
    // Where the taps are: a track's chain, or the simulator.
    struct Target {
        bool simulation {};
        TrackRef track;
        std::vector<std::uint64_t> path; // the devices opened, in the simulator's
        [[nodiscard]] bool operator==(const Target& other) const noexcept
        {
            return simulation == other.simulation && path == other.path && (simulation || track == other.track);
        }
    };
    void updateTarget(const Target& target, const GraphSlot& slot, const GraphSlot& shown);
    void readSpans(const Target& target, const GraphSlot& slot, const GraphSlot& shown);
    // The cards of a device opened that give a value, and the engine's node.
    std::vector<std::pair<std::uint64_t, std::uint64_t>> controlsInside_;
    std::vector<app::NativeDspRuntime::TapRequest> watched_;
    std::uint32_t watchedStages_ {};
    std::uint32_t stagesSet_ {};
    int watchedFrame_ { -10 };
    struct Card {
        Card()
        {
            inputHistory.fill(-120.0f);
            outputHistory.fill(-120.0f);
        }
        Spectrum before;
        Spectrum after;
        engine::AudioAnalysisFrame beforeFrame;
        engine::AudioAnalysisFrame afterFrame;
        std::uint64_t beforeSequence {};
        std::uint64_t afterSequence {};
        bool hasBefore {};
        bool hasAfter {};
        double lastFresh { -1.0e9 };
        double lastHistory {};
        float inputDb { -120.0f };
        float outputDb { -120.0f };
        History inputHistory {};
        History outputHistory {};
        History differenceHistory {};
        int historyWrite {};
        // What its processor shows of its work (AudioProcessor::readings).
        std::vector<float> readings;
    };

    Source source_;
    std::map<std::uint64_t, Card> cards_;
    std::map<std::uint64_t, app::GraphDocument::EditorNativeSpan> spans_;
    const GraphSlot* spansSlot_ {};
    std::uint64_t spansShape_ {};
    std::uint64_t spansSound_ {};
    double soundSettled_ {};
    std::optional<Target> tapped_;
    std::vector<app::NativeDspRuntime::TapRequest> taps_;
    // The cards that show something, in signal order; again only when one
    // was moved, folded, added or taken away.
    std::vector<std::uint64_t> order_;
    const GraphSlot* orderSlot_ {};
    std::uint64_t orderRevision_ {};
    std::uint64_t orderPositions_ {};
    int updatedFrame_ { -1 };
    // Every card's output level (all of them, folded too: the taps are for
    // the displays, these for the meters), and when they were last taken.
    std::map<std::uint64_t, Level> levels_;
    double levelsTaken_ {};
    void takeLevels(const Target& target);
};

} // namespace cydaw::v2
