// The controllers' MIDI side: each input's messages put together (pairs,
// parameters, system exclusive), what the instruments do not hear of them,
// what a control being learnt sends, and the outputs that go and come back.
// Then the motor fader surfaces, the profiles and the files.

#include <cydaw/midi/Devices.h>
#include <cydaw/midi/LiveInput.h>
#include <cydaw/midi/SimulatedPorts.h>
#include <cydaw/base/Process.h>

#include "ControllersImpl.h"
#include "Studio.h"
#include "UiState.h"
#include "Widgets.h"

#include <algorithm>

namespace cydaw::v2 {
namespace {

using Value = cydaw::base::Value;
using Text = cydaw::base::Text;
using RawKind = Controllers::Impl::RawKind;

double milliseconds()
{
    return cydaw::base::Time::getMillisecondCounterHiRes();
}
Value object()
{
    return Value(new cydaw::base::Object());
}
void set(Value& target, const char* key, const Value& value)
{
    if (auto* item = target.getDynamicObject())
        item->setProperty(key, value);
}
Text text(const Value& value, const char* key, const Text& fallback = {})
{
    return value.hasProperty(key) ? value.getProperty(key, {}).toString() : fallback;
}
Text hexadecimal(const std::span<const std::uint8_t> bytes)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    for (const auto byte : bytes) {
        out += digits[byte >> 4];
        out += digits[byte & 15];
    }
    return Text(out);
}
std::vector<std::uint8_t> bytesOf(const Text& text)
{
    std::vector<std::uint8_t> out;
    const auto digits = text.removeCharacters(" ").toStdString();
    for (std::size_t at = 0; at + 1 < digits.size(); at += 2)
        out.push_back(static_cast<std::uint8_t>(std::strtoul(digits.substr(at, 2).c_str(), nullptr, 16)));
    return out;
}

} // namespace

// ---- What comes in ----------------------------------------------------------------------------------

void Controllers::Impl::handleIncomingMidiMessage(cydaw::midi::Input* source, const cydaw::midi::Message& message)
{
    if (source == nullptr)
        return;
    std::string id;
    {
        const std::scoped_lock hold(gateLock);
        const auto found = midiNames.find(source->getIdentifier());
        if (found == midiNames.end())
            return;
        id = found->second;
    }
    std::vector<control::RawMessage> said;
    {
        const std::scoped_lock hold(readersLock);
        readers[id].receive(message.getRawData(), static_cast<std::size_t>(message.getRawDataSize()), milliseconds(),
                            [&](const control::RawMessage& read) { said.push_back(read); });
    }
    for (auto& read : said)
        post({ Incoming::Kind::message, id, std::move(read), {}, -1, true });
}

void Controllers::Impl::flushReaders()
{
    std::vector<std::pair<std::string, control::RawMessage>> said;
    {
        const std::scoped_lock hold(readersLock);
        const auto now = milliseconds();
        const auto learning = learnMode || learnSource || !learnControls.empty();
        for (auto& [id, reader] : readers) {
            reader.flush(now, [&](const control::RawMessage& read) { said.emplace_back(id, read); });
            if (!learning)
                reader.forgetSysex();
        }
    }
    for (auto& [id, read] : said)
        post({ Incoming::Kind::message, id, std::move(read), {}, -1, true });
}

void Controllers::Impl::watchSysex()
{
    std::map<std::string, std::vector<control::SysexPattern>> watched;
    for (const auto& device : router.devices)
        for (const auto& control : device.controls)
            if (control.sourceAddress.rfind("sysex/", 0) == 0)
                if (const auto pattern = control::SysexPattern::parse(std::string_view(control.sourceAddress).substr(6)))
                    watched[control.sourceDevice].push_back(*pattern);
    const std::scoped_lock hold(readersLock);
    for (const auto& device : raw)
        if (device->kind == RawKind::midiIn) {
            const auto found = watched.find(device->id);
            readers[device->id].watch(found != watched.end() ? found->second : std::vector<control::SysexPattern> {});
        }
}

