#include "GraphEditor.h"

#include "GraphLayout.h"
#include "Icons.h"
#include "ImGuiHost.h"
#include "Theme.h"
#include "Widgets.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>

// What the hand does to a graph: cards, comments and cables moved, lined up,
// copied, taken out, listened to, and the keys and menus for it. Each gesture
// makes one step to undo and one change of the sound.

namespace cydaw::v2 {

using ui::dp;
using ui::L;

namespace {

constexpr float kSnap = 12.0f;

ImU32 toImColour(const cydaw::base::Colour colour)
{
    return IM_COL32(colour.getRed(), colour.getGreen(), colour.getBlue(), colour.getAlpha());
}

ImVec2 worldOf(const cydaw::base::Point<float> fraction)
{
    return ImVec2(fraction.x * graph_layout::worldX, fraction.y * graph_layout::worldY);
}

} // namespace

void GraphEditor::refuse(const cydaw::base::Text& why)
{
    lastError_ = why;
    lastErrorTime_ = ImGui::GetTime();
}

ImVec2 GraphEditor::snapped(ImVec2 world) const
{
    if (!ImGui::GetIO().KeyAlt) {
        world.x = std::round(world.x / kSnap) * kSnap;
        world.y = std::round(world.y / kSnap) * kSnap;
    }
    return world;
}

// ---- Moving ---------------------------------------------------------------------------------

std::vector<std::uint64_t> GraphEditor::cardsIn(const EditorComment& comment) const
{
    std::vector<std::uint64_t> inside;
    const auto min = worldOf(comment.position);
    const auto size = worldOf(comment.size);
    for (const auto& card : scene_.cards()) {
        const auto at = worldOf(card.node->position);
        if (at.x >= min.x && at.y >= min.y && at.x + card.size.x <= min.x + size.x && at.y + card.size.y <= min.y + size.y)
            inside.push_back(card.node->id);
    }
    return inside;
}

void GraphEditor::beginMove(const app::GraphDocument& graph)
{
    movingNodes_ = true;
    moved_ = false;
    moveStart_ = screenToWorld(ImGui::GetIO().MousePos);
    moveOrigins_.clear();
    commentOrigins_.clear();
    for (const auto& card : scene_.cards())
        if (selection_.contains(card.node->id))
            moveOrigins_[card.node->id] = worldOf(card.node->position);
    // A comment picked takes what it holds along, the comments in it too.
    for (const auto& comment : scene_.comments()) {
        if (!pickedComments_.contains(comment.id))
            continue;
        commentOrigins_[comment.id] = worldOf(comment.position);
        for (const auto id : cardsIn(comment))
            if (const auto* card = scene_.card(id))
                moveOrigins_[id] = worldOf(card->node->position);
        const auto min = worldOf(comment.position);
        const auto size = worldOf(comment.size);
        for (const auto& other : scene_.comments()) {
            const auto at = worldOf(other.position);
            const auto extent = worldOf(other.size);
            if (at.x >= min.x && at.y >= min.y && at.x + extent.x <= min.x + size.x && at.y + extent.y <= min.y + size.y)
                commentOrigins_[other.id] = at;
        }
    }
    spliceKinds_.fill(false);
    if (selection_.size() == 1)
        for (auto kind = 0; kind < static_cast<int>(spliceKinds_.size()); ++kind)
            spliceKinds_[static_cast<std::size_t>(kind)] = graph.editorCanSplice(*selection_.begin(), kind);
}

void GraphEditor::moveHeld(app::GraphDocument& graph)
{
    const auto dragging = ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f);
    const auto world = screenToWorld(ImGui::GetIO().MousePos);
    if (movingNodes_ || (heldComment_ && heldEdges_ == 0)) {
        if (dragging || moved_) {
            moved_ = true;
            const ImVec2 delta(world.x - moveStart_.x, world.y - moveStart_.y);
            std::vector<std::pair<std::uint64_t, cydaw::base::Point<float>>> positions;
            for (const auto& [id, origin] : moveOrigins_)
                positions.push_back({ id, worldToFraction(snapped(ImVec2(origin.x + delta.x, origin.y + delta.y))) });
            graph.editorMoveNodes(positions, false);
            for (const auto& comment : scene_.comments())
                if (const auto origin = commentOrigins_.find(comment.id); origin != commentOrigins_.end())
                    (void) graph.editorSetComment(comment.id, comment.title,
                                                  worldToFraction(snapped(ImVec2(origin->second.x + delta.x, origin->second.y + delta.y))),
                                                  comment.size, false);
        }
    } else if (heldComment_ && dragging) {
        // By its edges: it grows or shrinks, what it holds stays.
        moved_ = true;
        for (const auto& comment : scene_.comments())
            if (comment.id == *heldComment_) {
                const auto min = worldOf(comment.position);
                auto size = heldSize_;
                if ((heldEdges_ & 1) != 0)
                    size.x = std::max(90.0f, snapped(world).x - min.x);
                if ((heldEdges_ & 2) != 0)
                    size.y = std::max(60.0f, snapped(world).y - min.y);
                (void) graph.editorSetComment(comment.id, comment.title, comment.position, worldToFraction(size), false);
            }
    }
    if (heldPoint_) {
        const auto held = *heldPoint_;
        // As it is now, moved since or gone.
        const auto cable = std::ranges::find_if(scene_.cables(), [&held](const auto& item) { return item.sameEnds(held.cable); });
        if (cable == scene_.cables().end()) {
            heldPoint_.reset();
        } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (moved_)
                (void) graph.editorSetCablePoints(held.cable, cable->points, true);
            heldPoint_.reset();
        } else {
            auto points = cable->points;
            if (held.made && !moved_) {
                // The cable itself, taken where the pointer went down.
                if (!ImGui::IsMouseDragging(ImGuiMouseButton_Left, 5.0f))
                    return;
                points.insert(points.begin() + static_cast<std::ptrdiff_t>(std::min(held.index, points.size())), worldToFraction(world));
            } else if (!moved_ && !dragging) {
                return;
            }
            if (held.index < points.size()) {
                moved_ = true;
                points[held.index] = worldToFraction(snapped(world));
                (void) graph.editorSetCablePoints(held.cable, points, false);
            }
        }
    }
}

