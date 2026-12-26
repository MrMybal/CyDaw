#include "ControlProfiles.h"

#include "Locations.h"
#include "Widgets.h"

#include <cydaw/base/Process.h>

#include <algorithm>

namespace cydaw::v2 {
namespace {

// A profile is a few kilobytes; a file of another kind is not read whole.
constexpr std::int64_t longest = 4 * 1024 * 1024;

cydaw::base::Text word(const cydaw::base::Value& value, const char* key)
{
    return value.getProperty(key, {}).toString();
}

std::optional<ControlProfile> read(const cydaw::base::File& file, const bool shipped)
{
    if (file.getSize() > longest)
        return std::nullopt;
    const auto content = cydaw::base::JSON::parse(file.loadFileAsString());
    if (ControlProfiles::problemOf(content).isNotEmpty())
        return std::nullopt;
    ControlProfile profile;
    profile.id = (shipped ? "" : "my/") + file.getFileNameWithoutExtension().toStdString();
    profile.file = file;
    profile.shipped = shipped;
    profile.name = word(content, "name");
    profile.description = word(content, "description");
    const auto document = content.getProperty("document", {});
    profile.documentTitle = word(document, "title");
    profile.documentUrl = word(document, "url");
    if (const auto* ports = content.getProperty("ports", {}).getArray())
        for (const auto& port : *ports)
            if (const auto name = port.toString().trim(); name.isNotEmpty())
                profile.ports.push_back(name);
    const auto device = content.getProperty("device", {});
    profile.protocol = word(device, "protocol").toStdString();
    if (const auto* controls = device.getProperty("controls", {}).getArray())
        profile.controls = controls->size();
    profile.content = content;
    return profile;
}

} // namespace

bool writeReadable(const cydaw::base::File& file, const cydaw::base::Value& content)
{
    (void) file.getParentDirectory().createDirectory();
    return file.replaceWithText(cydaw::base::JSON::toString(content, false));
}

cydaw::base::Text freeName(const cydaw::base::File& folder, const cydaw::base::Text& name, const cydaw::base::Value& content)
{
    const auto wanted = cydaw::base::JSON::toString(content, true);
    auto candidate = name.trim();
    for (auto number = 2; number < 1'000; ++number) {
        const auto file = folder.getChildFile(cydaw::base::File::createLegalFileName(candidate).trim() + ".json");
        if (!file.exists() || cydaw::base::JSON::toString(cydaw::base::JSON::parse(file.loadFileAsString()), true) == wanted)
            break;
        candidate = name.trim() + " " + cydaw::base::Text(number);
    }
    return candidate;
}

cydaw::base::File ControlProfiles::shippedFolder()
{
    return cydaw::base::File::getSpecialLocation(cydaw::base::File::currentExecutableFile)
        .getSiblingFile("Controllers")
        .getChildFile("Profiles");
}

cydaw::base::File ControlProfiles::userFolder()
{
    return locations::folder(Location::controllers).getChildFile("Profiles");
}

cydaw::base::Text ControlProfiles::problemOf(const cydaw::base::Value& content)
{
    if (!content.isObject() || word(content, "format") != format)
        return ui::Ls("Ce n'est pas un fichier de contr\xc3\xb4leur CyDAW.", "Not a CyDAW controller file.");
    if (static_cast<int>(content.getProperty("version", 0)) > 1)
        return ui::Ls("Fichier d'une version plus r\xc3\xa9""cente de CyDAW.", "File of a newer CyDAW.");
    if (!content.getProperty("device", {}).isObject())
        return ui::Ls("Ce fichier ne contient pas de p\xc3\xa9riph\xc3\xa9rique.", "The file holds no device.");
    return {};
}

void ControlProfiles::refresh()
{
    profiles_.clear();
    for (const auto shipped : { true, false }) {
        const auto folder = shipped ? shippedFolder() : userFolder();
        if (!folder.isDirectory())
            continue;
        for (const auto& file : folder.findChildFiles(cydaw::base::File::findFiles, false, "*.json"))
            if (auto profile = read(file, shipped))
                profiles_.push_back(std::move(*profile));
    }
    std::stable_sort(profiles_.begin(), profiles_.end(), [](const auto& a, const auto& b) {
        return a.shipped != b.shipped ? !a.shipped : a.name.compareNatural(b.name) < 0;
    });
}

const ControlProfile* ControlProfiles::find(const std::string& id) const
{
    const auto found = std::find_if(profiles_.begin(), profiles_.end(), [&](const auto& profile) { return profile.id == id; });
    return found != profiles_.end() ? &*found : nullptr;
}

const ControlProfile* ControlProfiles::forPort(const cydaw::base::Text& name) const
{
    const ControlProfile* best {};
    auto length = 0;
    for (const auto& profile : profiles_)
        for (const auto& port : profile.ports)
            if (port.length() > length && name.containsIgnoreCase(port))
                best = &profile, length = port.length();
    return best;
}

std::string ControlProfiles::save(const cydaw::base::Text& name, const cydaw::base::Value& content, cydaw::base::Text& error)
{
    const auto stem = cydaw::base::File::createLegalFileName(name).trim();
    if (stem.isEmpty()) {
        error = ui::Ls("Un nom est n\xc3\xa9""cessaire.", "A name is needed.");
        return {};
    }
    const auto file = userFolder().getChildFile(stem + ".json");
    if (!writeReadable(file, content)) {
        error = ui::Ls("Fichier impossible \xc3\xa0 \xc3\xa9""crire : ", "The file cannot be written: ") + file.getFullPathName();
        return {};
    }
    refresh();
    return "my/" + stem.toStdString();
}

std::string ControlProfiles::import(const cydaw::base::Text& name, const cydaw::base::Value& content, cydaw::base::Text& error)
{
    return save(freeName(userFolder(), name, content), content, error);
}

bool ControlProfiles::remove(const std::string& id)
{
    const auto* profile = find(id);
    if (profile == nullptr || profile->shipped)
        return false;
    const auto done = profile->file.moveToTrash() || !profile->file.existsAsFile();
    refresh();
    return done;
}

} // namespace cydaw::v2
