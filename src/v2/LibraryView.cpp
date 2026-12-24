#include "LibraryView.h"

#include "Icons.h"
#include "ImGuiHost.h"
#include "Presets.h"
#include "SamplerMapFile.h"
#include "Studio.h"
#include "Theme.h"
#include "Widgets.h"

#include <cydaw/base/Process.h>
#include <cydaw/base/Url.h>
#include <cydaw/base/Utilities.h>

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>

namespace cydaw::v2 {

using cydaw::base::File;
using cydaw::base::Text;
using cydaw::base::TextList;
using library::Kind;
using ui::dp;
using ui::L;
using ui::Ls;
using What = LibraryCatalog::What;
using Verb = LibraryActions::Verb;

namespace {

constexpr auto semanticOwner = 2;
constexpr auto listenKey = "library.listenOnClick";
constexpr auto installedKey = "library.installedOnly";
constexpr const char* soundPrefix = "sound:";
constexpr const char* arrow = "  \xe2\x80\xba  ";
constexpr const char* dot = "  \xc2\xb7  ";

double nowMs()
{
    return cydaw::base::Time::getMillisecondCounterHiRes();
}

bool isSound(const std::string& id)
{
    return id.starts_with(soundPrefix);
}

Text pathOf(const std::string& id)
{
    return Text(id.substr(6));
}

// "51 915": the thousands apart.
std::string number(const int value)
{
    auto text = std::to_string(value);
    for (auto at = static_cast<int>(text.size()) - 3; at > 0; at -= 3)
        text.insert(static_cast<std::size_t>(at), ui::french() ? "\xc2\xa0" : ",");
    return text;
}

const char* facetTitle(const int facet)
{
    switch (facet) {
    case SampleCatalog::category: return L("Catégorie", "Category");
    case SampleCatalog::group: return L("Instrument", "Instrument");
    case SampleCatalog::source: return L("Origine", "Origin");
    case SampleCatalog::type: return L("Type", "Type");
    case SampleCatalog::key: return L("Tonalité", "Key");
    case SampleCatalog::tempo: return L("Tempo", "Tempo");
    case SampleCatalog::length: return L("Durée", "Length");
    default: return "";
    }
}

// The facets a chip filters, in their order; the category is the tree's.
constexpr std::array<int, 6> soundChips { SampleCatalog::source, SampleCatalog::group, SampleCatalog::type,
                                          SampleCatalog::key,    SampleCatalog::tempo, SampleCatalog::length };

Text familyTitle(const Text& key)
{
    for (const auto& family : app::SampleLibrary::categoryFamilies())
        if (key == family.key)
            return Text::fromUTF8(ui::french() ? family.french : family.english);
    return key;
}

Text categoryTitle(const Text& key)
{
    if (key == "-" || key.isEmpty())
        return Ls("Sans catégorie", "Uncategorised");
    if (const auto* info = app::SampleLibrary::categoryInfo(key))
        return Text::fromUTF8(ui::french() ? info->french : info->english);
    return key;
}

int familyIndex(const Text& key)
{
    const auto& families = app::SampleLibrary::categoryFamilies();
    for (std::size_t index = 0; index < families.size(); ++index)
        if (key == families[index].key)
            return static_cast<int>(index);
    return -1;
}

// A sound's shape in a box: its peaks, one bar every two points.
void drawShape(ImDrawList* list, const std::vector<std::uint8_t>& overview, const ImVec2 min, const ImVec2 max, const ImU32 colour,
               const float played = -1.0f)
{
    if (overview.empty())
        return;
    const auto width = max.x - min.x;
    const auto middle = (min.y + max.y) * 0.5f;
    // Each at its own scale: a quiet one is seen as well as a loud one.
    const auto loudest = std::max(1, static_cast<int>(*std::max_element(overview.begin(), overview.end())));
    const auto half = (max.y - min.y) * 0.5f;
    const auto columns = std::max(1, static_cast<int>(width / 2.0f));
    for (auto column = 0; column < columns; ++column) {
        const auto from = static_cast<std::size_t>(column) * overview.size() / static_cast<std::size_t>(columns);
        const auto to = std::max(from + 1, static_cast<std::size_t>(column + 1) * overview.size() / static_cast<std::size_t>(columns));
        auto peak = 0;
        for (auto index = from; index < std::min(to, overview.size()); ++index)
            peak = std::max(peak, static_cast<int>(overview[index]));
        const auto x = min.x + static_cast<float>(column) * 2.0f;
        const auto h = std::clamp(half * static_cast<float>(peak) / static_cast<float>(loudest), 0.5f, half);
        const auto done = played >= 0.0f && static_cast<float>(column) / static_cast<float>(columns) <= played;
        list->AddRectFilled(ImVec2(x, middle - h), ImVec2(x + 1.0f, middle + h), done ? theme::palette().accent : colour);
    }
}

// A line of the tree: its arrow when it has branches, its name, its count at
// the right. Whether it was chosen; `toggled` when its arrow was.
bool treeLine(const char* id, const int depth, const char* glyph, const char* label, const int count, const bool selected,
              const bool parent, const bool open, bool& toggled)
{
    const auto& p = theme::palette();
    const auto height = ImGui::GetTextLineHeight() + dp(7.0f);
    const auto at = ImGui::GetCursorScreenPos();
    const ImVec2 size(ImGui::GetContentRegionAvail().x, height);
    ImGui::PushID(id);
    const auto pressed = ImGui::InvisibleButton("##line", size);
    const auto hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    ui::recordSpot(std::string("library-tree:") + id);
    auto* list = ImGui::GetWindowDrawList();
    if (selected || hovered)
        list->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), selected ? theme::alpha(p.accent, 0.28f) : p.bg3, dp(3.0f));
    const auto left = at.x + dp(4.0f) + static_cast<float>(depth) * dp(13.0f);
    const auto y = at.y + dp(3.5f);
    toggled = false;
    if (parent) {
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.62f);
        list->AddText(ImVec2(left, y + dp(3.0f)), p.textDim, open ? icon::chevronDown : icon::chevronRight);
        ImGui::PopFont();
        if (pressed && ImGui::GetIO().MousePos.x < left + dp(15.0f))
            toggled = true;
    }
    auto x = left + dp(15.0f);
    if (glyph != nullptr) {
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.9f);
        list->AddText(ImVec2(x, y + dp(1.0f)), selected ? p.text : p.textDim, glyph);
        ImGui::PopFont();
        x += dp(20.0f);
    }
    auto right = at.x + size.x - dp(6.0f);
    if (count >= 0) {
        const auto text = number(count);
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.85f);
        const auto width = ImGui::CalcTextSize(text.c_str()).x;
        list->AddText(ImVec2(right - width, y + dp(1.0f)), p.textFaint, text.c_str());
        ImGui::PopFont();
        right -= width + dp(6.0f);
    }
    ui::clippedText(list, ImVec2(x, y), std::max(1.0f, right - x), selected || depth == 0 ? p.text : theme::mix(p.textDim, p.text, 0.55f), label);
    return pressed && !toggled;
}

void treeGap()
{
    const auto& p = theme::palette();
    const auto at = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x + dp(6.0f), at.y + dp(3.0f)),
                                        ImVec2(at.x + ImGui::GetContentRegionAvail().x - dp(6.0f), at.y + dp(3.0f)), p.lineStrong);
    ImGui::Dummy(ImVec2(1.0f, dp(7.0f)));
}

// A filter as a button: lit once something of it is chosen, with how many.
bool chip(const char* label, const int chosen, const char* id)
{
    const auto& p = theme::palette();
    auto text = std::string(label);
    if (chosen > 0)
        text += " (" + std::to_string(chosen) + ")";
    text += std::string("  ") + icon::chevronDown;
    ImGui::PushStyleColor(ImGuiCol_Button, theme::vec(chosen > 0 ? theme::alpha(p.accent, 0.32f) : p.bg3));
    ImGui::PushStyleColor(ImGuiCol_Text, theme::vec(chosen > 0 ? p.text : p.textDim));
    ImGui::PushID(id);
    const auto pressed = ImGui::Button(text.c_str());
    ui::recordSpot(std::string("library-chip:") + id);
    ImGui::PopID();
    ImGui::PopStyleColor(2);
    return pressed;
}

} // namespace

// ---- What the shapes share ---------------------------------------------------------------------------

LibraryHub::LibraryHub(Studio& s, UiState& u, ImGuiHost& h, SampleCatalog& c)
    : studio(s), state(u), host(h), sounds(c), catalog(s), audition(s), actions(s, u, catalog), view(s, u, h, *this), picker(s, u, h, *this)
{
    studio.samples().addListener(this);
    listenOnClick = static_cast<bool>(studio.samples().setting(listenKey, true));
    // New data, answers (from their own threads): the frame woken on the
    // message thread, while this is there.
    catalog.addOnChange(this, [this] { host.wake(); });
    sounds.addOnChange(this, [this] { host.wake(); });
    studio.semantic().setOnChange([alive = std::weak_ptr<int>(alive_), host = &host] {
        cydaw::base::EventLoop::post([alive, host] {
            if (!alive.expired())
                host->wake();
        });
    });
    state.libraryHooks.favourite = [this](const std::string& id) { return catalog.favourite(id); };
    state.libraryHooks.setFavourite = [this](const std::string& id, const bool on) { catalog.setFavourite(id, on); };
    state.libraryHooks.showPresets = [this](const Text& device) {
        LibraryView::Where where;
        where.section = LibraryView::Where::Section::kind;
        where.kind = Kind::preset;
        view.go(where);
        Text title;
        if (const auto data = catalog.data())
            for (const auto& item : data->items)
                if (item.what == What::preset && item.key == device) {
                    title = item.device;
                    break;
                }
        if (title.isNotEmpty())
            view.setItemFilters({}, { title });
        openLarge();
    };
}

LibraryHub::~LibraryHub()
{
    state.libraryHooks = {};
    catalog.removeOnChange(this);
    sounds.removeOnChange(this);
    studio.semantic().setOnChange(nullptr);
    studio.samples().removeListener(this);
}

std::shared_ptr<LibraryHub> LibraryHub::of(Studio& studio, UiState& state, ImGuiHost& host, SampleCatalog& sounds)
{
    if (auto hub = state.library.lock())
        return hub;
    auto made = std::make_shared<LibraryHub>(studio, state, host, sounds);
    state.library = made;
    return made;
}

void LibraryHub::sampleLibraryChanged(bool)
{
    host.wake();
}

void LibraryHub::sampleLibraryProgress()
{
    host.wake();
}

void LibraryHub::openLarge()
{
    state.showLibrary = true;
    state.libraryFocus = true;
}

void LibraryHub::tick()
{
    if (ticked == ImGui::GetFrameCount())
        return;
    ticked = ImGui::GetFrameCount();
    catalog.tick();
    if (const auto progress = studio.banks().progress(); progress.running)
        host.wake(4);
}

bool acceptLibraryDrop(UiState& state, const LibraryActions::Place& place)
{
    const auto* payload = ImGui::AcceptDragDropPayload(kLibraryPayload);
    const auto hub = state.library.lock();
    if (payload == nullptr || payload->DataSize < 2 || hub == nullptr)
        return false;
    hub->dropped.emplace(static_cast<const char*>(payload->Data), place);
    return true;
}

bool acceptLibraryDropOver(UiState& state, const ImVec2 min, const ImVec2 max, const LibraryActions::Place& place)
{
    const auto* dragged = ImGui::GetDragDropPayload();
    if (dragged == nullptr || !dragged->IsDataType(kLibraryPayload) || max.x <= min.x || max.y <= min.y)
        return false;
    if (!ImGui::BeginDragDropTargetCustom(ImRect(min, max), ImGui::GetID("##libraryDrop")))
        return false;
    const auto accepted = acceptLibraryDrop(state, place);
    ImGui::EndDragDropTarget();
    return accepted;
}

// ---- The view -----------------------------------------------------------------------------------------

LibraryView::LibraryView(Studio& studio, UiState& state, ImGuiHost& host, LibraryHub& hub)
    : studio_(studio), state_(state), host_(host), hub_(hub)
{
    soundQuery_.sortColumn = SampleCatalog::colName;
    installedOnly_ = static_cast<bool>(studio_.samples().setting(installedKey, false));
}

LibraryView::~LibraryView() = default;

const LibraryView::Item* LibraryView::itemOf(const std::string& id) const
{
    return items_ != nullptr && !isSound(id) ? items_->find(id) : nullptr;
}

const SampleCatalog::Item* LibraryView::soundOf(const std::string& id) const
{
    if (sounds_ == nullptr || !isSound(id))
        return nullptr;
    const auto index = sounds_->find(pathOf(id));
    return index >= 0 ? &sounds_->items[static_cast<std::size_t>(index)] : nullptr;
}

std::string LibraryView::idOf(const Row& row) const
{
    if (row.type == Row::sound && sounds_ != nullptr)
        return soundPrefix + sounds_->items[static_cast<std::size_t>(row.index)].path.toStdString();
    if (row.type == Row::item && items_ != nullptr)
        return items_->items[static_cast<std::size_t>(row.index)].id;
    return {};
}

bool LibraryView::showsSounds() const
{
    return where_.section == Where::Section::folder || (where_.section == Where::Section::kind && where_.kind == Kind::sound);
}

bool LibraryView::reading() const
{
    if (!showsSounds())
        return items_ == nullptr;
    return (sounds_ == nullptr || sounds_->items.empty()) && (!studio_.samples().loaded() || hub_.sounds.building());
}

void LibraryView::go(const Where& where, const bool keepFilters)
{
    wanted_ = true;
    const auto same = where_.section == where.section && where_.kind == where.kind;
    where_ = where;
    scope_ = {};
    if (!same && !keepFilters) {
        origins_.clear();
        devices_.clear();
        for (auto& selection : soundQuery_.selected)
            selection.clear();
        itemSort_ = LibraryCatalog::Sort::relevance;
        itemAscending_ = true;
    }
    if (!showsSounds() && where_.section == Where::Section::kind) {
        meaning_ = false;
        similarTo_.clear();
        meaningHits_.clear();
    }
    // The branches of the place shown, the other kinds folded: the whole tree
    // stays in sight.
    if (where_.section == Where::Section::kind) {
        if (!same)
            for (auto kind = 0; kind < library::kindCount; ++kind)
                open_.erase(library::kindKey(static_cast<Kind>(kind)));
        open_.insert(library::kindKey(where_.kind));
        if (where_.kind == Kind::sound && where_.sub.isNotEmpty())
            open_.insert("sound/" + where_.branch.toStdString());
    }
    scrollTo_[0] = scrollTo_[1] = true;
    dirty_ = true;
}

void LibraryView::select(const std::string& id, const bool scroll)
{
    wanted_ = true;
    selected_ = id;
    selectedRow_ = -1;
    seek_ = !id.empty();
    if (scroll)
        scrollTo_[0] = scrollTo_[1] = true;
    dirty_ = true;
}

void LibraryView::setText(const Text& text, const bool byMeaning)
{
    wanted_ = true;
    std::fill(std::begin(search_), std::end(search_), char {});
    text.copyToUTF8(search_, sizeof(search_));
    reloadSearch_ = true;
    meaning_ = byMeaning;
    meaningHits_.clear();
    similarTo_.clear();
    meaningError_.clear();
    meaningEnglish_.clear();
    meaningAsked_.clear();
    meaningPending_ = byMeaning && text.isNotEmpty();
    editedAt_ = -100.0;
    if (byMeaning && !showsSounds()) {
        Where where;
        where.section = Where::Section::kind;
        go(where);
        meaning_ = true;
    }
    if (!byMeaning && soundQuery_.sortColumn == SampleCatalog::colScore) {
        soundQuery_.sortColumn = SampleCatalog::colName;
        soundQuery_.ascending = true;
    }
    dirty_ = true;
}

