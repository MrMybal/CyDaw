#include <cydaw/midi/Devices.h>
#include <cydaw/midi/LiveInput.h>
#include <cydaw/midi/SimulatedPorts.h>
#include <cydaw/audio/Devices.h>
#include <cydaw/base/Process.h>
#include <cydaw/base/EventLoop.h>
#include <cydaw/base/Thread.h>
#include <cydaw/base/File.h>
#include "ControllersImpl.h"

#include "ImGuiHost.h"
#include "ComputerKeyboard.h"
#include "../app/KeyLatencyProbe.h"
#include "Studio.h"
#include "UiState.h"
#include "Widgets.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace cydaw::v2 {
namespace {

constexpr std::size_t monitorLength = 400;
constexpr const char* cydawPrefix = "/cydaw/";
using RawKind = Controllers::Impl::RawKind;

// " · " between two names, as a cydaw::base::Text (inline text is UTF-8).
cydaw::base::Text middleDot()
{
    return cydaw::base::Text::fromUTF8(" \xc2\xb7 ");
}

double secondsNow()
{
    return cydaw::base::Time::getMillisecondCounterHiRes() * 0.001;
}

cydaw::base::Text text(const cydaw::base::Value& value, const char* key, const cydaw::base::Text& fallback = {})
{
    return value.hasProperty(key) ? value.getProperty(key, {}).toString() : fallback;
}

double number(const cydaw::base::Value& value, const char* key, const double fallback)
{
    return value.hasProperty(key) ? static_cast<double>(value.getProperty(key, fallback)) : fallback;
}

cydaw::base::Value object()
{
    return cydaw::base::Value(new cydaw::base::Object());
}

void set(cydaw::base::Value& target, const char* key, const cydaw::base::Value& value)
{
    if (auto* item = target.getDynamicObject())
        item->setProperty(key, value);
}

cydaw::base::Value modifierVar(const control::Modifier& modifier)
{
    auto item = object();
    set(item, "kind", control::modifierName(modifier.kind));
    set(item, "a", modifier.a);
    set(item, "b", modifier.b);
    if(modifier.kind==control::ModifierKind::drawnCurve) {
        cydaw::base::Array<cydaw::base::Value> points;for(const auto p:modifier.points)points.add(p);set(item,"points",points);
    }
    return item;
}

std::optional<control::Modifier> modifierFrom(const cydaw::base::Value& value)
{
    const auto kind = control::modifierKindNamed(text(value, "kind").toStdString());
    if (!kind)
        return std::nullopt;
    auto modifier = control::defaultModifier(*kind);
    modifier.a = number(value, "a", modifier.a);
    modifier.b = number(value, "b", modifier.b);
    if (!std::isfinite(modifier.a) || !std::isfinite(modifier.b))
        return std::nullopt;
    if(const auto* points=value.getProperty("points",{}).getArray();points && points->size()==int(modifier.points.size()))
        for(int i=0;i<points->size();++i){const auto p=static_cast<double>((*points)[i]);if(std::isfinite(p))modifier.points[std::size_t(i)]=std::clamp(p,0.0,1.0);}
    return modifier;
}

std::vector<control::Modifier> chainFrom(const cydaw::base::Value& value)
{
    std::vector<control::Modifier> chain;
    if (const auto* list = value.getArray())
        for (const auto& item : *list)
            if (const auto modifier = modifierFrom(item))
                chain.push_back(*modifier);
    return chain;
}

cydaw::base::Value chainVar(const std::vector<control::Modifier>& chain)
{
    cydaw::base::Array<cydaw::base::Value> list;
    for (const auto& modifier : chain)
        list.add(modifierVar(modifier));
    return list;
}

cydaw::base::Value assignmentVar(const control::Assignment& assignment)
{
    auto item = object();
    set(item, "device", cydaw::base::Text(assignment.device));
    set(item, "control", cydaw::base::Text(assignment.control));
    set(item, "target", cydaw::base::Text(assignment.target));
    set(item, "minimum", assignment.minimum);
    set(item, "maximum", assignment.maximum);
    set(item, "takeover", assignment.takeover);
    if (!assignment.transfer.graph.empty())
        set(item, "graph", cydaw::base::Text(assignment.transfer.graph));
    return item;
}

std::optional<control::Assignment> assignmentFrom(const cydaw::base::Value& value, const bool project)
{
    control::Assignment assignment;
    assignment.device = text(value, "device").toStdString();
    assignment.control = text(value, "control").toStdString();
    assignment.target = text(value, "target").toStdString();
    if (assignment.device.empty() || assignment.control.empty() || assignment.target.empty())
        return std::nullopt;
    assignment.minimum = std::clamp(number(value, "minimum", 0.0), 0.0, 1.0);
    assignment.maximum = std::clamp(number(value, "maximum", 1.0), 0.0, 1.0);
    assignment.takeover = static_cast<bool>(value.getProperty("takeover", false));
    // Read back, nobody knows where the control is: it has to reach its
    // target first.
    assignment.caught = !assignment.takeover;
    assignment.project = project;
    assignment.transfer.graph = text(value, "graph").toStdString();
    return assignment;
}

// How MIDI ports are named in the settings: from 2 on, without the number the
// system's list gives them (it changes with what else is plugged in).
constexpr int steadyPorts = 2;

// A raw device's id, of settings that still had it.
std::string steadyPort(const std::string& id, const bool numbered)
{
    for (const std::string_view kind : { "midi-in:", "midi-out:" })
        if (numbered && id.starts_with(kind))
            return std::string(kind) + cydaw::midi::steadyPortName(cydaw::base::Text::fromUTF8(id.substr(kind.size()).c_str())).toStdString();
    return id;
}

const char* rawKindName(const RawKind kind)
{
    switch (kind) {
    case RawKind::midiIn: return "midi-in";
    case RawKind::midiOut: return "midi-out";
    case RawKind::osc: return "osc";
    case RawKind::plugin: return "plugin";
    case RawKind::keyboard: return "keyboard";
    case RawKind::mouse: return "mouse";
    }
    return "plugin";
}

RawKind rawKindNamed(const cydaw::base::Text& name)
{
    return name == "midi-in" ? RawKind::midiIn : name == "midi-out" ? RawKind::midiOut : name == "osc" ? RawKind::osc
           : name == "mouse" ? RawKind::mouse
           : name == "keyboard"                                                                          ? RawKind::keyboard
                                                                                                         : RawKind::plugin;
}

// The device most of its controls listen to (or answer), for settings made
// before a device had its own hardware.
std::string mostUsed(const control::VirtualDevice& device, const bool feedback)
{
    std::map<std::string, int> counts;
    for (const auto& control : device.controls)
        if (const auto& id = feedback ? control.feedbackDevice : control.sourceDevice; !id.empty())
            ++counts[id];
    std::string best;
    auto most = 0;
    for (const auto& [id, count] : counts)
        if (count > most)
            best = id, most = count;
    return best;
}

// A new device's name until it is given one ("New device 2").
bool defaultDeviceName(const std::string& name)
{
    const auto text = cydaw::base::Text::fromUTF8(name.c_str());
    return text.startsWith(cydaw::base::Text::fromUTF8("Nouveau p\xc3\xa9riph\xc3\xa9rique")) || text.startsWith("New device");
}

} // namespace

// A raw address as a person reads it: "CC 74 · ch. 1", "Note C3 · ch. 10".
cydaw::base::Text readableAddress(const std::string& address)
{
    if (address.rfind("sysex/", 0) == 0) {
        // Its first bytes: a maker's message is long.
        auto text = cydaw::base::Text("SysEx");
        for (std::size_t at = 6; at + 1 < address.size() && at < 6 + 24; at += 2)
            text << " " << cydaw::base::Text(address.substr(at, 2)).toUpperCase();
        return address.size() > 6 + 24 ? text + cydaw::base::Text::fromUTF8("\xe2\x80\xa6") : text;
    }
    const auto parts = cydaw::base::TextList::fromTokens(cydaw::base::Text(address), "/", "");
    if (parts.size() >= 3 && parts[0] == "cc14")
        return "CC " + parts[2] + " + " + cydaw::base::Text(parts[2].getIntValue() + 32) + middleDot() + "ch. " + parts[1];
    if (parts.size() >= 3 && (parts[0] == "nrpn" || parts[0] == "rpn"))
        return parts[0].toUpperCase() + " " + parts[2] + middleDot() + "ch. " + parts[1];
    if (parts.size() >= 3 && (parts[0] == "nrpnstep" || parts[0] == "rpnstep"))
        return parts[0].upToFirstOccurrenceOf("step", false, false).toUpperCase() + " " + parts[2] + cydaw::base::Text::fromUTF8(" \xc2\xb1") + middleDot()
               + "ch. " + parts[1];
    if (parts.size() >= 3 && parts[0] == "cc")
        return "CC " + parts[2] + middleDot() + "ch. " + parts[1];
    if (parts.size() >= 3 && parts[0] == "note")
        return ui::Ls("Note ", "Note ") + cydaw::midi::Message::getMidiNoteName(parts[2].getIntValue(), true, true, 3) + middleDot() + "ch. "
               + parts[1];
    if (parts.size() >= 2 && parts[0] == "pb")
        return ui::Ls("Pitch bend · ch. ", "Pitch bend · ch. ") + parts[1];
    if (parts.size() >= 2 && parts[0] == "at")
        return ui::Ls("Pression · ch. ", "Pressure · ch. ") + parts[1];
    if (parts.size() >= 3 && parts[0] == "pc")
        return ui::Ls("Programme ", "Program ") + parts[2] + middleDot() + "ch. " + parts[1];
    if (parts.size() >= 2 && parts[0] == "key")
        return ui::Ls("Touche ", "Key ") + address.substr(4);
    if (parts.size() >= 2 && parts[0] == "button")
        return ui::Ls("Bouton ", "Button ") + parts[1].toUpperCase();
    if (parts.size() >= 2 && parts[0] == "trigger")
        return parts[1] == "left" ? ui::Ls("Gâchette gauche", "Left trigger") : ui::Ls("Gâchette droite", "Right trigger");
    if (parts.size() >= 2 && parts[0] == "axis") {
        const auto& name = parts[1];
        if(name=="x" || name=="y")return ui::Ls("Position souris ","Mouse position ")+name.toUpperCase();
        const auto side = name.startsWith("left") ? ui::Ls("Stick gauche ", "Left stick ") : ui::Ls("Stick droit ", "Right stick ");
        return side + name.getLastCharacters(1);
    }
    return cydaw::base::Text(address);
}

