#include <cydaw/base/Utilities.h>
#include <cydaw/base/Text.h>
#include "GraphEditor.h"

#include "CardFiles.h"
#include "DeviceSignals.h"
#include "DeviceVisuals.h"

#include "GraphLayout.h"
#include <cyui/modules/Canvas.h>
#include "NodeTree.h"

#include "Icons.h"
#include "ImGuiHost.h"
#include "Theme.h"
#include "Widgets.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

namespace cydaw::v2 {

using ui::dp;
using ui::L;

namespace {

// The stored position of a card is a fraction of the v1 canvas; the editor
// works in world units of that canvas.
constexpr float kWorldX = graph_layout::worldX;
constexpr float kWorldY = graph_layout::worldY;
constexpr float kHeader = graph_layout::header;
constexpr float kPortRow = graph_layout::portRow;
constexpr float kKnobCellW = graph_layout::knobCellW;
constexpr float kKnobCellH = graph_layout::knobCellH;
constexpr float kSocket = 5.0f;
constexpr float kGridStep = 24.0f;

cydaw::base::Text fold(const cydaw::base::Text& text)
{
    auto out = text.toLowerCase();
    static const char* pairs[][2] = { { "é", "e" }, { "è", "e" }, { "ê", "e" }, { "ë", "e" }, { "à", "a" }, { "â", "a" },
                                      { "ä", "a" }, { "î", "i" }, { "ï", "i" }, { "ô", "o" }, { "ö", "o" }, { "ù", "u" },
                                      { "û", "u" }, { "ü", "u" }, { "ç", "c" } };
    for (const auto& pair : pairs)
        out = out.replace(cydaw::base::Text::fromUTF8(pair[0]), pair[1]);
    return out;
}

ImU32 toImColour(const cydaw::base::Colour colour)
{
    return IM_COL32(colour.getRed(), colour.getGreen(), colour.getBlue(), colour.getAlpha());
}

std::string valueFormat(const double minimum, const double maximum)
{
    const auto range = std::abs(maximum - minimum);
    if (range >= 200.0)
        return "%.0f";
    if (range >= 20.0)
        return "%.1f";
    return "%.2f";
}

bool isLogUnit(const cydaw::base::Text& unit, const double minimum)
{
    return minimum > 0.0 && (unit == "Hz" || unit == "ms" || unit == "s");
}

} // namespace

GraphEditor::GraphEditor(Studio& studio, UiState& state, ImGuiHost& host, DeviceSignals& signals, const Mode mode)
    : studio_(studio), state_(state), host_(host), signals_(signals), mode_(mode) {}

ImU32 GraphEditor::kindColour(const int kind)
{
    const auto& p = theme::palette();
    switch (kind) {
        case 0: return p.audio;
        case 1: return p.midi;
        case 2: return p.control;
        case 3: return p.modulation;
        default: return p.textDim;
    }
}

bool GraphEditor::simulatedHere(const GraphSlot& slot)
{
    simulated_ = inWorkshop() && studio_.simulatorActive() && &slot == studio_.workshopRoot();
    return simulated_;
}

float GraphEditor::scale() const
{
    return (view_ != nullptr ? view_->zoom : 1.0f) * ImGui::GetStyle().FontScaleDpi;
}

ImVec2 GraphEditor::worldToScreen(ImVec2 world) const
{
    const cyui::CanvasView view {{view_->scroll.x, view_->scroll.y}, scale()};
    return view.screen({world.x, world.y}, canvasMin_);
}
ImVec2 GraphEditor::screenToWorld(ImVec2 screen) const
{
    const cyui::CanvasView view {{view_->scroll.x, view_->scroll.y}, scale()};
    const auto world = view.world(screen, canvasMin_);
    return ImVec2(float(world.x), float(world.y));
}

ImVec2 GraphEditor::fractionToWorld(const cydaw::base::Point<float> fraction)
{
    return ImVec2(fraction.x * kWorldX, fraction.y * kWorldY);
}

cydaw::base::Point<float> GraphEditor::worldToFraction(const ImVec2 world)
{
    return { world.x / kWorldX, world.y / kWorldY };
}

// ---- Frame -----------------------------------------------------------------------------

FrameCost& GraphEditor::cost() noexcept
{
    static FrameCost cost;
    return cost;
}

void GraphEditor::draw()
{
    const FrameCost::Scope measured(cost());
    nodeMenuId_ = ImGui::GetID("##nodeMenu");
    searchMenuId_ = ImGui::GetID("##nodeSearch");
    deviceMenuId_ = ImGui::GetID("##newDevice");
    ioMenuId_ = ImGui::GetID("##ioMenu");
    cableMenuId_ = ImGui::GetID("##cableMenu");
    commentMenuId_ = ImGui::GetID("##commentMenu");
    std::optional<TrackRef> track;
    GraphSlot* slot = nullptr;
    if (inWorkshop()) {
        slot = studio_.workshopGraph();
        if (slot == nullptr) {
            ui::emptyState(L("Aucun périphérique ouvert", "No device open"),
                           L("Créez un effet ou un instrument, ou ouvrez un de vos périphériques.",
                             "Make an effect or an instrument, or open one of your devices."));
            return;
        }
    } else {
        if (!state_.selectedTrack) {
            ui::emptyState(L("Aucune piste sélectionnée", "No track selected"),
                           L("Sélectionnez une piste pour voir et éditer son graphe.", "Select a track to see and edit its graph."));
            return;
        }
        track = *state_.selectedTrack;
        slot = trackSlot(*track);
        if (slot == nullptr) {
            ui::emptyState(L("Pas de graphe", "No graph"), "");
            return;
        }
    }
    if (currentGraph_ != slot) {
        currentGraph_ = slot;
        selection_.clear();
        pickedComments_.clear();
        selectedWire_.reset();
        wire_.reset();
        renaming_.reset();
        renamingComment_.reset();
        heldComment_.reset();
        heldPoint_.reset();
        movingNodes_ = boxSelecting_ = false;
        addedRects_.clear();
        // What was listened to in the graph shown before is not any more.
        if (studio_.listening().slot != nullptr && studio_.listening().slot != slot)
            studio_.stopListening();
        // A device opened gets a view of its own, framed afresh (its slot
        // may reuse the address of one closed before).
        if (slot->owner() == GraphSlot::Owner::module || slot->owner() == GraphSlot::Owner::workshop)
            views_[slot] = {};
    }
    view_ = &views_[slot];
    drawToolbar(*slot, track);
    if (!inWorkshop() && showDetails_) {
        const auto space = ImGui::GetContentRegionAvail();
        const auto width = std::min(dp(340.0f), space.x * 0.38f);
        ImGui::BeginChild("##graphArea",ImVec2(std::max(60.0f,space.x-width-ImGui::GetStyle().ItemSpacing.x),space.y),0,
                          ImGuiWindowFlags_NoScrollbar|ImGuiWindowFlags_NoScrollWithMouse);
        drawCanvas(*slot,track); ImGui::EndChild(); ImGui::SameLine();
        ImGui::BeginChild("##graphDetails",ImVec2(width,space.y),ImGuiChildFlags_Borders);
        if (ImGui::BeginTabBar("##detailTabs")) {
            if (ImGui::BeginTabItem(L("Détails","Details"))) { drawDetails(); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem(L("Entrées / sorties","Inputs / outputs"))) { drawPorts(); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem(L("Préréglages", "Presets"))) { drawPrograms(); ImGui::EndTabItem(); }
            ImGui::EndTabBar();
        }
        ImGui::EndChild();
    } else drawCanvas(*slot, track);
    if (const auto popup = std::exchange(pendingPopup_, ImGuiID {}); popup != 0)
        ImGui::OpenPopup(popup);
    searchPopup(*slot, track);
    nodeContextMenu(*slot);
    newDeviceMenu(*slot, track);
    ioMenu(*slot);
    cableMenu(*slot);
    commentMenu(*slot);
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows))
        handleKeys(*slot);
    // Back out of devices, once the frame no longer draws their graphs.
    for (auto leave = std::exchange(pendingLeave_, 0); leave > 0; --leave)
        studio_.leaveWorkshopDevice();
    // A device made of a graph opens after the frame that asked for it: in
    // place inside the workshop, in the workshop from a track.
    if (const auto node = std::exchange(pendingEnter_, std::nullopt)) {
        if (inWorkshop()) {
            if (const auto entered = studio_.enterWorkshopDevice(*node); entered.failed()) {
                lastError_ = entered.getErrorMessage();
                lastErrorTime_ = ImGui::GetTime();
            }
        } else if (track) {
            state_.workshopRequest = WorkshopRequest { WorkshopRequest::Kind::trackDevice, *track, *node, {} };
            state_.bringToFront = Panel::workshop;
        }
    }
}

GraphSlot* GraphEditor::trackSlot(const TrackRef& track)
{
    showingModulation_ = false;
    if (state_.graphShowsModulation)
        if (auto* modulation = studio_.modulationGraphFor(track)) {
            showingModulation_ = true;
            return modulation;
        }
    return studio_.graphFor(track);
}

void GraphEditor::addNode(const cydaw::base::Text& typeKey)
{
    auto* slot = inWorkshop() ? studio_.workshopGraph() : (state_.selectedTrack ? trackSlot(*state_.selectedTrack) : nullptr);
    if (slot == nullptr || view_ == nullptr || currentGraph_ != slot)
        return;
    // Near the middle of the view, where no card is: tried along a spiral
    // of steps a card wide, the middle itself when the view is full.
    const auto zoom = view_->zoom;
    const ImVec2 size(dp(220.0f) * zoom, dp(190.0f) * zoom);
    const ImVec2 middle((canvasMin_.x + canvasMax_.x) * 0.5f - size.x * 0.5f, (canvasMin_.y + canvasMax_.y) * 0.5f - size.y * 0.5f);
    const auto free = [this, &size](const ImVec2 at) {
        if (at.x < canvasMin_.x || at.y < canvasMin_.y || at.x + size.x > canvasMax_.x || at.y + size.y > canvasMax_.y)
            return false;
        const auto over = [&](const ImVec2 min, const ImVec2 max) {
            return at.x < max.x + 12.0f && at.x + size.x > min.x - 12.0f && at.y < max.y + 12.0f && at.y + size.y > min.y - 12.0f;
        };
        return std::ranges::none_of(scene_.cards(), [&over](const Card& card) { return over(card.min, card.max); })
               && std::ranges::none_of(addedRects_, [&over](const auto& rect) { return over(rect.first, rect.second); });
    };
    auto at = middle;
    auto found = free(at);
    for (auto ring = 1; ring < 8 && !found; ++ring)
        for (auto dx = -ring; dx <= ring && !found; ++dx)
            for (auto dy = -ring; dy <= ring && !found; ++dy) {
                if (std::max(std::abs(dx), std::abs(dy)) != ring)
                    continue;
                const ImVec2 candidate(middle.x + static_cast<float>(dx) * size.x * 0.6f, middle.y + static_cast<float>(dy) * size.y * 0.6f);
                if (free(candidate)) {
                    at = candidate;
                    found = true;
                }
            }
    if (!found) {
        const auto step = dp(28.0f) * static_cast<float>(addedInPlace_++ % 6);
        at = ImVec2(middle.x + step, middle.y + step);
    }
    if (const auto id = slot->graph().editorAddNode(typeKey, worldToFraction(screenToWorld(at))); id != 0) {
        selection_ = { id };
        addedRects_.push_back({ at, ImVec2(at.x + size.x, at.y + size.y) });
    }
}

void GraphEditor::addBoundary(GraphSlot& slot, const cydaw::base::Text& typeKey, const bool input)
{
    // At the edge of what is there: inputs on the left, outputs on the
    // right, under those of their side.
    auto& graph = slot.graph();
    auto left = 1.0f;
    auto right = 0.0f;
    auto lowest = 0.0f;
    auto found = false;
    for (const auto& node : graph.editorNodes()) {
        left = std::min(left, node.position.x);
        right = std::max(right, node.position.x);
        const auto sideMatches = input ? (node.typeKey.contains("-input") || node.typeKey == "midi-input")
                                       : (node.typeKey.contains("-output") || node.typeKey == "master");
        if (node.boundary && sideMatches) {
            lowest = std::max(lowest, node.position.y);
            found = true;
        }
    }
    const cydaw::base::Point<float> at(input ? std::max(0.0f, left - (found ? 0.0f : 0.12f)) : std::min(0.95f, right + (found ? 0.0f : 0.12f)),
                                found ? std::min(0.92f, lowest + 0.16f) : 0.3f);
    if (const auto id = graph.editorAddNode(typeKey, at); id != 0)
        selection_ = { id };
    else {
        lastError_ = ui::Ls("Cette entrée ou sortie n'a pas pu être ajoutée", "This input or output could not be added");
        lastErrorTime_ = ImGui::GetTime();
    }
}

void GraphEditor::ioMenu(GraphSlot& slot)
{
    if (!ImGui::BeginPopup("##ioMenu"))
        return;
    ImGui::TextDisabled("%s", L("Entrées et sorties du périphérique", "The device's inputs and outputs"));
    ImGui::Separator();
    const auto widths = [&](const bool input) {
        const auto key = [input](const int channels) {
            return cydaw::base::Text(input ? "graph-audio-input-" : "graph-audio-output-") + cydaw::base::Text(channels);
        };
        if (ImGui::MenuItem("Mono"))
            addBoundary(slot, key(1), input);
        if (ImGui::MenuItem(L("Stéréo", "Stereo")))
            addBoundary(slot, key(2), input);
        for (const auto channels : { 3, 4, 5, 6, 8 })
            if (ImGui::MenuItem((cydaw::base::Text(channels) + ui::Ls(" canaux", " channels")).toRawUTF8()))
                addBoundary(slot, key(channels), input);
    };
    if (ImGui::BeginMenu(L("Entrée audio", "Audio input"))) {
        widths(true);
        ImGui::EndMenu();
    }
    ui::tooltip(L("Une de plus pour un sidechain, ou plusieurs sons à mélanger.", "One more for a sidechain, or several sounds to mix."));
    if (ImGui::BeginMenu(L("Sortie audio", "Audio output"))) {
        widths(false);
        ImGui::EndMenu();
    }
    ImGui::Separator();
    if (ImGui::MenuItem(L("Entrée MIDI", "MIDI input")))
        addBoundary(slot, "graph-midi-input", true);
    if (ImGui::MenuItem(L("Sortie MIDI", "MIDI output")))
        addBoundary(slot, "graph-midi-output", false);
    ImGui::Separator();
    if (ImGui::MenuItem(L("Entrée de contrôle (valeur, LFO…)", "Control input (value, LFO…)")))
        addBoundary(slot, "graph-value-input", true);
    ui::tooltip(L("Une prise sur la carte du périphérique, où brancher un LFO ou une macro de l'extérieur.",
                  "A socket on the device's card, to plug an LFO or a macro in from outside."));
    if (ImGui::MenuItem(L("Sortie de contrôle", "Control output")))
        addBoundary(slot, "graph-value-output", false);
    ImGui::EndPopup();
}