void LibraryView::setInstalledOnly(const bool on)
{
    if (installedOnly_ == on)
        return;
    installedOnly_ = on;
    studio_.samples().setSetting(installedKey, on);
    dirty_ = true;
}

void LibraryView::setItemFilters(std::set<Text> origins, std::set<Text> devices)
{
    origins_ = std::move(origins);
    devices_ = std::move(devices);
    dirty_ = true;
}

void LibraryView::setSoundFilters(const std::vector<std::pair<int, TextList>>& chosen)
{
    wanted_ = true;
    sounds_ = hub_.sounds.data();
    for (auto& selection : soundQuery_.selected)
        selection.clear();
    if (sounds_ != nullptr)
        for (const auto& [facet, keys] : chosen) {
            if (facet < 0 || facet >= SampleCatalog::facetCount)
                continue;
            auto& selection = soundQuery_.selected[static_cast<std::size_t>(facet)];
            selection.assign(sounds_->values[static_cast<std::size_t>(facet)].size(), 0);
            for (const auto& key : keys)
                if (const auto value = sounds_->valueOf(static_cast<SampleCatalog::Facet>(facet), key); value >= 0)
                    selection[static_cast<std::size_t>(value)] = 1;
        }
    dirty_ = true;
}

void LibraryView::setSoundSort(const int column, const bool ascending)
{
    soundQuery_.sortColumn = column;
    soundQuery_.ascending = ascending;
    sortToTable_ = true;
    dirty_ = true;
}

void LibraryView::setSoundSource(const Text& source)
{
    wantedSource_ = source;
    if (source.isEmpty()) {
        soundQuery_.selected[SampleCatalog::source].clear();
        dirty_ = true;
        return;
    }
    if (sounds_ == nullptr)
        return;
    const auto prefix = source == "banks" ? Text("bank:") : source == "folders" ? Text("folder:") : Text();
    TextList keys;
    for (const auto& value : sounds_->values[SampleCatalog::source])
        if (prefix.isNotEmpty() ? value.key.startsWith(prefix) : value.key == source)
            keys.add(value.key);
    if (keys.isEmpty())
        return; // not read yet: with the next data
    wantedSource_ = {};
    setSoundFilters({ { SampleCatalog::source, keys } });
}

void LibraryView::setScope(std::function<bool(const Item&)> scope)
{
    scope_ = std::move(scope);
    dirty_ = true;
}

void LibraryView::showSimilar(const Text& path)
{
    Where where;
    where.section = Where::Section::kind;
    go(where);
    meaning_ = true;
    similarTo_ = path;
    meaningAsked_.clear();
    meaningPending_ = false;
    meaningHits_.clear();
    meaningError_.clear();
    (void) studio_.semantic().searchSimilar(path, 600, semanticOwner);
    dirty_ = true;
}

// ---- Listening ------------------------------------------------------------------------------------------

void LibraryView::listen()
{
    listenAt_ = 0.0;
    shapeOf_ = selected_;
    shape_.clear();
    if (isSound(selected_)) {
        hub_.audition.stop();
        const auto path = pathOf(selected_);
        hub_.audition.setLastSound(path);
        (void) studio_.auditionSample(path, 0.0, state_.auditionAtTempo);
    } else if (const auto* item = itemOf(selected_)) {
        hub_.audition.play(*item);
    }
    host_.wake(4);
}

void LibraryView::stopListening()
{
    listenAt_ = 0.0;
    studio_.engine().stopSamplePreview();
    hub_.audition.stop();
}

bool LibraryView::loadSelected(const int choice)
{
    const auto had = hub_.actions.loaded();
    if (const auto* item = itemOf(selected_)) {
        const auto choices = hub_.actions.choices(*item);
        if (choice < 0 || choice >= static_cast<int>(choices.size()))
            return false;
        const auto copy = *item;
        run(copy, choices[static_cast<std::size_t>(choice)]);
        return hub_.actions.loaded() != had;
    }
    if (isSound(selected_)) {
        const auto path = pathOf(selected_);
        if (const auto choices = hub_.actions.soundChoices(path); choice >= 0 && choice < static_cast<int>(choices.size()))
            runSound(path, choices[static_cast<std::size_t>(choice)]);
    }
    return hub_.actions.loaded() != had;
}

void LibraryView::run(const Item& item, const LibraryActions::Choice& choice)
{
    switch (choice.verb) {
    case Verb::showSounds: {
        Where where;
        where.section = Where::Section::kind;
        go(where);
        setSoundFilters({ { SampleCatalog::source, TextList("bank:" + item.key) } });
        return;
    }
    case Verb::showPresets:
        if (state_.libraryHooks.showPresets)
            state_.libraryHooks.showPresets(item.key);
        return;
    case Verb::remove:
    case Verb::erase:
        if (choice.refused.isNotEmpty()) {
            hub_.actions.report(choice.refused, true);
            return;
        }
        removing_ = item.id;
        ask_ = true;
        askedIn_ = drawing_;
        return;
    case Verb::rename:
        renaming_ = item.id;
        std::fill(std::begin(newName_), std::end(newName_), char {});
        item.name.copyToUTF8(newName_, sizeof(newName_));
        ask_ = true;
        askedIn_ = drawing_;
        return;
    default:
        break;
    }
    if (choice.verb != Verb::reveal && choice.verb != Verb::download)
        stopListening();
    (void) hub_.actions.run(item, choice);
}

void LibraryView::runSound(const Text& path, const LibraryActions::Choice& choice)
{
    if (choice.verb == Verb::similar && choice.refused.isEmpty()) {
        showSimilar(path);
        return;
    }
    if (choice.verb == Verb::load || choice.verb == Verb::sampler)
        stopListening();
    (void) hub_.actions.runSound(path, choice);
}

// ---- What is shown ---------------------------------------------------------------------------------------

void LibraryView::takeAnswer()
{
    auto answer = studio_.semantic().takeAnswer(semanticOwner);
    if (!answer)
        return;
    SemanticSearch::rerank(*answer, studio_.samples(), 600);
    meaningHits_.clear();
    meaningError_ = answer->failed ? answer->error : Text();
    meaningEnglish_ = answer->english;
    for (const auto& hit : answer->hits)
        meaningHits_.emplace_back(hit.path, hit.score);
    // Best first, unless another order is asked.
    if (soundQuery_.sortColumn == SampleCatalog::colName) {
        soundQuery_.sortColumn = SampleCatalog::colScore;
        soundQuery_.ascending = false;
    }
    dirty_ = true;
}

void LibraryView::countBranches()
{
    counts_.clear();
    if (items_ != nullptr)
        for (const auto& item : items_->items) {
            const std::string kind = library::kindKey(item.kind);
            ++counts_[kind];
            ++counts_[kind + "/" + item.branch.toStdString()];
        }
}

void LibraryView::update()
{
    takeAnswer();
    if (const auto fresh = hub_.catalog.data(); fresh != items_) {
        items_ = fresh;
        countBranches();
        dirty_ = true;
    }
    if (const auto fresh = hub_.sounds.data(); fresh != sounds_) {
        // New data: what was chosen, kept by key.
        std::vector<std::pair<int, TextList>> kept;
        if (sounds_ != nullptr)
            for (auto facet = 0; facet < SampleCatalog::facetCount; ++facet) {
                const auto& selection = soundQuery_.selected[static_cast<std::size_t>(facet)];
                const auto& values = sounds_->values[static_cast<std::size_t>(facet)];
                TextList keys;
                for (std::size_t value = 0; value < selection.size() && value < values.size(); ++value)
                    if (selection[value] != 0)
                        keys.add(values[value].key);
                if (!keys.isEmpty())
                    kept.emplace_back(facet, keys);
            }
        const auto wanted = wanted_;
        setSoundFilters(kept);
        wanted_ = wanted;
        sounds_ = fresh;
        if (wantedSource_.isNotEmpty())
            setSoundSource(Text(wantedSource_));
    }
    if (seenRevision_ != hub_.catalog.revision()) {
        seenRevision_ = hub_.catalog.revision();
        dirty_ = true;
    }
    if (dirty_)
        query();
}

void LibraryView::query()
{
    const auto started = nowMs();
    dirty_ = false;
    rows_.clear();
    shownRows_ = 0;
    itemResult_ = {};
    soundResult_ = {};
    const auto text = Text::fromUTF8(search_).trim();
    const auto favourites = where_.section == Where::Section::favourites;
    const auto everything = where_.section == Where::Section::all;

    // ---- The sounds
    if (sounds_ != nullptr && (showsSounds() || favourites || everything)) {
        auto asked = soundQuery_;
        for (auto facet = 0; facet < SampleCatalog::facetCount; ++facet) {
            auto& selection = asked.selected[static_cast<std::size_t>(facet)];
            if (showsSounds())
                selection.resize(sounds_->values[static_cast<std::size_t>(facet)].size(), 0);
            else
                selection.clear();
        }
        const auto keep = [&](const SampleCatalog::Facet facet, const auto& wanted) {
            const auto& values = sounds_->values[static_cast<std::size_t>(facet)];
            auto& selection = asked.selected[static_cast<std::size_t>(facet)];
            selection.assign(values.size(), 0);
            for (std::size_t id = 0; id < values.size(); ++id)
                if (wanted(values[id]))
                    selection[id] = 1;
            // Nothing of it any more: nothing shown, not everything.
            if (std::find(selection.begin(), selection.end(), 1) == selection.end())
                selection.push_back(1);
        };
        if (where_.section == Where::Section::folder) {
            keep(SampleCatalog::source, [this](const SampleCatalog::Value& value) { return value.key == where_.branch; });
        } else if (showsSounds() && where_.sub.isNotEmpty()) {
            keep(SampleCatalog::category, [this](const SampleCatalog::Value& value) { return value.key == where_.sub; });
        } else if (showsSounds() && where_.branch.isNotEmpty()) {
            const auto family = familyIndex(where_.branch);
            keep(SampleCatalog::category, [family](const SampleCatalog::Value& value) { return value.family == family; });
        }
        const auto ranked = meaning_ && (!meaningHits_.empty() || meaningAsked_.isNotEmpty() || similarTo_.isNotEmpty());
        asked.text = meaning_ ? Text() : text;
        asked.favouritesOnly = favourites;
        asked.ranked = ranked ? &meaningHits_ : nullptr;
        if (!showsSounds() || (!ranked && asked.sortColumn == SampleCatalog::colScore)) {
            asked.sortColumn = SampleCatalog::colName;
            asked.ascending = true;
        }
        soundResult_ = SampleCatalog::run(*sounds_, asked);
    }

    // ---- The rest
    if (items_ != nullptr && !showsSounds()) {
        LibraryCatalog::Query asked;
        asked.text = text;
        asked.installedOnly = installedOnly_;
        asked.sort = itemSort_;
        asked.ascending = itemAscending_;
        if (where_.section == Where::Section::kind) {
            asked.kinds = 1u << static_cast<unsigned>(where_.kind);
            asked.branch = where_.branch;
            asked.scope = scope_;
            asked.origins = origins_;
            asked.devices = devices_;
        }
        if (favourites)
            asked.only = &hub_.catalog.favourites();
        itemResult_ = LibraryCatalog::run(*items_, asked);
    }

    // ---- The rows
    if (showsSounds()) {
        rows_.reserve(soundResult_.rows.size());
        for (const auto index : soundResult_.rows)
            rows_.push_back({ Row::sound, Kind::sound, index, 0 });
        shownRows_ = static_cast<int>(rows_.size());
    } else if (where_.section == Where::Section::kind) {
        rows_.reserve(itemResult_.rows.size());
        for (const auto index : itemResult_.rows)
            rows_.push_back({ Row::item, where_.kind, index, 0 });
        shownRows_ = static_cast<int>(rows_.size());
    } else if (where_.section == Where::Section::recent) {
        // As they were used, the last first.
        std::set<int> kept(itemResult_.rows.begin(), itemResult_.rows.end());
        std::vector<char> heard(sounds_ != nullptr ? sounds_->items.size() : 0);
        const auto folded = SampleCatalog::fold(text);
        for (const auto& id : hub_.catalog.recent()) {
            if (isSound(id)) {
                const auto index = sounds_ != nullptr ? sounds_->find(pathOf(id)) : -1;
                if (index >= 0 && (folded.empty() || sounds_->haystacks[static_cast<std::size_t>(index)].find(folded) != std::string::npos))
                    rows_.push_back({ Row::sound, Kind::sound, index, 0 });
            } else if (items_ != nullptr) {
                const auto found = items_->byId.find(id);
                if (found != items_->byId.end() && kept.contains(found->second))
                    rows_.push_back({ Row::item, items_->items[static_cast<std::size_t>(found->second)].kind, found->second, 0 });
            }
        }
        shownRows_ = static_cast<int>(rows_.size());
    } else {
        // By kind, each with its best; all of it one press away. The
        // favourites are shown whole.
        const auto few = favourites ? 200 : text.isEmpty() ? 5 : 8;
        std::array<std::vector<int>, library::kindCount> found;
        for (const auto index : itemResult_.rows)
            found[static_cast<std::size_t>(items_->items[static_cast<std::size_t>(index)].kind)].push_back(index);
        // Of the sounds, first those the words begin, then those whose name has
        // them, before the ones a category or a bank brings.
        std::vector<int> best;
        if (const auto folded = SampleCatalog::fold(text); !folded.empty() && soundResult_.rows.size() > static_cast<std::size_t>(few)) {
            std::array<std::vector<int>, 3> ranks;
            for (const auto index : soundResult_.rows) {
                const auto at = sounds_->haystacks[static_cast<std::size_t>(index)].find(folded);
                const auto rank = at == 0 ? 0u : at < sounds_->items[static_cast<std::size_t>(index)].label.toStdString().size() ? 1u : 2u;
                if (ranks[rank].size() < static_cast<std::size_t>(few))
                    ranks[rank].push_back(index);
                if (ranks[0].size() == static_cast<std::size_t>(few))
                    break;
            }
            for (const auto& rank : ranks)
                best.insert(best.end(), rank.begin(), rank.end());
        }
        for (const auto kind : { Kind::sound, Kind::instrument, Kind::preset, Kind::effect, Kind::model, Kind::project, Kind::bank }) {
            const auto& list = kind == Kind::sound ? soundResult_.rows : found[static_cast<std::size_t>(kind)];
            const auto& shown = kind == Kind::sound && !best.empty() ? best : list;
            if (list.empty())
                continue;
            rows_.push_back({ Row::heading, kind, 0, static_cast<int>(list.size()) });
            for (std::size_t place = 0; place < shown.size() && place < static_cast<std::size_t>(few); ++place)
                rows_.push_back({ kind == Kind::sound ? Row::sound : Row::item, kind, shown[place], 0 });
            shownRows_ += static_cast<int>(list.size());
        }
    }
    selectedRow_ = -1;
    const auto sound = isSound(selected_);
    if (!selected_.empty() && (sound ? sounds_ != nullptr : items_ != nullptr)) {
        auto index = -1;
        if (sound)
            index = sounds_->find(pathOf(selected_));
        else if (const auto found = items_->byId.find(selected_); found != items_->byId.end())
            index = found->second;
        const auto type = sound ? Row::sound : Row::item;
        for (std::size_t row = 0; index >= 0 && row < rows_.size(); ++row)
            if (rows_[row].type == type && rows_[row].index == index) {
                selectedRow_ = static_cast<int>(row);
                break;
            }
        if (selectedRow_ < 0) {
            if (std::exchange(seek_, false) && index >= 0) {
                // Chosen from elsewhere: shown where it is filed.
                Where where;
                where.section = Where::Section::kind;
                where.kind = sound ? Kind::sound : items_->items[static_cast<std::size_t>(index)].kind;
                std::fill(std::begin(search_), std::end(search_), char {});
                reloadSearch_ = true;
                meaning_ = false;
                installedOnly_ = false;
                go(where);
                clearFilters();
                query();
                return;
            }
            // Not in the list any more: neither beside it.
            selected_.clear();
        }
        seek_ = false;
    }
    queryMs_ = nowMs() - started;
}