namespace {

// A raw device's id that can go into another id.
std::string slug(const std::string& id)
{
    std::string out;
    for (const auto c : id)
        out += std::isalnum(static_cast<unsigned char>(c)) != 0 ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : '-';
    return out;
}

// "MIDIIN2 (box)" and "MIDIOUT2 (box)": the same box.
cydaw::base::Text withoutDirection(const cydaw::base::Text& name)
{
    return name.replace("MIDIIN", "MIDI").replace("MIDIOUT", "MIDI").replace(" In", "").replace(" Out", "")
        .replace(" IN", "").replace(" OUT", "").trim();
}

} // namespace

// ---- OSC -----------------------------------------------------------------------------------

struct Controllers::Impl::OscPort final {
    OscPort(Impl& owner, std::string device)
        :receiver([this](const control::osc::Message& message){take(message);}),owner_(owner),device_(std::move(device)){}
    ~OscPort(){receiver.disconnect();sender.disconnect();}
    // Each number its own address; none: a press and its let go.
    void take(const control::osc::Message& message)
    {
        const auto& address = message.address;
        auto index = 0;
        for (const auto& argument : message.arguments) {
            // A controller sends a few numbers per address, not thousands.
            if (index >= 64)
                break;
            const auto value = argument;
            if (!value)
                continue;
            owner_.post({ Incoming::Kind::message, device_, { index == 0 ? address : address + "#" + std::to_string(index), *value } });
            ++index;
        }
        if (message.arguments.empty()) {
            owner_.post({ Incoming::Kind::message, device_, { address, 1.0 } });
            owner_.post({ Incoming::Kind::message, device_, { address, 0.0 } });
        }
    }

    control::osc::Receiver receiver;
    control::osc::Sender sender;
    bool listening {};
    bool sending {};

private:
    Impl& owner_;
    std::string device_;
};

// ---- Application plug-ins: their thread --------------------------------------------------------

struct Controllers::Impl::PluginThread final : cydaw::base::Thread {
    explicit PluginThread(Impl& owner) : cydaw::base::Thread("cydaw-control-plugins"), owner_(owner) {}
    void run() override
    {
        while (!threadShouldExit()) {
            std::vector<std::pair<int, std::pair<std::string, control::RawMessage>>> sends;
            {
                const std::scoped_lock hold(lock);
                sends.swap(outgoing);
            }
            for (const auto& [index, send] : sends)
                if (index >= 0 && index < static_cast<int>(owner_.plugins.size())) {
                    const auto& plugin = *owner_.plugins[static_cast<std::size_t>(index)];
                    if (plugin.started && plugin.api->send != nullptr)
                        (void) plugin.api->send(send.first.c_str(), send.second.address.c_str(), send.second.value);
                }
            for (auto& plugin : owner_.plugins)
                if (plugin->started && plugin->api->poll != nullptr)
                    plugin->api->poll();
            wait(10);
        }
    }
    std::mutex lock;
    std::vector<std::pair<int, std::pair<std::string, control::RawMessage>>> outgoing;

private:
    Impl& owner_;
};

namespace {

struct PluginContext {
    Controllers::Impl* impl {};
    int index {};
};
std::vector<std::unique_ptr<PluginContext>> pluginContexts;

std::string pluginDeviceId(const Controllers::Impl& impl, const int index, const char* device)
{
    const auto& plugin = *impl.plugins[static_cast<std::size_t>(index)];
    return "plugin:" + slug(plugin.name.toStdString()) + "/" + std::string(device != nullptr ? device : "");
}

} // namespace

// ---- The whole --------------------------------------------------------------------------------

Controllers::Impl::Impl(Studio& studioIn, UiState& state, ImGuiHost& hostIn, const bool keep, ComputerKeyboard* keyboard)
    : directMidi([&studioIn](std::span<const std::uint8_t> bytes) {
          studioIn.engine().controllerMidiMessage(cydaw::midi::Message(bytes.data(), static_cast<int>(bytes.size())));
      }), noteKeyboard(keyboard), targets(studioIn, state), surfaces(studioIn, state, targets), studio(studioIn), uiState(state), host(hostIn),
      keepSettings(keep)
{
    restoreGlobal(cydaw::base::JSON::parse(studio.settings().getValue("controllers")));
    // The computer's keyboard: always there.
    if (rawDevice(computerKeyboardId) == nullptr) {
        raw.push_back(std::make_unique<RawDevice>());
        raw.back()->id = computerKeyboardId;
        raw.back()->kind = RawKind::keyboard;
    }
    if (auto* keyboard = rawDevice(computerKeyboardId)) {
        keyboard->name = "Computer keyboard";
        keyboard->notes = false;
        keyboard->present = true;
    }
    if (rawDevice("mouse:computer") == nullptr) {
        raw.push_back(std::make_unique<RawDevice>());raw.back()->id="mouse:computer";
        raw.back()->name="Computer mouse";raw.back()->kind=RawKind::mouse;raw.back()->present=true;
    }
    if (host.ownWindows) {
        nativeInput = std::make_unique<NativeControllerInput>([this](const NativeControllerInput::Event& event) {
            if (event.address == "disconnect") {
                directMidi.releaseSource(event.source);
                if (event.keyboard && noteKeyboard) noteKeyboard->allNotesOff();
                return;
            }
            if(event.keyboard && event.down && noteKeyboard && !noteKeyboard->nativeControlsAllowed()) {
                directMidi.releaseSource(event.source);noteKeyboard->allNotesOff();return;
            }
            post({Incoming::Kind::message,event.source,{event.address,event.value}});
            if (event.keyboard && noteKeyboard)
                noteKeyboard->nativeKey(event.scan,event.down,nativeLearning.load() || directMidi.claims(event.source,event.address));
        });
        if (noteKeyboard) noteKeyboard->useNativeInput(nativeInput->available());
    }
    if(auto* mouse=rawDevice("mouse:computer")) {
        mouse->kind=RawKind::mouse;
        mouse->present=nativeInput && nativeInput->available();
    }
    profiles.refresh();
    scanMidi();
    loadPlugins();
    restoreProject(studio.controllerAssignments());
    projectRevision = studio.controllerAssignmentsRevision();
    studio.engine().setMidiInputGate([this](const cydaw::base::Text& identifier, const cydaw::midi::Message& message) {
        return gatePasses(identifier, message);
    });
    refreshGate();
    startTimerHz(30);
}

Controllers::Impl::~Impl()
{
    nativeInput.reset();
    directMidi.panic();
    if (noteKeyboard) noteKeyboard->useNativeInput(false);
    stopTimer();
    cancelPendingUpdate();
    studio.engine().setMidiInputGate(nullptr);
    if (globalDirty)
        saveNow();
    auto& manager = studio.engine().deviceManager();
    for (const auto& device : raw)
        if (device->kind == RawKind::midiIn && device->identifier.isNotEmpty())
            manager.removeMidiInputDeviceCallback(device->identifier, this);
    unloadPlugins();
    for (auto& device : raw)
        closeRaw(*device);
}

Controllers::Impl::RawDevice* Controllers::Impl::rawDevice(const std::string_view id)
{
    for (auto& device : raw)
        if (device->id == id)
            return device.get();
    return nullptr;
}

const Controllers::Impl::RawDevice* Controllers::Impl::rawDevice(const std::string_view id) const
{
    for (const auto& device : raw)
        if (device->id == id)
            return device.get();
    return nullptr;
}

// ---- MIDI -------------------------------------------------------------------------------------

void Controllers::Impl::scanMidi()
{
    auto& manager = studio.engine().deviceManager();
    cydaw::base::TextList known;
    for (const auto& line : cydaw::base::TextList::fromLines(studio.settings().getValue("knownMidiInputs")))
        known.addIfNotAlreadyThere(cydaw::midi::portIdentifier(line));
    bool discovered = false;
    for (auto& device : raw)
        if (device->kind == RawKind::midiIn || device->kind == RawKind::midiOut)
            device->present = false;
    const auto list = [&](const cydaw::base::Array<cydaw::midi::DeviceInfo>& devices, const RawKind kind) {
        std::map<cydaw::base::Text, int> seen;
        for (const auto& info : devices) {
            auto name = info.name;
            if (const auto count = ++seen[info.name]; count > 1)
                name << " #" << count;
            const auto id = (kind == RawKind::midiIn ? "midi-in:" : "midi-out:") + name.toStdString();
            auto* device = rawDevice(id);
            if (device == nullptr) {
                raw.push_back(std::make_unique<RawDevice>());
                device = raw.back().get();
                device->id = id;
                device->kind = kind;
                device->name = name;
            }
            device->present = true;
            if (device->identifier != info.identifier) {
                if (kind == RawKind::midiIn && device->identifier.isNotEmpty())
                    manager.removeMidiInputDeviceCallback(device->identifier, this);
                device->identifier = info.identifier;
                if (kind == RawKind::midiIn)
                    manager.addMidiInputDeviceCallback(device->identifier, this);
            }
            // Discover and open new MIDI keyboards here, independently of frames.
            // Known disabled ports stay disabled. Automated profiles never auto-open.
            if (kind == RawKind::midiIn) {
                if (keepSettings && !known.contains(device->identifier)) {
                    known.add(device->identifier);
                    manager.setMidiInputDeviceEnabled(device->identifier, true);
                    discovered = true;
                }
                device->enabled = manager.isMidiInputDeviceEnabled(device->identifier);
            }
        }
    };
    const auto inputs = cydaw::midi::Input::getAvailableDevices();
    list(inputs, RawKind::midiIn);
    list(cydaw::midi::Output::getAvailableDevices(), RawKind::midiOut);
    // One unplugged and plugged again is heard again.
    manager.refreshMidiInputs(inputs);
    if (discovered) {
        studio.settings().setValue("knownMidiInputs", known.joinIntoString("\n"));
        studio.saveAudioSetup();
    }
    {
        const std::scoped_lock hold(gateLock);
        midiNames.clear();
        for (const auto& device : raw)
            if (device->kind == RawKind::midiIn && device->present)
                midiNames[device->identifier] = device->id;
    }
    for (auto& device : raw)
        if (device->kind == RawKind::midiIn && !device->present)
            directMidi.releaseSource(device->id);
    refreshGate();
}