void GraphEditor::groupSelection(GraphSlot& slot)
{
    if (selection_.empty())
        return;
    cydaw::base::Text error;
    const auto card = studio_.createDeviceFromSelection(slot, { selection_.begin(), selection_.end() }, {}, error);
    if (card == 0) {
        lastError_ = error;
        lastErrorTime_ = ImGui::GetTime();
    } else {
        selection_ = { card };
    }
}

void GraphEditor::newDeviceMenu(GraphSlot& slot, const std::optional<TrackRef>& track)
{
    if (!ImGui::BeginPopup("##newDevice"))
        return;
    ImGui::TextDisabled("%s", L("Périphériques faits d'un graphe", "Devices made of a graph"));
    ImGui::Separator();
    ImGui::BeginDisabled(selection_.empty());
    if (ImGui::MenuItem(L("Réunir les cartes choisies en un périphérique", "Make one device of the cards picked"), "Ctrl+G"))
        groupSelection(slot);
    ImGui::EndDisabled();
    if (!inWorkshop() && track) {
        if (track->midi && ImGui::MenuItem(L("Éditer l'instrument dans l'atelier", "Edit the instrument in the workshop"))) {
            state_.workshopRequest = WorkshopRequest { WorkshopRequest::Kind::trackDevice, *track, 0, {} };
            state_.bringToFront = Panel::workshop;
        }
        if (ImGui::MenuItem(L("Ouvrir l'atelier de périphériques", "Open the device workshop")))
            state_.bringToFront = Panel::workshop;
    }
    // Effects of My devices go in here; an instrument takes a whole track.
    const auto devices = studio_.libraryDevices();
    if (!devices.empty() && track) {
        ImGui::Separator();
        ImGui::TextDisabled("%s", L("Mes périphériques", "My devices"));
        for (const auto& device : devices) {
            ImGui::BeginDisabled(device.instrument && !track->midi);
            if (ImGui::MenuItem(device.name.toRawUTF8(), device.instrument ? L("remplace l'instrument", "replaces the instrument") : nullptr)) {
                if (const auto inserted = studio_.insertLibraryDevice(*track, device.file); inserted.failed()) {
                    lastError_ = inserted.getErrorMessage();
                    lastErrorTime_ = ImGui::GetTime();
                }
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered() && device.description.isNotEmpty())
                ImGui::SetTooltip("%s", device.description.toRawUTF8());
        }
    }
    ImGui::EndPopup();
}

void GraphEditor::drawToolbar(GraphSlot& slot, const std::optional<TrackRef>& track)
{
    const auto& p = theme::palette();
    auto& graph = slot.graph();
    const auto height = ImGui::GetFrameHeight();
    if (track) {
        const auto chip = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(chip.x, chip.y + height * 0.2f), ImVec2(chip.x + dp(4.0f), chip.y + height * 0.8f),
                                                  theme::fromArgb(studio_.trackColour(*track)), dp(2.0f));
        ImGui::Dummy(ImVec2(dp(6.0f), height));
        ImGui::SameLine(0.0f, dp(4.0f));
        ImGui::AlignTextToFramePadding();
        ImGui::PushFont(theme::boldFont(), 0.0f);
        ImGui::TextUnformatted(studio_.trackName(*track).toRawUTF8());
        ImGui::PopFont();
        ImGui::SameLine();
        if (track->midi || track->master) {
            ImGui::TextDisabled("%s", track->midi ? L("instrument", "instrument") : L("effets audio", "audio effects"));
        } else {
            // Its sound, or the value graph that moves its parameters.
            auto sound = !showingModulation_;
            if (ui::toggle(L("Son", "Sound"), &sound, theme::palette().accent))
                state_.graphShowsModulation = false;
            ui::tooltip(L("Le graphe du son de la piste : ses effets", "The track's sound graph: its effects"));
            ImGui::SameLine(0.0f, dp(2.0f));
            auto modulation = showingModulation_;
            if (ui::toggle(L("Modulation", "Modulation"), &modulation, theme::palette().modulation))
                state_.graphShowsModulation = true;
            ui::tooltip(L("Le graphe de modulation de la piste : LFO, macros, calculs et logique dont la sortie module les "
                          "paramètres choisis dans l'Inspecteur (Modulation)",
                          "The track's modulation graph: LFOs, macros, arithmetic and logic whose output modulates the "
                          "parameters picked in the Inspector (Modulation)"));
            if (showingModulation_) {
                ImGui::SameLine();
                const auto output = studio_.modulationOutput(*track);
                ImGui::TextDisabled("%s %+.2f", L("sortie", "output"), output);
            }
        }
    } else {
        // In the workshop: where in the device, and the way back out.
        const auto trail = studio_.workshop().trail;
        ImGui::BeginDisabled(trail.size() < 2);
        if (ui::iconButton(icon::back, L("Revenir au niveau du dessus (Échap)", "Back one level (Esc)")))
            pendingLeave_ = 1;
        ImGui::EndDisabled();
        for (std::size_t level = 0; level < trail.size(); ++level) {
            ImGui::SameLine(0.0f, dp(4.0f));
            if (level > 0) {
                ImGui::TextDisabled("%s", icon::chevronRight);
                ImGui::SameLine(0.0f, dp(4.0f));
            }
            ImGui::PushID(static_cast<int>(level));
            const auto name = trail[level].isNotEmpty() ? trail[level] : ui::Ls("Périphérique", "Device");
            if (level + 1 == trail.size()) {
                ImGui::AlignTextToFramePadding();
                ImGui::PushFont(theme::boldFont(), 0.0f);
                ImGui::TextUnformatted(name.toRawUTF8());
                ImGui::PopFont();
            } else if (ImGui::SmallButton(name.toRawUTF8())) {
                pendingLeave_ = trail.size() - level - 1;
            }
            ImGui::PopID();
        }
    }

    ui::toolbarSeparator();
    if (ui::iconButton(icon::add, L("Ajouter un nœud (Tab, double-clic ou clic droit)", "Add a node (Tab, double click or right click)")))
        openSearch(ImVec2((canvasMin_.x + canvasMax_.x) * 0.5f, (canvasMin_.y + canvasMax_.y) * 0.4f), std::nullopt);
    if (!showingModulation_) {
        ImGui::SameLine(0.0f, dp(2.0f));
        if (ui::iconButton(icon::library, L("Périphériques faits d'un graphe : réunir des cartes, Mes périphériques, l'atelier",
                                            "Devices made of a graph: group cards, My devices, the workshop")))
            ImGui::OpenPopup(deviceMenuId_);
    }
    if (inWorkshop()) {
        ImGui::SameLine(0.0f, dp(2.0f));
        if (ui::iconButton(icon::connect, L("Entrées et sorties : audio (mono, stéréo, plusieurs), MIDI, contrôle",
                                            "Inputs and outputs: audio (mono, stereo, several), MIDI, control")))
            ImGui::OpenPopup(ioMenuId_);
    }
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ui::iconButton(icon::grid, L("Ranger selon le signal (A)", "Arrange by signal flow (A)")))
        arrangeCards(slot);
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ui::iconButton(icon::fullScreen, L("Tout voir (F)", "Frame all (F)"))) {
        view_->whole = false;
        view_->framed = false;
        view_->touched = false;
    }
    ImGui::SameLine(0.0f, dp(2.0f));
    // A track's, as the keys: the last thing done in the session. The
    // workshop's device has a history of its own.
    const auto ofSession = !inWorkshop();
    ImGui::BeginDisabled(ofSession ? !state_.canUndo : !graph.editorCanUndo());
    if (ui::iconButton(icon::undo, L("Annuler (Ctrl+Z)", "Undo (Ctrl+Z)"))) {
        if (ofSession)
            state_.undoRequest = false;
        else
            (void) graph.editorUndo();
    }
    ImGui::EndDisabled();
    ImGui::SameLine(0.0f, dp(2.0f));
    ImGui::BeginDisabled(ofSession ? !state_.canRedo : !graph.editorCanRedo());
    if (ui::iconButton(icon::redo, L("Rétablir (Ctrl+Y)", "Redo (Ctrl+Y)"))) {
        if (ofSession)
            state_.undoRequest = true;
        else
            (void) graph.editorRedo();
    }
    ImGui::EndDisabled();
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ui::iconButton(icon::view, L("Mini-carte", "Minimap"), showMinimap_))
        showMinimap_ = !showMinimap_;
    ImGui::SameLine(0.0f, dp(2.0f));
    if (ui::iconButton(icon::keyboard, L("Gestes et raccourcis du graphe", "The graph's gestures and shortcuts")))
        ImGui::OpenPopup("##gestures");
    gestureList();
    ImGui::SameLine();
    ImGui::TextDisabled("%d %%", static_cast<int>(std::round(view_->zoom * 100.0f)));

    ImGui::SameLine();
    if (ImGui::Button(L("Préréglages", "Presets")))
        ImGui::OpenPopup("##graphPrograms");
    ImGui::SetNextWindowSize(ImVec2(dp(390), dp(430)), ImGuiCond_Appearing);
    if (ImGui::BeginPopup("##graphPrograms")) {
        drawPrograms();
        ImGui::EndPopup();
    }

    // Compilation state, on the right.
    const auto silent = slot.problem().kind == GraphSlot::Problem::Kind::silent;
    const auto error = silent ? slot.problem().message
                       : slot.held() ? ui::Ls("Le son d'avant continue. ", "The sound from before goes on. ") + slot.problem().message
                                     : slot.lastCompileError();
    const auto refused = lastError_.isNotEmpty() && ImGui::GetTime() - lastErrorTime_ < 5.0;
    const auto message = refused ? lastError_ : error;
    const auto text = message.isNotEmpty() ? message
                      : showingModulation_ ? ui::Ls("Modulation : sa sortie bouge les paramètres choisis",
                                                     "Modulation: its output moves the parameters picked")
                                           : ui::Ls("Graphe compilé", "Graph compiled");
    const auto width = std::min(dp(360.0f), ImGui::CalcTextSize(text.toRawUTF8()).x + dp(24.0f));
    ImGui::SameLine(std::max(ImGui::GetCursorPosX() + dp(8.0f), ImGui::GetWindowWidth() - width - ImGui::GetStyle().WindowPadding.x));
    const auto origin = ImGui::GetCursorScreenPos();
    const auto warning = silent && !refused ? p.warn : p.record;
    const auto colour = message.isNotEmpty() ? warning : p.play;
    auto* list = ImGui::GetWindowDrawList();
    list->AddCircleFilled(ImVec2(origin.x + dp(6.0f), origin.y + height * 0.5f), dp(3.5f), colour);
    ui::clippedText(list, ImVec2(origin.x + dp(14.0f), origin.y + (height - ImGui::GetFontSize()) * 0.5f), width - dp(16.0f),
                    message.isNotEmpty() ? warning : p.textDim, text.toRawUTF8());
    ImGui::Dummy(ImVec2(width, height));
    if (ImGui::IsItemHovered() && message.isNotEmpty())
        ImGui::SetTooltip("%s", message.toRawUTF8());
}

void GraphEditor::readScene(const GraphSlot& slot)
{
    // Value inputs nothing feeds stay out of the way, except while a control
    // cable looks for somewhere to land.
    scene_.read(slot, (wire_ && wire_->kind == 2 && wire_->fromOutput) || (searchWire_ && searchWire_->kind == 2));
}