int LibraryView::activeFilters() const
{
    auto count = static_cast<int>(origins_.size() + devices_.size());
    if (showsSounds())
        for (const auto facet : soundChips)
            for (const auto value : soundQuery_.selected[static_cast<std::size_t>(facet)])
                count += value != 0 ? 1 : 0;
    return count;
}

void LibraryView::clearFilters()
{
    origins_.clear();
    devices_.clear();
    for (auto& selection : soundQuery_.selected)
        std::fill(selection.begin(), selection.end(), char {});
    dirty_ = true;
}

Text LibraryView::placeTitle() const
{
    switch (where_.section) {
    case Where::Section::all: return Ls("Tout", "Everything");
    case Where::Section::favourites: return Ls("Favoris", "Favourites");
    case Where::Section::recent: return Ls("Récents", "Recent");
    case Where::Section::folder: return File(where_.branch.fromFirstOccurrenceOf(":", false, false)).getFileName();
    case Where::Section::kind: break;
    }
    auto title = library::kindTitle(where_.kind);
    if (where_.branch.isNotEmpty())
        title << Text::fromUTF8(arrow)
              << (where_.kind == Kind::sound ? familyTitle(where_.branch) : library::branchTitle(where_.kind, where_.branch));
    if (where_.sub.isNotEmpty())
        title << Text::fromUTF8(arrow) << categoryTitle(where_.sub);
    return title;
}

// ---- Drawing: the search ----------------------------------------------------------------------------------

void LibraryView::draw(const Shape shape, const float corner)
{
    drawing_ = shape;
    hub_.tick();
    // The window asks for the sounds as soon as it is there; the panel once it
    // is used.
    if ((shape == Shape::large || wanted_) && !studio_.samples().loaded())
        studio_.ensureSamples();
    if (listenAt_ > 0.0) {
        if (ImGui::GetTime() >= listenAt_)
            listen();
        else
            host_.wake(2);
    }
    // What is heard, drawn as it goes.
    if (hub_.audition.state() == LibraryAudition::State::playing && shapeOf_ == hub_.audition.id()) {
        constexpr std::size_t length = 160;
        shape_.resize(length, 0);
        const auto at = std::min(length - 1, static_cast<std::size_t>(hub_.audition.progress() * static_cast<float>(length)));
        const auto peak = std::sqrt(std::clamp(hub_.audition.peak(), 0.0f, 1.0f));
        const auto level = static_cast<std::uint8_t>(peak * 255.0f);
        // A frame may pass several of its bars.
        for (auto back = at + 1; back-- > 0;) {
            if (shape_[back] != 0 && back != at)
                break;
            shape_[back] = std::max(shape_[back], std::max<std::uint8_t>(level, 1));
        }
    }
    update();
    drawSearch(shape, corner);
    if (shape == Shape::narrow) {
        // Where one is, as a button: the tree under it.
        const auto width = ImGui::GetContentRegionAvail().x;
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
        const auto label = placeTitle() + "##place";
        if (ImGui::Button(label.toRawUTF8(), ImVec2(width, 0.0f)))
            ImGui::OpenPopup("##places");
        ImGui::PopStyleVar();
        ui::recordSpot("library:place");
        const auto min = ImGui::GetItemRectMin();
        const auto max = ImGui::GetItemRectMax();
        const auto text = (reading() ? std::string() : number(shownRows_) + "  ") + icon::chevronDown;
        ImGui::GetWindowDrawList()->AddText(ImVec2(max.x - ImGui::CalcTextSize(text.c_str()).x - dp(8.0f), min.y + ImGui::GetStyle().FramePadding.y),
                                            theme::palette().textFaint, text.c_str());
        ImGui::SetNextWindowPos(ImVec2(min.x, max.y + dp(2.0f)));
        ImGui::SetNextWindowSize(ImVec2(std::max(width, dp(260.0f)), dp(460.0f)));
        if (ImGui::BeginPopup("##places")) {
            const auto before = where_;
            drawTree();
            if (!(before == where_))
                ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        const auto stripHeight = !selected_.empty() ? dp(isSound(selected_) ? 132.0f : 112.0f) : ImGui::GetTextLineHeightWithSpacing() + dp(4.0f);
        drawMeaningLine();
        drawList(shape, ImVec2(ImGui::GetContentRegionAvail().x, std::max(dp(80.0f), ImGui::GetContentRegionAvail().y - stripHeight)));
        drawStrip();
    } else {
        const auto foot = ImGui::GetFrameHeight() + dp(9.0f);
        const auto height = ImGui::GetContentRegionAvail().y - foot;
        const auto available = ImGui::GetContentRegionAvail().x;
        const auto treeWidth = std::clamp(available * 0.19f, dp(190.0f), dp(250.0f));
        const auto detailWidth = std::clamp(available * 0.25f, dp(250.0f), dp(340.0f));
        ImGui::BeginChild("##libraryTree", ImVec2(treeWidth, height));
        drawTree();
        ImGui::EndChild();
        ImGui::SameLine(0.0f, dp(8.0f));
        ImGui::BeginChild("##libraryMiddle", ImVec2(available - treeWidth - detailWidth - dp(16.0f), height));
        drawPlace(shape);
        drawMeaningLine();
        drawList(shape, ImGui::GetContentRegionAvail());
        ImGui::EndChild();
        ImGui::SameLine(0.0f, dp(8.0f));
        drawDetails(ImVec2(detailWidth, height));
        drawFoot();
    }
    drawQuestions();
}

void LibraryView::drawSearch(const Shape shape, const float corner)
{
    const auto& p = theme::palette();
    auto& semantic = studio_.semantic();
    const auto large = shape == Shape::large;
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false))
        focusSearch_ = true;
    const auto* byMeaning = L("Par le sens", "By meaning");
    const auto* installed = L("Installés seulement", "Installed only");
    const auto& style = ImGui::GetStyle();
    const auto toggles = large ? ImGui::CalcTextSize(byMeaning).x + ImGui::CalcTextSize(installed).x + style.FramePadding.x * 4.0f + dp(16.0f)
                               : dp(24.0f) * 3.0f + dp(8.0f);
    if (std::exchange(focusSearch_, false))
        ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(std::max(dp(90.0f), ImGui::GetContentRegionAvail().x - toggles - corner));
    const auto* hint = meaning_ ? L("Décrivez un son : kick sombre, nappe aérienne…", "Describe a sound: dark kick, airy pad…")
                       : !large ? L("Chercher", "Search")
                       : where_.section == Where::Section::all ? L("Chercher dans toute la bibliothèque", "Search the whole library")
                                                               : L("Chercher ici", "Search here");
    ImGui::PushID(large ? "large" : "narrow");
    // Written by something else than the keyboard while it is being typed in.
    if (reloadSearch_) {
        if (auto* typed = ImGui::GetInputTextState(ImGui::GetID("##librarySearch"))) {
            typed->ReloadUserBufAndMoveToEnd();
            reloadSearch_ = false;
        } else if (!ImGui::IsAnyItemActive()) {
            reloadSearch_ = false;
        }
    }
    const auto edited = ImGui::InputTextWithHint("##librarySearch", hint, search_, sizeof(search_));
    // Being typed in is shown enough by its text.
    if (ImGui::IsItemActive())
        ImGui::SetNavCursorVisible(false);
    ui::recordSpot("library:search");
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
        searchActive_ = ImGui::IsItemActive();
    const auto field = std::pair(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    const auto entered = ImGui::IsItemDeactivated() && ImGui::IsKeyPressed(ImGuiKey_Enter, false);
    ImGui::PopID();
    if (edited) {
        wanted_ = true;
        walked_ = false;
        editedAt_ = ImGui::GetTime();
        similarTo_.clear();
        if (meaning_)
            meaningPending_ = true;
        else
            dirty_ = true;
        scrollTo_[0] = scrollTo_[1] = true;
    }
    // Everything typed, taken away.
    if (search_[0] != 0) {
        const auto side = field.second.y - field.first.y;
        const auto cursor = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(field.second.x - side, field.first.y));
        ImGui::SetNextItemAllowOverlap();
        if (ImGui::InvisibleButton("##clearSearch", ImVec2(side, side)))
            setText({}, meaning_);
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.75f);
        ui::centredText(ImGui::GetWindowDrawList(), ImVec2(field.second.x - side, field.first.y), field.second,
                        ImGui::IsItemHovered() ? p.text : p.textDim, icon::close);
        ImGui::PopFont();
        ImGui::SetCursorScreenPos(cursor);
    }
    const auto meaningPressed = [&] {
        if (!semantic.available() && !meaning_) {
            // Its models are optional: shown with their licences first.
            state_.showSemantic = true;
            return;
        }
        setText(Text::fromUTF8(search_), !meaning_);
    };
    const auto* meaningTip = semantic.available()
                                 ? L("Décrire un son avec des mots, en français ou en anglais, au lieu de chercher dans les noms (sons seulement).",
                                     "Describe a sound with words, instead of searching the names (sounds only).")
                                 : L("Décrire un son avec des mots. Demande un modèle optionnel : sa licence et sa taille s'affichent avant.",
                                     "Describe a sound with words. Needs an optional model: its licence and size are shown first.");
    ImGui::SameLine(0.0f, dp(6.0f));
    if (large) {
        auto on = meaning_;
        if (ui::toggle(byMeaning, &on, p.accent, ImVec2(0.0f, 0.0f), meaningTip))
            meaningPressed();
        ImGui::SameLine(0.0f, dp(6.0f));
        on = installedOnly_;
        if (ui::toggle(installed, &on, p.accent, ImVec2(0.0f, 0.0f),
                       L("Sans ce qui est encore à télécharger ou à fabriquer.", "Without what is still to be downloaded or made.")))
            setInstalledOnly(on);
        ui::recordSpot("library:installed");
    } else {
        const ImVec2 button(dp(24.0f), 0.0f);
        if (ui::iconButton(icon::lightbulb, meaningTip, meaning_, p.accent, button))
            meaningPressed();
        ImGui::SameLine(0.0f, dp(2.0f));
        if (ui::iconButton(icon::filter, L("Filtres", "Filters"), activeFilters() > 0 || installedOnly_, p.accent, button))
            ImGui::OpenPopup("##narrowFilters");
        ui::recordSpot("library:filters");
        if (ImGui::BeginPopup("##narrowFilters")) {
            auto on = installedOnly_;
            if (ImGui::Checkbox(installed, &on))
                setInstalledOnly(on);
            (void) drawFilters(true);
            if (activeFilters() > 0 && ImGui::MenuItem(L("Effacer les filtres", "Clear the filters")))
                clearFilters();
            ImGui::Separator();
            ImGui::Checkbox(L("Écouter en cliquant", "Listen on click"), &hub_.listenOnClick);
            if (ImGui::IsItemDeactivatedAfterEdit())
                studio_.samples().setSetting(listenKey, hub_.listenOnClick);
            ImGui::Checkbox(L("Boucles au tempo du projet", "Loops at the project's tempo"), &state_.auditionAtTempo);
            ImGui::Separator();
            placeMenu(where_.section == Where::Section::kind ? std::optional(where_.kind)
                      : where_.section == Where::Section::folder ? std::optional(Kind::sound)
                                                                 : std::nullopt,
                      state_.selectedTrack);
            ImGui::EndPopup();
        }
        ImGui::SameLine(0.0f, dp(2.0f));
        if (ui::iconButton(icon::fullScreen, L("En grand (F9)", "Large (F9)"), false, 0, button))
            hub_.openLarge();
        ui::recordSpot("library:large");
    }

    // A description asked once the typing pauses, or on Enter.
    if (meaning_ && meaningPending_ && (entered || ImGui::GetTime() - editedAt_ > 0.6)) {
        meaningPending_ = false;
        const auto text = Text::fromUTF8(search_).trim();
        meaningHits_.clear();
        meaningError_.clear();
        meaningEnglish_.clear();
        meaningAsked_ = text;
        if (text.isNotEmpty())
            (void) semantic.searchText(text, 600, semanticOwner);
        dirty_ = true;
    } else if (meaning_ && meaningPending_) {
        host_.wake(2);
    } else if (entered && walked_ && selectedRow_ >= 0) {
        (void) loadSelected();
    } else if (entered && !rows_.empty()) {
        // The first answer chosen, and heard; Enter again loads it.
        for (const auto& row : rows_)
            if (row.type != Row::heading) {
                select(idOf(row));
                if (hub_.listenOnClick)
                    listen();
                break;
            }
    }
    if (dirty_)
        query();
}

void LibraryView::drawMeaningLine()
{
    if (!meaning_)
        return;
    const auto& p = theme::palette();
    auto& semantic = studio_.semantic();
    const auto status = semantic.status();
    Text line;
    auto colour = p.textDim;
    if (similarTo_.isNotEmpty())
        line = Ls("Sons proches de « ", "Sounds like \"") + File(similarTo_).getFileNameWithoutExtension() + Ls(" »", "\"");
    else if (meaningEnglish_.isNotEmpty() && SampleCatalog::fold(meaningEnglish_) != SampleCatalog::fold(meaningAsked_))
        line = Ls("Cherché : « ", "Searched: \"") + meaningEnglish_ + Ls(" »", "\"");
    if (semantic.searching() || status.loadingModel) {
        line = status.loadingModel ? Ls("Chargement du modèle…", "Loading the model…") : Ls("Recherche…", "Searching…");
        colour = p.accent;
        host_.wake(2);
    } else if (meaningError_.isNotEmpty()) {
        line = meaningError_;
        colour = p.record;
    } else if (line.isEmpty() && meaningAsked_.isEmpty()) {
        line = Ls("Décrivez un son dans la recherche.", "Describe a sound in the search.");
    }
    if (status.running)
        line << (line.isEmpty() ? Text() : Text::fromUTF8(dot)) << Ls("indexation ", "indexing ") << status.done << " / " << status.done + status.pending;
    else if (status.total > 0 && status.indexed < status.total)
        line << (line.isEmpty() ? Text() : Text::fromUTF8(dot)) << status.indexed << " / " << status.total << Ls(" indexés", " indexed");
    if (line.isEmpty())
        return;
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(theme::vec(colour), "%s", line.toRawUTF8());
    ImGui::PopTextWrapPos();
    if (similarTo_.isNotEmpty()) {
        ImGui::SameLine();
        if (ImGui::SmallButton(L("Effacer", "Clear")))
            setText({}, false);
    }
}

// ---- Drawing: the tree ------------------------------------------------------------------------------------

