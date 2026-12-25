#include "GraphEditor.h"

#include "GraphLayout.h"
#include "Icons.h"
#include "ImGuiHost.h"
#include "Theme.h"
#include "Widgets.h"

#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

// What makes a graph read at a glance: a colour for each family of cards, a
// mark for each kind of socket, sums and comparisons as signs, a number where
// nothing sets one, cables told by a name rather than drawn, and the signals
// that go through them.

namespace cydaw::v2 {

using ui::dp;
using ui::L;

namespace {

std::string numberText(const double value, const cydaw::base::Text& unit)
{
    char text[40] {};
    const auto size = std::abs(value);
    std::snprintf(text, sizeof(text), size >= 1000.0 ? "%.0f" : size >= 100.0 ? "%.1f" : "%.3g", value);
    auto out = std::string(text);
    if (unit.isNotEmpty())
        out += " " + unit.toStdString();
    return out;
}

} // namespace

ImU32 GraphEditor::familyColour(const EditorNode& node)
{
    const auto& p = theme::palette();
    if (app::GraphDocument::isFunctionKey(node.typeKey))
        return IM_COL32(0x4f, 0x8d, 0xff, 0xff);
    const auto& family = node.categoryKey;
    const auto is = [&family](const char* name) { return family.endsWith(name); };
    if (is(".generators") || is(".instruments"))
        return IM_COL32(0x3f, 0xa9, 0x6b, 0xff);
    if (is(".effects"))
        return IM_COL32(0xe0, 0x70, 0x3a, 0xff);
    if (is(".filters"))
        return IM_COL32(0x2f, 0xa8, 0xb8, 0xff);
    if (is(".dynamics"))
        return IM_COL32(0xd6, 0x4f, 0x6a, 0xff);
    if (is(".modulators"))
        return IM_COL32(0xa5, 0x65, 0xe0, 0xff);
    if (is(".math"))
        return IM_COL32(0x8f, 0xb0, 0x4a, 0xff);
    if (is(".logic"))
        return IM_COL32(0xb0, 0x9a, 0x3c, 0xff);
    if (is(".midi"))
        return p.midi;
    if (is(".transport"))
        return kindColour(3);
    if (is(".utilities") || is(".analyzers") || is(".io"))
        return IM_COL32(0x8a, 0x93, 0xa3, 0xff);
    // A device made of a graph, a container: its own.
    return IM_COL32(node.colour.getRed(), node.colour.getGreen(), node.colour.getBlue(), node.colour.getAlpha());
}

void GraphEditor::drawPin(ImDrawList* const list, const EditorPort& port, const ImVec2 centre, const float radius, const ImU32 colour, const bool full,
                          const float thickness)
{
    const auto inside = full ? colour : theme::palette().bg0;
    switch (port.kind) {
        case 1: {
            const auto r = radius * 1.22f;
            const ImVec2 points[] { { centre.x, centre.y - r }, { centre.x + r, centre.y }, { centre.x, centre.y + r }, { centre.x - r, centre.y } };
            list->AddConvexPolyFilled(points, 4, inside);
            list->AddPolyline(points, 4, colour, thickness, ImDrawFlags_Closed);
            break;
        }
        case 2: {
            const auto r = radius * 1.15f;
            const ImVec2 points[] { { centre.x - r * 0.75f, centre.y - r }, { centre.x + r * 1.1f, centre.y }, { centre.x - r * 0.75f, centre.y + r } };
            list->AddConvexPolyFilled(points, 3, inside);
            list->AddPolyline(points, 3, colour, thickness, ImDrawFlags_Closed);
            break;
        }
        case 3: {
            const auto r = radius * 0.92f;
            list->AddRectFilled({ centre.x - r, centre.y - r }, { centre.x + r, centre.y + r }, inside, r * 0.25f);
            list->AddRect({ centre.x - r, centre.y - r }, { centre.x + r, centre.y + r }, colour, r * 0.25f, thickness);
            break;
        }
        default:
            list->AddCircleFilled(centre, radius, inside, 16);
            list->AddCircle(centre, radius, colour, 16, thickness);
            // More than one channel: a ring.
            if (port.channels > 1)
                list->AddCircleFilled(centre, radius * 0.38f, full ? theme::palette().bg0 : colour, 10);
            break;
    }
}

// ---- Small cards --------------------------------------------------------------------------------

bool GraphEditor::numberField(const char* const id, const ImVec2 min, const ImVec2 max, double& value, const double minimum, const double maximum,
                              const cydaw::base::Text& unit, const ImU32 colour, ImDrawList* const list)
{
    const auto& p = theme::palette();
    ImGui::PushID(id);
    ImGui::SetCursorScreenPos(min);
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##number", ImVec2(std::max(1.0f, max.x - min.x), std::max(1.0f, max.y - min.y)));
    const auto item = ImGui::GetItemID();
    const auto hovered = ImGui::IsItemHovered();
    const auto active = ImGui::IsItemActive();
    auto changed = false;
    if (hovered || active) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        knobHovered_ = true;
    }
    if (active) {
        // The whole course over some three hundred points; with no end to it,
        // by hundredths, more for a large number.
        const auto by = ui::heldMovement(item);
        const auto open = maximum - minimum > 1.0e5;
        const auto step = open ? std::max(0.01, std::abs(value) * 0.01) : (maximum - minimum) / 300.0;
        if (const auto moved = static_cast<double>(by.x - by.y) * step * ui::valueSpeed(); moved != 0.0) {
            value = std::clamp(value + moved, minimum, maximum);
            changed = true;
        }
    }
    if (hovered && !active && !ui::valueEntryOpen())
        ImGui::SetTooltip("%s", L("Glisser : changer. Cliquer : l'écrire", "Drag: change it. Click: type it"));
    const auto clicked = ImGui::IsItemDeactivated() && ImGui::GetIO().MouseDragMaxDistanceSqr[0] < 9.0f;
    const auto rounding = (max.y - min.y) * 0.3f;
    list->AddRectFilled(min, max, hovered || active ? p.bg4 : p.bg0, rounding);
    list->AddRect(min, max, active ? colour : theme::alpha(p.lineStrong, 0.9f), rounding, 1.0f);
    const auto text = numberText(value, unit);
    const auto extent = ImGui::CalcTextSize(text.c_str());
    const auto room = max.x - min.x - rounding;
    const ImVec2 at(min.x + std::max(rounding * 0.5f, (max.x - min.x - extent.x) * 0.5f), (min.y + max.y - extent.y) * 0.5f);
    if (extent.x <= room)
        list->AddText(at, p.text, text.c_str());
    else
        ui::clippedText(list, at, room, p.text, text.c_str());
    if (ui::valueEntry(item, min, max, value, minimum, maximum, clicked))
        changed = true;
    ImGui::PopID();
    return changed;
}

