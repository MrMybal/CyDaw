#pragma once

#include <cydaw/base/File.h>
#include <cydaw/base/PathTrust.h>
#include <cydaw/base/Text.h>

#include <atomic>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "Studio.h"
#include "Widgets.h"

// What a project names and CyDAW could not bring back: sounds that are not
// where they were, plug-ins not found, not allowed or refusing their
// settings, servers not contacted. Everything stays in the project; here it
// is found again: one file located (the others that moved with it follow), a
// folder searched on a thread, a plug-in allowed or started from elsewhere.
// Shown by MissingFilesView, driven by the missing_files command.

namespace cydaw::v2 {

class MissingFiles final {
public:
    using Offline = app::IsolatedPluginHost::Offline;
    struct Plugin {
        TrackRef track;
        std::size_t slot {}; // on an audio track; an instrument has one
        cydaw::base::Text name;
        cydaw::base::File file;
        Offline reason {};
        cydaw::base::Text status;
    };

    explicit MissingFiles(Studio& studio) : studio_(studio) {}
    ~MissingFiles() { stopSearch(); }
    MissingFiles(const MissingFiles&) = delete;
    MissingFiles& operator=(const MissingFiles&) = delete;

    [[nodiscard]] std::vector<cydaw::base::File> audio() const { return studio_.engine().missingAudioFiles(); }

    [[nodiscard]] std::vector<Plugin> plugins() const
    {
        std::vector<Plugin> list;
        auto& engine = studio_.engine();
        for (std::size_t index = 0; index < engine.trackCount(); ++index) {
            const auto slots = engine.trackPlugins(index);
            for (std::size_t slot = 0; slot < slots.size(); ++slot)
                if (slots[slot].offline != Offline::none)
                    list.push_back({ TrackRef { false, index, 0 }, slot, slots[slot].name, slots[slot].file, slots[slot].offline,
                                     slots[slot].status });
        }
        for (const auto& track : engine.midiTrackSummaries())
            if (const auto* host = engine.midiTrackPlugin(track.id); host != nullptr && host->offlineReason() != Offline::none)
                list.push_back({ TrackRef { true, 0, track.id }, 0, host->pluginName(), host->pluginFile(), host->offlineReason(),
                                 host->statusMessage() });
        return list;
    }

    [[nodiscard]] bool empty() const { return audio().empty() && plugins().empty() && studio_.refusedHosts().empty(); }

    // One file found by the user; those that moved with it (the same folder,
    // or one beside it) follow. How many files are back.
    std::size_t locate(const cydaw::base::File& missing, const cydaw::base::File& found)
    {
        allowServerOf(found);
        if (studio_.engine().relinkAudio(missing, found) == 0)
            return 0;
        std::size_t back = 1;
        // What the two paths end with alike stays; what comes before moved.
        auto was = missing.getParentDirectory();
        auto now = found.getParentDirectory();
        while (was.getFileName().equalsIgnoreCase(now.getFileName()) && was.getParentDirectory() != was
               && now.getParentDirectory() != now && was != now) {
            was = was.getParentDirectory();
            now = now.getParentDirectory();
        }
        const auto wasPath = was.getFullPathName();
        for (const auto& other : audio()) {
            const auto path = other.getFullPathName();
            if (!path.startsWithIgnoreCase(wasPath))
                continue;
            const auto candidate = now.getChildFile(path.substring(wasPath.length()).trimCharactersAtStart("\\/"));
            if (candidate.existsAsFile() && studio_.engine().relinkAudio(other, candidate) != 0)
                ++back;
        }
        studio_.markDirty();
        return back;
    }

    // The missing sounds looked for by name in a folder and those inside it,
    // on a thread; poll() puts them back.
    bool search(const cydaw::base::File& folder)
    {
        allowServerOf(folder);
        if (!folder.isDirectory())
            return false;
        stopSearch();
        std::map<std::string, std::vector<cydaw::base::File>> wanted;
        for (const auto& file : audio())
            wanted[key(file)];
        if (wanted.empty())
            return false;
        folder_ = folder;
        found_ = std::move(wanted);
        stop_ = false;
        done_ = false;
        seen_ = 0;
        running_ = true;
        thread_ = std::thread([this, folder] {
            for (const auto& entry : cydaw::base::RangedDirectoryIterator(folder, true, "*", cydaw::base::File::findFiles)) {
                if (stop_.load(std::memory_order_relaxed))
                    break;
                seen_.fetch_add(1, std::memory_order_relaxed);
                const auto file = entry.getFile();
                if (const auto match = found_.find(key(file)); match != found_.end() && match->second.size() < 16)
                    match->second.push_back(file);
            }
            done_.store(true, std::memory_order_release);
        });
        return true;
    }
    [[nodiscard]] bool searching() const noexcept { return running_; }
    [[nodiscard]] int seen() const noexcept { return seen_.load(std::memory_order_relaxed); }
    [[nodiscard]] const cydaw::base::File& searchedFolder() const noexcept { return folder_; }
    void stopSearch()
    {
        stop_ = true;
        if (thread_.joinable())
            thread_.join();
        running_ = false;
    }