bool Controllers::Impl::gatePasses(const Text& identifier, const cydaw::midi::Message& message)
{
    const std::scoped_lock hold(gateLock);
    const auto found = midiNames.find(identifier);
    if (found == midiNames.end())
        return true;
    const auto& id = found->second;
    if (silentDevices.contains(id))
        return false;
    const auto taken = [&](const std::string& address) { return takenAddresses.contains({ id, address }); };
    const auto* bytes = message.getRawData();
    if (message.getRawDataSize() >= 3 && (bytes[0] & 0xf0) == 0xb0) {
        // What belongs to a control in several messages: a pair's halves, a
        // parameter's value once its number was said.
        const auto channel = bytes[0] & 0x0f;
        const auto number = bytes[1] & 0x7f;
        auto& selected = selectedParameters[id][static_cast<std::size_t>(channel)];
        if (number >= 98 && number <= 101) {
            const auto registered = number >= 100;
            if (selected.registered != registered)
                selected = { registered, -1, -1 };
            (number % 2 == 1 ? selected.high : selected.low) = bytes[2] & 0x7f;
        }
        const auto stem = std::to_string(channel + 1) + "/";
        if ((number == 6 || number == 38 || number == 96 || number == 97) && selected.high >= 0 && selected.low >= 0) {
            const std::string kind = selected.registered ? "rpn" : "nrpn";
            const auto rest = "/" + stem + std::to_string(selected.high * 128 + selected.low);
            if (taken(kind + rest) || taken(kind + "step" + rest))
                return false;
        }
        if (number < 64 && taken("cc14/" + stem + std::to_string(number % 32)))
            return false;
    }
    if (takenAddresses.empty())
        return true;
    const auto read = control::fromMidi(bytes, static_cast<std::size_t>(message.getRawDataSize()));
    return !read || !taken(read->address);
}

// ---- What goes out ------------------------------------------------------------------------------------

bool Controllers::Impl::openOutput(RawDevice& device)
{
    if (device.output == nullptr) {
        if (!device.present)
            return false;
        device.output = cydaw::midi::Output::waitFor(device.identifier, device.name);
        device.openings = device.output != nullptr ? device.output->openings() : 0;
    }
    const auto open = device.output != nullptr && device.output->isOpen();
    // Another program may hold it: it opens by itself once it is let go.
    device.error = open || !device.present ? Text() : ui::Ls("Port occupé par un autre logiciel.", "Port busy in another program.");
    return open;
}

void Controllers::Impl::sendBytes(RawDevice& device, const std::span<const std::uint8_t> bytes)
{
    if (openOutput(device) && device.output->send(bytes))
        device.activity = milliseconds() * 0.001;
}

void Controllers::Impl::followOutputs()
{
    auto again = false;
    for (auto& device : raw)
        if (device->kind == RawKind::midiOut && device->output != nullptr && device->output->openings() != device->openings) {
            device->openings = device->output->openings();
            device->error.clear();
            surfaces.forget(device->id);
            again = true;
        }
    // Its lights and its faders forgot everything.
    if (again)
        feedback(true);
}

// ---- Learning ------------------------------------------------------------------------------------------

bool Controllers::Impl::learningFrom(const RawDevice& source)
{
    if (!learnHardware.empty())
        return false;
    if (learnSource || (learnMode && !learnTarget.empty()))
        return true;
    const auto* device = learnControls.empty() ? nullptr : router.findDevice(learnControls);
    return device != nullptr && device->input == source.id;
}