void GraphEditor::drawSocketValue(app::GraphDocument& graph, const Card& card, const GraphScene::Socket& socket, ImDrawList* const list)
{
    const auto s = scale();
    if (!socket.field || s < 0.5f)
        return;
    const auto& node = *card.node;
    const auto sign = card.content->shape == graph_layout::Shape::sign;
    ImGui::PushFont(nullptr, ui::currentFontBase() * std::clamp(view_->zoom, 0.6f, 1.4f) * 0.8f);
    // Beside the mark on a sign, after the name elsewhere.
    const auto left = socket.centre.x + (sign ? 8.0f * s : 10.0f * s + ImGui::CalcTextSize(socket.label.c_str()).x + 4.0f * s);
    const auto right = std::min(left + 46.0f * s, card.max.x - 8.0f * s);
    const auto half = graph_layout::portRow * 0.43f * s;
    if (right - left > 20.0f * s) {
        auto value = socket.value;
        const auto* setting = socket.setting >= 0 ? &node.parameters[static_cast<std::size_t>(socket.setting)] : nullptr;
        if (numberField("##value", { left, socket.centre.y - half }, { right, socket.centre.y + half }, value, socket.minimum, socket.maximum,
                        {}, kindColour(2), list)) {
            if (setting != nullptr)
                (void) graph.editorSetParameter(setting->binding, value);
            else
                (void) graph.editorSetPortDefault(node.id, socket.port->id, value);
            state_.focused = panel();
        }
        if (ui::spotRecordingOn())
            ui::recordSpot("value:" + std::to_string(node.id) + ":" + std::to_string(socket.port->id));
    }
    ImGui::PopFont();
}

