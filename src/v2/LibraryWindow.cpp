#include "LibraryWindow.h"

#include "Icons.h"
#include "ImGuiHost.h"
#include "Studio.h"
#include "Theme.h"
#include "Widgets.h"

#include <cydaw/base/Utilities.h>

#include <imgui.h>

#include <algorithm>
#include <cfloat>

namespace cydaw::v2 {

using cydaw::base::Object;
using cydaw::base::Text;
using cydaw::base::TextList;
using cydaw::base::Value;
using library::Kind;
using ui::dp;
using ui::L;
using ui::Ls;
using What = LibraryCatalog::What;
using Section = LibraryView::Where::Section;

namespace {

double nowMs()
{
    return cydaw::base::Time::getMillisecondCounterHiRes();
}

LibraryView::Where placeOf(const Kind kind)
{
    LibraryView::Where where;
    where.section = Section::kind;
    where.kind = kind;
    return where;
}

} // namespace

LibraryWindow::LibraryWindow(Studio& studio, UiState& state, ImGuiHost& host, SampleCatalog& catalog)
    : studio_(studio), state_(state), host_(host), hub_(LibraryHub::of(studio, state, host, catalog)),
      windowId_("###library" + state.deviceWindowNamespace)
{
}

LibraryWindow::~LibraryWindow() = default;

void LibraryWindow::close()
{
    state_.showLibrary = false;
    state_.deviceInsertBefore.reset();
    hub_->choosing = false;
    hub_->actions.setTarget({});
    hub_->view.stopListening();
}

void LibraryWindow::draw()
{
    auto& hub = *hub_;
    // Asked from a menu, a command, another window.
    if (std::exchange(state_.showBanks, false)) {
        // Counted again: files may have come by hand.
        studio_.banks().loadRegistry();
        studio_.banks().forgetDisk();
        hub.view.go(placeOf(Kind::bank));
        hub.openLarge();
    }
    if (const auto kind = std::exchange(state_.libraryKind, -1); kind >= 0 && kind < library::kindCount)
        hub.view.go(placeOf(static_cast<Kind>(kind)));
    hub.actions.tick();
    hub.audition.tick();
    if (hub.audition.state() == LibraryAudition::State::playing || hub.audition.state() == LibraryAudition::State::loading)
        host_.wake(2);
    if (const auto dropped = std::exchange(hub.dropped, std::nullopt)) {
        hub.view.stopListening();
        (void) hub.actions.drop(dropped->first, dropped->second);
    }
    hub.picker.draw();
    if (hub.choosing && !hub.actions.target())
        hub.choosing = false;
    // Opened to choose one thing: chosen, its work is done.
    const auto chosen = hub.actions.loaded() != std::exchange(loaded_, hub.actions.loaded());
    if (chosen && hub.choosing && !hub.keepOpen)
        close();
    if (!state_.showLibrary) {
        if (std::exchange(shown_, false))
            close();
        return;
    }
    const auto started = nowMs();
    const auto* viewport = ImGui::GetMainViewport();
    if (std::exchange(state_.libraryDetach, false))
        ui::setDetached(windowId_.c_str(), true);
    ui::beforeDetachable(windowId_.c_str());
    const auto detached = ui::isDetached(windowId_.c_str());
    if (maximised_ && !detached) {
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
    } else {
        ImGui::SetNextWindowSize(ImVec2(std::min(dp(1'380.0f), viewport->WorkSize.x * 0.92f), std::min(dp(860.0f), viewport->WorkSize.y * 0.9f)),
                                 ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                                ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    }
    ImGui::SetNextWindowSizeConstraints(ImVec2(dp(760.0f), dp(440.0f)), ImVec2(FLT_MAX, FLT_MAX));
    if (std::exchange(state_.libraryFocus, false))
        ImGui::SetNextWindowFocus();
    auto open = true;
    auto flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    if (detached)
        flags |= ImGuiWindowFlags_NoDocking;
    if (maximised_ && !detached)
        flags |= ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize;
    const auto title = Text::fromUTF8(L("Bibliothèque", "Library")) + windowId_.c_str();
    if (ImGui::Begin(title.toRawUTF8(), &open, flags)) {
        // The search ready to be typed in as the window opens.
        if (!std::exchange(shown_, true))
            hub.view.focusSearch();
        const auto corner = drawHeader();
        hub.view.draw(LibraryView::Shape::large, corner);
        // Escape closes it, when nothing is being typed or asked.
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput
            && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)
            && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            open = false;
    }
    ImGui::End();
    if (!open) {
        shown_ = false;
        close();
    }
    frameMs_ = nowMs() - started;
    slowestMs_ = std::max(slowestMs_, frameMs_);
}

// What it was opened to choose for, when it was; and at the right of the
// search the window's own buttons, whose width it returns.
float LibraryWindow::drawHeader()
{
    const auto& p = theme::palette();
    auto& hub = *hub_;
    if (hub.choosing) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::vec(p.accent), "%s", (Ls("Choisir pour : ", "Choose for: ") + hub.picker.title()).toRawUTF8());
        ImGui::SameLine(0.0f, dp(14.0f));
        ImGui::Checkbox(L("Garder ouverte", "Keep open"), &hub.keepOpen);
        ui::tooltip(L("Sinon elle se ferme dès qu'un élément est chargé.", "Else it closes as soon as something is loaded."));
        ImGui::SameLine(0.0f, dp(8.0f));
        if (ImGui::Button(L("Oublier cette place", "Forget this place"))) {
            hub.actions.setTarget({});
            hub.choosing = false;
        }
        ui::tooltip(L("Les éléments vont de nouveau sur la piste sélectionnée.", "Things go to the selected track again."));
    }
    const auto detached = ui::isDetached(windowId_.c_str());
    const auto docks = state_.deviceWindowNamespace.empty();
    const ImVec2 button(dp(26.0f), 0.0f);
    const auto gap = dp(3.0f);
    const auto count = 1 + (docks ? 1 : 0) + (detached ? 0 : 1);
    const auto corner = static_cast<float>(count) * (button.x + gap) + dp(6.0f);
    const auto place = ImGui::GetCursorPos();
    ImGui::SetCursorPosX(place.x + ImGui::GetContentRegionAvail().x - corner + dp(6.0f) + gap);
    if (docks) {
        if (ui::iconButton(icon::dockRight, L("Réduire dans le navigateur, à droite du studio", "Down to the browser, at the right of the studio"), false, 0,
                           button)) {
            state_.showLibrary = false;
            state_.bringToFront = Panel::browser;
        }
        ui::recordSpot("library:dock");
        ImGui::SameLine(0.0f, gap);
    }
    if (!detached) {
        if (ui::iconButton(icon::fullScreen, maximised_ ? L("Taille normale", "Normal size") : L("Toute la fenêtre", "The whole window"), maximised_,
                           p.accent, button))
            maximised_ = !maximised_;
        ImGui::SameLine(0.0f, gap);
    }
    (void) ui::detachButton(windowId_.c_str(), button);
    ImGui::SetCursorPos(place);
    return corner;
}

// ---- The library_window command -----------------------------------------------------------------------------

Value LibraryWindow::control(const Value& request)
{
    static const char* facets[] = { "category", "group", "source", "type", "key", "tempo", "length" };
    static const std::pair<const char*, int> columns[] = {
        { "favourite", SampleCatalog::colFavourite }, { "name", SampleCatalog::colName },     { "category", SampleCatalog::colCategory },
        { "group", SampleCatalog::colGroup },         { "source", SampleCatalog::colSource }, { "type", SampleCatalog::colType },
        { "length", SampleCatalog::colLength },       { "bpm", SampleCatalog::colBpm },       { "key", SampleCatalog::colKey },
        { "channels", SampleCatalog::colChannels },   { "rate", SampleCatalog::colRate },     { "score", SampleCatalog::colScore },
    };
    auto& hub = *hub_;
    auto& view = hub.view;
    const auto has = [&request](const char* name) { return request.hasProperty(name); };
    const auto text = [&request](const char* name) { return request.getProperty(name, {}).toString(); };
    const auto flag = [&request](const char* name) { return static_cast<bool>(request.getProperty(name, false)); };
    if (has("show")) {
        state_.showLibrary = flag("show");
        state_.libraryFocus = state_.showLibrary;
        // Closed at once, not at the next frame.
        if (!state_.showLibrary)
            close();
    }
    if (has("detached"))
        ui::setDetached(windowId_.c_str(), flag("detached"));
    if (has("maximised"))
        maximised_ = flag("maximised");

    // ---- Where: `tab` (samples, instruments, effects, presets) or `place`
    // (all, favourites, recent, a kind), its branch, a sound's category
    std::optional<LibraryView::Where> where;
    if (has("tab")) {
        const auto tab = text("tab");
        where = placeOf(tab == "instruments" ? Kind::instrument : tab == "effects" ? Kind::effect : tab == "presets" ? Kind::preset : Kind::sound);
    }
    if (has("place")) {
        const auto place = text("place");
        Kind kind {};
        if (library::kindFromKey(place, kind))
            where = placeOf(kind);
        else {
            where.emplace();
            where->section = place == "favourites" ? Section::favourites : place == "recent" ? Section::recent : place == "folder" ? Section::folder : Section::all;
        }
    }
    const auto content = static_cast<int>(request.getProperty("content", 0));
    const auto role = static_cast<int>(request.getProperty("role", 0));
    // The presets of one kind of device, as `content` has always asked them.
    auto presetsOf = 0;
    if (where && where->section == Section::kind && ((where->kind == Kind::instrument && content == 2) || (where->kind == Kind::effect && content == 1))) {
        presetsOf = where->kind == Kind::instrument ? 1 : 2;
        where->kind = Kind::preset;
    }
    // A search of the sounds without saying where: there.
    const auto soundsAsked = has("filters") || has("sort");
    if (!where && soundsAsked && !(view.where().section == Section::kind && view.where().kind == Kind::sound))
        where = placeOf(Kind::sound);
    if (has("branch") || has("sub")) {
        if (!where)
            where = view.where();
        where->branch = text("branch");
        where->sub = text("sub");
    }
    if (where)
        view.go(*where);
    if (has("content") || has("role")) {
        if (presetsOf != 0)
            view.setScope([presetsOf](const LibraryCatalog::Item& item) { return item.instrument == (presetsOf == 1); });
        else if (view.where().kind == Kind::instrument && content > 0)
            view.setScope([content](const LibraryCatalog::Item& item) {
                return content == 1 ? item.what == What::device : content == 3 ? item.what == What::sampled : item.what == What::mine;
            });
        else if (view.where().kind == Kind::effect && role > 0)
            view.setScope([role](const LibraryCatalog::Item& item) {
                const auto utility = item.branch == "modulators" || item.branch == "utility" || item.branch == "technical";
                return role == 4 ? utility : role == 2 ? item.notes && !utility : role == 1 && !item.notes && !utility;
            });
        else
            view.setScope({});
    }
    if (has("installed"))
        view.setInstalledOnly(flag("installed"));
    if (has("query"))
        view.setText(text("query"), flag("semantic"));
    const auto list = [&request](const char* name) {
        std::set<Text> values;
        const auto given = request.getProperty(name, {});
        if (const auto* array = given.getArray())
            for (const auto& value : *array)
                values.insert(value.toString());
        else if (given.toString().isNotEmpty())
            values.insert(given.toString());
        return values;
    };
    if (has("origins") || has("devices"))
        view.setItemFilters(list("origins"), list("devices"));
    const auto sounds = view.where().section == Section::kind && view.where().kind == Kind::sound;
    if (sounds && (has("query") || soundsAsked)) {
        std::vector<std::pair<int, TextList>> chosen;
        const auto given = request.getProperty("filters", {});
        if (const auto* filters = given.getDynamicObject())
            for (auto facet = 0; facet < SampleCatalog::facetCount; ++facet) {
                const auto keys = filters->getProperty(facets[facet]);
                if (const auto* array = keys.getArray()) {
                    TextList wanted;
                    for (const auto& key : *array)
                        wanted.add(key.toString());
                    chosen.emplace_back(facet, wanted);
                }
            }
        view.setSoundFilters(chosen);
        auto sort = static_cast<int>(flag("semantic") ? SampleCatalog::colScore : SampleCatalog::colName);
        const auto name = text("sort");
        for (const auto& [key, column] : columns)
            if (name == key)
                sort = column;
        view.setSoundSort(sort, static_cast<bool>(request.getProperty("ascending", sort == SampleCatalog::colName)));
    }

    // ---- One thing: chosen, starred, heard, loaded
    if (has("select"))
        view.select(text("select").toStdString());
    if (has("favourite") && !view.selected().empty())
        hub.catalog.setFavourite(view.selected(), flag("favourite"));
    if (has("phrase"))
        hub.audition.setPhrase(static_cast<LibraryAudition::Phrase>(std::clamp(static_cast<int>(request.getProperty("phrase", 0)), 0, 2)));
    if (has("material"))
        hub.audition.setMaterial(static_cast<LibraryAudition::Material>(std::clamp(static_cast<int>(request.getProperty("material", 0)), 0, 3)));
    if (has("listenOnClick"))
        hub.listenOnClick = flag("listenOnClick");
    if (has("listen")) {
        if (flag("listen"))
            view.listen();
        else
            view.stopListening();
    }
    // A "+" pressed on the selected track.
    if (has("pick")) {
        const auto what = text("pick");
        UiState::LibraryPick pick;
        pick.what = what == "pad" ? UiState::LibraryPick::For::pad : what == "device" ? UiState::LibraryPick::For::device
                                                                                     : UiState::LibraryPick::For::instrument;
        if (what != "track")
            pick.track = state_.selectedTrack;
        pick.note = static_cast<int>(request.getProperty("note", -1));
        if (what != "none")
            state_.libraryPick = pick;
    }
    auto* result = new Object();
    Value answer(result);
    if (has("load")) {
        const auto load = request.getProperty("load", true);
        if (load.isInt() || load.isDouble())
            result->setProperty("loaded", view.loadSelected(static_cast<int>(load)));
        else if (static_cast<bool>(load))
            result->setProperty("loaded", view.loadSelected());
        result->setProperty("status", state_.status);
    }

    // ---- What it shows
    const auto probe = view.probe(static_cast<int>(request.getProperty("limit", 100'000)));
    const auto place = probe.place;
    result->setProperty("shown", state_.showLibrary);
    result->setProperty("tab", place == "sound" ? "samples" : place == "instrument" ? "instruments" : place == "effect" ? "effects"
                               : place == "preset" ? "presets" : place.toRawUTF8());
    result->setProperty("place", place);
    result->setProperty("branch", probe.branch);
    result->setProperty("sub", probe.sub);
    result->setProperty("detached", ui::isDetached(windowId_.c_str()));
    result->setProperty("rows", probe.rows);
    result->setProperty("total", probe.total);
    result->setProperty("queryMs", probe.queryMs);
    result->setProperty("buildMs", probe.buildMs);
    result->setProperty("extractMs", probe.extractMs);
    result->setProperty("frameMs", frameMs_);
    result->setProperty("slowestFrameMs", std::exchange(slowestMs_, 0.0));
    result->setProperty("reading", !hub.catalog.settled());
    auto* counted = new Object();
    for (const auto& [name, values] : probe.facets) {
        auto* counts = new Object();
        for (const auto& [key, count] : values)
            counts->setProperty(key.isNotEmpty() ? key : Text("-"), count);
        counted->setProperty(name, Value(counts));
    }
    result->setProperty("facets", Value(counted));
    auto* tree = new Object();
    for (const auto& [key, count] : probe.branches)
        tree->setProperty(Text(key), count);
    result->setProperty("tree", Value(tree));
    cydaw::base::Array<Value> names;
    for (const auto& name : probe.names)
        names.add(name);
    result->setProperty("names", names);
    cydaw::base::Array<Value> ids;
    for (const auto& id : probe.ids)
        ids.add(Text(id));
    result->setProperty("ids", ids);
    cydaw::base::Array<Value> entries;
    for (const auto& item : probe.items) {
        const auto utility = item.branch == "modulators" || item.branch == "utility" || item.branch == "technical";
        auto* entry = new Object();
        entry->setProperty("id", Text(item.id));
        entry->setProperty("name", item.name);
        entry->setProperty("key", item.key);
        entry->setProperty("type", item.what == What::sampled    ? Ls("Échantillonné", "Sampled")
                                   : item.what == What::mine     ? Ls("Mes périphériques", "My devices")
                                   : item.what == What::plugin   ? Text("Plug-in")
                                   : item.what == What::model    ? Ls("Modèle de son", "Sound model")
                                   : item.what == What::project  ? Ls("Projet modèle", "Template project")
                                   : item.what == What::bank     ? Ls("Banque", "Bank")
                                   : item.kind == Kind::preset   ? Text("Preset")
                                   : item.instrument             ? Ls("Module d’instrument", "Instrument module")
                                                                 : Text("Module"));
        entry->setProperty("role", item.instrument ? Text("Instrument")
                                   : item.kind == Kind::preset ? Text("Effect")
                                   : utility    ? Ls("Modulation, utilitaire", "Modulation, utility")
                                   : item.notes ? Ls("Effet MIDI", "MIDI effect")
                                                : Ls("Effet audio", "Audio effect"));
        entry->setProperty("category", item.branchText);
        entry->setProperty("branch", item.branch);
        entry->setProperty("device", item.device);
        entry->setProperty("origin", item.origin);
        entry->setProperty("licence", item.licence);
        entry->setProperty("missing", item.missing);
        entry->setProperty("state", LibraryView::stateText(item));
        entry->setProperty("description", item.description);
        entry->setProperty("audible", LibraryAudition::audible(item));
        entries.add(Value(entry));
    }
    result->setProperty("entries", entries);
    result->setProperty("selected", Text(view.selected()));
    result->setProperty("favourite", !view.selected().empty() && hub.catalog.favourite(view.selected()));
    result->setProperty("action", probe.action);
    result->setProperty("refused", probe.refused);
    cydaw::base::Array<Value> choices;
    for (const auto& choice : probe.choices)
        choices.add(choice);
    result->setProperty("choices", choices);
    result->setProperty("listening", probe.listening);
    result->setProperty("listenError", probe.error);
    result->setProperty("listenMs", probe.listenMs);
    result->setProperty("listenPeak", hub.audition.loudest());
    const auto picker = hub.picker.probe();
    auto* small = new Object();
    small->setProperty("open", picker.open);
    small->setProperty("rows", picker.rows);
    small->setProperty("title", picker.action);
    cydaw::base::Array<Value> offered;
    for (const auto& name : picker.names)
        offered.add(name);
    small->setProperty("names", offered);
    result->setProperty("picker", Value(small));
    return answer;
}

} // namespace cydaw::v2
