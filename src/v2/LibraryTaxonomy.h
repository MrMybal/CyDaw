#include <cydaw/base/Text.h>
#pragma once

#include <string>
#include <vector>

// Where each thing of the library is filed: the kinds (sounds, instruments,
// presets, effects, sound models, template projects, banks), the branches of
// each one, and the rules that put an instrument, an effect or a preset in
// one of them — by its device, and for an instrument's preset by what its
// name says ("Acid Bass": the basses; "SFX …": the sound effects). Nothing
// here asks the disk or a studio: the preset list of a card (in an exported
// plug-in too) and the library file things alike.

namespace cydaw::v2::library {

enum class Kind { sound, instrument, preset, effect, model, project, bank };
inline constexpr int kindCount = 7;

[[nodiscard]] const char* kindKey(Kind kind);                      // "preset"
[[nodiscard]] cydaw::base::Text kindTitle(Kind kind);              // "Préréglages"
[[nodiscard]] const char* kindIcon(Kind kind);
[[nodiscard]] bool kindFromKey(const cydaw::base::Text& key, Kind& kind);

struct Branch {
    const char* key;
    const char* french;
    const char* english;
    // Branches of one group follow each other; a thin line parts the groups.
    int group;
};
// A kind's branches, in the order they are shown (the sounds have theirs in
// the sample library's own categories).
[[nodiscard]] const std::vector<Branch>& branches(Kind kind);
[[nodiscard]] cydaw::base::Text branchTitle(Kind kind, const cydaw::base::Text& key);

// The branch of an effect or a brick ("dynamics"), of an instrument
// ("synths"); by its key, else by what goes in and out of it.
[[nodiscard]] cydaw::base::Text effectBranch(const cydaw::base::Text& deviceKey, const cydaw::base::Text& input = "audio",
                                             const cydaw::base::Text& output = "audio");
[[nodiscard]] cydaw::base::Text instrumentBranch(const cydaw::base::Text& deviceKey);
// The same for a category of the factory catalogue ("pianos": "keys").
[[nodiscard]] cydaw::base::Text factoryBranch(const cydaw::base::Text& category);
// A device that plays notes, by its key.
[[nodiscard]] bool playsNotes(const cydaw::base::Text& deviceKey);
// A preset's branch: an effect's is its device's, an instrument's is what it
// sounds like.
[[nodiscard]] cydaw::base::Text presetBranch(const cydaw::base::Text& deviceKey, const cydaw::base::Text& name);

// "PRO REVERB" as a title reads: "Pro Reverb"; what is short for something
// (EQ, LFO, MIDI) stays. A name already in small letters is left alone.
[[nodiscard]] cydaw::base::Text readableName(const cydaw::base::Text& name);

} // namespace cydaw::v2::library
