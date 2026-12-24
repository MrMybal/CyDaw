#include <cydaw/base/File.h>
#pragma once

#include "GraphDocument.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <utility>

// What the views of the devices share with the session without needing it
// whole: a track as the interface names it, the graph a track plays, a
// preset's holder. A plug-in exported from CyDAW draws the same views over
// its own graph (DeviceHost.h).

namespace cydaw::v2 {

// One track as the interface lists it. Audio tracks come first, then MIDI
// tracks, in the engine's own order.
struct TrackRef {
    bool midi {};
    std::size_t audioIndex {};   // audio tracks: the engine index
    std::uint64_t midiId {};     // MIDI tracks: the engine id
    // The master track: its devices and its fader, not one of the engine's
    // tracks (isValid() says no; its graph, name and mix answer).
    bool master {};
    // A virtual input or output of the software (its bus id): its effects
    // edited as a track's devices are. `master` is set too, so whatever is
    // not one of the engine's tracks leaves it alone as it does the master;
    // what is the master's own (its graph, name, mix, meter) asks for this
    // first.
    std::uint64_t bus {};
    // A pad of an instrument track's rack (its own instrument and effects):
    // its index; -1 for the track itself.
    int pad { -1 };

    [[nodiscard]] static TrackRef ofBus(const std::uint64_t id) noexcept
    {
        TrackRef track;
        track.master = true;
        track.bus = id;
        track.audioIndex = static_cast<std::size_t>(-1);
        return track;
    }
    [[nodiscard]] bool isMaster() const noexcept { return master && bus == 0; }
    [[nodiscard]] bool isBus() const noexcept { return bus != 0; }

    [[nodiscard]] bool operator==(const TrackRef& other) const noexcept
    {
        if (master || other.master)
            return master == other.master && bus == other.bus;
        return midi == other.midi && pad == other.pad && (midi ? midiId == other.midiId : audioIndex == other.audioIndex);
    }
    // The track a pad belongs to (itself for a track).
    [[nodiscard]] TrackRef owner() const noexcept
    {
        auto track = *this;
        track.pad = -1;
        return track;
    }
};

class GraphSlot final {
public:
    // module: the inside of a device made of a graph, open for editing;
    // workshop: a device the workshop holds itself; modulation: a track's
    // value graph (what moves its parameters), never compiled for sound;
    // plugin: the graph of a plug-in exported from CyDAW, in its host.
    enum class Owner { audioTrack, midiTrack, bus, module, workshop, master, modulation, plugin };
    GraphSlot(Owner owner, std::function<void(GraphSlot&, bool structural)> changed);
    ~GraphSlot();
    static void processPending();

    [[nodiscard]] app::GraphDocument& graph() noexcept { return *graph_; }
    [[nodiscard]] const app::GraphDocument& graph() const noexcept { return *graph_; }
    [[nodiscard]] Owner owner() const noexcept { return owner_; }
    // Bumped by every change, so a view can tell when to refresh caches.
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_; }
    // A change made around the editor's notifications (the control port's).
    void touch() noexcept { ++revision_; }
    // Restoring does not notify: the caller publishes once afterwards.
    void restore(const cydaw::base::Value& stateWithLibrary);
    [[nodiscard]] cydaw::base::Value serialise() const;
    [[nodiscard]] cydaw::base::Text lastCompileError() const { return lastError_; }
    void setLastCompileError(cydaw::base::Text error) { lastError_ = std::move(error); }
    // What keeps the graph drawn from being the one heard, with the card it
    // comes from. Once a graph has been heard as drawn, an edit that does not
    // compile is not heard: the sound before it goes on (`held`).
    using Problem = app::GraphDocument::GraphProblem;
    [[nodiscard]] const Problem& problem() const noexcept { return problem_; }
    [[nodiscard]] bool held() const noexcept { return held_; }
    // Whether the graph just compiled is to be played; keeps what it says.
    [[nodiscard]] bool plays(const Problem& found);
    // Whether its sound may have changed since the last time this was asked
    // (a card moved, a comment written do not change it).
    [[nodiscard]] bool soundChanged() noexcept
    {
        return std::exchange(soundSerial_, graph_->editorSoundSerial()) != graph_->editorSoundSerial();
    }

private:
    Owner owner_;
    std::unique_ptr<app::GraphDocument> graph_;
    std::uint64_t revision_ { 1 };
    bool restoring_ {};
    cydaw::base::Text lastError_;
    Problem problem_;
    bool heard_ {};
    bool held_ {};
    std::uint64_t soundSerial_ {};
};

// What has settings, as a preset holds it and puts it back:
// a card of a track's chain (its knobs by key, a sampler's map, a model
// card's model, a wavetable's table; one undo step), a hosted plug-in
// (its whole state), a track's whole chain (an instrument and its effects).
struct PresetHolder {
    cydaw::base::Text kind;   // "device", "plugin", "chain"
    cydaw::base::Text target; // the card's type, the plug-in's name, the chain's role
    cydaw::base::Text key;    // which one it is in the session (its last preset's name)
};

} // namespace cydaw::v2
