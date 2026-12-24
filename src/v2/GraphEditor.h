#include <cydaw/base/Utilities.h>
#include <cydaw/base/Text.h>
#pragma once

#include "FrameCost.h"
#include "GraphScene.h"
#include "Studio.h"
#include "UiState.h"

#include <imgui.h>

#include <array>
#include <map>
#include <optional>
#include <set>
#include <vector>

// The node graph of the selected track, edited directly.
//
// Cards show their sockets and their parameters as knobs; cables are curves
// in the colour of what they carry, brighter the louder it is. A cable
// dropped on empty canvas opens the node search with only the nodes that
// accept it, and the chosen node is connected on arrival. Tab (or a double
// click) searches nodes at the pointer; the wheel zooms around it, the middle
// button pans, F frames, A arranges by signal flow; the rest is in the
// toolbar's list of gestures. Each gesture is one edit: one step to undo, one
// change of the sound.
//
// What is drawn comes from a GraphScene, read again only when the graph
// changed (GraphEditor.cpp draws it, GraphGestures.cpp is what the hand does).

namespace cydaw::v2 {

class ImGuiHost;
class DeviceSignals;

class GraphEditor final {
public:
    // track: the selected track's graph. workshop: the device the workshop
    // edits, the devices inside it opened in place.
    enum class Mode { track, workshop };
    GraphEditor(Studio& studio, UiState& state, ImGuiHost& host, DeviceSignals& signals, Mode mode = Mode::track);
    void draw();
    // What its frames cost, in either mode.
    [[nodiscard]] static FrameCost& cost() noexcept;
    void drawDetails();
    void drawPorts();
    void drawPrograms();
    // A card of that type: in the middle of the view (the palette's click),
    // a little aside from the last one so they do not pile up.
    void addNode(const cydaw::base::Text& typeKey);
    // What a palette drags onto the canvas: the node type's key.
    static constexpr const char* nodeTypePayload = "CYDAW_NODE_TYPE";

private:
    using EditorNode = app::GraphDocument::EditorNode;
    using EditorPort = app::GraphDocument::EditorPort;
    using EditorConnection = app::GraphDocument::EditorConnection;
    using EditorNodeType = app::GraphDocument::EditorNodeType;

    struct View {
        ImVec2 scroll {};      // world position at the canvas origin
        float zoom { 1.0f };
        // The zoom the wheel asked for, reached over a few frames around the
        // point it was turned at; 0 once there.
        float zoomTarget {};
        ImVec2 zoomAnchor {};  // screen
        ImVec2 zoomWorld {};
        // The whole graph shown, however small.
        bool whole {};
        bool framed {};
        // Until the person zooms or pans, the view follows the panel's size.
        bool touched {};
        ImVec2 framedSize {};
        // A layout from CyDAW 1 too loose to read is arranged once.
        bool tidied {};
    };
    using Card = GraphScene::Card;
    using EditorComment = app::GraphDocument::EditorComment;
    struct SocketRef {
        std::uint64_t node {};
        std::uint64_t port {};
        bool operator==(const SocketRef&) const = default;
    };
    // A cable in hand: the end that stays, and what the other one looks for.
    struct PendingWire {
        std::uint64_t node {};
        std::uint64_t port {};
        bool fromOutput { true };
        int kind {};
        // Picked up by one of its ends: that cable, cut only once dropped.
        std::optional<EditorConnection> taken;
        // Every cable of a socket together (Ctrl): that socket.
        std::optional<SocketRef> all;
    };
    using Align = GraphScene::Align;