void GraphEditor::endMove(app::GraphDocument& graph)
{
    const auto onto = std::exchange(spliceTarget_, std::nullopt);
    if (!onto && commentOrigins_.empty()) {
        graph.editorMoveNodes({}, true);
        return;
    }
    const app::GraphDocument::EditorGroup one(graph);
    graph.editorMoveNodes({}, true);
    for (const auto& [id, origin] : commentOrigins_)
        for (const auto& comment : graph.editorComments())
            if (comment.id == id)
                (void) graph.editorSetComment(id, comment.title, comment.position, comment.size, true);
    if (onto && selection_.size() == 1)
        if (const auto error = graph.editorSplice(*selection_.begin(), *onto); error.isNotEmpty())
            refuse(error);
}

void GraphEditor::findSpliceTarget()
{
    spliceTarget_.reset();
    const auto id = *selection_.begin();
    const auto* card = scene_.card(id);
    if (card == nullptr || std::ranges::none_of(spliceKinds_, [](const bool kind) { return kind; }))
        return;
    const ImVec2 centre((card->min.x + card->max.x) * 0.5f, card->min.y + card->headerHeight * 0.5f);
    auto best = std::max(dp(26.0f), 40.0f * scale());
    for (const auto& wire : scene_.wires()) {
        const auto& cable = *wire.cable;
        if (!wire.visible || cable.source == id || cable.destination == id || cable.kind < 0
            || cable.kind >= static_cast<int>(spliceKinds_.size()) || !spliceKinds_[static_cast<std::size_t>(cable.kind)])
            continue;
        if (const auto away = GraphScene::distance(wire, centre, best); away < best) {
            best = away;
            spliceTarget_ = cable;
        }
    }
}

void GraphEditor::align(app::GraphDocument& graph, const Align how)
{
    if (const auto positions = scene_.aligned({ selection_.begin(), selection_.end() }, how); !positions.empty())
        graph.editorMoveNodes(positions, true);
}

void GraphEditor::alignMenu(app::GraphDocument& graph)
{
    if (!ImGui::BeginMenu(L("Aligner", "Align")))
        return;
    const auto several = selection_.size() > 1;
    const auto item = [&](const char* text, const char* keys, const Align how, const bool enabled) {
        if (ImGui::MenuItem(text, keys, false, enabled))
            align(graph, how);
    };
    item(L("Redresser les câbles", "Straighten the cables"), "Q", Align::level, true);
    ImGui::Separator();
    item(L("En haut", "Top"), "Shift+W", Align::top, several);
    item(L("En bas", "Bottom"), "Shift+S", Align::bottom, several);
    item(L("À gauche", "Left"), "Shift+A", Align::left, several);
    item(L("À droite", "Right"), "Shift+D", Align::right, several);
    item(L("Sur une ligne", "On a row"), nullptr, Align::row, several);
    item(L("Sur une colonne", "In a column"), nullptr, Align::column, several);
    ImGui::Separator();
    item(L("Répartir en largeur", "Spread across"), nullptr, Align::spreadAcross, selection_.size() > 2);
    item(L("Répartir en hauteur", "Spread down"), nullptr, Align::spreadDown, selection_.size() > 2);
    ImGui::EndMenu();
}

void GraphEditor::arrangeCards(GraphSlot& slot)
{
    // Several cards picked: those, where they are; else all of them.
    const auto some = selection_.size() > 1;
    if (graph_layout::arrange(slot.graph(), some ? std::vector<std::uint64_t>(selection_.begin(), selection_.end()) : std::vector<std::uint64_t> {})
        && !some)
        view_->framed = false;
}

// ---- Cards ------------------------------------------------------------------------------------

void GraphEditor::copySelection(const app::GraphDocument& graph)
{
    // A comment goes with what it holds.
    auto cards = selection_;
    for (const auto& comment : scene_.comments())
        if (pickedComments_.contains(comment.id))
            for (const auto id : cardsIn(comment))
                cards.insert(id);
    if (auto copied = graph.editorCopy({ cards.begin(), cards.end() }, { pickedComments_.begin(), pickedComments_.end() });
        !copied.isVoid())
        studio_.graphClipboard() = std::move(copied);
}