void Controllers::Impl::refreshGate()
{
    const auto fingerprint=cydaw::base::JSON::toString(globalState(),true).toStdString()+cydaw::base::JSON::toString(projectAssignments(),true).toStdString();
    if (fingerprint != directFingerprint) {
        directFingerprint=fingerprint;
        rebuildMath();
        std::set<std::string> disabled;
        for (const auto& device:raw) if(!device->enabled) disabled.insert(device->id);
        directMidi.configure(router,std::move(disabled));
    }
    std::set<std::string> silent;
    for (const auto& device : raw)
        if (device->kind == RawKind::midiIn && !device->notes)
            silent.insert(device->id);
    std::set<std::pair<std::string, std::string>> taken;
    for (const auto& assignment : router.assignments)
        if (const auto* control = router.findControl(assignment.device, assignment.control))
            if (control->sourceDevice.rfind("midi-in:", 0) == 0)
                taken.insert({ control->sourceDevice, control->sourceAddress });
    // A surface's buttons are notes and its faders bends: no instrument's.
    surfaces.configure(router.devices);
    for (const auto& device : router.devices)
        if (isSurfaceProtocol(device.protocol) && !device.input.empty())
            silent.insert(device.input);
    watchSysex();
    const std::scoped_lock hold(gateLock);
    silentDevices = std::move(silent);
    takenAddresses = std::move(taken);
}

std::optional<std::vector<control::Modifier>> Controllers::Impl::compileMath(const std::string& id) const
{
    std::vector<control::Modifier> functions;
    std::set<std::string> open;
    int visited = 0;
    const auto visit = [&](auto&& self, const std::string& key) -> bool {
        const auto graph = mathGraphs.find(key);
        if (graph == mathGraphs.end() || open.size() >= 16 || !open.insert(key).second)
            return false;
        for (const auto& node : graph->second.nodes) {
            if (++visited > 256)
                return false;
            if (const auto* modifier = std::get_if<control::Modifier>(&node)) {
                if (modifier->kind == control::ModifierKind::toggle || modifier->kind == control::ModifierKind::relative)
                    return false;
                functions.push_back(*modifier);
            } else if (!self(self, std::get<std::string>(node))) {
                return false;
            }
        }
        open.erase(key);
        return true;
    };
    if (!id.empty() && !visit(visit, id))
        return std::nullopt;
    return functions;
}

void Controllers::Impl::rebuildMath()
{
    const auto prepare = [this](control::Transfer& transfer) {
        const auto compiled = compileMath(transfer.graph);
        transfer.functions = compiled.value_or(std::vector<control::Modifier>());
    };
    for (auto& device : router.devices)
        for (auto& control : device.controls)
            prepare(control.transfer);
    for (auto& assignment : router.assignments)
        prepare(assignment.transfer);
}

cydaw::base::Value Controllers::Impl::mathGraphList() const
{
    cydaw::base::Array<cydaw::base::Value> graphs;
    for (const auto& [id, graph] : mathGraphs) {
        auto entry = object();
        set(entry, "id", cydaw::base::Text(id));
        set(entry, "name", cydaw::base::Text(graph.name));
        cydaw::base::Array<cydaw::base::Value> nodes;
        for (const auto& node : graph.nodes)
            if (const auto* modifier = std::get_if<control::Modifier>(&node)) {
                nodes.add(modifierVar(*modifier));
            } else {
                auto reference = object();
                set(reference, "graph", cydaw::base::Text(std::get<std::string>(node)));
                nodes.add(reference);
            }
        set(entry, "nodes", nodes);
        graphs.add(entry);
    }
    return graphs;
}

// ---- Opening, closing, sending -------------------------------------------------------------------

void Controllers::Impl::applyRaw(RawDevice& device)
{
    device.error.clear();
    if (device.kind == RawKind::midiIn) {
        if (device.present) {
            studio.engine().deviceManager().setMidiInputDeviceEnabled(device.identifier, device.enabled);
            if (keepSettings) studio.saveAudioSetup();
        }
    } else if (device.kind == RawKind::midiOut) {
        if (!device.enabled)
            device.output.reset();
    } else if (device.kind == RawKind::osc) {
        device.osc.reset();
        device.present = false;
        if (!device.enabled)
            return;
        auto port = std::make_unique<OscPort>(*this, device.id);
        if (device.listenPort > 0) {
            port->listening = port->receiver.connect(device.listenPort, device.network);
            if (!port->listening)
                device.error = ui::Ls("Le port ", "Port ") + cydaw::base::Text(device.listenPort)
                               + ui::Ls(" est déjà pris.", " is already taken.");
        }
        if (device.sendPort > 0)
            port->sending = port->sender.connect(device.sendHost, device.sendPort);
        device.present = port->listening || port->sending;
        device.osc = std::move(port);
    }
}

void Controllers::Impl::closeRaw(RawDevice& device)
{
    device.output.reset();
    device.osc.reset();
}

Controllers::Impl::RawDevice& Controllers::Impl::addOsc(const cydaw::base::Text& name, const int listenPort, const cydaw::base::Text& sendHost,
                                                        const int sendPort, const bool network)
{
    std::vector<std::string> taken;
    for (const auto& device : raw)
        taken.push_back(device->id);
    raw.push_back(std::make_unique<RawDevice>());
    auto& device = *raw.back();
    device.id = control::Router::freshId("osc", taken);
    device.kind = RawKind::osc;
    device.name = name.isNotEmpty() ? name : cydaw::base::Text("OSC");
    device.listenPort = listenPort;
    device.sendHost = sendHost.isNotEmpty() ? sendHost : cydaw::base::Text("127.0.0.1");
    device.sendPort = sendPort;
    device.network = network;
    applyRaw(device);
    changed(true, false);
    return device;
}

void Controllers::Impl::removeRaw(const std::string_view id)
{
    for (auto it = raw.begin(); it != raw.end(); ++it)
        if ((*it)->id == id) {
            // Only what CyDAW made can go: a port or a plug-in's device is
            // there as long as it is plugged in.
            if ((*it)->kind != RawKind::osc && (*it)->present)
                return;
            closeRaw(**it);
            raw.erase(it);
            changed(true, false);
            return;
        }
}

cydaw::base::Text Controllers::Impl::nameOf(const std::string_view id) const
{
    if(id=="mouse:computer")return ui::Ls("Souris de l’ordinateur","Computer mouse");
    if (id == computerKeyboardId)
        return ui::Ls("Clavier de l'ordinateur", "Computer keyboard");
    if (const auto* device = rawDevice(id))
        return device->name;
    return cydaw::base::Text(std::string(id));
}

cydaw::base::Text Controllers::Impl::familyOf(const RawDevice& device) const
{
    switch (device.kind) {
    case RawKind::midiIn:
    case RawKind::midiOut: return "MIDI";
    case RawKind::osc: return ui::Ls("OSC (r\xc3\xa9seau)", "OSC (network)");
    case RawKind::mouse:
    case RawKind::keyboard: return ui::Ls("Cet ordinateur", "This computer");
    case RawKind::plugin: break;
    }
    if (device.plugin >= 0 && device.plugin < static_cast<int>(plugins.size()))
        return plugins[static_cast<std::size_t>(device.plugin)]->name;
    return ui::Ls("Plug-ins d'application", "Application plug-ins");
}

std::string Controllers::Impl::feedbackFor(const std::string_view inputDevice) const
{
    const auto* input = rawDevice(inputDevice);
    if (input == nullptr)
        return {};
    if (input->kind == RawKind::osc)
        return input->sendPort > 0 ? input->id : std::string();
    if (input->kind == RawKind::plugin)
        return input->id;
    if (input->kind == RawKind::midiIn) {
        if (const auto* same = rawDevice("midi-out:" + input->name.toStdString()))
            return same->id;
        for (const auto& device : raw)
            if (device->kind == RawKind::midiOut && withoutDirection(device->name) == withoutDirection(input->name))
                return device->id;
    }
    return {};
}

void Controllers::Impl::send(const std::string_view id, const control::RawMessage& message)
{
    auto* device = rawDevice(id);
    if (device == nullptr || !device->enabled)
        return;
    if (device->kind == RawKind::midiOut) {
        if (!openOutput(*device))
            return;
        // A pair, a parameter: several messages.
        for (const auto& bytes : control::toMidiMessages(message))
            sendBytes(*device, bytes);
    } else if (device->kind == RawKind::osc) {
        if (device->osc == nullptr || !device->osc->sending)
            return;
        // A second number ("#1") is not said back on its own.
        if (message.address.empty() || message.address[0] != '/' || message.address.find('#') != std::string::npos)
            return;
        (void) device->osc->sender.send(message.address,static_cast<float>(message.value));
    } else if (device->kind == RawKind::plugin) {
        if (pluginThread == nullptr || device->plugin < 0)
            return;
        const std::scoped_lock hold(pluginThread->lock);
        pluginThread->outgoing.push_back({ device->plugin, { device->pluginDevice, message } });
    } else {
        return;
    }
    device->activity = secondsNow();
    see(true, device->id, message);
}

// ---- Application plug-ins ------------------------------------------------------------------------

cydaw::base::Array<cydaw::base::File> Controllers::Impl::pluginFolders()
{
    return { cydaw::base::File::getSpecialLocation(cydaw::base::File::currentExecutableFile).getSiblingFile("ControlPlugins"),
             cydaw::base::File::getSpecialLocation(cydaw::base::File::userDocumentsDirectory).getChildFile("CyDAW").getChildFile("Control Plugins") };
}