void GraphEditor::drawRows(app::GraphDocument& graph, const Card& card, ImDrawList* const list)
{
    const auto& p = theme::palette();
    const auto s = scale();
    const auto& node = *card.node;
    ImGui::PushFont(nullptr, ui::currentFontBase() * std::clamp(view_->zoom, 0.6f, 1.4f) * 0.8f);
    auto y = card.bodyTop;
    for (const auto index : card.content->rows) {
        const auto& setting = node.parameters[static_cast<std::size_t>(index)];
        const auto height = graph_layout::portRow * s;
        const auto middle = y + height * 0.5f;
        const auto left = card.max.x - 74.0f * s;
        ui::clippedText(list, { card.min.x + 10.0f * s, middle - ImGui::GetFontSize() * 0.5f }, left - card.min.x - 14.0f * s, p.textDim,
                        setting.label.toRawUTF8());
        auto value = setting.value;
        if (numberField(setting.binding.toRawUTF8(), { left, middle - height * 0.43f }, { card.max.x - 8.0f * s, middle + height * 0.43f }, value,
                        setting.minimum, setting.maximum, setting.unit, familyColour(node), list)) {
            (void) graph.editorSetParameter(setting.binding, value);
            state_.focused = panel();
        }
        if (ui::spotRecordingOn())
            ui::recordSpot("setting:" + setting.binding.toStdString());
        y += height;
    }
    ImGui::PopFont();
}

void GraphEditor::drawSign(const Card& card, ImDrawList* const list, const ImU32 colour)
{
    const auto& p = theme::palette();
    const auto s = scale();
    const auto& node = *card.node;
    if (s < 0.2f)
        return;
    const auto* sign = graph_layout::signOf(node.typeKey);
    const auto text = cydaw::base::Text::fromUTF8(sign != nullptr ? sign : "?");
    const auto fields = std::ranges::any_of(card.inputs, &GraphScene::Socket::field);
    const auto wide = text.length() > 2;
    ImGui::PushFont(theme::boldFont(), ui::currentFontBase() * std::clamp(view_->zoom, 0.3f, 1.6f) * (wide ? 0.95f : 1.7f));
    ui::centredText(list, { card.min.x + (fields ? 54.0f : 8.0f) * s, card.min.y }, { card.max.x - 8.0f * s, card.max.y },
                    node.bypassed ? p.textDim : theme::brighter(colour, 0.35f), text.toRawUTF8());
    ImGui::PopFont();
    // The name it was given, under it.
    if (node.alias.isNotEmpty() && s > 0.45f) {
        ImGui::PushFont(nullptr, ui::currentFontBase() * std::clamp(view_->zoom, 0.6f, 1.4f) * 0.8f);
        const auto extent = ImGui::CalcTextSize(node.alias.toRawUTF8());
        list->AddText({ (card.min.x + card.max.x - extent.x) * 0.5f, card.max.y + 3.0f * s }, p.textDim, node.alias.toRawUTF8());
        ImGui::PopFont();
    }
}