void GraphEditor::paste(app::GraphDocument& graph)
{
    if (studio_.graphClipboard().isVoid())
        return;
    const auto mouse = ImGui::GetIO().MousePos;
    const auto inside = ImGui::IsMousePosValid() && mouse.x > canvasMin_.x && mouse.x < canvasMax_.x && mouse.y > canvasMin_.y
                        && mouse.y < canvasMax_.y;
    const auto at = inside ? mouse : ImVec2((canvasMin_.x + canvasMax_.x) * 0.5f, (canvasMin_.y + canvasMax_.y) * 0.5f);
    const auto added = graph.editorPaste(studio_.graphClipboard(), worldToFraction(snapped(screenToWorld(at))));
    if (added.empty()) {
        refuse(ui::Ls("Ces cartes ne se collent pas ici", "These cards cannot be pasted here"));
        return;
    }
    selection_ = { added.begin(), added.end() };
    pickedComments_.clear();
    selectedWire_.reset();
}

void GraphEditor::commentSelection(app::GraphDocument& graph)
{
    auto low = ImVec2(1.0e9f, 1.0e9f);
    auto high = ImVec2(-1.0e9f, -1.0e9f);
    for (const auto& card : scene_.cards())
        if (selection_.contains(card.node->id)) {
            const auto at = worldOf(card.node->position);
            low = ImVec2(std::min(low.x, at.x), std::min(low.y, at.y));
            high = ImVec2(std::max(high.x, at.x + card.size.x), std::max(high.y, at.y + card.size.y));
        }
    auto at = ImVec2(low.x - 20.0f, low.y - 44.0f);
    auto size = ImVec2(high.x - low.x + 40.0f, high.y - low.y + 64.0f);
    if (selection_.empty()) {
        at = snapped(screenToWorld(ImGui::IsMousePosValid() ? ImGui::GetIO().MousePos : canvasMin_));
        size = ImVec2(320.0f, 200.0f);
    }
    if (const auto id = graph.editorAddComment(ui::Ls("Commentaire", "Comment"), worldToFraction(at), worldToFraction(size)); id != 0) {
        pickedComments_ = { id };
        selection_.clear();
        // Written at once.
        renamingComment_ = id;
        focusRename_ = true;
        std::snprintf(renameBuffer_, sizeof(renameBuffer_), "%s", ui::Ls("Commentaire", "Comment").toRawUTF8());
    }
}

void GraphEditor::removeSelection(app::GraphDocument& graph, const bool keepCables)
{
    if (selectedWire_) {
        graph.editorDisconnect(selectedWire_->source, selectedWire_->sourcePort, selectedWire_->destination,
                               selectedWire_->destinationPort);
        selectedWire_.reset();
        return;
    }
    if (selection_.empty() && pickedComments_.empty())
        return;
    const app::GraphDocument::EditorGroup one(graph);
    if (!selection_.empty()) {
        const std::vector<std::uint64_t> ids(selection_.begin(), selection_.end());
        if (keepCables)
            (void) graph.editorRemoveKeepingCables(ids);
        else
            graph.editorRemoveNodes(ids);
    }
    for (const auto id : pickedComments_)
        (void) graph.editorRemoveComment(id);
    selection_.clear();
    pickedComments_.clear();
}

void GraphEditor::bypassSelection(app::GraphDocument& graph)
{
    // All of them the same way: off, unless they all are.
    auto on = false;
    for (const auto& node : scene_.nodes())
        on = on || (selection_.contains(node.id) && !node.boundary && !node.bypassed);
    const app::GraphDocument::EditorGroup one(graph);
    for (const auto& node : scene_.nodes())
        if (selection_.contains(node.id) && !node.boundary && node.bypassed != on)
            graph.editorSetBypassed(node.id, on);
}

void GraphEditor::startRename(const EditorNode& node)
{
    renaming_ = node.id;
    focusRename_ = true;
    std::snprintf(renameBuffer_, sizeof(renameBuffer_), "%s", node.title.toRawUTF8());
}

void GraphEditor::listen(GraphSlot& slot, const std::uint64_t node)
{
    if (studio_.listening().slot == &slot && studio_.listening().node == node)
        studio_.stopListening();
    else if (!studio_.listenAt(slot, node))
        refuse(ui::Ls("Cette carte ne s'écoute pas seule : elle joue dans les voix de l'instrument, ou dans un périphérique ouvert",
                      "This card cannot be heard alone: it plays inside the instrument's voices, or in a device opened"));
}

// ---- Cables ------------------------------------------------------------------------------------

void GraphEditor::dropWire(app::GraphDocument& graph, const PendingWire& wire, const std::optional<SocketRef>& on)
{
    const auto mouse = ImGui::GetIO().MousePos;
    const auto dragged = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f);
    const auto still = ImLengthSqr(dragged) < dp(5.0f) * dp(5.0f);
    if (on) {
        if (wireProblem_.isNotEmpty()) {
            refuse(wireProblem_);
            return;
        }
        cydaw::base::Text error;
        if (wire.all)
            (void) graph.editorMoveSocketCables(wire.all->node, wire.all->port, wire.fromOutput, on->node, on->port, error);
        else if (wire.taken)
            error = graph.editorMoveCable(*wire.taken, wire.node, wire.port, on->node, on->port);
        else
            error = wire.fromOutput ? graph.editorConnect(wire.node, wire.port, on->node, on->port)
                                    : graph.editorConnect(on->node, on->port, wire.node, wire.port);
        if (error.isNotEmpty())
            refuse(error);
        return;
    }
    const auto inside = mouse.x > canvasMin_.x && mouse.x < canvasMax_.x && mouse.y > canvasMin_.y && mouse.y < canvasMax_.y;
    if (!inside || wire.all || (wire.taken && still))
        return;
    // Let go over its own card, it changes nothing.
    for (const auto& card : scene_.cards())
        if (card.holds(mouse) && !still)
            return;
    if (wire.taken)
        graph.editorDisconnect(wire.taken->source, wire.taken->sourcePort, wire.taken->destination, wire.taken->destinationPort);
    // Dropped on the canvas: search what accepts it, connect it.
    auto looking = wire;
    looking.taken.reset();
    openSearch(mouse, looking);
}