void LibraryView::drawTree()
{
    const auto& p = theme::palette();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));
    const auto line = [this](const std::string& id, const int depth, const char* glyph, const Text& label, const int count, const Where& where,
                             const bool parent) {
        auto toggled = false;
        const auto open = open_.contains(id);
        const auto chosen = where_ == where;
        const auto pressed = treeLine(id.c_str(), depth, glyph, label.toRawUTF8(), count, chosen, parent, open, toggled);
        if (toggled || (pressed && parent && (!open || chosen))) {
            if (open)
                open_.erase(id);
            else
                open_.insert(id);
        }
        if (pressed && !chosen) {
            // Pressing a branch that is open leaves it open.
            go(where);
        }
        return open_.contains(id);
    };
    const auto place = [](const Where::Section section) {
        Where where;
        where.section = section;
        return where;
    };
    const auto of = [](const Kind kind, const Text& branch = {}, const Text& sub = {}) {
        Where where;
        where.section = Where::Section::kind;
        where.kind = kind;
        where.branch = branch;
        where.sub = sub;
        return where;
    };
    const auto countOf = [this](const std::string& key) {
        const auto found = counts_.find(key);
        return found != counts_.end() ? found->second : 0;
    };
    auto favourites = static_cast<int>(hub_.catalog.favourites().size());
    (void) line("favourites", 0, icon::starFill, Ls("Favoris", "Favourites"), favourites > 0 ? favourites : -1, place(Where::Section::favourites), false);
    ui::tooltip(L("Ce que vous avez marqué d'une étoile, de toutes sortes.", "What you marked with a star, of every kind."));
    (void) line("recent", 0, icon::undo, Ls("Récents", "Recent"), hub_.catalog.recent().empty() ? -1 : static_cast<int>(hub_.catalog.recent().size()),
                place(Where::Section::recent), false);
    (void) line("all", 0, icon::list, Ls("Tout", "Everything"), -1, place(Where::Section::all), false);
    treeGap();

    // ---- The sounds, by family then category
    const auto soundCount = sounds_ != nullptr && studio_.samples().loaded() ? static_cast<int>(sounds_->items.size()) : -1;
    if (line("sound", 0, library::kindIcon(Kind::sound), library::kindTitle(Kind::sound), soundCount, of(Kind::sound), true) && sounds_ != nullptr)
        for (const auto& family : sounds_->categoryTree)
            if (line("sound/" + family.key.toStdString(), 1, nullptr, family.label, family.count, of(Kind::sound, family.key), !family.children.empty()))
                for (const auto& category : family.children)
                    (void) line("sound/" + family.key.toStdString() + "/" + category.key.toStdString(), 2, nullptr, category.label, category.count,
                                of(Kind::sound, family.key, category.key), false);

    // ---- The other kinds, by branch
    const auto drawKind = [&](const Kind kind) {
        const std::string key = library::kindKey(kind);
        const auto total = countOf(key);
        const auto shown = line(key, 0, library::kindIcon(kind), library::kindTitle(kind), items_ != nullptr ? total : -1, of(kind), true);
        if (!shown)
            return;
        auto group = 0;
        for (const auto& branch : library::branches(kind)) {
            const auto count = countOf(key + "/" + branch.key);
            // The plug-ins always: their folders are set there.
            const auto kept = std::string_view(branch.key) == "plugins";
            if (count == 0 && !kept)
                continue;
            if (branch.group != group) {
                group = branch.group;
                ImGui::Dummy(ImVec2(1.0f, dp(4.0f)));
            }
            (void) line(key + "/" + branch.key, 1, nullptr, Ls(branch.french, branch.english),
                        kept && hub_.catalog.plugins().scanning() ? -1 : count, of(kind, branch.key), false);
        }
    };
    for (const auto kind : { Kind::instrument, Kind::preset, Kind::effect, Kind::model, Kind::project })
        drawKind(kind);

    // ---- On the disk
    ImGui::Dummy(ImVec2(1.0f, dp(4.0f)));
    treeGap();
    ImGui::PushFont(nullptr, ui::currentFontBase() * 0.82f);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + dp(6.0f));
    ImGui::TextColored(theme::vec(p.textFaint), "%s", L("Sur le disque", "On the disk"));
    ImGui::PopFont();
    drawKind(Kind::bank);
    auto& library = studio_.samples();
    if (sounds_ != nullptr)
        for (const auto& kind : sounds_->sourceTree) {
            if (kind.key != "folders")
                continue;
            for (const auto& folder : kind.children) {
                Where where;
                where.section = Where::Section::folder;
                where.branch = folder.key;
                (void) line(folder.key.toStdString(), 0, icon::folder, folder.label, folder.count, where, false);
                const auto path = folder.key.fromFirstOccurrenceOf(":", false, false);
                ui::tooltip(path.toRawUTF8());
                ImGui::PushID(folder.key.toRawUTF8());
                if (ImGui::BeginPopupContextItem("##folderMenu")) {
                    if (ImGui::MenuItem(L("Montrer dans l'explorateur", "Show in the file explorer")))
                        File(path).revealToUser();
                    if (ImGui::MenuItem(L("Analyser à nouveau", "Scan again")))
                        library.rescan(false);
                    if (ImGui::MenuItem(L("Retirer de la bibliothèque", "Take out of the library"))) {
                        library.removeFolder(File(path));
                        if (where_ == where)
                            go({});
                    }
                    ui::tooltip(L("Les fichiers restent sur le disque.", "The files stay on the disk."));
                    ImGui::EndPopup();
                }
                ImGui::PopID();
            }
        }
    {
        auto toggled = false;
        if (treeLine("addFolder", 0, icon::add, L("Ajouter un dossier…", "Add a folder…"), -1, false, false, false, toggled))
            addFolder();
        ui::tooltip(L("Un dossier de sons à vous : analysé en tâche de fond (durée, tempo, tonalité, catégorie).",
                      "A folder of sounds of yours: analysed in the background (length, tempo, key, category)."));
    }
    ImGui::PopStyleVar();
}

void LibraryView::addFolder()
{
    chooser_ = std::make_unique<cydaw::base::FileDialog>(L("Un dossier de sons", "A folder of sounds"), File {});
    chooser_->launchAsync(cydaw::base::FileDialogFlags::openMode | cydaw::base::FileDialogFlags::canSelectDirectories,
                          [this](const cydaw::base::FileDialog& chooser) {
                              if (const auto folder = chooser.getResult(); folder.isDirectory()) {
                                  studio_.samples().addFolder(folder);
                                  studio_.samples().rescan(false);
                              }
                          });
}

// ---- Drawing: where one is, and the filters ------------------------------------------------------------------

void LibraryView::drawPlace(const Shape)
{
    const auto& p = theme::palette();
    ImGui::AlignTextToFramePadding();
    ImGui::PushFont(theme::boldFont(), 0.0f);
    ImGui::TextUnformatted(placeTitle().toRawUTF8());
    ImGui::PopFont();
    const auto right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    ImGui::SameLine(0.0f, dp(12.0f));
    (void) drawFilters(false);
    if (activeFilters() > 0) {
        if (ImGui::Button(L("Effacer", "Clear")))
            clearFilters();
        ui::recordSpot("library:clear");
        ImGui::SameLine(0.0f, dp(6.0f));
    }
    // How many, and what goes with the place.
    const auto count = reading() ? std::string() : number(shownRows_) + (shownRows_ == 1 ? L(" élément", " element") : L(" éléments", " elements"));
    const auto width = ImGui::CalcTextSize(count.c_str()).x + dp(32.0f);
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), right - width));
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(theme::vec(p.textFaint), "%s", count.c_str());
    ImGui::SameLine(0.0f, dp(6.0f));
    if (ui::iconButton(icon::more, L("Plus : dossiers, fichiers, atelier…", "More: folders, files, workshop…"), false, 0, ImVec2(dp(24.0f), 0.0f)))
        ImGui::OpenPopup("##placeMenu");
    ui::recordSpot("library:more");
    if (ImGui::BeginPopup("##placeMenu")) {
        placeMenu(where_.section == Where::Section::kind ? std::optional(where_.kind)
                  : where_.section == Where::Section::folder ? std::optional(Kind::sound)
                                                             : std::nullopt,
                  state_.selectedTrack);
        ImGui::EndPopup();
    }
}

bool LibraryView::filterValues(const char* id, const std::vector<std::pair<Text, int>>& values, std::set<Text>& chosen)
{
    auto changed = false;
    static char find[80] {};
    if (ImGui::IsWindowAppearing())
        find[0] = 0;
    if (values.size() > 14) {
        ImGui::SetNextItemWidth(dp(230.0f));
        ImGui::InputTextWithHint("##find", L("Trouver", "Find"), find, sizeof(find));
    }
    const auto wanted = SampleCatalog::fold(Text::fromUTF8(find));
    const auto row = ImGui::GetFrameHeightWithSpacing();
    ImGui::BeginChild(id, ImVec2(dp(250.0f), std::min(dp(330.0f), row * static_cast<float>(values.size()) + dp(4.0f))));
    for (const auto& [value, count] : values) {
        if (!wanted.empty() && SampleCatalog::fold(value).find(wanted) == std::string::npos)
            continue;
        ImGui::PushID(value.toRawUTF8());
        auto on = chosen.contains(value);
        const auto label = value.isNotEmpty() ? value : Ls("(sans)", "(none)");
        if (ImGui::Checkbox(label.toRawUTF8(), &on)) {
            if (on)
                chosen.insert(value);
            else
                chosen.erase(value);
            changed = true;
        }
        const auto text = number(count);
        ImGui::SameLine(std::max(ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + dp(6.0f),
                                 ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(text.c_str()).x));
        ImGui::TextColored(theme::vec(theme::palette().textFaint), "%s", text.c_str());
        ImGui::PopID();
    }
    ImGui::EndChild();
    return changed;
}

bool LibraryView::soundFacetValues(const int facet)
{
    if (sounds_ == nullptr)
        return false;
    const auto& values = sounds_->values[static_cast<std::size_t>(facet)];
    const auto& ranks = sounds_->ranks[static_cast<std::size_t>(facet)];
    const auto& counts = soundResult_.counts[static_cast<std::size_t>(facet)];
    auto& selection = soundQuery_.selected[static_cast<std::size_t>(facet)];
    selection.resize(values.size(), 0);
    std::vector<int> ids;
    for (std::size_t id = 0; id < values.size(); ++id)
        // What the other filters leave out is not listed (what is chosen stays).
        if (selection[id] != 0 || (id < counts.size() && counts[id] > 0))
            ids.push_back(static_cast<int>(id));
    std::sort(ids.begin(), ids.end(), [&ranks](const int a, const int b) { return ranks[static_cast<std::size_t>(a)] < ranks[static_cast<std::size_t>(b)]; });
    // By their labels: two values may share one (a folder, a bank).
    std::vector<std::pair<Text, int>> listed;
    std::set<Text> chosen;
    std::map<Text, std::vector<int>> byLabel;
    for (const auto id : ids) {
        const auto& label = values[static_cast<std::size_t>(id)].label;
        const auto count = id < static_cast<int>(counts.size()) ? counts[static_cast<std::size_t>(id)] : 0;
        auto& same = byLabel[label];
        if (same.empty())
            listed.emplace_back(label, count);
        else
            for (auto& entry : listed)
                if (entry.first == label)
                    entry.second += count;
        same.push_back(id);
        if (selection[static_cast<std::size_t>(id)] != 0)
            chosen.insert(label);
    }
    if (!filterValues("##facet", listed, chosen))
        return false;
    for (const auto& [label, same] : byLabel)
        for (const auto id : same)
            selection[static_cast<std::size_t>(id)] = chosen.contains(label) ? 1 : 0;
    dirty_ = true;
    return true;
}

bool LibraryView::drawFilters(const bool inPopup)
{
    auto changed = false;
    const auto filter = [&](const char* label, const char* id, const int chosen, const std::function<bool()>& values) {
        const auto popup = std::string("##filter-") + id;
        if (inPopup) {
            const auto title = std::string(label) + (chosen > 0 ? " (" + std::to_string(chosen) + ")" : "") + popup;
            if (ImGui::BeginMenu(title.c_str())) {
                changed = values() || changed;
                ImGui::EndMenu();
            }
            return;
        }
        // One that would run past the edge goes with the others under "Filters".
        if (chip(label, chosen, id))
            ImGui::OpenPopup(popup.c_str());
        const auto min = ImGui::GetItemRectMin();
        const auto max = ImGui::GetItemRectMax();
        ImGui::SetNextWindowPos(ImVec2(min.x, max.y + dp(2.0f)), ImGuiCond_Appearing);
        if (ImGui::BeginPopup(popup.c_str())) {
            changed = values() || changed;
            ImGui::EndPopup();
        }
        ImGui::SameLine(0.0f, dp(6.0f));
    };
    // Room for the chips, beside the count and the menu.
    if (!inPopup && showsSounds() && ImGui::GetContentRegionAvail().x < dp(640.0f)) {
        const auto active = activeFilters();
        if (chip(L("Filtres", "Filters"), active, "filters"))
            ImGui::OpenPopup("##allFilters");
        ImGui::SetNextWindowPos(ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y + dp(2.0f)), ImGuiCond_Appearing);
        if (ImGui::BeginPopup("##allFilters")) {
            changed = drawFilters(true);
            ImGui::EndPopup();
        }
        ImGui::SameLine(0.0f, dp(6.0f));
        return changed;
    }
    if (showsSounds()) {
        for (const auto facet : soundChips) {
            if (facet == SampleCatalog::source && where_.section == Where::Section::folder)
                continue;
            auto chosen = 0;
            for (const auto value : soundQuery_.selected[static_cast<std::size_t>(facet)])
                chosen += value != 0 ? 1 : 0;
            static constexpr std::array<const char*, SampleCatalog::facetCount> ids { "category", "group", "source", "type", "key", "tempo", "length" };
            filter(facetTitle(facet), ids[static_cast<std::size_t>(facet)], chosen, [this, facet] { return soundFacetValues(facet); });
        }
    } else if (where_.section == Where::Section::kind) {
        if (itemResult_.origins.size() > 1 || !origins_.empty())
            filter(L("Origine", "Origin"), "origin", static_cast<int>(origins_.size()),
                   [this] { return filterValues("##origins", itemResult_.origins, origins_); });
        if (where_.kind == Kind::preset && (itemResult_.devices.size() > 1 || !devices_.empty()))
            filter(L("Appareil", "Device"), "device", static_cast<int>(devices_.size()),
                   [this] { return filterValues("##devices", itemResult_.devices, devices_); });
    }
    if (changed)
        dirty_ = true;
    return changed;
}