void GraphEditor::moveView(const bool canvasActive)
{
    auto& io = ImGui::GetIO();
    const auto s = scale();
    const auto mouse = io.MousePos;
    // The wheel zooms anywhere on the canvas, around the pointer, except over
    // a knob, where it turns the knob.
    const auto wheelOverKnob = knobHovered_;
    knobHovered_ = false;
    if (ImGui::IsWindowHovered() && !wheelOverKnob && io.MouseWheel != 0.0f) {
        const auto from = view_->zoomTarget > 0.0f ? view_->zoomTarget : view_->zoom;
        view_->zoomTarget = std::clamp(from * std::pow(1.12f, std::clamp(io.MouseWheel, -4.0f, 4.0f)), 0.1f, 2.5f);
        view_->zoomAnchor = mouse;
        view_->zoomWorld = screenToWorld(mouse);
        view_->touched = true;
    }
    if (view_->zoomTarget > 0.0f) {
        const auto reached = std::abs(view_->zoomTarget - view_->zoom) < view_->zoomTarget * 0.004f;
        view_->zoom = reached ? view_->zoomTarget
                              : view_->zoom + (view_->zoomTarget - view_->zoom) * (1.0f - std::exp(-std::min(io.DeltaTime, 0.1f) * 30.0f));
        const auto now = screenToWorld(view_->zoomAnchor);
        view_->scroll.x += view_->zoomWorld.x - now.x;
        view_->scroll.y += view_->zoomWorld.y - now.y;
        if (reached)
            view_->zoomTarget = 0.0f;
        host_.wake(3);
    }
    // The hand: a left drag begun on the empty canvas, a right drag (a
    // right click that does not move still opens the search), the middle
    // button, or Space held.
    if (grabbing_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
        grabbing_ = false;
    const auto spacePan = ImGui::IsKeyDown(ImGuiKey_Space) && canvasActive && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const auto rightPan = canvasActive && ImGui::IsMouseDragging(ImGuiMouseButton_Right, 4.0f);
    const auto grabPan = grabbing_ && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f);
    panning_ = (canvasActive && ImGui::IsMouseDown(ImGuiMouseButton_Middle)) || spacePan || rightPan || grabPan;
    if (panning_) {
        view_->zoomTarget = 0.0f;
        view_->scroll.x -= io.MouseDelta.x / s;
        view_->scroll.y -= io.MouseDelta.y / s;
        view_->touched = true;
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    }
    // Something held against an edge of the canvas takes the view along.
    if ((wire_ || movingNodes_ || boxSelecting_ || heldComment_ || heldPoint_) && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 12.0f)) {
        const auto reach = dp(18.0f);
        const auto push = [reach](const float at, const float low, const float high) {
            return at < low + reach ? std::max(-1.0f, (at - low - reach) / reach) : at > high - reach ? std::min(1.0f, (at - high + reach) / reach) : 0.0f;
        };
        const ImVec2 by(push(mouse.x, canvasMin_.x, canvasMax_.x), push(mouse.y, canvasMin_.y, canvasMax_.y));
        if (by.x != 0.0f || by.y != 0.0f) {
            const auto speed = dp(700.0f) * std::min(io.DeltaTime, 0.05f) / s;
            view_->scroll.x += by.x * speed;
            view_->scroll.y += by.y * speed;
            view_->touched = true;
            host_.wake(2);
        }
    }
}

void GraphEditor::drawCanvas(GraphSlot& slot, const std::optional<TrackRef>& track)
{
    const auto& p = theme::palette();
    auto& graph = slot.graph();

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, p.bg0);
    const auto open = ImGui::BeginChild("##graphCanvas", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,
                                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
                                            | ImGuiWindowFlags_NoMove);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (!open) {
        ImGui::EndChild();
        return;
    }
    canvasMin_ = ImGui::GetCursorScreenPos();
    const auto size = ImGui::GetContentRegionAvail();
    canvasMax_ = ImVec2(canvasMin_.x + size.x, canvasMin_.y + size.y);
    const auto sized = size.x > 50.0f && size.y > 50.0f;
    auto* list = ImGui::GetWindowDrawList();

    readScene(slot);
    if (!view_->tidied && sized) {
        view_->tidied = true;
        const auto fit = frameAll(false);
        // Cards drawn over one another (a layout made for smaller cards).
        const auto& cards = scene_.cards();
        auto overlapping = false;
        for (std::size_t i = 0; i < cards.size() && !overlapping; ++i)
            for (std::size_t j = i + 1; j < cards.size() && !overlapping; ++j) {
                const auto a = fractionToWorld(cards[i].node->position);
                const auto b = fractionToWorld(cards[j].node->position);
                const auto overlapX = std::min(a.x + cards[i].size.x, b.x + cards[j].size.x) - std::max(a.x, b.x);
                const auto overlapY = std::min(a.y + cards[i].size.y, b.y + cards[j].size.y) - std::max(a.y, b.y);
                overlapping = overlapX > 12.0f && overlapY > 12.0f;
            }
        // CyDAW 1 stored positions against a canvas of any width: spread
        // that far, the cards would be unreadable. Ctrl+Z restores them.
        if ((fit < 0.55f || overlapping) && cards.size() > 1 && scene_.comments().empty()) {
            graph_layout::arrange(graph);
            readScene(slot);
            view_->framed = false;
        }
    }
    const auto sizeChanged = std::abs(size.x - view_->framedSize.x) > 2.0f || std::abs(size.y - view_->framedSize.y) > 2.0f;
    if ((!view_->framed || (!view_->touched && sizeChanged)) && sized) {
        frameAll(false, view_->whole);
        view_->framed = true;
        view_->framedSize = size;
    }

    // Under everything, the canvas's own input; then the view it moves.
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##canvas", ImVec2(std::max(1.0f, size.x), std::max(1.0f, size.y)),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const auto canvasHovered = ImGui::IsItemHovered();
    const auto canvasActive = ImGui::IsItemActive();
    // A node type dragged from the palette lands where it drops, on the cable
    // under it when it goes on one.
    std::optional<cydaw::base::Text> dragged;
    auto dropped = false;
    if (ImGui::BeginDragDropTarget()) {
        if (const auto* payload = ImGui::AcceptDragDropPayload(nodeTypePayload, ImGuiDragDropFlags_AcceptBeforeDelivery);
            payload != nullptr && payload->DataSize > 0) {
            dragged = cydaw::base::Text::fromUTF8(static_cast<const char*>(payload->Data), payload->DataSize - 1);
            dropped = payload->IsDelivery();
        }
        ImGui::EndDragDropTarget();
    }
    moveView(canvasActive);
    const auto s = scale();
    cyui::drawCanvasGrid({ canvasMin_, canvasMax_ }, cyui::CanvasView { { view_->scroll.x, view_->scroll.y }, s }, kGridStep);
    scene_.place({ canvasMin_, canvasMax_, view_->scroll, s });

    // What plays through the cards: a track's, or the workshop's device as
    // the simulator plays it (not the devices opened inside it).
    levels_ = true;
    if (track && !showingModulation_)
        signals_.update(*track, slot);
    else if (simulatedHere(slot))
        signals_.updateSimulation(slot);
    else
        levels_ = false;
    modulated_ = graph.editorModulatedParameters();

    const auto mouse = ImGui::GetIO().MousePos;
    // Under an open menu the cables neither light up nor say what they do.
    const auto menuOpen = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    hoveredWire_ = canvasHovered && !wire_ && !movingNodes_ && !boxSelecting_ && !panning_ && !heldComment_ && !menuOpen
                       ? scene_.wireAt(mouse, dp(7.0f))
                       : nullptr;
    if (movingNodes_ && moved_ && selection_.size() == 1 && pickedComments_.empty()) {
        findSpliceTarget();
    } else if (dragged) {
        spliceTarget_.reset();
        const auto types = graph.editorNodeTypes();
        const auto type = std::ranges::find_if(types, [&dragged](const auto& entry) { return entry.key == *dragged; });
        if (const auto* under = scene_.wireAt(mouse, dp(16.0f)); under != nullptr && type != types.end()) {
            const auto has = [under](const std::vector<int>& kinds) { return std::ranges::find(kinds, under->cable->kind) != kinds.end(); };
            if (has(type->inputKinds) && has(type->outputKinds))
                spliceTarget_ = *under->cable;
        }
    } else {
        spliceTarget_.reset();
    }

    drawComments(graph, list);
    drawWires(graph, list);

    // Cards, the selected ones on top. One being dragged is drawn wherever it
    // goes: off the canvas, its button gone, the drag would never end.
    // (Their order is settled first: a click on one changes the selection.)
    // Off the canvas nothing reaches a card, but the one a cable is drawn from
    // stays there too.
    stack_.clear();
    for (const auto front : { false, true })
        for (const auto& card : scene_.cards()) {
            const auto chosen = selection_.contains(card.node->id);
            if (chosen == front && (card.visible || (movingNodes_ && chosen) || (wire_ && wire_->node == card.node->id)))
                stack_.push_back(&card);
        }
    for (const auto* card : stack_) {
        drawNode(graph, *card, list);
        drawSockets(graph, *card, list);
    }
    for (const auto* card : stack_)
        if (const auto& heard = studio_.listening(); heard.slot == &slot && heard.node == card->node->id)
            drawHeard(*card, list);
    findWireTarget(graph);
    if (wire_)
        drawHeldWire(graph, list);
    canvasClicks(graph, list, canvasHovered);

    if (dropped && dragged) {
        if (spliceTarget_)
            insertOnCable(graph, *dragged, *spliceTarget_, screenToWorld(mouse));
        else if (const auto id = graph.editorAddNode(*dragged, worldToFraction(screenToWorld(mouse))); id != 0)
            selection_ = { id };
    }

    if (showMinimap_)
        drawMinimap(list);

    // Empty graph: how to start.
    if (scene_.nodes().empty())
        ui::emptyState(L("Graphe vide", "Empty graph"), L("Tab ou double-clic pour ajouter un nœud.", "Tab or double click to add a node."));

    ImGui::EndChild();
}

void GraphEditor::drawWires(app::GraphDocument& graph, ImDrawList* list)
{
    const auto& p = theme::palette();
    const auto s = scale();
    // Far away, cables are only lines.
    const auto far = s < 0.35f;
    const auto playing = studio_.engine().isPlaying();
    const auto now = static_cast<float>(ImGui::GetTime());
    auto flowing = false;
    auto flowIndex = 0;
    for (const auto& wire : scene_.wires()) {
        const auto& cable = *wire.cable;
        if (cable.kind == 0)
            ++flowIndex;
        if (!wire.visible)
            continue;
        // In hand: drawn from where it is held.
        if (wire_ && wire_->taken && wire_->taken->sameEnds(cable))
            continue;
        if (wire_ && wire_->all
            && *wire_->all == (wire_->fromOutput ? SocketRef { cable.destination, cable.destinationPort } : SocketRef { cable.source, cable.sourcePort }))
            continue;
        const auto selected = selectedWire_ && selectedWire_->sameEnds(cable);
        const auto hovered = hoveredWire_ == &wire;
        const auto linked = selection_.contains(cable.source) || selection_.contains(cable.destination);
        const auto emphasised = selected || hovered || linked;
        const auto base = kindColour(cable.kind);
        auto colour = emphasised ? base : theme::alpha(base, 0.8f);
        // A sound's cable shows how loud it is: from -60 dB to full.
        const auto level = cable.kind == 0 && levels_ ? signals_.outputLevel(cable.source) : std::nullopt;
        const auto decibels = level ? 20.0f * std::log10(std::max({ level->left, level->right, 1.0e-6f })) : -120.0f;
        const auto loud = std::clamp((decibels + 60.0f) / 60.0f, 0.0f, 1.0f);
        if (level && !emphasised)
            colour = theme::brighter(theme::alpha(base, 0.55f + 0.45f * loud), 0.25f * loud);
        const auto thickness = std::max(1.2f, (cable.kind == 0 ? 2.8f : 2.0f) * s) + (selected || hovered ? 1.2f : 0.0f);
        const auto draw = [&wire, list](const ImU32 with, const float width) {
            for (const auto& part : wire.curves)
                list->AddBezierCubic(part.a, part.c1, part.c2, part.b, with, width);
        };
        // A dark edge under each cable, so it reads over the cards' shadows.
        if (!far)
            draw(IM_COL32(0, 0, 0, 120), thickness + std::max(2.0f, 2.5f * s));
        if (selected)
            draw(theme::alpha(p.text, 0.30f), thickness + 4.0f);
        if (spliceTarget_ && spliceTarget_->sameEnds(cable))
            draw(theme::alpha(p.accent, 0.55f), thickness + 7.0f);
        if (cable.kind == 2 && !far) {
            // Control cables dashed: they carry values, not sound.
            for (const auto& part : wire.curves) {
                const auto reach = std::abs(part.b.x - part.a.x) + std::abs(part.b.y - part.a.y);
                const auto segments = std::clamp(static_cast<int>(reach / dp(9.0f)) | 1, 5, 61);
                auto previous = part.a;
                for (auto segment = 1; segment <= segments; ++segment) {
                    const auto point = ImBezierCubicCalc(part.a, part.c1, part.c2, part.b, static_cast<float>(segment) / static_cast<float>(segments));
                    if (segment % 2 == 1)
                        list->AddLine(previous, point, colour, thickness);
                    previous = point;
                }
            }
        } else {
            draw(colour, thickness);
        }
        if (cable.kind == 2 && cable.drivesParameter && s > 0.45f) {
            const auto mid = wire.at(0.5f);
            const auto r = std::max(5.0f, 7.0f * s);
            list->AddCircleFilled(mid, r, p.bg0, 16);
            list->AddCircle(mid, r, colour, 16, 1.3f);
            if (cable.mode == 1) {
                ImVec2 wave[11];
                for (auto index = 0; index < 11; ++index) {
                    const auto t = static_cast<float>(index) / 10.0f;
                    wave[index] = ImVec2(mid.x + (t - 0.5f) * r * 1.3f,
                                         mid.y - std::sin(t * 6.2831853f) * r * 0.42f);
                }
                list->AddPolyline(wave, 11, colour, 1.5f);
            } else {
                list->AddLine(ImVec2(mid.x - r * 0.45f, mid.y - r * 0.22f), ImVec2(mid.x + r * 0.45f, mid.y - r * 0.22f), colour,
                              1.5f);
                list->AddLine(ImVec2(mid.x - r * 0.45f, mid.y + r * 0.22f), ImVec2(mid.x + r * 0.45f, mid.y + r * 0.22f), colour,
                              1.5f);
            }
        }
        // The sound moving along: where there is some, or, where its level is
        // not known (inside an instrument's voices), while the song plays.
        if (cable.kind == 0 && !far && (level ? loud > 0.0f : playing)) {
            flowing = true;
            const auto dot = theme::alpha(theme::brighter(base, 0.45f), level ? 0.35f + 0.65f * loud : 1.0f);
            for (auto pulse = 0; pulse < 3; ++pulse) {
                const auto t = std::fmod(now * 0.55f + static_cast<float>(pulse) / 3.0f + static_cast<float>(flowIndex) * 0.17f, 1.0f);
                list->AddCircleFilled(wire.at(t), std::max(1.6f, 2.4f * s), dot, 10);
            }
        }
        if (!far)
            drawCablePoints(graph, wire, colour, list);
        // What goes through it now, on the cable pointed at and those of the
        // cards picked.
        if (emphasised && s > 0.45f) {
            char text[48] {};
            if (level && (loud > 0.0f || hovered || selected))
                std::snprintf(text, sizeof(text), decibels > -99.0f ? "%.1f dB" : "-inf dB", static_cast<double>(decibels));
            else if (const auto value = !level && cable.kind == 2 ? graph.editorControlValue(cable.source) : std::nullopt)
                std::snprintf(text, sizeof(text), "%.3g", static_cast<double>(*value));
            if (text[0] != 0) {
                ImGui::PushFont(nullptr, ui::currentFontBase() * 0.8f);
                const auto extent = ImGui::CalcTextSize(text);
                const auto mid = wire.at(0.5f);
                const ImVec2 at(mid.x - extent.x * 0.5f, mid.y - extent.y - dp(10.0f));
                list->AddRectFilled(ImVec2(at.x - dp(4.0f), at.y - dp(1.0f)), ImVec2(at.x + extent.x + dp(4.0f), at.y + extent.y + dp(1.0f)),
                                    theme::alpha(p.bg0, 0.85f), dp(3.0f));
                list->AddText(at, base, text);
                ImGui::PopFont();
            }
        }
        if (hovered) {
            const auto what = cable.kind != 2 || !cable.drivesParameter
                                  ? cydaw::base::Text()
                                  : (cable.mode == 1 ? ui::Ls("Module le bouton autour de sa valeur, profondeur ",
                                                              "Modulates the knob around its value, depth ")
                                                           + cydaw::base::Text(cydaw::base::roundToInt(cable.amount * 100.0f)) + " %"
                                                     : ui::Ls("Règle la valeur du bouton", "Sets the knob's value"))
                                        + "\n";
            ImGui::SetTooltip("%s%s", what.toRawUTF8(),
                              L("Glisser : le courber. Double-clic : ajouter un point. Alt+clic : couper. Clic droit : le menu",
                                "Drag: bend it. Double click: add a point. Alt+click: cut. Right click: its menu"));
        }
    }
    if (flowing)
        host_.wake(2);
}

