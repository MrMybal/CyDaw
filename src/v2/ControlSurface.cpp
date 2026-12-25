#include "ControlSurface.h"

#include "Studio.h"
#include "UiState.h"
#include "Widgets.h"

#include <algorithm>
#include <cmath>

namespace cydaw::v2 {
namespace {

using Mackie = control::MackieSurface;
using Button = Mackie::Button;

// A V-Pot's step, and a finer one while SCRUB is on.
constexpr double turnStep = 1.0 / 96.0;

cydaw::base::Text decibels(const double gainDb)
{
    return gainDb <= -59.9 ? cydaw::base::Text("-inf") : cydaw::base::Text(gainDb, 1);
}

cydaw::base::Text panText(const double pan)
{
    const auto side = static_cast<int>(std::lround(std::abs(pan) * 100.0));
    return side == 0 ? cydaw::base::Text("C") : (pan < 0.0 ? cydaw::base::Text("L") : cydaw::base::Text("R")) + cydaw::base::Text(side);
}

// Six letters for a setting's value.
cydaw::base::Text shortNumber(const double value)
{
    const auto size = std::abs(value);
    return size >= 10'000.0 ? cydaw::base::Text(value / 1'000.0, 1) + "k"
           : size >= 100.0  ? cydaw::base::Text(static_cast<int>(std::lround(value)))
           : size >= 10.0   ? cydaw::base::Text(value, 1)
                            : cydaw::base::Text(value, 2);
}

} // namespace

ControlSurfaces::ControlSurfaces(Studio& studio, UiState& state, ControlTargets& targets) : studio_(studio), ui_(state), targets_(targets) {}

void ControlSurfaces::configure(const std::vector<control::VirtualDevice>& devices)
{
    std::vector<Surface> next;
    auto first = 0;
    for (const auto& device : devices) {
        if (!isSurfaceProtocol(device.protocol))
            continue;
        const auto extender = device.protocol == "mackie-xt";
        const auto known = std::find_if(surfaces_.begin(), surfaces_.end(), [&](const auto& surface) {
            return surface.device == device.id && surface.output == device.output && surface.extender == extender;
        });
        Surface surface;
        if (known != surfaces_.end())
            surface = *known;
        else
            surface.mackie = Mackie(extender ? Mackie::extender : Mackie::mainUnit);
        surface.device = device.id;
        surface.input = device.input;
        surface.output = device.output;
        surface.extender = extender;
        surface.first = first;
        first += Mackie::strips;
        next.push_back(std::move(surface));
    }
    surfaces_ = std::move(next);
}

bool ControlSurfaces::hears(const std::string_view input) const noexcept
{
    return !input.empty() && std::any_of(surfaces_.begin(), surfaces_.end(), [&](const auto& surface) { return surface.input == input; });
}

void ControlSurfaces::forget(const std::string_view output)
{
    for (auto& surface : surfaces_)
        if (surface.output == output)
            surface.mackie.forget();
}

int ControlSurfaces::stripCount() const noexcept
{
    return static_cast<int>(surfaces_.size()) * Mackie::strips;
}

std::vector<TrackRef> ControlSurfaces::row() const
{
    return studio_.tracks();
}

std::optional<TrackRef> ControlSurfaces::trackAt(const int strip) const
{
    const auto tracks = row();
    const auto index = state_.bank + strip;
    return index >= 0 && index < static_cast<int>(tracks.size()) ? std::optional(tracks[static_cast<std::size_t>(index)]) : std::nullopt;
}

std::vector<ControlSurfaces::Turned> ControlSurfaces::settings() const
{
    std::vector<Turned> out;
    if (!ui_.selectedTrack || (!ui_.selectedTrack->master && !studio_.isValid(*ui_.selectedTrack)))
        return out;
    const auto track = *ui_.selectedTrack;
    const auto* slot = studio_.graphFor(track);
    if (slot == nullptr)
        return out;
    const auto key = track.master ? std::uint64_t {} : studio_.routingKey(track);
    for (const auto& node : slot->graph().editorNodes()) {
        if (node.boundary)
            continue;
        for (const auto& parameter : node.parameters) {
            if (!parameter.showInDevice || parameter.maximum == parameter.minimum)
                continue;
            Turned turned;
            turned.target = control_targets::forParameter(key, parameter.binding);
            turned.label = parameter.label;
            turned.value = shortNumber(parameter.value);
            const auto low = parameter.minimum, high = parameter.maximum;
            const auto logarithmic = low > 0.0 && high > low && studio_.parameterIsLogarithmic(track, parameter.binding);
            const auto placeOf = [&](const double value) {
                return logarithmic ? std::log(std::max(low, value) / low) / std::log(high / low) : (value - low) / (high - low);
            };
            turned.place = placeOf(parameter.value);
            turned.usual = placeOf(parameter.defaultValue);
            turned.centred = low < 0.0 && high > 0.0;
            out.push_back(std::move(turned));
        }
    }
    return out;
}