void GraphEditor::drawFlow(const Card& card, ImDrawList* const list)
{
    // Said over the card, quietly: it plays no part as it is.
    const auto s = scale();
    if ((!card.nothingComes && !card.leadsNowhere) || s < 0.5f)
        return;
    const auto& p = theme::palette();
    ImGui::PushFont(nullptr, ui::currentFontBase() * std::clamp(view_->zoom, 0.7f, 1.1f) * 0.78f);
    const auto* text = card.nothingComes ? L("Rien n'arrive ici", "Nothing arrives here") : L("Ne mène nulle part", "Leads nowhere");
    const auto extent = ImGui::CalcTextSize(text);
    const ImVec2 at(card.min.x + 2.0f * s, card.min.y - extent.y - dp(4.0f));
    list->AddCircleFilled({ at.x + extent.y * 0.35f, at.y + extent.y * 0.55f }, extent.y * 0.2f, p.warn, 10);
    list->AddText({ at.x + extent.y * 0.85f, at.y }, theme::mix(p.textDim, p.warn, 0.45f), text);
    ImGui::PopFont();
}

// ---- Cables told by a name ------------------------------------------------------------------------

void GraphEditor::drawNames(app::GraphDocument& graph, ImDrawList* const list)
{
    hoveredName_.reset();
    const auto& p = theme::palette();
    const auto s = scale();
    if (s < 0.3f)
        return;
    ImGui::PushFont(nullptr, ui::currentFontBase() * std::clamp(view_->zoom, 0.6f, 1.4f) * 0.8f);
    auto number = 0;
    for (const auto& wire : scene_.wires()) {
        ++number;
        if (!wire.named() || (wire_ && wire_->taken && wire_->taken->sameEnds(*wire.cable)))
            continue;
        const auto& cable = *wire.cable;
        const auto colour = kindColour(cable.kind);
        const auto chosen = selectedWire_ && selectedWire_->link == cable.link && selectedWire_->source == cable.source
                            && selectedWire_->sourcePort == cable.sourcePort;
        for (const auto source : { true, false }) {
            if (source && !wire.firstNamed)
                continue; // one name for all that leave there
            const auto centre = source ? wire.path.front() : wire.path.back();
            const auto text = cable.link.toStdString();
            const auto extent = ImGui::CalcTextSize(text.c_str());
            const auto high = extent.y + 5.0f * s;
            const auto point = high * 0.5f;
            const auto reach = 9.0f * s;
            const auto left = source ? centre.x + reach : centre.x - reach - extent.x - point - 12.0f * s;
            const auto right = left + extent.x + point + 12.0f * s;
            if (right < canvasMin_.x || left > canvasMax_.x || centre.y + high < canvasMin_.y || centre.y - high > canvasMax_.y)
                continue;
            const ImVec2 min(left, centre.y - high * 0.5f);
            const ImVec2 max(right, centre.y + high * 0.5f);
            ImGui::PushID(number * 2 + (source ? 1 : 0));
            ImGui::SetCursorScreenPos(min);
            ImGui::SetNextItemAllowOverlap();
            ImGui::InvisibleButton("##name", { max.x - min.x, max.y - min.y }, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
            if (ui::spotRecordingOn())
                ui::recordSpot("name:" + std::to_string(cable.source) + ":" + std::to_string(cable.destination) + (source ? ":from" : ":to"));
            const auto hovered = ImGui::IsItemHovered();
            if (hovered) {
                hoveredName_ = cable;
                ImGui::SetTooltip("%s", L("Un câble sans ligne. Double-clic : aller à l'autre bout. Clic droit : le menu",
                                          "A cable without a line. Double click: go to its other end. Right click: its menu"));
            }
            if (ImGui::IsItemActivated()) {
                selection_.clear();
                pickedComments_.clear();
                selectedWire_ = cable;
                if (ImGui::GetIO().KeyAlt)
                    (void) graph.editorDisconnect(cable.source, cable.sourcePort, cable.destination, cable.destinationPort);
            }
            if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                showCard(source ? cable.destination : cable.source);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                cableMenuWire_ = cable;
                cableAmount_ = cable.amount;
                selectedWire_ = cable;
                pendingPopup_ = cableMenuId_;
            }
            // A label that points the way the signal goes.
            const ImVec2 shape[] { min, { max.x - point, min.y }, { max.x, centre.y }, { max.x - point, max.y }, { min.x, max.y } };
            list->AddLine(source ? centre : ImVec2(max.x, centre.y), source ? ImVec2(min.x, centre.y) : centre, colour, std::max(1.2f, 2.0f * s));
            list->AddConvexPolyFilled(shape, 5, theme::mix(p.bg1, colour, hovered || chosen ? 0.42f : 0.22f));
            list->AddPolyline(shape, 5, chosen ? p.text : colour, hovered || chosen ? 1.8f : 1.1f, ImDrawFlags_Closed);
            list->AddText({ min.x + 6.0f * s, centre.y - extent.y * 0.5f }, p.text, text.c_str());
            ImGui::PopID();
        }
    }
    ImGui::PopFont();
}