void GraphEditor::drawCablePoints(app::GraphDocument& graph, const GraphScene::Wire& wire, const ImU32 colour, ImDrawList* list)
{
    if (wire.path.size() < 3)
        return;
    const auto& p = theme::palette();
    const auto s = scale();
    const auto& cable = *wire.cable;
    for (std::size_t at = 1; at + 1 < wire.path.size(); ++at) {
        const auto centre = wire.path[at];
        const auto hit = dp(8.0f);
        ImGui::PushID(static_cast<int>(cable.source * 31u + cable.destination));
        ImGui::PushID(static_cast<int>(cable.sourcePort * 31u + cable.destinationPort));
        ImGui::PushID(static_cast<int>(at));
        ImGui::SetCursorScreenPos(ImVec2(centre.x - hit, centre.y - hit));
        ImGui::SetNextItemAllowOverlap();
        ImGui::InvisibleButton("##point", ImVec2(hit * 2.0f, hit * 2.0f));
        const auto hovered = ImGui::IsItemHovered();
        const auto held = heldPoint_ && heldPoint_->index == at - 1 && heldPoint_->cable.sameEnds(cable);
        if (ImGui::IsItemActivated()) {
            selectedWire_ = cable;
            if (ImGui::GetIO().KeyAlt || ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                auto points = cable.points;
                points.erase(points.begin() + static_cast<std::ptrdiff_t>(at - 1));
                (void) graph.editorSetCablePoints(cable, points, true);
            } else {
                heldPoint_ = HeldPoint { cable, at - 1, false };
                moved_ = false;
            }
        }
        if (hovered && !held)
            ImGui::SetTooltip("%s", L("Glisser : déplacer ce point. Double-clic : l'enlever", "Drag: move this point. Double click: remove it"));
        const auto r = std::max(3.0f, 4.5f * s) + (hovered || held ? 1.5f : 0.0f);
        list->AddCircleFilled(centre, r + 1.5f, IM_COL32(0, 0, 0, 140), 16);
        list->AddCircleFilled(centre, r, hovered || held ? p.text : colour, 16);
        ImGui::PopID();
        ImGui::PopID();
        ImGui::PopID();
    }
}

int GraphEditor::wireFits(const Card& card, const EditorPort& port) const
{
    // 0 no, 1 yes, 2 through a card that makes one signal of the other.
    if (!wire_ || wire_->fromOutput != port.input || wire_->node == card.node->id)
        return 0;
    if (wire_->kind == port.kind)
        return 1;
    const auto sound = wire_->fromOutput ? wire_->kind : port.kind;
    const auto value = wire_->fromOutput ? port.kind : wire_->kind;
    return sound == 0 && value == 2 && !wire_->taken && !wire_->all ? 2 : 0;
}

float GraphEditor::socketReach() const { return std::max(kSocket * 2.2f * scale(), scale() < 0.35f ? dp(5.0f) : dp(9.0f)); }

void GraphEditor::drawSockets(app::GraphDocument& graph, const Card& card, ImDrawList* list)
{
    const auto& p = theme::palette();
    const auto s = scale();
    auto& io = ImGui::GetIO();
    const auto id = card.node->id;
    const auto radius = std::max(s < 0.35f ? 2.0f : 3.0f, kSocket * s);
    const auto hit = socketReach();
    ImGui::PushID(static_cast<int>(id));
    for (const auto inputs : { true, false })
        for (const auto& socket : inputs ? card.inputs : card.outputs) {
            const auto* port = socket.port;
            const auto centre = socket.centre;
            ImGui::SetCursorScreenPos(ImVec2(centre.x - hit, centre.y - hit));
            ImGui::PushID(static_cast<int>(port->id) * 2 + (inputs ? 1 : 0));
            // (A card laid over it takes the pointer.)
            ImGui::SetNextItemAllowOverlap();
            ImGui::InvisibleButton("##socket", ImVec2(hit * 2.0f, hit * 2.0f));
            if (ui::spotRecordingOn())
                ui::recordSpot("socket:" + std::to_string(id) + ":" + std::to_string(port->id) + (inputs ? ":in" : ":out"));
            const auto hovered = ImGui::IsItemHovered();
            if (inputs && ImGui::BeginPopupContextItem("##socketActions")) {
                ImGui::TextDisabled("%s", port->name.toRawUTF8());
                ImGui::Separator();
                if (ImGui::MenuItem("Create Input"))
                    promoteValue(graph, id, port->id, {}, true);
                if (port->kind == 2 && ImGui::MenuItem("Create Variable"))
                    promoteValue(graph, id, port->id, {}, false);
                if (socket.cabled && ImGui::MenuItem(L("Couper ses câbles", "Cut its cables"), L("Alt+clic", "Alt+click")))
                    (void) graph.editorCutSocketCables(id, port->id, true);
                ImGui::EndPopup();
            }
            const auto fit = wireFits(card, *port);
            const auto big = wire_ ? fit == 1 || (wireTarget_ && *wireTarget_ == SocketRef { id, port->id }) : hovered;
            // Nothing for the cable in hand here: it steps back.
            const auto colour = wire_ && fit == 0 ? theme::alpha(kindColour(port->kind), 0.35f) : kindColour(port->kind);
            list->AddCircleFilled(centre, radius + (big ? 1.5f : 0.0f), socket.cabled || big ? colour : p.bg0, 16);
            list->AddCircle(centre, radius + (big ? 1.5f : 0.0f), colour, 16, std::max(1.0f, 1.4f * s));
            if (port->channels > 1 && port->kind == 0)
                list->AddCircleFilled(centre, radius * 0.38f, p.bg0, 10);
            if (ImGui::IsItemActivated() && !wire_) {
                selectedWire_.reset();
                // A fed input gives its cable; Ctrl takes all of a socket's,
                // Alt cuts them.
                std::optional<EditorConnection> held;
                for (const auto& cable : scene_.cables())
                    if (inputs ? cable.destination == id && cable.destinationPort == port->id
                               : cable.source == id && cable.sourcePort == port->id)
                        held = cable;
                if (io.KeyAlt) {
                    (void) graph.editorCutSocketCables(id, port->id, inputs);
                } else if (io.KeyCtrl && held) {
                    wire_ = PendingWire { inputs ? held->source : held->destination, inputs ? held->sourcePort : held->destinationPort,
                                          inputs, port->kind, std::nullopt, SocketRef { id, port->id } };
                } else if (inputs && held) {
                    wire_ = PendingWire { held->source, held->sourcePort, true, port->kind, *held, std::nullopt };
                } else {
                    wire_ = PendingWire { id, port->id, !inputs, port->kind, std::nullopt, std::nullopt };
                }
                wireTarget_.reset();
                wireProblem_ = {};
            }
            if (hovered && !wire_) {
                ImGui::BeginTooltip();
                ImGui::TextColored(theme::vec(kindColour(port->kind)), "%s", socket.label.c_str());
                const char* kinds[] = { "audio", "MIDI", L("contrôle", "control"), "transport" };
                ImGui::TextDisabled("%s%s", kinds[std::clamp(port->kind, 0, 3)],
                                    port->kind == 0 && port->channels > 1 ? (port->channels == 2 ? L(" stéréo", " stereo") : "") : "");
                if (socket.cabled)
                    ImGui::TextDisabled("%s", L("Ctrl+glisser : déplacer ses câbles. Alt+clic : les couper",
                                                "Ctrl+drag: move its cables. Alt+click: cut them"));
                ImGui::EndTooltip();
            }
            // Labels inside the card.
            if (s > 0.55f && !card.node->collapsed) {
                ImGui::PushFont(nullptr, ui::currentFontBase() * std::clamp(view_->zoom, 0.6f, 1.4f) * 0.8f);
                const auto textSize = ImGui::CalcTextSize(socket.label.c_str());
                const auto x = inputs ? centre.x + radius + dp(4.0f) * view_->zoom
                                      : centre.x - radius - dp(4.0f) * view_->zoom - textSize.x;
                list->AddText(ImVec2(x, centre.y - textSize.y * 0.5f), p.textDim, socket.label.c_str());
                ImGui::PopFont();
            }
            ImGui::PopID();
        }
    ImGui::PopID();
}

void GraphEditor::findWireTarget(app::GraphDocument& graph)
{
    if (!wire_) {
        wireTarget_.reset();
        return;
    }
    // A cable in hand is caught by the nearest socket that takes it, within
    // a reach, or by the card it is over: a free socket of it, else the
    // first. What a card hides is not there.
    const auto mouse = ImGui::GetIO().MousePos;
    std::optional<SocketRef> target;
    auto best = std::max(socketReach(), dp(24.0f) * std::max(0.7f, view_->zoom));
    best *= best;
    const auto touch = socketReach() * socketReach();
    std::optional<SocketRef> onCard;
    for (auto at = stack_.size(); at-- > 0;) {
        const auto& card = *stack_[at];
        const auto hidden = [this, at](const ImVec2 point) {
            for (auto above = at + 1; above < stack_.size(); ++above)
                if (stack_[above]->holds(point))
                    return true;
            return false;
        };
        std::optional<SocketRef> first;
        std::optional<SocketRef> free;
        for (const auto& socket : wire_->fromOutput ? card.inputs : card.outputs) {
            const auto fit = wireFits(card, *socket.port);
            if (fit == 0)
                continue;
            const SocketRef here { card.node->id, socket.port->id };
            const auto distance = ImLengthSqr(ImVec2(socket.centre.x - mouse.x, socket.centre.y - mouse.y));
            if (distance < best && (fit == 1 || distance < touch) && !hidden(socket.centre)) {
                best = distance;
                target = here;
            }
            if (fit != 1)
                continue;
            if (!first)
                first = here;
            if (!free && !socket.cabled)
                free = here;
        }
        if (!onCard && card.holds(mouse) && !hidden(mouse))
            onCard = free ? free : first;
    }
    if (!target)
        target = onCard;
    // Whether it would hold there, asked once a socket.
    if (!target) {
        wireProblem_ = {};
        wireConverted_ = false;
    } else if (target != wireTarget_ || wireAsked_ != graph.editorSerial()) {
        wireAsked_ = graph.editorSerial();
        wireProblem_ = wire_->fromOutput
                           ? graph.editorConnectProblem(wire_->node, wire_->port, target->node, target->port,
                                                        wire_->taken ? &*wire_->taken : nullptr, &wireConverted_)
                           : graph.editorConnectProblem(target->node, target->port, wire_->node, wire_->port, nullptr, &wireConverted_);
    }
    wireTarget_ = target;
}

void GraphEditor::drawHeldWire(app::GraphDocument& graph, ImDrawList* list)
{
    const auto& p = theme::palette();
    const auto s = scale();
    const auto mouse = ImGui::GetIO().MousePos;
    const auto centreOf = [this](const std::uint64_t node, const std::uint64_t port, const bool input) -> std::optional<ImVec2> {
        if (const auto* card = scene_.card(node))
            for (const auto& socket : input ? card->inputs : card->outputs)
                if (socket.port->id == port)
                    return socket.centre;
        return std::nullopt;
    };
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        wire_.reset();
        return;
    }
    const auto refused = wireTarget_ && wireProblem_.isNotEmpty();
    const auto colour = refused ? p.record : kindColour(wire_->kind);
    auto end = mouse;
    if (wireTarget_ && !refused)
        if (const auto centre = centreOf(wireTarget_->node, wireTarget_->port, wire_->fromOutput))
            end = *centre;
    const auto draw = [&](const ImVec2 anchor) {
        const auto part = GraphScene::curve(wire_->fromOutput ? anchor : end, wire_->fromOutput ? end : anchor, s);
        list->AddBezierCubic(part.a, part.c1, part.c2, part.b, IM_COL32(0, 0, 0, 120), std::max(1.5f, 2.2f * s) + 2.5f);
        list->AddBezierCubic(part.a, part.c1, part.c2, part.b, colour, std::max(1.5f, 2.2f * s));
    };
    if (wire_->all) {
        for (const auto& cable : scene_.cables())
            if (wire_->fromOutput ? SocketRef { cable.destination, cable.destinationPort } == *wire_->all
                                  : SocketRef { cable.source, cable.sourcePort } == *wire_->all)
                if (const auto anchor = wire_->fromOutput ? centreOf(cable.source, cable.sourcePort, false)
                                                          : centreOf(cable.destination, cable.destinationPort, true))
                    draw(*anchor);
    } else if (const auto anchor = centreOf(wire_->node, wire_->port, !wire_->fromOutput)) {
        draw(*anchor);
    } else {
        // Its card is gone.
        wire_.reset();
        return;
    }
    if (refused)
        ImGui::SetTooltip("%s", wireProblem_.toRawUTF8());
    else if (wireTarget_ && wireConverted_)
        ImGui::SetTooltip("%s", L("Un convertisseur se met entre les deux", "A converter goes between the two"));
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const auto wire = *std::exchange(wire_, std::nullopt);
        dropWire(graph, wire, wireTarget_);
        wireTarget_.reset();
    }
}