    [[nodiscard]] bool inWorkshop() const noexcept { return mode_ == Mode::workshop; }
    // The selected track's graph shown: its sound, or its modulation (the
    // value graph that moves its parameters; audio tracks).
    [[nodiscard]] GraphSlot* trackSlot(const TrackRef& track);
    bool showingModulation_ {};
    // The workshop's device as the simulator plays it: its cards' displays
    // and knobs come alive (not the devices opened inside it).
    [[nodiscard]] bool simulatedHere(const GraphSlot& slot);
    bool simulated_ {};
    [[nodiscard]] Panel panel() const noexcept { return inWorkshop() ? Panel::workshop : Panel::graph; }
    void drawToolbar(GraphSlot& slot, const std::optional<TrackRef>& track);
    void drawCanvas(GraphSlot& slot, const std::optional<TrackRef>& track);
    // The view moved by the wheel, the hand, or something held at its edge.
    void moveView(bool canvasActive);
    void drawNode(app::GraphDocument& graph, const Card& layout, ImDrawList* list);
    void drawHeard(const Card& card, ImDrawList* list);
    void drawSockets(app::GraphDocument& graph, const Card& card, ImDrawList* list);
    // Whether the cable in hand goes to that socket (2: through a converter).
    [[nodiscard]] int wireFits(const Card& card, const EditorPort& port) const;
    // How near a socket the pointer takes it.
    [[nodiscard]] float socketReach() const;
    void findWireTarget(app::GraphDocument& graph);
    void drawHeldWire(app::GraphDocument& graph, ImDrawList* list);
    void dropWire(app::GraphDocument& graph, const PendingWire& wire, const std::optional<SocketRef>& on);
    void canvasClicks(app::GraphDocument& graph, ImDrawList* list, bool canvasHovered);
    // The devices menu: the cards picked made one device, My devices, the
    // workshop.
    void newDeviceMenu(GraphSlot& slot, const std::optional<TrackRef>& track);
    // The device's inputs and outputs: audio (mono, stereo, up to 8),
    // MIDI, control values. Each is a card at the edge of the graph and a
    // socket on the device's card outside.
    void ioMenu(GraphSlot& slot);
    void addBoundary(GraphSlot& slot, const cydaw::base::Text& typeKey, bool input);
    // A cable's menu (right click on it): a control cable onto a knob sets
    // it or modulates it around its value, by a depth; any cable goes.
    void cableMenu(GraphSlot& slot);
    void groupSelection(GraphSlot& slot);
    void drawWires(app::GraphDocument& graph, ImDrawList* list);
    void drawCablePoints(app::GraphDocument& graph, const GraphScene::Wire& wire, ImU32 colour, ImDrawList* list);
    void drawComments(app::GraphDocument& graph, ImDrawList* list);
    void drawMinimap(ImDrawList* list);
    void gestureList();
    void commentMenu(GraphSlot& slot);
    void searchPopup(GraphSlot& slot, const std::optional<TrackRef>& track);
    void nodeContextMenu(GraphSlot& slot);
    void valueActions(app::GraphDocument& graph, const EditorNode& node,
                      const app::GraphDocument::EditorParameter& parameter);
    void promoteValue(app::GraphDocument& graph, std::uint64_t node, std::uint64_t port,
                      const cydaw::base::Text& binding, bool input);
    void handleKeys(GraphSlot& slot);
    // Returns the zoom that fits; `whole` takes it even when the cards are
    // too small to be read.
    float frameAll(bool selectionOnly, bool whole = false);
    void openSearch(ImVec2 screenPosition, std::optional<PendingWire> wire);
    // Something could not be done: said in the toolbar.
    void refuse(const cydaw::base::Text& why);
    // The graph as it is now, for this frame.
    void readScene(const GraphSlot& slot);

    // What the hand does (GraphGestures.cpp).
    void beginMove(const app::GraphDocument& graph);
    void moveHeld(app::GraphDocument& graph);
    // The cards, comments and points moved are let go: one step, with the
    // cable the card was dropped on.
    void endMove(app::GraphDocument& graph);
    void align(app::GraphDocument& graph, Align how);
    void alignMenu(app::GraphDocument& graph);
    void arrangeCards(GraphSlot& slot);
    void copySelection(const app::GraphDocument& graph);
    void paste(app::GraphDocument& graph);
    void commentSelection(app::GraphDocument& graph);
    void removeSelection(app::GraphDocument& graph, bool keepCables);
    void bypassSelection(app::GraphDocument& graph);
    void startRename(const EditorNode& node);
    void listen(GraphSlot& slot, std::uint64_t node);
    void insertOnCable(app::GraphDocument& graph, const cydaw::base::Text& typeKey, const EditorConnection& cable, ImVec2 world);
    [[nodiscard]] ImVec2 snapped(ImVec2 world) const;
    // The cards wholly inside a comment.
    [[nodiscard]] std::vector<std::uint64_t> cardsIn(const EditorComment& comment) const;

    [[nodiscard]] ImVec2 worldToScreen(ImVec2 world) const;
    [[nodiscard]] ImVec2 screenToWorld(ImVec2 screen) const;
    [[nodiscard]] float scale() const;
    [[nodiscard]] static ImVec2 fractionToWorld(cydaw::base::Point<float> fraction);
    [[nodiscard]] static cydaw::base::Point<float> worldToFraction(ImVec2 world);
    [[nodiscard]] static ImU32 kindColour(int kind);

    Studio& studio_;
    UiState& state_;
    ImGuiHost& host_;
    DeviceSignals& signals_;

    std::map<const void*, View> views_;
    View* view_ {};
    ImVec2 canvasMin_ {};
    ImVec2 canvasMax_ {};
    const void* currentGraph_ {};