bool Controllers::Impl::hearLearnt(const RawDevice& source, const control::RawMessage& message)
{
    if (!learningFrom(source)) {
        if (learner.listening() && learnHardware.empty() && learnControls.empty() && !learnSource && !learnMode)
            learner.reset();
        return false;
    }
    if (learnerDevice != source.id) {
        learner.reset();
        learnerDevice = source.id;
    }
    const auto taken = learnSource || (learnMode && !learnTarget.empty());
    if (!taken)
        // A control that has its rule already moves what it moves.
        if (const auto* device = router.findDevice(learnControls))
            for (const auto& control : device->controls)
                if (control.sourceDevice == source.id
                    && (control.sourceAddress == message.address || control::partOf(message.address, control.sourceAddress)))
                    return false;
    learner.hear(message, milliseconds());
    decideLearnt();
    return taken;
}

void Controllers::Impl::decideLearnt()
{
    if (!learner.listening())
        return;
    const auto* source = rawDevice(learnerDevice);
    if (source == nullptr || !learningFrom(*source)) {
        learner.reset();
        return;
    }
    std::optional<Learnt> learnt;
    {
        const std::scoped_lock hold(readersLock);
        auto& reader = readers[learnerDevice];
        learnt = learner.decide(milliseconds(), &reader);
        if (learnt)
            reader.forgetSysex();
    }
    if (!learnt)
        return;
    learner.reset();
    if (learnSource || (learnMode && !learnTarget.empty())) {
        learnFrom(source->id, *learnt);
        refreshGate();
        return;
    }
    if (auto* device = router.findDevice(learnControls))
        if (std::none_of(device->controls.begin(), device->controls.end(), [&](const auto& control) {
                return control.sourceDevice == source->id
                       && (control.sourceAddress == learnt->address || control::partOf(learnt->address, control.sourceAddress));
            }))
            learnControl(*device, source->id, *learnt);
}

// ---- Surfaces -------------------------------------------------------------------------------------------

void Controllers::Impl::setProtocol(control::VirtualDevice& device, const std::string& protocol)
{
    device.protocol = protocol;
    if (!protocol.empty()) {
        if (device.output.empty())
            setDeviceOutput(device, feedbackFor(device.input));
        if (auto* input = rawDevice(device.input); input != nullptr && !input->enabled) {
            input->enabled = true;
            applyRaw(*input);
        }
    }
    changed(true, false);
}

Value Controllers::Impl::surfaceState() const
{
    const auto state = surfaces.state();
    auto result = object();
    set(result, "bank", state.bank);
    set(result, "turns", state.turns == ControlSurfaces::Turns::devices ? "devices" : "pan");
    set(result, "page", state.page);
    set(result, "pages", state.pages);
    set(result, "flipped", state.flipped);
    cydaw::base::Array<Value> devices;
    for (const auto& device : router.devices) {
        if (!isSurfaceProtocol(device.protocol))
            continue;
        auto item = object();
        set(item, "device", Text(device.id));
        cydaw::base::Array<Value> strips;
        for (const auto& strip : surfaces.strips(device.id)) {
            auto entry = object();
            set(entry, "track", strip.track);
            set(entry, "turns", strip.turned);
            set(entry, "value", strip.value);
            set(entry, "fader", strip.fader);
            strips.add(entry);
        }
        set(item, "strips", strips);
        devices.add(item);
    }
    set(result, "devices", devices);
    return result;
}

// ---- Files --------------------------------------------------------------------------------------------------