void GraphEditor::nameCable(const EditorConnection& cable)
{
    namingCable_ = cable;
    // The name it has, else the sockets' it comes from.
    auto name = cable.link;
    if (name.isEmpty())
        if (const auto* card = scene_.card(cable.source))
            for (const auto& socket : card->outputs)
                if (socket.port->id == cable.sourcePort)
                    name = card->outputs.size() > 1 ? cydaw::base::Text::fromUTF8(socket.label.c_str()) : card->node->title;
    std::snprintf(cableName_, sizeof(cableName_), "%s", name.toRawUTF8());
    pendingPopup_ = cableNameId_;
}

void GraphEditor::setCableName(app::GraphDocument& graph, const EditorConnection& cable, const cydaw::base::Text& name)
{
    // Those that leave there under one name keep one.
    const app::GraphDocument::EditorGroup one(graph);
    const auto before = cable.link;
    for (const auto& other : graph.editorConnections())
        if (other.sameEnds(cable) || (before.isNotEmpty() && other.source == cable.source && other.sourcePort == cable.sourcePort && other.link == before))
            (void) graph.editorSetCableLink(other, name);
}

void GraphEditor::showCard(const std::uint64_t id)
{
    const auto* card = scene_.card(id);
    if (card == nullptr)
        return;
    selection_ = { id };
    pickedComments_.clear();
    selectedWire_.reset();
    const auto s = scale();
    const ImVec2 at(card->node->position.x * graph_layout::worldX, card->node->position.y * graph_layout::worldY);
    view_->scroll = { at.x + card->size.x * 0.5f - (canvasMax_.x - canvasMin_.x) * 0.5f / s,
                      at.y + card->size.y * 0.5f - (canvasMax_.y - canvasMin_.y) * 0.5f / s };
    view_->zoomTarget = 0.0f;
    view_->touched = true;
}

// ---- Signals looked at ------------------------------------------------------------------------------

std::optional<std::pair<GraphEditor::SocketRef, bool>> GraphEditor::socketInHand() const
{
    if (hoveredSocket_)
        return hoveredSocket_;
    if (hoveredWire_ != nullptr)
        return std::pair { SocketRef { hoveredWire_->cable->source, hoveredWire_->cable->sourcePort }, false };
    if (hoveredName_)
        return std::pair { SocketRef { hoveredName_->source, hoveredName_->sourcePort }, false };
    if (selectedWire_)
        return std::pair { SocketRef { selectedWire_->source, selectedWire_->sourcePort }, false };
    if (selection_.size() == 1)
        if (const auto* card = scene_.card(*selection_.begin())) {
            if (!card->outputs.empty())
                return std::pair { SocketRef { card->node->id, card->outputs.front().port->id }, false };
            if (!card->inputs.empty())
                return std::pair { SocketRef { card->node->id, card->inputs.front().port->id }, true };
        }
    return std::nullopt;
}