void GraphEditor::canvasClicks(app::GraphDocument& graph, ImDrawList* list, const bool canvasHovered)
{
    const auto& p = theme::palette();
    auto& io = ImGui::GetIO();
    const auto mouse = io.MousePos;
    if (canvasHovered && !wire_ && !heldPoint_ && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsKeyDown(ImGuiKey_Space)) {
        if (!io.KeyCtrl && !io.KeyShift) {
            selection_.clear();
            pickedComments_.clear();
        }
        selectedWire_.reset();
        if (hoveredWire_ != nullptr) {
            // A click on a cable selects it, a double click gives it a point,
            // a drag bends it.
            const auto cable = *hoveredWire_->cable;
            if (io.KeyAlt) {
                (void) graph.editorDisconnect(cable.source, cable.sourcePort, cable.destination, cable.destinationPort);
            } else {
                selectedWire_ = cable;
                bendStart_ = mouse;
                const auto segment = GraphScene::segmentAt(*hoveredWire_, mouse);
                heldPoint_ = HeldPoint { cable, segment, true };
                moved_ = false;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    auto points = cable.points;
                    points.insert(points.begin() + static_cast<std::ptrdiff_t>(segment), worldToFraction(snapped(screenToWorld(mouse))));
                    (void) graph.editorSetCablePoints(cable, points, true);
                    heldPoint_.reset();
                }
            }
        } else if (io.KeyCtrl || io.KeyShift) {
            // On the empty canvas the hand takes the view; with Ctrl or Shift
            // a box selects.
            boxSelecting_ = true;
            boxStart_ = screenToWorld(mouse);
            boxBefore_ = selection_;
        } else {
            grabbing_ = true;
        }
    }
    if (canvasHovered && hoveredWire_ == nullptr && !heldPoint_ && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        openSearch(mouse, std::nullopt);
    if (canvasHovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
        const auto moved = ImGui::GetMouseDragDelta(ImGuiMouseButton_Right, 0.0f);
        if (moved.x * moved.x + moved.y * moved.y < 16.0f) {
            // On a cable, the cable's menu; elsewhere, the node search.
            if (const auto* wire = scene_.wireAt(mouse, dp(7.0f))) {
                cableMenuWire_ = *wire->cable;
                cableAmount_ = wire->cable->amount;
                selectedWire_ = *wire->cable;
                pendingPopup_ = cableMenuId_;
            } else {
                openSearch(mouse, std::nullopt);
            }
        }
    }
    moveHeld(graph);
    if (boxSelecting_) {
        const auto start = worldToScreen(boxStart_);
        const ImVec2 a(std::min(start.x, mouse.x), std::min(start.y, mouse.y));
        const ImVec2 b(std::max(start.x, mouse.x), std::max(start.y, mouse.y));
        list->AddRectFilled(a, b, theme::alpha(p.accent, 0.08f));
        list->AddRect(a, b, theme::alpha(p.accent, 0.7f));
        if (b.x - a.x > 4.0f || b.y - a.y > 4.0f) {
            selection_ = boxBefore_;
            for (const auto& card : scene_.cards())
                if (card.max.x >= a.x && card.min.x <= b.x && card.max.y >= a.y && card.min.y <= b.y)
                    selection_.insert(card.node->id);
        }
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            boxSelecting_ = false;
    }
}

void GraphEditor::drawHeard(const Card& card, ImDrawList* list)
{
    // Heard alone: said over the card, in the interface's language; a click
    // ends it. On the right, a comment's title being on the left.
    const auto& p = theme::palette();
    ImGui::PushFont(nullptr, ui::currentFontBase() * 0.85f);
    const auto label = cydaw::base::Text::fromUTF8(icon::headphone) + "  " + ui::Ls("Écoutée seule", "Heard alone");
    const auto extent = ImGui::CalcTextSize(label.toRawUTF8());
    const ImVec2 at(card.max.x - extent.x - dp(14.0f), card.min.y - extent.y - dp(9.0f));
    const ImVec2 to(card.max.x, at.y + extent.y + dp(5.0f));
    ImGui::SetCursorScreenPos(at);
    if (ImGui::InvisibleButton("##heard", ImVec2(to.x - at.x, to.y - at.y)))
        studio_.stopListening();
    ui::tooltip(L("Seul le son de cette carte sort. Cliquer pour réentendre tout le graphe (S)",
                  "Only this card's sound comes out. Click to hear the whole graph again (S)"));
    list->AddRectFilled(at, to, p.play, dp(4.0f));
    list->AddText(ImVec2(at.x + dp(7.0f), at.y + dp(2.0f)), p.bg0, label.toRawUTF8());
    ImGui::PopFont();
}

void GraphEditor::drawNode(app::GraphDocument& graph, const Card& layout, ImDrawList* list)
{
    // Inside a module: English, whatever the language.
    const ui::ModuleText english;
    const auto& p = theme::palette();
    const auto& node = *layout.node;
    const auto s = scale();
    auto& io = ImGui::GetIO();
    const auto selected = selection_.contains(node.id);
    const auto colour = node.boundary ? p.bg5 : toImColour(node.colour);
    const auto rounding = 7.0f * s;
    const auto far = s < 0.35f;
    // What keeps the graph from being heard, when it comes from this card.
    const auto* slot = static_cast<const GraphSlot*>(currentGraph_);
    const auto& found = slot->problem();
    const auto here = found.kind != GraphSlot::Problem::Kind::none && found.node == node.id;
    const auto broken = node.invalid || (here && found.kind == GraphSlot::Problem::Kind::broken);
    const auto silent = here && !broken;
    const auto listened = studio_.listening().slot == slot && studio_.listening().node == node.id;

    // A soft shadow, the body, the header tinted with the card's colour.
    if (!far) {
        list->AddRectFilled(ImVec2(layout.min.x + 1.0f * s, layout.min.y + 4.0f * s), ImVec2(layout.max.x + 3.0f * s, layout.max.y + 7.0f * s),
                            IM_COL32(0, 0, 0, 45), rounding + 3.0f * s);
        list->AddRectFilled(ImVec2(layout.min.x + 1.0f * s, layout.min.y + 2.0f * s), ImVec2(layout.max.x + 1.5f * s, layout.max.y + 3.5f * s),
                            IM_COL32(0, 0, 0, 70), rounding);
    }
    if (selected || broken || silent || listened)
        list->AddRect(ImVec2(layout.min.x - 3.0f * s, layout.min.y - 3.0f * s), ImVec2(layout.max.x + 3.0f * s, layout.max.y + 3.0f * s),
                      theme::alpha(broken ? p.record : silent ? p.warn : listened ? p.play : p.accent, 0.45f), rounding + 3.0f * s,
                      std::max(2.0f, 3.0f * s));
    const auto body = node.boundary ? p.bg3 : p.bg2;
    list->AddRectFilled(layout.min, layout.max, body, rounding);
    list->AddRectFilled(layout.min, ImVec2(layout.max.x, layout.min.y + layout.headerHeight),
                        theme::mix(node.bypassed ? p.bg5 : colour, body | 0xff000000u, node.boundary ? 0.3f : 0.55f), rounding,
                        ImDrawFlags_RoundCornersTop);
    // The card's colour, as a band along the header's foot.
    list->AddRectFilled(ImVec2(layout.min.x, layout.min.y + layout.headerHeight - 2.5f * s),
                        ImVec2(layout.max.x, layout.min.y + layout.headerHeight), node.bypassed ? p.bg5 : colour);
    const auto border = broken ? p.record : silent ? p.warn : selected ? p.accent : theme::alpha(p.lineStrong, 0.9f);
    list->AddRect(layout.min, layout.max, border, rounding, selected || broken || silent ? 1.8f : 1.0f);

    ImGui::PushID(static_cast<int>(node.id));
    // The card itself: select, drag, double-click to rename. The controls
    // placed afterwards take the pointer first.
    ImGui::SetCursorScreenPos(layout.min);
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##card", ImVec2(std::max(1.0f, layout.max.x - layout.min.x), std::max(1.0f, layout.max.y - layout.min.y)),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    if (ui::spotRecordingOn())
        ui::recordSpot("card:" + std::to_string(node.id));
    const auto cardHovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByItem);
    const auto onHeader = io.MousePos.y < layout.min.y + layout.headerHeight;
    if (ImGui::IsItemActivated() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (io.KeyCtrl || io.KeyShift) {
            if (selection_.contains(node.id))
                selection_.erase(node.id);
            else
                selection_.insert(node.id);
        } else if (!selection_.contains(node.id)) {
            selection_ = { node.id };
            pickedComments_.clear();
        }
        selectedWire_.reset();
        beginMove(graph);
    }
    if (ImGui::IsItemDeactivated() && movingNodes_) {
        if (moved_)
            endMove(graph);
        else if (!io.KeyCtrl && !io.KeyShift && ImGui::IsItemHovered())
            // A plain click on one of several cards picks it alone.
            selection_ = { node.id };
        movingNodes_ = false;
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && onHeader && !node.boundary) {
        if (node.composite)
            pendingEnter_ = node.id;
        else
            startRename(node);
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && onHeader
        && io.MousePos.x > layout.min.x + dp(12) && io.MousePos.x < layout.max.x - dp(12)) {
        if (!selection_.contains(node.id))
            selection_ = { node.id };
        contextNode_ = node.id;
        pendingPopup_ = nodeMenuId_;
    }
    if (ImGui::IsItemHovered() && onHeader && !movingNodes_) {
        if (broken || silent)
            ImGui::SetTooltip("%s", (here ? found.message : node.problem).toRawUTF8());
        else if (!node.description.isEmpty()
                 && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_NoSharedDelay))
            ImGui::SetTooltip("%s", node.description.toRawUTF8());
    }

    // Title, and under it what the card is (a module, its class).
    const auto fontScale = std::clamp(view_->zoom, 0.55f, 1.5f);
    // Its switch: with the pointer on the card, or while it is off.
    const auto showSwitch = !node.boundary && s > 0.45f && (node.bypassed || (cardHovered && !movingNodes_ && !wire_));
    if (renaming_ && *renaming_ == node.id) {
        ImGui::SetCursorScreenPos(ImVec2(layout.min.x + 4.0f * s, layout.min.y + 3.0f * s));
        ImGui::SetNextItemWidth(layout.max.x - layout.min.x - 8.0f * s);
        if (focusRename_) {
            ImGui::SetKeyboardFocusHere();
            focusRename_ = false;
        }
        if (ImGui::InputText("##rename", renameBuffer_, sizeof(renameBuffer_),
                             ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
            graph.editorSetAlias(node.id, cydaw::base::Text::fromUTF8(renameBuffer_));
            renaming_.reset();
        } else if (ImGui::IsItemDeactivated()) {
            renaming_.reset();
        }
    } else if (s > 0.24f) {
        ImGui::PushFont(theme::boldFont(), ui::currentFontBase() * 0.92f * std::clamp(view_->zoom, 0.3f, 1.5f));
        // A graph's own ends, said shortly: the card is narrow.
        auto title = node.boundary ? node.title.toUpperCase() : node.title;
        if (node.boundary) {
            if (node.typeKey.startsWith("graph-audio-input"))
                title = ui::Ls("ENTRÉE AUDIO", "AUDIO IN");
            else if (node.typeKey.startsWith("graph-audio-output"))
                title = ui::Ls("SORTIE AUDIO", "AUDIO OUT");
            else if (node.typeKey == "midi-input" || node.typeKey == "graph-midi-input")
                title = ui::Ls("ENTRÉE MIDI", "MIDI IN");
            else if (node.typeKey == "master")
                title = ui::Ls("SORTIE", "OUTPUT");
        }
        const auto textTop = layout.min.y + (layout.headerHeight - ImGui::GetFontSize()) * 0.5f - 1.0f * s;
        auto textLeft = layout.min.x + 9.0f * s;
        if (broken || silent) {
            const auto r = ImGui::GetFontSize() * 0.5f;
            const ImVec2 centre(textLeft + r, layout.min.y + layout.headerHeight * 0.5f - 1.0f * s);
            list->AddCircleFilled(centre, r, broken ? p.record : p.warn, 20);
            ui::centredText(list, ImVec2(centre.x - r, centre.y - r), ImVec2(centre.x + r, centre.y + r), p.bg0, "!");
            textLeft += 2.0f * r + 5.0f * s;
        }
        if (node.composite && !node.boundary) {
            // A module: a small stack before its name.
            const auto icon = ImVec2(textLeft, textTop + ImGui::GetFontSize() * 0.15f);
            const auto box = ImGui::GetFontSize() * 0.55f;
            list->AddRect(ImVec2(icon.x + 2.0f * s, icon.y), ImVec2(icon.x + 2.0f * s + box, icon.y + box), theme::alpha(p.text, 0.6f),
                          1.5f * s);
            list->AddRectFilled(ImVec2(icon.x, icon.y + 2.0f * s), ImVec2(icon.x + box, icon.y + 2.0f * s + box), theme::alpha(p.text, 0.75f),
                                1.5f * s);
            textLeft += box + 7.0f * s;
        }
        ui::clippedText(list, ImVec2(textLeft, textTop), layout.max.x - textLeft - (showSwitch ? 52.0f : 28.0f) * s,
                        node.bypassed ? p.textDim : p.text, title.toRawUTF8());
        ImGui::PopFont();
    }
    // Its switch, then the fold.
    if (!node.boundary && s > 0.45f) {
        const auto buttonSize = layout.headerHeight * 0.72f;
        const auto top = layout.min.y + (layout.headerHeight - buttonSize) * 0.5f;
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.8f * fontScale);
        if (showSwitch) {
            ImGui::SetCursorScreenPos(ImVec2(layout.max.x - buttonSize * 2.0f - 6.0f * s, top));
            if (ui::iconButton(icon::power, node.bypassed ? L("Rallumer (B)", "Switch back on (B)") : L("Éteindre : le son passe sans elle (B)", "Switch off: the sound goes through untouched (B)"),
                               node.bypassed, p.record, ImVec2(buttonSize, buttonSize)))
                graph.editorSetBypassed(node.id, !node.bypassed);
        }
        ImGui::SetCursorScreenPos(ImVec2(layout.max.x - buttonSize - 4.0f * s, top));
        if (ui::iconButton(node.collapsed ? icon::chevronDown : icon::chevronUp,
                           node.collapsed ? L("Déplier", "Expand") : L("Replier", "Collapse"), false, 0,
                           ImVec2(buttonSize, buttonSize)))
            graph.editorSetCollapsed(node.id, !node.collapsed);
        ImGui::PopFont();
    }

    // A live value: what an LFO or envelope puts out now.
    const auto liveValue = graph.editorControlValue(node.id);
    if (liveValue) {
        const auto t = std::clamp((*liveValue + 1.0f) * 0.5f, 0.0f, 1.0f);
        const auto y = layout.min.y + layout.headerHeight - 2.5f * s;
        list->AddRectFilled(ImVec2(layout.min.x, y), ImVec2(layout.min.x + (layout.max.x - layout.min.x) * t, y + 2.5f * s),
                            p.modulation);
        host_.wake(2);
    }
    if (node.collapsed || node.boundary || far) {
        ImGui::PopID();
        return;
    }

    // The card's display, then its knobs.
    auto& card = *layout.content;
    const auto setParameter = [&graph, &node, this](const visual::Param& parameter, const double value) {
        (void) graph.editorSetParameter(parameter.binding, value);
        scene_.refresh(node.id);
        state_.focused = panel();
    };
    auto top = layout.bodyTop;
    if (card.pane) {
        DeviceSignals::Histories histories;
        auto live = levels_ ? signals_.live(node.id, histories) : visual::Live {};
        live.modulated = &modulated_;
        if (liveValue) {
            live.hasControl = true;
            live.control = *liveValue;
            live.running = live.running || studio_.engine().isPlaying();
        }
        ImGui::PushFont(nullptr, ui::currentFontBase() * fontScale);
        const ImVec2 at(layout.min.x + 7.0f * s, top);
        const ImVec2 size(layout.max.x - layout.min.x - 14.0f * s, graph_layout::paneHeight * s);
        auto expand = false;
        std::optional<CardFileScope> cardFile;
        if (state_.selectedTrack && !inWorkshop() && !showingModulation_)
            cardFile.emplace(studio_, state_, *state_.selectedTrack, graph, node.id, node.typeKey);
        if (visual::drawPane("##cardPane", *card.pane, card.parameters, at, size, colour, live, setParameter, false, &expand))
            state_.focused = panel();
        // The card's display is its device's first.
        if (expand && state_.selectedTrack && !inWorkshop())
            state_.openExpandedPane(ExpandedPane { *state_.selectedTrack, node.id, 0 });
        if (ImGui::IsMouseHoveringRect(at, ImVec2(at.x + size.x, at.y + size.y)))
            knobHovered_ = true;
        ImGui::PopFont();
        top += (graph_layout::paneHeight + 8.0f) * s;
    }
    if (!card.knobs.empty() && s > 0.4f) {
        const auto cardWidth = layout.max.x - layout.min.x;
        const auto gridWidth = static_cast<float>(card.columns) * kKnobCellW * s;
        const auto left = layout.min.x + (cardWidth - gridWidth) * 0.5f;
        ImGui::PushFont(nullptr, ui::currentFontBase() * fontScale);
        for (std::size_t knob = 0; knob < card.knobs.size(); ++knob) {
            const auto& parameter = node.parameters[static_cast<std::size_t>(card.knobs[knob])];
            const auto column = static_cast<int>(knob) % card.columns;
            const auto row = static_cast<int>(knob) / card.columns;
            ImGui::SetCursorScreenPos(ImVec2(left + column * kKnobCellW * s, top + row * kKnobCellH * s));
            auto value = static_cast<float>(parameter.value);
            ui::KnobStyle style;
            style.diameter = 28.0f * view_->zoom;
            const auto label = parameter.label.length() > 9 ? parameter.label.substring(0, 8) + "." : parameter.label;
            const auto labelText = label.toStdString();
            style.label = labelText.c_str();
            const auto format = valueFormat(parameter.minimum, parameter.maximum);
            style.format = format.c_str();
            const auto unit = parameter.unit.toStdString();
            style.unit = unit.c_str();
            style.colour = node.bypassed ? p.bg5 : colour;
            if (isLogUnit(parameter.unit, parameter.minimum))
                style.flags |= ui::knobLogarithmic;
            if (parameter.minimum < 0.0 && parameter.maximum > 0.0 && std::abs(parameter.minimum + parameter.maximum) < 1.0e-6)
                style.flags |= ui::knobBipolar;
            if (s < 0.62f)
                style.flags |= ui::knobNoLabel;
            // Where a cable puts the knob now.
            if (const auto moved = modulated_.find(parameter.binding); moved != modulated_.end() && parameter.maximum > parameter.minimum) {
                const auto low = static_cast<float>(parameter.minimum);
                const auto high = static_cast<float>(parameter.maximum);
                style.modulation = (style.flags & ui::knobLogarithmic) != 0 && low > 0.0f
                                       ? std::log(std::max(low, moved->second) / low) / std::log(high / low)
                                       : (moved->second - low) / (high - low);
            }
            ImGui::PushID(parameter.binding.toRawUTF8());
            if (ui::knob("##p", &value, static_cast<float>(parameter.minimum), static_cast<float>(parameter.maximum),
                         static_cast<float>(parameter.defaultValue), style)) {
                (void) graph.editorSetParameter(parameter.binding, value);
                state_.focused = panel();
            }
            valueActions(graph, node, parameter);
            if (ImGui::IsItemHovered()) {
                knobHovered_ = true;
                ImGui::SetTooltip("%s", parameter.label.toRawUTF8());
            }
            ImGui::PopID();
        }
        ImGui::PopFont();
        if (card.hiddenKnobs > 0) {
            char more[32];
            std::snprintf(more, sizeof(more), "+%d", card.hiddenKnobs);
            list->AddText(ImVec2(layout.max.x - 24.0f * s, layout.max.y - 17.0f * s), p.textFaint, more);
        }
    }
    // Switched off: its settings stay within reach, under a veil.
    if (node.bypassed)
        list->AddRectFilled(ImVec2(layout.min.x, layout.min.y + layout.headerHeight), layout.max, theme::alpha(p.bg1, 0.5f), rounding,
                            ImDrawFlags_RoundCornersBottom);
    ImGui::PopID();
}

