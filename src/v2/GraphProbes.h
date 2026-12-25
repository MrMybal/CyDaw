#pragma once

#include "DeviceSignals.h"
#include "Studio.h"

#include <imgui.h>

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

// What goes through a graph's sockets while it plays: a sound's level and
// wave, a value and how it moved, the last notes. Each frame says which
// sockets are looked at; what is not looked at any more is let go, in the
// engine too. Nothing here waits for the sound, nor makes it wait.

namespace cydaw::v2 {

class GraphProbes final {
public:
    struct Socket {
        std::uint64_t node {};
        std::uint64_t port {};
        bool input {};
        auto operator<=>(const Socket&) const = default;
    };
    // Where the graph shown is played: the graph the engine has (none: not
    // now), and the cards opened from it down to the one shown.
    struct Place {
        const GraphSlot* root {};
        const GraphSlot* shown {};
        std::vector<std::uint64_t> path;
        // A track's modulation: values, known by their card.
        bool values {};
    };
    static constexpr int historyLength = 240;
    struct Note {
        std::uint32_t at {};
        std::uint8_t status {};
        std::uint8_t data1 {};
        std::uint8_t data2 {};
        double seen {};
    };
    struct Reading {
        enum class State {
            live,       // its signal, now
            still,      // it is there and nothing moves
            inVoices,   // made anew in each note: no single signal to show
            unplugged,  // an input nothing comes to
            notPlayed,  // the graph is not played now
            unmeasured  // the engine keeps no value of that output
        };
        State state { State::notPlayed };
        int kind {};
        float leftDb { -120.0f };
        float rightDb { -120.0f };
        int channels {};
        std::array<float, 256> wave {};
        int waveCount {};
        float value {};
        bool hasValue {};
        std::array<float, historyLength> history {}; // oldest first from `write`
        int historyCount {};
        int write {};
        std::vector<Note> notes; // the oldest first
    };

    // The sockets looked at this frame, before the signals are updated.
    void look(const Place& place, const std::vector<Socket>& sockets, DeviceSignals& signals);
    // What they give, after.
    void read(const DeviceSignals& signals);
    [[nodiscard]] const Reading* reading(const Socket& socket) const;
    // What was read last of a socket of that graph, wherever it is shown;
    // none once it is no longer looked at.
    [[nodiscard]] static const Reading* latest(const GraphSlot& shown, const Socket& socket);
    [[nodiscard]] std::size_t watched() const noexcept { return watched_.size(); }

    // A reading in a rectangle; its height for a font size.
    [[nodiscard]] static ImVec2 size(int kind, float fontSize);
    static void draw(ImDrawList* list, const Reading& reading, ImVec2 min, ImVec2 max, ImU32 colour);
    // "C4", "Bend +0.25", "CC 74  52".
    [[nodiscard]] static std::string noteText(const Note& note);

private:
    struct Watched {
        app::GraphDocument::EditorSignal signal;
        std::vector<app::NativeDspRuntime::TapRequest> taps;
        std::vector<std::uint64_t> values;
        int stage { -1 };
        std::uint64_t sequence {};
        double fresh { -10.0 };
        double sampled {};
        Reading reading;
    };
    void resolve(const Socket& socket, Watched& watched);

    Place place_;
    std::map<Socket, Watched> watched_;
    std::map<std::uint64_t, std::uint64_t> engine_; // the root's nodes, by key
    std::uint64_t shape_ {};
    std::uint64_t sound_ {};
    double settled_ {};
    std::uint64_t notesRead_ {};
    bool notesBegun_ {};
};

} // namespace cydaw::v2
