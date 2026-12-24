#include <cydaw/base/Text.h>
#pragma once

#include "LibraryCatalog.h"

#include <memory>
#include <string>

// What the library shows, heard before it is loaded: an instrument, one of
// its presets, a sound model plays a short phrase; an effect or its preset
// works on a test sound. All on a chain of its own (Studio::openAudition) and
// the engine's audition, beside the tracks: the project, its undo and the
// transport are left alone. Nothing is downloaded or made by listening: what
// lacks its sounds says so.

namespace cydaw::v2 {

class Studio;

class LibraryAudition final {
public:
    using Item = LibraryCatalog::Item;
    // What an instrument plays, what an effect works on.
    enum class Phrase { phrase, note, chord };
    enum class Material { automatic, drums, chords, lastSound };
    enum class State { idle, loading, playing, failed };

    explicit LibraryAudition(Studio& studio);
    ~LibraryAudition();

    // Whether it can be heard, and why not when it cannot.
    [[nodiscard]] static bool audible(const Item& item);
    [[nodiscard]] static cydaw::base::Text silence(const Item& item);

    void play(const Item& item);
    void stop();
    // Each frame: starts what was asked once the last one has faded and its
    // samples are read, lets go of it a while after its end.
    void tick();

    [[nodiscard]] State state() const noexcept { return state_; }
    [[nodiscard]] const std::string& id() const noexcept { return id_; }
    [[nodiscard]] const cydaw::base::Text& error() const noexcept { return error_; }
    [[nodiscard]] float progress() const;
    // Its level now, and the loudest it has been.
    [[nodiscard]] float peak() const noexcept { return peak_; }
    [[nodiscard]] float loudest() const noexcept { return loudest_; }
    // How long putting the last one together took.
    [[nodiscard]] double buildMs() const noexcept { return buildMs_; }

    [[nodiscard]] Phrase phrase() const noexcept { return phrase_; }
    void setPhrase(Phrase phrase);
    [[nodiscard]] Material material() const noexcept { return material_; }
    void setMaterial(Material material);
    // The last sound listened to in the library (a voice, a loop): what an
    // effect can be tried on.
    void setLastSound(const cydaw::base::Text& path) { lastSound_ = path; }
    [[nodiscard]] const cydaw::base::Text& lastSound() const noexcept { return lastSound_; }

private:
    struct Built;
    [[nodiscard]] std::unique_ptr<Built> build(const Item& item, cydaw::base::Text& error);
    void fail(const cydaw::base::Text& error);

    Studio& studio_;
    State state_ { State::idle };
    std::string id_;
    cydaw::base::Text error_;
    std::unique_ptr<Built> next_;
    Phrase phrase_ { Phrase::phrase };
    Material material_ { Material::automatic };
    cydaw::base::Text lastSound_;
    double askedAt_ {};
    double endedAt_ {};
    double buildMs_ {};
    float peak_ {};
    float loudest_ {};
    bool held_ {}; // the engine still holds the last one
};

} // namespace cydaw::v2