void GraphEditor::drawMinimap(ImDrawList* list)
{
    const auto& cards = scene_.cards();
    // Only when something is out of view.
    if (std::ranges::none_of(cards, [this](const Card& card) {
            return card.min.x < canvasMin_.x || card.max.x > canvasMax_.x || card.min.y < canvasMin_.y || card.max.y > canvasMax_.y;
        }))
        return;
    const auto& p = theme::palette();
    const ImVec2 size(dp(140.0f), dp(84.0f));
    const ImVec2 max(canvasMax_.x - dp(10.0f), canvasMax_.y - dp(10.0f));
    const ImVec2 min(max.x - size.x, max.y - size.y);
    // World bounds of the cards and of the view.
    const auto viewMin = screenToWorld(canvasMin_);
    const auto viewMax = screenToWorld(canvasMax_);
    auto worldMin = viewMin;
    auto worldMax = viewMax;
    const auto cover = [&worldMin, &worldMax](const ImVec2 low, const ImVec2 high) {
        worldMin = ImVec2(std::min(worldMin.x, low.x), std::min(worldMin.y, low.y));
        worldMax = ImVec2(std::max(worldMax.x, high.x), std::max(worldMax.y, high.y));
    };
    for (const auto& card : cards)
        cover(screenToWorld(card.min), screenToWorld(card.max));
    const auto extent = ImVec2(std::max(1.0f, worldMax.x - worldMin.x), std::max(1.0f, worldMax.y - worldMin.y));
    const auto mapScale = std::min((size.x - dp(8.0f)) / extent.x, (size.y - dp(8.0f)) / extent.y);
    const auto map = [&](const ImVec2 world) {
        return ImVec2(min.x + dp(4.0f) + (world.x - worldMin.x) * mapScale, min.y + dp(4.0f) + (world.y - worldMin.y) * mapScale);
    };
    list->AddRectFilled(min, max, theme::alpha(p.bg1, 0.80f), dp(5.0f));
    list->AddRect(min, max, p.lineStrong, dp(5.0f));
    for (const auto& comment : scene_.comments())
        list->AddRectFilled(map(fractionToWorld(comment.position)),
                            map(fractionToWorld({ comment.position.x + comment.size.x, comment.position.y + comment.size.y })),
                            theme::alpha(toImColour(comment.colour), 0.25f), dp(1.5f));
    for (const auto& card : cards)
        list->AddRectFilled(map(screenToWorld(card.min)), map(screenToWorld(card.max)),
                            selection_.contains(card.node->id) ? p.accent : toImColour(card.node->colour), dp(1.5f));
    list->AddRect(map(viewMin), map(viewMax), p.text, 0.0f, 1.0f);
    // Click or drag to move the view.
    ImGui::SetCursorScreenPos(min);
    ImGui::InvisibleButton("##minimap", size);
    if (ImGui::IsItemActive()) {
        const auto mouse = ImGui::GetIO().MousePos;
        const ImVec2 world(worldMin.x + (mouse.x - min.x - dp(4.0f)) / mapScale, worldMin.y + (mouse.y - min.y - dp(4.0f)) / mapScale);
        const auto s = scale();
        view_->scroll = ImVec2(world.x - (canvasMax_.x - canvasMin_.x) * 0.5f / s, world.y - (canvasMax_.y - canvasMin_.y) * 0.5f / s);
        view_->zoomTarget = 0.0f;
        view_->touched = true;
    }
}

float GraphEditor::frameAll(const bool selectionOnly, const bool whole)
{
    auto worldMin = ImVec2(1.0e9f, 1.0e9f);
    auto worldMax = ImVec2(-1.0e9f, -1.0e9f);
    auto count = 0;
    view_->zoomTarget = 0.0f;
    for (const auto& card : scene_.cards()) {
        if (selectionOnly && !selection_.contains(card.node->id))
            continue;
        const auto world = fractionToWorld(card.node->position);
        worldMin = ImVec2(std::min(worldMin.x, world.x), std::min(worldMin.y, world.y));
        worldMax = ImVec2(std::max(worldMax.x, world.x + card.size.x), std::max(worldMax.y, world.y + card.size.y));
        ++count;
    }
    if (count == 0) {
        view_->zoom = 1.0f;
        view_->scroll = ImVec2(-40.0f, -40.0f);
        return 1.0f;
    }
    const auto dpi = ImGui::GetStyle().FontScaleDpi;
    const auto width = (canvasMax_.x - canvasMin_.x) / dpi;
    const auto height = (canvasMax_.y - canvasMin_.y) / dpi;
    const auto margin = 60.0f;
    const auto fit = std::min((width - margin * 2.0f) / std::max(1.0f, worldMax.x - worldMin.x),
                              (height - margin * 2.0f) / std::max(1.0f, worldMax.y - worldMin.y));
    // Never so small the cards cannot be read: a wide graph starts at its
    // inputs and scrolls (the minimap shows the rest). F again shows it whole.
    const auto readable = whole ? 0.1f : 0.72f;
    const auto zoom = std::clamp(fit, readable, 1.2f);
    view_->zoom = zoom;
    const auto centre = ImVec2((worldMin.x + worldMax.x) * 0.5f, (worldMin.y + worldMax.y) * 0.5f);
    view_->scroll = ImVec2(centre.x - width * 0.5f / zoom, centre.y - height * 0.5f / zoom);
    if (fit < readable) {
        view_->scroll.x = worldMin.x - margin / zoom;
        if ((worldMax.y - worldMin.y) * zoom > height - margin)
            view_->scroll.y = worldMin.y - margin / zoom;
    }
    return fit;
}

// ---- Search --------------------------------------------------------------------------------

void GraphEditor::openSearch(const ImVec2 screenPosition, std::optional<PendingWire> wire)
{
    searchScreen_ = screenPosition;
    searchWorld_ = screenToWorld(screenPosition);
    searchWire_ = wire;
    searchCable_.reset();
    searchTypes_.clear();
    searchText_[0] = 0;
    searchHighlight_ = 0;
    focusSearch_ = true;
    pendingPopup_ = searchMenuId_;
}