    GraphScene scene_;
    // The cards of this frame, from the one under all to the one on top.
    std::vector<const Card*> stack_;
    std::set<std::uint64_t> selection_;
    std::set<std::uint64_t> pickedComments_;
    std::optional<EditorConnection> selectedWire_;
    // Under the pointer, this frame.
    const GraphScene::Wire* hoveredWire_ {};
    std::optional<PendingWire> wire_;
    // The socket that would take the cable in hand, and what it says of it.
    std::optional<SocketRef> wireTarget_;
    cydaw::base::Text wireProblem_;
    bool wireConverted_ {};
    std::uint64_t wireAsked_ {};
    bool movingNodes_ {};
    // Something moved since it was taken.
    bool moved_ {};
    std::map<std::uint64_t, ImVec2> moveOrigins_;     // world
    std::map<std::uint64_t, ImVec2> commentOrigins_;
    ImVec2 moveStart_ {};                             // world, under the pointer
    // The kinds of cable the card in hand would go on.
    std::array<bool, 4> spliceKinds_ {};
    // A comment held by its header, or by an edge (1 right, 2 bottom, 3 both).
    std::optional<std::uint64_t> heldComment_;
    int heldEdges_ {};
    ImVec2 heldSize_ {};
    // A cable held: one of its points, or itself, about to be bent.
    struct HeldPoint {
        EditorConnection cable;
        std::size_t index {};
        bool made {};
    };
    std::optional<HeldPoint> heldPoint_;
    ImVec2 bendStart_ {};
    bool boxSelecting_ {};
    std::set<std::uint64_t> boxBefore_;
    // The view held by the hand: a drag begun on the empty canvas.
    bool grabbing_ {};
    ImVec2 boxStart_ {};                              // world
    bool panning_ {};
    // Where cables put knobs now, once a frame.
    std::map<cydaw::base::Text, float> modulated_;
    // The levels shown are this graph's.
    bool levels_ {};

    // Node search.
    bool openSearch_ {};
    ImVec2 searchScreen_ {};
    ImVec2 searchWorld_ {};
    std::optional<PendingWire> searchWire_;
    // The cable the node chosen goes on.
    std::optional<EditorConnection> searchCable_;
    // The nodes to choose from, read when the search opens.
    std::vector<EditorNodeType> searchTypes_;
    char searchText_[96] {};
    int searchHighlight_ {};
    bool focusSearch_ {};

    // Renaming a card.
    std::optional<std::uint64_t> renaming_;
    char renameBuffer_[96] {};
    bool focusRename_ {};
    std::optional<std::uint64_t> renamingComment_;
    std::optional<std::uint64_t> contextComment_;

    std::optional<std::uint64_t> contextNode_;
    ImGuiID nodeMenuId_ {};
    ImGuiID searchMenuId_ {};
    bool showMinimap_ { true };
    bool showDetails_ { true };
    char detailName_[128] {};
    char detailDescription_[2048] {};
    char detailFilter_[128] {};
    std::map<std::pair<std::uint64_t,std::uint64_t>,std::array<char,128>> detailPortCategories_;
    char boundaryName_[128] {};
    char boundaryCategory_[128] {};
    int boundaryKind_ {};
    int boundaryDirection_ {};
    int boundaryChannels_ { 2 };
    // The cable a card in hand (or a node from the palette) would go on.
    std::optional<EditorConnection> spliceTarget_;
    void findSpliceTarget();
    bool knobHovered_ {};
    const void* programGraph_ {};
    cydaw::base::Text program_;
    int renamingProgram_ { -1 };
    std::vector<char> programName_ = std::vector<char>(128, 0);
    std::vector<char> programRename_ = std::vector<char>(128, 0);
    cydaw::base::Text lastError_;
    double lastErrorTime_ {};
    Mode mode_;
    int addedInPlace_ {};
    // The cards just added, for the next to find room beside them (screen).
    std::vector<std::pair<ImVec2, ImVec2>> addedRects_;
    // A device made of a graph to open, once this frame is drawn.
    std::optional<std::uint64_t> pendingEnter_;
    // Levels to go back out of in the workshop, once this frame is drawn:
    // leaving frees the graph the frame is still drawing.
    std::size_t pendingLeave_ {};
    ImGuiID deviceMenuId_ {};
    ImGuiID ioMenuId_ {};
    ImGuiID cableMenuId_ {};
    ImGuiID commentMenuId_ {};
    // A menu asked for from inside the canvas, opened from the panel itself
    // once the canvas is drawn: opened from the canvas's own window it was
    // closed straight away.
    ImGuiID pendingPopup_ {};
    std::optional<EditorConnection> cableMenuWire_;
    float cableAmount_ { 0.5f };
};

} // namespace cydaw::v2
