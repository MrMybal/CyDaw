#include <cydaw/base/Platform.h>
#include <cydaw/base/Utilities.h>
#include <cydaw/base/Process.h>
#include "PluginScan.h"

#include "PluginFiles.h"
#include "WindowsPluginBridge.h"

#include <algorithm>

namespace cydaw::v2 {

void PluginScan::start(cydaw::base::TextList folders)
{
    const auto running = isThreadRunning();
    {
        const std::scoped_lock lock(mutex_);
        if (running && extra_ != folders)
            again_ = true;
        extra_ = std::move(folders);
    }
    if (running)
        return;
    again_ = false;
    done_ = false;
    startThread(cydaw::base::Thread::Priority::low);
}

std::vector<PluginScan::Plugin> PluginScan::plugins() const
{
    const std::scoped_lock lock(mutex_);
    return plugins_;
}

void PluginScan::run()
{
    std::vector<Plugin> found;
    auto folders = plugin_files::folders();
    {
        const std::scoped_lock lock(mutex_);
        for (const auto& folder : extra_)
            if (cydaw::base::File::isAbsolutePath(folder))
                folders.add(cydaw::base::File(folder));
    }
    cydaw::base::TextList seen;
    for (const auto& folder : folders) {
        if (!folder.isDirectory())
            continue;
        for (const auto& entry : cydaw::base::RangedDirectoryIterator(folder, true, "*", cydaw::base::File::findFilesAndDirectories)) {
            if (threadShouldExit())
                return;
            const auto file = entry.getFile();
            // A bundle's insides are not plug-ins of their own.
            if (!plugin_files::candidate(file) || seen.contains(file.getFullPathName()))
                continue;
            seen.add(file.getFullPathName());
            Plugin plugin;
            plugin.name = file.getFileNameWithoutExtension();
            plugin.file = file;
            plugin.format = plugin_files::format(file);
            if (!file.hasFileExtension("vst3")) {
                auto cache = cydaw::base::File::getSpecialLocation(cydaw::base::File::userApplicationDataDirectory).getChildFile("CyDAW/plugin-catalogue");
                (void) cache.createDirectory();
                auto stamp = file.getLastModificationTime().toMilliseconds();
                if (file.isDirectory()) for (const auto& child : cydaw::base::RangedDirectoryIterator(file, true, "*", cydaw::base::File::findFiles)) stamp = std::max(stamp, child.getFile().getLastModificationTime().toMilliseconds());
                const auto key = cydaw::base::Text::toHexString(file.getFullPathName().hashCode64());
                const auto report = cache.getChildFile(key + ".json");
                auto data = cydaw::base::JSON::parse(report);
                if (static_cast<std::int64_t>(data.getProperty("stamp", 0)) != stamp) {
                    const auto launch = app::WindowsPluginBridge::workerLaunchFor(file);
                    auto command = launch.command; const auto resultFile = cache.getChildFile(key + "-" + cydaw::base::Uuid().toString() + ".probe.json");
                    (void) resultFile.deleteFile();
                    command.addArray({"--probe-plugin", file.getFullPathName(), "--output", resultFile.getFullPathName()});
                    cydaw::base::ChildProcess process;
                    if (launch.isValid() && process.start(command, 0)) {
                        const auto deadline=cydaw::base::Time::getMillisecondCounterHiRes()+15000;
                        while(process.isRunning() && !threadShouldExit() && cydaw::base::Time::getMillisecondCounterHiRes()<deadline) wait(30);
                        if(process.isRunning())process.kill();
                        data=cydaw::base::JSON::parse(resultFile);
                        // Read once: what stays is the catalogue's own report.
                        (void) resultFile.deleteFile();
                        if (auto* entries=data.getArray()) {
                            auto root=cydaw::base::Object::Ptr(new cydaw::base::Object());root->setProperty("stamp", stamp);root->setProperty("plugins", *entries);data=cydaw::base::Value(root.get());
                            (void) report.replaceWithText(cydaw::base::JSON::toString(data));
                        }
                    }
                }
                if (const auto* entries=data.getProperty("plugins", {}).getArray()) {
                    bool added=false;
                    for (int index=0; index<entries->size(); ++index) {
                        const auto& item=(*entries)[index];if(item.hasProperty("error"))continue;
                        auto foundPlugin=plugin;foundPlugin.name=item.getProperty("name", plugin.name).toString();foundPlugin.vendor=item.getProperty("manufacturer", {}).toString();
                        foundPlugin.kind=static_cast<bool>(item.getProperty("instrument", false))?"Instrument":"Fx";
                        foundPlugin.subcategory=item.getProperty("category", {}).toString();foundPlugin.format=item.getProperty("format", plugin.format).toString();
                        if(entries->size()>1) {
                            auto descriptor=cydaw::base::Object::Ptr(new cydaw::base::Object());descriptor->setProperty("file", file.getFullPathName());descriptor->setProperty("id", item.getProperty("pluginId", {}));
                            const auto descriptors=cache.getSiblingFile("PluginDescriptors");(void)descriptors.createDirectory();
                            descriptor->setProperty("name",foundPlugin.name);descriptor->setProperty("format",foundPlugin.format);
                            const auto entryId=cydaw::base::Text::toHexString(item.getProperty("pluginId",{}).toString().hashCode64());
                            const auto path=descriptors.getChildFile(key+"-"+entryId+".cyplugin");
                            (void) path.replaceWithText(cydaw::base::JSON::toString(cydaw::base::Value(descriptor.get())));foundPlugin.file=path;
                        }
                        found.push_back(std::move(foundPlugin));added=true;
                    }
                    if(added)continue;
                }
            }
            // What the bundle says of itself (VST 3.7 and later).
            const auto info = cydaw::base::JSON::parse(file.getChildFile("Contents").getChildFile("Resources").getChildFile("moduleinfo.json"));
            plugin.vendor = info.getProperty("Factory Info", {}).getProperty("Vendor", {}).toString();
            if (const auto* classes = info.getProperty("Classes", {}).getArray())
                for (const auto& item : *classes)
                    if (item.getProperty("Category", {}).toString() == "Audio Module Class") {
                        if (const auto name = item.getProperty("Name", {}).toString(); name.isNotEmpty())
                            plugin.name = name;
                        if (const auto* subs = item.getProperty("Sub Categories", {}).getArray(); subs != nullptr) {
                            cydaw::base::TextList parts;
                            for (const auto& part : *subs)
                                parts.add(part.toString());
                            plugin.kind = parts.contains("Instrument") ? "Instrument" : "Fx";
                            parts.removeString("Fx");
                            parts.removeString("Instrument");
                            plugin.subcategory = parts.joinIntoString(" ");
                        }
                        break;
                    }
            found.push_back(std::move(plugin));
        }
    }
    std::sort(found.begin(), found.end(), [](const Plugin& a, const Plugin& b) { return a.name.compareNatural(b.name) < 0; });
    {
        const std::scoped_lock lock(mutex_);
        plugins_ = std::move(found);
    }
    ++generation_;
    done_ = true;
}

} // namespace cydaw::v2
