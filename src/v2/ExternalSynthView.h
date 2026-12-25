#pragma once

#include "StudioTypes.h"
#include "../app/GraphDocument.h"

#include <cydaw/base/Text.h>

#include <imgui.h>

#include <cstdint>
#include <memory>

// The External Synth card in Devices: on its left what the hardware is and
// how it is wired (its file, its MIDI port, channel and program, the input its
// sound comes back through, how long that takes, the clock it follows), on its
// right its own controls as real knobs with their names, a page at a time.

namespace cydaw::base {
class FileDialog;
}

namespace cydaw::v2 {

class ExternalSynths;
class Studio;
struct UiState;

class ExternalSynthView final {
public:
    ExternalSynthView(Studio& studio, UiState& state);
    ~ExternalSynthView();

    [[nodiscard]] static bool handles(const cydaw::base::Text& typeKey);
    [[nodiscard]] static float paneWidth();
    void drawPane(const TrackRef& track, const app::GraphDocument::EditorNode& node, ImVec2 origin, ImVec2 size, ImU32 colour);

private:
    void drawSynth(const TrackRef& track, float width);
    void drawWiring(const TrackRef& track, float width);
    void drawReturn(const TrackRef& track, const app::GraphDocument::EditorNode& node, float width, ImU32 colour);
    void drawKnobs(const TrackRef& track, const app::GraphDocument::EditorNode& node, ImVec2 origin, ImVec2 size, ImU32 colour);
    void drawKnob(const TrackRef& track, const app::GraphDocument::EditorNode& node, int knob, float place, ImVec2 at, ImU32 colour);
    void drawKnobEditor(const TrackRef& track);
    void report(const cydaw::base::Text& text, bool error);

    Studio& studio_;
    UiState& state_;
    ExternalSynths& synths_;
    std::shared_ptr<int> alive_ { std::make_shared<int>() };
    std::unique_ptr<cydaw::base::FileDialog> chooser_;
    int page_ {};
    std::uint64_t pageOf_ {};
    // The knob being named (-1: none), as typed.
    struct Edited {
        int knob { -1 };
        char name[64] {};
        char group[64] {};
        char unit[16] {};
        char sysex[96] {};
        int kind {};
        int number {};
        int channel {};
        double minimum {};
        double maximum {};
    } edited_;
    bool openEditor_ {};
    char saveName_[96] {};
};

} // namespace cydaw::v2
