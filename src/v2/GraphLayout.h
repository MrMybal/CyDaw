#pragma once

#include "DeviceVisuals.h"
#include "GraphDocument.h"

#include <optional>
#include <vector>

// The geometry of a card in the v2 graph editor, in world units, and the
// arrangement by signal flow both the editor and the session use.

namespace cydaw::v2::graph_layout {

// A stored position is a fraction of the v1 canvas; these are its world size.
inline constexpr float worldX = 1'080.0f;
inline constexpr float worldY = 620.0f;
inline constexpr float cardWidth = 212.0f;
// A card with a display (a filter's curve, an envelope) is wider.
inline constexpr float wideCardWidth = 262.0f;
inline constexpr float boundaryWidth = 132.0f;
inline constexpr float header = 30.0f;
inline constexpr float portRow = 18.0f;
inline constexpr float paneHeight = 96.0f;
inline constexpr float knobCellW = 50.0f;
inline constexpr float knobCellH = 56.0f;
inline constexpr int maxShownParameters = 12;

// How a card is drawn: whole; small, its settings written as numbers (a
// range, a constant); or as the sign of what it works out (a sum, an "and").
enum class Shape { card, small, sign };
[[nodiscard]] Shape shapeOf(const app::GraphDocument::EditorNode& node);
// The sign, UTF-8; null when there is none.
[[nodiscard]] const char* signOf(const cydaw::base::Text& typeKey);
inline constexpr float signWidth = 104.0f;
inline constexpr float smallWidth = 176.0f;
inline constexpr float smallHeader = 23.0f;

// What a card shows under its sockets: one display, when its parameters
// make one (the device panel's library decides), then the rest as knobs.
struct CardContent {
    Shape shape {};
    // A small card's settings that are not a socket's: a row each.
    std::vector<int> rows;
    std::vector<visual::Param> parameters;
    std::optional<visual::Pane> pane;
    std::vector<int> knobs;
    int hiddenKnobs {};
    int columns { 4 };
};
[[nodiscard]] CardContent content(const app::GraphDocument::EditorNode& node);

[[nodiscard]] float width(const app::GraphDocument::EditorNode& node);
// With every socket but the unconnected value inputs, which show only when
// wanted (a selected card, a control cable being drawn).
[[nodiscard]] float height(const app::GraphDocument::EditorNode& node);
// With this many rows of sockets.
[[nodiscard]] float height(const app::GraphDocument::EditorNode& node, int socketRows);
// The same with what it shows already worked out (content()).
[[nodiscard]] float width(const app::GraphDocument::EditorNode& node, const CardContent& content);
[[nodiscard]] float height(const app::GraphDocument::EditorNode& node, const CardContent& content, int socketRows);
// Its header (the whole of a sign).
[[nodiscard]] float headerOf(const app::GraphDocument::EditorNode& node, const CardContent& content, int socketRows);
// From its top to its first row of sockets.
[[nodiscard]] float socketsTop(const app::GraphDocument::EditorNode& node, const CardContent& content);
// Whether a card shows that socket: one nothing feeds stays out of the way
// when it is a value's, except on small cards, where it takes a number.
// `every`: a control cable looks for one.
[[nodiscard]] bool shows(const app::GraphDocument::EditorPort& port, Shape shape, bool fed, bool every);
// The setting (its index) that is the value of that input; -1: none.
[[nodiscard]] int settingOf(const app::GraphDocument::EditorNode& node, const app::GraphDocument::EditorPort& port);

// Columns by signal flow (graph_tidy): inputs on the left, outputs on the
// right, each card one column after what feeds it; a modulator sits just
// before what it modulates. Comments go round what they held. Those cards
// alone when some are given, where they are. Records one undo step; false
// when nothing had to move.
bool arrange(app::GraphDocument& graph, const std::vector<std::uint64_t>& only = {});

} // namespace cydaw::v2::graph_layout