cydaw::base::Point<float> GraphEditor::probeOffset(const GraphScene& placed, const float scale, const app::GraphDocument::EditorProbe& probe,
                                                    const std::vector<app::GraphDocument::EditorProbe>& others)
{
    // Over its card, or under it, where it hides no other card nor probe.
    struct Rect {
        ImVec2 min, max;
    };
    const auto rectOf = [&](const app::GraphDocument::EditorProbe& item, std::optional<ImVec2> at) -> std::optional<Rect> {
        const auto* card = placed.card(item.node);
        if (card == nullptr)
            return std::nullopt;
        const auto& sockets = item.input ? card->inputs : card->outputs;
        const auto socket = std::ranges::find_if(sockets, [&item](const auto& entry) { return entry.port->id == item.port; });
        if (socket == sockets.end())
            return std::nullopt;
        const auto font = 13.0f * scale;
        const auto inner = GraphProbes::size(socket->port->kind, font);
        const auto min = at ? *at
                            : ImVec2(socket->centre.x + item.offset.x * graph_layout::worldX * scale,
                                     socket->centre.y + item.offset.y * graph_layout::worldY * scale);
        return Rect { min, { min.x + inner.x + font, min.y + inner.y + font * 1.85f } };
    };
    const auto* card = placed.card(probe.node);
    const auto own = rectOf(probe, ImVec2(0.0f, 0.0f));
    if (card == nullptr || !own)
        return probe.offset;
    const auto size = own->max;
    const auto gap = 14.0f * scale;
    const auto& sockets = probe.input ? card->inputs : card->outputs;
    const auto centre = std::ranges::find_if(sockets, [&probe](const auto& entry) { return entry.port->id == probe.port; })->centre;
    const auto side = probe.input ? card->min.x : card->max.x - size.x;
    const auto other = probe.input ? card->min.x - size.x - gap : card->max.x + gap;
    const std::array<ImVec2, 8> tries { ImVec2(side, card->min.y - size.y - gap),        ImVec2(side, card->max.y + gap),
                                        ImVec2(side, card->min.y - size.y * 2.0f - gap * 2.0f), ImVec2(other, card->min.y - size.y - gap),
                                        ImVec2(other, card->max.y + gap),                ImVec2(side, card->max.y + size.y + gap * 2.0f),
                                        ImVec2(other, card->min.y - size.y * 2.0f - gap * 2.0f), ImVec2(other, card->max.y + size.y + gap * 2.0f) };
    const auto clear = [&](const ImVec2 at) {
        const ImVec2 end(at.x + size.x, at.y + size.y);
        const auto over = [&](const ImVec2 min, const ImVec2 max) { return at.x < max.x && end.x > min.x && at.y < max.y && end.y > min.y; };
        for (const auto& around : placed.cards())
            if (over(around.min, around.max))
                return false;
        for (const auto& item : others)
            if (!item.sameSocket(probe))
                if (const auto rect = rectOf(item, std::nullopt); rect && over(rect->min, rect->max))
                    return false;
        return true;
    };
    const auto found = std::ranges::find_if(tries, clear);
    const auto at = found != tries.end() ? *found : tries.front();
    return { (at.x - centre.x) / scale / graph_layout::worldX, (at.y - centre.y) / scale / graph_layout::worldY };
}

void GraphEditor::toggleProbe(app::GraphDocument& graph, const SocketRef& socket, const bool input)
{
    const auto probes = graph.editorProbes();
    app::GraphDocument::EditorProbe probe { socket.node, socket.port, input, {} };
    probe.offset = probeOffset(scene_, scale(), probe, probes);
    const auto shown = std::ranges::any_of(probes, [&probe](const auto& other) { return other.sameSocket(probe); });
    if (!shown && probes.size() >= app::GraphDocument::mostProbes)
        refuse(ui::Ls("Trop de signaux gardés en vue", "Too many signals kept in view"));
    else
        (void) graph.editorSetProbe(probe, !shown);
}