void Controllers::Impl::loadPlugins()
{
    pluginHost.device_added = [](void* context, const char* id, const char* name) {
        const auto* c = static_cast<PluginContext*>(context);
        Incoming incoming;
        incoming.kind = Incoming::Kind::added;
        incoming.device = id != nullptr ? id : "";
        incoming.name = cydaw::base::Text::fromUTF8(name != nullptr ? name : id);
        incoming.plugin = c->index;
        c->impl->post(std::move(incoming));
    };
    pluginHost.device_removed = [](void* context, const char* id) {
        const auto* c = static_cast<PluginContext*>(context);
        Incoming incoming;
        incoming.kind = Incoming::Kind::removed;
        incoming.device = id != nullptr ? id : "";
        incoming.plugin = c->index;
        c->impl->post(std::move(incoming));
    };
    pluginHost.message = [](void* context, const char* device, const char* address, const double value) {
        const auto* c = static_cast<PluginContext*>(context);
        if (device == nullptr || address == nullptr || !std::isfinite(value))
            return;
        c->impl->post({ Incoming::Kind::message, pluginDeviceId(*c->impl, c->index, device), { address, value } });
    };
    pluginHost.log = [](void* context, const char* line) {
        const auto* c = static_cast<PluginContext*>(context);
        if (line != nullptr)
            c->impl->post({ Incoming::Kind::message, "log", { std::string("log: ") + line, 0.0 }, {}, c->index });
    };
    for (const auto& folder : pluginFolders())
        for (const auto& file : folder.findChildFiles(cydaw::base::File::findFiles, false, "*.cyctl")) {
            auto plugin = std::make_unique<Plugin>();
            plugin->file = file;
            plugin->name = file.getFileNameWithoutExtension();
            plugin->library = std::make_unique<cydaw::base::DynamicLibrary>();
            if (!plugin->library->open(file.getFullPathName())) {
                plugin->error = ui::Ls("Bibliothèque illisible", "Library cannot be loaded");
            } else if (auto* entry = reinterpret_cast<CyControlPluginEntry>(plugin->library->getFunction(CYDAW_CONTROL_PLUGIN_ENTRY));
                       entry == nullptr) {
                plugin->error = ui::Ls("Pas un plug-in CyDAW", "Not a CyDAW plug-in");
            } else if (plugin->api = entry(); plugin->api == nullptr || plugin->api->abi_version != CYDAW_CONTROL_ABI_VERSION
                                              || plugin->api->start == nullptr) {
                plugin->error = ui::Ls("Version d'interface inconnue", "Unknown interface version");
                plugin->api = nullptr;
            } else if (plugin->api->name != nullptr) {
                plugin->name = cydaw::base::Text::fromUTF8(plugin->api->name);
            }
            plugins.push_back(std::move(plugin));
        }
    for (std::size_t index = 0; index < plugins.size(); ++index) {
        auto& plugin = *plugins[index];
        if (plugin.api == nullptr)
            continue;
        pluginContexts.push_back(std::make_unique<PluginContext>(PluginContext { this, static_cast<int>(index) }));
        auto host = pluginHost;
        host.context = pluginContexts.back().get();
        // The host table must outlive the call: the plug-in may keep it.
        static std::vector<std::unique_ptr<CyControlHost>> hosts;
        hosts.push_back(std::make_unique<CyControlHost>(host));
        plugin.started = plugin.api->start(hosts.back().get()) != 0;
        if (!plugin.started)
            plugin.error = ui::Ls("N'a pas démarré", "Did not start");
    }
    if (std::any_of(plugins.begin(), plugins.end(), [](const auto& p) { return p->started; })) {
        pluginThread = std::make_unique<PluginThread>(*this);
        pluginThread->startThread();
    }
}

void Controllers::Impl::unloadPlugins()
{
    if (pluginThread != nullptr)
        pluginThread->stopThread(-1);
    pluginThread.reset();
    for (auto& plugin : plugins)
        if (plugin->started && plugin->api->stop != nullptr)
            plugin->api->stop();
    plugins.clear();
    pluginContexts.clear();
}

// ---- What the devices heard ----------------------------------------------------------------------

