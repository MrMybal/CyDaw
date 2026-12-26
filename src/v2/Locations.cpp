#include <cydaw/base/Utilities.h>
#include <cydaw/base/Thread.h>
#include <cydaw/base/File.h>
#include "Locations.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <utility>
#include <vector>

namespace cydaw::v2::locations {

namespace {

std::mutex& settingsLock()
{
    static std::mutex lock;
    return lock;
}

std::map<Location, cydaw::base::File>& chosen()
{
    static std::map<Location, cydaw::base::File> folders;
    return folders;
}

std::atomic<bool>& saving()
{
    static std::atomic<bool> on { true };
    return on;
}

cydaw::base::File localData()
{
    if (const auto root = cydaw::base::File::getPortableRoot(); root != cydaw::base::File{})
        return root.getChildFile("UserData/data/CyDAW");
   #if defined(_WIN32)
    return cydaw::base::File::getSpecialLocation(cydaw::base::File::windowsLocalAppData).getChildFile("CyDAW");
   #else
    return cydaw::base::File::getSpecialLocation(cydaw::base::File::userApplicationDataDirectory).getChildFile("CyDAW");
   #endif
}

cydaw::base::File documents()
{
    return cydaw::base::File::getSpecialLocation(cydaw::base::File::userDocumentsDirectory).getChildFile("CyDAW");
}

void save(const std::map<Location, cydaw::base::File>& folders)
{
    if (!saving().load())
        return;
    auto* list = new cydaw::base::Object();
    for (const auto& [location, folder] : folders) {
        auto path = folder.getFullPathName();
        if (const auto portable = cydaw::base::File::getPortableRoot(); portable != cydaw::base::File{}) {
            const auto relative = folder.path().lexically_relative(portable.path());
            if (!relative.empty() && !relative.is_absolute() && *relative.begin() != "..") {
                const auto utf8 = relative.generic_u8string();
                path = "portable:" + cydaw::base::Text::fromUTF8(reinterpret_cast<const char*>(utf8.data()), int(utf8.size()));
            }
        }
        list->setProperty(key(location), path);
    }
    auto* root = new cydaw::base::Object();
    root->setProperty("format", "CyDAW Locations");
    root->setProperty("version", 2);
    root->setProperty("folders", cydaw::base::Value(list));
    const auto file = settingsFile();
    (void) file.getParentDirectory().createDirectory();
    (void) file.replaceWithText(cydaw::base::JSON::toString(cydaw::base::Value(root)));
}

} // namespace

const char* key(const Location location)
{
    switch (location) {
    case Location::banks: return "banks";
    case Location::downloads: return "downloads";
    case Location::cache: return "cache";
    case Location::companion: return "companion";
    case Location::aiModels: return "aiModels";
    case Location::soundModels: return "soundModels";
    case Location::devices: return "devices";
    case Location::pluginExports: return "pluginExports";
    case Location::presets: return "presets";
    case Location::mixes: return "mixes";
    case Location::foundry: return "foundry";
    case Location::processings: return "processings";
    case Location::controllers: return "controllers";
    }
    return "";
}

std::optional<Location> fromKey(const cydaw::base::Text& name)
{
    for (const auto location : allLocations)
        if (name == key(location))
            return location;
    return std::nullopt;
}

cydaw::base::File defaultFolder(const Location location)
{
    switch (location) {
    case Location::banks:
        if (const auto other = cydaw::base::SystemStats::getEnvironmentVariable("CYDAW_BANKS_DIR", {}); other.isNotEmpty())
            return cydaw::base::File(other);
        return localData().getChildFile("Banks");
    case Location::downloads: return localData().getChildFile("Downloads");
    case Location::cache:
        if (const auto root = cydaw::base::File::getPortableRoot(); root != cydaw::base::File{})
            return root.getChildFile("UserData/cache/CyDAW");
        return localData().getChildFile("Cache");
    // Local, not roaming: with PyTorch for CUDA it weighs a few gigabytes.
    case Location::companion: return localData().getChildFile("companion");
    // Local too: a model weighs from a few hundred megabytes to a gigabyte.
    case Location::aiModels: return localData().getChildFile("Models");
    case Location::soundModels: return documents().getChildFile("Sound Models");
    case Location::devices: return documents().getChildFile("Devices");
    case Location::pluginExports: return documents().getChildFile("Plugin Exports");
    case Location::presets: return documents().getChildFile("Presets");
    case Location::mixes: return documents().getChildFile("Mixes");
    case Location::foundry: return documents().getChildFile("Foundry");
    case Location::processings: return documents().getChildFile("Processings");
    case Location::controllers: return documents().getChildFile("Controllers");
    }
    return localData();
}

cydaw::base::File folder(const Location location)
{
    {
        const std::scoped_lock lock(settingsLock());
        if (const auto found = chosen().find(location); found != chosen().end())
            return found->second;
    }
    return defaultFolder(location);
}

bool isDefault(const Location location)
{
    const std::scoped_lock lock(settingsLock());
    return !chosen().contains(location);
}

cydaw::base::File settingsFile()
{
    if (const auto other = cydaw::base::SystemStats::getEnvironmentVariable("CYDAW_LOCATIONS_FILE", {}); other.isNotEmpty())
        return cydaw::base::File(other);
    return cydaw::base::File::getSpecialLocation(cydaw::base::File::userApplicationDataDirectory)
        .getChildFile("CyDAW")
        .getChildFile("Locations.json");
}

void load()
{
    const auto json = cydaw::base::JSON::parse(settingsFile().loadFileAsString());
    const std::scoped_lock lock(settingsLock());
    chosen().clear();
    if (const auto* folders = json.getProperty("folders", {}).getDynamicObject())
        for (const auto& [name, value] : folders->getProperties())
            if (const auto location = fromKey(name.toString()); location.has_value())
                if (const auto path = value.toString(); path.startsWith("portable:")) {
                    const auto portable = cydaw::base::File::getPortableRoot();
                    const auto relative = std::filesystem::u8path(path.substring(9).toStdString()).lexically_normal();
                    if (portable != cydaw::base::File{} && !relative.empty() && !relative.is_absolute() && *relative.begin() != "..")
                        chosen()[*location] = cydaw::base::File(portable.path() / relative);
                } else if (cydaw::base::File::isAbsolutePath(path))
                    chosen()[*location] = cydaw::base::File(path);
    // Settings from before the controllers had a folder: beside the user's
    // others, when all of them were put in one place.
    if (static_cast<int>(json.getProperty("version", 1)) < 2) {
        cydaw::base::File root;
        auto together = true;
        for (const auto location : { Location::soundModels, Location::devices, Location::presets, Location::mixes, Location::foundry,
                                     Location::processings }) {
            const auto found = chosen().find(location);
            const auto parent = found != chosen().end() ? found->second.getParentDirectory() : cydaw::base::File {};
            together = together && parent != cydaw::base::File {} && (root == cydaw::base::File {} || parent == root);
            root = parent;
        }
        if (together)
            chosen().try_emplace(Location::controllers, inside(Location::controllers, root));
    }
}

void setSaving(const bool on)
{
    saving() = on;
}

namespace {
std::atomic<int> revisions {};
} // namespace

int revision() noexcept
{
    return revisions.load();
}

void written() noexcept
{
    ++revisions;
}

void set(const Location location, const cydaw::base::File& where)
{
    std::map<Location, cydaw::base::File> folders;
    {
        const std::scoped_lock lock(settingsLock());
        if (where == cydaw::base::File {} || where == defaultFolder(location))
            chosen().erase(location);
        else
            chosen()[location] = where;
        folders = chosen();
    }
    save(folders);
    written();
}

bool downloaded(const Location location)
{
    return location == Location::banks || location == Location::downloads || location == Location::cache
           || location == Location::companion || location == Location::aiModels;
}

cydaw::base::File inside(const Location location, const cydaw::base::File& root)
{
    return root.getChildFile(defaultFolder(location).getFileName());
}

bool movable(const Location location)
{
    return location != Location::downloads && location != Location::pluginExports;
}

cydaw::base::Array<cydaw::base::File> contentOf(const Location location, const cydaw::base::File& where)
{
    cydaw::base::Array<cydaw::base::File> items;
    if (!where.isDirectory())
        return items;
    switch (location) {
    case Location::banks:
        // A bank is a folder with its bank.json; the lists beside them.
        for (const auto& child : where.findChildFiles(cydaw::base::File::findDirectories, false))
            if (child.getChildFile("bank.json").existsAsFile())
                items.add(child);
        for (const auto& pattern : { "banks.json", "manifest.json", "*-tree.json" })
            items.addArray(where.findChildFiles(cydaw::base::File::findFiles, false, pattern));
        break;
    case Location::cache:
        // VST3 builds stay: CMake's build folder cannot move (it is made again).
        if (const auto samples = where.getChildFile("samples"); samples.isDirectory())
            items.add(samples);
        break;
    case Location::aiModels:
        // A folder by model, each with its versions.
        for (const auto& child : where.findChildFiles(cydaw::base::File::findDirectories, false))
            if (!child.findChildFiles(cydaw::base::File::findFiles, true, "receipt.json").isEmpty())
                items.add(child);
        break;
    case Location::companion:
        // The environment itself, when it is one.
        if (where.getChildFile("pyvenv.cfg").existsAsFile())
            items.addArray(where.findChildFiles(cydaw::base::File::findFilesAndDirectories, false));
        break;
    case Location::soundModels:
        items.addArray(where.findChildFiles(cydaw::base::File::findFiles, false, "*.cysound"));
        break;
    case Location::devices:
        items.addArray(where.findChildFiles(cydaw::base::File::findFiles, false, "*.cydawdevice"));
        break;
    case Location::presets:
        // A folder by kind: devices', plug-ins', chains'.
        for (const auto* kind : { "device", "plugin", "chain" })
            if (const auto folder = where.getChildFile(kind); folder.isDirectory())
                items.add(folder);
        break;
    case Location::processings:
        items.addArray(where.findChildFiles(cydaw::base::File::findFiles, false, "*.cyprocess"));
        break;
    case Location::controllers:
        // The controllers' profiles and the external synths' descriptions.
        for (const auto* kind : { "Profiles", "Synths" })
            if (const auto folder = where.getChildFile(kind); folder.isDirectory())
                items.add(folder);
        break;
    case Location::mixes:
    case Location::foundry:
        // The sound files made there.
        for (const auto* pattern : { "*.wav", "*.flac", "*.aiff", "*.aif", "*.ogg" })
            items.addArray(where.findChildFiles(cydaw::base::File::findFiles, false, pattern));
        break;
    case Location::downloads:
    case Location::pluginExports:
        break;
    }
    return items;
}

// ---- Moving ----------------------------------------------------------------------------

Move::Move(const Location location, cydaw::base::File from, cydaw::base::File to)
    : cydaw::base::Thread("CyDAW location move"), location_(location), from_(std::move(from)), to_(std::move(to))
{
    startThread(cydaw::base::Thread::Priority::low);
}

Move::~Move()
{
    stopThread(-1);
}

Move::Progress Move::progress() const
{
    const std::scoped_lock lock(mutex_);
    return progress_;
}

void Move::cancel()
{
    signalThreadShouldExit();
}

void Move::fail(const cydaw::base::Text& error)
{
    const std::scoped_lock lock(mutex_);
    progress_.error = error;
    progress_.finished = true;
}

void Move::run()
{
    const auto items = contentOf(location_, from_);
    if (!to_.createDirectory()) {
        fail("cannot make " + to_.getFullPathName());
        return;
    }
    const auto serial = from_.getVolumeSerialNumber();
    const auto sameDrive = serial != 0 && serial == to_.getVolumeSerialNumber();

    // On the same drive an item is renamed at once; the others are copied
    // file by file.
    struct Copy {
        cydaw::base::File source;
        cydaw::base::File target;
        std::int64_t size {};
    };
    std::vector<Copy> copies;
    cydaw::base::Array<cydaw::base::File> sources;
    // Renamed at once: renamed back if the move is cancelled or fails.
    std::vector<std::pair<cydaw::base::File, cydaw::base::File>> renamed;
    for (const auto& item : items) {
        const auto target = to_.getChildFile(item.getFileName());
        if (sameDrive && !target.exists() && item.moveFileTo(target)) {
            renamed.emplace_back(item, target);
            continue;
        }
        sources.add(item);
        if (item.isDirectory()) {
            for (const auto& entry : cydaw::base::RangedDirectoryIterator(item, true, "*", cydaw::base::File::findFiles))
                copies.push_back({ entry.getFile(), target.getChildFile(entry.getFile().getRelativePathFrom(item)),
                                   entry.getFileSize() });
        } else {
            copies.push_back({ item, target, item.getSize() });
        }
    }
    {
        const std::scoped_lock lock(mutex_);
        for (const auto& copy : copies)
            progress_.total += copy.size;
    }

    // Copies first: the originals go only once every one is there.
    cydaw::base::Array<cydaw::base::File> made;
    const auto undo = [&made, &renamed] {
        for (const auto& file : made)
            (void) file.deleteFile();
        for (const auto& [item, target] : renamed)
            (void) target.moveFileTo(item);
    };
    // The originals that may go: those now in the new folder, the same.
    cydaw::base::Array<cydaw::base::File> copied;
    auto kept = 0;
    for (const auto& copy : copies) {
        if (threadShouldExit()) {
            undo();
            const std::scoped_lock lock(mutex_);
            progress_.cancelled = progress_.finished = true;
            return;
        }
        {
            const std::scoped_lock lock(mutex_);
            progress_.current = copy.source.getFileName();
        }
        // Already there (a merge): kept as it is when it is the same file. A
        // different file of that name is not overwritten, and the original
        // stays where it was.
        if (copy.target.exists()) {
            if (copy.target.existsAsFile() && copy.target.getSize() == copy.size
                && copy.target.hasIdenticalContentTo(copy.source))
                copied.add(copy.source);
            else
                ++kept;
        } else {
            // A folder can be written to while it moves (the sounds' index in
            // the cache): a file being written is waited for, one gone since
            // the list was made is no failure.
            auto ok = false;
            for (auto attempt = 0; attempt < 20 && !ok && copy.source.existsAsFile() && !threadShouldExit(); ++attempt) {
                if (attempt > 0)
                    (void) wait(50);
                ok = copy.target.getParentDirectory().createDirectory().wasOk() && copy.source.copyFileTo(copy.target);
            }
            if (!ok) {
                (void) copy.target.deleteFile();
                if (!copy.source.existsAsFile() || threadShouldExit())
                    continue;
                undo();
                fail("cannot copy " + copy.source.getFullPathName());
                return;
            }
            made.add(copy.target);
            copied.add(copy.source);
        }
        const std::scoped_lock lock(mutex_);
        progress_.done += copy.size;
    }
    for (const auto& file : copied)
        (void) file.deleteFile();
    // The folders emptied go, deepest first; one still holding a kept file stays.
    for (const auto& source : sources)
        if (source.isDirectory()) {
            cydaw::base::Array<cydaw::base::File> folders;
            for (const auto& entry : cydaw::base::RangedDirectoryIterator(source, true, "*", cydaw::base::File::findDirectories))
                folders.add(entry.getFile());
            std::sort(folders.begin(), folders.end(), [](const cydaw::base::File& a, const cydaw::base::File& b) {
                return a.getFullPathName().length() > b.getFullPathName().length();
            });
            folders.add(source);
            for (const auto& folder : folders)
                if (folder.getNumberOfChildFiles(cydaw::base::File::findFilesAndDirectories | cydaw::base::File::ignoreHiddenFiles) == 0)
                    (void) folder.deleteRecursively();
        }
    const std::scoped_lock lock(mutex_);
    progress_.current.clear();
    progress_.kept = kept;
    progress_.finished = true;
}

} // namespace cydaw::v2::locations