void LibraryView::placeMenu(const std::optional<Kind> kind, const std::optional<TrackRef>& track)
{
    auto& library = studio_.samples();
    const auto any = !kind;
    if (any || *kind == Kind::sound) {
        if (ImGui::MenuItem(L("Ajouter un dossier de sons…", "Add a folder of sounds…")))
            addFolder();
        if (ImGui::MenuItem(L("Analyser à nouveau les dossiers", "Scan the folders again")))
            library.rescan(false);
        auto banks = library.includeBanks();
        if (ImGui::MenuItem(L("Montrer aussi les sons des banques", "Show the banks' sounds too"), nullptr, &banks))
            library.setIncludeBanks(banks);
        if (ImGui::MenuItem(L("Recherche par le sens : modèles, index…", "Search by meaning: models, index…")))
            state_.showSemantic = true;
    }
    if (any || *kind == Kind::instrument) {
        if (any)
            ImGui::Separator();
        if (ImGui::MenuItem(L("Ouvrir un SFZ sur une nouvelle piste…", "Open an SFZ on a new track…"))) {
            chooser_ = std::make_unique<cydaw::base::FileDialog>(L("Un instrument SFZ ou une carte .cysampler", "An SFZ instrument or a .cysampler map"),
                                                                File {}, "*.sfz;*.cysampler");
            chooser_->launchAsync(cydaw::base::FileDialogFlags::openMode | cydaw::base::FileDialogFlags::canSelectFiles,
                                  [this](const cydaw::base::FileDialog& chooser) {
                                      if (chooser.getResult() == File())
                                          return;
                                      Text error;
                                      if (const auto made = studio_.loadSamplerFile(chooser.getResult(), std::nullopt, error))
                                          state_.selectTrack(*made);
                                      else
                                          hub_.actions.report(error, true);
                                  });
        }
        if (ImGui::MenuItem(L("Nouveau sampler depuis des sons…", "New sampler from sounds…"))) {
            chooser_ = std::make_unique<cydaw::base::FileDialog>(L("Les échantillons du sampler", "The sampler's samples"), File {},
                                                                "*.wav;*.aif;*.aiff;*.flac;*.ogg;*.mp3;*.m4a;*.aac;*.wma");
            chooser_->launchAsync(cydaw::base::FileDialogFlags::openMode | cydaw::base::FileDialogFlags::canSelectFiles
                                      | cydaw::base::FileDialogFlags::canSelectMultipleItems,
                                  [this](const cydaw::base::FileDialog& chooser) {
                                      if (chooser.getResults().isEmpty())
                                          return;
                                      Text error;
                                      if (const auto made = studio_.newSamplerTrack(chooser.getResults(), error))
                                          state_.selectTrack(*made);
                                      else
                                          hub_.actions.report(error, true);
                                  });
        }
    }
    if (any || *kind == Kind::instrument || *kind == Kind::effect) {
        if (ImGui::MenuItem(L("Atelier de périphériques", "Device workshop")))
            state_.bringToFront = Panel::workshop;
        if (ImGui::MenuItem(L("Éditeur JSFX", "JSFX editor")))
            state_.showJsfx = true;
        ImGui::Separator();
        const auto audio = track && !track->midi && !track->master;
        if (ImGui::MenuItem(L("Ouvrir un plug-in depuis un fichier…", "Open a plug-in from a file…"), nullptr, false,
                            track && (audio || (track->midi && track->pad < 0)))) {
            chooser_ = std::make_unique<cydaw::base::FileDialog>(L("Choisir un plug-in", "Choose a plug-in"),
                                                                File("C:\\Program Files\\Common Files\\VST3"),
                                                                "*.vst3;*.clap;*.lv2;*.jsfx;*.cyplugin");
            chooser_->launchAsync(cydaw::base::FileDialogFlags::openMode | cydaw::base::FileDialogFlags::canSelectFiles
                                      | cydaw::base::FileDialogFlags::canSelectDirectories,
                                  [this, onto = *track](const cydaw::base::FileDialog& chooser) {
                                      const auto file = chooser.getResult();
                                      if (file == File {} || !studio_.isValid(onto))
                                          return;
                                      const auto added = onto.midi ? studio_.engine().setMidiTrackPlugin(onto.midiId, file)
                                                                   : studio_.engine().setTrackPlugin(onto.audioIndex, file);
                                      hub_.actions.report(added.wasOk() ? file.getFileNameWithoutExtension() : added.getErrorMessage(), added.failed());
                                      studio_.markDirty();
                                  });
        }
        if (ImGui::BeginMenu(L("Dossiers de plug-ins", "Plug-in folders"))) {
            ImGui::TextDisabled("%s", L("Les dossiers standard VST3, CLAP, LV2 et JSFX, et ceux-ci :",
                                        "The standard VST3, CLAP, LV2 and JSFX folders, and these:"));
            auto folders = hub_.catalog.pluginFolders();
            for (auto index = 0; index < folders.size(); ++index) {
                ImGui::PushID(index);
                if (ui::iconButton(icon::close, L("Retirer ce dossier", "Remove this folder"), false, 0, ImVec2(dp(20.0f), dp(20.0f)))) {
                    folders.remove(index);
                    hub_.catalog.setPluginFolders(folders);
                    ImGui::PopID();
                    break;
                }
                ImGui::SameLine();
                ImGui::TextUnformatted(folders[index].toRawUTF8());
                ImGui::PopID();
            }
            ImGui::Separator();
            if (ImGui::MenuItem(L("Ajouter un dossier…", "Add a folder…"))) {
                chooser_ = std::make_unique<cydaw::base::FileDialog>(L("Un dossier de plug-ins", "A plug-in folder"), File {});
                chooser_->launchAsync(cydaw::base::FileDialogFlags::openMode | cydaw::base::FileDialogFlags::canSelectDirectories,
                                      [this](const cydaw::base::FileDialog& chooser) {
                                          const auto folder = chooser.getResult();
                                          if (!folder.isDirectory())
                                              return;
                                          auto list = hub_.catalog.pluginFolders();
                                          list.addIfNotAlreadyThere(folder.getFullPathName());
                                          hub_.catalog.setPluginFolders(list);
                                      });
            }
            if (ImGui::MenuItem(hub_.catalog.plugins().scanning() ? L("Recherche en cours…", "Looking…") : L("Chercher à nouveau", "Look again"), nullptr,
                                false, !hub_.catalog.plugins().scanning()))
                hub_.catalog.setPluginFolders(folders);
            ImGui::EndMenu();
        }
    }
    if (kind && *kind == Kind::model && ImGui::MenuItem(L("Ouvrir le dossier de mes modèles", "Open my models' folder"))) {
        (void) Studio::soundModelFolder().createDirectory();
        (void) Studio::soundModelFolder().startAsProcess();
    }
    if (kind && *kind == Kind::bank) {
        if (ImGui::MenuItem(L("Ouvrir le dossier des banques", "Open the banks' folder"))) {
            (void) app::banksFolder().createDirectory();
            (void) app::banksFolder().startAsProcess();
        }
        if (ImGui::MenuItem(L("Changer d'emplacement…", "Change the location…")))
            state_.openLocations = true;
        if (ImGui::MenuItem(L("Recompter les fichiers", "Count the files again"))) {
            studio_.banks().loadRegistry();
            studio_.banks().forgetDisk();
        }
    }
    if (!kind || *kind == Kind::preset || *kind == Kind::effect || *kind == Kind::instrument) {
        ImGui::Separator();
        if (ImGui::MenuItem(L("Relire les dossiers", "Read the folders again")))
            hub_.catalog.refresh();
    }
}

// ---- Drawing: the list -------------------------------------------------------------------------------------

Text LibraryView::stateText(const Item& item)
{
    if (item.kind == Kind::project)
        return {};
    if (item.kind == Kind::bank && item.branch == "partial")
        return Text::fromUTF8("\xe2\x86\x93 ") + ui::sizeText(item.missingBytes) + Ls(" manquants", " missing");
    if (!item.missing)
        return {};
    return item.generated ? Ls("à fabriquer", "to be made") : Text::fromUTF8("\xe2\x86\x93 ") + ui::sizeText(item.missingBytes);
}

bool LibraryView::star(const bool on)
{
    const auto& p = theme::palette();
    ImGui::PushStyleColor(ImGuiCol_Text, on ? p.accent : p.textFaint);
    ImGui::TextUnformatted(on ? icon::starFill : icon::star);
    ImGui::PopStyleColor();
    return ImGui::IsItemClicked();
}

void LibraryView::clicked(const Row& row, const bool twice)
{
    const auto id = idOf(row);
    const auto again = selected_ == id;
    selected_ = id;
    selectedRow_ = static_cast<int>(&row - rows_.data());
    if (twice) {
        (void) loadSelected();
        return;
    }
    if (!hub_.listenOnClick)
        return;
    // Pressed again while it plays: it stops.
    const auto sounding = row.type == Row::sound ? studio_.engine().isSamplePreviewing() : hub_.audition.state() == LibraryAudition::State::playing;
    if (again && sounding)
        stopListening();
    else if (row.type == Row::sound || LibraryAudition::audible(items_->items[static_cast<std::size_t>(row.index)]))
        listen();
    else
        stopListening();
}

void LibraryView::walk(const Shape shape, const bool inWindow)
{
    // From the search too: its field has no use for the arrows.
    if (!inWindow || (ImGui::GetIO().WantTextInput && !searchActive_) || rows_.empty())
        return;
    auto moved = 0;
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true))
        moved = 1;
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true))
        moved = -1;
    if (ImGui::IsKeyPressed(ImGuiKey_PageDown, true))
        moved = 20;
    if (ImGui::IsKeyPressed(ImGuiKey_PageUp, true))
        moved = -20;
    if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) && !selected_.empty() && !ImGui::GetIO().WantTextInput) {
        (void) loadSelected();
        return;
    }
    if (moved == 0)
        return;
    const auto last = static_cast<int>(rows_.size()) - 1;
    auto row = selectedRow_ < 0 ? (moved > 0 ? 0 : last) : std::clamp(selectedRow_ + moved, 0, last);
    const auto step = moved > 0 ? 1 : -1;
    while (row >= 0 && row <= last && rows_[static_cast<std::size_t>(row)].type == Row::heading)
        row += step;
    if (row < 0 || row > last)
        return;
    walked_ = searchActive_;
    selectedRow_ = row;
    selected_ = idOf(rows_[static_cast<std::size_t>(row)]);
    scrollTo_[static_cast<int>(shape)] = true;
    if (hub_.listenOnClick)
        // Once the arrows rest: each one passed is not put together.
        listenAt_ = ImGui::GetTime() + (isSound(selected_) ? 0.02 : 0.14);
}

void LibraryView::drawCell(const Row& row, const int column, const float width)
{
    const auto& p = theme::palette();
    const auto at = ImGui::GetCursorScreenPos();
    const auto dim = [at, width](const ImU32 colour, const Text& text) {
        if (text.isNotEmpty())
            ui::clippedText(ImGui::GetWindowDrawList(), at, std::max(1.0f, width), colour, text.toRawUTF8());
    };
    if (row.type == Row::sound) {
        const auto& sound = sounds_->items[static_cast<std::size_t>(row.index)];
        switch (column) {
        case cShape: {
            const auto* record = studio_.samples().find(sound.path);
            const auto min = ImGui::GetCursorScreenPos();
            if (record != nullptr)
                drawShape(ImGui::GetWindowDrawList(), record->overview, min, ImVec2(min.x + width, min.y + ImGui::GetTextLineHeight()), p.audio);
            break;
        }
        case cKind: dim(p.textDim, library::kindTitle(Kind::sound)); break;
        case cCategory:
            dim(sound.aiCategory ? p.accent : p.textDim, sound.categoryText);
            if (sound.aiCategory && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(at, ImVec2(at.x + width, at.y + ImGui::GetTextLineHeight())))
                ImGui::SetTooltip("%s", L("Catégorie trouvée par l'IA (clic droit pour la changer)", "Category found by the AI (right click to change it)"));
            break;
        case cGroup: dim(p.textDim, sound.groupText); break;
        case cOrigin: dim(p.textDim, sound.sourceText); break;
        case cType: dim(p.textFaint, sound.typeText); break;
        case cLength: dim(p.textFaint, sound.lengthText); break;
        case cTempo: dim(p.textDim, sound.bpmText); break;
        case cKey: dim(p.textDim, sound.keyText); break;
        case cChannels: dim(p.textFaint, sound.channels == 1 ? "mono" : sound.channels == 2 ? "stereo" : ""); break;
        case cRate: dim(p.textFaint, sound.rateText); break;
        case cState: dim(p.textFaint, sound.lengthText); break;
        case cScore: {
            const auto place = static_cast<std::size_t>(&row - rows_.data());
            if (place < soundResult_.scores.size())
                ImGui::TextColored(theme::vec(p.textDim), "%.0f", soundResult_.scores[place]);
            break;
        }
        default: break;
        }
        return;
    }
    const auto& item = items_->items[static_cast<std::size_t>(row.index)];
    switch (column) {
    case cKind: dim(p.textDim, library::kindTitle(item.kind)); break;
    case cCategory: dim(p.textDim, item.branchText); break;
    case cDevice: dim(p.textDim, item.device); break;
    case cOrigin: dim(p.textDim, item.origin); break;
    case cRange: dim(p.textFaint, item.range); break;
    case cState: dim(p.warn, stateText(item)); break;
    default: break;
    }
}

void LibraryView::rowMenu(const Row& row)
{
    if (row.type == Row::sound)
        soundMenu(sounds_->items[static_cast<std::size_t>(row.index)].path);
    else
        actionMenu(items_->items[static_cast<std::size_t>(row.index)]);
}

