#include "GraphEditor.h"

#include "GraphLayout.h"
#include "Icons.h"
#include "NodeTree.h"
#include "Theme.h"
#include "Widgets.h"

#include <cydaw/base/Properties.h>

#include <algorithm>
#include <cstdio>
#include <functional>

// The palette of nodes, at the pointer: what fits the cable in hand, the ones
// used most first, then the tree of all of them; walked with the arrows as
// well as with the pointer.

namespace cydaw::v2 {

using ui::dp;
using ui::L;

namespace {

constexpr auto kUses = "graphPaletteUses";
constexpr std::size_t kFrequent = 7;

ImU32 toImColour(const cydaw::base::Colour colour)
{
    return IM_COL32(colour.getRed(), colour.getGreen(), colour.getBlue(), colour.getAlpha());
}

} // namespace

cydaw::base::Text GraphEditor::folded(const cydaw::base::Text& text)
{
    auto out = text.toLowerCase();
    static const char* pairs[][2] = { { "é", "e" }, { "è", "e" }, { "ê", "e" }, { "ë", "e" }, { "à", "a" }, { "â", "a" },
                                      { "ä", "a" }, { "î", "i" }, { "ï", "i" }, { "ô", "o" }, { "ö", "o" }, { "ù", "u" },
                                      { "û", "u" }, { "ü", "u" }, { "ç", "c" } };
    for (const auto& pair : pairs)
        out = out.replace(cydaw::base::Text::fromUTF8(pair[0]), pair[1]);
    return out;
}

std::map<std::string, int> GraphEditor::nodeUses(Studio& studio)
{
    // "gain 12;lfo 4": how often each was put in a graph.
    std::map<std::string, int> uses;
    const auto text = studio.settings().getValue(kUses).toStdString();
    for (std::size_t from = 0; from < text.size();) {
        const auto to = std::min(text.find(';', from), text.size());
        const auto entry = text.substr(from, to - from);
        if (const auto space = entry.rfind(' '); space != std::string::npos && space > 0)
            uses[entry.substr(0, space)] = std::clamp(std::atoi(entry.c_str() + space + 1), 0, 100'000);
        from = to + 1;
    }
    return uses;
}

void GraphEditor::countNodeUse(Studio& studio, const cydaw::base::Text& key)
{
    const auto name = key.toStdString();
    if (name.empty() || name.find(';') != std::string::npos)
        return;
    auto uses = nodeUses(studio);
    ++uses[name];
    // The two hundred most used are enough to rank by.
    std::vector<std::pair<int, std::string>> order;
    for (const auto& [node, count] : uses)
        order.push_back({ -count, node });
    std::ranges::sort(order);
    std::string text;
    for (std::size_t at = 0; at < order.size() && at < 200; ++at)
        text += order[at].second + " " + std::to_string(-order[at].first) + ";";
    studio.settings().setValue(kUses, cydaw::base::Text::fromUTF8(text.c_str()));
}

// ("low" is in "slow" and "follow": in a sentence, words count from their start.)
static bool beginsAWord(const cydaw::base::Text& text, const cydaw::base::Text& word)
{
    return text.startsWith(word) || text.contains(" " + word) || text.contains("-" + word) || text.contains("'" + word) || text.contains("(" + word);
}

int GraphEditor::matchScore(const EditorNodeType& type, const cydaw::base::Text& query, const int uses, const int kind, const bool intoIt)
{
    // Every word somewhere, the best place it was found counting; then what
    // fits first and what is used most.
    if (query.isEmpty())
        return 1 + std::min(uses, 40);
    const auto title = folded(type.title);
    const auto key = folded(type.key);
    auto score = 0;
    auto words = 0;
    for (const auto& word : cydaw::base::TextList::fromTokens(query, " ", "")) {
        if (word.isEmpty())
            continue;
        ++words;
        if (title.startsWith(word))
            score += 100;
        else if (title.contains(" " + word) || title.contains("-" + word))
            score += 80;
        else if (title.contains(word))
            score += 60;
        else if (key.contains(word))
            score += 45;
        else if (folded(type.category).contains(word) || folded(type.moduleCategory).contains(word))
            score += 25;
        else if (beginsAWord(folded(type.description), word))
            score += 10;
        else {
            // The letters its words begin with ("mr": Map Range).
            cydaw::base::Text initials;
            auto begins = true;
            for (auto letter = 0; letter < title.length(); ++letter) {
                const auto text = title.substring(letter, letter + 1);
                if (begins && text != " " && text != "-")
                    initials += text;
                begins = text == " " || text == "-";
            }
            if (word.length() < 2 || !initials.startsWith(word))
                return 0;
            score += 50;
        }
    }
    if (words == 0)
        return 1 + std::min(uses, 40);
    score /= words;
    if (title == query)
        score += 60;
    if (kind >= 0 && (intoIt ? type.inputKind : type.outputKind) == kind)
        score += 6;
    return score + std::min(uses, 20);
}

void GraphEditor::openSearch(const ImVec2 screenPosition, std::optional<PendingWire> wire)
{
    searchScreen_ = screenPosition;
    searchWorld_ = screenToWorld(screenPosition);
    searchWire_ = wire;
    searchCable_.reset();
    searchTypes_.clear();
    searchFunctions_.clear();
    searchText_[0] = 0;
    searchHighlight_ = 0;
    focusSearch_ = true;
    paletteStale_ = true;
    paletteMoved_ = true;
    paletteOpen_ = { "\x01" };
    pendingPopup_ = searchMenuId_;
}

void GraphEditor::buildPalette(const cydaw::base::Text& query)
{
    paletteRows_.clear();
    const auto uses = nodeUses(studio_);
    const auto usesOf = [&uses](const cydaw::base::Text& key) {
        const auto found = uses.find(key.toStdString());
        return found != uses.end() ? found->second : 0;
    };
    // What can go there.
    const auto fits = [this](const std::vector<int>& in, const std::vector<int>& out) {
        const auto has = [](const std::vector<int>& kinds, const int kind) { return std::ranges::find(kinds, kind) != kinds.end(); };
        if (showingModulation_) {
            // Values only: no audio, no MIDI.
            const auto valuesOnly = [](const std::vector<int>& kinds) {
                return std::ranges::all_of(kinds, [](const int kind) { return kind == 2 || kind == 3; });
            };
            if ((in.empty() && out.empty()) || !valuesOnly(in) || !valuesOnly(out))
                return false;
        }
        if (searchWire_ && !has(searchWire_->fromOutput ? in : out, searchWire_->kind))
            return false;
        return !searchCable_ || (has(in, searchCable_->kind) && has(out, searchCable_->kind));
    };
    struct Candidate {
        PaletteRow row;
        int score;
        int used;
        cydaw::base::Text category;
        cydaw::base::Text title;
    };
    std::vector<Candidate> candidates;
    const auto kind = searchWire_ ? searchWire_->kind : searchCable_ ? searchCable_->kind : -1;
    const auto into = !searchWire_ || searchWire_->fromOutput;
    for (const auto& type : searchTypes_) {
        // Functions have a branch of their own.
        if (type.hidden || app::GraphDocument::isFunctionKey(type.key) || !fits(type.inputKinds, type.outputKinds))
            continue;
        const auto used = usesOf(type.key);
        if (const auto score = matchScore(type, query, used, kind, into); score > 0)
            candidates.push_back({ { &type, {}, {}, 0, 0, false, {} }, score, used, type.category, type.title });
    }
    std::vector<Candidate> functions;
    for (const auto& function : searchFunctions_) {
        if (!fits(function.inputKinds, function.outputKinds))
            continue;
        EditorNodeType described;
        described.key = function.key;
        described.title = function.name;
        described.category = "functions fonctions";
        described.description = function.description;
        const auto used = usesOf(function.key);
        if (const auto score = matchScore(described, query, used, kind, into); score > 0)
            functions.push_back({ { nullptr, function.key, function.name, 0, 0, false, {} }, score, used, {}, function.name });
    }
    const auto ranked = [](const Candidate& a, const Candidate& b) {
        if (a.score != b.score)
            return a.score > b.score;
        // The one with nothing else in its name.
        if (a.title.length() != b.title.length())
            return a.title.length() < b.title.length();
        if (a.category != b.category)
            return a.category < b.category;
        return a.title.compareNatural(b.title) < 0;
    };
    if (query.isNotEmpty()) {
        candidates.insert(candidates.end(), functions.begin(), functions.end());
        std::ranges::stable_sort(candidates, ranked);
        for (auto& candidate : candidates)
            paletteRows_.push_back(std::move(candidate.row));
        return;
    }

    const auto branch = [this](const cydaw::base::Text& name, const int depth, const int count, const std::string& path) {
        PaletteRow row;
        row.name = name;
        row.depth = depth;
        row.count = count;
        row.path = cydaw::base::Text::fromUTF8(path.c_str());
        row.open = paletteOpen_.contains(path);
        paletteRows_.push_back(row);
        return row.open;
    };
    const auto leaf = [this](PaletteRow row, const int depth) {
        row.depth = depth;
        paletteRows_.push_back(std::move(row));
    };
    // The ones used most, or, before any was, the ones that usually go there.
    std::vector<const Candidate*> frequent;
    for (const auto* list : { &candidates, &functions })
        for (const auto& candidate : *list)
            if (candidate.used > 0)
                frequent.push_back(&candidate);
    std::ranges::stable_sort(frequent, [](const auto* a, const auto* b) { return a->used > b->used; });
    static const std::vector<std::string> usual[2][4] = {
        { { "eq-pro", "comp-pro", "filter-pro", "drive", "reverb-pro", "delay", "gain" },
          { "arpege", "accords", "note-filter", "velocity-map", "midi-transpose" },
          { "map-range", "value-multiply", "value-add", "value-clamp", "value-display", "control-math" },
          { "transport-reader", "transport-tempo" } },
        { { "oscillator", "noise", "sampler", "audio-sum", "gain", "filter-pro" },
          { "arpege", "accords", "note-filter", "velocity-map", "midi-transpose" },
          { "lfo", "macro", "envelope-follower", "value-constant", "map-range", "value-multiply", "value-add" },
          {} },
    };
    for (const auto& key : usual[into ? 0 : 1][std::clamp(kind, 0, 3)]) {
        if (frequent.size() >= kFrequent)
            break;
        const auto found = std::ranges::find_if(candidates, [&key](const auto& candidate) { return candidate.row.type->key == cydaw::base::Text(key.c_str()); });
        if (found != candidates.end() && std::ranges::find(frequent, &*found) == frequent.end())
            frequent.push_back(&*found);
    }
    if (frequent.size() > kFrequent)
        frequent.resize(kFrequent);
    if (!frequent.empty() && branch(kind >= 0 ? ui::Ls("Suggérés", "Suggested") : ui::Ls("Fréquents", "Frequent"), 0, static_cast<int>(frequent.size()), "\x01"))
        for (const auto* candidate : frequent)
            leaf(candidate->row, 1);
    std::vector<const node_tree::Type*> kept;
    for (const auto& candidate : candidates)
        kept.push_back(candidate.row.type);
    const auto walk = [&](const auto& self, const node_tree::Branch& from, const int depth, const std::string& path) -> void {
        for (const auto& child : from.children) {
            const auto name = path + child.name.toStdString() + "\x1f";
            if (branch(child.name, depth, child.count, name))
                self(self, child, depth + 1, name);
        }
        for (const auto* type : from.leaves)
            leaf({ type, {}, {}, 0, 0, false, {} }, depth);
    };
    walk(walk, node_tree::build(kept), 0, {});
    if (!functions.empty() && branch(ui::Ls("Fonctions", "Functions"), 0, static_cast<int>(functions.size()), "\x02")) {
        std::ranges::stable_sort(functions, [](const auto& a, const auto& b) { return a.title.compareNatural(b.title) < 0; });
        for (const auto& function : functions)
            leaf(function.row, 1);
    }
}

void GraphEditor::searchPopup(GraphSlot& slot)
{
    const auto& p = theme::palette();
    ImGui::SetNextWindowPos(searchScreen_, ImGuiCond_Appearing);
    ImGui::SetNextWindowSize(ImVec2(dp(380.0f), dp(470.0f)), ImGuiCond_Appearing);
    if (!ImGui::BeginPopup("##nodeSearch", ImGuiWindowFlags_NoNav)) {
        if (pendingPopup_ != searchMenuId_)
            searchWire_.reset();
        return;
    }
    if (searchTypes_.empty()) {
        searchTypes_ = slot.graph().editorNodeTypes();
        if (!showingModulation_)
            searchFunctions_ = studio_.functions();
        paletteStale_ = true;
    }
    if (searchWire_ || searchCable_) {
        const char* kinds[] = { "audio", "MIDI", L("contrôle", "control"), "transport" };
        const auto kind = searchWire_ ? searchWire_->kind : searchCable_->kind;
        ImGui::TextColored(theme::vec(kindColour(kind)), "%s %s",
                           searchCable_ ? L("Sur ce câble :", "On this cable:") : L("Nœuds qui acceptent :", "Nodes that accept:"),
                           kinds[std::clamp(kind, 0, 3)]);
    }
    if (focusSearch_) {
        ImGui::SetKeyboardFocusHere();
        focusSearch_ = false;
    }
    ImGui::SetNextItemWidth(-1.0f);
    const auto entered = ImGui::InputTextWithHint("##search", L("Rechercher un nœud…", "Search a node…"), searchText_, sizeof(searchText_),
                                                  ImGuiInputTextFlags_EnterReturnsTrue);
    const auto query = folded(cydaw::base::Text::fromUTF8(searchText_).trim());
    if (query != paletteQuery_) {
        paletteQuery_ = query;
        paletteStale_ = true;
        searchHighlight_ = 0;
        paletteMoved_ = true;
    }
    if (std::exchange(paletteStale_, false)) {
        const auto was = searchHighlight_ >= 0 && searchHighlight_ < static_cast<int>(paletteRows_.size())
                             ? paletteRows_[static_cast<std::size_t>(searchHighlight_)].path
                             : cydaw::base::Text();
        buildPalette(query);
        // Kept on the branch opened or closed; at first, on the first node.
        if (was.isNotEmpty()) {
            if (const auto at = std::ranges::find(paletteRows_, was, &PaletteRow::path); at != paletteRows_.end())
                searchHighlight_ = static_cast<int>(at - paletteRows_.begin());
        } else if (searchHighlight_ == 0 && query.isEmpty() && paletteRows_.size() > 1 && paletteRows_.front().branch()) {
            searchHighlight_ = 1;
        }
    }
    const auto count = static_cast<int>(paletteRows_.size());
    const auto toggle = [this](const PaletteRow& row) {
        const auto path = row.path.toStdString();
        if (!paletteOpen_.erase(path))
            paletteOpen_.insert(path);
        paletteStale_ = true;
    };
    const auto step = [&](const int by) {
        searchHighlight_ = std::clamp(searchHighlight_ + by, 0, std::max(0, count - 1));
        paletteMoved_ = true;
    };
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true))
        step(1);
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true))
        step(-1);
    if (ImGui::IsKeyPressed(ImGuiKey_PageDown, true))
        step(10);
    if (ImGui::IsKeyPressed(ImGuiKey_PageUp, true))
        step(-10);
    searchHighlight_ = std::clamp(searchHighlight_, 0, std::max(0, count - 1));
    std::optional<PaletteRow> chosen;
    if (count > 0) {
        const auto& row = paletteRows_[static_cast<std::size_t>(searchHighlight_)];
        // With nothing written the arrows walk the tree.
        if (query.isEmpty() && ImGui::IsKeyPressed(ImGuiKey_RightArrow, false) && row.branch()) {
            if (row.open)
                step(1);
            else
                toggle(row);
        } else if (query.isEmpty() && ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false)) {
            if (row.branch() && row.open) {
                toggle(row);
            } else {
                for (auto at = searchHighlight_ - 1; at >= 0; --at)
                    if (paletteRows_[static_cast<std::size_t>(at)].depth < row.depth) {
                        searchHighlight_ = at;
                        paletteMoved_ = true;
                        break;
                    }
            }
        }
        if (entered) {
            if (row.branch()) {
                toggle(row);
                ImGui::SetKeyboardFocusHere(-1);
            } else {
                chosen = row;
            }
        }
    }

    const auto height = ImGui::GetFontSize() * 1.45f;
    ImGui::BeginChild("##results", ImVec2(dp(364.0f), dp(340.0f)), ImGuiChildFlags_None, ImGuiWindowFlags_NoNav);
    if (std::exchange(paletteMoved_, false) && count > 0) {
        const auto top = static_cast<float>(searchHighlight_) * height;
        const auto view = ImGui::GetWindowHeight();
        if (top < ImGui::GetScrollY() || top + height > ImGui::GetScrollY() + view)
            ImGui::SetScrollY(std::max(0.0f, top - view * 0.4f));
    }
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
    auto* list = ImGui::GetWindowDrawList();
    ImGuiListClipper clipper;
    clipper.Begin(count, height);
    const auto moving = ImGui::GetIO().MouseDelta.x != 0.0f || ImGui::GetIO().MouseDelta.y != 0.0f;
    while (clipper.Step())
        for (auto at = clipper.DisplayStart; at < clipper.DisplayEnd; ++at) {
            const auto& row = paletteRows_[static_cast<std::size_t>(at)];
            ImGui::PushID(at);
            const auto origin = ImGui::GetCursorScreenPos();
            const auto width = ImGui::GetContentRegionAvail().x;
            if (ImGui::InvisibleButton("##row", ImVec2(std::max(1.0f, width), height))) {
                searchHighlight_ = at;
                if (row.branch())
                    toggle(row);
                else
                    chosen = row;
            }
            if (ImGui::IsItemHovered() && moving)
                searchHighlight_ = at;
            const auto lit = at == searchHighlight_;
            if (lit)
                list->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + height), theme::alpha(p.accent, 0.28f), dp(3.0f));
            const auto y = origin.y + (height - ImGui::GetFontSize()) * 0.5f;
            const auto x = origin.x + dp(6.0f) + static_cast<float>(row.depth) * dp(14.0f);
            if (row.branch()) {
                list->AddText(ImVec2(x, y), p.textDim, row.open ? icon::chevronDown : icon::chevronRight);
                list->AddText(ImVec2(x + dp(18.0f), y), p.textDim, row.name.toRawUTF8());
                const auto number = std::to_string(row.count);
                list->AddText(ImVec2(origin.x + width - ImGui::CalcTextSize(number.c_str()).x - dp(8.0f), y), p.textFaint, number.c_str());
            } else {
                const auto colour = row.type != nullptr ? toImColour(row.type->colour) : IM_COL32(0x4f, 0x8d, 0xff, 0xff);
                list->AddRectFilled(ImVec2(x, origin.y + dp(4.0f)), ImVec2(x + dp(4.0f), origin.y + height - dp(4.0f)), colour, dp(1.5f));
                const auto& title = row.type != nullptr ? row.type->title : row.name;
                auto room = width - (x - origin.x) - dp(18.0f);
                // Where it sits in the tree, its last level.
                cydaw::base::Text where;
                if (row.type == nullptr)
                    where = ui::Ls("Fonction", "Function");
                else if (query.isNotEmpty() || row.depth == 1)
                    if (const auto path = node_tree::pathOf(*row.type); !path.empty() && (query.isNotEmpty() || (at > 0 && paletteOpen_.contains("\x01")
                                                                                                                  && at <= static_cast<int>(kFrequent))))
                        where = path.back();
                if (where.isNotEmpty()) {
                    const auto extent = ImGui::CalcTextSize(where.toRawUTF8()).x;
                    if (extent < room * 0.5f) {
                        list->AddText(ImVec2(origin.x + width - extent - dp(8.0f), y), p.textFaint, where.toRawUTF8());
                        room -= extent + dp(8.0f);
                    }
                }
                ui::clippedText(list, ImVec2(x + dp(11.0f), y), room, row.type != nullptr && row.type->module ? p.accent : p.text, title.toRawUTF8());
            }
            ImGui::PopID();
        }
    clipper.End();
    ImGui::PopStyleVar();
    if (count == 0)
        ImGui::TextDisabled("%s", L("Aucun nœud ne correspond.", "No node matches."));
    ImGui::EndChild();
    // What the highlighted node does.
    ImGui::Separator();
    if (searchHighlight_ < count) {
        const auto& row = paletteRows_[static_cast<std::size_t>(searchHighlight_)];
        cydaw::base::Text title = row.name;
        cydaw::base::Text text;
        auto colour = p.textDim;
        if (row.type != nullptr) {
            title = row.type->title;
            colour = toImColour(row.type->colour);
            text = row.type->description.isNotEmpty() ? row.type->description : node_tree::pathText(*row.type);
        } else if (!row.branch()) {
            for (const auto& function : searchFunctions_)
                if (function.key == row.function)
                    text = function.description.isNotEmpty()
                               ? function.description
                               : ui::Ls("Une fonction : ses cartes sont les mêmes partout où elle sert", "A function: its cards are the same wherever it is used");
        }
        ImGui::PushFont(theme::boldFont(), ui::currentFontBase() * 0.9f);
        ImGui::TextColored(theme::vec(colour), "%s", title.toRawUTF8());
        ImGui::PopFont();
        ImGui::PushTextWrapPos(0.0f);
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.85f);
        ImGui::TextColored(theme::vec(p.textDim), "%s", text.toRawUTF8());
        ImGui::PopFont();
        ImGui::PopTextWrapPos();
    }
    if (chosen) {
        placeChosen(slot, *chosen);
        searchWire_.reset();
        ImGui::CloseCurrentPopup();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void GraphEditor::placeChosen(GraphSlot& slot, const PaletteRow& row)
{
    auto& graph = slot.graph();
    const auto function = row.type == nullptr;
    const auto key = function ? row.function : row.type->key;
    if (!searchWire_) {
        if (const auto id = placeNode(slot, key, searchWorld_, searchCable_); id != 0)
            selection_ = { id };
        return;
    }
    // The card and its cable, one edit; its socket where the cable was
    // dropped.
    const app::GraphDocument::EditorGroup one(graph);
    const auto small = !function && graph_layout::signOf(key) != nullptr;
    const ImVec2 at(searchWire_->fromOutput ? searchWorld_.x : searchWorld_.x - (small ? graph_layout::signWidth : graph_layout::cardWidth),
                    searchWorld_.y - (small ? 0.0f : graph_layout::header) - graph_layout::portRow * 0.5f - 4.0f);
    const auto id = placeNode(slot, key, at, std::nullopt);
    if (id == 0)
        return;
    selection_ = { id };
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

} // namespace cydaw::v2
