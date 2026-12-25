#include <cydaw/control/Mackie.h>

#include <algorithm>
#include <cmath>

namespace cydaw::control {
namespace {

using Button = MackieSurface::Button;

double unit(const double value) noexcept
{
    return std::isfinite(value) ? std::clamp(value, 0.0, 1.0) : 0.0;
}

// The buttons that are not a strip's, and their notes.
struct Named {
    Button button;
    std::uint8_t note;
};
constexpr std::array buttons {
    Named { Button::assignTrack, 0x28 }, Named { Button::assignSend, 0x29 }, Named { Button::assignPan, 0x2a },
    Named { Button::assignPlugin, 0x2b }, Named { Button::assignEq, 0x2c }, Named { Button::assignInstrument, 0x2d },
    Named { Button::bankLeft, 0x2e }, Named { Button::bankRight, 0x2f }, Named { Button::channelLeft, 0x30 },
    Named { Button::channelRight, 0x31 }, Named { Button::flip, 0x32 }, Named { Button::function1, 0x36 },
    Named { Button::function2, 0x37 }, Named { Button::function3, 0x38 }, Named { Button::function4, 0x39 },
    Named { Button::function5, 0x3a }, Named { Button::function6, 0x3b }, Named { Button::function7, 0x3c },
    Named { Button::function8, 0x3d }, Named { Button::save, 0x50 }, Named { Button::undo, 0x51 },
    Named { Button::cancel, 0x52 }, Named { Button::enter, 0x53 }, Named { Button::marker, 0x54 },
    Named { Button::cycle, 0x56 }, Named { Button::click, 0x59 }, Named { Button::rewind, 0x5b },
    Named { Button::forward, 0x5c }, Named { Button::stop, 0x5d }, Named { Button::play, 0x5e },
    Named { Button::record, 0x5f }, Named { Button::up, 0x60 }, Named { Button::down, 0x61 },
    Named { Button::left, 0x62 }, Named { Button::right, 0x63 }, Named { Button::zoom, 0x64 },
    Named { Button::scrub, 0x65 },
};
constexpr std::uint8_t touchNote = 0x68;
// A digit's shape is a letter's code, 0x40 taken off from '@' on.
int digitOf(const char letter) noexcept
{
    const auto code = static_cast<unsigned char>(letter);
    return code >= 0x40 && code < 0x60 ? code - 0x40 : code >= 0x20 && code < 0x40 ? code : 0x20;
}

} // namespace

std::uint8_t MackieSurface::noteOf(const Button button, const int strip) noexcept
{
    const auto at = static_cast<std::uint8_t>(std::clamp(strip, 0, faders - 1));
    switch (button) {
    case Button::arm: return at;
    case Button::solo: return static_cast<std::uint8_t>(0x08 + at);
    case Button::mute: return static_cast<std::uint8_t>(0x10 + at);
    case Button::select: return static_cast<std::uint8_t>(0x18 + at);
    case Button::turn: return static_cast<std::uint8_t>(0x20 + at);
    case Button::touch: return static_cast<std::uint8_t>(touchNote + at);
    default: break;
    }
    for (const auto& named : buttons)
        if (named.button == button)
            return named.note;
    return 0x7f;
}

std::optional<MackieSurface::Event> MackieSurface::read(const std::span<const std::uint8_t> message) noexcept
{
    if (message.size() < 3)
        return std::nullopt;
    const auto type = message[0] & 0xf0;
    const auto channel = message[0] & 0x0f;
    Event event;
    if (type == 0xe0 && channel < faders) {
        event.kind = Event::Kind::fader;
        event.strip = channel;
        event.value = static_cast<double>((message[1] & 0x7f) | ((message[2] & 0x7f) << 7)) / 16'383.0;
        return event;
    }
    if (type == 0xb0 && channel == 0) {
        const auto steps = (message[2] & 0x40) != 0 ? -(message[2] & 0x3f) : message[2] & 0x3f;
        event.value = steps;
        if (message[1] >= 0x10 && message[1] < 0x10 + strips) {
            event.kind = Event::Kind::turned;
            event.strip = message[1] - 0x10;
            return event;
        }
        if (message[1] == 0x3c) {
            event.kind = Event::Kind::jog;
            return event;
        }
        return std::nullopt;
    }
    if ((type != 0x90 && type != 0x80) || channel != 0)
        return std::nullopt;
    const auto note = message[1] & 0x7f;
    event.value = type == 0x90 && message[2] >= 0x40 ? 1.0 : 0.0;
    if (note < 0x28) {
        constexpr std::array rows { Button::arm, Button::solo, Button::mute, Button::select, Button::turn };
        event.button = rows[static_cast<std::size_t>(note / strips)];
        event.strip = note % strips;
        return event;
    }
    if (note >= touchNote && note < touchNote + faders) {
        event.button = Button::touch;
        event.strip = note - touchNote;
        return event;
    }
    for (const auto& named : buttons)
        if (named.note == note) {
            event.button = named.button;
            return event;
        }
    event.button = Button::other;
    event.strip = note;
    return event;
}

std::uint8_t MackieSurface::ringLights(const Ring ring, const double value) noexcept
{
    if (ring == Ring::off)
        return 0;
    // Eleven lights, numbered from 1; the spread ones six.
    const auto place = static_cast<int>(std::lround(unit(value) * (ring == Ring::spread ? 5.0 : 10.0))) + 1;
    const auto mode = ring == Ring::centred ? 1 : ring == Ring::filled ? 2 : ring == Ring::spread ? 3 : 0;
    // The small light under it: the middle.
    const auto middle = ring == Ring::centred && std::abs(unit(value) - 0.5) < 0.005 ? 0x40 : 0;
    return static_cast<std::uint8_t>(middle | (mode << 4) | place);
}

std::string MackieSurface::displayText(const std::string_view utf8, const std::size_t length)
{
    std::string out;
    for (std::size_t index = 0; index < utf8.size() && out.size() < length; ++index) {
        const auto byte = static_cast<unsigned char>(utf8[index]);
        if (byte >= 0x20 && byte < 0x7f) {
            out += static_cast<char>(byte);
            continue;
        }
        if (byte < 0xc0)
            continue;
        // The accents of the Latin letters go, the letters stay.
        static constexpr std::string_view upper = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPs";
        static constexpr std::string_view lower = "aaaaaaaceeeeiiiidnooooo/ouuuuypy";
        if (byte == 0xc3 && index + 1 < utf8.size()) {
            const auto next = static_cast<unsigned char>(utf8[index + 1]);
            if (next >= 0x80 && next < 0xc0)
                out += next < 0xa0 ? upper[next - 0x80u] : lower[next - 0xa0u];
            continue;
        }
        if (byte == 0xc2)
            continue;
        out += '-';
    }
    out.resize(length, ' ');
    return out;
}

void MackieSurface::forget() noexcept
{
    known_ = false;
    touched_.fill(false);
}

void MackieSurface::touched(const int fader, const bool down) noexcept
{
    if (fader < 0 || fader >= faders)
        return;
    touched_[static_cast<std::size_t>(fader)] = down;
    // Let go: the motor takes it where it belongs, wherever the hand left it.
    if (!down)
        fader_[static_cast<std::size_t>(fader)] = -1;
}

void MackieSurface::light(const std::uint8_t note, const bool on, const Sink& sink)
{
    const auto wanted = on ? 0x7f : 0;
    auto& shown = lights_[note & 0x7fu];
    if (shown == wanted)
        return;
    shown = wanted;
    sink({ 0x90, note, static_cast<std::uint8_t>(wanted) });
}

void MackieSurface::show(const View& view, const Sink& sink)
{
    if (!known_) {
        known_ = true;
        fader_.fill(-1);
        ring_.fill(-1);
        level_.fill(-1);
        lights_.fill(-1);
        digits_.fill(-1);
        text_.clear();
    }
    const auto main = unit_ == mainUnit;
    for (int index = 0; index < (main ? faders : strips); ++index) {
        const auto at = static_cast<std::size_t>(index);
        const auto wanted = static_cast<int>(std::lround(unit(index < strips ? view.strip[at].fader : view.master) * 16'383.0));
        if (touched_[at] || std::abs(wanted - fader_[at]) < (fader_[at] < 0 ? 0 : 8))
            continue;
        fader_[at] = wanted;
        sink({ static_cast<std::uint8_t>(0xe0 | index), static_cast<std::uint8_t>(wanted & 0x7f), static_cast<std::uint8_t>(wanted >> 7) });
    }
    std::string text(static_cast<std::size_t>(strips * lettersPerStrip * 2), ' ');
    for (int index = 0; index < strips; ++index) {
        const auto at = static_cast<std::size_t>(index);
        const auto& strip = view.strip[at];
        const auto ring = static_cast<int>(ringLights(strip.ring, strip.turned));
        if (ring != ring_[at]) {
            ring_[at] = ring;
            sink({ 0xb0, static_cast<std::uint8_t>(0x30 + index), static_cast<std::uint8_t>(ring) });
        }
        light(noteOf(Button::arm, index), strip.arm, sink);
        light(noteOf(Button::solo, index), strip.solo, sink);
        light(noteOf(Button::mute, index), strip.mute, sink);
        light(noteOf(Button::select, index), strip.select, sink);
        // The last letter stays empty, between two strips.
        const auto place = at * lettersPerStrip;
        text.replace(place, lettersPerStrip - 1, displayText(strip.top, lettersPerStrip - 1));
        text.replace(place + strips * lettersPerStrip, lettersPerStrip - 1, displayText(strip.bottom, lettersPerStrip - 1));
        if (!view.meters)
            continue;
        // The surface lets its lights fall by itself: a level is said again as
        // long as there is one.
        const auto level = strip.level > 1.0 ? 14 : static_cast<int>(std::lround(unit(strip.level) * 12.0));
        if (level > 0 || level != level_[at]) {
            if (level_[at] == 14 && level < 14)
                sink({ 0xd0, static_cast<std::uint8_t>((index << 4) | 15) });
            sink({ 0xd0, static_cast<std::uint8_t>((index << 4) | level) });
        }
        level_[at] = level;
    }
    if (text != text_) {
        // The part that differs, in one message.
        const auto same = text_.size() == text.size();
        const auto from = same ? static_cast<std::size_t>(std::ranges::mismatch(text, text_).in1 - text.begin()) : 0;
        auto to = text.size();
        while (same && to > from && text[to - 1] == text_[to - 1])
            --to;
        std::vector<std::uint8_t> message { 0xf0, 0x00, 0x00, 0x66, unit_, 0x12, static_cast<std::uint8_t>(from) };
        for (auto index = from; index < to; ++index)
            message.push_back(static_cast<std::uint8_t>(text[index]) & 0x7f);
        message.push_back(0xf7);
        text_ = text;
        sink(std::move(message));
    }
    if (!main)
        return;
    light(noteOf(Button::play), view.playing, sink);
    light(noteOf(Button::stop), view.stopped, sink);
    light(noteOf(Button::record), view.recording, sink);
    light(noteOf(Button::cycle), view.looping, sink);
    for (const auto assign : { Button::assignTrack, Button::assignSend, Button::assignPan, Button::assignPlugin, Button::assignEq,
                               Button::assignInstrument })
        light(noteOf(assign), view.assign == assign, sink);
    // The time, its last digit first; a dot is a digit's own light.
    std::vector<int> digits;
    for (const auto letter : view.time) {
        if (letter == '.' && !digits.empty())
            digits.back() |= 0x40;
        else
            digits.push_back(digitOf(letter));
    }
    digits.resize(digits_.size(), 0x20);
    for (std::size_t index = 0; index < digits_.size(); ++index)
        if (digits[index] != digits_[index]) {
            digits_[index] = digits[index];
            sink({ 0xb0, static_cast<std::uint8_t>(0x49 - index), static_cast<std::uint8_t>(digits[index]) });
        }
}

} // namespace cydaw::control
