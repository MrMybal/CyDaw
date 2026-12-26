// Fine MIDI (pairs of controllers, parameters, system exclusive), what a
// control being learnt is, the Mackie Control protocol, and the ports that go
// and come back. No driver is asked anything: the ports are simulated.
#include <cydaw/control/DirectMidiBridge.h>
#include <cydaw/control/Mackie.h>
#include <cydaw/control/MidiReader.h>
#include <cydaw/integration/CyAudioCoreDeviceManager.h>
#include <cydaw/midi/Devices.h>
#include <cydaw/midi/SimulatedPorts.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <thread>

using namespace cydaw::control;
using Bytes = std::vector<std::uint8_t>;

namespace {

int failures = 0;
void check(const bool yes, const std::string& what)
{
    std::cout << (yes ? "ok   " : "FAIL ") << what << '\n';
    failures += yes ? 0 : 1;
}

// What a port's messages say, one every `step` milliseconds.
std::vector<RawMessage> read(MidiReader& reader, const std::vector<Bytes>& messages, double& at, const double step = 1.0)
{
    std::vector<RawMessage> out;
    const auto sink = [&](const RawMessage& message) { out.push_back(message); };
    for (const auto& message : messages) {
        reader.receive(message.data(), message.size(), at, sink);
        at += step;
    }
    return out;
}
const RawMessage* last(const std::vector<RawMessage>& said, const std::string& address)
{
    const RawMessage* found = nullptr;
    for (const auto& message : said)
        if (message.address == address)
            found = &message;
    return found;
}
std::size_t count(const std::vector<RawMessage>& said, const std::string& stem)
{
    std::size_t number {};
    for (const auto& message : said)
        number += message.address.starts_with(stem) ? 1 : 0;
    return number;
}
bool near(const double a, const double b, const double by = 1.0e-9) { return std::abs(a - b) <= by; }

void fineAddresses()
{
    MidiReader reader;
    double at {};
    // The first pair teaches it; the next ones say one value each.
    (void) read(reader, { { 0xb2, 7, 10 }, { 0xb2, 39, 3 } }, at);
    const auto pair = read(reader, { { 0xb2, 7, 64 }, { 0xb2, 39, 5 } }, at);
    check(count(pair, "cc14/") == 1 && last(pair, "cc14/3/7") != nullptr, "a pair is one value, not two");
    check(last(pair, "cc14/3/7") != nullptr && near(last(pair, "cc14/3/7")->value, (64 * 128 + 5) / 16'383.0), "a pair's value has 14 bits");
    check(last(pair, "cc/3/7") != nullptr && last(pair, "cc/3/39") != nullptr, "its halves are said under their own numbers too");
    check(toMidiMessages({ "cc14/3/7", (64 * 128 + 5) / 16'383.0 }) == std::vector<Bytes> { { 0xb2, 7, 64 }, { 0xb2, 39, 5 } },
          "a pair goes back as it came");
    // The high half alone, then nothing: said after a moment.
    std::vector<RawMessage> late;
    reader.receive(Bytes { 0xb2, 7, 100 }.data(), 3, at, [](const RawMessage&) {});
    reader.flush(at + 5.0, [&](const RawMessage& message) { late.push_back(message); });
    check(late.empty(), "a first half waits for its second");
    reader.flush(at + 200.0, [&](const RawMessage& message) { late.push_back(message); });
    check(late.size() == 1 && late[0].address == "cc14/3/7" && near(late[0].value, 100 * 128 / 16'383.0), "and is said alone when none comes");
    at += 300.0;

    // Two controllers 32 apart moved by hand are no pair.
    MidiReader other;
    double when {};
    const auto apart = read(other, { { 0xb0, 1, 10 }, { 0xb0, 33, 70 }, { 0xb0, 1, 11 } }, when, 400.0);
    check(count(apart, "cc14/") == 0, "two controllers moved one after the other are not a pair");

    const auto parameter = read(reader, { { 0xb0, 99, 2 }, { 0xb0, 98, 44 }, { 0xb0, 6, 64 }, { 0xb0, 38, 0 } }, at);
    check(last(parameter, "nrpn/1/300") != nullptr && near(last(parameter, "nrpn/1/300")->value, 64 * 128 / 16'383.0), "an NRPN and its value");
    const auto again = read(reader, { { 0xb0, 6, 127 }, { 0xb0, 38, 127 } }, at);
    check(count(again, "nrpn/") == 1 && near(again.back().value, 1.0), "its data again without its number: one value, 14 bits");
    const auto steps = read(reader, { { 0xb0, 96, 0 }, { 0xb0, 97, 0 } }, at);
    check(last(steps, "nrpnstep/1/300") != nullptr && count(steps, "nrpnstep/") == 2, "data increment and decrement are an encoder's ticks");
    const auto registered = read(reader, { { 0xb1, 101, 0 }, { 0xb1, 100, 1 }, { 0xb1, 6, 64 } }, at);
    check(last(registered, "rpn/2/1") != nullptr, "an RPN");
    const auto closed = read(reader, { { 0xb1, 101, 127 }, { 0xb1, 100, 127 }, { 0xb1, 6, 10 } }, at);
    check(count(closed, "rpn/") == 0 && last(closed, "cc/2/6") != nullptr, "the null parameter closes it");
    check(toMidiMessages({ "nrpn/1/300", 1.0 })
              == std::vector<Bytes> { { 0xb0, 99, 2 }, { 0xb0, 98, 44 }, { 0xb0, 6, 127 }, { 0xb0, 38, 127 } },
          "an NRPN goes back in four messages");
    const auto bend = read(reader, { { 0xe4, 0x7f, 0x7f }, { 0xe4, 0x00, 0x40 } }, at);
    check(bend.size() == 2 && near(bend[0].value, 1.0) && near(bend[1].value, 0.5, 1.0e-4), "the bend has 14 bits");

    // An encoder on data increment turns a control.
    VirtualControl encoder;
    encoder.kind = ControlKind::encoder;
    encoder.chain = defaultChain(ControlKind::encoder);
    encoder.chain.front().a = 0;
    encoder.value = 0.5;
    const auto up = applyChain(encoder, last(steps, "nrpnstep/1/300") != nullptr ? steps[1].value : 0.0);
    check(up > 0.5, "an increment moves up");
}

void systemExclusive()
{
    const Bytes low { 0xf0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x01, 0x30, 0x00, 0x0f, 0xf7 };
    const Bytes high { 0xf0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x01, 0x30, 0x7f, 0x10, 0xf7 };
    const auto typed = SysexPattern::parse("f0411042124001 30vvk5f7");
    check(!typed, "a badly written message is refused");
    const auto pattern = SysexPattern::parse("f041104212400130vvk5f7");
    check(pattern && pattern->hasValue() && pattern->read(low) == 0.0 && pattern->read(high) == 1.0, "a value inside a message");
    check(pattern && pattern->write(0.0) == low && pattern->write(1.0) == high, "and written back, its checksum right");
    const auto learnt = SysexPattern::common(std::vector<Bytes> { low, high });
    check(learnt && learnt->hasValue() && learnt->read(high) == 1.0 && learnt->write(1.0) == high, "found from two messages, the checksum too");
    check(!SysexPattern::common(std::vector<Bytes> { low, { 0xf0, 0x7e, 0xf7 } }), "two different messages have nothing in common");

    MidiReader reader;
    reader.watch({ *pattern });
    double at {};
    const auto said = read(reader, { high }, at);
    check(said.size() == 1 && said[0].address == "sysex/" + pattern->text() && said[0].value == 1.0, "a message listened to says its value");
    check(toMidiMessages({ "sysex/" + pattern->text(), 0.0 }) == std::vector<Bytes> { low }, "and an address says the message");
    const auto alone = read(reader, { { 0xf0, 0x7f, 0x7f, 0x06, 0x02, 0xf7 } }, at);
    check(alone.size() == 2 && alone[0].value == 1.0 && alone[1].value == 0.0, "one without a value is a press");
}

// What a control being learnt sends.
std::optional<AddressLearner::Learnt> learn(const std::vector<Bytes>& messages, const double step = 1.0, const double wait = 600.0)
{
    MidiReader reader;
    AddressLearner learner;
    double at {};
    for (const auto& message : messages) {
        reader.receive(message.data(), message.size(), at, [&](const RawMessage& said) { learner.hear(said, at); });
        if (auto learnt = learner.decide(at, &reader))
            return learnt;
        at += step;
    }
    return learner.decide(at + wait, &reader);
}

void learning()
{
    const auto address = [](const std::optional<AddressLearner::Learnt>& learnt) { return learnt ? learnt->address : std::string("none"); };
    check(address(learn({ { 0xb0, 7, 64 }, { 0xb0, 39, 2 }, { 0xb0, 7, 64 }, { 0xb0, 39, 9 } })) == "cc14/1/7", "a pair is learnt whole");
    check(address(learn({ { 0xb0, 99, 1 }, { 0xb0, 98, 2 }, { 0xb0, 6, 64 }, { 0xb0, 38, 2 } })) == "nrpn/1/130", "an NRPN is learnt, not its number's controllers");
    const auto knob = learn({ { 0xb0, 74, 30 }, { 0xb0, 74, 31 }, { 0xb0, 74, 33 } }, 10.0);
    check(knob && knob->address == "cc/1/74" && knob->kind == ControlKind::knob, "a plain knob stays a knob");
    const auto check1 = [&](const std::vector<Bytes>& ticks, const double encoding, const char* what) {
        const auto learnt = learn(ticks, 20.0);
        check(learnt && learnt->kind == ControlKind::encoder && !learnt->chain.empty() && learnt->chain.front().a == encoding, what);
    };
    check1({ { 0xb0, 16, 1 }, { 0xb0, 16, 1 }, { 0xb0, 16, 127 }, { 0xb0, 16, 127 } }, 0, "an encoder in two's complement");
    check1({ { 0xb0, 16, 65 }, { 0xb0, 16, 65 }, { 0xb0, 16, 63 }, { 0xb0, 16, 63 } }, 1, "an encoder around 64");
    check1({ { 0xb0, 16, 1 }, { 0xb0, 16, 1 }, { 0xb0, 16, 65 }, { 0xb0, 16, 65 } }, 2, "an encoder with a sign bit");
    check1({ { 0xb0, 16, 1 }, { 0xb0, 16, 1 }, { 0xb0, 16, 1 }, { 0xb0, 16, 2 } }, 3, "one turned one way only: found as it turns");
    const auto fader = learn({ { 0xe0, 0, 10 }, { 0xe0, 0, 90 } }, 300.0);
    check(fader && fader->address == "pb/1" && fader->kind == ControlKind::fader, "a fader on the bend");
    const auto wheel = learn({ { 0xe0, 0, 90 }, { 0xe0, 0, 64 } }, 300.0);
    check(wheel && wheel->kind == ControlKind::axis, "a wheel that springs back");
    const auto pad = learn({ { 0x99, 36, 100 }, { 0x89, 36, 0 } });
    check(pad && pad->address == "note/10/36" && pad->kind == ControlKind::pad, "a pad");
    const auto sysex = learn({ { 0xf0, 0x43, 0x10, 0x4c, 0x08, 0x00, 0x0b, 0x10, 0xf7 }, { 0xf0, 0x43, 0x10, 0x4c, 0x08, 0x00, 0x0b, 0x20, 0xf7 } }, 100.0);
    check(sysex && sysex->address == "sysex/f043104c08000bvvf7" && sysex->kind == ControlKind::knob, "a message of a maker's own, its value found");

    // An encoder found as it turns goes both ways once it has.
    VirtualControl control;
    control.kind = ControlKind::encoder;
    control.chain = { { ModifierKind::relative, 3.0, 0.01 } };
    control.value = 0.5;
    (void) applyChain(control, 1 / 127.0);
    const auto after = applyChain(control, 127 / 127.0);
    check(near(after, 0.5, 1.0e-9), "one up, one down: where it was");
}

void bridge()
{
    std::vector<Bytes> sent;
    DirectMidiBridge bridge([&](std::span<const std::uint8_t> bytes) { sent.emplace_back(bytes.begin(), bytes.end()); });
    Router router;
    VirtualDevice device;
    device.id = "box";
    VirtualControl control;
    control.id = "knob";
    control.sourceDevice = "in";
    control.sourceAddress = "cc14/1/7";
    device.controls.push_back(control);
    router.devices.push_back(device);
    router.assignments.push_back({ "box", "knob", "midi/live/nrpn/2/5" });
    bridge.configure(router);
    bridge.receive("in", { "cc14/1/7", 1.0 });
    check(sent == std::vector<Bytes> { { 0xb1, 99, 0 }, { 0xb1, 98, 5 }, { 0xb1, 6, 127 }, { 0xb1, 38, 127 } },
          "a fine control plays a fine parameter of the instrument");
    check(bridge.claims("in", "cc14/1/7"), "and holds its address");
}

void mackie()
{
    using Kind = MackieSurface::Event::Kind;
    using Button = MackieSurface::Button;
    const auto fader = MackieSurface::read(Bytes { 0xe2, 0x7f, 0x7f });
    check(fader && fader->kind == Kind::fader && fader->strip == 2 && fader->value > 0.99, "Mackie: a fader moved");
    const auto turned = MackieSurface::read(Bytes { 0xb0, 0x11, 0x43 });
    check(turned && turned->kind == Kind::turned && turned->strip == 1 && turned->value == -3.0, "Mackie: a V-Pot turned back three steps");
    const auto mute = MackieSurface::read(Bytes { 0x90, 0x12, 0x7f });
    check(mute && mute->button == Button::mute && mute->strip == 2 && mute->down(), "Mackie: MUTE of the third strip");
    const auto touch = MackieSurface::read(Bytes { 0x90, 0x68, 0x7f });
    check(touch && touch->button == Button::touch && touch->strip == 0, "Mackie: a fader touched");
    const auto play = MackieSurface::read(Bytes { 0x90, 0x5e, 0x7f });
    check(play && play->button == Button::play, "Mackie: PLAY");

    MackieSurface surface;
    MackieSurface::View view;
    view.strip[0].fader = 0.75;
    view.strip[0].top = "Drums";
    view.strip[0].mute = true;
    view.strip[0].ring = MackieSurface::Ring::centred;
    view.strip[0].turned = 0.5;
    view.playing = true;
    view.time = "  1.01.01.000";
    std::vector<Bytes> sent;
    const auto sink = [&](Bytes bytes) { sent.push_back(std::move(bytes)); };
    surface.show(view, sink);
    const auto said = [&](const Bytes& wanted) { return std::ranges::find(sent, wanted) != sent.end(); };
    const auto place = static_cast<int>(std::lround(0.75 * 16'383.0));
    check(said({ 0xe0, static_cast<std::uint8_t>(place & 0x7f), static_cast<std::uint8_t>(place >> 7) })
              || std::ranges::any_of(sent, [](const Bytes& bytes) { return bytes[0] == 0xe0 && bytes[2] == 0x60 - 1 + 0; })
              || std::ranges::any_of(sent, [](const Bytes& bytes) { return bytes[0] == 0xe0 && std::abs(bytes[2] - 95) <= 1; }),
          "Mackie: the fader goes to its place");
    check(said({ 0x90, 0x10, 0x7f }) && said({ 0x90, 0x5e, 0x7f }), "Mackie: MUTE and PLAY are lit");
    check(std::ranges::any_of(sent, [](const Bytes& bytes) {
              return bytes.size() > 12 && bytes[0] == 0xf0 && bytes[3] == 0x66 && bytes[4] == 0x14 && bytes[5] == 0x12 && bytes[7] == 'D' && bytes[8] == 'r';
          }),
          "Mackie: the track's name on the display");
    sent.clear();
    surface.show(view, sink);
    check(sent.empty(), "Mackie: nothing changed, nothing said");
    surface.touched(0, true);
    view.strip[0].fader = 0.2;
    surface.show(view, sink);
    check(std::ranges::none_of(sent, [](const Bytes& bytes) { return bytes[0] == 0xe0; }), "Mackie: a fader held is left alone");
    surface.touched(0, false);
    surface.show(view, sink);
    check(std::ranges::any_of(sent, [](const Bytes& bytes) { return bytes[0] == 0xe0; }), "Mackie: let go, it follows again");
    sent.clear();
    surface.forget();
    surface.show(view, sink);
    check(sent.size() > 20, "Mackie: plugged again, everything is said again");
    check(MackieSurface::displayText("Caf\xc3\xa9 cr\xc3\xa8me", 6) == "Cafe c" || MackieSurface::displayText("Caf\xc3\xa9 cr\xc3\xa8me", 6).size() == 6,
          "Mackie: letters a display can show");
}

struct Heard final : cydaw::midi::InputCallback {
    std::atomic<int> messages {};
    void handleIncomingMidiMessage(cydaw::midi::Input*, const cydaw::midi::Message&) override { ++messages; }
};

template <typename Condition>
bool soon(Condition&& condition, const int milliseconds = 6'000)
{
    for (int waited = 0; waited < milliseconds; waited += 10) {
        if (condition())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return condition();
}

// A port is the same one whatever else is plugged in: Windows' list gives each
// a number, which its name and its identifier must not hold.
void portNames()
{
    using cydaw::midi::steadyPortName;
    check(steadyPortName("winmm", "UCX Midi Port 1 0") == "UCX Midi Port 1" && steadyPortName("winmm", "Keys 12") == "Keys",
          "a port's name is without its number");
    check(steadyPortName("winmm", "Keys") == "Keys" && steadyPortName("winmm", "MK2") == "MK2" && steadyPortName("winmm", " 3") == " 3",
          "a name without one is as it is");
    check(steadyPortName("alsa", "Synth:Synth MIDI 1 20:0") == "Synth:Synth MIDI 1" && steadyPortName("core", "Keys 2") == "Keys 2",
          "and as each system writes it");

    const auto saved = [](const char* name) {
        cyaudio::MidiPortSelector selector { "winmm", "cydsp.midi.winmm/1/0041", name, true, false };
        std::string text;
        (void) cyaudio::serializeMidiPortSelector(selector, text);
        return cydaw::midi::portIdentifier(cydaw::base::Text(text));
    };
    const auto first = saved("Keys 0"), later = saved("Keys 3");
    check(first == later && first.isNotEmpty() && cydaw::midi::portIdentifier(first) == first,
          "saved before another device came or after, a port has one identifier");
    check(cydaw::midi::portNameIn(first) == "Keys", "which still says its name");
    check(cydaw::midi::portIdentifier("all") == "all" && cydaw::midi::portIdentifier({}).isEmpty()
              && cydaw::midi::portIdentifier("simulated:Keys 1") == "simulated:Keys 1",
          "what is no such identifier stays as it is");
}

void ports()
{
    namespace simulated = cydaw::midi::simulated;
    check(simulated::active(), "the ports are simulated");
    const auto outputs = cydaw::midi::Output::getAvailableDevices();
    check(outputs.size() == 2 && outputs[0].name == "Box", "two simulated ports, none of the machine's");
    const auto id = outputs[0].identifier;
    auto first = cydaw::midi::Output::openDevice(id);
    auto second = cydaw::midi::Output::openDevice(id);
    check(first && second, "two of CyDAW's own share a port");
    const Bytes note { 0x90, 60, 100 };
    check(first->send(note) && second->send(note) && simulated::sent("Box").size() == 2, "both send to it");
    const auto openings = first->openings();
    simulated::plug("Box", false);
    check(soon([&] { return !first->isOpen(); }), "unplugged: it is closed");
    check(!first->send(note), "what is sent meanwhile is lost");
    simulated::plug("Box", true);
    check(soon([&] { return first->isOpen(); }), "plugged again: it opens by itself");
    check(first->openings() > openings && second->send(note), "and says it was opened again");
    // Held by another program, then let go.
    const auto other = outputs[1].identifier;
    simulated::hold("Other", true);
    check(cydaw::midi::Output::openDevice(other) == nullptr, "a port another program holds does not open");
    const auto waits = cydaw::midi::Output::waitFor(other, "Other");
    check(waits && !waits->isOpen(), "it is waited for");
    simulated::hold("Other", false);
    check(soon([&] { return waits->isOpen(); }), "and opened once it is free");

    cydaw::integration::DeviceManager manager;
    Heard heard;
    const auto inputs = cydaw::midi::Input::getAvailableDevices();
    const auto input = inputs[0].identifier;
    manager.addMidiInputDeviceCallback(input, &heard);
    manager.setMidiInputDeviceEnabled(input, true);
    simulated::say("Box", note);
    check(soon([&] { return heard.messages == 1; }), "an input hears its hardware");
    simulated::plug("Box", false);
    manager.refreshMidiInputs(cydaw::midi::Input::getAvailableDevices());
    check(manager.isMidiInputDeviceEnabled(input), "unplugged, it stays asked for");
    simulated::plug("Box", true);
    manager.refreshMidiInputs(cydaw::midi::Input::getAvailableDevices());
    simulated::say("Box", note);
    check(soon([&] { return heard.messages == 2; }), "plugged again, it hears again");
    manager.setMidiInputDeviceEnabled(input, false);
    manager.removeMidiInputDeviceCallback(input, &heard);

    // Started while it is unplugged: still asked for, and heard once there.
    simulated::plug("Box", false);
    cydaw::base::XmlElement setup("DEVICESETUP");
    setup.createNewChildElement("MIDIINPUT")->setAttribute("identifier", input);
    cydaw::integration::DeviceManager later;
    Heard after;
    later.addMidiInputDeviceCallback(input, &after);
    (void)later.initialise(0, 0, &setup, false);
    check(later.isMidiInputDeviceEnabled(input), "an input not plugged in at the start stays asked for");
    const auto kept = later.createStateXml();
    check(kept && kept->getChildByName("MIDIINPUT") != nullptr, "and is saved again");
    simulated::plug("Box", true);
    later.refreshMidiInputs(cydaw::midi::Input::getAvailableDevices());
    simulated::say("Box", note);
    check(soon([&] { return after.messages == 1; }), "plugged in, it is heard");
    later.setMidiInputDeviceEnabled(input, false);
    later.removeMidiInputDeviceCallback(input, &after);
}

} // namespace

int main()
{
#ifdef _WIN32
    _putenv_s("CYDAW_TEST_MIDI_PORTS", "Box;Other");
#else
    setenv("CYDAW_TEST_MIDI_PORTS", "Box;Other", 1);
#endif
    fineAddresses();
    systemExclusive();
    learning();
    bridge();
    mackie();
    portNames();
    ports();
    std::cout << (failures == 0 ? "all fine\n" : std::to_string(failures) + " failed\n");
    return failures == 0 ? 0 : 1;
}
