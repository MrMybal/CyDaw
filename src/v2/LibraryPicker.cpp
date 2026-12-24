#include "LibraryView.h"

#include "Icons.h"
#include "ImGuiHost.h"
#include "Studio.h"
#include "Theme.h"
#include "Widgets.h"

#include <cydaw/engine/InstrumentContainers.h>

#include <algorithm>
#include <map>

// The small list a "+" opens: the library's catalogue, only what can go
// there. Nothing typed: a tree, kind by kind; something typed: the best
// answers first. A click listens, a double click or Enter puts it there.

namespace cydaw::v2 {

using cydaw::base::Text;
using library::Kind;
using ui::dp;
using ui::L;
using ui::Ls;
using What = LibraryCatalog::What;

LibraryPicker::LibraryPicker(Studio& studio, UiState& state, ImGuiHost& host, LibraryHub& hub)
    : studio_(studio), state_(state), host_(host), hub_(hub)
{
}

void LibraryPicker::begin(const UiState::LibraryPick& pick)
{
    using For = UiState::LibraryPick::For;
    pick_ = pick;
    serial_ = studio_.trackRefsSerial();
    place_ = {};
    place_.track = pick.track;
    place_.newTrack = !pick.track.has_value();
    place_.before = pick.before;
    place_.branch = pick.branch;
    place_.replacer = pick.replacer;
    if (pick.what == For::pad) {
        place_.pad = pick.pad;
        place_.newPad = !pick.pad.has_value();
        place_.note = pick.note;
    }
    const auto container = [](const Item& item) { return engine::instrument_container::isContainerType(item.key.toStdString()); };
    if (pick.what == For::pad || pick.replacer != 0) {
        // One instrument, on its own: no plug-in, no set of instruments.
        scope_ = [container](const Item& item) {
            return item.instrument && item.what != What::plugin && item.what != What::myChain && !container(item);
        };
    } else if (pick.what == For::instrument) {
        scope_ = [](const Item& item) { return item.instrument; };
    } else {
        const auto track = pick.track;
        const auto midi = track && track->midi;
        const auto inside = pick.branch.has_value();
        const auto silent = track && hub_.actions.awaitsInstrument(*track);
        const auto plugins = track && !track->midi && !track->master && track->pad < 0 && !inside;
        // A whole instrument chain would take every card's place: the
        // track's preset button has them.
        scope_ = [midi, inside, plugins, silent](const Item& item) {
            if (item.kind == Kind::project || item.kind == Kind::bank)
                return false;
            if (item.instrument)
                return midi && !inside && item.what != What::myChain && item.what != What::chain;
            if (item.what == What::plugin)
                return plugins;
            if (inside && (item.what == What::chain || item.what == What::myChain || item.what == What::mine))
                return false;
            return item.notes ? midi : !silent;
        };
    }
    search_[0] = 0;
    kind_ = -1;
    favouritesOnly_ = false;
    focus_ = true;
    dirty_ = true;
    selected_.clear();
    at_ = ImGui::GetMousePos();
    opening_ = true;
}

void LibraryPicker::query()
{
    dirty_ = false;
    seenRevision_ = hub_.catalog.revision();
    items_ = hub_.catalog.data();
    result_ = {};
    kindCounts_.fill(0);
    if (items_ == nullptr)
        return;
    LibraryCatalog::Query asked;
    asked.text = Text::fromUTF8(search_).trim();
    asked.scope = scope_;
    if (favouritesOnly_)
        asked.only = &hub_.catalog.favourites();
    result_ = LibraryCatalog::run(*items_, asked);
    for (const auto index : result_.rows)
        ++kindCounts_[static_cast<std::size_t>(items_->items[static_cast<std::size_t>(index)].kind)];
    if (kind_ >= 0)
        std::erase_if(result_.rows, [this](const int index) { return static_cast<int>(items_->items[static_cast<std::size_t>(index)].kind) != kind_; });
}

Text LibraryPicker::title() const
{
    using For = UiState::LibraryPick::For;
    const auto quoted = [](const Text& name) { return Ls("« ", "\"") + name + Ls(" »", "\""); };
    if (pick_.replacer != 0)
        return Ls("Instrument du Replacer", "The Replacer's instrument");
    if (pick_.what == For::pad)
        return pick_.layer ? Ls("Nouvelle couche", "New layer") : Ls("Instrument du pad", "The pad's instrument");
    if (!pick_.track)
        return Ls("Nouvelle piste instrument", "New instrument track");
    const auto name = studio_.trackName(pick_.track->owner());
    if (pick_.what == For::instrument)
        return Ls("Instrument de ", "Instrument of ") + quoted(name);
    return (pick_.before != 0 || pick_.branch ? Ls("Insérer dans ", "Insert in ") : Ls("Ajouter à ", "Add to ")) + quoted(name);
}

bool LibraryPicker::load(const Item& item)
{
    const auto copy = item;
    hub_.view.stopListening();
    if (!hub_.actions.load(copy, place_))
        return false;
    ImGui::CloseCurrentPopup();
    return true;
}

void LibraryPicker::drawItem(const Item& item, const bool flat)
{
    const auto& p = theme::palette();
    ImGui::PushID(item.id.c_str());
    const auto favourite = hub_.catalog.favourite(item.id);
    const auto start = ImGui::GetCursorPosX();
    if (LibraryView::star(favourite))
        hub_.catalog.setFavourite(item.id, !favourite);
    ImGui::SameLine(start + dp(20.0f));
    const auto chosen = selected_ == item.id;
    const auto at = ImGui::GetCursorScreenPos();
    const auto width = ImGui::GetContentRegionAvail().x;
    if (ImGui::Selectable("##item", chosen, ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_NoAutoClosePopups)) {
        const auto again = chosen;
        selected_ = item.id;
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            (void) load(item);
        } else if (hub_.listenOnClick) {
            if (again && hub_.audition.state() == LibraryAudition::State::playing)
                hub_.view.stopListening();
            else if (LibraryAudition::audible(item))
                hub_.audition.play(item);
            else
                hub_.view.stopListening();
        }
    }
    ui::recordSpot("library-pick:" + item.id);
    if (chosen && std::exchange(scroll_, false))
        ImGui::SetScrollHereY(0.5f);
    if (item.description.isNotEmpty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ui::tooltip(item.description.toRawUTF8());
    if (ImGui::BeginDragDropSource()) {
        ImGui::SetDragDropPayload(kLibraryPayload, item.id.c_str(), item.id.size() + 1);
        ImGui::TextUnformatted(item.name.toRawUTF8());
        ImGui::EndDragDropSource();
    }
    // Its name; at the right, what tells it from another.
    auto* list = ImGui::GetWindowDrawList();
    auto side = LibraryView::stateText(item);
    const auto missing = side.isNotEmpty();
    if (!missing)
        side = item.kind == Kind::preset ? item.device : flat ? item.branchText : Text();
    auto room = width;
    if (side.isNotEmpty()) {
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.86f);
        const auto measured = std::min(width * 0.45f, ImGui::CalcTextSize(side.toRawUTF8()).x);
        ui::clippedText(list, ImVec2(at.x + width - measured - dp(2.0f), at.y + dp(1.0f)), measured + dp(2.0f), missing ? p.warn : p.textFaint,
                        side.toRawUTF8());
        ImGui::PopFont();
        room -= measured + dp(10.0f);
    }
    if (flat) {
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.86f);
        list->AddText(ImVec2(at.x, at.y + dp(1.0f)), p.textFaint, library::kindIcon(item.kind));
        ImGui::PopFont();
    }
    const auto indent = flat ? dp(20.0f) : 0.0f;
    ui::clippedText(list, ImVec2(at.x + indent, at.y), std::max(1.0f, room - indent), missing ? p.textDim : p.text, item.name.toRawUTF8());
    ImGui::PopID();
}