void LibraryView::drawList(const Shape shape, const ImVec2 size)
{
    const auto& p = theme::palette();
    const auto large = shape == Shape::large;
    auto& scroll = scrollTo_[static_cast<int>(shape)];
    const auto top = ImGui::GetCursorScreenPos();
    // Nothing: why, and the way out.
    if (rows_.empty()) {
        ImGui::BeginChild("##empty", size);
        const auto narrowed = search_[0] != 0 || activeFilters() > 0 || installedOnly_;
        ImGui::Dummy(ImVec2(1.0f, dp(24.0f)));
        ImGui::PushTextWrapPos(0.0f);
        if (reading()) {
            // Its end wakes the frame: nothing here keeps it awake.
            ImGui::TextColored(theme::vec(p.textDim), "%s", L("Lecture de la bibliothèque…", "Reading the library…"));
        } else if (meaning_ && meaningAsked_.isEmpty() && similarTo_.isEmpty()) {
            ImGui::TextColored(theme::vec(p.textDim), "%s", L("Décrivez un son dans la recherche.", "Describe a sound in the search."));
        } else if (narrowed) {
            ImGui::TextColored(theme::vec(p.textDim), "%s", L("Rien ne correspond.", "Nothing matches."));
            ImGui::Spacing();
            if (ImGui::Button(L("Effacer la recherche et les filtres", "Clear the search and the filters"))) {
                setText({}, false);
                clearFilters();
                setInstalledOnly(false);
            }
            if (search_[0] != 0 && where_.section != Where::Section::all && ImGui::Button(L("Chercher dans toute la bibliothèque", "Search the whole library")))
                go({});
        } else if (where_.section == Where::Section::favourites) {
            ImGui::TextColored(theme::vec(p.textDim), "%s", L("Aucun favori : pressez l'étoile au début d'une ligne.", "No favourite yet: press the star at the start of a row."));
        } else if (where_.section == Where::Section::recent) {
            ImGui::TextColored(theme::vec(p.textDim), "%s", L("Ce que vous chargerez s'affichera ici.", "What you load will show here."));
        } else if (showsSounds()) {
            ImGui::TextColored(theme::vec(p.textDim), "%s",
                               L("Aucun son : ajoutez un dossier, ou installez une banque.", "No sound: add a folder, or install a bank."));
            if (ImGui::Button(L("Ajouter un dossier…", "Add a folder…")))
                addFolder();
            if (ImGui::Button(L("Voir les banques", "See the banks"))) {
                Where where;
                where.section = Where::Section::kind;
                where.kind = Kind::bank;
                go(where);
            }
        } else if (where_.branch == "plugins") {
            ImGui::TextColored(theme::vec(p.textDim), "%s",
                               hub_.catalog.plugins().scanning()
                                   ? L("Recherche des plug-ins…", "Looking for plug-ins…")
                                   : L("Aucun plug-in trouvé. Leurs dossiers se règlent dans le menu à droite du nombre d'éléments.",
                                       "No plug-in found. Their folders are set in the menu beside the number of elements."));
        } else {
            ImGui::TextColored(theme::vec(p.textDim), "%s", L("Rien ici pour l'instant.", "Nothing here yet."));
        }
        ImGui::PopTextWrapPos();
        ImGui::EndChild();
        return;
    }

    // ---- The columns of the place
    struct Setup {
        int column;
        const char* title;
        float width; // 0: takes what is left
        ImGuiTableColumnFlags flags;
    };
    std::vector<Setup> columns;
    const char* table = "##libraryNarrow";
    const auto mixed = where_.section != Where::Section::kind && where_.section != Where::Section::folder;
    const auto ranked = meaning_ && showsSounds();
    constexpr ImGuiTableColumnFlags hidden = ImGuiTableColumnFlags_DefaultHide;
    constexpr ImGuiTableColumnFlags unsorted = ImGuiTableColumnFlags_NoSort;
    columns.push_back({ cStar, "##star", 20.0f, unsorted | ImGuiTableColumnFlags_NoHide | ImGuiTableColumnFlags_NoResize });
    columns.push_back({ cName, L("Nom", "Name"), 0.0f, ImGuiTableColumnFlags_NoHide });
    if (!large) {
        columns.push_back({ cState, "", 96.0f, unsorted });
    } else if (showsSounds()) {
        table = "##librarySounds";
        columns.push_back({ cShape, L("Forme", "Shape"), 84.0f, unsorted });
        columns.push_back({ cCategory, L("Catégorie", "Category"), 104.0f, 0 });
        columns.push_back({ cGroup, L("Instrument", "Instrument"), 150.0f, hidden });
        columns.push_back({ cOrigin, L("Origine", "Origin"), 140.0f, 0 });
        columns.push_back({ cType, L("Type", "Type"), 56.0f, hidden });
        columns.push_back({ cLength, L("Durée", "Length"), 56.0f, ImGuiTableColumnFlags_PreferSortDescending });
        columns.push_back({ cTempo, L("Tempo", "Tempo"), 48.0f, 0 });
        columns.push_back({ cKey, L("Tonalité", "Key"), 54.0f, 0 });
        columns.push_back({ cChannels, L("Canaux", "Channels"), 54.0f, hidden });
        columns.push_back({ cRate, "kHz", 44.0f, hidden });
        columns.push_back({ cScore, L("Score", "Score"), 44.0f, ImGuiTableColumnFlags_PreferSortDescending });
    } else if (mixed) {
        table = "##libraryMixed";
        if (where_.section == Where::Section::recent)
            columns.push_back({ cKind, L("Sorte", "Kind"), 130.0f, unsorted });
        columns.push_back({ cCategory, L("Catégorie", "Category"), 150.0f, unsorted });
        columns.push_back({ cOrigin, L("Origine", "Origin"), 150.0f, unsorted });
        columns.push_back({ cState, L("Durée, état", "Length, state"), 96.0f, unsorted });
    } else if (where_.kind == Kind::preset) {
        table = "##libraryPresets";
        columns.push_back({ cDevice, L("Appareil", "Device"), 130.0f, 0 });
        columns.push_back({ cCategory, L("Catégorie", "Category"), 160.0f, 0 });
        columns.push_back({ cOrigin, L("Origine", "Origin"), 90.0f, 0 });
    } else {
        table = where_.kind == Kind::instrument || where_.kind == Kind::model ? "##libraryInstruments" : "##libraryItems";
        columns.push_back({ cCategory, L("Catégorie", "Category"), 150.0f, 0 });
        columns.push_back({ cOrigin, L("Origine", "Origin"), 150.0f, 0 });
        if (where_.kind == Kind::instrument || where_.kind == Kind::model)
            columns.push_back({ cRange, L("Étendue", "Range"), 72.0f, unsorted });
        // Only when something of the list is still to be fetched.
        const auto missing = std::any_of(rows_.begin(), rows_.end(), [this](const Row& row) {
            return row.type == Row::item && items_->items[static_cast<std::size_t>(row.index)].missing;
        });
        if (where_.kind != Kind::project)
            columns.push_back({ cState, L("État", "State"), 90.0f, missing ? 0 : ImGuiTableColumnFlags_Disabled });
    }

    // In a narrow window the names keep their room: what is said elsewhere
    // (the tree, the pane) gives way, the least useful first.
    if (large) {
        auto room = (size.x > 0.0f ? size.x : ImGui::GetContentRegionAvail().x) - dp(20.0f);
        for (const auto& column : columns)
            if ((column.flags & (ImGuiTableColumnFlags_DefaultHide | ImGuiTableColumnFlags_Disabled)) == 0 && column.width > 0.0f && (column.column != cScore || ranked))
                room -= dp(column.width + 10.0f);
        const auto givesWay = where_.kind == Kind::preset && !showsSounds() && !mixed ? std::array { cOrigin, cCategory, cKey, cTempo }
                              : showsSounds()                                          ? std::array { cCategory, cKey, cTempo, cOrigin }
                                                                                       : std::array { cRange, cCategory, cOrigin, cKey };
        for (const auto which : givesWay)
            for (auto& column : columns)
                if (room < dp(150.0f) && column.column == which && (column.flags & hidden) == 0) {
                    column.flags |= ImGuiTableColumnFlags_Disabled;
                    room += dp(column.width + 10.0f);
                }
    }

    auto flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoSavedSettings;
    if (large) {
        flags &= ~ImGuiTableFlags_NoSavedSettings;
        flags |= ImGuiTableFlags_Resizable | ImGuiTableFlags_Hideable | ImGuiTableFlags_Reorderable;
        if (!mixed)
            flags |= ImGuiTableFlags_Sortable | ImGuiTableFlags_SortTristate;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(dp(5.0f), dp(3.5f)));
    const auto inWindow = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (large || inWindow)
        walk(shape, inWindow);
    if (ImGui::BeginTable(table, static_cast<int>(columns.size()), flags, size)) {
        ImGui::TableSetupScrollFreeze(0, large ? 1 : 0);
        auto scoreColumn = -1;
        for (std::size_t index = 0; index < columns.size(); ++index) {
            const auto& column = columns[index];
            ImGui::TableSetupColumn(column.title, column.flags | (column.width > 0.0f ? ImGuiTableColumnFlags_WidthFixed : ImGuiTableColumnFlags_WidthStretch),
                                    column.width > 0.0f ? dp(column.width) : 1.0f, static_cast<ImGuiID>(column.column));
            if (column.column == cScore)
                scoreColumn = static_cast<int>(index);
        }
        if (scoreColumn >= 0)
            ImGui::TableSetColumnEnabled(scoreColumn, ranked);
        if (large) {
            static constexpr std::array<std::pair<int, int>, 11> soundColumns { {
                { cName, SampleCatalog::colName }, { cCategory, SampleCatalog::colCategory }, { cGroup, SampleCatalog::colGroup },
                { cOrigin, SampleCatalog::colSource }, { cType, SampleCatalog::colType }, { cLength, SampleCatalog::colLength },
                { cTempo, SampleCatalog::colBpm }, { cKey, SampleCatalog::colKey }, { cChannels, SampleCatalog::colChannels },
                { cRate, SampleCatalog::colRate }, { cScore, SampleCatalog::colScore } } };
            // An order asked from outside: the header shows it, once the table
            // has read its own settings (its first frame).
            if (sortToTable_ && showsSounds() && tableFrames_ > 1) {
                sortToTable_ = false;
                for (std::size_t index = 0; index < columns.size(); ++index)
                    for (const auto& [mine, theirs] : soundColumns)
                        if (columns[index].column == mine && theirs == soundQuery_.sortColumn)
                            ImGui::TableSetColumnSortDirection(static_cast<int>(index),
                                                               soundQuery_.ascending ? ImGuiSortDirection_Ascending : ImGuiSortDirection_Descending, false);
            }
            if (showsSounds())
                ++tableFrames_;
            ImGui::TableHeadersRow();
            if (auto* specs = ImGui::TableGetSortSpecs(); specs != nullptr && specs->SpecsDirty && !(sortToTable_ && showsSounds())) {
                specs->SpecsDirty = false;
                const auto column = specs->SpecsCount > 0 ? static_cast<int>(specs->Specs[0].ColumnUserID) : -1;
                const auto ascending = specs->SpecsCount == 0 || specs->Specs[0].SortDirection != ImGuiSortDirection_Descending;
                if (showsSounds()) {
                    soundQuery_.sortColumn = ranked ? SampleCatalog::colScore : SampleCatalog::colName;
                    soundQuery_.ascending = column < 0 ? !ranked : ascending;
                    for (const auto& [mine, theirs] : soundColumns)
                        if (mine == column)
                            soundQuery_.sortColumn = theirs;
                } else {
                    using Sort = LibraryCatalog::Sort;
                    itemSort_ = column == cName ? Sort::name
                                : column == cCategory ? Sort::branch
                                : column == cDevice ? Sort::device
                                : column == cOrigin ? Sort::origin
                                : column == cState ? Sort::state
                                                   : Sort::relevance;
                    itemAscending_ = ascending;
                }
                dirty_ = true;
            }
        }
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(rows_.size()));
        if (scroll && selectedRow_ >= 0)
            clipper.IncludeItemByIndex(selectedRow_);
        else if (scroll)
            ImGui::SetScrollY(0.0f);
        std::optional<Where> next;
        while (clipper.Step())
            for (auto place = clipper.DisplayStart; place < clipper.DisplayEnd; ++place) {
                const auto& row = rows_[static_cast<std::size_t>(place)];
                ImGui::PushID(place);
                ImGui::TableNextRow();
                if (row.type == Row::heading) {
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, p.bg1);
                    ImGui::TableSetColumnIndex(1);
                    const auto more = number(row.count);
                    const auto label = library::kindTitle(row.kind) + "##heading";
                    ImGui::PushFont(theme::boldFont(), 0.0f);
                    if (ImGui::Selectable(label.toRawUTF8(), false, ImGuiSelectableFlags_SpanAllColumns)) {
                        Where where;
                        where.section = Where::Section::kind;
                        where.kind = row.kind;
                        if (where_.section == Where::Section::all)
                            next = where;
                    }
                    ui::recordSpot(std::string("library-heading:") + library::kindKey(row.kind));
                    ImGui::PopFont();
                    if (where_.section == Where::Section::all)
                        ui::tooltip(L("Tout voir", "See all of them"));
                    ImGui::SameLine(0.0f, dp(8.0f));
                    ImGui::TextColored(theme::vec(p.textFaint), "%s", more.c_str());
                    if (where_.section == Where::Section::all && large) {
                        ImGui::SameLine(0.0f, dp(10.0f));
                        ImGui::TextColored(theme::vec(p.accent), "%s", L("tout voir", "see all"));
                    }
                    ImGui::PopID();
                    continue;
                }
                const auto id = idOf(row);
                const auto sound = row.type == Row::sound;
                const auto* item = sound ? nullptr : &items_->items[static_cast<std::size_t>(row.index)];
                const auto* record = sound ? studio_.samples().find(sounds_->items[static_cast<std::size_t>(row.index)].path) : nullptr;
                const auto favourite = sound ? record != nullptr && record->favourite : hub_.catalog.favourite(id);
                const auto& name = sound ? sounds_->items[static_cast<std::size_t>(row.index)].label : item->name;
                const auto chosen = id == selected_;
                ImGui::TableSetColumnIndex(0);
                if (star(favourite))
                    hub_.catalog.setFavourite(id, !favourite);
                ImGui::TableSetColumnIndex(1);
                if (chosen && scroll) {
                    ImGui::SetScrollHereY(0.5f);
                    scroll = false;
                }
                const auto glyphAt = ImGui::GetCursorScreenPos();
                const auto cell = ImGui::GetContentRegionAvail().x;
                if (ImGui::Selectable("##row", chosen,
                                      ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap | ImGuiSelectableFlags_AllowDoubleClick))
                    clicked(row, ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left));
                ui::recordSpot("library-row:" + id);
                const auto carries = sound || (item->kind != Kind::bank && item->kind != Kind::project);
                if (carries && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                    const auto carried = sound ? id.substr(6) : id;
                    ImGui::SetDragDropPayload(sound ? kFilePayload : kLibraryPayload, carried.c_str(), carried.size() + 1);
                    ImGui::TextUnformatted(name.toRawUTF8());
                    ImGui::TextDisabled("%s", sound              ? L("Sur une piste, un pad, un sampler, ou dans le vide", "On a track, a pad, a sampler, or empty space")
                                              : item->instrument ? L("Sur une piste instrument, un pad, ou dans le vide",
                                                                     "On an instrument track, a pad, or empty space")
                                                                 : L("Sur une piste, ou entre ses périphériques", "On a track, or between its devices"));
                    ImGui::EndDragDropSource();
                }
                if (ImGui::BeginPopupContextItem("##rowMenu")) {
                    if (selected_ != id) {
                        selected_ = id;
                        selectedRow_ = place;
                    }
                    rowMenu(row);
                    ImGui::EndPopup();
                }
                if (!large && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
                    const auto text = sound ? sounds_->items[static_cast<std::size_t>(row.index)].categoryText + Text::fromUTF8(dot)
                                                  + sounds_->items[static_cast<std::size_t>(row.index)].sourceText
                                            : item->branchText + Text::fromUTF8(dot) + item->origin;
                    ui::tooltip((name + "\n" + text).toRawUTF8());
                }
                // Its kind's sign, its name.
                auto* list = ImGui::GetWindowDrawList();
                ImGui::PushFont(nullptr, ui::currentFontBase() * 0.88f);
                list->AddText(ImVec2(glyphAt.x, glyphAt.y + dp(1.0f)), p.textFaint, library::kindIcon(row.kind));
                ImGui::PopFont();
                ui::clippedText(list, ImVec2(glyphAt.x + dp(21.0f), glyphAt.y), std::max(1.0f, cell - dp(21.0f)),
                                item != nullptr && item->missing ? p.textDim : p.text, name.toRawUTF8());
                for (std::size_t index = 2; index < columns.size(); ++index)
                    if (ImGui::TableSetColumnIndex(static_cast<int>(index))) {
                        if (!large) {
                            // One word more: a preset's device, a sound's length, what is missing.
                            const auto text = sound ? sounds_->items[static_cast<std::size_t>(row.index)].lengthText
                                              : item->missing ? stateText(*item)
                                              : item->kind == Kind::preset ? item->device
                                              : where_.branch.isEmpty() ? item->branchText
                                                                        : item->origin;
                            const auto at = ImGui::GetCursorScreenPos();
                            ImGui::PushFont(nullptr, ui::currentFontBase() * 0.86f);
                            ui::clippedText(list, ImVec2(at.x, at.y + dp(1.0f)), ImGui::GetContentRegionAvail().x,
                                            item != nullptr && item->missing ? p.warn : p.textFaint, text.toRawUTF8());
                            ImGui::PopFont();
                        } else {
                            drawCell(row, columns[index].column, ImGui::GetContentRegionAvail().x);
                        }
                    }
                ImGui::PopID();
            }
        scroll = false;
        ImGui::EndTable();
        if (next)
            go(*next);
    }
    ImGui::PopStyleVar();
    (void) top;
}

// ---- Drawing: the menus --------------------------------------------------------------------------------------