std::optional<ControlSurfaces::Turned> ControlSurfaces::turnedBy(const int strip, const std::vector<Turned>& settings) const
{
    if (state_.turns == Turns::devices) {
        const auto index = state_.page * std::max(Mackie::strips, stripCount()) + strip;
        return index < static_cast<int>(settings.size()) ? std::optional(settings[static_cast<std::size_t>(index)]) : std::nullopt;
    }
    const auto track = trackAt(strip);
    if (!track)
        return std::nullopt;
    const auto pan = static_cast<double>(studio_.trackMix(*track).pan);
    Turned turned;
    turned.target = control_targets::forTrack(studio_.routingKey(*track), "pan");
    turned.label = ui::Ls("Pan", "Pan");
    turned.value = panText(pan);
    turned.place = (pan + 1.0) * 0.5;
    turned.centred = true;
    return turned;
}

std::vector<ControlSurfaces::StripText> ControlSurfaces::strips(const std::string_view device) const
{
    std::vector<StripText> out;
    const auto surface = std::find_if(surfaces_.begin(), surfaces_.end(), [&](const auto& item) { return item.device == device; });
    if (surface == surfaces_.end())
        return out;
    const auto all = state_.turns == Turns::devices ? settings() : std::vector<Turned> {};
    for (int strip = 0; strip < Mackie::strips; ++strip) {
        StripText text;
        if (const auto track = trackAt(surface->first + strip)) {
            text.track = studio_.trackName(*track);
            text.fader = targets_.value(control_targets::forTrack(studio_.routingKey(*track), "volume")).value_or(0.0);
        }
        if (const auto turned = turnedBy(surface->first + strip, all)) {
            text.turned = turned->label;
            text.value = turned->value;
            text.place = turned->place;
        }
        out.push_back(std::move(text));
    }
    return out;
}

// ---- What the surfaces say -------------------------------------------------------------------------

void ControlSurfaces::move(const int by)
{
    const auto most = std::max(0, static_cast<int>(row().size()) - 1);
    const auto next = state_.bank + by;
    if (next >= 0 && next <= most)
        state_.bank = next;
    else if (next < 0)
        state_.bank = 0;
}

void ControlSurfaces::turnPage(const int by)
{
    const auto size = std::max(Mackie::strips, stripCount());
    state_.pages = std::max(1, (static_cast<int>(settings().size()) + size - 1) / size);
    state_.page = std::clamp(state_.page + by, 0, state_.pages - 1);
}

void ControlSurfaces::jog(const double steps)
{
    auto& engine = studio_.engine();
    const auto beat = engine.beatAtTime(engine.position());
    // A beat a step, a sixteenth while SCRUB is on.
    const auto step = scrubbing_ ? 0.25 : 1.0;
    const auto from = steps > 0.0 ? std::floor(beat / step + 1.0e-6) * step : std::ceil(beat / step - 1.0e-6) * step;
    engine.setPosition(engine.timeAtBeat(std::max(0.0, from + steps * step)));
}