Value Controllers::Impl::portable(const control::VirtualDevice& device) const
{
    auto file = object();
    set(file, "format", ControlProfiles::format);
    set(file, "version", 1);
    set(file, "name", Text(device.name));
    auto item = object();
    if (!device.protocol.empty())
        set(item, "protocol", Text(device.protocol));
    std::set<std::string> graphs;
    cydaw::base::Array<Value> controls;
    const auto whole = deviceVar(device);
    const auto* saved = whole.getProperty("controls", {}).getArray();
    for (std::size_t index = 0; index < device.controls.size(); ++index) {
        const auto& control = device.controls[index];
        auto entry = object();
        set(entry, "id", Text(control.id));
        set(entry, "name", Text(control.name));
        set(entry, "kind", control::controlKindName(control.kind));
        set(entry, "address", Text(control.sourceAddress));
        // Another machine's port means nothing there: only the fact that a
        // control listens elsewhere.
        if (control.sourceDevice != device.input && !control.sourceDevice.empty())
            set(entry, "from", Text(control.sourceDevice));
        if (control.feedbackAddress != control.sourceAddress)
            set(entry, "feedback", Text(control.feedbackAddress));
        if (saved != nullptr)
            set(entry, "chain", (*saved)[static_cast<int>(index)].getProperty("chain", {}));
        if (!control.transfer.graph.empty()) {
            set(entry, "graph", Text(control.transfer.graph));
            graphs.insert(control.transfer.graph);
        }
        controls.add(entry);
    }
    set(item, "controls", controls);
    set(file, "device", item);
    cydaw::base::Array<Value> assignments;
    for (const auto& assignment : router.assignments) {
        if (assignment.device != device.id)
            continue;
        auto entry = assignmentValue(assignment);
        if (auto* fields = entry.getDynamicObject())
            fields->removeProperty("device");
        if (const auto info = targets.describe(assignment.target))
            set(entry, "label", info->label);
        if (assignment.project)
            set(entry, "project", true);
        if (!assignment.transfer.graph.empty())
            graphs.insert(assignment.transfer.graph);
        assignments.add(entry);
    }
    set(file, "assignments", assignments);
    // The graphs those use, and the ones inside them.
    for (auto grown = true; grown;) {
        grown = false;
        for (const auto& id : std::set<std::string>(graphs))
            if (const auto found = mathGraphs.find(id); found != mathGraphs.end())
                for (const auto& node : found->second.nodes)
                    if (const auto* child = std::get_if<std::string>(&node))
                        grown = graphs.insert(*child).second || grown;
    }
    if (!graphs.empty()) {
        cydaw::base::Array<Value> list;
        const auto every = mathGraphList();
        if (const auto* all = every.getArray())
            for (const auto& graph : *all)
                if (graphs.contains(text(graph, "id").toStdString()))
                    list.add(graph);
        set(file, "mathGraphs", list);
    }
    return file;
}

