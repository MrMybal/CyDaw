#include <cydaw/base/EventLoop.h>
#include <cydaw/base/File.h>
#include <cydaw/base/Text.h>
#include <cydaw/base/Thread.h>
#pragma once

#include "LibraryTaxonomy.h"
#include "PluginScan.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Everything the library shows but the sounds (which have the SampleCatalog,
// made for fifty thousand of them): the instruments, the presets of every
// device and the whole chains, the effects, the sound models, the template
// projects and the sound banks, each as one item with the same fields — what
// it is, where it is filed, where it comes from, its licence, whether it is
// here. The folders are read on a thread of its own and the list kept in
// memory, made again when something it depends on changed: opening the
// library never waits for the disk.
//
// The favourites and what was used last belong to it as well (the sounds'
// favourites stay in the sample library).

namespace cydaw::v2 {

class Studio;

class LibraryCatalog final {
public:
    enum class What {
        device,     // a card of CyDAW's: a synth, an effect, a brick
        sampled,    // a factory instrument: a bank's samples on a sampler
        mine,       // a device of the person's (.cydawdevice)
        plugin,     // an external plug-in
        preset,     // a card's settings (.cypreset)
        chain,      // one of CyDAW's whole chains
        myChain,    // the person's (.cypreset of a chain)
        model,      // a sound model (.cysound)
        project,    // a template
        bank
    };
    struct Item {
        library::Kind kind { library::Kind::effect };
        What what { What::device };
        std::string id; // the same from one session to the next
        cydaw::base::Text name;
        cydaw::base::Text branch;
        cydaw::base::Text branchText;
        cydaw::base::Text device; // the device a preset belongs to, as shown
        cydaw::base::Text key;    // what is loaded: a device, a factory instrument, a chain, a bank
        cydaw::base::Text origin;
        cydaw::base::Text author;
        cydaw::base::Text licence;
        cydaw::base::Text licenceUrl;
        cydaw::base::Text home; // where it comes from (a page)
        cydaw::base::Text description;
        cydaw::base::Text range;
        cydaw::base::File file;
        // It plays notes, or works on them: what it can be put on.
        bool instrument {};
        bool notes {};
        bool personal {};
        // Its sounds are not all here: how much there is to fetch, or to make
        // (`generated`: CyDAW makes them on this computer).
        bool missing {};
        bool generated {};
        std::int64_t missingBytes {};
        cydaw::base::TextList banks;
        // A sampled instrument that has a sound model as well.
        bool hasModel {};
        std::string haystack;
        int branchRank {};
        int nameRank {};
        int originRank {};
        int deviceRank {};
    };
    struct Data {
        std::vector<Item> items;
        std::unordered_map<std::string, int> byId;
        double readMs {};     // on its thread: the folders
        double snapshotMs {}; // on the interface's: what the studio knows
        int generation {};
        [[nodiscard]] const Item* find(const std::string& id) const;
    };

    enum class Sort { relevance, name, branch, device, origin, state };
    struct Query {
        std::uint32_t kinds { ~0u }; // a bit per library::Kind
        cydaw::base::Text branch;
        cydaw::base::Text text;
        std::set<cydaw::base::Text> origins;
        std::set<cydaw::base::Text> devices;
        bool installedOnly {};
        // Only these (the favourites).
        const std::unordered_set<std::string>* only {};
        // What may be shown at all here (a "+" offers what can go there).
        std::function<bool(const Item&)> scope;
        Sort sort { Sort::relevance };
        bool ascending { true };
    };
    struct Result {
        std::vector<int> rows;
        // What the other filters leave of each value, the most frequent first.
        std::vector<std::pair<cydaw::base::Text, int>> origins;
        std::vector<std::pair<cydaw::base::Text, int>> devices;
        double ms {};
    };

    explicit LibraryCatalog(Studio& studio);
    ~LibraryCatalog();

    // Once a frame while something shows it: reads again what changed.
    void tick();
    // Reads the folders again now (a file added by hand).
    void refresh() { wanted_ = true; }
    [[nodiscard]] std::shared_ptr<const Data> data() const;
    // Read, with what is on disk of it known.
    [[nodiscard]] bool settled() const noexcept { return data_ != nullptr && counted_ && !reading_; }
    void addOnChange(const void* owner, std::function<void()> callback);
    void removeOnChange(const void* owner);

    [[nodiscard]] static Result run(const Data& data, const Query& query);

    // ---- The plug-ins, looked for the first time something needs them -----------
    [[nodiscard]] PluginScan& plugins() noexcept { return plugins_; }
    [[nodiscard]] cydaw::base::TextList pluginFolders() const;
    void setPluginFolders(const cydaw::base::TextList& folders);

    // ---- Favourites and recent (by id; a sound's is "sound:" and its path) -------
    [[nodiscard]] const std::unordered_set<std::string>& favourites() const noexcept { return favourites_; }
    [[nodiscard]] bool favourite(const std::string& id) const;
    void setFavourite(const std::string& id, bool favourite);
    [[nodiscard]] const std::vector<std::string>& recent() const noexcept { return recent_; }
    void addRecent(const std::string& id);
    // Moves on with the favourites, the recent ones, the data.
    [[nodiscard]] int revision() const noexcept { return revision_; }

private:
    struct Snapshot;
    void startRead();
    [[nodiscard]] std::uint64_t signature() const;
    [[nodiscard]] static std::shared_ptr<Data> read(const Snapshot& snapshot);
    void changed();

    Studio& studio_;
    mutable std::mutex mutex_;
    std::shared_ptr<const Data> data_;
    std::vector<std::pair<const void*, std::function<void()>>> callbacks_;
    PluginScan plugins_;
    std::unordered_set<std::string> favourites_;
    std::vector<std::string> recent_;
    bool wanted_ { true };
    bool reading_ {};
    std::size_t prepareStep_ {};
    bool prepared_ {};
    bool counted_ {}; // what is on disk of every instrument is known
    bool warmed_ {};
    int generation_ {};
    int revision_ {};
    std::uint64_t signature_ {};
    double checkedAt_ {};
    double readAt_ {};
    cydaw::base::ThreadPool pool_ { 1 };

    template<class> friend class cydaw::base::WeakReference;
    cydaw::base::CallbackLifetime callbackLifetime_;
};

} // namespace cydaw::v2
