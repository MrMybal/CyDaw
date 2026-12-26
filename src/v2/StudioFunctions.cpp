#include "Studio.h"

#include "Locations.h"
#include "Widgets.h"

#include <algorithm>
#include <set>

// Functions in the session: made from a graph's cards, kept in the library,
// put in any other graph, and every use of one the same cards.

namespace cydaw::v2 {

using app::GraphDocument;

namespace {
constexpr auto kExtension = ".cydawfunction";
constexpr std::int64_t kLargest = 16 * 1024 * 1024;

double seconds()
{
    return cydaw::base::Time::getMillisecondCounterHiRes() * 0.001;
}

// What a function takes and gives, from the cards at its edges.
void readKinds(const cydaw::base::Value& document, Studio::Function& entry)
{
    entry.inputKinds.clear();
    entry.outputKinds.clear();
    const auto* nodes = document.getProperty("graph", {}).getProperty("nodes", {}).getArray();
    if (nodes == nullptr)
        return;
    for (const auto& node : *nodes) {
        const auto type = node.getProperty("type", {}).toString();
        if (!type.startsWith("graph-") && type != "midi-input" && type != "master")
            continue;
        const auto kind = type.contains("audio") || type == "master" ? 0 : type.contains("midi") ? 1 : type.contains("value") ? 2 : 3;
        auto& kinds = type.contains("-input") ? entry.inputKinds : entry.outputKinds;
        if (std::ranges::find(kinds, kind) == kinds.end())
            kinds.push_back(kind);
    }
}
} // namespace

cydaw::base::File Studio::functionLibraryFolder()
{
    return deviceLibraryFolder().getChildFile("Functions");
}

void Studio::eachGraph(const std::function<void(GraphSlot&)>& visit)
{
    const auto one = [&visit](const std::unique_ptr<GraphSlot>& slot) {
        if (slot != nullptr)
            visit(*slot);
    };
    for (auto& track : audioTracks_) {
        one(track.graph);
        one(track.modulationSlot);
    }
    for (auto& [id, track] : midiTracks_) {
        one(track.graph);
        for (auto& pad : track.pads)
            one(pad.graph);
    }
    for (auto& [id, bus] : buses_)
        one(bus.graph);
    one(masterGraph_);
    for (auto& replacer : replacerSlots_)
        one(replacer.graph);
    for (auto& tab : workshops_) {
        one(tab->own);
        for (auto& level : tab->nested)
            one(level.slot);
    }
}

std::vector<std::uint64_t> Studio::workshopPath() const
{
    std::vector<std::uint64_t> path;
    if (workshop_ != nullptr)
        for (const auto& level : workshop_->nested)
            path.push_back(level.node);
    return path;
}

std::optional<Studio::WorkshopPlaying> Studio::workshopPlaying()
{
    if (workshop_ == nullptr)
        return std::nullopt;
    // The simulator's, unless it rests while the song plays the device's track.
    if (simulatorActive_ && (!workshop_->track || engine_.isSimulationPlaying() || !engine_.isPlaying()))
        return WorkshopPlaying { workshopRoot(), std::nullopt, workshopPath() };
    if (!workshop_->track)
        return std::nullopt;
    auto* slot = graphFor(*workshop_->track);
    if (slot == nullptr)
        return std::nullopt;
    auto path = workshopPath();
    if (workshop_->own != nullptr)
        path.insert(path.begin(), workshop_->moduleNode);
    return WorkshopPlaying { slot, workshop_->track, std::move(path) };
}

// ---- The library ---------------------------------------------------------------------------

void Studio::readFunctionFiles(const bool now)
{
    if (!now && seconds() - functionFilesRead_ < 2.0)
        return;
    functionFilesRead_ = seconds();
    const auto folder = functionLibraryFolder();
    const auto known = functionFiles_.size();
    auto read = false;
    std::vector<FunctionFile> files;
    if (folder.isDirectory())
        for (const auto& file : folder.findChildFiles(cydaw::base::File::findFiles, false, cydaw::base::Text("*") + kExtension)) {
            const auto written = file.getLastModificationTime().toMilliseconds();
            const auto size = file.getSize();
            const auto same = std::ranges::find_if(functionFiles_, [&](const auto& entry) {
                return entry.file == file && entry.written == written && entry.size == size;
            });
            if (same != functionFiles_.end()) {
                files.push_back(std::move(*same));
                functionFiles_.erase(same);
                continue;
            }
            if (size > kLargest)
                continue;
            FunctionFile entry { file, written, size, {}, {}, {}, {}, cydaw::base::JSON::parse(file) };
            if (!GraphDocument::functionReadable(entry.document))
                continue;
            entry.key = entry.document.getProperty("key", {}).toString();
            entry.name = entry.document.getProperty("name", {}).toString();
            entry.description = entry.document.getProperty("description", {}).toString();
            entry.stamp = GraphDocument::functionStamp(entry.document);
            files.push_back(std::move(entry));
            read = true;
        }
    if (files.size() != known || read)
        ++functionFilesVersion_;
    functionFiles_ = std::move(files);
}

std::vector<Studio::Function> Studio::functions()
{
    readFunctionFiles(false);
    // Asked for while menus and the workshop are drawn: worked out again only
    // when a graph or the library changed.
    auto from = functionFilesVersion_ * 0x9E3779B97F4A7C15ull;
    auto turning = false;
    eachGraph([&from, &turning](GraphSlot& slot) {
        from = (from ^ reinterpret_cast<std::uintptr_t>(&slot)) * 0x100000001B3ull;
        from = (from ^ slot.graph().editorSerial()) * 0x100000001B3ull;
        turning = turning || slot.graph().editorTurning();
    });
    // (Not at every step of a knob being turned: every function would be
    // written whole each time. Once it is let go.)
    if (from == functionsListedFrom_ || (turning && functionsListedFrom_ != 0))
        return functionsListed_;
    std::map<cydaw::base::Text, Function> all;
    // Those of the session, counted where they are heard: a device open in
    // the workshop from a track is that track's.
    std::map<cydaw::base::Text, cydaw::base::Text> stamps;
    eachGraph([&](GraphSlot& slot) {
        if (slot.owner() == GraphSlot::Owner::module)
            return;
        const auto linked = slot.owner() == GraphSlot::Owner::workshop
                            && std::ranges::any_of(workshops_, [&slot](const auto& tab) { return tab->own.get() == &slot && tab->track; });
        if (linked)
            return;
        for (const auto& found : slot.graph().editorFunctions()) {
            if (found.uses == 0)
                continue;
            auto& entry = all[found.key];
            entry.key = found.key;
            entry.name = found.name;
            entry.description = found.description;
            entry.uses += found.uses;
            if (!stamps.contains(found.key)) {
                const auto document = slot.graph().editorFunctionDocument(found.key);
                stamps[found.key] = document.getProperty("stamp", {}).toString();
                readKinds(document, entry);
            }
        }
    });
    for (const auto& file : functionFiles_) {
        auto& entry = all[file.key];
        if (entry.key.isEmpty()) {
            entry.key = file.key;
            entry.name = file.name;
            entry.description = file.description;
            readKinds(file.document, entry);
        }
        entry.file = file.file;
        entry.differs = entry.uses > 0 && stamps[file.key] != file.stamp;
    }
    std::vector<Function> out;
    for (auto& [key, entry] : all)
        out.push_back(std::move(entry));
    std::ranges::stable_sort(out, [](const Function& a, const Function& b) { return a.name.compareNatural(b.name) < 0; });
    functionsListed_ = out;
    functionsListedFrom_ = from;
    return out;
}

std::optional<Studio::Function> Studio::function(const cydaw::base::Text& key)
{
    for (auto& entry : functions())
        if (entry.key == key)
            return entry;
    return std::nullopt;
}

cydaw::base::Value Studio::functionDocument(const cydaw::base::Text& key)
{
    cydaw::base::Value document;
    eachGraph([&](GraphSlot& slot) {
        if (document.isVoid() && slot.owner() != GraphSlot::Owner::module)
            for (const auto& found : slot.graph().editorFunctions())
                if (found.key == key && found.uses > 0 && document.isVoid())
                    document = slot.graph().editorFunctionDocument(key);
    });
    if (!document.isVoid())
        return document;
    readFunctionFiles(true);
    for (const auto& file : functionFiles_)
        if (file.key == key)
            return file.document;
    return {};
}

cydaw::base::Result Studio::saveFunction(const cydaw::base::Text& key)
{
    const auto document = functionDocument(key);
    if (!GraphDocument::functionReadable(document))
        return cydaw::base::Result::fail(ui::Ls("Fonction introuvable", "No such function"));
    readFunctionFiles(true);
    cydaw::base::File target;
    for (const auto& file : functionFiles_)
        if (file.key == key)
            target = file.file;
    if (target == cydaw::base::File()) {
        const auto folder = functionLibraryFolder();
        if (const auto made = folder.createDirectory(); made.failed())
            return made;
        auto base = cydaw::base::File::createLegalFileName(document.getProperty("name", {}).toString()).trim();
        if (base.isEmpty())
            base = "Function";
        // Never over another one: a number tells them apart.
        target = folder.getChildFile(base + kExtension);
        for (auto number = 2; target.exists() && number < 1'000; ++number)
            target = folder.getChildFile(base + " " + cydaw::base::Text(number) + kExtension);
        if (target.exists())
            return cydaw::base::Result::fail(ui::Ls("Aucun nom de fichier disponible", "No unused filename"));
    }
    if (!target.replaceWithText(cydaw::base::JSON::toString(document, false)))
        return cydaw::base::Result::fail(ui::Ls("Impossible d'écrire ", "Could not write ") + target.getFullPathName());
    // Its file goes by its name, when it was given another.
    if (const auto wanted = cydaw::base::File::createLegalFileName(document.getProperty("name", {}).toString()).trim();
        wanted.isNotEmpty() && !target.getFileNameWithoutExtension().startsWith(wanted))
        if (const auto renamed = target.getSiblingFile(wanted + kExtension); !renamed.exists())
            (void) target.moveFileTo(renamed);
    locations::written();
    readFunctionFiles(true);
    return cydaw::base::Result::ok();
}

cydaw::base::Result Studio::takeLibraryFunction(const cydaw::base::Text& key)
{
    readFunctionFiles(true);
    const auto file = std::ranges::find(functionFiles_, key, &FunctionFile::key);
    if (file == functionFiles_.end())
        return cydaw::base::Result::fail(ui::Ls("Cette fonction n'est pas dans la bibliothèque", "This function is not in the library"));
    const auto document = file->document;
    settleEdits();
    const auto shown = workshopContents();
    // One graph takes it, the others follow it.
    auto taken = false;
    eachGraph([&](GraphSlot& slot) {
        if (taken || slot.owner() == GraphSlot::Owner::module)
            return;
        const auto here = slot.graph().editorFunctions();
        if (std::ranges::any_of(here, [&key](const auto& found) { return found.key == key && found.uses > 0; }))
            taken = slot.graph().editorTakeFunction(document);
    });
    // (Before the others follow: what is open would say it changed again.)
    readBackWorkshops(shown);
    followFunctions();
    return cydaw::base::Result::ok();
}

cydaw::base::Result Studio::removeLibraryFunction(const cydaw::base::Text& key)
{
    readFunctionFiles(true);
    const auto file = std::ranges::find(functionFiles_, key, &FunctionFile::key);
    if (file == functionFiles_.end())
        return cydaw::base::Result::fail(ui::Ls("Cette fonction n'est pas dans la bibliothèque", "This function is not in the library"));
    if (!file->file.moveToTrash())
        return cydaw::base::Result::fail(ui::Ls("Impossible de mettre à la corbeille : ", "Could not move to the recycle bin: ")
                                         + file->file.getFullPathName());
    locations::written();
    readFunctionFiles(true);
    return cydaw::base::Result::ok();
}

// ---- In a graph ----------------------------------------------------------------------------

std::uint64_t Studio::createFunction(GraphSlot& slot, const std::vector<std::uint64_t>& nodes, const cydaw::base::Text& name,
                                     cydaw::base::Text& error)
{
    auto called = name.trim();
    if (called.isEmpty()) {
        // A name of its own until it is given one.
        const auto known = functions();
        auto number = 1;
        do
            called = "Function " + cydaw::base::Text(number++);
        while (std::ranges::any_of(known, [&called](const auto& entry) { return entry.name == called; }));
    }
    const auto card = slot.graph().editorCreateFunction(nodes, called, error);
    if (card == 0)
        return 0;
    if (const auto saved = saveFunction(slot.graph().editorNodeTypeKey(card)); saved.failed())
        error = saved.getErrorMessage();
    return card;
}

// Whether what a document's graph is made of would be put inside itself in
// that slot, however deep (a device open in the workshop).
bool Studio::insideItself(const GraphSlot& slot, const cydaw::base::Value& document) const
{
    for (const auto& tab : workshops_) {
        auto around = std::vector<cydaw::base::Text> {};
        if (tab->moduleKey.isNotEmpty())
            around.push_back(tab->moduleKey);
        auto inside = tab->own.get() == &slot;
        for (const auto& level : tab->nested) {
            if (inside)
                break;
            around.push_back(level.key);
            inside = level.slot.get() == &slot;
        }
        if (inside && std::ranges::any_of(around, [&document](const auto& outer) { return GraphDocument::functionHolds(document, outer); }))
            return true;
    }
    return false;
}

std::vector<std::uint64_t> Studio::pasteCards(GraphSlot& slot, const cydaw::base::Point<float> position)
{
    auto holder = cydaw::base::Object::Ptr(new cydaw::base::Object());
    holder->setProperty("graph", graphClipboard_);
    if (insideItself(slot, cydaw::base::Value(holder.get())))
        return {};
    return slot.graph().editorPaste(graphClipboard_, position);
}

std::uint64_t Studio::insertFunction(GraphSlot& slot, const cydaw::base::Text& key, const cydaw::base::Point<float> position,
                                     cydaw::base::Text& error)
{
    const auto document = functionDocument(key);
    if (document.isVoid()) {
        error = ui::Ls("Fonction introuvable", "No such function");
        return 0;
    }
    if (insideItself(slot, document)) {
        error = ui::Ls("Une fonction ne peut pas se contenir elle-même", "A function cannot be inside itself");
        return 0;
    }
    return slot.graph().editorInsertFunction(document, position, error);
}

cydaw::base::Text Studio::workshopFunction() const
{
    if (workshop_ == nullptr)
        return {};
    const auto& key = workshop_->nested.empty() ? workshop_->moduleKey : workshop_->nested.back().key;
    return GraphDocument::isFunctionKey(key) ? key : cydaw::base::Text();
}

cydaw::base::Result Studio::makeWorkshopFunctionOwn()
{
    const auto none = ui::Ls("Ce n'est pas une fonction qui est ouverte", "What is open is not a function");
    if (workshopFunction().isEmpty())
        return cydaw::base::Result::fail(none);
    commitWorkshop(false);
    if (workshop_->nested.empty()) {
        auto* slot = workshop_->track ? graphFor(*workshop_->track) : nullptr;
        const auto key = slot != nullptr ? slot->graph().editorMakeFunctionOwn(workshop_->moduleNode) : cydaw::base::Text();
        if (key.isEmpty())
            return cydaw::base::Result::fail(none);
        workshop_->moduleKey = key;
        return cydaw::base::Result::ok();
    }
    auto* parent = nestedParent(*workshop_, workshop_->nested.size() - 1);
    const auto key = parent != nullptr ? parent->editorMakeFunctionOwn(workshop_->nested.back().node) : cydaw::base::Text();
    if (key.isEmpty())
        return cydaw::base::Result::fail(none);
    workshop_->nested.back().key = key;
    return cydaw::base::Result::ok();
}

// ---- What is open and what is around it ----------------------------------------------------

void Studio::settleEdits()
{
    const auto settle = [](GraphSlot* slot) {
        if (slot != nullptr && slot->graph().editorTurning())
            const GraphDocument::EditorGroup done(slot->graph());
    };
    for (auto& tab : workshops_) {
        for (auto level = tab->nested.rbegin(); level != tab->nested.rend(); ++level)
            settle(level->slot.get());
        settle(tab->own.get());
    }
    eachGraph([&settle](GraphSlot& slot) { settle(&slot); });
    followFunctions();
}

Studio::WorkshopContents Studio::workshopContents()
{
    WorkshopContents contents;
    for (auto& tab : workshops_) {
        auto& levels = contents[tab->id];
        auto* outside = tab->own != nullptr && tab->track && tab->moduleKey.isNotEmpty() ? graphFor(*tab->track) : nullptr;
        levels.push_back(outside != nullptr ? cydaw::base::JSON::toString(outside->graph().editorModuleGraphState(tab->moduleKey), true)
                                            : cydaw::base::Text());
        for (std::size_t level = 0; level < tab->nested.size(); ++level) {
            auto* around = nestedParent(*tab, level);
            levels.push_back(around != nullptr ? cydaw::base::JSON::toString(around->editorModuleGraphState(tab->nested[level].key), true)
                                               : cydaw::base::Text());
        }
    }
    return contents;
}

void Studio::readBackWorkshops(const WorkshopContents& before)
{
    for (auto& tab : workshops_) {
        const auto known = before.find(tab->id);
        if (known == before.end() || known->second.size() != tab->nested.size() + 1)
            continue;
        // From the outside in: each one's cards are in the graph around it.
        const auto readBack = [](app::GraphDocument& around, const cydaw::base::Text& key, GraphSlot& slot, const cydaw::base::Text& was) {
            const auto state = around.editorModuleGraphState(key);
            if (!state.isVoid() && cydaw::base::JSON::toString(state, true) != was)
                slot.restore(state);
        };
        if (tab->own != nullptr && tab->track && tab->moduleKey.isNotEmpty())
            if (auto* outside = graphFor(*tab->track))
                readBack(outside->graph(), tab->moduleKey, *tab->own, known->second.front());
        for (std::size_t level = 0; level < tab->nested.size(); ++level)
            if (auto* around = nestedParent(*tab, level))
                readBack(*around, tab->nested[level].key, *tab->nested[level].slot, known->second[level + 1]);
    }
}

// ---- Every use the same --------------------------------------------------------------------

void Studio::followFunctions()
{
    if (loading_)
        return;
    std::vector<GraphSlot*> slots;
    eachGraph([&slots](GraphSlot& slot) { slots.push_back(&slot); });
    std::erase_if(functionsSeen_, [&slots](const auto& entry) {
        return std::ranges::none_of(slots, [&entry](const auto* slot) { return slot == entry.first; });
    });
    // What changed since the last time, once it is not being turned any more.
    auto any = false;
    for (auto* slot : slots) {
        auto& graph = slot->graph();
        if (graph.editorTurning())
            continue;
        auto& seen = functionsSeen_[slot];
        const auto serial = graph.editorSoundSerial() + 1;
        if (seen.serial == serial)
            continue;
        seen.serial = serial;
        std::map<cydaw::base::Text, cydaw::base::Text> stamps;
        for (const auto& found : graph.editorFunctions()) {
            // (A graph also knows functions it does not use.)
            if (found.uses == 0)
                continue;
            const auto stamp = graph.editorFunctionStamp(found.key);
            const auto before = seen.stamps.find(found.key);
            // Changed here: that is how it is now. Brought here (pasted, a
            // project's, a device's) while the session has it otherwise: it
            // becomes the session's.
            if (const auto [known, first] = functionStamps_.try_emplace(found.key, stamp);
                !first && before != seen.stamps.end() && before->second != stamp)
                known->second = stamp;
            stamps.emplace(found.key, stamp);
        }
        any = any || !stamps.empty() || !seen.stamps.empty();
        seen.stamps = std::move(stamps);
    }
    if (!any)
        return;
    std::erase_if(functionStamps_, [this](const auto& entry) {
        return std::ranges::none_of(functionsSeen_, [&entry](const auto& seen) { return seen.second.stamps.contains(entry.first); });
    });

    std::map<cydaw::base::Text, cydaw::base::Value> documents;
    const auto documentOf = [&](const cydaw::base::Text& key) -> const cydaw::base::Value& {
        const auto [found, first] = documents.try_emplace(key);
        if (first)
            for (auto* slot : slots)
                if (const auto stamp = functionsSeen_[slot].stamps.find(key);
                    stamp != functionsSeen_[slot].stamps.end() && stamp->second == functionStamps_[key]) {
                    found->second = slot->graph().editorFunctionDocument(key);
                    break;
                }
        return found->second;
    };
    std::set<std::pair<const GraphDocument*, cydaw::base::Text>> followed;
    for (auto* slot : slots) {
        auto& graph = slot->graph();
        auto& seen = functionsSeen_[slot];
        auto changed = false;
        for (auto& [key, stamp] : seen.stamps) {
            const auto& wanted = functionStamps_[key];
            if (stamp == wanted || graph.editorTurning())
                continue;
            if (const auto& document = documentOf(key); !document.isVoid() && graph.editorTakeFunction(document)) {
                followed.insert({ &graph, key });
                changed = true;
            }
            stamp = wanted;
        }
        if (changed)
            seen.serial = graph.editorSoundSerial() + 1;
    }
    if (followed.empty())
        return;
    // One of them open in the workshop: its cards as they are now.
    for (auto& tab : workshops_) {
        if (tab->own != nullptr && tab->track && tab->moduleKey.isNotEmpty())
            if (auto* outside = graphFor(*tab->track); outside != nullptr && followed.contains({ &outside->graph(), tab->moduleKey }))
                tab->own->restore(outside->graph().editorModuleGraphState(tab->moduleKey));
        for (std::size_t level = 0; level < tab->nested.size(); ++level)
            if (auto* outside = nestedParent(*tab, level); outside != nullptr && followed.contains({ outside, tab->nested[level].key }))
                tab->nested[level].slot->restore(outside->editorModuleGraphState(tab->nested[level].key));
    }
}

} // namespace cydaw::v2