Controllers::Impl::Imported Controllers::Impl::importDevice(const Value& file, const std::string& input, const std::string& output)
{
    Imported result;
    if (result.error = ControlProfiles::problemOf(file); result.error.isNotEmpty())
        return result;
    // Its graphs: one of the same name that is not the same gets another.
    std::map<std::string, std::string> graphNames;
    std::map<std::string, Text> known;
    const auto existing = mathGraphList();
    if (const auto* all = existing.getArray())
        for (const auto& graph : *all)
            known[text(graph, "id").toStdString()] = cydaw::base::JSON::toString(graph, true);
    const auto* graphs = file.getProperty("mathGraphs", {}).getArray();
    if (graphs != nullptr)
        for (const auto& graph : *graphs) {
            const auto id = text(graph, "id").toStdString();
            auto name = id;
            if (known.contains(id) && known[id] != cydaw::base::JSON::toString(graph, true))
                for (auto number = 2; known.contains(name); ++number)
                    name = id + "-" + std::to_string(number);
            graphNames[id] = name;
        }
    const auto graphNamed = [&](const Value& value) {
        const auto id = text(value, "graph").toStdString();
        const auto found = graphNames.find(id);
        return Text(found != graphNames.end() ? found->second : id);
    };
    auto state = object();
    cydaw::base::Array<Value> newGraphs;
    if (graphs != nullptr)
        for (const auto& graph : *graphs) {
            auto copy = object();
            set(copy, "id", Text(graphNames[text(graph, "id").toStdString()]));
            set(copy, "name", text(graph, "name"));
            cydaw::base::Array<Value> nodes;
            if (const auto* list = graph.getProperty("nodes", {}).getArray())
                for (const auto& node : *list) {
                    if (!node.hasProperty("graph")) {
                        nodes.add(node);
                        continue;
                    }
                    auto reference = object();
                    set(reference, "graph", graphNamed(node));
                    nodes.add(reference);
                }
            set(copy, "nodes", nodes);
            newGraphs.add(copy);
        }
    set(state, "mathGraphs", newGraphs);
    // The device, on the hardware given.
    std::vector<std::string> taken;
    std::set<std::string> names;
    for (const auto& device : router.devices) {
        taken.push_back(device.id);
        names.insert(device.name);
    }
    result.device = control::Router::freshId("virtual", taken);
    const auto base = text(file, "name", ui::Ls("P\xc3\xa9riph\xc3\xa9rique import\xc3\xa9", "Imported device"));
    auto name = base;
    for (auto number = 2; names.contains(name.toStdString()); ++number)
        name = base + " " + Text(number);
    const auto source = file.getProperty("device", {});
    auto device = object();
    set(device, "id", Text(result.device));
    set(device, "name", name);
    set(device, "input", Text(input));
    const auto answer = output.empty() ? feedbackFor(input) : output;
    set(device, "output", Text(answer));
    set(device, "protocol", text(source, "protocol"));
    cydaw::base::Array<Value> controls;
    std::vector<std::string> ids;
    if (const auto* list = source.getProperty("controls", {}).getArray())
        for (const auto& entry : *list) {
            auto made = object();
            const auto address = text(entry, "address");
            auto id = text(entry, "id").toStdString();
            if (id.empty() || std::find(ids.begin(), ids.end(), id) != ids.end())
                id = control::Router::freshId("control", ids);
            ids.push_back(id);
            set(made, "id", Text(id));
            set(made, "name", text(entry, "name", readableAddress(address.toStdString())));
            const auto kind = control::controlKindNamed(text(entry, "kind").toStdString()).value_or(control::kindForAddress(address.toStdString()));
            set(made, "kind", control::controlKindName(kind));
            const auto from = text(entry, "from").toStdString();
            set(made, "sourceDevice", Text(!from.empty() && rawDevice(from) != nullptr ? from : input));
            set(made, "sourceAddress", address);
            const auto back = text(entry, "feedback", address);
            set(made, "feedbackDevice", back.isEmpty() ? Text() : Text(answer));
            set(made, "feedbackAddress", back);
            if (entry.hasProperty("chain")) {
                set(made, "chain", entry.getProperty("chain", {}));
            } else {
                control::VirtualDevice usual;
                usual.id = "x";
                usual.controls.push_back({ .id = "x", .kind = kind, .chain = control::defaultChain(kind) });
                const auto written = deviceVar(usual);
                set(made, "chain", (*written.getProperty("controls", {}).getArray())[0].getProperty("chain", {}));
            }
            if (entry.hasProperty("graph"))
                set(made, "graph", graphNamed(entry));
            controls.add(made);
        }
    set(device, "controls", controls);
    set(state, "ports", 2);
    cydaw::base::Array<Value> devices;
    devices.add(device);
    set(state, "virtual", devices);
    restoreGlobal(state);
    // What its controls move: everywhere, or the tracks of this project.
    auto projects = false;
    if (const auto* list = file.getProperty("assignments", {}).getArray())
        for (const auto& entry : *list) {
            const auto inProject = static_cast<bool>(entry.getProperty("project", false));
            const auto target = text(entry, "target").toStdString();
            const auto info = targets.describe(target);
            if (!info || std::find(ids.begin(), ids.end(), text(entry, "control").toStdString()) == ids.end()) {
                ++result.skipped;
                continue;
            }
            auto item = object();
            for (const auto* key : { "control", "target", "minimum", "maximum", "takeover" })
                if (entry.hasProperty(key))
                    set(item, key, entry.getProperty(key, {}));
            set(item, "device", Text(result.device));
            if (entry.hasProperty("graph"))
                set(item, "graph", graphNamed(entry));
            if (const auto assignment = assignmentOf(item, inProject || info->project)) {
                router.assignments.push_back(*assignment);
                projects = projects || assignment->project;
            }
        }
    selectedDevice = result.device;
    selectedControl.clear();
    changed(true, projects);
    return result;
}

