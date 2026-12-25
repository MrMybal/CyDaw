#pragma once

#include "StudioTypes.h"
#include "SynthFiles.h"
#include "../app/GraphDocument.h"

#include <cydaw/engine/ExternalSynth.h>

#include <bitset>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// The hardware synths the instrument tracks play (the External Synth card):
// what each card is set to — which synth, its channel, bank and program, the
// input its sound comes back through and how long it takes, the clock its
// port follows — kept with the project, and told to the engine whenever the
// track's graph or a setting changes. The port is the track's own MIDI output
// (the Routing panel shows the same one).

namespace cydaw::app {
struct ExternalSynthSetup;
struct ExternalSynthState;
}

namespace cydaw::v2 {

class Studio;

class ExternalSynths final {
public:
    struct Settings {
        SynthFile synth;
        int channel { 1 };
        int programChannel {}; // 0: the synth's
        int bankHigh { -1 };   // -1: not sent
        int bankLow { -1 };
        int program { -1 };
        bool clock {};
        bool transport { true };
        std::uint64_t returnBus {}; // 0: heard outside
        cydaw::base::Text returnName;
        bool afterEffects { true };
        double latencyMs {};
        // The knobs the user set.
        std::bitset<engine::external_synth::knobCount> touched;
        cydaw::base::Text port; // its track's MIDI output, for when the card comes back
    };

    explicit ExternalSynths(Studio& studio);
    ~ExternalSynths();

    // The track plays one now.
    [[nodiscard]] bool plays(const TrackRef& track) const;
    [[nodiscard]] const Settings& settings(const TrackRef& track) const;
    [[nodiscard]] std::uint64_t card(const TrackRef& track) const;
    // Put in the place of the instrument, which stays underneath.
    cydaw::base::Result insert(const TrackRef& track);
    void remove(const TrackRef& track);
    // Another setting; what the card's knobs stand for.
    void change(const TrackRef& track, Settings settings);
    void choose(const TrackRef& track, const SynthFile& synth);
    void setPort(const TrackRef& track, const cydaw::base::Text& identifier);
    void setKnob(const TrackRef& track, int knob, double place);
    [[nodiscard]] double knob(const TrackRef& track, int knob) const;
    [[nodiscard]] static cydaw::base::Text binding(std::uint64_t card, int knob);
    // A parameter's own name when it is one of its knobs, `label` else.
    [[nodiscard]] cydaw::base::Text label(const TrackRef& track, const cydaw::base::Text& binding, const cydaw::base::Text& label) const;
    // A place for a knob the synth's file says nothing of.
    [[nodiscard]] bool unused(const TrackRef& track, const cydaw::base::Text& binding) const;
    // The same for a whole chain's cards: its knobs under their own names,
    // those that stand for nothing left out.
    void nameKnobs(const TrackRef& track, std::vector<app::GraphDocument::EditorNode>& nodes) const;

    // Its graph was published: the engine follows.
    void follow(const TrackRef& track);
    void tick();
    // Why an export faster than the music cannot be made; empty when it can.
    [[nodiscard]] cydaw::base::Text refusal(const std::optional<TrackRef>& onlyTrack) const;

    // What a preset of the card keeps (the synth, its program, which knobs are
    // set: not how it is wired here), put back on a card.
    [[nodiscard]] cydaw::base::Value presetState(const TrackRef& track) const;
    // before its knobs are, then settled once they are.
    void applyPreset(const TrackRef& track, const cydaw::base::Value& saved);
    void settle(const TrackRef& track);

    [[nodiscard]] cydaw::base::Result measure(const TrackRef& track);
    [[nodiscard]] app::ExternalSynthState state(const TrackRef& track) const;

    // With the project.
    [[nodiscard]] cydaw::base::Value toValue(std::uint64_t midiTrack) const;
    void restore(std::uint64_t midiTrack, const cydaw::base::Value& saved);

    [[nodiscard]] SynthFiles& files();
    // A port another part of CyDAW already sends the clock to.
    void setClockElsewhere(const cydaw::base::Text& port);

    // The control port's `external_synth`.
    [[nodiscard]] cydaw::base::Value command(const TrackRef& track, const cydaw::base::Value& request, cydaw::base::Text& error);

private:
    struct Entry;
    [[nodiscard]] Entry& entry(std::uint64_t midiTrack);
    [[nodiscard]] const Entry* find(const TrackRef& track) const;
    void tell(const TrackRef& track, Entry& entry);
    [[nodiscard]] cydaw::base::Value describe(const TrackRef& track) const;

    Studio& studio_;
    std::map<std::uint64_t, std::unique_ptr<Entry>> entries_;
    std::unique_ptr<SynthFiles> files_;
    cydaw::base::Text clockElsewhere_;
};

} // namespace cydaw::v2
