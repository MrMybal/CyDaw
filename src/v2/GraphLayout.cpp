#include "GraphLayout.h"
#include "GraphTidy.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

namespace cydaw::v2::graph_layout {

using EditorNode = app::GraphDocument::EditorNode;

Shape shapeOf(const EditorNode& node)
{
    if (node.boundary || node.composite)
        return Shape::card;
    if (signOf(node.typeKey) != nullptr)
        return Shape::sign;
    for (const auto* key : { "map-range", "control-math", "value-clamp", "value-constant" })
        if (node.typeKey == key)
            return Shape::small;
    return Shape::card;
}

const char* signOf(const cydaw::base::Text& typeKey)
{
    static constexpr std::pair<const char*, const char*> signs[] = {
        { "value-add", "+" },          { "value-subtract", "\xe2\x88\x92" }, { "value-multiply", "\xc3\x97" },
        { "value-divide", "\xc3\xb7" }, { "value-modulo", "%" },            { "value-power", "x\xe2\x81\xbf" },
        { "value-min", "MIN" },        { "value-max", "MAX" },            { "value-abs", "|x|" },
        { "value-negate", "\xe2\x88\x92x" }, { "value-ceil", "CEIL" },     { "value-floor", "FLOOR" },
        { "value-round", "ROUND" },    { "value-sine", "SIN" },           { "value-cosine", "COS" },
        { "value-square-root", "\xe2\x88\x9a" }, { "logic-and", "AND" },   { "logic-or", "OR" },
        { "logic-xor", "XOR" },        { "logic-not", "NOT" },            { "logic-equal", "=" },
        { "logic-greater", ">" },      { "logic-less", "<" },
    };
    for (const auto& [key, sign] : signs)
        if (typeKey == key)
            return sign;
    return nullptr;
}

int settingOf(const EditorNode& node, const app::GraphDocument::EditorPort& port)
{
    if (!port.input || port.kind != 2)
        return -1;
    for (std::size_t index = 0; index < node.parameters.size(); ++index)
        if (node.parameters[index].inputPortId == port.id)
            return static_cast<int>(index);
    // The second number of a sum, a product, a comparison.
    if (port.id == 2 && (node.typeKey.startsWith("value-") || node.typeKey.startsWith("logic-")))
        for (std::size_t index = 0; index < node.parameters.size(); ++index)
            if (node.parameters[index].binding.endsWith("value.operand"))
                return static_cast<int>(index);
    return -1;
}

bool shows(const app::GraphDocument::EditorPort& port, const Shape shape, const bool fed, const bool every)
{
    if (fed || port.exposure == 1)
        return true;
    if (port.exposure == 0)
        return false;
    return !port.input || port.kind != 2 || every || shape != Shape::card;
}

CardContent content(const EditorNode& node)
{
    CardContent result;
    result.shape = shapeOf(node);
    result.parameters.reserve(node.parameters.size());
    for (const auto& parameter : node.parameters)
        result.parameters.push_back({ parameter.binding, parameter.label, parameter.unit, parameter.minimum, parameter.maximum,
                                      parameter.value, parameter.defaultValue });
    if (result.shape != Shape::card) {
        // Their settings are numbers, beside a socket or on a row of their own.
        if (result.shape == Shape::small && !node.collapsed)
            for (auto index = 0; index < static_cast<int>(node.parameters.size()); ++index)
                if (std::ranges::none_of(node.ports, [&](const auto& port) { return port.exposure != 0 && settingOf(node, port) == index; }))
                    result.rows.push_back(index);
        return result;
    }
    if (node.boundary || node.collapsed)
        return result;
    const auto surface = visual::inferSurface(result.parameters, false, false);
    std::vector<bool> shown(result.parameters.size(), false);
    if (!surface.panes.empty()) {
        result.pane = surface.panes.front();
        for (const auto index : result.pane->parameters)
            if (index >= 0)
                shown[static_cast<std::size_t>(index)] = true;
    }
    for (auto index = 0; index < static_cast<int>(result.parameters.size()); ++index)
        if (!shown[static_cast<std::size_t>(index)])
            result.knobs.push_back(index);
    if (static_cast<int>(result.knobs.size()) > maxShownParameters) {
        result.hiddenKnobs = static_cast<int>(result.knobs.size()) - maxShownParameters;
        result.knobs.resize(maxShownParameters);
    }
    result.columns = result.pane ? 5 : 4;
    return result;
}

float width(const EditorNode& node)
{
    return node.boundary || (node.collapsed && shapeOf(node) == Shape::card) ? width(node, CardContent {}) : width(node, content(node));
}

float width(const EditorNode& node, const CardContent& card)
{
    if (node.boundary)
        return boundaryWidth;
    if (card.shape == Shape::sign)
        return signWidth;
    if (card.shape == Shape::small)
        return smallWidth;
    return !node.collapsed && card.pane ? wideCardWidth : cardWidth;
}

int defaultSocketRows(const EditorNode& node)
{
    auto inputs = 0;
    auto outputs = 0;
    const auto shape = shapeOf(node);
    for (const auto& port : node.ports)
        if (shows(port, shape, false, false))
            (port.input ? inputs : outputs)++;
    return std::max(inputs, outputs);
}

float height(const EditorNode& node)
{
    return height(node, defaultSocketRows(node));
}

float height(const EditorNode& node, const int rows)
{
    return height(node, content(node), rows);
}

float headerOf(const EditorNode& node, const CardContent& card, const int rows)
{
    return card.shape == Shape::sign ? height(node, card, rows) : card.shape == Shape::small ? smallHeader : header;
}

float socketsTop(const EditorNode&, const CardContent& card)
{
    return (card.shape == Shape::sign ? 0.0f : card.shape == Shape::small ? smallHeader : header) + 4.0f;
}

float height(const EditorNode& node, const CardContent& card, const int rows)
{
    const auto sockets = static_cast<float>(rows) * portRow;
    if (card.shape == Shape::sign)
        return std::max(28.0f, sockets + 8.0f);
    if (node.collapsed)
        return (card.shape == Shape::small ? smallHeader : header) + 4.0f;
    if (card.shape == Shape::small)
        return smallHeader + sockets + static_cast<float>(card.rows.size()) * portRow + 9.0f;
    const auto knobRows = (static_cast<int>(card.knobs.size()) + card.columns - 1) / card.columns;
    return header + (rows > 0 ? sockets + 8.0f : 0.0f) + (card.pane ? paneHeight + 8.0f : 0.0f) + knobRows * knobCellH + 8.0f;
}

bool arrange(app::GraphDocument& graph, const std::vector<std::uint64_t>& only)
{
    using Point = cydaw::base::Point<float>;
    const auto nodes = graph.editorNodes();
    const auto cables = graph.editorConnections();
    const auto comments = graph.editorComments();
    std::set<std::pair<std::uint64_t, std::uint64_t>> fed; // both ways: a card's ids are its own
    for (const auto& cable : cables) {
        fed.insert({ cable.destination, cable.destinationPort });
        fed.insert({ cable.source, cable.sourcePort });
    }
    const std::set<std::uint64_t> picked(only.begin(), only.end());
    std::vector<graph_tidy::Box> boxes;
    std::vector<graph_tidy::Line> lines;
    std::map<std::pair<std::uint64_t, std::uint64_t>, float> heights; // of the sockets
    auto low = Point(1.0e9f, 1.0e9f);
    for (const auto& node : nodes) {
        if (!picked.empty() && !picked.contains(node.id))
            continue;
        const auto card = content(node);
        auto inputs = 0;
        auto outputs = 0;
        for (const auto& port : node.ports) {
            if (!shows(port, card.shape, fed.contains({ node.id, port.id }), false))
                continue;
            auto& row = port.input ? inputs : outputs;
            heights[{ node.id, port.id }] = node.collapsed && card.shape == Shape::card
                                                ? header * 0.5f + static_cast<float>(row) * 3.0f
                                                : socketsTop(node, card) + (static_cast<float>(row) + 0.5f) * portRow;
            ++row;
        }
        if (card.shape == Shape::sign) // in the middle of their side
            for (const auto& port : node.ports)
                if (const auto at = heights.find({ node.id, port.id }); at != heights.end())
                    at->second += (height(node, card, std::max(inputs, outputs)) - static_cast<float>(port.input ? inputs : outputs) * portRow)
                                      * 0.5f
                                  - socketsTop(node, card);
        const auto gives = std::ranges::any_of(node.ports, [](const auto& port) { return !port.input; });
        const auto x = node.position.x * worldX;
        const auto y = node.position.y * worldY;
        boxes.push_back({ node.id, width(node, card), height(node, card, std::max(inputs, outputs)),
                          !node.boundary ? graph_tidy::Box::Side::none
                          : gives        ? graph_tidy::Box::Side::first
                                         : graph_tidy::Box::Side::last,
                          x, y });
        low = { std::min(low.x, x), std::min(low.y, y) };
    }
    if (boxes.empty())
        return false;
    if (picked.empty())
        low = { 40.0f, 40.0f };
    for (const auto& cable : cables) {
        const auto from = heights.find({ cable.source, cable.sourcePort });
        const auto to = heights.find({ cable.destination, cable.destinationPort });
        if (from != heights.end() && to != heights.end())
            lines.push_back({ cable.source, cable.destination, from->second, to->second, cable.kind < 2 && cable.link.isEmpty() });
    }
    std::vector<std::pair<std::uint64_t, Point>> positions;
    std::map<std::uint64_t, std::pair<Point, Point>> placed; // corners, world
    for (std::size_t at = 0; auto& place : graph_tidy::tidy(boxes, lines)) {
        const Point corner(low.x + place.x, low.y + place.y);
        placed[place.id] = { corner, { corner.x + boxes[at].width, corner.y + boxes[at].height } };
        if (std::abs(corner.x - boxes[at].x) > 0.5f || std::abs(corner.y - boxes[at].y) > 0.5f)
            positions.push_back({ place.id, { corner.x / worldX, corner.y / worldY } });
        ++at;
    }
    if (positions.empty())
        return false;
    // One step, through the application's own undo: the cards, the cables led
    // through points straight again, each comment round what it held.
    const app::GraphDocument::EditorGroup one(graph);
    graph.editorMoveNodes(positions, true);
    for (const auto& cable : cables)
        if (!cable.points.empty() && placed.contains(cable.source) && placed.contains(cable.destination))
            (void) graph.editorSetCablePoints(cable, {}, true);
    for (const auto& comment : comments) {
        const auto left = comment.position.x * worldX;
        const auto top = comment.position.y * worldY;
        const auto right = left + comment.size.x * worldX;
        const auto bottom = top + comment.size.y * worldY;
        auto held = 0;
        auto all = true;
        auto min = Point(1.0e9f, 1.0e9f);
        auto max = Point(-1.0e9f, -1.0e9f);
        for (const auto& node : nodes) {
            const auto card = content(node);
            const auto x = node.position.x * worldX;
            const auto y = node.position.y * worldY;
            if (x < left || y < top || x + width(node, card) > right || y + height(node, card, 0) > bottom)
                continue;
            ++held;
            const auto now = placed.find(node.id);
            all = all && now != placed.end();
            if (now != placed.end()) {
                min = { std::min(min.x, now->second.first.x), std::min(min.y, now->second.first.y) };
                max = { std::max(max.x, now->second.second.x), std::max(max.y, now->second.second.y) };
            }
        }
        if (held > 0 && all)
            (void) graph.editorSetComment(comment.id, comment.title, { (min.x - 20.0f) / worldX, (min.y - 44.0f) / worldY },
                                          { (max.x - min.x + 40.0f) / worldX, (max.y - min.y + 64.0f) / worldY }, true);
    }
    return true;
}

} // namespace cydaw::v2::graph_layout