Controllers::Impl::Imported Controllers::Impl::applyProfile(const std::string& id, const std::string& input, const std::string& output)
{
    const auto* profile = profiles.find(id);
    if (profile == nullptr)
        return { {}, ui::Ls("Profil introuvable.", "No such profile."), 0 };
    auto port = input;
    if (port.empty())
        // The one it is made for, when it is plugged in.
        for (const auto& device : raw)
            if (device->kind == RawKind::midiIn && device->present && profiles.forPort(device->name) == profile)
                port = device->id;
    const auto result = importDevice(profile->content, port, output);
    if (result.device.empty())
        return result;
    // Asked for: its port is opened too.
    if (auto* device = rawDevice(port); device != nullptr && !device->enabled) {
        device->enabled = true;
        applyRaw(*device);
    }
    changed(true, false);
    return result;
}

std::vector<Controllers::Impl::Proposal> Controllers::Impl::proposals() const
{
    std::vector<Proposal> out;
    for (const auto& device : raw) {
        if (device->kind != RawKind::midiIn || !device->present || dismissedProposals.contains(device->id))
            continue;
        if (std::any_of(router.devices.begin(), router.devices.end(), [&](const auto& made) { return made.input == device->id; }))
            continue;
        if (const auto* profile = profiles.forPort(device->name))
            out.push_back({ device->id, profile->id });
    }
    return out;
}

// ---- The control port ------------------------------------------------------------------------------------------

