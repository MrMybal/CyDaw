#include "GraphEditor.h"

#include "GraphLayout.h"
#include "Icons.h"
#include "ImGuiHost.h"
#include "Theme.h"
#include "Widgets.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

// Finding a card in the graph shown (Ctrl+F): by its name, its kind, one of
// its settings, the name of a cable or a comment; each one found is shown.

namespace cydaw::v2 {

using ui::dp;
using ui::L;

namespace {

bool holdsWords(const cydaw::base::Text& text, const cydaw::base::TextList& words)
{
    return std::ranges::all_of(words, [&text](const auto& word) { return text.contains(word); });
}

} // namespace

std::pair<std::vector<std::uint64_t>, std::vector<std::uint64_t>> GraphEditor::cardsNamed(const GraphScene& scene, const cydaw::base::Text& query)
{
    std::vector<std::pair<int, std::uint64_t>> cards;
    std::vector<std::uint64_t> comments;
    const auto words = cydaw::base::TextList::fromTokens(folded(query.trim()), " ", "");
    if (words.empty())
        return {};
    for (const auto& card : scene.cards()) {
        const auto& node = *card.node;
        // Its name first, then what it is, then what it holds.
        auto text = folded(node.title + " " + node.alias);
        if (holdsWords(text, words)) {
            cards.push_back({ 0, node.id });
            continue;
        }
        text += " " + folded(node.typeTitle + " " + node.typeKey + " " + node.category);
        if (holdsWords(text, words)) {
            cards.push_back({ 1, node.id });
            continue;
        }
        for (const auto& parameter : node.parameters)
            text += " " + folded(parameter.label);
        for (const auto* side : { &card.inputs, &card.outputs })
            for (const auto& socket : *side)
                text += " " + folded(cydaw::base::Text::fromUTF8(socket.label.c_str()));
        for (const auto& cable : scene.cables())
            if (cable.link.isNotEmpty() && (cable.source == node.id || cable.destination == node.id))
                text += " " + folded(cable.link);
        text += " " + folded(node.description + " " + node.problem);
        if (holdsWords(text, words))
            cards.push_back({ 2, node.id });
    }
    std::ranges::stable_sort(cards, {}, &std::pair<int, std::uint64_t>::first);
    for (const auto& comment : scene.comments())
        if (holdsWords(folded(comment.title), words))
            comments.push_back(comment.id);
    std::vector<std::uint64_t> ids;
    for (const auto& [rank, id] : cards)
        ids.push_back(id);
    return { std::move(ids), std::move(comments) };
}

void GraphEditor::openFind()
{
    if (!finding_) {
        findScroll_ = view_->scroll;
        findZoom_ = view_->zoom;
        found_.clear();
        foundComments_.clear();
        foundQuery_ = {};
    }
    finding_ = focusFind_ = true;
}

void GraphEditor::closeFind(const bool back)
{
    finding_ = false;
    // The keyboard goes back to the cards.
    focusCanvas_ = true;
    if (back && view_ != nullptr && findZoom_ > 0.0f) {
        view_->scroll = findScroll_;
        view_->zoom = findZoom_;
        view_->zoomTarget = 0.0f;
        view_->touched = true;
    }
    found_.clear();
    foundComments_.clear();
}

void GraphEditor::findCards()
{
    const auto query = cydaw::base::Text::fromUTF8(findText_).trim();
    const auto* graph = static_cast<const GraphSlot*>(currentGraph_);
    const auto serial = graph->graph().editorSerial();
    if (query == foundQuery_ && serial == foundSerial_)
        return;
    const auto asked = query != foundQuery_;
    foundQuery_ = query;
    foundSerial_ = serial;
    std::tie(found_, foundComments_) = cardsNamed(scene_, query);
    if (asked) {
        foundAt_ = 0;
        showFound();
    }
}

void GraphEditor::showFound()
{
    const auto count = static_cast<int>(found_.size() + foundComments_.size());
    if (count == 0)
        return;
    foundAt_ = (foundAt_ % count + count) % count;
    // Large enough to be read.
    view_->zoom = std::max(view_->zoom, 0.85f);
    if (foundAt_ < static_cast<int>(found_.size())) {
        showCard(found_[static_cast<std::size_t>(foundAt_)]);
        return;
    }
    const auto id = foundComments_[static_cast<std::size_t>(foundAt_) - found_.size()];
    for (const auto& comment : scene_.comments())
        if (comment.id == id) {
            selection_.clear();
            pickedComments_ = { id };
            const auto s = scale();
            view_->scroll = { (comment.position.x + comment.size.x * 0.5f) * graph_layout::worldX - (canvasMax_.x - canvasMin_.x) * 0.5f / s,
                              (comment.position.y + comment.size.y * 0.5f) * graph_layout::worldY - (canvasMax_.y - canvasMin_.y) * 0.5f / s };
            view_->zoomTarget = 0.0f;
            view_->touched = true;
        }
}

void GraphEditor::drawFind()
{
    if (!finding_)
        return;
    const auto& p = theme::palette();
    findCards();
    const auto count = static_cast<int>(found_.size() + foundComments_.size());
    // Every one found is ringed; the one shown is the selection.
    auto* list = ImGui::GetWindowDrawList();
    for (const auto id : found_)
        if (const auto* card = scene_.card(id); card != nullptr && card->visible)
            list->AddRect({ card->min.x - dp(4.0f), card->min.y - dp(4.0f) }, { card->max.x + dp(4.0f), card->max.y + dp(4.0f) },
                          theme::alpha(p.warn, 0.8f), dp(7.0f), dp(2.0f));
    const auto high = ImGui::GetFrameHeight();
    const ImVec2 size(std::min(dp(380.0f), canvasMax_.x - canvasMin_.x - dp(20.0f)), high + dp(10.0f));
    ImGui::SetCursorScreenPos({ canvasMin_.x + dp(10.0f), canvasMin_.y + dp(10.0f) });
    ImGui::PushStyleColor(ImGuiCol_ChildBg, p.bg1);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(6.0f), dp(5.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, dp(5.0f));
    auto step = 0;
    if (ImGui::BeginChild("##find", size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", icon::search);
        ImGui::SameLine(0.0f, dp(5.0f));
        if (std::exchange(focusFind_, false))
            ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - high * 3.0f - dp(62.0f));
        const auto entered = ImGui::InputTextWithHint("##findText", L("Trouver une carte, un réglage…", "Find a card, a setting…"), findText_, sizeof(findText_),
                                                      ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        const auto typing = ImGui::IsItemActive() || ImGui::IsItemDeactivated();
        if (entered) {
            step = ImGui::GetIO().KeyShift ? -1 : 1;
            focusFind_ = true;
        }
        if (typing && ImGui::IsKeyPressed(ImGuiKey_DownArrow, true))
            step = 1;
        if (typing && ImGui::IsKeyPressed(ImGuiKey_UpArrow, true))
            step = -1;
        if (typing && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            closeFind(true);
        ImGui::SameLine(0.0f, dp(6.0f));
        char text[32] {};
        if (foundQuery_.isNotEmpty())
            std::snprintf(text, sizeof(text), "%d / %d", count > 0 ? foundAt_ + 1 : 0, count);
        const auto at = ImGui::GetCursorScreenPos();
        ui::centredText(ImGui::GetWindowDrawList(), at, { at.x + dp(52.0f), at.y + high }, count == 0 && foundQuery_.isNotEmpty() ? p.warn : p.textDim, text);
        ImGui::Dummy({ dp(52.0f), high });
        ImGui::SameLine(0.0f, 0.0f);
        if (ui::iconButton(icon::chevronUp, L("Le précédent (Maj+Entrée)", "Previous (Shift+Enter)")))
            step = -1;
        ImGui::SameLine(0.0f, 0.0f);
        if (ui::iconButton(icon::chevronDown, L("Le suivant (Entrée)", "Next (Enter)")))
            step = 1;
        ImGui::SameLine(0.0f, 0.0f);
        if (ui::iconButton(icon::close, L("Fermer et rester ici (Échap : revenir où l'on était)", "Close and stay here (Esc: back to where you were)")))
            closeFind(false);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    if (finding_ && step != 0 && count > 0) {
        foundAt_ += step;
        showFound();
    }
}

} // namespace cydaw::v2