void GraphEditor::followSignals(GraphSlot& slot, const std::optional<TrackRef>& track)
{
    // Where these cards are played: on the track, or in the simulator; the
    // devices opened from the one that is played.
    GraphProbes::Place place;
    place.shown = &slot;
    std::optional<TrackRef> on;
    auto simulated = false;
    if (track) {
        if (showingModulation_)
            place.values = true;
        else {
            place.root = &slot;
            on = *track;
        }
    } else if (const auto playing = studio_.workshopPlaying(); playing && playing->root != nullptr) {
        place.root = playing->root;
        place.path = playing->path;
        on = playing->track;
        simulated = !playing->track.has_value();
    }
    // What is looked at: the socket the pointer stays on, and those kept in
    // view that are on the canvas.
    std::vector<GraphProbes::Socket> sockets;
    const auto now = ImGui::GetTime();
    const auto pointed = wire_ || movingNodes_ || panning_ ? std::nullopt
                         : hoveredSocket_                  ? hoveredSocket_
                         : hoveredWire_ != nullptr
                             ? std::optional(std::pair { SocketRef { hoveredWire_->cable->source, hoveredWire_->cable->sourcePort }, false })
                         : hoveredName_ ? std::optional(std::pair { SocketRef { hoveredName_->source, hoveredName_->sourcePort }, false })
                                        : std::nullopt;
    if (pointed != hoveredBefore_) {
        hoveredBefore_ = pointed;
        hoveredSince_ = now;
    }
    if (pointed && now - hoveredSince_ > 0.2)
        sockets.push_back({ pointed->first.node, pointed->first.port, pointed->second });
    else if (pointed)
        host_.wake(2);
    if (scale() > 0.3f)
        for (const auto& probe : slot.graph().editorProbes())
            if (const auto* card = scene_.card(probe.node); card != nullptr && card->visible)
                sockets.push_back({ probe.node, probe.port, probe.input });
    probes_.look(place, sockets, signals_);

    levels_ = place.root != nullptr;
    if (on)
        signals_.update(*on, *place.root, &slot, place.path);
    else if (simulated)
        signals_.updateSimulation(*place.root, &slot, place.path);
    if (levels_ && !place.path.empty())
        signals_.carryControls(slot.graph());
    probes_.read(signals_);
    if (probes_.watched() > 0)
        host_.wake(2);
}

