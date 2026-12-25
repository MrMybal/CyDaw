#include "GraphEditor.h"

#include "GraphLayout.h"
#include "Icons.h"
#include "Theme.h"
#include "Widgets.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cstdio>

// Functions as the editor shows them — made from the cards picked, put in a
// graph, the one opened and who follows it — and the sockets a graph has of
// its own: added, named, put in order, taken out.

namespace cydaw::v2 {

using ui::dp;
using ui::L;

GraphSlot* GraphEditor::shownSlot()
{
    return inWorkshop() ? studio_.workshopGraph() : (state_.selectedTrack ? trackSlot(*state_.selectedTrack) : nullptr);
}

void GraphEditor::makeFunction(GraphSlot& slot)
{
    if (selection_.empty()) {
        refuse(ui::Ls("Choisissez d'abord les cartes de la fonction", "Pick the function's cards first"));
        return;
    }
    if (showingModulation_) {
        refuse(ui::Ls("Pas de fonction dans une modulation", "No function in a modulation graph"));
        return;
    }
    // Its name first: made and named in one step.
    functionName_[0] = 0;
    if (selection_.size() == 1)
        if (const auto module = slot.graph().editorModuleOf(*selection_.begin()))
            std::snprintf(functionName_, sizeof(functionName_), "%s", module->name.toRawUTF8());
    pendingPopup_ = functionNameId_;
}

void GraphEditor::functionNamePopup(GraphSlot& slot)
{
    if (!ImGui::BeginPopup("##functionName"))
        return;
    ImGui::TextUnformatted(L("Nom de la fonction", "The function's name"));
    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(dp(260.0f));
    const auto entered = ImGui::InputTextWithHint("##name", L("Fonction", "Function"), functionName_, sizeof(functionName_),
                                                  ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    ImGui::TextDisabled("%s", L("Gardée dans la bibliothèque, à utiliser dans tous les graphes.", "Kept in the library, to use in any graph."));
    if (ui::primaryButton(L("Créer", "Create")) || entered) {
        cydaw::base::Text error;
        const auto card = studio_.createFunction(slot, { selection_.begin(), selection_.end() }, cydaw::base::Text::fromUTF8(functionName_).trim(), error);
        if (error.isNotEmpty())
            refuse(error);
        if (card != 0) {
            selection_ = { card };
            pickedComments_.clear();
        }
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void GraphEditor::functionMenu(GraphSlot& slot)
{
    ImGui::BeginDisabled(selection_.empty() || showingModulation_);
    if (ImGui::MenuItem(L("Faire une fonction des cartes choisies", "Make the cards picked a function"), "Ctrl+Shift+G"))
        makeFunction(slot);
    ImGui::EndDisabled();
    ui::tooltip(L("Des cartes gardées sous un nom : à utiliser dans tous les graphes, et changées partout à la fois.",
                  "Cards kept under a name: to use in any graph, and changed everywhere at once."));
    if (showingModulation_ || !ImGui::BeginMenu(L("Fonctions", "Functions")))
        return;
    const auto functions = studio_.functions();
    if (functions.empty())
        ImGui::TextDisabled("%s", L("Aucune encore.", "None yet."));
    for (const auto& function : functions) {
        ImGui::PushID(function.key.toRawUTF8());
        char uses[48] {};
        if (function.uses > 0)
            std::snprintf(uses, sizeof(uses), L("%d utilisation(s)", "%d use(s)"), function.uses);
        if (ImGui::BeginMenu(function.name.toRawUTF8())) {
            if (uses[0] != 0)
                ImGui::TextDisabled("%s", uses);
            if (function.description.isNotEmpty())
                ImGui::TextDisabled("%s", function.description.toRawUTF8());
            if (ImGui::MenuItem(L("Mettre dans ce graphe", "Put in this graph"))) {
                cydaw::base::Text error;
                const auto middle = screenToWorld({ (canvasMin_.x + canvasMax_.x) * 0.5f, (canvasMin_.y + canvasMax_.y) * 0.5f });
                if (const auto id = studio_.insertFunction(slot, function.key, worldToFraction(middle), error); id != 0)
                    selection_ = { id };
                else
                    refuse(error);
            }
            libraryActions(function);
            ImGui::EndMenu();
        }
        ImGui::PopID();
    }
    ImGui::EndMenu();
}

void GraphEditor::libraryActions(const Studio::Function& function)
{
    const auto kept = function.file != cydaw::base::File();
    const auto done = [this](const cydaw::base::Result& result) {
        if (result.failed())
            refuse(result.getErrorMessage());
    };
    if (function.uses > 0 && (!kept || function.differs)
        && ImGui::MenuItem(kept ? L("Mettre à jour la bibliothèque", "Update the library") : L("Garder dans la bibliothèque", "Keep in the library")))
        done(studio_.saveFunction(function.key));
    if (function.uses > 0 && function.differs && ImGui::MenuItem(L("Reprendre celle de la bibliothèque", "Take the library's")))
        done(studio_.takeLibraryFunction(function.key));
    if (kept && ImGui::MenuItem(L("Ôter de la bibliothèque", "Remove from the library")))
        done(studio_.removeLibraryFunction(function.key));
    if (kept)
        ui::tooltip(L("À la corbeille ; les graphes qui l'utilisent la gardent.", "To the recycle bin; the graphs that use it keep it."));
}

void GraphEditor::functionBanner()
{
    // Over the canvas, when a function is what is open: who changes with it.
    if (!inWorkshop())
        return;
    const auto key = studio_.workshopFunction();
    if (key.isEmpty())
        return;
    const auto function = studio_.function(key);
    if (!function)
        return;
    const auto& p = theme::palette();
    const auto colour = IM_COL32(0x4f, 0x8d, 0xff, 0xff);
    const auto height = ImGui::GetFrameHeight() + dp(6.0f);
    const auto min = ImGui::GetCursorScreenPos();
    const auto width = ImGui::GetContentRegionAvail().x;
    auto* list = ImGui::GetWindowDrawList();
    list->AddRectFilled(min, { min.x + width, min.y + height }, theme::mix(p.bg1, colour, 0.16f), dp(4.0f));
    list->AddRectFilled(min, { min.x + dp(4.0f), min.y + height }, colour, dp(4.0f), ImDrawFlags_RoundCornersLeft);
    ImGui::SetCursorScreenPos({ min.x + dp(12.0f), min.y + dp(3.0f) });
    ImGui::AlignTextToFramePadding();
    ImGui::PushFont(theme::boldFont(), 0.0f);
    ImGui::TextUnformatted(L("Fonction", "Function"));
    ImGui::PopFont();
    ImGui::SameLine(0.0f, dp(10.0f));
    char text[128] {};
    if (function->uses > 1)
        std::snprintf(text, sizeof(text), L("ce qui change ici change ses %d utilisations", "what changes here changes its %d uses"), function->uses);
    else
        std::snprintf(text, sizeof(text), "%s", L("utilisée ici seulement", "used only here"));
    ImGui::TextDisabled("%s", text);
    ImGui::SameLine(0.0f, dp(14.0f));
    if (function->uses > 1) {
        if (ImGui::Button(L("Faire de celle-ci la sienne", "Make this one its own")))
            pendingOwn_ = true;
        ui::tooltip(L("Cette carte garde ce graphe et ne suit plus les autres.", "This card keeps this graph and no longer follows the others."));
        ImGui::SameLine(0.0f, dp(6.0f));
    }
    const auto kept = function->file != cydaw::base::File();
    if (!kept || function->differs) {
        if (ImGui::Button(kept ? L("Mettre à jour la bibliothèque", "Update the library") : L("Garder dans la bibliothèque", "Keep in the library")))
            if (const auto saved = studio_.saveFunction(key); saved.failed())
                refuse(saved.getErrorMessage());
        if (kept) {
            ImGui::SameLine(0.0f, dp(6.0f));
            if (ImGui::Button(L("Reprendre celle de la bibliothèque", "Take the library's")))
                pendingTake_ = key;
        }
    } else {
        ImGui::TextDisabled("%s", L("la même que dans la bibliothèque", "the same as in the library"));
    }
    ImGui::SetCursorScreenPos({ min.x, min.y + height + ImGui::GetStyle().ItemSpacing.y });
    ImGui::Dummy({ 0.0f, 0.0f });
}

void GraphEditor::drawPorts()
{
    auto* slot = shownSlot();
    if (slot == nullptr)
        return;
    auto& graph = slot->graph();
    const auto& p = theme::palette();
    readScene(*slot);
    if (const auto key = inWorkshop() ? studio_.workshopFunction() : cydaw::base::Text(); key.isNotEmpty()) {
        ui::sectionTitle(L("Fonction", "Function"));
        const auto info = graph.editorGraphInfo();
        const auto field = [](const char* id, char* buffer, const std::size_t size, const cydaw::base::Text& value, const char* hint) {
            if (ImGui::GetActiveID() != ImGui::GetID(id))
                std::snprintf(buffer, size, "%s", value.toRawUTF8());
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputTextWithHint(id, hint, buffer, size);
            return ImGui::IsItemDeactivatedAfterEdit();
        };
        if (field("##functionName", functionName_, sizeof(functionName_), info.name, L("Nom", "Name")))
            if (const auto name = cydaw::base::Text::fromUTF8(functionName_).trim(); name.isNotEmpty()) {
                auto next = info;
                next.name = name;
                graph.editorSetGraphInfo(next);
            }
        if (field("##functionDescription", functionDescription_, sizeof(functionDescription_), info.description, L("Ce qu'elle fait", "What it does"))) {
            auto next = info;
            next.description = cydaw::base::Text::fromUTF8(functionDescription_);
            graph.editorSetGraphInfo(next);
        }
        ImGui::Spacing();
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%s", L("Ce que ce graphe reçoit et donne : une prise chacun sur sa carte, dans cet ordre.",
                                "What this graph takes and gives: a socket each on its card, in this order."));
    ImGui::PopTextWrapPos();
    std::optional<std::uint64_t> remove;
    std::optional<std::pair<std::uint64_t, int>> move;
    const auto high = ImGui::GetFrameHeight();
    for (const auto input : { true, false }) {
        ImGui::Spacing();
        ui::sectionTitle(input ? L("Entrées", "Inputs") : L("Sorties", "Outputs"));
        ImGui::PushID(input ? "inputs" : "outputs");
        std::vector<const EditorNode*> rows;
        for (const auto& node : scene_.nodes())
            if (node.boundary && !node.ports.empty() && node.ports.front().input != input)
                rows.push_back(&node);
        // In the order their card has them: the sound first, then the others,
        // each as it comes in the graph.
        std::ranges::stable_sort(rows, [](const auto* a, const auto* b) { return (a->ports.front().kind != 0) < (b->ports.front().kind != 0); });
        for (std::size_t at = 0; at < rows.size(); ++at) {
            const auto& node = *rows[at];
            const auto& port = node.ports.front();
            ImGui::PushID(static_cast<int>(node.id));
            const auto origin = ImGui::GetCursorScreenPos();
            const auto width = ImGui::GetContentRegionAvail().x;
            const auto buttons = node.protectedNode ? 0.0f : high * 3.0f;
            auto* list = ImGui::GetWindowDrawList();
            if (renamingBoundary_ == node.id) {
                ImGui::SetCursorScreenPos({ origin.x + high, origin.y });
                ImGui::SetNextItemWidth(width - high);
                if (std::exchange(focusRename_, false))
                    ImGui::SetKeyboardFocusHere();
                const auto entered = ImGui::InputText("##rename", boundaryRename_, sizeof(boundaryRename_),
                                                      ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
                if (entered || ImGui::IsItemDeactivated()) {
                    const auto cancelled = !entered && ImGui::IsKeyPressed(ImGuiKey_Escape);
                    if (const auto name = cydaw::base::Text::fromUTF8(boundaryRename_).trim(); !cancelled && name.isNotEmpty() && name != node.title)
                        graph.editorSetAlias(node.id, name);
                    renamingBoundary_.reset();
                }
            } else {
                if (ImGui::InvisibleButton("##row", { std::max(1.0f, width - buttons), high })) {
                    selection_ = { node.id };
                    pickedComments_.clear();
                }
                if (ImGui::IsItemHovered() || selection_.contains(node.id))
                    list->AddRectFilled(origin, { origin.x + width, origin.y + high }, theme::alpha(p.accent, selection_.contains(node.id) ? 0.25f : 0.12f), dp(3.0f));
                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !node.protectedNode) {
                    renamingBoundary_ = node.id;
                    focusRename_ = true;
                    std::snprintf(boundaryRename_, sizeof(boundaryRename_), "%s", node.title.toRawUTF8());
                }
                ui::tooltip(L("Double-clic : la renommer", "Double click: rename it"));
                const auto y = origin.y + (high - ImGui::GetFontSize()) * 0.5f;
                const auto what = port.kind == 0 ? (port.channels == 1 ? cydaw::base::Text("Mono") : port.channels == 2 ? ui::Ls("Stéréo", "Stereo")
                                                                                                       : cydaw::base::Text(port.channels) + ui::Ls(" canaux", " channels"))
                                  : port.kind == 1 ? cydaw::base::Text("MIDI")
                                  : port.kind == 2 ? ui::Ls("Valeur", "Value")
                                                   : cydaw::base::Text("Transport");
                const auto extent = ImGui::CalcTextSize(what.toRawUTF8()).x;
                const auto room = width - buttons - high - extent - dp(12.0f);
                ui::clippedText(list, { origin.x + high, y }, std::max(dp(30.0f), room), p.text, node.title.toRawUTF8());
                if (room > dp(60.0f))
                    list->AddText({ origin.x + width - buttons - extent - dp(6.0f), y }, p.textFaint, what.toRawUTF8());
                if (!node.protectedNode) {
                    const ImVec2 size(high, high);
                    // The sound's are always first.
                    const auto same = [&](const std::size_t other) {
                        return other < rows.size() && !rows[other]->protectedNode && (rows[other]->ports.front().kind == 0) == (port.kind == 0);
                    };
                    ImGui::SetCursorScreenPos({ origin.x + width - buttons, origin.y });
                    ImGui::BeginDisabled(at == 0 || !same(at - 1));
                    if (ui::iconButton(icon::chevronUp, L("Plus haut", "Up"), false, 0, size))
                        move = { node.id, -1 };
                    ImGui::EndDisabled();
                    ImGui::SameLine(0.0f, 0.0f);
                    ImGui::BeginDisabled(!same(at + 1));
                    if (ui::iconButton(icon::chevronDown, L("Plus bas", "Down"), false, 0, size))
                        move = { node.id, 1 };
                    ImGui::EndDisabled();
                    ImGui::SameLine(0.0f, 0.0f);
                    if (ui::iconButton(icon::trash, L("L'enlever, avec ses câbles", "Take it out, with its cables"), false, 0, size))
                        remove = node.id;
                }
            }
            drawPin(list, port, { origin.x + high * 0.5f, origin.y + high * 0.5f }, dp(5.0f), kindColour(port.kind), true, dp(1.2f));
            ImGui::SetCursorScreenPos({ origin.x, origin.y + high + dp(1.0f) });
            ImGui::Dummy({ 0.0f, 0.0f });
            ImGui::PopID();
        }
        if (rows.empty())
            ImGui::TextDisabled("%s", L("Aucune.", "None."));
        if (ImGui::Button((cydaw::base::Text::fromUTF8(icon::add) + "  " + (input ? ui::Ls("Ajouter une entrée", "Add an input") : ui::Ls("Ajouter une sortie", "Add an output")))
                              .toRawUTF8()))
            ImGui::OpenPopup("##addSocket");
        if (ImGui::BeginPopup("##addSocket")) {
            boundaryItems(*slot, input);
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (move)
        (void) graph.editorMoveBoundary(move->first, move->second);
    if (remove) {
        graph.editorRemoveBoundary(*remove);
        selection_.erase(*remove);
    }
}

void GraphEditor::boundaryItems(GraphSlot& slot, const bool input)
{
    const auto add = [&](const cydaw::base::Text& key) {
        addBoundary(slot, key, input);
        // Named at once.
        if (selection_.size() == 1)
            for (const auto& node : slot.graph().editorNodes())
                if (node.id == *selection_.begin() && node.boundary) {
                    renamingBoundary_ = node.id;
                    focusRename_ = true;
                    std::snprintf(boundaryRename_, sizeof(boundaryRename_), "%s", node.title.toRawUTF8());
                }
    };
    const auto audio = [input](const int channels) {
        return cydaw::base::Text(input ? "graph-audio-input-" : "graph-audio-output-") + cydaw::base::Text(channels);
    };
    if (ImGui::MenuItem("Audio mono"))
        add(audio(1));
    if (ImGui::MenuItem(L("Audio stéréo", "Stereo audio")))
        add(audio(2));
    if (ImGui::BeginMenu(L("Audio, plus de canaux", "Audio, more channels"))) {
        for (const auto channels : { 3, 4, 5, 6, 8 })
            if (ImGui::MenuItem((cydaw::base::Text(channels) + ui::Ls(" canaux", " channels")).toRawUTF8()))
                add(audio(channels));
        ImGui::EndMenu();
    }
    if (ImGui::MenuItem("MIDI"))
        add(input ? "graph-midi-input" : "graph-midi-output");
    if (ImGui::MenuItem(L("Valeur (LFO, macro…)", "Value (LFO, macro…)")))
        add(input ? "graph-value-input" : "graph-value-output");
    if (ImGui::MenuItem("Transport"))
        add(input ? "graph-transport-input" : "graph-transport-output");
}

} // namespace cydaw::v2