    // Once a frame: how many sounds a finished search put back, once.
    std::optional<std::size_t> poll()
    {
        if (!running_ || !done_.load(std::memory_order_acquire))
            return std::nullopt;
        stopSearch();
        std::size_t back {};
        for (const auto& missing : audio()) {
            const auto match = found_.find(key(missing));
            if (match == found_.end() || match->second.empty())
                continue;
            // Several of that name: the one whose folders are the most alike.
            const cydaw::base::File* best {};
            auto alike = -1;
            for (const auto& file : match->second)
                if (const auto same = sameFolders(missing, file); same > alike) {
                    alike = same;
                    best = &file;
                }
            if (studio_.engine().relinkAudio(missing, *best) != 0)
                ++back;
        }
        found_.clear();
        if (back != 0)
            studio_.markDirty();
        lastFound_ = back;
        return back;
    }
    [[nodiscard]] std::optional<std::size_t> lastFound() const noexcept { return lastFound_; }

    // A plug-in started in its place: from another file when it is given,
    // without the settings it refuses when asked. Its approval is kept.
    cydaw::base::Result start(const Plugin& plugin, const cydaw::base::File& from = {}, const bool keepSettings = true)
    {
        const auto file = from != cydaw::base::File {} ? wholePlugin(from) : plugin.file;
        allowServerOf(file);
        if (!file.exists())
            return cydaw::base::Result::fail(ui::Ls("Plug-in introuvable : ", "Plug-in not found: ") + file.getFullPathName());
        auto& engine = studio_.engine();
        auto result = cydaw::base::Result::ok();
        if (plugin.track.midi) {
            cydaw::base::MemoryBlock settings;
            if (auto* host = engine.midiTrackPlugin(plugin.track.midiId); host != nullptr && keepSettings)
                (void) host->getCachedState(settings);
            result = engine.setMidiTrackPlugin(plugin.track.midiId, file, keepSettings ? &settings : nullptr);
        } else {
            result = engine.reloadTrackPlugin(plugin.track.audioIndex, plugin.slot, file, keepSettings);
        }
        if (result.failed())
            return result;
        studio_.allowPlugin(file);
        studio_.markDirty();
        return result;
    }

    void allowServer(const std::string& host)
    {
        studio_.allowHost(host);
        retry();
    }

    // Everything looked for again where the project says it is (a drive
    // plugged back in). How many things are back.
    std::size_t retry()
    {
        const auto sounds = audio().size();
        studio_.engine().retryMissingAudio();
        std::size_t back = sounds - std::min(sounds, audio().size());
        for (const auto& plugin : plugins())
            if (plugin.reason != Offline::notAllowed && plugin.reason != Offline::stateRefused && plugin.file.exists()
                && studio_.pluginAllowed(plugin.file) && start(plugin).wasOk())
                ++back;
        return back;
    }

private:
    [[nodiscard]] static std::string key(const cydaw::base::File& file) { return file.getFileName().toLowerCase().toStdString(); }

    // A file picked inside a plug-in's folder (Name.vst3/Contents/...): the plug-in.
    [[nodiscard]] static cydaw::base::File wholePlugin(const cydaw::base::File& picked)
    {
        for (auto folder = picked.getParentDirectory(); folder.getParentDirectory() != folder; folder = folder.getParentDirectory())
            if (folder.hasFileExtension("vst3;lv2;clap"))
                return folder;
        return picked;
    }

    void allowServerOf(const cydaw::base::File& file)
    {
        if (cydaw::base::path_trust::isRefused(file.path()))
            studio_.allowHost(cydaw::base::path_trust::hostOf(file.path()));
    }

    // How many folder names the two paths share, from the file up.
    [[nodiscard]] static int sameFolders(const cydaw::base::File& a, const cydaw::base::File& b)
    {
        auto first = a.getParentDirectory();
        auto second = b.getParentDirectory();
        auto same = 0;
        while (first.getFileName().isNotEmpty() && first.getFileName().equalsIgnoreCase(second.getFileName())) {
            ++same;
            first = first.getParentDirectory();
            second = second.getParentDirectory();
        }
        return same;
    }

    Studio& studio_;
    std::thread thread_;
    std::atomic<bool> stop_ {};
    std::atomic<bool> done_ {};
    std::atomic<int> seen_ {};
    bool running_ {};
    cydaw::base::File folder_;
    // By file name: filled by the thread, read once it is done.
    std::map<std::string, std::vector<cydaw::base::File>> found_;
    std::optional<std::size_t> lastFound_;
};

} // namespace cydaw::v2