void GraphEditor::drawProbes(app::GraphDocument& graph, ImDrawList* const list)
{
    const auto& p = theme::palette();
    const auto s = scale();
    if (s <= 0.3f)
        return;
    const auto probes = graph.editorProbes();
    auto number = 0;
    for (const auto& probe : probes) {
        ++number;
        const auto* card = scene_.card(probe.node);
        if (card == nullptr || !card->visible)
            continue;
        const auto& sockets = probe.input ? card->inputs : card->outputs;
        const auto socket = std::ranges::find_if(sockets, [&probe](const auto& item) { return item.port->id == probe.port; });
        if (socket == sockets.end())
            continue;
        const auto colour = kindColour(socket->port->kind);
        ImGui::PushFont(nullptr, ui::currentFontBase() * std::clamp(view_->zoom, 0.65f, 1.3f) * 0.9f);
        const auto font = ImGui::GetFontSize();
        const auto inner = GraphProbes::size(socket->port->kind, font);
        const auto pad = font * 0.5f;
        const auto title = font * 1.35f;
        const ImVec2 min(socket->centre.x + probe.offset.x * graph_layout::worldX * s, socket->centre.y + probe.offset.y * graph_layout::worldY * s);
        const ImVec2 max(min.x + inner.x + pad * 2.0f, min.y + inner.y + title + pad);
        ImGui::PushID(number);
        ImGui::PushID("probe");
        // Held by its title, let go where it is dropped: one step.
        ImGui::SetCursorScreenPos(min);
        ImGui::SetNextItemAllowOverlap();
        ImGui::InvisibleButton("##move", { max.x - min.x, max.y - min.y }, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
        const auto hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByItem);
        if (ui::spotRecordingOn())
            ui::recordSpot("probe:" + std::to_string(probe.node) + ":" + std::to_string(probe.port));
        ImVec2 by {};
        if (ImGui::IsItemActive() || ImGui::IsItemDeactivated()) {
            by = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 3.0f);
            if (ImGui::IsItemDeactivated())
                by = heldProbeBy_;
            else
                heldProbeBy_ = by;
        }
        if (ImGui::IsItemDeactivated()) {
            if (by.x != 0.0f || by.y != 0.0f) {
                auto moved = probe;
                moved.offset = { probe.offset.x + by.x / s / graph_layout::worldX, probe.offset.y + by.y / s / graph_layout::worldY };
                (void) graph.editorSetProbe(moved, true);
            }
            heldProbeBy_ = {};
        }
        auto close = ImGui::IsItemClicked(ImGuiMouseButton_Right);
        const ImVec2 from(min.x + by.x, min.y + by.y);
        const ImVec2 to(max.x + by.x, max.y + by.y);
        // The line to its socket, from its nearest side.
        const ImVec2 tie(std::clamp(socket->centre.x, from.x, to.x), std::clamp(socket->centre.y, from.y, to.y));
        list->AddLine(socket->centre, tie, theme::alpha(colour, 0.55f), 1.4f);
        list->AddCircle(socket->centre, 8.0f * s, theme::alpha(colour, 0.8f), 18, 1.4f);
        list->AddRectFilled({ from.x + 2.0f, from.y + 3.0f }, { to.x + 2.0f, to.y + 4.0f }, IM_COL32(0, 0, 0, 80), 5.0f);
        list->AddRectFilled(from, to, theme::alpha(p.bg1, 0.96f), 5.0f);
        list->AddRect(from, to, theme::alpha(colour, hovered ? 0.95f : 0.55f), 5.0f, 1.2f);
        const auto name = (card->content->shape == graph_layout::Shape::sign && card->node->alias.isEmpty() ? card->node->typeTitle : card->node->title)
                          + (sockets.size() > 1 || probe.input ? " \xc2\xb7 " + cydaw::base::Text::fromUTF8(socket->label.c_str()) : cydaw::base::Text());
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.82f);
        ui::clippedText(list, { from.x + pad, from.y + (title - ImGui::GetFontSize()) * 0.5f }, to.x - from.x - pad * 2.0f - (hovered ? title : 0.0f),
                        p.textDim, name.toRawUTF8());
        if (hovered) {
            ImGui::SetCursorScreenPos({ to.x - title, from.y });
            close = ui::iconButton(icon::close, L("Ne plus montrer ce signal", "Stop showing this signal"), false, 0, { title, title }) || close;
        }
        ImGui::PopFont();
        if (const auto* reading = probes_.reading({ probe.node, probe.port, probe.input }))
            GraphProbes::draw(list, *reading, { from.x + pad, from.y + title }, { to.x - pad, to.y - pad }, colour);
        if (close)
            (void) graph.editorSetProbe(probe, false);
        ImGui::PopID();
        ImGui::PopID();
        ImGui::PopFont();
    }
}

void GraphEditor::readingTip(const SocketRef& socket, const bool input, const int kind)
{
    const auto* reading = probes_.reading({ socket.node, socket.port, input });
    if (reading == nullptr || (input && reading->state == GraphProbes::Reading::State::unplugged))
        return;
    const auto size = GraphProbes::size(kind, ImGui::GetFontSize());
    const auto at = ImGui::GetCursorScreenPos();
    ImGui::Dummy(size);
    GraphProbes::draw(ImGui::GetWindowDrawList(), *reading, at, { at.x + size.x, at.y + size.y }, kindColour(kind));
}

} // namespace cydaw::v2