void Controllers::Impl::post(Incoming incoming)
{
    // Producer/service thread: MIDI conversion happens here, before any UI
    // queue. Existing DAW commands/learning/monitoring are dispatched below.
    if (incoming.kind == Incoming::Kind::message) directMidi.receive(incoming.device,incoming.message);
    else if (incoming.kind == Incoming::Kind::removed)
        directMidi.releaseSource(pluginDeviceId(*this,incoming.plugin,incoming.device.c_str()));
    {
        const std::scoped_lock hold(queueLock);
        // Flooded: the oldest half goes at once (not one by one, each time).
        if (queue.size() > 4'096)
            queue.erase(queue.begin(), queue.begin() + 2'048);
        queue.push_back(std::move(incoming));
    }
    triggerAsyncUpdate();
}

void Controllers::Impl::handleAsyncUpdate()
{
    std::vector<Incoming> taken;
    {
        const std::scoped_lock hold(queueLock);
        taken.swap(queue);
    }
    for (const auto& incoming : taken)
        process(incoming);
    if (!taken.empty())
        host.wake(4);
}

void Controllers::Impl::process(const Incoming& incoming)
{
    if (incoming.kind == Incoming::Kind::added || incoming.kind == Incoming::Kind::removed) {
        const auto id = pluginDeviceId(*this, incoming.plugin, incoming.device.c_str());
        auto* device = rawDevice(id);
        if (device == nullptr && incoming.kind == Incoming::Kind::added) {
            raw.push_back(std::make_unique<RawDevice>());
            device = raw.back().get();
            device->id = id;
            device->kind = RawKind::plugin;
        }
        if (device != nullptr) {
            if (incoming.kind == Incoming::Kind::added)
                device->name = incoming.name;
            device->plugin = incoming.plugin;
            device->pluginDevice = incoming.device;
            device->present = incoming.kind == Incoming::Kind::added;
        }
        return;
    }
    if (incoming.device == "log") {
        see(false, "log", incoming.message);
        return;
    }
    auto* device = rawDevice(incoming.device);
    if (device == nullptr || !device->enabled)
        return;
    device->activity = secondsNow();
    see(false, device->id, incoming.message);
    const auto& message = incoming.message;
    // OSC's own addresses: /cydaw/<target> moves it, without a virtual control.
    if (device->kind == RawKind::osc && device->cydawAddresses && message.address.rfind(cydawPrefix, 0) == 0) {
        const auto key = message.address.substr(std::string(cydawPrefix).size());
        if (!targets.describe(key))
            return;
        static std::map<std::string, double> previous;
        const auto before = previous.contains(key) ? previous[key] : 0.0;
        previous[key] = message.value;
        device->touched.insert(key);
        if (targets.apply(key, message.value, before < 0.5 && message.value >= 0.5, before >= 0.5 && message.value < 0.5, false))
            ordered[key] = { std::clamp(message.value, 0.0, 1.0), secondsNow(), {}, device->id };
        return;
    }
    if (incoming.port && hearLearnt(*device, message))
        return;
    if (!incoming.port && learnDevice(*device, message))
        return;
    if (incoming.port && !learnHardware.empty() && learnDevice(*device, message))
        return;
    if (learnSource || (learnMode && !learnTarget.empty())) {
        learnFrom(device->id, message);
        return;
    }
    // A rule made for a surface's control wins over what the surface does.
    if (surfaces.hears(device->id) && !router.controlFedBy(device->id, message.address) && surfaces.receive(device->id, message))
        return;
    const auto moved = router.receive(device->id, message);
    if (moved.empty())
        return;
    applyOrders(router.orders(moved, [this](const std::string& target) { return targets.value(target); }));
}

void Controllers::Impl::applyOrders(const std::vector<control::Router::Order>& orders)
{
    for (const auto& order : orders)
        if (!control::DirectMidiBridge::isTarget(order.target) && targets.apply(order.target, order.value, order.pressed, order.released, order.momentary))
            if (const auto now = targets.value(order.target))
                ordered[order.target] = { *now, secondsNow(), order.by, {} };
}

void Controllers::Impl::see(const bool out, const std::string& device, const control::RawMessage& message)
{
    if (monitorPaused)
        return;
    monitor.push_back({ secondsNow(), out, device, message });
    while (monitor.size() > monitorLength)
        monitor.pop_front();
}

// ---- Feedback --------------------------------------------------------------------------------------

void Controllers::Impl::timerCallback()
{
    // A project opened or made: its assignments.
    if (studio.controllerAssignmentsRevision() != projectRevision) {
        projectRevision = studio.controllerAssignmentsRevision();
        restoreProject(studio.controllerAssignments());
        told.clear();
    }
    static int ticks = 0;
    if (++ticks % 90 == 0)
        scanMidi();
    if (globalDirty && ticks % 30 == 0)
        saveNow();
    flushReaders();
    decideLearnt();
    followOutputs();
    feedback(false);
    surfaces.show([this](const std::string& output, const std::span<const std::uint8_t> bytes) {
        if (auto* device = rawDevice(output); device != nullptr && device->enabled && device->kind == RawKind::midiOut)
            sendBytes(*device, bytes);
    });
}

void Controllers::Impl::feedback(const bool force)
{
    std::set<std::string> keys;
    for (const auto& assignment : router.assignments)
        keys.insert(assignment.target);
    for (const auto& device : raw)
        if (device->kind == RawKind::osc)
            keys.insert(device->touched.begin(), device->touched.end());
    const auto now = secondsNow();
    for (const auto& key : keys) {
        const auto value = targets.value(key);
        if (!value)
            continue;
        const auto last = told.find(key);
        if (!force && last != told.end() && std::abs(last->second - *value) < 1.0e-4)
            continue;
        told[key] = *value;
        const auto mine = ordered.find(key);
        const auto byThis = mine != ordered.end() && std::abs(mine->second.value - *value) < 0.01 && now - mine->second.at < 1.0;
        // Seen elsewhere: what this router ordered is no echo to wait for any
        // more (back at that value later, it was moved by something else).
        if (mine != ordered.end() && !byThis)
            ordered.erase(mine);
        const auto echo = byThis && !force;
        // (The others on the same target are told: only the one that moved
        // it knows.)
        for (const auto& answer : router.targetMoved(key, *value, echo ? &mine->second.by : nullptr))
            send(answer.device, answer.message);
        for (const auto& device : raw)
            if (device->kind == RawKind::osc && device->touched.contains(key) && !(echo && device->id == mine->second.address))
                send(device->id, { cydawPrefix + key, *value });
    }
}

// ---- Virtual controllers and assignments --------------------------------------------------------------

std::string Controllers::Impl::addVirtualDevice(const cydaw::base::Text& name, const std::string& input, const std::string& output)
{
    std::vector<std::string> taken;
    std::set<std::string> names;
    for (const auto& device : router.devices) {
        taken.push_back(device.id);
        names.insert(device.name);
    }
    control::VirtualDevice device;
    device.id = control::Router::freshId("virtual", taken);
    if (name.isNotEmpty()) {
        device.name = name.toStdString();
    } else {
        // Named after its hardware, or "New device"; a name of its own ("… 2").
        const auto base = input.empty() ? ui::Ls("Nouveau p\xc3\xa9riph\xc3\xa9rique", "New device") : nameOf(input);
        auto unique = base;
        for (auto number = 2; names.contains(unique.toStdString()); ++number)
            unique = base + " " + cydaw::base::Text(number);
        device.name = unique.toStdString();
    }
    device.input = input;
    device.output = output.empty() && !input.empty() ? feedbackFor(input) : output;
    router.devices.push_back(device);
    changed(true, false);
    return device.id;
}

std::string Controllers::Impl::duplicateVirtualDevice(const std::string& id)
{
    const auto* original = router.findDevice(id);
    if (original == nullptr)
        return {};
    std::vector<std::string> taken;
    for (const auto& device : router.devices)
        taken.push_back(device.id);
    // The copy waits for hardware of its own (another box of the same kind):
    // until then its controls hear nothing.
    auto copy = *original;
    copy.id = control::Router::freshId("virtual", taken);
    copy.name = (cydaw::base::Text::fromUTF8(original->name.c_str()) + ui::Ls(" (copie)", " (copy)")).toStdString();
    for (auto& control : copy.controls) {
        if (control.sourceDevice == copy.input)
            control.sourceDevice.clear();
        if (control.feedbackDevice == copy.output)
            control.feedbackDevice.clear();
    }
    copy.input.clear();
    copy.output.clear();
    std::vector<control::Assignment> assignments;
    for (const auto& assignment : router.assignments)
        if (assignment.device == id) {
            auto again = assignment;
            again.device = copy.id;
            assignments.push_back(again);
        }
    const auto project = std::any_of(assignments.begin(), assignments.end(), [](const auto& a) { return a.project; });
    router.devices.push_back(std::move(copy));
    router.assignments.insert(router.assignments.end(), assignments.begin(), assignments.end());
    changed(true, project);
    return router.devices.back().id;
}

void Controllers::Impl::setDeviceInput(control::VirtualDevice& device, const std::string& input)
{
    const auto before = device.input;
    for (auto& control : device.controls)
        if (control.sourceDevice == before || control.sourceDevice.empty())
            control.sourceDevice = input;
    device.input = input;
    // The output that answered the old input answers the new one.
    if (device.output.empty() || device.output == feedbackFor(before))
        setDeviceOutput(device, feedbackFor(input));
    changed(true, false);
}

void Controllers::Impl::setDeviceOutput(control::VirtualDevice& device, const std::string& output)
{
    for (auto& control : device.controls)
        if (control.feedbackDevice == device.output || control.feedbackDevice.empty()) {
            control.feedbackDevice = output;
            if (output.empty())
                control.feedbackAddress.clear();
            else if (control.feedbackAddress.empty())
                control.feedbackAddress = control.sourceAddress;
        }
    device.output = output;
    changed(true, false);
}

std::string Controllers::Impl::addControl(const std::string& deviceId, const cydaw::base::Text& name, const control::ControlKind kind,
                                          const std::string& sourceDevice, const std::string& sourceAddress)
{
    auto* device = router.findDevice(deviceId);
    if (device == nullptr)
        return {};
    std::vector<std::string> taken;
    for (const auto& control : device->controls)
        taken.push_back(control.id);
    // A control listens to its device's hardware; a device without any
    // takes the first control's source as its own.
    const auto source = sourceDevice.empty() ? device->input : sourceDevice;
    if (device->input.empty() && !source.empty()) {
        device->input = source;
        if (device->output.empty())
            device->output = feedbackFor(source);
    }
    control::VirtualControl control;
    control.id = control::Router::freshId(control::controlKindName(kind), taken);
    control.kind = kind;
    control.chain = control::defaultChain(kind);
    control.sourceDevice = source;
    control.sourceAddress = sourceAddress;
    control.feedbackDevice = source == device->input ? device->output : feedbackFor(source);
    if (!control.feedbackDevice.empty())
        control.feedbackAddress = sourceAddress;
    control.name = (name.isNotEmpty() ? name
                    : sourceAddress.empty() ? cydaw::base::Text(control.id)
                                            : readableAddress(sourceAddress)).toStdString();
    device->controls.push_back(control);
    changed(true, false);
    return control.id;
}

void Controllers::Impl::assign(const std::string& device, const std::string& control, const std::string& target, const bool replace)
{
    auto& list = router.assignments;
    const auto hadProject = std::any_of(list.begin(), list.end(), [&](const auto& a) { return a.target == target && a.project; });
    list.erase(std::remove_if(list.begin(), list.end(),
                              [&](const auto& a) {
                                  return a.target == target && (replace || (a.device == device && a.control == control));
                              }),
               list.end());
    control::Assignment assignment;
    assignment.device = device;
    assignment.control = control;
    assignment.target = target;
    const auto info = targets.describe(target);
    assignment.project = info && info->project;
    list.push_back(assignment);
    told.erase(target);
    changed(!assignment.project || !hadProject, assignment.project || hadProject);
}

void Controllers::Impl::unassign(const std::size_t index)
{
    if (index >= router.assignments.size())
        return;
    const auto project = router.assignments[index].project;
    router.assignments.erase(router.assignments.begin() + static_cast<std::ptrdiff_t>(index));
    changed(!project, project);
}

void Controllers::Impl::removeVirtualDevice(const std::string& id)
{
    if (learnHardware == id || learnControls == id)
        stopLearning();
    auto& list = router.assignments;
    const auto project = std::any_of(list.begin(), list.end(), [&](const auto& a) { return a.device == id && a.project; });
    list.erase(std::remove_if(list.begin(), list.end(), [&](const auto& a) { return a.device == id; }), list.end());
    auto& devices = router.devices;
    devices.erase(std::remove_if(devices.begin(), devices.end(), [&](const auto& d) { return d.id == id; }), devices.end());
    changed(true, project);
}

void Controllers::Impl::removeControl(const std::string& deviceId, const std::string& controlId)
{
    auto& list = router.assignments;
    const auto project = std::any_of(list.begin(), list.end(),
                                     [&](const auto& a) { return a.device == deviceId && a.control == controlId && a.project; });
    list.erase(std::remove_if(list.begin(), list.end(), [&](const auto& a) { return a.device == deviceId && a.control == controlId; }),
               list.end());
    if (auto* device = router.findDevice(deviceId))
        device->controls.erase(std::remove_if(device->controls.begin(), device->controls.end(),
                                              [&](const auto& c) { return c.id == controlId; }),
                               device->controls.end());
    changed(true, project);
}

std::string Controllers::Impl::virtualDeviceFor(const RawDevice& device)
{
    for (const auto& made : router.devices)
        if (made.input == device.id)
            return made.id;
    return addVirtualDevice({}, device.id, {});
}

// ---- Learning ----------------------------------------------------------------------------------------

void Controllers::Impl::learnFrom(const std::string& rawId, const control::RawMessage& message)
{
    // A key let go teaches nothing (its press did).
    if (control::isPressAddress(message.address) && message.value <= 0.0)
        return;
    const auto kind = control::kindForAddress(message.address);
    learnFrom(rawId, Learnt { message.address, kind, control::defaultChain(kind) });
}

void Controllers::Impl::learnFrom(const std::string& rawId, const Learnt& message)
{
    const auto* device = rawDevice(rawId);
    if (device == nullptr)
        return;
    if (learnSource) {
        if (auto* control = router.findControl(learnSource->first, learnSource->second)) {
            const auto answered = control->feedbackAddress == control->sourceAddress;
            control->sourceDevice = rawId;
            control->sourceAddress = message.address;
            if (control->feedbackDevice.empty()) {
                control->feedbackDevice = feedbackFor(rawId);
                control->feedbackAddress = control->feedbackDevice.empty() ? std::string() : message.address;
            } else if (answered) {
                control->feedbackAddress = message.address;
            }
            // An encoder: its ticks are read as it says them.
            if (message.kind == control::ControlKind::encoder) {
                const auto ticks = std::find_if(control->chain.begin(), control->chain.end(),
                                                [](const auto& modifier) { return modifier.kind == control::ModifierKind::relative; });
                if (ticks != control->chain.end())
                    ticks->a = message.chain.empty() ? 3.0 : message.chain.front().a;
                else if (control->chain == control::defaultChain(control->kind))
                    control->kind = message.kind, control->chain = message.chain;
            }
            learnStatus = cydaw::base::Text::fromUTF8(control->name.c_str()) + cydaw::base::Text::fromUTF8(" \xe2\x86\x90 ") + nameOf(rawId)
                          + middleDot() + readableAddress(message.address);
            changed(true, false);
        }
        learnSource.reset();
        return;
    }
    // The virtual control that raw address feeds, or a new one for it.
    std::string deviceId;
    std::string controlId;
    if (const auto fed = router.controlFedBy(rawId, message.address)) {
        deviceId = router.devices[fed->first].id;
        controlId = router.devices[fed->first].controls[fed->second].id;
    } else {
        deviceId = virtualDeviceFor(*device);
        controlId = addControl(deviceId, {}, message.kind, rawId, message.address);
        if (auto* made = router.findControl(deviceId, controlId))
            made->chain = message.chain;
    }
    assign(deviceId, controlId, learnTarget, true);
    if (auto* control = router.findControl(deviceId, controlId))
        learnStatus = learnTargetLabel + cydaw::base::Text::fromUTF8(" \xe2\x86\x90 ") + cydaw::base::Text::fromUTF8(control->name.c_str());
    selectedDevice = deviceId;
    selectedControl = controlId;
    learnTarget.clear();
    learnTargetLabel.clear();
    refreshGate();
}

bool Controllers::Impl::learnDevice(const RawDevice& source, const control::RawMessage& message)
{
    const auto letGo = control::isPressAddress(message.address) && message.value <= 0.0;
    if (!learnHardware.empty()) {
        if (!isInput(source.kind))
            return false;
        if (letGo)
            return true;
        if (auto* device = router.findDevice(learnHardware)) {
            setDeviceInput(*device, source.id);
            // A new device is named after what it is.
            if (device->controls.empty() && defaultDeviceName(device->name)) {
                std::set<std::string> names;
                for (const auto& other : router.devices)
                    if (other.id != device->id)
                        names.insert(other.name);
                const auto base = nameOf(source.id);
                auto unique = base;
                for (auto number = 2; names.contains(unique.toStdString()); ++number)
                    unique = base + " " + cydaw::base::Text(number);
                device->name = unique.toStdString();
            }
            learnStatus = cydaw::base::Text::fromUTF8(device->name.c_str()) + cydaw::base::Text::fromUTF8(" \xe2\x86\x90 ") + nameOf(source.id);
        }
        learnHardware.clear();
        return true;
    }
    if (!learnControls.empty()) {
        auto* device = router.findDevice(learnControls);
        if (device == nullptr) {
            learnControls.clear();
            return false;
        }
        if (device->input != source.id || letGo)
            return false;
        const auto known = std::any_of(device->controls.begin(), device->controls.end(), [&](const auto& control) {
            return control.sourceDevice == source.id && control.sourceAddress == message.address;
        });
        if (!known) {
            const auto kind = control::kindForAddress(message.address);
            learnControl(*device, source.id, { message.address, kind, control::defaultChain(kind) });
        }
        // And it moves what it already moves.
        return false;
    }
    return false;
}

void Controllers::Impl::learnControl(control::VirtualDevice& device, const std::string& rawId, const Learnt& learnt)
{
    selectedDevice = device.id;
    selectedControl = addControl(device.id, {}, learnt.kind, rawId, learnt.address);
    if (auto* made = router.findControl(device.id, selectedControl))
        made->chain = learnt.chain;
    learnStatus = cydaw::base::Text::fromUTF8(device.name.c_str()) + ui::Ls(" : nouvelle r\xc3\xa8gle ", ": new rule ")
                  + readableAddress(learnt.address);
}

void Controllers::Impl::stopLearning()
{
    learner.reset();
    learnHardware.clear();
    learnControls.clear();
    learnSource.reset();
    pickTarget.reset();
}

// ---- Files ---------------------------------------------------------------------------------------------

cydaw::base::Value Controllers::Impl::globalState() const
{
    auto state = object();
    set(state, "version", 1);
    set(state, "ports", steadyPorts);
    cydaw::base::Array<cydaw::base::Value> devices;
    for (const auto& device : raw) {
        auto item = object();
        set(item, "id", cydaw::base::Text(device->id));
        set(item, "name", device->name);
        set(item, "kind", rawKindName(device->kind));
        set(item, "enabled", device->enabled);
        set(item, "notes", device->notes);
        if (device->kind == RawKind::osc) {
            set(item, "listenPort", device->listenPort);
            set(item, "network", device->network);
            set(item, "sendHost", device->sendHost);
            set(item, "sendPort", device->sendPort);
            set(item, "cydawAddresses", device->cydawAddresses);
        }
        devices.add(item);
    }
    set(state, "raw", devices);
    set(state, "mathGraphs", mathGraphList());
    cydaw::base::Array<cydaw::base::Value> virtualDevices;
    for (const auto& device : router.devices)
        virtualDevices.add(deviceVar(device));
    set(state, "virtual", virtualDevices);
    if (!dismissedProposals.empty()) {
        cydaw::base::Array<cydaw::base::Value> dismissed;
        for (const auto& input : dismissedProposals)
            dismissed.add(cydaw::base::Text(input));
        set(state, "dismissedProfiles", dismissed);
    }
    cydaw::base::Array<cydaw::base::Value> assignments;
    for (const auto& assignment : router.assignments)
        if (!assignment.project)
            assignments.add(assignmentVar(assignment));
    set(state, "assignments", assignments);
    return state;
}

void Controllers::Impl::restoreGlobal(const cydaw::base::Value& state)
{
    if (const auto* graphs = state.getProperty("mathGraphs", {}).getArray())
        for (const auto& entry : *graphs) {
            const auto id = text(entry, "id").toStdString();
            if (id.empty() || mathGraphs.contains(id))
                continue;
            auto& graph = mathGraphs[id];
            graph.name = text(entry, "name", cydaw::base::Text(id)).toStdString();
            if (const auto* nodes = entry.getProperty("nodes", {}).getArray())
                for (const auto& node : *nodes) {
                    if (const auto child = text(node, "graph").toStdString(); !child.empty())
                        graph.nodes.emplace_back(child);
                    else if (const auto modifier = modifierFrom(node))
                        graph.nodes.emplace_back(*modifier);
                }
        }
    if (!state.isObject())
        return;
    const auto numbered = static_cast<int>(number(state, "ports", 1)) < steadyPorts && !cydaw::midi::simulated::active();
    if (const auto* list = state.getProperty("raw", {}).getArray())
        for (const auto& item : *list) {
            const auto id = steadyPort(text(item, "id").toStdString(), numbered);
            const auto kind = text(item, "kind");
            if (id.empty() || rawDevice(id) != nullptr)
                continue;
            raw.push_back(std::make_unique<RawDevice>());
            auto& device = *raw.back();
            device.id = id;
            device.name = text(item, "name", cydaw::base::Text(id));
            device.kind = rawKindNamed(kind);
            if (numbered && (device.kind == RawKind::midiIn || device.kind == RawKind::midiOut))
                device.name = cydaw::midi::steadyPortName(device.name);
            device.enabled = static_cast<bool>(item.getProperty("enabled", true));
            device.notes = static_cast<bool>(item.getProperty("notes", true));
            if (device.kind == RawKind::osc) {
                device.listenPort = static_cast<int>(number(item, "listenPort", 0));
                device.sendHost = text(item, "sendHost", "127.0.0.1");
                device.sendPort = static_cast<int>(number(item, "sendPort", 0));
                // One kept from before this setting was open to the network.
                device.network = static_cast<bool>(item.getProperty("network", true));
                device.cydawAddresses = static_cast<bool>(item.getProperty("cydawAddresses", true));
                applyRaw(device);
            }
        }
    if (const auto* list = state.getProperty("virtual", {}).getArray())
        for (const auto& item : *list)
            if (auto device = deviceFrom(item, numbered); device && router.findDevice(device->id) == nullptr)
                router.devices.push_back(std::move(*device));
    if (const auto* list = state.getProperty("dismissedProfiles", {}).getArray())
        for (const auto& item : *list)
            dismissedProposals.insert(steadyPort(item.toString().toStdString(), numbered));
    if (const auto* list = state.getProperty("assignments", {}).getArray())
        for (const auto& item : *list)
            if (const auto assignment = assignmentFrom(item, false))
                router.assignments.push_back(*assignment);
}

cydaw::base::Value Controllers::Impl::assignmentValue(const control::Assignment& assignment)
{
    return assignmentVar(assignment);
}

std::optional<control::Assignment> Controllers::Impl::assignmentOf(const cydaw::base::Value& value, const bool project)
{
    return assignmentFrom(value, project);
}

cydaw::base::Value Controllers::Impl::deviceVar(const control::VirtualDevice& device)
{
    auto item = object();
    set(item, "id", cydaw::base::Text(device.id));
    set(item, "name", cydaw::base::Text(device.name));
    set(item, "input", cydaw::base::Text(device.input));
    set(item, "output", cydaw::base::Text(device.output));
    if (!device.protocol.empty())
        set(item, "protocol", cydaw::base::Text(device.protocol));
    cydaw::base::Array<cydaw::base::Value> controls;
    for (const auto& control : device.controls) {
        auto entry = object();
        set(entry, "id", cydaw::base::Text(control.id));
        set(entry, "name", cydaw::base::Text(control.name));
        set(entry, "kind", control::controlKindName(control.kind));
        set(entry, "sourceDevice", cydaw::base::Text(control.sourceDevice));
        set(entry, "sourceAddress", cydaw::base::Text(control.sourceAddress));
        set(entry, "feedbackDevice", cydaw::base::Text(control.feedbackDevice));
        set(entry, "feedbackAddress", cydaw::base::Text(control.feedbackAddress));
        set(entry, "chain", chainVar(control.chain));
        if (!control.transfer.graph.empty())
            set(entry, "graph", cydaw::base::Text(control.transfer.graph));
        controls.add(entry);
    }
    set(item, "controls", controls);
    return item;
}

std::optional<control::VirtualDevice> Controllers::Impl::deviceFrom(const cydaw::base::Value& item, const bool numbered)
{
    control::VirtualDevice device;
    device.id = text(item, "id").toStdString();
    if (device.id.empty())
        return std::nullopt;
    device.name = text(item, "name").toStdString();
    device.input = steadyPort(text(item, "input").toStdString(), numbered);
    device.output = steadyPort(text(item, "output").toStdString(), numbered);
    device.protocol = text(item, "protocol").toStdString();
    if (const auto* controls = item.getProperty("controls", {}).getArray())
        for (const auto& entry : *controls) {
            control::VirtualControl control;
            control.id = text(entry, "id").toStdString();
            if (control.id.empty())
                continue;
            control.name = text(entry, "name", cydaw::base::Text(control.id)).toStdString();
            control.kind = control::controlKindNamed(text(entry, "kind").toStdString()).value_or(control::ControlKind::knob);
            control.sourceDevice = steadyPort(text(entry, "sourceDevice").toStdString(), numbered);
            control.sourceAddress = text(entry, "sourceAddress").toStdString();
            control.feedbackDevice = steadyPort(text(entry, "feedbackDevice").toStdString(), numbered);
            control.feedbackAddress = text(entry, "feedbackAddress").toStdString();
            control.chain = chainFrom(entry.getProperty("chain", {}));
            control.transfer.graph = text(entry, "graph").toStdString();
            device.controls.push_back(control);
        }
    // Settings made before a device had its own hardware.
    if (!item.hasProperty("input")) {
        device.input = mostUsed(device, false);
        device.output = mostUsed(device, true);
    }
    return device;
}

cydaw::base::Value Controllers::Impl::projectAssignments() const
{
    cydaw::base::Array<cydaw::base::Value> list;
    for (const auto& assignment : router.assignments)
        if (assignment.project)
            list.add(assignmentVar(assignment));
    return list;
}

void Controllers::Impl::restoreProject(const cydaw::base::Value& assignments)
{
    auto& list = router.assignments;
    list.erase(std::remove_if(list.begin(), list.end(), [](const auto& a) { return a.project; }), list.end());
    if (const auto* saved = assignments.getArray())
        for (const auto& item : *saved)
            if (const auto assignment = assignmentFrom(item, true))
                list.push_back(*assignment);
    refreshGate();
}

void Controllers::Impl::changed(const bool global, const bool project)
{
    if (global)
        globalDirty = true;
    if (project)
        studio.setControllerAssignments(projectAssignments(), false);
    refreshGate();
    host.wake(3);
}

void Controllers::Impl::saveNow()
{
    globalDirty = false;
    if (!keepSettings)
        return;
    studio.settings().setValue("controllers", cydaw::base::Text::fromUTF8(cydaw::base::JSON::toString(globalState(), true).toRawUTF8()));
    studio.settings().saveIfNeeded();
}

// ---- The control port --------------------------------------------------------------------------------

cydaw::base::Value Controllers::Impl::describe() const
{
    auto result = object();
    cydaw::base::Array<cydaw::base::Value> devices;
    for (const auto& device : raw) {
        auto item = object();
        set(item, "id", cydaw::base::Text(device->id));
        set(item, "name", device->name);
        set(item, "kind", rawKindName(device->kind));
        set(item, "family", familyOf(*device));
        set(item, "enabled", device->enabled);
        set(item, "present", device->present);
        set(item, "notes", device->notes);
        if (device->kind == RawKind::osc) {
            set(item, "listenPort", device->listenPort);
            set(item, "network", device->network);
            set(item, "sendHost", device->sendHost);
            set(item, "sendPort", device->sendPort);
            set(item, "listening", device->osc != nullptr && device->osc->listening);
            set(item, "sending", device->osc != nullptr && device->osc->sending);
            set(item, "cydawAddresses", device->cydawAddresses);
        }
        if (device->error.isNotEmpty())
            set(item, "error", device->error);
        devices.add(item);
    }
    set(result, "raw", devices);
    cydaw::base::Array<cydaw::base::Value> virtualDevices;
    for (const auto& device : router.devices) {
        auto item = object();
        set(item, "id", cydaw::base::Text(device.id));
        set(item, "name", cydaw::base::Text(device.name));
        set(item, "input", cydaw::base::Text(device.input));
        set(item, "output", cydaw::base::Text(device.output));
        if (!device.protocol.empty())
            set(item, "protocol", cydaw::base::Text(device.protocol));
        cydaw::base::Array<cydaw::base::Value> controls;
        for (const auto& control : device.controls) {
            auto entry = object();
            set(entry, "id", cydaw::base::Text(control.id));
            set(entry, "name", cydaw::base::Text(control.name));
            set(entry, "kind", control::controlKindName(control.kind));
            set(entry, "source", cydaw::base::Text(control.sourceDevice) + " " + cydaw::base::Text(control.sourceAddress));
            set(entry, "sourceDevice", cydaw::base::Text(control.sourceDevice));
            set(entry, "sourceAddress", cydaw::base::Text(control.sourceAddress));
            set(entry, "feedbackDevice", cydaw::base::Text(control.feedbackDevice));
            set(entry, "feedbackAddress", cydaw::base::Text(control.feedbackAddress));
            set(entry, "chain", chainVar(control.chain));
            set(entry, "value", control::evaluateTransfer(control.transfer.functions, control.value));
            if (!control.transfer.graph.empty())
                set(entry, "graph", cydaw::base::Text(control.transfer.graph));
            controls.add(entry);
        }
        set(item, "controls", controls);
        virtualDevices.add(item);
    }
    set(result, "virtual", virtualDevices);
    cydaw::base::Array<cydaw::base::Value> assignments;
    for (const auto& assignment : router.assignments) {
        auto item = assignmentVar(assignment);
        const auto info = targets.describe(assignment.target);
        set(item, "label", info ? info->label : cydaw::base::Text(assignment.target));
        set(item, "scope", assignment.project ? "project" : "global");
        assignments.add(item);
    }
    set(result, "assignments", assignments);
    set(result, "mathGraphs", mathGraphList());
    cydaw::base::Array<cydaw::base::Value> loaded;
    for (const auto& plugin : plugins) {
        auto item = object();
        set(item, "name", plugin->name);
        set(item, "file", plugin->file.getFullPathName());
        set(item, "started", plugin->started);
        if (plugin->error.isNotEmpty())
            set(item, "error", plugin->error);
        loaded.add(item);
    }
    set(result, "plugins", loaded);
    set(result, "learning", learnMode);
    set(result, "learnTarget", cydaw::base::Text(learnTarget));
    set(result, "learnHardware", cydaw::base::Text(learnHardware));
    set(result, "learnControls", cydaw::base::Text(learnControls));
    set(result, "learnStatus", learnStatus);
    set(result, "tab", tab == 1 ? "hardware" : tab == 2 ? "assignments" : tab == 3 ? "keyboard" : tab == 4 ? "graphs" : "devices");
    set(result, "nativeInputActive", nativeInput && nativeInput->available());
    set(result, "directMidiMessages", static_cast<std::int64_t>(directMidi.sent()));
    if (!surfaces.empty())
        set(result, "surface", surfaceState());
    cydaw::base::Array<cydaw::base::Value> proposed;
    for (const auto& proposal : proposals()) {
        auto item = object();
        set(item, "input", cydaw::base::Text(proposal.input));
        set(item, "profile", cydaw::base::Text(proposal.profile));
        proposed.add(item);
    }
    set(result, "proposals", proposed);
    return result;
}

cydaw::base::Value Controllers::Impl::command(const cydaw::base::Value& request)
{
    const auto action = text(request, "action", "status");
    const auto fail = [](const cydaw::base::Text& message) { return cydaw::base::Value(message); };
    const auto device = text(request, "device").toStdString();
    const auto controlId = text(request, "control").toStdString();
    if (action == "show") {
        // The window on a tab, a device, a rule.
        if (static_cast<bool>(request.getProperty("center", false)))
            centreWindow = true;
        const auto tabName = text(request, "tab");
        if (tabName.isNotEmpty())
            requestedTab = tabName == "hardware" ? 1 : tabName == "assignments" ? 2 : tabName == "keyboard" ? 3 : tabName == "graphs" ? 4 : 0;
        if (router.findDevice(device) != nullptr) {
            selectedDevice = device;
            selectedControl = router.findControl(device, controlId) != nullptr ? controlId : std::string();
            requestedTab = 0;
        }
        return describe();
    }
    if (action == "probe_native") {
        if(!app::key_latency::enabled || !nativeInput || !nativeInput->scheduleProbe(
            int(number(request,"delayMs",100)),int(number(request,"scan",30)),int(number(request,"virtualKey",81))))
            return fail("Native service probe unavailable (opt-in isolated diagnostic only)");
        return describe();
    }
    if (action == "status")
        return describe();
    if (action == "set_math_graph" || action == "simulate_math_graph") {
        const auto id = text(request, "graph").toStdString();
        if (id.empty())
            return fail("a graph needs an identifier");
        if (action == "simulate_math_graph") {
            const auto functions = compileMath(id);
            if (!functions)
                return fail("invalid graph");
            auto result = object();
            set(result, "value", control::evaluateTransfer(*functions, number(request, "value", .5)));
            return result;
        }
        MathGraph graph { text(request, "name", cydaw::base::Text(id)).toStdString(), {} };
        if (const auto* nodes = request.getProperty("nodes", {}).getArray())
            for (const auto& node : *nodes) {
                if (const auto child = text(node, "graph").toStdString(); !child.empty()) {
                    graph.nodes.emplace_back(child);
                } else if (const auto modifier = modifierFrom(node)) {
                    graph.nodes.emplace_back(*modifier);
                } else {
                    return fail("unknown math node");
                }
            }
        const auto previous = mathGraphs.contains(id) ? std::optional<MathGraph>(mathGraphs.at(id)) : std::nullopt;
        mathGraphs[id] = std::move(graph);
        if (!compileMath(id)) {
            if (previous)
                mathGraphs[id] = *previous;
            else
                mathGraphs.erase(id);
            return fail("invalid, circular or too large math graph");
        }
        selectedMathGraph = id;
        changed(true, false);
        return describe();
    }
    if (action == "scan") {
        scanMidi();
        return describe();
    }
    if (action == "add_osc") {
        auto& made = addOsc(text(request, "name", "OSC"), static_cast<int>(number(request, "port", 0)), text(request, "host", "127.0.0.1"),
                            static_cast<int>(number(request, "sendPort", 0)), static_cast<bool>(request.getProperty("network", false)));
        auto result = object();
        set(result, "device", cydaw::base::Text(made.id));
        set(result, "listening", made.osc != nullptr && made.osc->listening);
        set(result, "sending", made.osc != nullptr && made.osc->sending);
        if (made.error.isNotEmpty())
            set(result, "error", made.error);
        return result;
    }
    if (action == "set_raw") {
        auto* found = rawDevice(device);
        if (found == nullptr)
            return fail("no raw device \"" + cydaw::base::Text(device) + "\"");
        if (request.hasProperty("enabled"))
            found->enabled = static_cast<bool>(request.getProperty("enabled", true));
        if (request.hasProperty("notes"))
            found->notes = static_cast<bool>(request.getProperty("notes", true));
        if (request.hasProperty("name"))
            found->name = text(request, "name");
        if (found->kind == RawKind::osc) {
            found->listenPort = static_cast<int>(number(request, "port", found->listenPort));
            found->sendHost = text(request, "host", found->sendHost);
            found->sendPort = static_cast<int>(number(request, "sendPort", found->sendPort));
            if (request.hasProperty("network"))
                found->network = static_cast<bool>(request.getProperty("network", false));
            if (request.hasProperty("cydawAddresses"))
                found->cydawAddresses = static_cast<bool>(request.getProperty("cydawAddresses", true));
        }
        applyRaw(*found);
        changed(true, false);
        return describe();
    }
    if (action == "remove_raw") {
        removeRaw(device);
        return describe();
    }
    if (action == "inject") {
        if (rawDevice(device) == nullptr)
            return fail("no raw device \"" + cydaw::base::Text(device) + "\"");
        const control::RawMessage message{text(request,"address").toStdString(),number(request,"value",0.0)};
        directMidi.receive(device,message);
        process({ Incoming::Kind::message, device, message });
        return describe();
    }
    if (action == "add_virtual") {
        const auto input = text(request, "input").toStdString();
        const auto output = text(request, "output").toStdString();
        if (!input.empty() && (rawDevice(input) == nullptr || !isInput(rawDevice(input)->kind)))
            return fail("no raw input \"" + cydaw::base::Text(input) + "\"");
        if (!output.empty() && (rawDevice(output) == nullptr || !isOutput(rawDevice(output)->kind)))
            return fail("no raw output \"" + cydaw::base::Text(output) + "\"");
        auto result = object();
        set(result, "device", cydaw::base::Text(addVirtualDevice(text(request, "name"), input, output)));
        return result;
    }
    if (action == "set_virtual") {
        auto* found = router.findDevice(device);
        if (found == nullptr)
            return fail("no virtual device \"" + cydaw::base::Text(device) + "\"");
        if (request.hasProperty("input")) {
            const auto input = text(request, "input").toStdString();
            if (!input.empty() && (rawDevice(input) == nullptr || !isInput(rawDevice(input)->kind)))
                return fail("no raw input \"" + cydaw::base::Text(input) + "\"");
            setDeviceInput(*found, input);
        }
        if (request.hasProperty("output")) {
            const auto output = text(request, "output").toStdString();
            if (!output.empty() && (rawDevice(output) == nullptr || !isOutput(rawDevice(output)->kind)))
                return fail("no raw output \"" + cydaw::base::Text(output) + "\"");
            setDeviceOutput(*found, output);
        }
        if (request.hasProperty("protocol")) {
            const auto protocol = text(request, "protocol").toStdString();
            if (!protocol.empty() && !isSurfaceProtocol(protocol))
                return fail("protocol is mackie, mackie-xt or nothing");
            setProtocol(*found, protocol);
        }
        if (request.hasProperty("name") && text(request, "name").isNotEmpty())
            found->name = text(request, "name").toStdString();
        changed(true, false);
        return describe();
    }
    if (action == "duplicate_virtual") {
        const auto made = duplicateVirtualDevice(device);
        if (made.empty())
            return fail("no virtual device \"" + cydaw::base::Text(device) + "\"");
        auto result = object();
        set(result, "device", cydaw::base::Text(made));
        return result;
    }
    if (action == "learn_hardware" || action == "learn_controls") {
        const auto on = static_cast<bool>(request.getProperty("on", true));
        const auto* found = router.findDevice(device);
        if (on && found == nullptr)
            return fail("no virtual device \"" + cydaw::base::Text(device) + "\"");
        if (on && action == "learn_controls" && found->input.empty())
            return fail("the device has no input yet: learn_hardware or set_virtual first");
        stopLearning();
        if (on)
            (action == "learn_hardware" ? learnHardware : learnControls) = device;
        return describe();
    }
    if (action == "remove_virtual") {
        removeVirtualDevice(device);
        return describe();
    }
    if (action == "add_control" || action == "set_control") {
        const auto graph = text(request, "graph").toStdString();
        if (request.hasProperty("graph") && !compileMath(graph))
            return fail("unknown or invalid math graph");
        std::string id = controlId;
        if (action == "add_control") {
            const auto kind = control::controlKindNamed(text(request, "kind", "knob").toStdString());
            if (!kind)
                return fail("kind is knob, fader, encoder, button, toggle, pad or axis");
            id = addControl(device, text(request, "name"), *kind, text(request, "sourceDevice").toStdString(),
                            text(request, "sourceAddress").toStdString());
            if (id.empty())
                return fail("no virtual device \"" + cydaw::base::Text(device) + "\"");
        }
        auto* control = router.findControl(device, id);
        if (control == nullptr)
            return fail("no control \"" + cydaw::base::Text(id) + "\" on \"" + cydaw::base::Text(device) + "\"");
        if (request.hasProperty("name"))
            control->name = text(request, "name").toStdString();
        if (action == "set_control" && request.hasProperty("sourceDevice"))
            control->sourceDevice = text(request, "sourceDevice").toStdString();
        if (action == "set_control" && request.hasProperty("sourceAddress"))
            control->sourceAddress = text(request, "sourceAddress").toStdString();
        if (request.hasProperty("feedbackDevice"))
            control->feedbackDevice = text(request, "feedbackDevice").toStdString();
        if (request.hasProperty("feedbackAddress"))
            control->feedbackAddress = text(request, "feedbackAddress").toStdString();
        if (request.hasProperty("chain"))
            control->chain = chainFrom(request.getProperty("chain", {}));
        if (request.hasProperty("graph"))
            control->transfer.graph = graph;
        changed(true, false);
        auto result = object();
        set(result, "device", cydaw::base::Text(device));
        set(result, "control", cydaw::base::Text(id));
        return result;
    }
    if (action == "remove_control") {
        removeControl(device, controlId);
        return describe();
    }
    if (action == "assign") {
        const auto target = text(request, "target").toStdString();
        const auto graph = text(request, "graph").toStdString();
        if (!compileMath(graph))
            return fail("unknown or invalid math graph");
        if (router.findControl(device, controlId) == nullptr)
            return fail("no control \"" + cydaw::base::Text(controlId) + "\" on \"" + cydaw::base::Text(device) + "\"");
        if (!targets.describe(target))
            return fail("no target \"" + cydaw::base::Text(target) + "\"; targets lists them");
        assign(device, controlId, target, static_cast<bool>(request.getProperty("replace", false)));
        auto& assignment = router.assignments.back();
        assignment.minimum = std::clamp(number(request, "minimum", 0.0), 0.0, 1.0);
        assignment.maximum = std::clamp(number(request, "maximum", 1.0), 0.0, 1.0);
        assignment.takeover = static_cast<bool>(request.getProperty("takeover", false));
        assignment.caught = !assignment.takeover;
        assignment.transfer.graph = graph;
        changed(!assignment.project, assignment.project);
        return describe();
    }
    if (action == "unassign") {
        const auto target = text(request, "target").toStdString();
        for (std::size_t index = router.assignments.size(); index-- > 0;)
            if (router.assignments[index].target == target)
                unassign(index);
        return describe();
    }
    if (action == "learn") {
        learnMode = static_cast<bool>(request.getProperty("on", true));
        ui::setLearnMode(learnMode);
        learnTarget = text(request, "target").toStdString();
        if (!learnTarget.empty() && !targets.describe(learnTarget))
            return fail("no target \"" + cydaw::base::Text(learnTarget) + "\"");
        learnTargetLabel = learnTarget.empty() ? cydaw::base::Text() : targets.describe(learnTarget)->label;
        if (!learnMode)
            learnTarget.clear();
        return describe();
    }
    if (action == "targets") {
        const auto filter = text(request, "filter");
        cydaw::base::Array<cydaw::base::Value> list;
        for (const auto& key : targets.list()) {
            const auto info = targets.describe(key);
            if (!info || (filter.isNotEmpty() && !cydaw::base::Text(key).containsIgnoreCase(filter) && !info->label.containsIgnoreCase(filter)))
                continue;
            auto item = object();
            set(item, "target", cydaw::base::Text(key));
            set(item, "label", info->label);
            set(item, "scope", info->project ? "project" : "global");
            if (const auto value = targets.value(key))
                set(item, "value", *value);
            list.add(item);
        }
        auto result = object();
        set(result, "targets", list);
        return result;
    }
    if (action == "value" || action == "apply") {
        const auto target = text(request, "target").toStdString();
        if (!targets.describe(target))
            return fail("no target \"" + cydaw::base::Text(target) + "\"");
        if (action == "apply") {
            const auto value = number(request, "value", 0.0);
            (void) targets.apply(target, value, value >= 0.5, false, false);
        }
        auto result = object();
        set(result, "target", cydaw::base::Text(target));
        if (const auto value = targets.value(target))
            set(result, "value", *value);
        return result;
    }
    if (action == "feedback") {
        feedback(true);
        return describe();
    }
    if (action == "monitor") {
        const auto count = static_cast<int>(number(request, "count", 50));
        cydaw::base::Array<cydaw::base::Value> list;
        const auto from = monitor.size() > static_cast<std::size_t>(std::max(0, count)) ? monitor.size() - static_cast<std::size_t>(count) : 0;
        for (auto index = from; index < monitor.size(); ++index) {
            const auto& seen = monitor[index];
            auto item = object();
            set(item, "out", seen.out);
            set(item, "device", cydaw::base::Text(seen.device));
            set(item, "address", cydaw::base::Text(seen.message.address));
            set(item, "value", seen.message.value);
            list.add(item);
        }
        auto result = object();
        set(result, "messages", list);
        return result;
    }
    if (auto more = commandMore(action, request))
        return std::move(*more);
    return fail("action is status, scan, set_math_graph, simulate_math_graph, add_osc, set_raw, remove_raw, inject, add_virtual, set_virtual, duplicate_virtual, "
                "remove_virtual, learn_hardware, learn_controls, add_control, set_control, remove_control, assign, unassign, learn, "
                "targets, value, apply, feedback, monitor, profiles, apply_profile, save_profile, import_profile, remove_profile, "
                "dismiss_profile, export_virtual, import_virtual or surface");
}

// ---- The public face ---------------------------------------------------------------------------------

Controllers::Controllers(Studio& studio, UiState& state, ImGuiHost& host, const bool keepSettings, ComputerKeyboard* keyboard)
    : impl_(std::make_unique<Impl>(studio, state, host, keepSettings, keyboard))
{
}

Controllers::~Controllers() = default;

bool Controllers::setMidiInputEnabled(const cydaw::base::Text& identifier, const bool enabled)
{
    impl_->scanMidi();
    for (auto& device : impl_->raw)
        if (device->kind == Impl::RawKind::midiIn && device->identifier == identifier) {
            device->enabled = enabled;
            impl_->applyRaw(*device);
            impl_->changed(true, false);
            return true;
        }
    return false;
}

void Controllers::draw(bool& visible)
{
    impl_->draw(visible);
}

void Controllers::drawButton(bool& visible)
{
    impl_->drawButton(visible);
}

void Controllers::drawLearnOverlay()
{
    impl_->drawOverlay();
}

void Controllers::pollKeys()
{
    impl_->pollKeys();
}

void Controllers::setLearning(const bool on)
{
    impl_->learnMode = on;
    ui::setLearnMode(on);
    if (!on) {
        impl_->learnTarget.clear();
        impl_->learnSource.reset();
        impl_->pickTarget.reset();
    }
}

bool Controllers::learning() const
{
    return impl_->learnMode;
}

cydaw::base::Value Controllers::command(const cydaw::base::Value& request)
{
    return impl_->command(request);
}

} // namespace cydaw::v2