void LibraryPicker::draw()
{
    if (state_.libraryPick) {
        const auto pick = *std::exchange(state_.libraryPick, std::nullopt);
        begin(pick);
        // At the place the "+" is in, or where the pointer is.
        if (at_.x < -1.0e6f || !ImGui::IsMousePosValid(&at_)) {
            const auto centre = ImGui::GetMainViewport()->GetCenter();
            at_ = ImVec2(centre.x - dp(210.0f), centre.y - dp(240.0f));
        }
    }
    if (std::exchange(opening_, false))
        ImGui::OpenPopup("##libraryPick");
    const ImVec2 size(dp(430.0f), dp(500.0f));
    ImGui::SetNextWindowSize(size, ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints(ImVec2(dp(320.0f), dp(280.0f)), ImVec2(dp(760.0f), dp(900.0f)));
    // Wholly in the window, whichever corner the "+" is in.
    const auto* viewport = ImGui::GetMainViewport();
    const ImVec2 place(std::clamp(at_.x + dp(6.0f), viewport->WorkPos.x + dp(4.0f),
                                  std::max(viewport->WorkPos.x + dp(4.0f), viewport->WorkPos.x + viewport->WorkSize.x - size.x - dp(6.0f))),
                       std::clamp(at_.y - dp(40.0f), viewport->WorkPos.y + dp(4.0f),
                                  std::max(viewport->WorkPos.y + dp(4.0f), viewport->WorkPos.y + viewport->WorkSize.y - size.y - dp(6.0f))));
    ImGui::SetNextWindowPos(place, ImGuiCond_Appearing);
    if (!ImGui::BeginPopup("##libraryPick")) {
        if (open_) {
            // Closed: what it listened to stops, the "+" it came from is let go.
            open_ = false;
            hub_.audition.stop();
            if (!hub_.choosing)
                state_.deviceInsertBefore.reset();
        }
        return;
    }
    open_ = true;
    // The tracks are not the same any more (one removed): its place is gone.
    if (serial_ != studio_.trackRefsSerial()) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    hub_.tick();
    if (dirty_ || seenRevision_ != hub_.catalog.revision() || items_ != hub_.catalog.data())
        query();
    const auto& p = theme::palette();
    ImGui::PushFont(theme::boldFont(), 0.0f);
    ImGui::TextUnformatted(title().toRawUTF8());
    ImGui::PopFont();

    // ---- The search, then the kinds that can go there
    if (std::exchange(focus_, false))
        ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-1.0f);
    const auto entered = ImGui::InputTextWithHint("##pickSearch", L("Chercher", "Search"), search_, sizeof(search_), ImGuiInputTextFlags_EnterReturnsTrue);
    // Being typed in is shown enough by its text.
    if (ImGui::IsItemActive())
        ImGui::SetNavCursorVisible(false);
    ui::recordSpot("library-pick:search");
    if (ImGui::IsItemEdited()) {
        query();
        selected_ = result_.rows.empty() ? std::string() : items_->items[static_cast<std::size_t>(result_.rows.front())].id;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(dp(8.0f), dp(3.0f)));
    const auto toggle = [&](const char* label, const bool on, const char* id) {
        auto lit = on;
        ImGui::PushID(id);
        const auto pressed = ui::toggle(label, &lit, p.accent, ImVec2(0.0f, 0.0f));
        ImGui::PopID();
        ui::recordSpot(std::string("library-pick-kind:") + id);
        return pressed;
    };
    if (toggle(L("Tous", "All"), kind_ < 0 && !favouritesOnly_, "all")) {
        kind_ = -1;
        favouritesOnly_ = false;
        dirty_ = true;
    }
    ImGui::SameLine(0.0f, dp(4.0f));
    if (toggle(icon::starFill, favouritesOnly_, "favourites")) {
        favouritesOnly_ = !favouritesOnly_;
        dirty_ = true;
    }
    ui::tooltip(L("Favoris", "Favourites"));
    for (const auto kind : { Kind::instrument, Kind::effect, Kind::preset, Kind::model }) {
        if (kindCounts_[static_cast<std::size_t>(kind)] == 0 && kind_ != static_cast<int>(kind))
            continue;
        ImGui::SameLine(0.0f, dp(4.0f));
        if (toggle(library::kindTitle(kind).toRawUTF8(), kind_ == static_cast<int>(kind), library::kindKey(kind))) {
            kind_ = kind_ == static_cast<int>(kind) ? -1 : static_cast<int>(kind);
            dirty_ = true;
        }
    }
    ImGui::PopStyleVar();
    if (dirty_)
        query();

    // ---- What can go there
    const auto foot = ImGui::GetFrameHeight() * 2.0f + dp(16.0f);
    const auto typed = search_[0] != 0;
    const auto flat = typed || favouritesOnly_;
    const auto& rows = result_.rows;
    const auto* chosen = items_ != nullptr && !selected_.empty() ? items_->find(selected_) : nullptr;
    // The arrows walk the answers, the search kept.
    if (flat && !rows.empty()) {
        auto moved = 0;
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true))
            moved = 1;
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true))
            moved = -1;
        if (moved != 0) {
            auto place_of = -1;
            for (std::size_t row = 0; row < rows.size(); ++row)
                if (items_->items[static_cast<std::size_t>(rows[row])].id == selected_)
                    place_of = static_cast<int>(row);
            place_of = std::clamp(place_of + moved, 0, static_cast<int>(rows.size()) - 1);
            selected_ = items_->items[static_cast<std::size_t>(rows[static_cast<std::size_t>(place_of)])].id;
            chosen = items_->find(selected_);
            scroll_ = true;
        }
    }
    ImGui::BeginChild("##pickList", ImVec2(0.0f, std::max(dp(80.0f), ImGui::GetContentRegionAvail().y - foot)));
    if (items_ == nullptr) {
        ImGui::TextColored(theme::vec(p.textDim), "%s", L("Lecture de la bibliothèque…", "Reading the library…"));
    } else if (rows.empty()) {
        ImGui::TextColored(theme::vec(p.textDim), "%s",
                           favouritesOnly_ && !typed ? L("Aucun favori ne peut aller ici.", "No favourite can go here.")
                                                     : L("Rien ne correspond.", "Nothing matches."));
        if (typed && ImGui::Button(L("Effacer la recherche", "Clear the search"))) {
            search_[0] = 0;
            dirty_ = true;
        }
    } else if (flat) {
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(rows.size()));
        if (scroll_)
            for (std::size_t row = 0; row < rows.size(); ++row)
                if (items_->items[static_cast<std::size_t>(rows[row])].id == selected_)
                    clipper.IncludeItemByIndex(static_cast<int>(row));
        while (clipper.Step())
            for (auto row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
                drawItem(items_->items[static_cast<std::size_t>(rows[static_cast<std::size_t>(row)])], true);
    } else {
        // By kind, then branch: a branch opens on a click.
        std::map<int, std::map<int, std::vector<int>>> tree;
        for (const auto index : rows) {
            const auto& item = items_->items[static_cast<std::size_t>(index)];
            tree[static_cast<int>(item.kind)][item.branchRank].push_back(index);
        }
        constexpr ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth;
        const auto single = tree.size() == 1 || kind_ >= 0;
        for (const auto kind : { Kind::instrument, Kind::effect, Kind::preset, Kind::model }) {
            const auto found = tree.find(static_cast<int>(kind));
            if (found == tree.end())
                continue;
            auto shown = true;
            if (!single) {
                const auto label = library::kindTitle(kind) + "  " + Text(kindCounts_[static_cast<std::size_t>(kind)]) + "###" + library::kindKey(kind);
                ImGui::PushFont(theme::boldFont(), 0.0f);
                shown = ImGui::TreeNodeEx(label.toRawUTF8(), flags | (kind == Kind::instrument || kind == Kind::effect ? ImGuiTreeNodeFlags_DefaultOpen : 0));
                ImGui::PopFont();
                ui::recordSpot(std::string("library-pick-node:") + library::kindKey(kind));
            }
            if (!shown)
                continue;
            ImGui::PushID(library::kindKey(kind));
            for (const auto& [rank, list] : found->second) {
                const auto& first = items_->items[static_cast<std::size_t>(list.front())];
                const auto label = first.branchText + "  " + Text(static_cast<int>(list.size())) + "###" + first.branch;
                const auto opened = ImGui::TreeNodeEx(label.toRawUTF8(), flags);
                ui::recordSpot(std::string("library-pick-node:") + library::kindKey(kind) + "/" + first.branch.toStdString());
                if (!opened)
                    continue;
                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(list.size()));
                while (clipper.Step())
                    for (auto row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
                        drawItem(items_->items[static_cast<std::size_t>(list[static_cast<std::size_t>(row)])], false);
                ImGui::TreePop();
            }
            ImGui::PopID();
            if (!single)
                ImGui::TreePop();
        }
    }
    ImGui::EndChild();

    // ---- What a press will do, and the way to the whole library
    ImGui::Separator();
    if (entered && chosen == nullptr && !rows.empty())
        chosen = &items_->items[static_cast<std::size_t>(rows.front())];
    auto label = title();
    if (chosen != nullptr && chosen->missing && !chosen->generated)
        label = Ls("Télécharger ", "Download ") + ui::sizeText(chosen->missingBytes) + Ls(", puis charger", ", then load");
    else if (chosen != nullptr && chosen->instrument && pick_.track && pick_.what != UiState::LibraryPick::For::pad)
        label = Ls("Remplacer l'instrument", "Replace the instrument");
    ImGui::BeginDisabled(chosen == nullptr);
    const auto pressed = ui::primaryButton(label.toRawUTF8(), ImVec2(-dp(34.0f), 0.0f));
    ImGui::EndDisabled();
    ui::recordSpot("library-pick:load");
    ImGui::SameLine(0.0f, dp(6.0f));
    if (ImGui::Button(icon::more, ImVec2(-1.0f, 0.0f)))
        ImGui::OpenPopup("##pickMenu");
    if (ImGui::BeginPopup("##pickMenu")) {
        if (ImGui::MenuItem(L("Écouter en cliquant", "Listen on click"), nullptr, &hub_.listenOnClick))
            studio_.samples().setSetting("library.listenOnClick", hub_.listenOnClick);
        ImGui::Separator();
        hub_.view.placeMenu(Kind::effect, pick_.track);
        ImGui::EndPopup();
    }
    if (ImGui::Button(L("Voir dans la bibliothèque", "See in the library"))) {
        // The same search there, and what is chosen goes to the same place.
        LibraryView::Where where;
        if (chosen != nullptr || kind_ >= 0) {
            where.section = LibraryView::Where::Section::kind;
            where.kind = chosen != nullptr ? chosen->kind : static_cast<Kind>(kind_);
            if (chosen != nullptr && !typed)
                where.branch = chosen->branch;
        }
        hub_.view.go(where);
        hub_.view.setText(Text::fromUTF8(search_).trim(), false);
        if (chosen != nullptr)
            hub_.view.select(chosen->id);
        hub_.actions.setTarget(place_);
        hub_.choosing = true;
        hub_.openLarge();
        ImGui::CloseCurrentPopup();
    }
    ui::recordSpot("library-pick:large");
    if (hub_.audition.state() == LibraryAudition::State::failed) {
        ImGui::SameLine();
        ImGui::TextColored(theme::vec(p.warn), "%s", hub_.audition.error().toRawUTF8());
    }
    if ((pressed || entered) && chosen != nullptr)
        (void) load(*chosen);
    else if (ImGui::IsKeyPressed(ImGuiKey_Escape))
        ImGui::CloseCurrentPopup();
    if (hub_.audition.state() == LibraryAudition::State::playing || hub_.audition.state() == LibraryAudition::State::loading)
        host_.wake(2);
    ImGui::EndPopup();
}

LibraryPicker::Probe LibraryPicker::probe() const
{
    Probe probe;
    probe.open = open_ || opening_;
    probe.rows = static_cast<int>(result_.rows.size());
    probe.action = probe.open ? title() : Text();
    if (items_ != nullptr)
        for (const auto index : result_.rows)
            probe.names.add(items_->items[static_cast<std::size_t>(index)].name);
    return probe;
}

} // namespace cydaw::v2