void ControlSurfaces::press(const Button button, const int strip)
{
    const auto order = [&](const std::string& target) { (void) targets_.apply(target, 1.0, true, false, true); };
    const auto trackOrder = [&](const char* what) {
        if (const auto track = trackAt(strip))
            order(control_targets::forTrack(studio_.routingKey(*track), what));
    };
    switch (button) {
    case Button::arm: trackOrder("arm"); break;
    case Button::solo: trackOrder("solo"); break;
    case Button::mute: trackOrder("mute"); break;
    case Button::select:
        if (const auto track = trackAt(strip)) {
            ui_.selectTrack(*track);
            state_.page = 0;
        }
        break;
    case Button::turn:
        // A V-Pot pushed: the middle, or the setting's own default.
        if (const auto turned = turnedBy(strip, state_.turns == Turns::devices ? settings() : std::vector<Turned> {}))
            (void) targets_.apply(turned->target, std::clamp(turned->usual, 0.0, 1.0), false, false, false);
        break;
    case Button::assignPan:
    case Button::assignTrack: state_.turns = Turns::pan; break;
    case Button::assignPlugin:
    case Button::assignEq:
    case Button::assignInstrument:
        if (state_.turns != Turns::devices)
            state_.page = 0;
        state_.turns = Turns::devices;
        turnPage(0);
        break;
    case Button::bankLeft: move(-std::max(Mackie::strips, stripCount())); break;
    case Button::bankRight: move(std::max(Mackie::strips, stripCount())); break;
    case Button::channelLeft: move(-1); break;
    case Button::channelRight: move(1); break;
    case Button::flip: state_.flipped = !state_.flipped; break;
    case Button::left:
        if (state_.turns == Turns::devices)
            turnPage(-1);
        else
            move(-std::max(Mackie::strips, stripCount()));
        break;
    case Button::right:
        if (state_.turns == Turns::devices)
            turnPage(1);
        else
            move(std::max(Mackie::strips, stripCount()));
        break;
    case Button::up:
    case Button::down: {
        const auto tracks = row();
        auto index = -1;
        for (std::size_t at = 0; at < tracks.size(); ++at)
            if (ui_.selectedTrack && tracks[at] == *ui_.selectedTrack)
                index = static_cast<int>(at);
        index = std::clamp(index + (button == Button::down ? 1 : -1), 0, static_cast<int>(tracks.size()) - 1);
        if (index >= 0 && index < static_cast<int>(tracks.size())) {
            ui_.selectTrack(tracks[static_cast<std::size_t>(index)]);
            state_.page = 0;
        }
        break;
    }
    case Button::play:
        if (!studio_.engine().isPlaying())
            studio_.play();
        break;
    case Button::stop:
        if (studio_.isRecording())
            (void) studio_.stopRecording(true);
        studio_.stop();
        break;
    case Button::record: order(control_targets::forTransport("record")); break;
    case Button::cycle: order(control_targets::forTransport("loop")); break;
    case Button::rewind:
    case Button::forward: {
        auto& engine = studio_.engine();
        const auto& map = engine.tempoMap();
        const auto beat = engine.beatAtTime(engine.position());
        const auto bar = map.measureAt(beat);
        // The bar's start, then the one before; the next one's.
        const auto to = button == Button::forward                         ? bar.end
                        : beat - bar.start > 0.5 || bar.start <= 0.0 ? bar.start
                                                                     : map.measureAt(bar.start - 1.0e-6).start;
        engine.setPosition(engine.timeAtBeat(to));
        break;
    }
    case Button::scrub: scrubbing_ = !scrubbing_; break;
    default: break;
    }
}

bool ControlSurfaces::receive(const std::string_view input, const control::RawMessage& message)
{
    const auto bytes = control::toMidi(message);
    if (bytes.empty())
        return false;
    const auto event = Mackie::read(bytes);
    if (!event)
        return false;
    for (auto& surface : surfaces_) {
        if (surface.input != input)
            continue;
        const auto strip = event->strip >= 0 ? surface.first + event->strip : -1;
        switch (event->kind) {
        case Mackie::Event::Kind::fader: {
            auto target = event->strip == Mackie::strips ? control_targets::forMaster("volume") : std::string();
            if (target.empty()) {
                if (state_.flipped) {
                    if (const auto turned = turnedBy(strip, state_.turns == Turns::devices ? settings() : std::vector<Turned> {}))
                        target = turned->target;
                } else if (const auto track = trackAt(strip)) {
                    target = control_targets::forTrack(studio_.routingKey(*track), "volume");
                }
            }
            surface.asked[static_cast<std::size_t>(event->strip)] = event->value;
            if (!target.empty())
                (void) targets_.apply(target, event->value, false, false, false);
            return true;
        }
        case Mackie::Event::Kind::turned: {
            std::string target;
            auto place = 0.0;
            if (state_.flipped) {
                if (const auto track = trackAt(strip))
                    target = control_targets::forTrack(studio_.routingKey(*track), "volume");
                place = target.empty() ? 0.0 : targets_.value(target).value_or(0.0);
            } else if (const auto turned = turnedBy(strip, state_.turns == Turns::devices ? settings() : std::vector<Turned> {})) {
                target = turned->target;
                place = targets_.value(target).value_or(turned->place);
            }
            if (!target.empty())
                (void) targets_.apply(target, std::clamp(place + event->value * turnStep * (scrubbing_ ? 0.25 : 1.0), 0.0, 1.0), false, false, false);
            return true;
        }
        case Mackie::Event::Kind::jog: jog(event->value); return true;
        case Mackie::Event::Kind::button:
            if (event->button == Button::touch) {
                surface.mackie.touched(event->strip, event->down());
                return true;
            }
            if (event->button == Button::other)
                return false;
            if (event->down())
                press(event->button, strip);
            return true;
        }
    }
    return false;
}

