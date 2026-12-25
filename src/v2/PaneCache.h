#pragma once

#include <imgui.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

// The displays of a graph's cards as they were last drawn. A curve costs far
// more to work out than to draw: those the pointer is not on are worked out
// in turn, a little each frame, and drawn from here in between — moved with
// their card, and scaled with it while the view zooms.

namespace cydaw::v2 {

class PaneCache final {
public:
    // A new frame; `budgetMs`: how long working them out may take in it.
    void begin(double budgetMs = 1.5);
    // Whether that card's display is to be worked out now: it is looked at
    // (`near`), it was never, what it shows changed (`version`), or its turn
    // came while it moves (`alive`).
    [[nodiscard]] bool due(std::uint64_t card, std::uint64_t version, ImVec2 corner, float scale, bool near, bool alive);
    // Around the drawing of it, in that rectangle at `scale`.
    void start(ImDrawList* list);
    void keep(std::uint64_t card, ImDrawList* list, ImVec2 corner, ImVec2 end, float scale, std::uint64_t version);
    // As it was, at that corner; false when there is nothing.
    bool replay(std::uint64_t card, ImDrawList* list, ImVec2 corner, float scale);
    void clear() { panes_.clear(); }
    // Worked out this frame, and drawn from what was kept (figures).
    [[nodiscard]] int worked() const noexcept { return worked_; }
    [[nodiscard]] int replayed() const noexcept { return replayed_; }

private:
    struct Part {
        ImVec4 clip;
        ImTextureRef texture;
        std::uint32_t firstIndex {};
        std::uint32_t indexCount {};
    };
    struct Pane {
        std::vector<ImDrawVert> vertices;
        std::vector<std::uint32_t> indices;
        std::vector<Part> parts;
        ImVec2 corner {};
        float scale { 1.0f };
        bool whole {}; // nothing of it was off the canvas
        std::uint64_t version {};
        double drawn {};
        int seen {};
    };
    std::unordered_map<std::uint64_t, Pane> panes_;
    double began_ {};
    double spent_ {};
    double budget_ { 1.5 };
    double interval_ {};
    int worked_ {};
    int replayed_ {};
    int fontsSeen_ {};
    // Where the display being drawn began in its list.
    int firstVertex_ {};
    int firstIndex_ {};
    int firstCommand_ {};
    ImVec2 outerMin_ {};
    ImVec2 outerMax_ {};
    double startedAt_ {};
};

} // namespace cydaw::v2
