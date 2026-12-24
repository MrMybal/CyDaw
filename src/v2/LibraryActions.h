#include <cydaw/base/File.h>
#include <cydaw/base/Text.h>
#pragma once

#include "LibraryCatalog.h"
#include "SampleCatalog.h"
#include "UiState.h"

#include <optional>
#include <string>
#include <vector>

// What can be done with a thing of the library, and doing it: put on a track,
// in place of its instrument, on a new track, on the master, on a pad, opened,
// downloaded. The big window, the docked one, the small lists and a drop on a
// track all come here: a double click does the same everywhere, and what it
// will do is said beforehand, the track named.

namespace cydaw::v2 {

class Studio;

// A thing of the library dragged: its id (a sound is dragged as its file).
inline constexpr const char* kLibraryPayload = "CYDAW_LIBRARY";

class LibraryActions final {
public:
    using Item = LibraryCatalog::Item;

    // Where something goes. `track` alone: at its end, or in place of its
    // instrument. None: a new track (an instrument), the selected one.
    struct Place {
        std::optional<TrackRef> track;
        bool newTrack {};
        std::uint64_t before {};                                // a card of the track
        std::optional<std::pair<std::uint64_t, int>> branch;    // of a container
        std::optional<std::size_t> pad;                         // of a drum machine or a layer
        bool newPad {};                                         // a pad (its key) or a layer more
        std::uint64_t replacer {};                              // a Replacer's head: its own instrument
        int note { -1 };
    };
    enum class Verb {
        load,        // where `place` says
        model,       // a sampled instrument as its sound model (nothing to fetch)
        open,        // a project
        download,    // only that
        remove,      // a bank's sounds
        showSounds,  // a bank's
        showPresets, // a device's
        sampler,     // a sound as an instrument
        foundry,
        deck,
        similar,
        reveal,
        copyPath,
        rename,
        erase        // a preset, a model, a device of the person's
    };
    struct Choice {
        Verb verb { Verb::load };
        cydaw::base::Text label;
        Place place;
        // Why it cannot be done now (the choice stays shown, greyed).
        cydaw::base::Text refused;
    };

    LibraryActions(Studio& studio, UiState& state, LibraryCatalog& catalog);

    // The track things go to: the one a "+" was pressed on, else the selected
    // one.
    void setTarget(std::optional<Place> place);
    // Once a frame: a target whose track went, or moved, is forgotten.
    void tick();
    [[nodiscard]] const std::optional<Place>& target() const noexcept { return target_; }
    [[nodiscard]] std::optional<TrackRef> track() const;

    // An instrument track with nothing in it: an audio effect has no sound to
    // follow yet.
    [[nodiscard]] bool awaitsInstrument(const TrackRef& track) const;

    // The first is what a double click, or Enter, does.
    [[nodiscard]] std::vector<Choice> choices(const Item& item) const;
    [[nodiscard]] std::vector<Choice> soundChoices(const cydaw::base::Text& path) const;
    // What a double click does with things of this kind, in a few words.
    [[nodiscard]] cydaw::base::Text doubleClick(library::Kind kind) const;

    // Done; false with what went wrong said in the status bar. The verbs that
    // only change what the library shows (showSounds, similar…) are its own.
    bool run(const Item& item, const Choice& choice);
    bool runSound(const cydaw::base::Text& path, const Choice& choice);
    bool load(const Item& item, Place place);
    // A drop of kLibraryPayload.
    bool drop(const std::string& id, const Place& place);
    bool download(const Item& item);

    void report(const cydaw::base::Text& text, bool error = false);
    // Bumped by each thing loaded: a list opened to pick one closes.
    [[nodiscard]] int loaded() const noexcept { return loaded_; }

private:
    [[nodiscard]] cydaw::base::Text cannot(const Item& item, const TrackRef& track) const;
    cydaw::base::Result putInstrument(const Item& item, TrackRef track, bool fresh);
    cydaw::base::Result putEffect(const Item& item, const TrackRef& track, const Place& place);

    Studio& studio_;
    UiState& state_;
    LibraryCatalog& catalog_;
    std::optional<Place> target_;
    std::uint64_t targetSerial_ {};
    int loaded_ {};
};

} // namespace cydaw::v2