std::optional<Value> Controllers::Impl::commandMore(const Text& action, const Value& request)
{
    const auto fail = [](const Text& message) { return Value(message); };
    const auto deviceId = text(request, "device").toStdString();
    const auto fileNamed = [&]() -> cydaw::base::File {
        const auto path = text(request, "file");
        return cydaw::base::File::isAbsolutePath(path) ? cydaw::base::File(path) : cydaw::base::File {};
    };
    const auto told = [&](const Imported& imported) {
        if (imported.device.empty())
            return fail(imported.error);
        auto result = object();
        set(result, "device", Text(imported.device));
        set(result, "skipped", imported.skipped);
        return result;
    };
    if (action == "profiles") {
        profiles.refresh();
        cydaw::base::Array<Value> list;
        for (const auto& profile : profiles.all()) {
            auto item = object();
            set(item, "profile", Text(profile.id));
            set(item, "name", profile.name);
            set(item, "description", profile.description);
            set(item, "shipped", profile.shipped);
            set(item, "file", profile.file.getFullPathName());
            set(item, "controls", profile.controls);
            if (!profile.protocol.empty())
                set(item, "protocol", Text(profile.protocol));
            if (profile.documentTitle.isNotEmpty())
                set(item, "document", profile.documentTitle + " <" + profile.documentUrl + ">");
            cydaw::base::Array<Value> ports;
            for (const auto& port : profile.ports)
                ports.add(port);
            set(item, "ports", ports);
            list.add(item);
        }
        auto result = object();
        set(result, "profiles", list);
        set(result, "folder", ControlProfiles::userFolder().getFullPathName());
        return result;
    }
    if (action == "apply_profile") {
        const auto input = text(request, "input").toStdString();
        const auto output = text(request, "output").toStdString();
        if (!input.empty() && (rawDevice(input) == nullptr || !isInput(rawDevice(input)->kind)))
            return fail("no raw input \"" + Text(input) + "\"");
        if (!output.empty() && (rawDevice(output) == nullptr || !isOutput(rawDevice(output)->kind)))
            return fail("no raw output \"" + Text(output) + "\"");
        profiles.refresh();
        return told(applyProfile(text(request, "profile").toStdString(), input, output));
    }
    if (action == "dismiss_profile") {
        dismissedProposals.insert(text(request, "input").toStdString());
        changed(true, false);
        return describe();
    }
    if (action == "remove_profile")
        return profiles.remove(text(request, "profile").toStdString()) ? describe() : fail("no profile of your own with that name");
    if (action == "save_profile" || action == "export_virtual") {
        const auto* device = router.findDevice(deviceId);
        if (device == nullptr)
            return fail("no virtual device \"" + Text(deviceId) + "\"");
        auto content = portable(*device);
        for (const auto* key : { "name", "description", "ports", "document" })
            if (request.hasProperty(key))
                set(content, key, request.getProperty(key, {}));
        auto result = object();
        if (action == "export_virtual") {
            const auto file = fileNamed();
            if (file == cydaw::base::File {})
                return fail("file is a full path");
            if (!writeReadable(file, content))
                return fail("the file cannot be written: " + file.getFullPathName());
            set(result, "file", file.getFullPathName());
            return result;
        }
        if (!content.hasProperty("ports"))
            if (const auto* input = rawDevice(device->input)) {
                cydaw::base::Array<Value> ports;
                ports.add(input->name);
                set(content, "ports", ports);
            }
        Text error;
        const auto id = profiles.save(text(content, "name"), content, error);
        if (id.empty())
            return fail(error);
        set(result, "profile", Text(id));
        set(result, "file", profiles.find(id) != nullptr ? profiles.find(id)->file.getFullPathName() : Text());
        return result;
    }
    if (action == "import_profile" || action == "import_virtual") {
        const auto file = fileNamed();
        if (!file.existsAsFile())
            return fail("no file \"" + text(request, "file") + "\" (a full path)");
        const auto content = cydaw::base::JSON::parse(file.loadFileAsString());
        if (const auto problem = ControlProfiles::problemOf(content); problem.isNotEmpty())
            return fail(problem);
        if (action == "import_virtual")
            return told(importDevice(content, text(request, "input").toStdString(), text(request, "output").toStdString()));
        Text error;
        const auto id = profiles.import(text(content, "name", file.getFileNameWithoutExtension()), content, error);
        if (id.empty())
            return fail(error);
        auto result = object();
        set(result, "profile", Text(id));
        return result;
    }
    if (action == "surface")
        return surfaceState();
    if (action == "simulated_port") {
        // The ports made for tests: what the hardware would say, what it got.
        namespace simulated = cydaw::midi::simulated;
        const auto port = text(request, "port").toStdString();
        if (!simulated::active())
            return fail("no simulated port (CYDAW_TEST_MIDI_PORTS)");
        if (request.hasProperty("plug"))
            (void) simulated::plug(port, static_cast<bool>(request.getProperty("plug", true)));
        if (request.hasProperty("hold"))
            simulated::hold(port, static_cast<bool>(request.getProperty("hold", true)));
        if (static_cast<bool>(request.getProperty("forget", false)))
            simulated::forget(port);
        if (const auto* list = request.getProperty("say", {}).getArray())
            for (const auto& message : *list)
                (void) simulated::say(port, bytesOf(message.toString()));
        const auto from = static_cast<std::size_t>(std::max(0, static_cast<int>(request.getProperty("from", 0))));
        cydaw::base::Array<Value> sent;
        const auto all = simulated::sent(port, from);
        const auto most = static_cast<std::size_t>(std::max(0, static_cast<int>(request.getProperty("count", 4'000))));
        for (std::size_t index = 0; index < std::min(most, all.size()); ++index) {
            cydaw::base::Array<Value> item;
            item.add(static_cast<double>(all[index].at) * 1.0e-6);
            item.add(hexadecimal(all[index].bytes));
            sent.add(item);
        }
        auto result = object();
        set(result, "sent", sent);
        set(result, "plugged", simulated::plugged(port));
        return result;
    }
    return std::nullopt;
}

} // namespace cydaw::v2