void LibraryView::actionMenu(const Item& item)
{
    const auto copy = item;
    const auto choices = hub_.actions.choices(copy);
    auto favourite = hub_.catalog.favourite(copy.id);
    if (LibraryAudition::audible(copy) && ImGui::MenuItem(L("Écouter", "Listen"))) {
        selected_ = copy.id;
        listen();
    }
    if (ImGui::MenuItem(L("Favori", "Favourite"), nullptr, &favourite))
        hub_.catalog.setFavourite(copy.id, favourite);
    ImGui::Separator();
    auto first = true;
    for (const auto& choice : choices) {
        if (choice.verb == Verb::showPresets || choice.verb == Verb::reveal || choice.verb == Verb::rename || choice.verb == Verb::remove)
            ImGui::Separator();
        if (ImGui::MenuItem(choice.label.toRawUTF8(), first ? L("double-clic", "double click") : nullptr, false, choice.refused.isEmpty()))
            run(copy, choice);
        if (choice.refused.isNotEmpty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", choice.refused.toRawUTF8());
        first = false;
    }
    if (copy.home.isNotEmpty() && ImGui::MenuItem(L("Page de l'auteur", "The author's page")))
        (void) cydaw::base::Url(copy.home).launchInDefaultBrowser();
}

void LibraryView::categoryMenu(const app::SampleRecord& record)
{
    auto& library = studio_.samples();
    const auto path = record.path;
    for (const auto& family : app::SampleLibrary::categoryFamilies())
        if (ImGui::BeginMenu(ui::french() ? family.french : family.english)) {
            for (const auto& category : app::SampleLibrary::categoryTaxonomy())
                if (Text(category.family) == family.key
                    && ImGui::MenuItem(ui::french() ? category.french : category.english, nullptr, record.category == category.key))
                    library.setCategory(path, category.key);
            ImGui::EndMenu();
        }
}

void LibraryView::soundMenu(const Text& given)
{
    const auto path = given;
    const auto id = soundPrefix + path.toStdString();
    const auto* record = studio_.samples().find(path);
    if (ImGui::MenuItem(L("Écouter", "Listen"))) {
        selected_ = id;
        listen();
    }
    auto favourite = record != nullptr && record->favourite;
    if (ImGui::MenuItem(L("Favori", "Favourite"), nullptr, &favourite))
        hub_.catalog.setFavourite(id, favourite);
    if (record != nullptr && ImGui::BeginMenu(L("Ranger dans", "File under"))) {
        categoryMenu(*record);
        ImGui::EndMenu();
    }
    ImGui::Separator();
    auto first = true;
    for (const auto& choice : hub_.actions.soundChoices(path)) {
        if (choice.verb == Verb::similar || choice.verb == Verb::reveal)
            ImGui::Separator();
        if (ImGui::MenuItem(choice.label.toRawUTF8(), first ? L("double-clic", "double click") : nullptr, false, choice.refused.isEmpty()))
            runSound(path, choice);
        if (choice.refused.isNotEmpty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", choice.refused.toRawUTF8());
        first = false;
    }
}

// ---- Drawing: the chosen one -----------------------------------------------------------------------------------

namespace {

void factLine(const char* label, const Text& value, const Text& link = {})
{
    if (value.isEmpty())
        return;
    const auto& p = theme::palette();
    ImGui::TextColored(theme::vec(p.textFaint), "%s", label);
    ImGui::SameLine(dp(84.0f));
    ImGui::PushTextWrapPos(0.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, theme::vec(link.isEmpty() ? p.text : p.accent));
    ImGui::TextUnformatted(value.toRawUTF8());
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
    if (link.isNotEmpty()) {
        if (ImGui::IsItemHovered()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ui::tooltip(link.toRawUTF8());
        }
        if (ImGui::IsItemClicked())
            (void) cydaw::base::Url(link).launchInDefaultBrowser();
    }
}

} // namespace

void LibraryView::drawListening(const Item* item, const SampleCatalog::Item* sound, const float height)
{
    const auto& p = theme::palette();
    auto& engine = studio_.engine();
    auto* list = ImGui::GetWindowDrawList();
    const auto origin = ImGui::GetCursorScreenPos();
    const ImVec2 size(ImGui::GetContentRegionAvail().x, height);
    list->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), p.bg0, dp(4.0f));
    const ImVec2 min(origin.x + dp(4.0f), origin.y + dp(4.0f));
    const ImVec2 max(origin.x + size.x - dp(4.0f), origin.y + size.y - dp(4.0f));
    ImGui::InvisibleButton("##shape", size);
    ui::recordSpot("library:shape");
    if (sound != nullptr) {
        const auto* record = studio_.samples().find(sound->path);
        const auto playing = engine.isSamplePreviewing() && record != nullptr && record->length > 0.0;
        if (record != nullptr)
            drawShape(list, record->overview, min, max, p.audio,
                      playing ? static_cast<float>(engine.samplePreviewPositionSeconds() / record->length) : -1.0f);
        // A click plays from there.
        if (ImGui::IsItemClicked() && record != nullptr && record->length > 0.0) {
            const auto from = (ImGui::GetIO().MousePos.x - origin.x) / size.x * record->length;
            hub_.audition.stop();
            hub_.audition.setLastSound(sound->path);
            (void) studio_.auditionSample(sound->path, std::max(0.0, from), state_.auditionAtTempo);
        }
        if (ImGui::BeginDragDropSource()) {
            const auto path = sound->path.toStdString();
            ImGui::SetDragDropPayload(kFilePayload, path.c_str(), path.size() + 1);
            ImGui::TextUnformatted(sound->label.toRawUTF8());
            ImGui::EndDragDropSource();
        }
        if (playing)
            host_.wake(2);
        return;
    }
    if (item == nullptr)
        return;
    const auto mine = hub_.audition.id() == item->id;
    const auto state = mine ? hub_.audition.state() : LibraryAudition::State::idle;
    const auto why = LibraryAudition::silence(*item);
    if (shapeOf_ == item->id && !shape_.empty())
        drawShape(list, shape_, min, max, p.midi, state == LibraryAudition::State::playing ? hub_.audition.progress() : 1.0f);
    const auto text = why.isNotEmpty() ? why
                      : state == LibraryAudition::State::failed  ? hub_.audition.error()
                      : state == LibraryAudition::State::loading ? Ls("Préparation…", "Getting ready…")
                      : shapeOf_ == item->id && !shape_.empty()  ? Text()
                                                                 : Ls("Cliquez pour écouter", "Click to listen");
    if (text.isNotEmpty()) {
        const auto wrap = size.x - dp(20.0f);
        const auto measured = ImGui::CalcTextSize(text.toRawUTF8(), nullptr, false, wrap);
        list->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
                      ImVec2(origin.x + (size.x - measured.x) * 0.5f, origin.y + std::max(dp(3.0f), (size.y - measured.y) * 0.5f)),
                      state == LibraryAudition::State::failed ? p.warn : p.textFaint, text.toRawUTF8(), nullptr, wrap);
    }
    if (ImGui::IsItemClicked() && why.isEmpty()) {
        if (state == LibraryAudition::State::playing)
            stopListening();
        else
            listen();
    }
}

void LibraryView::drawChoices(const std::vector<LibraryActions::Choice>& choices, const Item* item, const Text& sound)
{
    if (choices.empty())
        return;
    const auto act = [&](const LibraryActions::Choice& choice) {
        if (item != nullptr)
            run(*item, choice);
        else
            runSound(sound, choice);
    };
    // The main one, then the other ways to load; the rest is in the menu.
    auto drawn = 0;
    for (const auto& choice : choices) {
        const auto loads = choice.verb == Verb::load || choice.verb == Verb::open || choice.verb == Verb::model || choice.verb == Verb::sampler
                           || choice.verb == Verb::showPresets || choice.verb == Verb::showSounds || choice.verb == Verb::download
                           || choice.verb == Verb::remove;
        if (!loads || drawn >= 4)
            continue;
        ImGui::PushID(drawn);
        ImGui::BeginDisabled(choice.refused.isNotEmpty());
        const ImVec2 size(-1.0f, dp(drawn == 0 ? 30.0f : 25.0f));
        const auto pressed = drawn == 0 ? ui::primaryButton(choice.label.toRawUTF8(), size) : ImGui::Button(choice.label.toRawUTF8(), size);
        if (drawn == 0)
            ui::recordSpot("library:main");
        ImGui::EndDisabled();
        if (choice.refused.isNotEmpty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", choice.refused.toRawUTF8());
        ImGui::PopID();
        ++drawn;
        if (pressed) {
            act(choice);
            break;
        }
    }
    if (ImGui::Button(L("Plus…", "More…"), ImVec2(-1.0f, dp(23.0f))))
        ImGui::OpenPopup("##chosenMenu");
    if (ImGui::BeginPopup("##chosenMenu")) {
        if (item != nullptr)
            actionMenu(*item);
        else
            soundMenu(sound);
        ImGui::EndPopup();
    }
}

void LibraryView::drawDetails(const ImVec2 size)
{
    const auto& p = theme::palette();
    ImGui::BeginChild("##libraryDetails", size, ImGuiChildFlags_Borders);
    if (const auto* sound = soundOf(selected_)) {
        drawSoundDetails(*sound);
    } else if (const auto* item = itemOf(selected_)) {
        const auto copy = *item;
        drawItemDetails(copy);
    } else {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(theme::vec(p.textFaint), "%s",
                           L("Choisissez un élément : il s'écoute, et sa fiche s'affiche ici.\n\n"
                             "Double-clic ou Entrée : le charger.\n"
                             "Glisser : sur une piste, ses périphériques ou un pad.\n"
                             "Clic droit : tout ce qu'on peut en faire.\n"
                             "Flèches : passer au suivant.",
                             "Choose an element: it plays, and what it is shows here.\n\n"
                             "Double click or Enter: load it.\n"
                             "Drag: onto a track, its devices or a pad.\n"
                             "Right click: all that can be done with it.\n"
                             "Arrows: go to the next one."));
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();
}

void LibraryView::drawSoundDetails(const SampleCatalog::Item& given)
{
    const auto sound = given;
    const auto& p = theme::palette();
    auto& engine = studio_.engine();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::PushFont(theme::boldFont(), ui::currentFontBase() * 1.12f);
    ImGui::TextUnformatted(sound.label.toRawUTF8());
    ImGui::PopFont();
    ImGui::TextColored(theme::vec(p.textDim), "%s",
                       (library::kindTitle(Kind::sound) + Text::fromUTF8(dot) + (sound.categoryText.isNotEmpty() ? sound.categoryText : Ls("Sans catégorie", "Uncategorised")))
                           .toRawUTF8());
    ImGui::PopTextWrapPos();
    drawListening(nullptr, &sound, dp(84.0f));
    const auto playing = engine.isSamplePreviewing();
    if (ui::primaryButton(playing ? L("Arrêter", "Stop") : L("Écouter", "Listen"), ImVec2(dp(96.0f), 0.0f))) {
        if (playing)
            stopListening();
        else
            listen();
    }
    ui::recordSpot("library:listen");
    if (const auto from = studio_.auditionTempoOf(sound.path); from > 0.0) {
        ImGui::SameLine();
        ImGui::TextColored(theme::vec(p.accent), "%.0f \xe2\x86\x92 %.0f BPM", from, engine.tempo());
    }
    ImGui::Spacing();
    factLine(L("Rangé dans", "Filed under"), sound.categoryText.isNotEmpty() ? sound.categoryText : Ls("Sans catégorie", "Uncategorised"));
    if (const auto* record = studio_.samples().find(sound.path)) {
        ImGui::SameLine(0.0f, dp(6.0f));
        if (ImGui::SmallButton(L("Changer", "Change")))
            ImGui::OpenPopup("##fileUnder");
        if (ImGui::BeginPopup("##fileUnder")) {
            categoryMenu(*record);
            ImGui::EndPopup();
        }
    }
    factLine(L("Origine", "Origin"), sound.sourceText);
    if (sound.groupText != sound.sourceText)
        factLine(L("Instrument", "Instrument"), sound.groupText);
    // A bank's sound: its licence.
    if (const auto index = sounds_->find(sound.path); index >= 0) {
        const auto& values = sounds_->values[SampleCatalog::source];
        const auto value = static_cast<std::size_t>(sounds_->items[static_cast<std::size_t>(index)].facets[SampleCatalog::source]);
        if (value < values.size() && values[value].key.startsWith("bank:"))
            if (const auto* bank = studio_.banks().find(values[value].key.substring(5))) {
                factLine(L("Auteur", "Author"), bank->author, bank->homepage);
                factLine(L("Licence", "Licence"), bank->licence, bank->licenceUrl);
            }
    }
    factLine(L("Durée", "Length"), sound.lengthText);
    factLine(L("Tempo", "Tempo"), sound.bpmText.isNotEmpty() ? sound.bpmText + " BPM" : Text());
    factLine(L("Tonalité", "Key"), sound.keyText);
    factLine(L("Format", "Format"), (sound.channels == 1 ? Text("mono") : sound.channels == 2 ? Text("stereo") : Text(sound.channels)) + "  " + sound.rateText + " kHz"
                                        + (sound.typeText.isNotEmpty() ? Text::fromUTF8(dot) + sound.typeText : Text()));
    ImGui::PushTextWrapPos(0.0f);
    ImGui::PushFont(nullptr, ui::currentFontBase() * 0.82f);
    ImGui::TextColored(theme::vec(p.textFaint), "%s", sound.path.toRawUTF8());
    ImGui::PopFont();
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    ImGui::Spacing();
    drawChoices(hub_.actions.soundChoices(sound.path), nullptr, sound.path);
}

void LibraryView::drawItemDetails(const Item& item)
{
    const auto& p = theme::palette();
    auto& audition = hub_.audition;
    ImGui::PushTextWrapPos(0.0f);
    ImGui::PushFont(theme::boldFont(), ui::currentFontBase() * 1.12f);
    ImGui::TextUnformatted(item.name.toRawUTF8());
    ImGui::PopFont();
    auto what = library::kindTitle(item.kind);
    if (item.kind == Kind::preset && item.device.isNotEmpty())
        what = Ls("Préréglage de ", "Preset of ") + item.device;
    ImGui::TextColored(theme::vec(p.textDim), "%s", (what + Text::fromUTF8(dot) + item.branchText).toRawUTF8());
    ImGui::PopTextWrapPos();
    if (item.kind != Kind::project && item.kind != Kind::bank) {
        const auto heard = LibraryAudition::audible(item);
        drawListening(&item, nullptr, dp(heard ? 70.0f : 52.0f));
        if (heard) {
            const auto playing = audition.id() == item.id && (audition.state() == LibraryAudition::State::playing || audition.state() == LibraryAudition::State::loading);
            if (ui::primaryButton(playing ? L("Arrêter", "Stop") : L("Écouter", "Listen"), ImVec2(dp(96.0f), 0.0f))) {
                if (playing)
                    stopListening();
                else
                    listen();
            }
            ui::recordSpot("library:listen");
            ImGui::SameLine(0.0f, dp(6.0f));
            ImGui::SetNextItemWidth(-1.0f);
            if (item.instrument) {
                const char* phrases[] = { L("Une courte phrase", "A short phrase"), L("Une note", "One note"), L("Un accord", "A chord") };
                if (auto phrase = static_cast<int>(audition.phrase()); ImGui::Combo("##phrase", &phrase, phrases, 3)) {
                    audition.setPhrase(static_cast<LibraryAudition::Phrase>(phrase));
                    listen();
                }
            } else if (item.notes) {
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(theme::vec(p.textFaint), "%s", L("sur un accord tenu", "on a held chord"));
            } else {
                const char* materials[] = { L("Sur ce qui lui va", "On what suits it"), L("Sur une batterie", "On drums"), L("Sur des accords", "On chords"),
                                            L("Sur le dernier son écouté", "On the last sound heard") };
                if (auto material = static_cast<int>(audition.material()); ImGui::Combo("##material", &material, materials, 4)) {
                    audition.setMaterial(static_cast<LibraryAudition::Material>(material));
                    listen();
                }
            }
        }
    }
    ImGui::Spacing();
    if (item.description.isNotEmpty() && item.what != What::plugin) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(item.description.toRawUTF8());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
    }
    factLine(L("Rangé dans", "Filed under"), item.branchText);
    factLine(L("Origine", "Origin"), item.origin, item.home);
    if (item.author.isNotEmpty() && item.author != item.origin)
        factLine(L("Auteur", "Author"), item.author);
    factLine(L("Licence", "Licence"), item.licence, item.licenceUrl);
    factLine(L("Étendue", "Range"), item.range);
    if (item.kind == Kind::bank) {
        const auto* bank = studio_.banks().find(item.key);
        const auto disk = studio_.banks().onDisk(item.key);
        if (bank != nullptr) {
            factLine(L("Taille", "Size"), ui::sizeText(bank->bytes) + Text::fromUTF8(dot) + Text(bank->count) + Ls(" sons", " sounds"));
            if (disk && disk->count > 0 && disk->count < bank->count)
                factLine(L("Ici", "Here"), Text(disk->count) + " / " + Text(bank->count) + Text::fromUTF8(dot) + ui::sizeText(disk->bytes));
            if (bank->commit.isNotEmpty())
                factLine(L("Version", "Version"), bank->commit.substring(0, 12));
        }
        factLine(L("Dossier", "Folder"), studio_.banks().folderOf(item.key).getFullPathName());
    } else if (item.what == What::plugin || item.what == What::mine || item.kind == Kind::project) {
        factLine(L("Fichier", "File"), item.file.getFullPathName());
    }
    if (item.kind != Kind::project) {
        const auto progress = studio_.banks().progress();
        const auto coming = progress.running && progress.label == item.name;
        factLine(L("État", "State"),
                 coming ? (progress.generating ? Ls("en fabrication", "being made") : Ls("en téléchargement", "downloading"))
                 : !item.missing ? Ls("prêt", "ready")
                 : item.generated ? Ls("à fabriquer sur cet ordinateur : rien n'est téléchargé", "to be made on this computer: nothing is downloaded")
                                  : ui::sizeText(item.missingBytes) + Ls(" à télécharger, une fois", " to download, once"));
    }
    ImGui::Spacing();
    ImGui::Spacing();
    drawChoices(hub_.actions.choices(item), &item, {});
}

void LibraryView::drawStrip()
{
    const auto& p = theme::palette();
    const auto* sound = soundOf(selected_);
    const auto* found = itemOf(selected_);
    if (sound == nullptr && found == nullptr) {
        ImGui::TextColored(theme::vec(p.textFaint), "%s", L("Clic : écouter. Double-clic : charger.", "Click: listen. Double click: load."));
        return;
    }
    ImGui::Separator();
    const auto item = found != nullptr ? *found : Item {};
    const auto heard = sound != nullptr ? *sound : SampleCatalog::Item {};
    const auto name = sound != nullptr ? heard.label : item.name;
    auto* list = ImGui::GetWindowDrawList();
    auto at = ImGui::GetCursorScreenPos();
    const auto width = ImGui::GetContentRegionAvail().x;
    ImGui::PushFont(theme::boldFont(), 0.0f);
    ui::clippedText(list, at, width, p.text, name.toRawUTF8());
    ImGui::PopFont();
    at.y += ImGui::GetTextLineHeight() + dp(1.0f);
    auto line = sound != nullptr ? heard.categoryText + Text::fromUTF8(dot) + heard.sourceText
                                 : (item.kind == Kind::preset ? item.device : item.branchText) + Text::fromUTF8(dot) + item.origin;
    if (sound == nullptr && item.missing)
        line << Text::fromUTF8(dot) << stateText(item);
    if (sound != nullptr) {
        if (heard.bpmText.isNotEmpty())
            line << Text::fromUTF8(dot) << heard.bpmText << " BPM";
        if (heard.keyText.isNotEmpty())
            line << Text::fromUTF8(dot) << heard.keyText;
    }
    ImGui::PushFont(nullptr, ui::currentFontBase() * 0.88f);
    ui::clippedText(list, at, width, p.textDim, line.toRawUTF8());
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(width, ImGui::GetTextLineHeight() * 2.0f));
    if (sound != nullptr)
        drawListening(nullptr, &heard, dp(30.0f));
    const auto choices = sound != nullptr ? hub_.actions.soundChoices(heard.path) : hub_.actions.choices(item);
    const auto listens = sound != nullptr || LibraryAudition::audible(item);
    const auto playing = sound != nullptr ? studio_.engine().isSamplePreviewing()
                                          : hub_.audition.id() == item.id && hub_.audition.state() == LibraryAudition::State::playing;
    const auto gap = dp(4.0f);
    const auto menu = dp(26.0f);
    const auto half = (width - menu - gap * 2.0f) * 0.5f;
    ImGui::BeginDisabled(!listens);
    if (ImGui::Button(playing ? L("Arrêter", "Stop") : L("Écouter", "Listen"), ImVec2(half, 0.0f))) {
        if (playing)
            stopListening();
        else
            listen();
    }
    ImGui::EndDisabled();
    if (!listens && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", LibraryAudition::silence(item).toRawUTF8());
    ImGui::SameLine(0.0f, gap);
    const auto refused = choices.empty() || choices.front().refused.isNotEmpty();
    ImGui::BeginDisabled(refused);
    const auto pressed = ui::primaryButton(sound == nullptr && item.kind == Kind::project ? L("Ouvrir", "Open")
                                           : sound == nullptr && item.kind == Kind::bank ? L("Voir ses sons", "See its sounds")
                                                                                         : L("Charger", "Load"),
                                           ImVec2(half, 0.0f));
    ui::recordSpot("library:load");
    ImGui::EndDisabled();
    ImGui::SameLine(0.0f, gap);
    if (ImGui::Button(icon::more, ImVec2(menu, 0.0f)))
        ImGui::OpenPopup("##stripMenu");
    if (ImGui::BeginPopup("##stripMenu")) {
        if (sound != nullptr)
            soundMenu(heard.path);
        else
            actionMenu(item);
        ImGui::EndPopup();
    }
    // What loading does, said before.
    if (!choices.empty()) {
        const auto& first = choices.front();
        const auto cursor = ImGui::GetCursorScreenPos();
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.84f);
        ui::clippedText(list, cursor, width, first.refused.isNotEmpty() ? p.warn : p.textFaint,
                        (first.refused.isNotEmpty() ? first.refused : first.label).toRawUTF8());
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(width, ImGui::GetTextLineHeight()));
    }
    if (pressed)
        (void) loadSelected();
}

