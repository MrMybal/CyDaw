#pragma once

#include "GraphLayout.h"
#include "StudioTypes.h"

#include <imgui.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cydaw::v2 {

// A graph as its editor draws it, kept from one frame to the next. The cards,
// what they show and the cables are copied again only when the graph says it
// changed; each frame then only puts them where the view is. A graph of
// hundreds of cards costs what is on the screen, not what it holds.
class GraphScene final {
public:
    using EditorNode = app::GraphDocument::EditorNode;
    using EditorPort = app::GraphDocument::EditorPort;
    using EditorConnection = app::GraphDocument::EditorConnection;
    using EditorComment = app::GraphDocument::EditorComment;

    struct Socket {
        const EditorPort* port {};
        ImVec2 centre;         // screen
        std::string label;
        bool cabled {};
        // The number it takes while nothing sets it, written beside it: a
        // setting of its card (its index), or the socket's own (-1).
        bool field {};
        int setting { -1 };
        double value {};
        double minimum {};
        double maximum {};
    };
    struct Card {
        const EditorNode* node {};
        graph_layout::CardContent* content {}; // a display turned changes it
        ImVec2 min;            // screen
        ImVec2 max;
        float headerHeight {};
        float bodyTop {};      // under the sockets, screen
        std::vector<Socket> inputs;
        std::vector<Socket> outputs;
        ImVec2 size;           // world
        int rows {};           // of sockets
        bool visible {};       // on the canvas
        // It has inputs of sound or notes and none reaches them; it makes
        // some that goes to no output. (Of a chain, its first or last card.)
        bool nothingComes {};
        bool leadsNowhere {};
        [[nodiscard]] bool holds(const ImVec2 at) const noexcept
        {
            return at.x >= min.x && at.x <= max.x && at.y >= min.y && at.y <= max.y;
        }
    };
    struct Curve {
        ImVec2 a, c1, c2, b;
    };
    struct Wire {
        const EditorConnection* cable {};
        std::size_t from {};   // the cards it joins, their sockets
        std::size_t to {};
        std::size_t output {};
        std::size_t input {};
        // Screen: from its source through its points to its destination.
        std::vector<ImVec2> path;
        std::vector<Curve> curves;
        ImVec2 boxMin;
        ImVec2 boxMax;
        bool visible {};
        // Told by a name at each of its ends, not drawn as a line; the first
        // of those that leave its output under that name.
        [[nodiscard]] bool named() const noexcept { return cable->link.isNotEmpty(); }
        bool firstNamed {};
        [[nodiscard]] ImVec2 at(float t) const;
    };
    // What the view is: screen = canvas + (world - scroll) x scale.
    struct View {
        ImVec2 canvasMin;
        ImVec2 canvasMax;
        ImVec2 scroll;
        float scale { 1.0f };
        [[nodiscard]] ImVec2 screen(const ImVec2 world) const noexcept
        {
            return { canvasMin.x + (world.x - scroll.x) * scale, canvasMin.y + (world.y - scroll.y) * scale };
        }
    };

    // Reads the graph again if it changed. `everySocket`: the value inputs
    // nothing feeds are shown too (a control cable looks for one).
    void read(const GraphSlot& slot, bool everySocket);
    // A card's display was turned: its content is read again, whatever the
    // graph made of it.
    void refresh(const std::uint64_t card) noexcept { stale_ = card; }
    // Where everything is on the screen.
    void place(const View& view);

    [[nodiscard]] const std::vector<EditorNode>& nodes() const noexcept { return nodes_; }
    [[nodiscard]] const std::vector<EditorConnection>& cables() const noexcept { return cables_; }
    [[nodiscard]] const std::vector<EditorComment>& comments() const noexcept { return comments_; }
    [[nodiscard]] const std::vector<Card>& cards() const noexcept { return cards_; }
    [[nodiscard]] const std::vector<Wire>& wires() const noexcept { return wires_; }
    [[nodiscard]] const Card* card(std::uint64_t id) const;
    // The cable under that point, the nearest within reach.
    [[nodiscard]] const Wire* wireAt(ImVec2 point, float reach) const;
    // How far a point is from a cable, `reach` when it is further.
    [[nodiscard]] static float distance(const Wire& wire, ImVec2 point, float reach);
    // Part of a cable the point is on: 0 between its source and its first
    // point.
    [[nodiscard]] static std::size_t segmentAt(const Wire& wire, ImVec2 point);
    // A cable's curve from an output to an input.
    [[nodiscard]] static Curve curve(ImVec2 from, ImVec2 to, float scale);
    // Where those cards go to be lined up (positions as a graph keeps them);
    // nothing when there is nothing to line up. `level`: at the height that
    // makes the cable feeding each run straight.
    enum class Align { left, right, top, bottom, column, row, spreadAcross, spreadDown, level };
    [[nodiscard]] std::vector<std::pair<std::uint64_t, cydaw::base::Point<float>>>
    aligned(const std::vector<std::uint64_t>& ids, Align how) const;
    // Times the graph was read whole (a check that it is not each frame).
    [[nodiscard]] std::uint64_t reads() const noexcept { return reads_; }
    // Moves on when what that card shows changed.
    [[nodiscard]] std::uint64_t versionOf(std::uint64_t card) const;

private:
    void measure(bool everySocket);
    // Which cards the sound and the notes reach, and which lead somewhere.
    void follow();

    const GraphSlot* slot_ {};
    std::uint64_t revision_ {};
    std::uint64_t serial_ {};
    std::uint64_t positions_ {};
    int language_ { -1 };
    float scale_ { 1.0f };
    bool everySocket_ {};
    std::uint64_t stale_ {};
    std::uint64_t reads_ {};
    std::vector<EditorNode> nodes_;
    std::vector<graph_layout::CardContent> contents_;
    std::vector<std::uint64_t> versions_; // of the contents
    std::vector<EditorConnection> cables_;
    std::vector<EditorComment> comments_;
    std::vector<Card> cards_;
    std::vector<Wire> wires_;
    std::unordered_map<std::uint64_t, std::size_t> index_;
};

} // namespace cydaw::v2