void GraphEditor::insertOnCable(app::GraphDocument& graph, const cydaw::base::Text& typeKey, const EditorConnection& cable,
                                const ImVec2 world)
{
    cydaw::base::Text error;
    const ImVec2 at(world.x - graph_layout::cardWidth * 0.5f, world.y - graph_layout::header);
    if (const auto id = graph.editorInsertOnCable(typeKey, worldToFraction(snapped(at)), cable, error); id != 0)
        selection_ = { id };
    else
        refuse(error);
}

void GraphEditor::cableMenu(GraphSlot& slot)
{
    if (!ImGui::BeginPopup("##cableMenu"))
        return;
    auto& graph = slot.graph();
    // The cable as it is now: the menu outlives a change made from it.
    std::optional<EditorConnection> wire;
    if (cableMenuWire_)
        for (const auto& connection : graph.editorConnections())
            if (connection.sameEnds(*cableMenuWire_))
                wire = connection;
    if (!wire) {
        cableMenuWire_.reset();
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    const auto setMode = [&graph, &wire](const int mode, const float amount) {
        (void) graph.editorSetConnectionMode(wire->source, wire->sourcePort, wire->destination, wire->destinationPort, mode,
                                             amount);
    };
    if (wire->drivesParameter) {
        ImGui::TextDisabled("%s", L("Ce câble pilote un bouton", "This cable drives a knob"));
        ImGui::Separator();
        if (ImGui::MenuItem(L("Régler la valeur", "Set the value"), nullptr, wire->mode == 0))
            setMode(0, wire->amount);
        ui::tooltip(L("Le bouton prend la valeur du câble.", "The knob takes the cable's value."));
        if (ImGui::MenuItem(L("Moduler autour de la valeur", "Modulate around the value"), nullptr, wire->mode == 1))
            setMode(1, wire->amount);
        ui::tooltip(L("Le bouton garde sa valeur ; le câble le fait bouger autour, comme un LFO.",
                      "The knob keeps its value; the cable moves it around it, like an LFO."));
        if (wire->mode == 1) {
            ImGui::TextUnformatted(L("Profondeur", "Depth"));
            ImGui::SetNextItemWidth(dp(190.0f));
            auto percent = cableAmount_ * 100.0f;
            if (ImGui::SliderFloat("##depth", &percent, -100.0f, 100.0f, "%.0f %%"))
                cableAmount_ = percent / 100.0f;
            // One step of history per gesture, taken when it ends.
            if (ImGui::IsItemDeactivatedAfterEdit())
                setMode(1, cableAmount_);
            ui::tooltip(L("La part de la course du bouton parcourue de chaque côté de sa valeur. Négative : inversée.",
                          "How much of the knob's travel the cable covers on each side of its value. Negative: inverted."));
        }
        ImGui::Separator();
    }
    if (ImGui::MenuItem(L("Insérer un nœud ici…", "Insert a node here…"))) {
        openSearch(ImGui::GetWindowPos(), std::nullopt);
        searchCable_ = *wire;
    }
    if (ImGui::MenuItem(L("Ajouter un point", "Add a point"), L("Double-clic", "Double click"))) {
        const auto at = screenToWorld(ImGui::GetWindowPos());
        for (const auto& drawn : scene_.wires())
            if (drawn.cable->sameEnds(*wire)) {
                auto points = wire->points;
                points.insert(points.begin() + static_cast<std::ptrdiff_t>(std::min(points.size(), GraphScene::segmentAt(drawn, ImGui::GetWindowPos()))),
                              worldToFraction(snapped(at)));
                (void) graph.editorSetCablePoints(*wire, points, true);
                break;
            }
    }
    if (ImGui::MenuItem(L("Redresser le câble", "Straighten the cable"), nullptr, false, !wire->points.empty()))
        (void) graph.editorSetCablePoints(*wire, {}, true);
    if (ImGui::MenuItem(wire->link.isEmpty() ? L("Le dire par un nom…", "Tell it by a name…") : L("Changer son nom…", "Change its name…"), "N"))
        nameCable(*wire);
    if (wire->link.isNotEmpty() && ImGui::MenuItem(L("Le tracer de nouveau", "Draw it again")))
        setCableName(graph, *wire, {});
    if (wire->kind < 3 && ImGui::MenuItem(L("Garder son signal en vue", "Keep its signal in view"), "P"))
        toggleProbe(graph, { wire->source, wire->sourcePort }, false);
    if (!showingModulation_ && wire->kind == 0 && ImGui::MenuItem(L("Écouter ici", "Listen here")))
        if (!studio_.listenAt(slot, wire->source, wire->sourcePort))
            listen(slot, wire->source);
    ImGui::Separator();
    if (ImGui::MenuItem(L("Supprimer le câble", "Delete the cable"), L("Suppr", "Del"))) {
        (void) graph.editorDisconnect(wire->source, wire->sourcePort, wire->destination, wire->destinationPort);
        selectedWire_.reset();
        cableMenuWire_.reset();
    }
    ImGui::EndPopup();
}

void GraphEditor::cableNamePopup(GraphSlot& slot)
{
    if (!ImGui::BeginPopup("##cableName"))
        return;
    ImGui::TextUnformatted(L("Nom du câble", "The cable's name"));
    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(dp(220.0f));
    const auto entered = ImGui::InputText("##name", cableName_, sizeof(cableName_), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    ImGui::Checkbox(L("Tous ceux de cette sortie", "All those of this output"), &nameAll_);
    ImGui::TextDisabled("%s", L("Écrit à ses deux bouts, sans ligne entre eux.", "Written at both its ends, with no line between."));
    if (ui::primaryButton("OK") || entered) {
        const auto name = cydaw::base::Text::fromUTF8(cableName_).trim();
        if (namingCable_ && name.isNotEmpty()) {
            if (nameAll_)
                (void) slot.graph().editorSetSocketLink(namingCable_->source, namingCable_->sourcePort, false, name);
            else
                setCableName(slot.graph(), *namingCable_, name);
            selectedWire_.reset();
        }
        namingCable_.reset();
        nameAll_ = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// ---- Comments ----------------------------------------------------------------------------------

void GraphEditor::drawComments(app::GraphDocument& graph, ImDrawList* list)
{
    const auto& p = theme::palette();
    const auto s = scale();
    auto& io = ImGui::GetIO();
    for (const auto& comment : scene_.comments()) {
        const auto min = worldToScreen(worldOf(comment.position));
        const auto max = worldToScreen(worldOf({ comment.position.x + comment.size.x, comment.position.y + comment.size.y }));
        const auto held = heldComment_ == comment.id;
        if (!held && (max.x < canvasMin_.x || min.x > canvasMax_.x || max.y < canvasMin_.y || min.y > canvasMax_.y))
            continue;
        const auto picked = pickedComments_.contains(comment.id);
        const auto colour = toImColour(comment.colour);
        const auto headerHeight = std::min(max.y - min.y, 32.0f * s);
        list->AddRectFilled(min, max, theme::alpha(colour, 0.10f), 8.0f * s);
        list->AddRectFilled(min, ImVec2(max.x, min.y + headerHeight), theme::alpha(colour, 0.30f), 8.0f * s, ImDrawFlags_RoundCornersTop);
        list->AddRect(min, max, picked ? p.accent : theme::alpha(colour, 0.55f), 8.0f * s, picked ? 1.8f : 1.0f);

        ImGui::PushID(static_cast<int>(comment.id) ^ 0x5c000000);
        ImGui::SetCursorScreenPos(min);
        ImGui::SetNextItemAllowOverlap();
        ImGui::InvisibleButton("##head", ImVec2(std::max(1.0f, max.x - min.x), std::max(1.0f, headerHeight)),
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
        if (ImGui::IsItemHovered())
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        if (ImGui::IsItemActivated() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (io.KeyCtrl || io.KeyShift) {
                if (!pickedComments_.erase(comment.id))
                    pickedComments_.insert(comment.id);
            } else if (!picked) {
                pickedComments_ = { comment.id };
                selection_.clear();
            }
            selectedWire_.reset();
            beginMove(graph);
            movingNodes_ = false;
            heldComment_ = comment.id;
            heldEdges_ = 0;
        }
        if (ImGui::IsItemDeactivated() && held && heldEdges_ == 0) {
            if (moved_)
                endMove(graph);
            heldComment_.reset();
        }
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            renamingComment_ = comment.id;
            focusRename_ = true;
            std::snprintf(renameBuffer_, sizeof(renameBuffer_), "%s", comment.title.toRawUTF8());
        }
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
            if (!picked)
                pickedComments_ = { comment.id };
            contextComment_ = comment.id;
            pendingPopup_ = commentMenuId_;
        }
        // Its edges: right, bottom, and the corner between.
        const auto grip = dp(7.0f);
        for (const auto edges : { 1, 2, 3 }) {
            const ImVec2 at((edges & 1) != 0 ? max.x - grip : min.x, edges == 1 ? min.y + headerHeight : max.y - grip);
            const ImVec2 to((edges == 2) ? max.x - grip : max.x + grip, edges == 1 ? max.y - grip : max.y + grip);
            if (to.x - at.x < 2.0f || to.y - at.y < 2.0f)
                continue;
            ImGui::PushID(edges);
            ImGui::SetCursorScreenPos(at);
            ImGui::SetNextItemAllowOverlap();
            ImGui::InvisibleButton("##edge", ImVec2(to.x - at.x, to.y - at.y));
            if (ImGui::IsItemHovered() || ImGui::IsItemActive())
                ImGui::SetMouseCursor(edges == 1 ? ImGuiMouseCursor_ResizeEW : edges == 2 ? ImGuiMouseCursor_ResizeNS : ImGuiMouseCursor_ResizeNWSE);
            if (ImGui::IsItemActivated()) {
                heldComment_ = comment.id;
                heldEdges_ = edges;
                heldSize_ = worldOf(comment.size);
                moved_ = false;
                pickedComments_ = { comment.id };
            }
            if (ImGui::IsItemDeactivated() && held && heldEdges_ == edges) {
                if (moved_)
                    (void) graph.editorSetComment(comment.id, comment.title, comment.position, comment.size, true);
                heldComment_.reset();
            }
            ImGui::PopID();
        }
        if (renamingComment_ == comment.id) {
            ImGui::SetCursorScreenPos(ImVec2(min.x + 6.0f * s, min.y + 4.0f * s));
            ImGui::SetNextItemWidth(std::max(dp(120.0f), max.x - min.x - 12.0f * s));
            if (focusRename_) {
                ImGui::SetKeyboardFocusHere();
                focusRename_ = false;
            }
            const auto entered = ImGui::InputText("##rename", renameBuffer_, sizeof(renameBuffer_),
                                                  ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
            const auto cancelled = ImGui::IsItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape);
            if (entered || ImGui::IsItemDeactivated()) {
                const auto title = cydaw::base::Text::fromUTF8(renameBuffer_);
                if (!cancelled && title != comment.title)
                    (void) graph.editorSetComment(comment.id, title, comment.position, comment.size, true);
                renamingComment_.reset();
            }
        } else if (s > 0.12f) {
            // Read from afar, the names of the comments are what is left.
            ImGui::PushFont(theme::boldFont(), ui::currentFontBase() * std::clamp(view_->zoom, 0.75f, 1.6f));
            ui::clippedText(list, ImVec2(min.x + 9.0f * s, min.y + std::max(2.0f, (headerHeight - ImGui::GetFontSize()) * 0.5f)),
                            max.x - min.x - 18.0f * s, theme::brighter(colour, 0.35f), comment.title.toRawUTF8());
            ImGui::PopFont();
        }
        ImGui::PopID();
    }
}

void GraphEditor::commentMenu(GraphSlot& slot)
{
    if (!ImGui::BeginPopup("##commentMenu"))
        return;
    auto& graph = slot.graph();
    const auto comments = graph.editorComments();
    const auto comment = std::ranges::find_if(comments, [this](const auto& item) { return contextComment_ == item.id; });
    if (comment == comments.end()) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    if (ImGui::MenuItem(L("Renommer", "Rename"), L("Double-clic", "Double click"))) {
        renamingComment_ = comment->id;
        focusRename_ = true;
        std::snprintf(renameBuffer_, sizeof(renameBuffer_), "%s", comment->title.toRawUTF8());
    }
    ImGui::Separator();
    static constexpr std::uint32_t colours[] = { 0xff4f8dff, 0xff31b8a6, 0xff63b84a, 0xffd9a531, 0xffe0703a, 0xffd64f6a, 0xffa565e0, 0xff8a93a3 };
    for (std::size_t index = 0; index < std::size(colours); ++index) {
        const cydaw::base::Colour colour(colours[index]);
        ImGui::PushID(static_cast<int>(index));
        if (index % 4 != 0)
            ImGui::SameLine();
        if (ui::colourChip("##colour", toImColour(colour), ImVec2(dp(34.0f), dp(24.0f))))
            (void) graph.editorSetCommentColour(comment->id, colour);
        ImGui::PopID();
    }
    ImGui::Separator();
    if (ImGui::MenuItem(L("Choisir ses cartes", "Pick its cards"))) {
        const auto inside = cardsIn(*comment);
        selection_ = { inside.begin(), inside.end() };
        pickedComments_.clear();
    }
    if (ImGui::MenuItem(L("Supprimer le commentaire", "Delete the comment"), L("Suppr", "Del"))) {
        (void) graph.editorRemoveComment(comment->id);
        pickedComments_.erase(comment->id);
    }
    if (ImGui::MenuItem(L("Supprimer avec ses cartes", "Delete with its cards"))) {
        const auto inside = cardsIn(*comment);
        const app::GraphDocument::EditorGroup one(graph);
        if (!inside.empty())
            graph.editorRemoveNodes(inside);
        (void) graph.editorRemoveComment(comment->id);
        selection_.clear();
        pickedComments_.clear();
    }
    ImGui::EndPopup();
}

// ---- Menus and keys --------------------------------------------------------------------------------

void GraphEditor::nodeContextMenu(GraphSlot& slot)
{
    if (!ImGui::BeginPopup("##nodeMenu"))
        return;
    auto& graph = slot.graph();
    const auto nodes = graph.editorNodes();
    const auto found = std::ranges::find_if(nodes, [this](const auto& n) { return contextNode_ == n.id; });
    if (found == nodes.end()) {
        ImGui::EndPopup();
        return;
    }
    ImGui::TextDisabled("%s", found->title.toRawUTF8());
    ImGui::Separator();
    if (found->composite
        && ImGui::MenuItem(inWorkshop() ? L("Ouvrir (éditer son graphe)", "Open (edit its graph)")
                                        : L("Éditer dans l'atelier", "Edit in the workshop"),
                           L("Double-clic", "Double click")))
        pendingEnter_ = found->id;
    if (!showingModulation_) {
        const auto heard = studio_.listening().slot == &slot && studio_.listening().node == found->id;
        if (ImGui::MenuItem(heard ? L("Réentendre tout le graphe", "Hear the whole graph again") : L("Écouter cette carte seule", "Hear this card alone"), "S"))
            listen(slot, found->id);
    }
    if (!found->boundary) {
        if (ImGui::MenuItem(found->bypassed ? L("Rallumer", "Switch back on") : L("Éteindre (le son passe sans elle)", "Switch off (the sound goes through)"), "B"))
            bypassSelection(graph);
        if (ImGui::MenuItem(L("Réunir en un périphérique", "Make one device of them"), "Ctrl+G"))
            groupSelection(slot);
        if (!showingModulation_) {
            const auto function = app::GraphDocument::isFunctionKey(found->typeKey);
            if (selection_.size() < 2 && function) {
                if (ImGui::MenuItem(L("Faire de celle-ci la sienne", "Make this one its own")))
                    (void) graph.editorMakeFunctionOwn(found->id);
                ui::tooltip(L("Cette carte garde son graphe et ne suit plus les autres.", "This card keeps its graph and no longer follows the others."));
                if (const auto kept = studio_.function(found->typeKey))
                    libraryActions(*kept);
            } else if (ImGui::MenuItem(L("En faire une fonction…", "Make it a function…"), "Ctrl+Shift+G")) {
                makeFunction(slot);
            }
        }
        if (ImGui::MenuItem(L("Renommer", "Rename"), "F2"))
            startRename(*found);
        ImGui::Separator();
        if (ImGui::MenuItem(L("Couper", "Cut"), "Ctrl+X")) {
            copySelection(graph);
            removeSelection(graph, false);
        }
        if (ImGui::MenuItem(L("Copier", "Copy"), "Ctrl+C"))
            copySelection(graph);
        if (ImGui::MenuItem(L("Dupliquer", "Duplicate"), "Ctrl+D")) {
            const auto copies = graph.editorDuplicate({ selection_.begin(), selection_.end() });
            selection_ = { copies.begin(), copies.end() };
        }
    }
    ImGui::Separator();
    if (!found->ports.empty() && ImGui::MenuItem(L("Garder son signal en vue", "Keep its signal in view"), "P"))
        if (const auto socket = socketInHand())
            toggleProbe(graph, socket->first, socket->second);
    if (selection_.size() > 1 && ImGui::MenuItem(L("Ranger ces cartes", "Tidy these cards"), "A"))
        arrangeCards(slot);
    alignMenu(graph);
    if (ImGui::MenuItem(L("Commenter", "Comment"), "C"))
        commentSelection(graph);
    if (!found->boundary && ImGui::MenuItem(found->collapsed ? L("Déplier", "Expand") : L("Replier", "Collapse")))
        graph.editorSetCollapsed(found->id, !found->collapsed);
    if (found->alias.isNotEmpty() && ImGui::MenuItem(L("Nom d'origine", "Original name")))
        graph.editorSetAlias(found->id, {});
    ImGui::Separator();
    if (!found->boundary) {
        if (ImGui::MenuItem(L("Supprimer", "Delete"), L("Suppr", "Del")))
            removeSelection(graph, false);
        if (ImGui::MenuItem(L("Supprimer en gardant le lien", "Delete, keeping the link"), L("Maj+Suppr", "Shift+Del")))
            removeSelection(graph, true);
        ui::tooltip(L("Ce qui entrait dans la carte est relié à ce qu'elle alimentait.", "What fed the card is connected to what it fed."));
    } else {
        ImGui::TextDisabled("%s", L("Entrée ou sortie de la piste : toujours présente.", "Track input or output: always present."));
    }
    ImGui::EndPopup();
}

void GraphEditor::handleKeys(GraphSlot& slot)
{
    auto& io = ImGui::GetIO();
    if (io.WantTextInput || renaming_ || renamingComment_ || wire_ || movingNodes_ || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
        return;
    auto& graph = slot.graph();
    const auto pressed = [](const ImGuiKey key) { return ImGui::IsKeyPressed(key, false); };
    const auto plain = !io.KeyCtrl && !io.KeyShift && !io.KeyAlt;
    const auto shift = io.KeyShift && !io.KeyCtrl && !io.KeyAlt;
    // Tab is the palette's here, not a step to the next button.
    ImGui::SetKeyOwner(ImGuiKey_Tab, ImGui::GetID("##graphKeys"));
    if (pressed(ImGuiKey_Tab))
        openSearch(ImGui::IsMousePosValid() ? io.MousePos : ImVec2((canvasMin_.x + canvasMax_.x) * 0.5f, canvasMin_.y + dp(60.0f)),
                   std::nullopt);
    if (pressed(ImGuiKey_Delete) || pressed(ImGuiKey_Backspace))
        removeSelection(graph, io.KeyShift);
    if (io.KeyCtrl) {
        if (pressed(ImGuiKey_D) && !selection_.empty()) {
            const auto copies = graph.editorDuplicate({ selection_.begin(), selection_.end() });
            selection_ = { copies.begin(), copies.end() };
        }
        if (pressed(ImGuiKey_A)) {
            for (const auto& node : scene_.nodes())
                selection_.insert(node.id);
            for (const auto& comment : scene_.comments())
                pickedComments_.insert(comment.id);
        }
        if (pressed(ImGuiKey_C) || pressed(ImGuiKey_X)) {
            copySelection(graph);
            if (ImGui::IsKeyDown(ImGuiKey_X) && !selectedWire_)
                removeSelection(graph, false);
        }
        if (pressed(ImGuiKey_V))
            paste(graph);
        if (pressed(ImGuiKey_G)) {
            if (io.KeyShift)
                makeFunction(slot);
            else
                groupSelection(slot);
        }
        if (pressed(ImGuiKey_F))
            openFind();
    }
    if (plain) {
        if (pressed(ImGuiKey_F)) {
            // The cards picked, else all of them; F again, however small.
            const auto picked = !selection_.empty();
            view_->whole = !picked && !view_->whole && view_->framed && !view_->touched;
            frameAll(picked, view_->whole);
            view_->touched = picked;
        }
        if (pressed(ImGuiKey_A))
            arrangeCards(slot);
        if (pressed(ImGuiKey_C))
            commentSelection(graph);
        if (pressed(ImGuiKey_Q))
            align(graph, Align::level);
        if (pressed(ImGuiKey_P))
            if (const auto socket = socketInHand())
                toggleProbe(graph, socket->first, socket->second);
        if (pressed(ImGuiKey_N)) {
            // The cable pointed at, picked, or those of the output pointed at.
            if (hoveredWire_ != nullptr)
                nameCable(*hoveredWire_->cable);
            else if (hoveredName_ || selectedWire_)
                nameCable(hoveredName_ ? *hoveredName_ : *selectedWire_);
            else if (hoveredSocket_ && !hoveredSocket_->second)
                for (const auto& cable : scene_.cables())
                    if (cable.source == hoveredSocket_->first.node && cable.sourcePort == hoveredSocket_->first.port) {
                        nameCable(cable);
                        nameAll_ = true;
                        break;
                    }
        }
        if (pressed(ImGuiKey_B) && !selection_.empty())
            bypassSelection(graph);
        if (pressed(ImGuiKey_S) && !showingModulation_) {
            if (selection_.size() == 1)
                listen(slot, *selection_.begin());
            else if (studio_.listening().slot == &slot)
                studio_.stopListening();
        }
        if (pressed(ImGuiKey_F2) && !selection_.empty())
            if (const auto* card = scene_.card(*selection_.begin()); card != nullptr && !card->node->boundary)
                startRename(*card->node);
    }
    if (shift) {
        if (pressed(ImGuiKey_W))
            align(graph, Align::top);
        if (pressed(ImGuiKey_S))
            align(graph, Align::bottom);
        if (pressed(ImGuiKey_A))
            align(graph, Align::left);
        if (pressed(ImGuiKey_D))
            align(graph, Align::right);
    }
    if (pressed(ImGuiKey_Escape)) {
        // Nothing picked: out of the device open, one level up.
        if (selection_.empty() && pickedComments_.empty() && !selectedWire_ && inWorkshop())
            pendingLeave_ = std::max<std::size_t>(pendingLeave_, 1);
        selection_.clear();
        pickedComments_.clear();
        selectedWire_.reset();
    }
}

void GraphEditor::gestureList()
{
    if (!ImGui::BeginPopup("##gestures"))
        return;
    const auto section = [](const char* title) {
        ImGui::Spacing();
        ui::sectionTitle(title);
    };
    const auto line = [](const char* keys, const char* what) {
        ImGui::TextColored(theme::vec(theme::palette().text), "%s", keys);
        ImGui::SameLine(dp(190.0f));
        ImGui::TextDisabled("%s", what);
    };
    section(L("Vue", "View"));
    line(L("Molette", "Wheel"), L("zoomer autour du pointeur", "zoom around the pointer"));
    line(L("Glisser le fond", "Drag the background"), L("déplacer la vue", "move the view"));
    line("Ctrl+F", L("trouver une carte, un réglage, un commentaire", "find a card, a setting, a comment"));
    line("F", L("voir les cartes choisies, ou toutes ; encore F : le graphe entier", "see the cards picked, or all; F again: the whole graph"));
    section(L("Nœuds", "Nodes"));
    line(L("Tab, double-clic, clic droit", "Tab, double click, right click"), L("chercher un nœud", "search a node"));
    line(L("Ctrl+glisser", "Ctrl+drag"), L("choisir dans un cadre", "pick in a box"));
    line("Ctrl+C / X / V / D", L("copier, couper, coller, dupliquer", "copy, cut, paste, duplicate"));
    line(L("Poser sur un câble", "Drop on a cable"), L("mettre la carte sur ce câble", "put the card on that cable"));
    line(L("Maj+Suppr", "Shift+Del"), L("supprimer en gardant le lien", "delete, keeping the link"));
    line("B", L("éteindre ou rallumer", "switch off or back on"));
    line("S", L("écouter cette carte seule", "hear this card alone"));
    line("F2, Ctrl+G", L("renommer, réunir en un périphérique", "rename, make one device"));
    line("Ctrl+Shift+G", L("faire une fonction, la même partout", "make a function, the same everywhere"));
    line("P", L("garder en vue le signal d'une prise ou d'un câble", "keep a socket's or a cable's signal in view"));
    section(L("Câbles", "Cables"));
    line(L("Glisser dans le vide", "Drag into the void"), L("choisir ce qu'on y branche", "choose what to plug there"));
    line(L("Glisser le câble", "Drag the cable"), L("le courber ; double-clic : ajouter ou ôter un point", "bend it; double click: add or remove a point"));
    line(L("Ctrl+glisser une prise", "Ctrl+drag a socket"), L("déplacer tous ses câbles", "move all its cables"));
    line(L("Alt+clic", "Alt+click"), L("couper le câble, ou ceux d'une prise", "cut the cable, or a socket's"));
    line("N", L("dire un câble par un nom, sans ligne", "tell a cable by a name, without a line"));
    section(L("Rangement", "Tidying"));
    line("A", L("ranger les cartes choisies, ou toutes, selon le signal", "arrange the cards picked, or all, by signal flow"));
    line("Q", L("redresser les câbles des cartes choisies", "straighten the cables of the cards picked"));
    line(L("Maj+W / S / A / D", "Shift+W / S / A / D"), L("aligner en haut, en bas, à gauche, à droite", "align top, bottom, left, right"));
    line("C", L("mettre un commentaire autour des cartes choisies", "put a comment around the cards picked"));
    ImGui::EndPopup();
}

} // namespace cydaw::v2