// ---- Drawing: the foot ----------------------------------------------------------------------------------------

void LibraryView::drawActivity(const float width)
{
    const auto& p = theme::palette();
    const auto progress = studio_.banks().progress();
    auto& library = studio_.samples();
    if (progress.running) {
        const auto fraction = progress.bytesTotal > 0 ? static_cast<float>(static_cast<double>(progress.bytesDone) / static_cast<double>(progress.bytesTotal)) : 0.0f;
        auto text = (progress.generating ? Ls("Fabrication : ", "Making: ") : Ls("Téléchargement : ", "Downloading: ")) + progress.label + "  "
                    + ui::sizeText(progress.bytesDone) + " / " + ui::sizeText(progress.bytesTotal);
        if (progress.queued > 0)
            text << Ls(" (puis ", " (then ") << progress.queued << ")";
        const auto button = ImGui::CalcTextSize(L("Annuler", "Cancel")).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        ImGui::ProgressBar(std::clamp(fraction, 0.0f, 1.0f), ImVec2(std::max(dp(60.0f), width - button - dp(6.0f)), 0.0f), text.toRawUTF8());
        if (progress.failed > 0)
            ui::tooltip((Text(progress.failed) + Ls(" fichiers en échec : ", " files failed: ") + progress.error).toRawUTF8());
        ImGui::SameLine(0.0f, dp(6.0f));
        if (ImGui::Button(L("Annuler", "Cancel")))
            studio_.banks().cancel();
        return;
    }
    const auto scan = library.progress();
    Text text;
    auto colour = p.accent;
    if (scan.scanning)
        text = scan.toAnalyse > 0 ? Ls("Analyse des sons : ", "Analysing the sounds: ") + Text(scan.analysed) + " / " + Text(scan.toAnalyse)
                                  : Ls("Vérification des fichiers : ", "Checking the files: ") + Text(scan.found);
    else if (scan.classifying)
        text = scan.message;
    else if (hub_.catalog.plugins().scanning())
        text = Ls("Recherche des plug-ins…", "Looking for plug-ins…");
    else if (state_.status.isNotEmpty() && ImGui::GetTime() - state_.statusTime < 6.0) {
        // What was just done, here too: this window may hide the studio's line.
        text = state_.status;
        colour = state_.statusIsError ? p.record : p.textDim;
    }
    if (scan.scanning || scan.classifying)
        host_.wake(4);
    if (text.isEmpty())
        return;
    const auto at = ImGui::GetCursorScreenPos();
    const auto measured = std::min(width, ImGui::CalcTextSize(text.toRawUTF8()).x);
    ui::clippedText(ImGui::GetWindowDrawList(), ImVec2(at.x + width - measured, at.y + ImGui::GetStyle().FramePadding.y), width, colour, text.toRawUTF8());
}

void LibraryView::drawFoot()
{
    const auto& p = theme::palette();
    ImGui::Dummy(ImVec2(1.0f, dp(2.0f)));
    if (ImGui::Checkbox(L("Écouter en cliquant", "Listen on click"), &hub_.listenOnClick)) {
        studio_.samples().setSetting(listenKey, hub_.listenOnClick);
        if (!hub_.listenOnClick)
            stopListening();
    }
    ui::recordSpot("library:listenOnClick");
    ImGui::SameLine(0.0f, dp(14.0f));
    ImGui::Checkbox(L("Au tempo du projet", "At the project's tempo"), &state_.auditionAtTempo);
    ui::tooltip(L("Les boucles (celles dont le tempo est connu) jouées au tempo du projet, sans changer de hauteur, calées sur la mesure "
                  "quand le transport tourne.",
                  "Loops (those whose tempo is known) played at the project's tempo, without changing pitch, in step with the bar while the "
                  "transport runs."));
    ImGui::SameLine(0.0f, dp(14.0f));
    const auto kind = isSound(selected_) || (selected_.empty() && showsSounds()) ? std::optional(Kind::sound)
                      : itemOf(selected_) != nullptr ? std::optional(itemOf(selected_)->kind)
                      : where_.section == Where::Section::kind ? std::optional(where_.kind)
                                                               : std::nullopt;
    if (kind) {
        auto text = Ls("Double-clic : ", "Double click: ");
        // For the chosen one, exactly.
        if (const auto* item = itemOf(selected_)) {
            const auto choices = hub_.actions.choices(*item);
            text << (choices.empty() ? hub_.actions.doubleClick(*kind) : choices.front().refused.isNotEmpty() ? choices.front().refused : choices.front().label);
        } else {
            text << hub_.actions.doubleClick(*kind);
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::vec(p.textDim), "%s", text.toRawUTF8());
        ImGui::SameLine(0.0f, dp(14.0f));
    }
    drawActivity(ImGui::GetContentRegionAvail().x);
}

// ---- Questions -------------------------------------------------------------------------------------------------

void LibraryView::drawQuestions()
{
    if (ask_ && askedIn_ == drawing_ && std::exchange(ask_, false))
        ImGui::OpenPopup(!removing_.empty() ? "##libraryRemove" : "##libraryRename");
    const auto& p = theme::palette();
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowWidth() * 0.5f, ImGui::GetWindowPos().y + ImGui::GetWindowHeight() * 0.4f),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("##libraryRemove", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        const auto* found = itemOf(removing_);
        const auto item = found != nullptr ? *found : Item {};
        const auto bank = item.kind == Kind::bank;
        const auto disk = bank ? studio_.banks().onDisk(item.key) : std::nullopt;
        ImGui::PushTextWrapPos(dp(460.0f));
        ImGui::TextUnformatted((bank ? Ls("Supprimer les sons de ", "Remove the sounds of ") + item.name + " (" + ui::sizeText(disk ? disk->bytes : 0) + ") ?"
                                     : Ls("Supprimer « ", "Remove \"") + item.name + Ls(" » ?", "\"?"))
                                   .toRawUTF8());
        ImGui::TextColored(theme::vec(p.textDim), "%s",
                           bank ? L("Ils vont à la corbeille. Les instruments qui les jouent se tairont jusqu'à un nouveau téléchargement ; leurs modèles "
                                    "de son restent.",
                                    "They go to the recycle bin. The instruments that play them fall silent until they are downloaded again; their sound "
                                    "models stay.")
                                : L("Le fichier va à la corbeille.", "The file goes to the recycle bin."));
        ImGui::PopTextWrapPos();
        if (ui::primaryButton(L("Supprimer", "Remove"))) {
            Text error;
            auto done = false;
            if (bank)
                done = studio_.banks().remove(item.key, error);
            else if (item.what == What::preset || item.what == What::myChain)
                done = presets::remove({ item.name, item.file, false }, error);
            else if (item.file != File())
                done = item.file.moveToTrash();
            hub_.actions.report(done ? Ls("Supprimé : ", "Removed: ") + item.name : error.isNotEmpty() ? error : Ls("Impossible à supprimer", "Cannot be removed"),
                                !done);
            hub_.catalog.refresh();
            removing_.clear();
            ImGui::CloseCurrentPopup();
        }
        ui::recordSpot("library:removeYes");
        ImGui::SameLine();
        if (ImGui::Button(L("Annuler", "Cancel")) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            removing_.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowWidth() * 0.5f, ImGui::GetWindowPos().y + ImGui::GetWindowHeight() * 0.4f),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("##libraryRename", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        const auto* found = itemOf(renaming_);
        ImGui::TextUnformatted(L("Nouveau nom", "New name"));
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(dp(300.0f));
        const auto entered = ImGui::InputText("##newName", newName_, sizeof(newName_), ImGuiInputTextFlags_EnterReturnsTrue);
        const auto name = Text::fromUTF8(newName_).trim();
        ImGui::BeginDisabled(name.isEmpty() || found == nullptr);
        const auto pressed = ui::primaryButton(L("Renommer", "Rename"));
        ImGui::EndDisabled();
        if ((pressed || entered) && name.isNotEmpty() && found != nullptr) {
            Text error;
            if (!presets::rename({ found->name, found->file, false }, name, error))
                hub_.actions.report(error, true);
            hub_.catalog.refresh();
            renaming_.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(L("Annuler", "Cancel")) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            renaming_.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

LibraryView::Probe LibraryView::probe(const int limit)
{
    hub_.catalog.tick();
    update();
    Probe probe;
    switch (where_.section) {
    case Where::Section::all: probe.place = "all"; break;
    case Where::Section::favourites: probe.place = "favourites"; break;
    case Where::Section::recent: probe.place = "recent"; break;
    case Where::Section::folder: probe.place = "folder"; break;
    case Where::Section::kind: probe.place = library::kindKey(where_.kind); break;
    }
    probe.branch = where_.branch;
    probe.sub = where_.sub;
    probe.rows = shownRows_;
    probe.queryMs = queryMs_;
    if (showsSounds()) {
        probe.total = sounds_ != nullptr ? static_cast<int>(sounds_->items.size()) : 0;
        probe.buildMs = sounds_ != nullptr ? sounds_->buildMs : 0.0;
        probe.extractMs = sounds_ != nullptr ? sounds_->extractMs : 0.0;
        if (sounds_ != nullptr)
            for (auto facet = 0; facet < SampleCatalog::facetCount; ++facet) {
                static const char* names[] = { "category", "group", "source", "type", "key", "tempo", "length" };
                std::vector<std::pair<Text, int>> values;
                const auto& counts = soundResult_.counts[static_cast<std::size_t>(facet)];
                for (std::size_t id = 0; id < counts.size(); ++id)
                    if (counts[id] > 0)
                        values.emplace_back(sounds_->values[static_cast<std::size_t>(facet)][id].key, counts[id]);
                probe.facets.emplace_back(names[facet], std::move(values));
            }
    } else {
        probe.total = where_.section == Where::Section::kind ? counts_[library::kindKey(where_.kind)]
                                                             : static_cast<int>((items_ != nullptr ? items_->items.size() : 0) + (sounds_ != nullptr ? sounds_->items.size() : 0));
        probe.buildMs = items_ != nullptr ? items_->readMs : 0.0;
        probe.extractMs = items_ != nullptr ? items_->snapshotMs : 0.0;
        if (where_.section == Where::Section::kind) {
            probe.facets.emplace_back("origin", itemResult_.origins);
            probe.facets.emplace_back("device", itemResult_.devices);
        }
    }
    auto sounds = 0;
    for (const auto& row : rows_) {
        if (row.type == Row::heading)
            continue;
        if (row.type == Row::sound) {
            if (++sounds > 20)
                continue;
            probe.names.add(sounds_->items[static_cast<std::size_t>(row.index)].label);
        } else {
            const auto& item = items_->items[static_cast<std::size_t>(row.index)];
            if (static_cast<int>(probe.items.size()) >= limit)
                continue;
            probe.names.add(item.name);
            probe.items.push_back(item);
        }
        probe.ids.push_back(idOf(row));
    }
    if (const auto* item = itemOf(selected_)) {
        if (const auto choices = hub_.actions.choices(*item); !choices.empty()) {
            probe.action = choices.front().label;
            probe.refused = choices.front().refused;
            for (const auto& choice : choices)
                probe.choices.add(choice.label);
        }
    } else if (isSound(selected_)) {
        if (const auto choices = hub_.actions.soundChoices(pathOf(selected_)); !choices.empty()) {
            probe.action = choices.front().label;
            for (const auto& choice : choices)
                probe.choices.add(choice.label);
        }
    }
    probe.branches.assign(counts_.begin(), counts_.end());
    static const char* states[] = { "idle", "loading", "playing", "failed" };
    probe.listening = states[static_cast<int>(hub_.audition.state())];
    probe.error = hub_.audition.error();
    probe.listenMs = hub_.audition.buildMs();
    return probe;
}

} // namespace cydaw::v2
