#include <cydaw/base/Utilities.h>
#include <cydaw/base/Thread.h>
#include <cydaw/base/File.h>
#include <cydaw/base/Text.h>
#pragma once


#include <array>
#include <atomic>
#include <mutex>
#include <optional>

// Where CyDAW keeps what it downloads, builds and makes. Each folder is chosen
// in Options › Emplacements and kept in %APPDATA%/CyDAW/Locations.json (only
// those moved from their default):
//
//   banks          the sound banks' samples                %LOCALAPPDATA%/CyDAW/Banks
//   downloads      files on their way (.part)              %LOCALAPPDATA%/CyDAW/Downloads
//   cache          the sample index, VST3 builds           %LOCALAPPDATA%/CyDAW/Cache
//   companion      the Python companion's environment      %LOCALAPPDATA%/CyDAW/companion
//   aiModels       the models the semantic search runs     %LOCALAPPDATA%/CyDAW/Models
//   soundModels    the sound models made here              Documents/CyDAW/Sound Models
//   devices        My devices                              Documents/CyDAW/Devices
//   pluginExports  exported plug-ins' projects             Documents/CyDAW/Plugin Exports
//   presets        the presets made here                   Documents/CyDAW/Presets
//   mixes          the DJ mixes recorded                   Documents/CyDAW/Mixes
//   foundry        the Foundry's new sound files           Documents/CyDAW/Foundry
//   processings    the processings made here (.cyprocess)  Documents/CyDAW/Processings
//   controllers    controller profiles, synth descriptions Documents/CyDAW/Controllers
//
// CYDAW_BANKS_DIR moves the banks' default (tools/factory_content reads it,
// and this file, too); CYDAW_LOCATIONS_FILE names another file (a test's).
// "All in one folder" (Studio::setAllLocations) puts each in its own folder
// inside one chosen (inside()), the downloaded ones and, if asked, the
// person's creations too. An automated session (control port) never saves.

namespace cydaw::v2 {

enum class Location { banks, downloads, cache, companion, aiModels, soundModels, devices, pluginExports, presets, mixes,
                      foundry, processings, controllers };
inline constexpr std::array allLocations { Location::banks,       Location::downloads, Location::cache,
                                           Location::companion,   Location::aiModels,  Location::soundModels,
                                           Location::devices,     Location::presets,   Location::pluginExports,
                                           Location::mixes,       Location::foundry,   Location::processings,
                                           Location::controllers };

namespace locations {

// A path read from a list (a bank's files, a model's): relative and staying
// in the folder it names a file of. On Windows "/x", "\\host\x" and "C:x"
// are not taken as relative, though JUCE would.
[[nodiscard]] inline bool staysInside(const cydaw::base::Text& path)
{
    return path.isNotEmpty() && !path.contains("..") && !cydaw::base::File::isAbsolutePath(path) && !path.startsWithChar('/')
           && !path.startsWithChar('\\') && !path.containsChar(':');
}
// One folder's name (a model's id, its version): no path in it.
[[nodiscard]] inline bool isPlainName(const cydaw::base::Text& name)
{
    return staysInside(name) && !name.containsAnyOf("/\\") && name != ".";
}

[[nodiscard]] cydaw::base::File folder(Location location);
[[nodiscard]] cydaw::base::File defaultFolder(Location location);
[[nodiscard]] bool isDefault(Location location);
[[nodiscard]] const char* key(Location location);
[[nodiscard]] std::optional<Location> fromKey(const cydaw::base::Text& key);
[[nodiscard]] cydaw::base::File settingsFile();
// Read once, at the start.
void load();
// Off for an automated session without a file of its own: it reads the
// person's choices and never changes them.
void setSaving(bool saving);
// Chosen ({}: back to the default), nothing moved; saved at once.
void set(Location location, const cydaw::base::File& folder);
// What the lists made from these folders depend on: moves with each folder
// changed, and with each file of the person's written there (written()).
[[nodiscard]] int revision() noexcept;
void written() noexcept;

// What CyDAW put in a folder of this kind: what a move takes along, never
// anything else the folder may hold. Empty for the kinds nothing is moved
// from (files on their way, exports).
[[nodiscard]] cydaw::base::Array<cydaw::base::File> contentOf(Location location, const cydaw::base::File& folder);
[[nodiscard]] bool movable(Location location);
// What CyDAW downloads, builds and installs (banks, files on their way, cache,
// companion, AI models), as opposed to what the person makes with it.
[[nodiscard]] bool downloaded(Location location);
// Its folder inside a folder that holds them all ("Banks", "Cache"...).
[[nodiscard]] cydaw::base::File inside(Location location, const cydaw::base::File& root);

// A location's content taken to another folder on a thread of its own:
// renamed on the same drive, else copied, then the originals deleted once
// every copy is there (cancelled: the copies go, the originals stay).
class Move final : private cydaw::base::Thread {
public:
    Move(Location location, cydaw::base::File from, cydaw::base::File to);
    ~Move() override;

    struct Progress {
        std::int64_t done {};
        std::int64_t total {};
        cydaw::base::Text current;
        bool finished {};
        bool cancelled {};
        cydaw::base::Text error;
        // Files left in the old folder: the new one already held a different
        // file of that name, and neither was overwritten.
        int kept {};
    };
    [[nodiscard]] Progress progress() const;
    [[nodiscard]] Location location() const noexcept { return location_; }
    [[nodiscard]] const cydaw::base::File& destination() const noexcept { return to_; }
    void cancel();

private:
    void run() override;
    void fail(const cydaw::base::Text& error);

    const Location location_;
    const cydaw::base::File from_;
    const cydaw::base::File to_;
    mutable std::mutex mutex_;
    Progress progress_;
};

} // namespace locations
} // namespace cydaw::v2