// ---- What they show ----------------------------------------------------------------------------------

void ControlSurfaces::show(const Send& send)
{
    if (surfaces_.empty())
        return;
    // Tracks went: the banks stay on the row.
    state_.bank = std::clamp(state_.bank, 0, std::max(0, static_cast<int>(row().size()) - 1));
    const auto all = state_.turns == Turns::devices ? settings() : std::vector<Turned> {};
    if (state_.turns == Turns::devices)
        turnPage(0);
    auto& engine = studio_.engine();
    const auto measure = studio_.playheadBar();
    const auto beat = engine.beatAtTime(engine.position());
    const auto inBar = std::max(0.0, beat - measure.start);
    const auto part = inBar - std::floor(inBar);
    char time[32];
    std::snprintf(time, sizeof time, "%3d.%02d.%02d.%03d", std::clamp(measure.number, 0, 999), static_cast<int>(inBar) + 1,
                  static_cast<int>(part * 4.0) + 1, std::clamp(static_cast<int>(std::fmod(part, 0.25) * 960.0), 0, 239));
    for (auto& surface : surfaces_) {
        if (surface.output.empty())
            continue;
        Mackie::View view;
        for (int strip = 0; strip < Mackie::strips; ++strip) {
            auto& shown = view.strip[static_cast<std::size_t>(strip)];
            const auto track = trackAt(surface.first + strip);
            const auto turned = turnedBy(surface.first + strip, all);
            auto volume = 0.0;
            if (track) {
                const auto mix = studio_.trackMix(*track);
                volume = targets_.value(control_targets::forTrack(studio_.routingKey(*track), "volume")).value_or(0.0);
                shown.arm = mix.armed;
                shown.solo = mix.solo;
                shown.mute = mix.muted;
                shown.select = ui_.selectedTrack && *ui_.selectedTrack == *track;
                const auto meter = studio_.trackMeter(*track);
                const auto peak = static_cast<double>(std::max(meter.peak[0], meter.peak[1]));
                shown.level = peak >= 1.0 ? 1.01 : std::clamp((20.0 * std::log10(std::max(peak, 1.0e-5)) + 60.0) / 60.0, 0.0, 1.0);
                shown.top = studio_.trackName(*track).toStdString();
                shown.bottom = (state_.flipped ? decibels(static_cast<double>(mix.gainDb)) : cydaw::base::Text()).toStdString();
            }
            const auto place = turned ? std::clamp(turned->place, 0.0, 1.0) : 0.0;
            if (state_.turns == Turns::devices) {
                shown.top = turned ? turned->label.toStdString() : std::string();
                shown.bottom = turned ? turned->value.toStdString() : std::string();
            } else if (turned && !state_.flipped) {
                shown.bottom = turned->value.toStdString();
            }
            shown.fader = state_.flipped ? place : volume;
            shown.turned = state_.flipped ? volume : place;
            shown.ring = !turned && !track ? Mackie::Ring::off
                         : !state_.flipped && turned && turned->centred ? Mackie::Ring::centred
                         : !state_.flipped && !turned                   ? Mackie::Ring::off
                                                                        : Mackie::Ring::filled;
        }
        view.master = targets_.value(control_targets::forMaster("volume")).value_or(0.0);
        view.playing = engine.isPlaying();
        view.stopped = !view.playing;
        view.recording = studio_.isRecording();
        view.looping = studio_.loopEnabled();
        view.assign = state_.turns == Turns::devices ? Button::assignPlugin : Button::assignPan;
        view.time = time;
        surface.mackie.show(view, [&](std::vector<std::uint8_t> bytes) { send(surface.output, bytes); });
    }
}

} // namespace cydaw::v2
