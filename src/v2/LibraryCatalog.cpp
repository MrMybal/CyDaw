#include "LibraryCatalog.h"

#include "Locations.h"
#include "Presets.h"
#include "SampleCatalog.h"
#include "SamplerMapFile.h"
#include "Studio.h"
#include "Widgets.h"

#include <algorithm>
#include <array>
#include <map>

namespace cydaw::v2 {

using cydaw::base::File;
using cydaw::base::Text;
using library::Kind;

namespace {

double nowMs()
{
    return cydaw::base::Time::getMillisecondCounterHiRes();
}

constexpr auto favouritesKey = "library.favourites";
constexpr auto recentKey = "library.recent";
constexpr std::size_t recentCount = 60;

// "09-glitch-dynamique" as a title: "Glitch dynamique".
Text projectName(const File& file)
{
    auto name = file.getFileNameWithoutExtension();
    auto start = 0;
    while (start < name.length() && name[start] >= '0' && name[start] <= '9')
        ++start;
    if (start > 0 && start < name.length() && name[start] == '-')
        name = name.substring(start + 1);
    name = name.replaceCharacter('-', ' ').trim();
    return name.isEmpty() ? file.getFileNameWithoutExtension() : name.substring(0, 1).toUpperCase() + name.substring(1);
}

} // namespace

const LibraryCatalog::Item* LibraryCatalog::Data::find(const std::string& id) const
{
    const auto found = byId.find(id);
    return found != byId.end() ? &items[static_cast<std::size_t>(found->second)] : nullptr;
}

// What is copied on the interface's thread: the studio's own lists, and every
// text in the interface's language (none is made on the other thread).
struct LibraryCatalog::Snapshot {
    struct Templates {
        const char* branch;
        std::vector<File> files;
    };
    struct BankState {
        SoundBanks::Bank bank;
        std::optional<SoundBanks::OnDisk> disk;
    };
    std::vector<app::GraphDocument::DeviceCatalogueEntry> devices;
    std::vector<Studio::FactoryInstrument> instruments;
    std::vector<BankState> banks;
    std::vector<PluginScan::Plugin> plugins;
    std::set<Text> generatedBanks;
    std::array<std::map<Text, Text>, library::kindCount> branches;
    File templates;
    File factory;
    File myModels;
    std::function<std::vector<Studio::LibraryDevice>()> myDevices;
    Text shipped;     // the origin of what comes with CyDaw
    Text licence;     // and its licence
    Text me;          // the origin of what the person made
    Text chain;       // the "device" of a whole chain
    Text instrumentChain;
    Text modelOf;
    Text nativeInstrument;
    Text sampledInstrument;
    double ms {};
    int generation {};
    std::shared_ptr<const Data> previous; // kept texts: nothing yet
};

LibraryCatalog::LibraryCatalog(Studio& studio) : studio_(studio)
{
    for (const auto& line : cydaw::base::TextList::fromLines(studio_.samples().setting(favouritesKey, Text()).toString()))
        if (line.isNotEmpty())
            favourites_.insert(line.toStdString());
    for (const auto& line : cydaw::base::TextList::fromLines(studio_.samples().setting(recentKey, Text()).toString()))
        if (line.isNotEmpty() && recent_.size() < recentCount)
            recent_.push_back(line.toStdString());
}

LibraryCatalog::~LibraryCatalog()
{
    (void) pool_.removeAllJobs(true, -1);
}

std::shared_ptr<const LibraryCatalog::Data> LibraryCatalog::data() const
{
    const std::scoped_lock lock(mutex_);
    return data_;
}

void LibraryCatalog::addOnChange(const void* owner, std::function<void()> callback)
{
    removeOnChange(owner);
    callbacks_.emplace_back(owner, std::move(callback));
}

void LibraryCatalog::removeOnChange(const void* owner)
{
    std::erase_if(callbacks_, [owner](const auto& entry) { return entry.first == owner; });
}

void LibraryCatalog::changed()
{
    ++revision_;
    const auto callbacks = callbacks_;
    for (const auto& [owner, callback] : callbacks)
        if (callback)
            callback();
}

cydaw::base::TextList LibraryCatalog::pluginFolders() const
{
    auto folders = cydaw::base::TextList::fromLines(studio_.samples().setting("pluginFolders", Text()).toString());
    folders.removeEmptyStrings();
    return folders;
}

void LibraryCatalog::setPluginFolders(const cydaw::base::TextList& folders)
{
    studio_.samples().setSetting("pluginFolders", folders.joinIntoString("\n"));
    plugins_.start(folders);
}

// What the list depends on: the language, what is on disk of the banks, the
// presets, devices and models kept from here, the plug-ins found.
std::uint64_t LibraryCatalog::signature() const
{
    std::uint64_t mark { 0xcbf29ce484222325ull };
    const auto mix = [&mark](const std::uint64_t value) { mark = (mark ^ value) * 0x100000001b3ull; };
    mix(static_cast<std::uint64_t>(ui::languageRevision()));
    mix(static_cast<std::uint64_t>(studio_.banks().diskGeneration()));
    mix(static_cast<std::uint64_t>(presets::generation()));
    mix(static_cast<std::uint64_t>(locations::revision()));
    mix(static_cast<std::uint64_t>(plugins_.generation()));
    for (const auto& instrument : studio_.knownFactoryInstruments())
        mix(static_cast<std::uint64_t>(instrument.missingBytes) * 31u + static_cast<std::uint64_t>(instrument.missingFiles));
    return mark;
}

void LibraryCatalog::tick()
{
    if (!plugins_.done() && !plugins_.scanning())
        plugins_.start(pluginFolders());
    // Asked before that, the banks' state would hold the frame up; and what
    // is on disk of each instrument, counted a little at a time.
    if (warmed_ && studio_.banks().listsRead())
        if (const auto counted = studio_.countFactoryInstruments(2.0); counted != std::exchange(counted_, counted) && counted)
            checkedAt_ = 0.0; // all known: listed at once
    if (reading_)
        return;
    if (!warmed_) {
        // The factory's own files read once on the other thread: the first
        // look at them, on a cold disk, takes a second or more.
        reading_ = true;
        const auto folder = app::factoryContentFolder();
        pool_.addJob([catalog = cydaw::base::WeakReference<LibraryCatalog>(this), folder] {
            const auto list = cydaw::base::JSON::parse(folder.getChildFile("catalogue.json").loadFileAsString());
            if (const auto* instruments = list.getProperty("instruments", {}).getArray())
                for (const auto& item : *instruments)
                    for (const auto* key : { "map", "model" })
                        if (const auto path = item.getProperty(key, {}).toString(); path.isNotEmpty())
                            (void) folder.getChildFile(path).existsAsFile();
            cydaw::base::EventLoop::post([catalog] {
                if (auto* owner = catalog.get()) {
                    owner->warmed_ = true;
                    owner->reading_ = false;
                    owner->changed();
                }
            });
        });
        return;
    }
    if (!studio_.banks().listsRead())
        return;
    // The first time, a little each frame: the instruments' names (above),
    // the modules, the banks, then the list.
    if (!prepared_) {
        const auto& banks = studio_.banks().banks();
        const auto started = nowMs();
        if (prepareStep_ == 1)
            (void) studio_.deviceCatalogue();
        else if (prepareStep_ > 1)
            while (prepareStep_ - 2 < banks.size() && nowMs() - started < 8.0)
                (void) studio_.banks().onDisk(banks[prepareStep_++ - 2].id);
        if (prepareStep_ < 2)
            ++prepareStep_;
        else
            prepared_ = prepareStep_ - 2 >= banks.size();
        return;
    }
    const auto now = nowMs();
    if (!wanted_ && now - checkedAt_ < 1'000.0)
        return;
    // Still counting: not made again for each instrument found.
    if (!wanted_ && !counted_ && data_ != nullptr && now - readAt_ < 4'000.0)
        return;
    checkedAt_ = now;
    const auto mark = signature();
    if (!wanted_ && mark == signature_ && data_ != nullptr)
        return;
    // A download moves the counts on many times: not more than once a second.
    signature_ = mark;
    wanted_ = false;
    startRead();
}

void LibraryCatalog::startRead()
{
    reading_ = true;
    const auto started = nowMs();
    auto snapshot = std::make_shared<Snapshot>();
    auto& s = *snapshot;
    s.devices = studio_.deviceCatalogue();
    s.instruments = studio_.knownFactoryInstruments();
    for (const auto& bank : studio_.banks().banks()) {
        s.banks.push_back({ bank, studio_.banks().onDisk(bank.id) });
        if (bank.generator.isNotEmpty())
            s.generatedBanks.insert(bank.id);
    }
    s.plugins = plugins_.plugins();
    for (auto kind = 0; kind < library::kindCount; ++kind)
        for (const auto& branch : library::branches(static_cast<Kind>(kind)))
            s.branches[static_cast<std::size_t>(kind)][branch.key] = ui::Ls(branch.french, branch.english);
    s.templates = File::getSpecialLocation(File::currentExecutableFile).getSiblingFile("templates");
    s.factory = app::factoryContentFolder();
    s.myModels = Studio::soundModelFolder();
    s.myDevices = [studio = &studio_] { return studio->libraryDevices(); };
    s.shipped = "CyDaw";
    s.licence = ui::Ls("Fourni avec CyDaw (AGPL-3.0)", "Shipped with CyDaw (AGPL-3.0)");
    s.me = ui::Ls("Moi", "Me");
    s.chain = ui::Ls("Chaîne d'effets", "Effect chain");
    s.instrumentChain = ui::Ls("Chaîne d'instrument", "Instrument chain");
    s.modelOf = ui::Ls("Modèle calculé à partir des notes de ", "Model worked out from the notes of ");
    s.nativeInstrument = ui::Ls("Instrument de CyDaw", "CyDaw instrument");
    s.sampledInstrument = ui::Ls("Notes enregistrées", "Recorded notes");
    s.generation = ++generation_;
    s.ms = nowMs() - started;
    pool_.addJob([catalog = cydaw::base::WeakReference<LibraryCatalog>(this), snapshot] {
        std::shared_ptr<const Data> made = read(*snapshot);
        cydaw::base::EventLoop::post([catalog, made] {
            auto* owner = catalog.get();
            if (owner == nullptr)
                return;
            {
                const std::scoped_lock lock(owner->mutex_);
                owner->data_ = made;
            }
            owner->reading_ = false;
            owner->readAt_ = nowMs();
            owner->changed();
        });
    });
}

std::shared_ptr<LibraryCatalog::Data> LibraryCatalog::read(const Snapshot& s)
{
    const auto started = nowMs();
    auto data = std::make_shared<Data>();
    auto& items = data->items;
    const auto branchText = [&s](const Kind kind, const Text& branch) {
        const auto& titles = s.branches[static_cast<std::size_t>(kind)];
        const auto found = titles.find(branch);
        return found != titles.end() ? found->second : branch;
    };
    std::map<Text, const SoundBanks::Bank*> banks;
    for (const auto& state : s.banks)
        banks[state.bank.id] = &state.bank;
    const auto fromBank = [&banks](Item& item, const Text& id) {
        const auto found = banks.find(id);
        if (found == banks.end())
            return;
        const auto& bank = *found->second;
        item.origin = bank.title.isNotEmpty() ? bank.title : bank.id;
        item.author = bank.author;
        item.licence = bank.licence;
        item.licenceUrl = bank.licenceUrl;
        item.home = bank.homepage.isNotEmpty() ? bank.homepage
                    : bank.repository.isNotEmpty() ? "https://github.com/" + bank.repository : Text();
    };
    // Whether CyDAW makes every bank it still needs, rather than fetching it.
    const auto generatedOnly = [&s](const cydaw::base::TextList& ids) {
        if (ids.isEmpty())
            return false;
        for (const auto& id : ids)
            if (!s.generatedBanks.contains(id))
                return false;
        return true;
    };

    // ---- What CyDaw itself has: its synths, effects, bricks and whole chains
    std::unordered_map<std::string, Text> deviceNames;
    // An instrument whose card is listed: its patch is that card alone.
    static const std::set<Text> patchesListed { "simple-sampler-instrument", "nuee-instrument", "sound-model-synth" };
    for (const auto& entry : s.devices) {
        const auto name = library::readableName(entry.englishName.isNotEmpty() ? entry.englishName : entry.name);
        if (entry.kind != "preset")
            deviceNames.emplace(entry.key.toStdString(), name);
        Item item;
        item.name = name;
        item.key = entry.key;
        item.description = entry.description;
        item.origin = s.shipped;
        item.licence = s.licence;
        if (entry.kind == "preset") {
            const auto listed = patchesListed.contains(entry.key);
            if (entry.soundSource && !listed && entry.key.endsWith("-instrument"))
                continue;
            item.instrument = entry.soundSource;
            if (listed) {
                item.kind = Kind::instrument;
                item.what = What::device;
                item.id = "instrument:" + entry.key.toStdString();
                item.branch = library::instrumentBranch(entry.key);
                item.device = s.nativeInstrument;
            } else {
                item.kind = Kind::preset;
                item.what = What::chain;
                item.id = "chain:" + entry.key.toStdString();
                item.branch = library::presetBranch(entry.key, name);
                item.device = entry.soundSource ? s.instrumentChain : s.chain;
            }
        } else if (entry.key == "external-synth" || (entry.soundSource && entry.key != "poly-synth" && entry.key != "poly-oscillator")) {
            item.kind = Kind::instrument;
            item.instrument = true;
            item.id = "instrument:" + entry.key.toStdString();
            item.branch = library::instrumentBranch(entry.key);
            item.device = s.nativeInstrument;
        } else {
            item.kind = Kind::effect;
            item.id = "effect:" + entry.key.toStdString();
            item.branch = library::effectBranch(entry.key, entry.input, entry.output);
            item.notes = entry.input == "midi" && entry.output == "midi";
        }
        items.push_back(std::move(item));
    }

    // ---- The factory's sampled instruments, and their sound models
    std::set<Text> modelled;
    for (const auto& instrument : s.instruments) {
        Item item;
        item.kind = Kind::instrument;
        item.what = What::sampled;
        item.instrument = true;
        item.id = "factory:" + instrument.key.toStdString();
        item.name = instrument.name;
        item.key = instrument.key;
        item.branch = library::factoryBranch(instrument.category);
        item.device = instrument.categoryName;
        item.range = instrument.range;
        item.licence = instrument.licence;
        item.origin = instrument.source;
        fromBank(item, instrument.bank);
        item.missing = instrument.missingFiles > 0;
        item.missingBytes = instrument.missingBytes;
        item.banks = instrument.banks;
        item.generated = generatedOnly(instrument.banks);
        item.hasModel = instrument.model != File();
        item.description = s.sampledInstrument;
        if (item.hasModel) {
            Item model;
            model.kind = Kind::model;
            model.what = What::model;
            model.instrument = true;
            model.id = "model:" + instrument.key.toStdString();
            model.name = instrument.name;
            model.key = instrument.key;
            model.branch = item.branch;
            model.device = instrument.categoryName;
            model.range = instrument.range;
            model.origin = item.origin;
            model.author = item.author;
            model.licence = item.licence;
            model.licenceUrl = item.licenceUrl;
            model.home = item.home;
            model.file = instrument.model;
            model.description = s.modelOf + instrument.name;
            modelled.insert(instrument.model.getFileName());
            items.push_back(std::move(model));
        }
        items.push_back(std::move(item));
    }
    const auto addModels = [&](const File& folder, const bool personal) {
        if (!folder.isDirectory())
            return;
        for (const auto& file : folder.findChildFiles(File::findFiles, false, "*.cysound")) {
            if (!personal && modelled.contains(file.getFileName()))
                continue;
            Item model;
            model.kind = Kind::model;
            model.what = What::model;
            model.instrument = true;
            model.personal = personal;
            model.id = "model:" + file.getFullPathName().toStdString();
            model.name = file.getFileNameWithoutExtension();
            model.file = file;
            model.branch = personal ? "mine" : "world";
            model.origin = personal ? s.me : s.shipped;
            model.licence = personal ? Text() : s.licence;
            items.push_back(std::move(model));
        }
    };
    addModels(s.factory.getChildFile("Sound Models"), false);
    addModels(s.myModels, true);

    // ---- The presets, of every device that has some
    const auto addPresets = [&](const Text& deviceKey, const Text& device) {
        for (auto& entry : presets::list("device", deviceKey)) {
            Item item;
            item.kind = Kind::preset;
            item.what = What::preset;
            item.personal = !entry.factory;
            item.id = (entry.factory ? "preset:" : "mypreset:") + deviceKey.toStdString() + "/" + entry.name.toStdString();
            item.name = entry.name;
            item.key = deviceKey;
            item.device = device;
            item.branch = library::presetBranch(deviceKey, entry.name);
            item.instrument = library::playsNotes(deviceKey);
            item.notes = !item.instrument && item.branch == "midi";
            item.origin = entry.factory ? s.shipped : s.me;
            item.licence = entry.factory ? s.licence : Text();
            item.file = entry.file;
            items.push_back(std::move(item));
        }
    };
    for (const auto& [key, name] : deviceNames)
        addPresets(key, name);
    for (const auto* type : { "instrument", "audio", "bus", "master" }) {
        const auto instrument = std::string_view(type) == "instrument";
        for (const auto& entry : presets::list("chain", type)) {
            Item item;
            item.kind = Kind::preset;
            item.what = What::myChain;
            item.personal = !entry.factory;
            item.instrument = instrument;
            item.id = "mychain:" + std::string(type) + "/" + entry.name.toStdString();
            item.name = entry.name;
            item.key = type;
            item.device = instrument ? s.instrumentChain : s.chain;
            item.branch = "chains";
            item.origin = entry.factory ? s.shipped : s.me;
            item.file = entry.file;
            items.push_back(std::move(item));
        }
    }

    // ---- The person's devices, the plug-ins
    for (const auto& device : s.myDevices()) {
        Item item;
        item.kind = device.instrument ? Kind::instrument : Kind::effect;
        item.what = What::mine;
        item.personal = true;
        item.instrument = device.instrument;
        item.id = "mine:" + device.file.getFullPathName().toStdString();
        item.name = device.name;
        item.branch = "mine";
        item.origin = s.me;
        item.description = device.description;
        item.file = device.file;
        items.push_back(std::move(item));
    }
    for (const auto& plugin : s.plugins) {
        Item item;
        item.instrument = plugin.kind == "Instrument";
        item.kind = item.instrument ? Kind::instrument : Kind::effect;
        item.what = What::plugin;
        item.id = "plugin:" + plugin.file.getFullPathName().toStdString() + "|" + plugin.name.toStdString();
        item.name = plugin.name;
        item.branch = "plugins";
        item.device = plugin.format + (plugin.subcategory.isNotEmpty() ? Text::fromUTF8(" \xc2\xb7 ") + plugin.subcategory : Text());
        item.origin = plugin.vendor.isNotEmpty() ? plugin.vendor : plugin.format;
        item.author = plugin.vendor;
        item.description = plugin.file.getFullPathName();
        item.file = plugin.file;
        items.push_back(std::move(item));
    }

    // ---- The template projects
    const auto addProjects = [&](const File& folder, const char* pattern, const char* branch) {
        if (!folder.isDirectory())
            return;
        for (const auto& file : folder.findChildFiles(File::findFiles, false, pattern)) {
            Item item;
            item.kind = Kind::project;
            item.what = What::project;
            item.id = "project:" + std::string(branch) + "/" + file.getFileName().toStdString();
            item.name = projectName(file);
            item.branch = branch;
            item.origin = s.shipped;
            item.licence = s.licence;
            item.file = file;
            items.push_back(std::move(item));
        }
    };
    addProjects(s.templates, "*.cydaw", "studio");
    addProjects(s.templates.getChildFile("foundry"), "*.cyfoundry", "foundry");
    addProjects(s.templates.getChildFile("cinema"), "*.cycinema", "cinema");
    addProjects(s.templates.getChildFile("dj"), "*.cydjtemplate", "dj");

    // ---- The banks
    for (const auto& state : s.banks) {
        const auto& bank = state.bank;
        Item item;
        item.kind = Kind::bank;
        item.what = What::bank;
        item.id = "bank:" + bank.id.toStdString();
        item.name = bank.title.isNotEmpty() ? bank.title : bank.id;
        item.key = bank.id;
        fromBank(item, bank.id);
        item.origin = bank.author.isNotEmpty() ? bank.author : s.shipped;
        item.description = bank.description;
        item.generated = bank.generator.isNotEmpty();
        item.banks.add(bank.id);
        const auto count = state.disk ? state.disk->count : 0;
        item.missing = state.disk.has_value() && count < bank.count;
        item.missingBytes = item.missing ? std::max<std::int64_t>(0, bank.bytes - state.disk->bytes) : 0;
        item.branch = !item.missing ? "here" : count > 0 ? "partial" : "absent";
        items.push_back(std::move(item));
    }

    // ---- What sorting and searching ask of each
    std::vector<int> byName(items.size());
    for (std::size_t index = 0; index < items.size(); ++index)
        byName[index] = static_cast<int>(index);
    std::stable_sort(byName.begin(), byName.end(), [&items](const int a, const int b) {
        return items[static_cast<std::size_t>(a)].name.compareNatural(items[static_cast<std::size_t>(b)].name) < 0;
    });
    // The list itself in name order: what a query keeps is then in order.
    std::vector<Item> ordered;
    ordered.reserve(items.size());
    for (const auto index : byName)
        ordered.push_back(std::move(items[static_cast<std::size_t>(index)]));
    items = std::move(ordered);
    std::map<Text, int> origins;
    std::map<Text, int> devices;
    for (auto& item : items) {
        item.branchText = branchText(item.kind, item.branch);
        origins.emplace(item.origin, 0);
        devices.emplace(item.device, 0);
    }
    const auto ranked = [](std::map<Text, int>& values) {
        auto rank = 0;
        for (auto& [value, place] : values)
            place = rank++;
    };
    ranked(origins);
    ranked(devices);
    for (std::size_t index = 0; index < items.size(); ++index) {
        auto& item = items[index];
        item.nameRank = static_cast<int>(index);
        item.originRank = origins[item.origin];
        item.deviceRank = devices[item.device];
        const auto& order = library::branches(item.kind);
        for (std::size_t place = 0; place < order.size(); ++place)
            if (item.branch == order[place].key)
                item.branchRank = static_cast<int>(item.kind) * 100 + static_cast<int>(place);
        // The name first: a match there is a better one.
        item.haystack = SampleCatalog::fold(item.name) + "\n"
                        + SampleCatalog::fold(item.device + " " + item.branchText + " " + item.origin + " " + item.key + " " + item.description
                                              + " " + item.range);
        data->byId.emplace(item.id, static_cast<int>(index));
    }
    data->generation = s.generation;
    data->snapshotMs = s.ms;
    data->readMs = nowMs() - started;
    return data;
}

LibraryCatalog::Result LibraryCatalog::run(const Data& data, const Query& query)
{
    const auto started = nowMs();
    Result result;
    std::vector<std::string> words;
    for (const auto& word : cydaw::base::TextList::fromTokens(query.text, " ", ""))
        if (word.isNotEmpty())
            words.push_back(SampleCatalog::fold(word));
    std::map<Text, int> origins;
    std::map<Text, int> devices;
    std::vector<int> scores;
    for (std::size_t index = 0; index < data.items.size(); ++index) {
        const auto& item = data.items[index];
        if ((query.kinds & (1u << static_cast<unsigned>(item.kind))) == 0
            || (query.branch.isNotEmpty() && item.branch != query.branch)
            || (query.installedOnly && item.missing)
            || (query.only != nullptr && !query.only->contains(item.id))
            || (query.scope && !query.scope(item)))
            continue;
        auto score = 0;
        auto all = true;
        const auto nameEnd = item.haystack.find('\n');
        for (const auto& word : words) {
            const auto at = item.haystack.find(word);
            if (at == std::string::npos) {
                all = false;
                break;
            }
            // In the name, at a word's start: the best; elsewhere, the last.
            const auto begins = at == 0 || item.haystack[at - 1] == ' ';
            score += at < nameEnd ? (at == 0 ? 0 : begins ? 1 : 2) : 6;
        }
        if (!all)
            continue;
        const auto originKept = query.origins.empty() || query.origins.contains(item.origin);
        const auto deviceKept = query.devices.empty() || query.devices.contains(item.device);
        if (deviceKept)
            ++origins[item.origin];
        if (originKept && item.device.isNotEmpty())
            ++devices[item.device];
        if (!originKept || !deviceKept)
            continue;
        result.rows.push_back(static_cast<int>(index));
        scores.push_back(score);
    }
    if (query.sort == Sort::relevance) {
        if (!words.empty()) {
            std::vector<int> order(result.rows.size());
            for (std::size_t index = 0; index < order.size(); ++index)
                order[index] = static_cast<int>(index);
            std::stable_sort(order.begin(), order.end(), [&scores](const int a, const int b) {
                return scores[static_cast<std::size_t>(a)] < scores[static_cast<std::size_t>(b)];
            });
            std::vector<int> rows;
            rows.reserve(order.size());
            for (const auto place : order)
                rows.push_back(result.rows[static_cast<std::size_t>(place)]);
            result.rows = std::move(rows);
        }
    } else {
        const auto value = [&data, &query](const int row) {
            const auto& item = data.items[static_cast<std::size_t>(row)];
            switch (query.sort) {
            case Sort::branch: return static_cast<std::int64_t>(item.branchRank);
            case Sort::device: return static_cast<std::int64_t>(item.deviceRank);
            case Sort::origin: return static_cast<std::int64_t>(item.originRank);
            case Sort::state: return item.missingBytes + (item.missing ? 1 : 0);
            default: return static_cast<std::int64_t>(item.nameRank);
            }
        };
        std::stable_sort(result.rows.begin(), result.rows.end(), [&](const int a, const int b) {
            return query.ascending ? value(a) < value(b) : value(a) > value(b);
        });
    }
    const auto listed = [](const std::map<Text, int>& counts, const std::set<Text>& chosen) {
        std::vector<std::pair<Text, int>> list(counts.begin(), counts.end());
        // A chosen value stays shown, even with nothing left of it.
        for (const auto& value : chosen)
            if (!counts.contains(value))
                list.emplace_back(value, 0);
        std::stable_sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        return list;
    };
    result.origins = listed(origins, query.origins);
    result.devices = listed(devices, query.devices);
    result.ms = nowMs() - started;
    return result;
}

// ---- Favourites and recent -----------------------------------------------------------------------------

bool LibraryCatalog::favourite(const std::string& id) const
{
    if (id.starts_with("sound:")) {
        const auto* record = studio_.samples().find(Text(id.substr(6)));
        return record != nullptr && record->favourite;
    }
    return favourites_.contains(id);
}

void LibraryCatalog::setFavourite(const std::string& id, const bool favourite)
{
    if (id.starts_with("sound:")) {
        (void) studio_.samples().setFavourite(Text(id.substr(6)), favourite);
    } else {
        if (favourite)
            favourites_.insert(id);
        else
            favourites_.erase(id);
        std::vector<std::string> sorted(favourites_.begin(), favourites_.end());
        std::sort(sorted.begin(), sorted.end());
        cydaw::base::TextList lines;
        for (const auto& line : sorted)
            lines.add(line);
        studio_.samples().setSetting(favouritesKey, lines.joinIntoString("\n"));
    }
    changed();
}

void LibraryCatalog::addRecent(const std::string& id)
{
    if (id.empty() || (!recent_.empty() && recent_.front() == id))
        return;
    std::erase(recent_, id);
    recent_.insert(recent_.begin(), id);
    if (recent_.size() > recentCount)
        recent_.resize(recentCount);
    cydaw::base::TextList lines;
    for (const auto& line : recent_)
        lines.add(line);
    studio_.samples().setSetting(recentKey, lines.joinIntoString("\n"));
    changed();
}

} // namespace cydaw::v2