void GraphEditor::searchPopup(GraphSlot& slot, const std::optional<TrackRef>& track)
{
    const auto& p = theme::palette();
    cydaw::base::ignoreUnused(track);
    ImGui::SetNextWindowPos(searchScreen_, ImGuiCond_Appearing);
    ImGui::SetNextWindowSize(ImVec2(dp(360.0f), dp(440.0f)), ImGuiCond_Appearing);
    if (!ImGui::BeginPopup("##nodeSearch")) {
        if (pendingPopup_ != searchMenuId_)
            searchWire_.reset();
        return;
    }
    auto& graph = slot.graph();
    if (searchTypes_.empty())
        searchTypes_ = graph.editorNodeTypes();
    if (searchWire_) {
        const char* kinds[] = { "audio", "MIDI", L("contrôle", "control"), "transport" };
        ImGui::TextColored(theme::vec(kindColour(searchWire_->kind)), "%s %s", L("Nœuds qui acceptent :", "Nodes that accept:"),
                           kinds[std::clamp(searchWire_->kind, 0, 3)]);
    }
    if (focusSearch_) {
        ImGui::SetKeyboardFocusHere();
        focusSearch_ = false;
    }
    ImGui::SetNextItemWidth(-1.0f);
    const auto entered = ImGui::InputTextWithHint("##search", L("Rechercher un nœud…", "Search a node…"), searchText_,
                                                  sizeof(searchText_), ImGuiInputTextFlags_EnterReturnsTrue);
    const auto query = fold(cydaw::base::Text::fromUTF8(searchText_).trim());

    // Candidates, ranked.
    struct Candidate {
        const EditorNodeType* type;
        int score;
    };
    std::vector<Candidate> candidates;
    for (const auto& type : searchTypes_) {
        if (type.hidden)
            continue;
        // A modulation graph takes values only: no audio, no MIDI.
        if (showingModulation_) {
            const auto valuesOnly = [](const std::vector<int>& kinds) {
                return std::all_of(kinds.begin(), kinds.end(), [](const int kind) { return kind == 2 || kind == 3; });
            };
            if ((type.inputKinds.empty() && type.outputKinds.empty()) || !valuesOnly(type.inputKinds) || !valuesOnly(type.outputKinds))
                continue;
        }
        if (searchWire_) {
            const auto& kinds = searchWire_->fromOutput ? type.inputKinds : type.outputKinds;
            if (std::find(kinds.begin(), kinds.end(), searchWire_->kind) == kinds.end())
                continue;
        }
        if (searchCable_) {
            const auto has = [this](const std::vector<int>& kinds) {
                return std::find(kinds.begin(), kinds.end(), searchCable_->kind) != kinds.end();
            };
            if (!has(type.inputKinds) || !has(type.outputKinds))
                continue;
        }
        auto score = 1;
        if (query.isNotEmpty()) {
            const auto title = fold(type.title);
            const auto category = fold(type.category);
            if (title.startsWith(query))
                score = 100;
            else if (title.contains(query))
                score = 60;
            else if (fold(type.key).contains(query))
                score = 40;
            else if (category.contains(query))
                score = 25;
            else if (fold(type.description).contains(query))
                score = 10;
            else
                continue;
        }
        candidates.push_back({ &type, score });
    }
    std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.score != b.score)
            return a.score > b.score;
        if (a.type->category != b.type->category)
            return a.type->category < b.type->category;
        return a.type->title < b.type->title;
    });
    const auto count = static_cast<int>(candidates.size());
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true))
        searchHighlight_ = std::min(count - 1, searchHighlight_ + 1);
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true))
        searchHighlight_ = std::max(0, searchHighlight_ - 1);
    searchHighlight_ = std::clamp(searchHighlight_, 0, std::max(0, count - 1));

    const EditorNodeType* chosen = nullptr;
    if (entered && count > 0)
        chosen = candidates[static_cast<std::size_t>(searchHighlight_)].type;

    auto describe = count > 0 ? candidates[static_cast<std::size_t>(searchHighlight_)].type : nullptr;
    const auto footer = ImGui::GetFontSize() * 3.2f;
    cydaw::base::ignoreUnused(footer);
    ImGui::BeginChild("##results", ImVec2(dp(344.0f), dp(330.0f)), ImGuiChildFlags_None);
    // Nothing typed: the tree of nodes, to walk; typed: the ranked list.
    if (query.isEmpty() && count > 0) {
        std::vector<const node_tree::Type*> kept;
        for (const auto& candidate : candidates)
            kept.push_back(candidate.type);
        const auto tree = node_tree::build(kept);
        node_tree::draw(tree, false, [&](const node_tree::Type& type) {
            const auto origin = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable("##type", false, ImGuiSelectableFlags_SpanAvailWidth, ImVec2(0.0f, ImGui::GetFontSize() * 1.35f)))
                chosen = &type;
            if (ImGui::IsItemHovered())
                describe = &type;
            auto* list = ImGui::GetWindowDrawList();
            list->AddRectFilled(ImVec2(origin.x + dp(2.0f), origin.y + dp(4.0f)),
                                ImVec2(origin.x + dp(6.0f), origin.y + ImGui::GetFontSize() * 1.1f), toImColour(type.colour), dp(1.5f));
            list->AddText(ImVec2(origin.x + dp(12.0f), origin.y + dp(2.0f)), type.module ? p.accent : p.text, type.title.toRawUTF8());
        });
    }
    for (auto index = 0; index < (query.isEmpty() ? 0 : count); ++index) {
        const auto& type = *candidates[static_cast<std::size_t>(index)].type;
        ImGui::PushID(index);
        const auto highlighted = index == searchHighlight_;
        const auto origin = ImGui::GetCursorScreenPos();
        if (ImGui::Selectable("##type", highlighted, ImGuiSelectableFlags_None, ImVec2(0.0f, ImGui::GetFontSize() * 1.35f)))
            chosen = &type;
        if (highlighted && (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_UpArrow)))
            ImGui::SetScrollHereY(0.5f);
        if (ImGui::IsItemHovered() && type.description.isNotEmpty())
            ImGui::SetTooltip("%s", type.description.toRawUTF8());
        auto* list = ImGui::GetWindowDrawList();
        list->AddRectFilled(ImVec2(origin.x + dp(2.0f), origin.y + dp(4.0f)), ImVec2(origin.x + dp(6.0f), origin.y + ImGui::GetFontSize() * 1.1f),
                            toImColour(type.colour), dp(1.5f));
        list->AddText(ImVec2(origin.x + dp(12.0f), origin.y + dp(2.0f)), p.text, type.title.toRawUTF8());
        if (query.isNotEmpty()) {
            // Where it sits in the tree, its last level.
            const auto path = node_tree::pathOf(type);
            const auto where = path.empty() ? cydaw::base::Text() : path.back();
            const auto width = ImGui::CalcTextSize(where.toRawUTF8()).x;
            list->AddText(ImVec2(origin.x + ImGui::GetContentRegionAvail().x - width - dp(4.0f), origin.y + dp(2.0f)), p.textFaint,
                          where.toRawUTF8());
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", node_tree::pathText(type).toRawUTF8());
        }
        if (type.module) {
            ImGui::PushFont(nullptr, ui::currentFontBase() * 0.75f);
            const auto x = origin.x + dp(16.0f) + ImGui::CalcTextSize(type.title.toRawUTF8()).x * 1.2f;
            list->AddText(ImVec2(x, origin.y + dp(4.0f)), p.accentDim, "MODULE");
            ImGui::PopFont();
        }
        ImGui::PopID();
    }
    if (count == 0)
        ImGui::TextDisabled("%s", L("Aucun nœud ne correspond.", "No node matches."));
    ImGui::EndChild();
    // What the highlighted node does.
    ImGui::Separator();
    if (describe != nullptr) {
        ImGui::PushFont(theme::boldFont(), ui::currentFontBase() * 0.9f);
        ImGui::TextColored(theme::vec(toImColour(describe->colour)), "%s", describe->title.toRawUTF8());
        ImGui::PopFont();
        ImGui::PushTextWrapPos(0.0f);
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.85f);
        ImGui::TextColored(theme::vec(p.textDim), "%s",
                           describe->description.isNotEmpty() ? describe->description.toRawUTF8()
                                                              : node_tree::pathText(*describe).toRawUTF8());
        ImGui::PopFont();
        ImGui::PopTextWrapPos();
    }

    if (chosen != nullptr) {
        const auto key = chosen->key;
        if (searchCable_) {
            insertOnCable(graph, key, *searchCable_, searchWorld_);
        } else {
            // The card and its cable, one edit; its socket where the cable
            // was dropped.
            const app::GraphDocument::EditorGroup one(graph);
            auto at = searchWorld_;
            if (searchWire_)
                at = ImVec2(searchWire_->fromOutput ? at.x : at.x - graph_layout::cardWidth, at.y - kHeader - kPortRow * 0.5f - 4.0f);
            const auto id = graph.editorAddNode(key, worldToFraction(at));
            if (id != 0)
                selection_ = { id };
            if (id != 0 && searchWire_) {
                // Its first socket that takes the cable.
                cydaw::base::Text error;
                for (const auto& node : graph.editorNodes())
                    if (node.id == id)
                        for (const auto& port : node.ports) {
                            if (port.kind != searchWire_->kind || port.input != searchWire_->fromOutput)
                                continue;
                            error = searchWire_->fromOutput ? graph.editorConnect(searchWire_->node, searchWire_->port, id, port.id)
                                                            : graph.editorConnect(id, port.id, searchWire_->node, searchWire_->port);
                            if (error.isEmpty())
                                break;
                        }
                if (error.isNotEmpty())
                    refuse(error);
            }
        }
        searchWire_.reset();
        ImGui::CloseCurrentPopup();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void GraphEditor::promoteValue(app::GraphDocument& graph, std::uint64_t node, std::uint64_t port,
    const cydaw::base::Text& binding, bool input)
{
    std::uint64_t created{};
    const auto result=graph.editorPromoteValue(node,port,binding,input,created);
    if(result.failed()) {lastError_=result.getErrorMessage();lastErrorTime_=ImGui::GetTime();}
    else {selection_={created};state_.focused=panel();}
}

void GraphEditor::valueActions(app::GraphDocument& graph, const EditorNode& node,
    const app::GraphDocument::EditorParameter& parameter)
{
    if(ImGui::BeginPopupContextItem("##valueActions")) {
        ImGui::TextDisabled("%s",parameter.label.toRawUTF8());ImGui::Separator();
        ImGui::BeginDisabled(!parameter.inputPortId);
        if(ImGui::MenuItem("Create Input")) promoteValue(graph,node.id,parameter.inputPortId,parameter.binding,true);
        if(ImGui::MenuItem("Create Variable")) promoteValue(graph,node.id,parameter.inputPortId,parameter.binding,false);
        ImGui::EndDisabled();
        if(!parameter.inputPortId) ImGui::TextWrapped("%s",L("Cette valeur n'a pas encore de prise pilotable.","This value does not yet have a controllable socket."));
        ImGui::EndPopup();
    }
}

void GraphEditor::drawDetails()
{
    auto* slot = inWorkshop() ? studio_.workshopGraph() : (state_.selectedTrack ? trackSlot(*state_.selectedTrack) : nullptr);
    if (!slot || currentGraph_ != slot) { ImGui::TextDisabled("%s",L("Choisissez un nœud.","Pick a node.")); return; }
    auto& graph = slot->graph();
    readScene(*slot);
    const auto& nodes = scene_.nodes();
    auto chosen = std::find_if(nodes.begin(),nodes.end(),[this](const auto& n){return selection_.contains(n.id);});
    if (chosen == nodes.end()) {
        ui::sectionTitle(L("Sélection","Selection"));
        ImGui::TextWrapped("%s",L("Sélectionnez une carte pour éditer ses réglages et choisir les prises à exposer.",
                                 "Pick a card to edit its settings and choose the sockets to expose.")); return;
    }
    const auto& node = *chosen;
    ImGui::PushID(static_cast<int>(node.id));
    ui::sectionTitle(node.title.toRawUTF8());
    ImGui::TextDisabled("%s",node.typeKey.toRawUTF8());
    if (selection_.size()>1) ImGui::TextDisabled(L("%d nœuds sélectionnés","%d nodes selected"),static_cast<int>(selection_.size()));
    const auto field = [](const char* id,char* buffer,std::size_t size,const cydaw::base::Text& value,bool multiline=false) {
        if(ImGui::GetActiveID()!=ImGui::GetID(id)) std::snprintf(buffer,size,"%s",value.toRawUTF8());
        ImGui::SetNextItemWidth(-1);
        if(multiline) ImGui::InputTextMultiline(id,buffer,size,ImVec2(-1,dp(66)));
        else ImGui::InputText(id,buffer,size);
        return ImGui::IsItemDeactivatedAfterEdit();
    };
    ImGui::TextDisabled("%s",L("Nom","Name"));
    if(field("##name",detailName_,sizeof(detailName_),node.title)) graph.editorSetAlias(node.id,cydaw::base::Text::fromUTF8(detailName_));
    ImGui::TextDisabled("%s",L("Description","Description"));
    if(field("##description",detailDescription_,sizeof(detailDescription_),node.description,true))
        graph.editorSetDescription(node.id,cydaw::base::Text::fromUTF8(detailDescription_));
    if(!node.boundary) { auto bypass=node.bypassed; if(ImGui::Checkbox("Bypass",&bypass)) graph.editorSetBypassed(node.id,bypass); }
    ImGui::Separator();
    ImGui::SetNextItemWidth(-1); ImGui::InputTextWithHint("##filter",L("Filtrer les paramètres…","Filter parameters…"),detailFilter_,sizeof(detailFilter_));
    const auto filter=cydaw::base::Text::fromUTF8(detailFilter_);
    if(ImGui::CollapsingHeader(L("Paramètres du nœud","Node parameters"),ImGuiTreeNodeFlags_DefaultOpen)) {
        for(const auto& param:node.parameters) {
            if(filter.isNotEmpty() && !param.label.containsIgnoreCase(filter) && !param.binding.containsIgnoreCase(filter)) continue;
            ImGui::PushID(param.binding.toRawUTF8());
            ImGui::TextUnformatted(param.label.toRawUTF8());
            auto v=static_cast<float>(param.value);
            ImGui::SetNextItemWidth(-1);
            const auto fmt=param.unit.isNotEmpty()?cydaw::base::Text("%.3f ")+param.unit.replace("%","%%"):"%.3f";
            if(ImGui::DragFloat("##value",&v,static_cast<float>(std::max(0.0001,(param.maximum-param.minimum)/400)),
                static_cast<float>(param.minimum),static_cast<float>(param.maximum),fmt.toRawUTF8(),ImGuiSliderFlags_AlwaysClamp)) graph.editorSetParameter(param.binding,v);
            valueActions(graph,node,param);
            ImGui::BeginDisabled(!param.inputPortId);
            if(ImGui::SmallButton("Create Input")) promoteValue(graph,node.id,param.inputPortId,param.binding,true);
            ImGui::SameLine(); if(ImGui::SmallButton("Create Variable")) promoteValue(graph,node.id,param.inputPortId,param.binding,false);
            ImGui::EndDisabled();
            auto panel=param.showInDevice; auto host=param.publishToHost;
            // Refused (a graph that is only read, a parameter gone): said.
            const auto publish=[&] {
                if(!graph.setPublishedParameterExposure(param.binding,panel,host)) {
                    lastError_=ui::Ls("Ce paramètre ne peut pas être publié ici","This parameter cannot be published here");
                    lastErrorTime_=ImGui::GetTime();
                }
            };
            if(ImGui::Checkbox(L("Panneau","Panel"),&panel)) publish();
            ImGui::SameLine(); if(ImGui::Checkbox("VST3",&host)) publish();
            if(param.inputPortId) {
                const auto p=std::find_if(node.ports.begin(),node.ports.end(),[&](const auto& p){return p.id==param.inputPortId;});
                auto exposed=p!=node.ports.end() && p->exposure==1;
                ImGui::SameLine(); if(ImGui::Checkbox(L("Exposer","Expose"),&exposed)) graph.editorSetPortExposure(node.id,param.inputPortId,exposed);
                ui::tooltip(L("Afficher cette entrée de paramètre sur la carte.","Show this parameter input on the card."));
            } else {
                ImGui::SameLine();ImGui::BeginDisabled();bool unavailable=false;ImGui::Checkbox(L("Exposer","Expose"),&unavailable);ImGui::EndDisabled();
                ui::tooltip(L("Ce paramètre ne dispose pas encore d'une entrée de modulation dans le moteur.","This parameter does not yet have a modulation input in the engine."));
            }
            if(ImGui::SmallButton(L("Réinitialiser","Reset"))) graph.editorSetParameter(param.binding,param.defaultValue);
            if(param.description.isNotEmpty()) ImGui::TextWrapped("%s",param.description.toRawUTF8());
            ImGui::Separator(); ImGui::PopID();
        }
    }
    if(ImGui::CollapsingHeader(L("Prises d'entrée et de sortie","Input and output sockets"),ImGuiTreeNodeFlags_DefaultOpen))
        for(const auto& port:node.ports) {
            ImGui::PushID(static_cast<int>(port.id));
            auto exposed=port.exposure==1 || (port.exposure<0 && !(port.input && port.kind==2));
            if(ImGui::Checkbox("##expose",&exposed)) graph.editorSetPortExposure(node.id,port.id,exposed);
            ImGui::SameLine(); ImGui::TextColored(theme::vec(kindColour(port.kind)),"%s %s",port.input?"IN":"OUT",port.name.toRawUTF8());
            ImGui::SameLine(); ImGui::TextDisabled(port.kind==0?"audio %d ch":port.kind==1?"MIDI":port.kind==2?"valeur":"transport",port.channels);
            auto& category=detailPortCategories_[{node.id,port.id}];
            if(field("##category",category.data(),category.size(),port.category))
                (void)graph.editorSetPortDetails(node.id,port.id,port.name,cydaw::base::Text::fromUTF8(category.data()));
            ui::tooltip(L("Catégorie de la prise","Socket category"));
            if(port.input) {
                if(ImGui::SmallButton("Create Input")) promoteValue(graph,node.id,port.id,{},true);
                if(port.kind==2) {ImGui::SameLine(); if(ImGui::SmallButton("Create Variable")) promoteValue(graph,node.id,port.id,{},false);}
            }
            ImGui::PopID();
        }
    if(node.boundary && ImGui::Button(L("Supprimer cette entrée/sortie","Delete this input/output"))) graph.editorRemoveBoundary(node.id);
    ImGui::PopID();
}

void GraphEditor::drawPorts()
{
    auto* slot=inWorkshop()?studio_.workshopGraph():(state_.selectedTrack?trackSlot(*state_.selectedTrack):nullptr);
    if(!slot) return;
    ui::sectionTitle(L("Contrat du graphe","Graph contract"));
    ImGui::TextWrapped("%s",L("Ajoutez uniquement les entrées et sorties nécessaires. Leur nom devient celui de la prise du module.",
                             "Add only the inputs and outputs needed. Their names become the module socket names."));
    ImGui::SetNextItemWidth(-1); ImGui::InputTextWithHint("##ioName",L("Nom de la prise","Socket name"),boundaryName_,sizeof(boundaryName_));
    ImGui::SetNextItemWidth(-1); ImGui::InputTextWithHint("##ioCategory",L("Catégorie / sous-catégorie","Category / subcategory"),boundaryCategory_,sizeof(boundaryCategory_));
    ImGui::SetNextItemWidth(-1); ImGui::Combo("##ioDirection",&boundaryDirection_,L("Entrée\0Sortie\0","Input\0Output\0"));
    ImGui::SetNextItemWidth(-1); ImGui::Combo("##ioType",&boundaryKind_,L("Audio\0MIDI\0Valeur / contrôle\0Transport\0","Audio\0MIDI\0Value / control\0Transport\0"));
    if(boundaryKind_==0) { ImGui::SetNextItemWidth(-1); ImGui::SliderInt(L("Canaux","Channels"),&boundaryChannels_,1,8); }
    if(ImGui::Button(L("Ajouter la prise","Add socket"),ImVec2(-1,0))) {
        const auto in=boundaryDirection_==0;
        const auto key=boundaryKind_==0?cydaw::base::Text(in?"graph-audio-input-":"graph-audio-output-")+cydaw::base::Text(boundaryChannels_)
            :cydaw::base::Text(boundaryKind_==1?(in?"graph-midi-input":"graph-midi-output"):(boundaryKind_==2?(in?"graph-value-input":"graph-value-output"):(in?"graph-transport-input":"graph-transport-output")));
        addBoundary(*slot,key,in);
        if(!selection_.empty()) { const auto id=*selection_.begin();
            if(boundaryName_[0]) slot->graph().editorSetAlias(id,cydaw::base::Text::fromUTF8(boundaryName_));
            for(const auto& n:slot->graph().editorNodes()) if(n.id==id) for(const auto& p:n.ports)
                slot->graph().editorSetPortDetails(id,p.id,boundaryName_[0]?cydaw::base::Text::fromUTF8(boundaryName_):p.name,cydaw::base::Text::fromUTF8(boundaryCategory_));
        }
    }
    ImGui::Separator();
    readScene(*slot);
    for(const auto& n:scene_.nodes()) if(n.boundary) {
        ImGui::PushID(static_cast<int>(n.id));
        if(ImGui::Selectable(n.title.toRawUTF8(),selection_.contains(n.id))) selection_={n.id};
        for(const auto& p:n.ports) if(p.category.isNotEmpty()) ImGui::TextDisabled("%s",p.category.toRawUTF8());
        if(ImGui::SmallButton(L("Supprimer","Delete"))) { slot->graph().editorRemoveBoundary(n.id); ImGui::PopID(); break; }
        ImGui::PopID();
    }
}

void GraphEditor::drawPrograms()
{
    auto* slot = inWorkshop() ? studio_.workshopGraph() : (state_.selectedTrack ? trackSlot(*state_.selectedTrack) : nullptr);
    if (slot == nullptr)
        return;
    auto& graph = slot->graph();
    if (programGraph_ != slot) {
        programGraph_ = slot;
        program_.clear();
        renamingProgram_ = -1;
        std::fill(programName_.begin(), programName_.end(), '\0');
    }
    ImGui::TextDisabled("%s", graph.editorGraphInfo().name.toRawUTF8());
    const auto& p = theme::palette();
    auto programs = graph.editorPrograms();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%s", L("Les réglages du périphérique gardés sous un nom : enregistrés avec lui, ils deviennent les "
                                "programmes du VST3 exporté (la liste de préréglages de l'hôte). Un clic en charge un.",
                                "The device's settings kept under a name: saved with it, they become the exported VST3's "
                                "programs (the host's preset list). A click loads one."));
    ImGui::PopTextWrapPos();
    ImGui::Spacing();

    if (ImGui::Button(L("Créer Init (valeurs par défaut)", "Create Init (default values)"))) {
        auto initName = cydaw::base::Text("Init");
        for (int n = 2; std::any_of(programs.begin(), programs.end(), [&](const auto& preset) { return preset.name == initName; }); ++n)
            initName = "Init " + cydaw::base::Text(n);
        programs.push_back(graph.editorCaptureProgram(initName, true));
        graph.editorSetPrograms(programs);
        state_.status = ui::Ls("Préréglage créé : ", "Preset created: ") + initName;
    }
    ui::tooltip(L("Enregistre les valeurs par défaut sans changer le son actuel.", "Saves default values without changing the current sound."));
    ImGui::Spacing();
    // Adding the settings as they are.
    const auto width = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(width - dp(96.0f));
    const auto entered = ImGui::InputTextWithHint("##programName", L("Nom du préréglage", "Preset name"), programName_.data(),
                                                  programName_.size(), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    const auto name = cydaw::base::Text::fromUTF8(programName_.data()).trim();
    const auto existing = std::find_if(programs.begin(), programs.end(), [&name](const auto& program) { return program.name == name; });
    ImGui::BeginDisabled(name.isEmpty());
    if (ui::primaryButton(existing != programs.end() ? L("Remplacer", "Replace") : L("Ajouter", "Add"), ImVec2(dp(88.0f), 0.0f))
        || (entered && name.isNotEmpty())) {
        ImGui::EndDisabled();
        auto captured = graph.editorCaptureProgram(name);
        if (existing != programs.end())
            *existing = std::move(captured);
        else
            programs.push_back(std::move(captured));
        graph.editorSetPrograms(programs);
        program_ = name;
        std::fill(programName_.begin(), programName_.end(), '\0');
        state_.status = ui::Ls("Préréglage enregistré : ", "Preset saved: ") + name;
        return;
    }
    ImGui::EndDisabled();
    ui::tooltip(L("Garde les réglages actuels sous ce nom", "Keeps the current settings under this name"));

    ImGui::Spacing();
    ui::sectionTitle(L("Préréglages du périphérique", "The device's presets"));
    if (programs.empty()) {
        ImGui::TextDisabled("%s", L("Aucun pour l'instant.", "None yet."));
        return;
    }
    auto changed = false;
    std::optional<std::size_t> remove;
    std::optional<std::pair<std::size_t, std::size_t>> swap;
    for (std::size_t index = 0; index < programs.size(); ++index) {
        auto& program = programs[index];
        ImGui::PushID(static_cast<int>(index));
        if (renamingProgram_ == static_cast<int>(index)) {
            ImGui::SetNextItemWidth(-dp(48.0f));
            if (ImGui::IsWindowAppearing() || !ImGui::IsAnyItemActive())
                ImGui::SetKeyboardFocusHere();
            const auto done = ImGui::InputText("##rename", programRename_.data(), programRename_.size(),
                                               ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            if (done || ImGui::Button("OK")) {
                const auto renamed = cydaw::base::Text::fromUTF8(programRename_.data()).trim();
                if (renamed.isNotEmpty() && std::none_of(programs.begin(), programs.end(), [&](const auto& other) { return &other != &program && other.name == renamed; })) {
                    if (program_ == program.name)
                        program_ = renamed;
                    program.name = renamed;
                    changed = true;
                }
                renamingProgram_ = -1;
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Escape))
                renamingProgram_ = -1;
        } else {
            const auto label = cydaw::base::Text(static_cast<int>(index) + 1) + ".  " + program.name;
            if (ImGui::Selectable(label.toRawUTF8(), program.name == program_)) {
                (void) graph.editorApplyProgram(program);
                program_ = program.name;
                state_.status = ui::Ls("Préréglage : ", "Preset: ") + program.name;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", (cydaw::base::Text(static_cast<int>(program.values.size()))
                                         + ui::Ls(" réglages", " settings")).toRawUTF8());
            if (ImGui::BeginPopupContextItem("##programMenu")) {
                if (ImGui::MenuItem(L("Charger", "Load"))) {
                    (void) graph.editorApplyProgram(program);
                    program_ = program.name;
                }
                if (ImGui::MenuItem(L("Remplacer par les réglages actuels", "Replace with the current settings"))) {
                    program = graph.editorCaptureProgram(program.name);
                    changed = true;
                }
                if (ImGui::MenuItem(L("Renommer", "Rename"))) {
                    renamingProgram_ = static_cast<int>(index);
                    std::fill(programRename_.begin(), programRename_.end(), '\0');
                    program.name.copyToUTF8(programRename_.data(), programRename_.size());
                }
                if (ImGui::MenuItem(L("Monter", "Move up"), nullptr, false, index > 0))
                    swap = std::make_pair(index, index - 1);
                if (ImGui::MenuItem(L("Descendre", "Move down"), nullptr, false, index + 1 < programs.size()))
                    swap = std::make_pair(index, index + 1);
                ImGui::Separator();
                ImGui::PushStyleColor(ImGuiCol_Text, theme::vec(p.record));
                if (ImGui::MenuItem(L("Supprimer", "Remove")))
                    remove = index;
                ImGui::PopStyleColor();
                ImGui::EndPopup();
            }
        }
        ImGui::PopID();
    }
    if (swap) {
        std::swap(programs[swap->first], programs[swap->second]);
        changed = true;
    }
    if (remove) {
        if (programs[*remove].name == program_)
            program_.clear();
        programs.erase(programs.begin() + static_cast<std::ptrdiff_t>(*remove));
        changed = true;
    }
    if (changed)
        graph.editorSetPrograms(programs);
    ImGui::Spacing();
    ImGui::TextDisabled("%s", L("Clic droit : remplacer, renommer, ordonner, supprimer.",
                                "Right click: replace, rename, order, remove."));
}


} // namespace cydaw::v2
