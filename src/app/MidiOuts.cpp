#include "MidiOuts.h"

#include <cydaw/control/MidiReader.h>
#include <cydaw/midi/LiveInput.h>

#include <algorithm>
#include <cmath>

namespace cydaw::app {

namespace {
constexpr auto pulsesPerBeat = 24;
constexpr auto pulsesPerSixteenth = pulsesPerBeat / 4;
// A program takes some synths a moment, and what comes meanwhile is lost.
constexpr std::uint64_t afterProgramNanoseconds = 60'000'000;
// What a five-pin cable carries (3125 bytes a second), a margin kept for the
// notes: the knobs that move take the rest, each at its latest value.
constexpr auto knobBytesPerSecond = 2'000.0;
constexpr auto knobBurst = 96.0;

bool isNoteOn(const TrackMidiOut::Event& event) noexcept
{
    return event.size == 3 && (event.bytes[0] & 0xf0) == 0x90 && event.bytes[2] > 0;
}
bool isNoteOff(const TrackMidiOut::Event& event) noexcept
{
    return event.size == 3 && ((event.bytes[0] & 0xf0) == 0x80 || ((event.bytes[0] & 0xf0) == 0x90 && event.bytes[2] == 0));
}
} // namespace

// ---- The song's clock ---------------------------------------------------------------------------

void SongMidiClock::beginBlock(const int frames, const double rate) noexcept
{
    const auto* const anchor = midi::AudioClockScope::current();
    const auto now = static_cast<double>(anchor != nullptr ? anchor->monotonicNanoseconds : midi::monotonicNanoseconds());
    const auto first = anchor != nullptr ? anchor->firstFrame : expectedFrame_;
    const auto frame = 1.0e9 / std::max(1.0, rate);
    // Where the card's own pace puts it, drawn slowly to when the callbacks
    // come; far from it, the card stopped or changed: from there again.
    const auto predicted = steady_ + static_cast<double>(static_cast<std::int64_t>(first - expectedFrame_)) * frame;
    const auto error = now - predicted;
    steady_ = rate != rate_ || steady_ <= 0.0 || std::abs(error) > 30.0e6 ? now : predicted + error * 0.03;
    rate_ = rate;
    published_.store(static_cast<std::uint64_t>(std::max(0.0, steady_)), std::memory_order_release);
    steady_ += frames * frame;
    expectedFrame_ = first + static_cast<std::uint64_t>(std::max(0, frames));
}

void SongMidiClock::say(const std::initializer_list<std::uint8_t> bytes, const double frame, const double rate) noexcept
{
    Event event;
    event.size = static_cast<std::uint8_t>(std::min(bytes.size(), event.bytes.size()));
    std::copy_n(bytes.begin(), event.size, event.bytes.begin());
    event.at = blockTime() + static_cast<std::uint64_t>(std::max(0.0, frame) * 1.0e9 / std::max(1.0, rate));
    (void) ring.tryPush(event);
}

// The pulses of a stretch of the song: from `beat` to `end`, over `frames`
// frames starting at `from`.
void SongMidiClock::pulses(const double beat, const double end, const double from, const double frames, const double rate) noexcept
{
    if (!(end > beat))
        return;
    for (auto pulse = std::max(lastPulse_ + 1, static_cast<std::int64_t>(std::ceil(beat * pulsesPerBeat - 1.0e-6)));
         static_cast<double>(pulse) / pulsesPerBeat < end - 1.0e-9; ++pulse) {
        const auto at = from + std::max(0.0, static_cast<double>(pulse) / pulsesPerBeat - beat) / (end - beat) * frames;
        if (startPulse_ >= 0 && pulse >= startPulse_) {
            const auto sixteenth = std::min<std::int64_t>(startPulse_ / pulsesPerSixteenth, 16'383);
            if (sixteenth == 0) {
                say({ 0xfa }, at, rate);
            } else {
                say({ 0xf2, static_cast<std::uint8_t>(sixteenth & 127), static_cast<std::uint8_t>(sixteenth >> 7) }, at, rate);
                say({ 0xfb }, at, rate);
            }
            startPulse_ = -1;
        }
        say({ 0xf8 }, at, rate);
        lastPulse_ = pulse;
    }
}

void SongMidiClock::startAt(const double beat) noexcept
{
    startPulse_ = static_cast<std::int64_t>(std::ceil(std::max(0.0, beat) * 4.0 - 1.0e-6)) * pulsesPerSixteenth;
    lastPulse_ = static_cast<std::int64_t>(std::ceil(std::max(0.0, beat) * pulsesPerBeat - 1.0e-6)) - 1;
}

void SongMidiClock::block(const audio::BlockTimeline& timeline, const int frames, const double rate, const engine::TempoMap* const map) noexcept
{
    const auto on = on_.load(std::memory_order_acquire) && map != nullptr && frames > 0;
    if (!on) {
        if (std::exchange(sending_, false) && std::exchange(running_, false))
            say({ 0xfc }, 0.0, rate);
        return;
    }
    if (!std::exchange(sending_, true)) {
        // On again: the last pulse it said is from another time, none would
        // go until the song is past it.
        lastPulse_ = -1;
        startPulse_ = -1;
        idleBeat_ = 0.0;
    }
    if (!timeline.moving()) {
        if (std::exchange(running_, false)) {
            say({ 0xfc }, 0.0, rate);
            idleBeat_ = 0.0;
            lastPulse_ = -1;
            startPulse_ = -1;
        }
        // The pulses go on while the song waits: arpeggios and echoes keep
        // its tempo.
        const auto end = idleBeat_ + frames / rate * map->atBeat(map->beatAt(timeline.start)).bpm / 60.0;
        pulses(idleBeat_, end, 0.0, frames, rate);
        idleBeat_ = end;
        if (idleBeat_ > 4'096.0) {
            idleBeat_ -= 4'096.0;
            lastPulse_ -= static_cast<std::int64_t>(4'096) * pulsesPerBeat;
        }
        return;
    }
    if (!running_) {
        startAt(map->beatAt(timeline.start));
        running_ = true;
    } else if (std::abs(timeline.start - expected_) > 3.0 / rate) {
        // The song went elsewhere.
        say({ 0xfc }, 0.0, rate);
        startAt(map->beatAt(timeline.start));
    }
    const auto first = std::min(frames, timeline.wrapAt);
    const auto until = timeline.start + first * timeline.step;
    pulses(map->beatAt(timeline.start), map->beatAt(until), 0.0, first, rate);
    expected_ = until;
    if (first < frames) {
        // Back at the loop's start: the pulses go on, one after the other, as
        // no synth is told where a song that plays goes.
        lastPulse_ = static_cast<std::int64_t>(std::ceil(map->beatAt(timeline.wrapTo) * pulsesPerBeat - 1.0e-6)) - 1;
        if (startPulse_ >= 0)
            startAt(map->beatAt(timeline.wrapTo));
        expected_ = timeline.wrapTo + (frames - first) * timeline.step;
        pulses(map->beatAt(timeline.wrapTo), map->beatAt(expected_), first, frames - first, rate);
    }
}

// ---- The ports ----------------------------------------------------------------------------------

MidiOuts::MidiOuts(std::atomic<std::uint32_t>& sent, SongMidiClock& clock) : base::Thread("CyDAW MIDI out"), sent_(sent), clock_(clock)
{
    // What is due leaves on time however busy the machine is.
    startThread(Priority::highest);
}

MidiOuts::~MidiOuts()
{
    stopThread(-1);
    clock_.setOn(false);
    const base::ScopedLock hold(lock_);
    for (auto& out : outs_) {
        out->route.queue->on.store(false, std::memory_order_release);
        silence(*out);
    }
    for (auto& port : clocked_)
        if (port.transport)
            send(*port.device, std::array<std::uint8_t, 1> { 0xfc });
}

void MidiOuts::setDelay(const double seconds) noexcept
{
    delay_.store(static_cast<std::uint64_t>(std::clamp(seconds, 0.0, 10.0) * 1.0e9), std::memory_order_relaxed);
}

void MidiOuts::setRoutes(std::vector<Route> routes)
{
    const base::ScopedLock hold(lock_);
    std::vector<std::unique_ptr<Out>> outs;
    for (auto& route : routes) {
        midi::Output* device {};
        if (route.port.isNotEmpty()) {
            auto& open = devices_[route.port];
            if (open == nullptr)
                open = midi::Output::waitFor(route.port);
            device = open.get();
        }
        const auto before = std::find_if(outs_.begin(), outs_.end(),
                                         [&route](const auto& out) { return out != nullptr && out->route.queue == route.queue; });
        auto out = before != outs_.end() ? std::move(*before) : std::make_unique<Out>();
        const auto& was = out->route.synth;
        const auto& now = route.synth;
        const auto moved = out->device != device || was.has_value() != now.has_value() || (now && was->channel != now->channel);
        if (moved)
            silence(*out);
        out->device = device;
        if (now) {
            // Another synth, another program: said from the start.
            const auto program = moved || was->bankHigh != now->bankHigh || was->bankLow != now->bankLow || was->program != now->program
                                 || was->programChannel != now->programChannel;
            if (moved || was->knobs != now->knobs) {
                out->known.reset();
                out->waiting.reset();
                for (auto& said : out->last)
                    said.clear();
            }
            for (std::size_t knob = 0; knob < now->values.size(); ++knob)
                if (!out->known[knob] || program)
                    out->value[knob] = now->values[knob];
            if (program) {
                for (auto& said : out->last)
                    said.clear();
                out->recall = true;
            }
        }
        if (moved && device != nullptr)
            out->openings = device->openings();
        out->route = std::move(route);
        out->route.queue->on.store(device != nullptr, std::memory_order_release);
        outs.push_back(std::move(out));
    }
    for (auto& gone : outs_)
        if (gone != nullptr) {
            gone->route.queue->on.store(false, std::memory_order_release);
            silence(*gone);
        }
    outs_ = std::move(outs);
    // The ports that follow the song.
    std::vector<Clocked> clocked;
    for (const auto& out : outs_) {
        const auto& synth = out->route.synth;
        if (!synth || !synth->clock || out->device == nullptr)
            continue;
        const auto same = std::find_if(clocked.begin(), clocked.end(), [&out](const auto& port) { return port.device == out->device; });
        if (same != clocked.end()) {
            same->transport = same->transport || synth->transport;
            same->atOnce = same->atOnce || synth->returnBus != 0;
        } else {
            clocked.push_back({ out->device, synth->transport, synth->returnBus != 0, pulseCount_ });
        }
    }
    for (auto& port : clocked)
        if (const auto known = std::find_if(clocked_.begin(), clocked_.end(), [&port](const auto& other) { return other.device == port.device; });
            known != clocked_.end())
            port.said = known->said;
    for (const auto& port : clocked_)
        if (port.transport && std::none_of(clocked.begin(), clocked.end(), [&port](const auto& other) { return other.device == port.device; }))
            send(*port.device, std::array<std::uint8_t, 1> { 0xfc });
    clocked_ = std::move(clocked);
    clock_.setOn(!clocked_.empty());
    // The ports no track sends to any more are closed.
    for (auto it = devices_.begin(); it != devices_.end();)
        if (std::none_of(outs_.begin(), outs_.end(), [&it](const auto& out) { return out->device == it->second.get(); }))
            it = devices_.erase(it);
        else
            ++it;
}

void MidiOuts::recall(const TrackMidiOut* const queue)
{
    const base::ScopedLock hold(lock_);
    for (auto& out : outs_)
        if (out->route.queue.get() == queue)
            out->recall = true;
}

bool MidiOuts::isOpen(const base::Text& port) const
{
    const base::ScopedLock hold(lock_);
    const auto found = devices_.find(port);
    return found != devices_.end() && found->second != nullptr && found->second->isOpen();
}

void MidiOuts::send(midi::Output& device, const std::span<const std::uint8_t> bytes)
{
    if (device.send(bytes))
        sent_.fetch_add(1, std::memory_order_relaxed);
}

// The notes it holds let go one by one: not every synth knows "all notes off".
void MidiOuts::silence(Out& out)
{
    if (out.device != nullptr)
        for (std::size_t index = 0; index < out.sounding.size(); ++index)
            if (out.sounding[index])
                send(*out.device, std::array<std::uint8_t, 3> { static_cast<std::uint8_t>(0x80 | (index >> 7)),
                                                                static_cast<std::uint8_t>(index & 127), 0 });
    out.sounding.reset();
    // And the pedals it holds down: they would keep those notes.
    if (out.device != nullptr)
        for (std::size_t channel = 0; channel < out.pedals.size(); ++channel)
            if (out.pedals[channel])
                send(*out.device, std::array<std::uint8_t, 3> { static_cast<std::uint8_t>(0xb0 | channel), 64, 0 });
    out.pedals.reset();
}

void MidiOuts::sendNote(Out& out, const TrackMidiOut::Event& event)
{
    if (out.device == nullptr || event.size == 0)
        return;
    auto bytes = event.bytes;
    if (const auto& synth = out.route.synth; synth && synth->channel > 0 && bytes[0] < 0xf0)
        bytes[0] = static_cast<std::uint8_t>((bytes[0] & 0xf0) | (synth->channel - 1));
    const auto place = static_cast<std::size_t>((bytes[0] & 0x0f) << 7 | (bytes[1] & 127));
    if (isNoteOn(event)) {
        out.sounding.set(place);
    } else if (isNoteOff(event)) {
        out.sounding.reset(place);
    } else if ((bytes[0] & 0xf0) == 0xb0 && bytes[1] == 64) {
        out.pedals.set(static_cast<std::size_t>(bytes[0] & 0x0f), bytes[2] >= 64);
    } else if ((bytes[0] & 0xf0) == 0xb0 && (bytes[1] == 123 || bytes[1] == 120)) {
        for (std::size_t note = 0; note < 128; ++note) {
            const auto held = static_cast<std::size_t>(bytes[0] & 0x0f) << 7 | note;
            if (!out.sounding[held])
                continue;
            out.sounding.reset(held);
            send(*out.device, std::array<std::uint8_t, 3> { static_cast<std::uint8_t>(0x80 | (bytes[0] & 0x0f)), static_cast<std::uint8_t>(note), 0 });
        }
    }
    send(*out.device, { bytes.data(), event.size });
}

void MidiOuts::sendProgram(Out& out, const std::uint64_t now)
{
    const auto& synth = *out.route.synth;
    const auto channel = static_cast<std::uint8_t>(std::clamp(synth.programChannel > 0 ? synth.programChannel : synth.channel, 1, 16) - 1);
    const auto said = [&](const int first, const int second, const std::uint8_t status) {
        std::array<std::uint8_t, 3> bytes { static_cast<std::uint8_t>(status | channel), static_cast<std::uint8_t>(first & 127),
                                            static_cast<std::uint8_t>(second & 127) };
        send(*out.device, { bytes.data(), status == 0xc0 ? std::size_t { 2 } : std::size_t { 3 } });
    };
    auto any = false;
    if (synth.bankHigh >= 0)
        said(0, synth.bankHigh, 0xb0);
    if (synth.bankLow >= 0)
        said(32, synth.bankLow, 0xb0);
    if (synth.program >= 0) {
        said(synth.program, 0, 0xc0);
        any = true;
    }
    // Then the knobs the user set, over what the program brings, and those
    // that moved since (an automation's).
    out.waiting = synth.touched;
    for (std::size_t knob = 0; knob < out.last.size(); ++knob)
        if (!out.last[knob].empty()) {
            out.waiting.set(knob);
            out.last[knob].clear();
        }
    out.known |= synth.touched;
    out.knobsFrom = any ? now + afterProgramNanoseconds : now;
    out.recall = false;
}

void MidiOuts::sendKnobs(Out& out, const std::uint64_t now, const double elapsed)
{
    out.budget = std::min(knobBurst, out.budget + elapsed * knobBytesPerSecond);
    if (out.waiting.none() || now < out.knobsFrom)
        return;
    const auto& synth = *out.route.synth;
    const auto count = std::min(synth.knobs.size(), out.value.size());
    for (std::size_t knob = count; knob < out.waiting.size(); ++knob)
        out.waiting.reset(knob);
    if (count == 0)
        return;
    // Each its turn, so one that never stops leaves room for the others.
    for (std::size_t looked = 0; looked < count && out.budget > 0.0; ++looked) {
        const auto index = out.turn % count;
        out.turn = index + 1;
        if (!out.waiting[index])
            continue;
        out.waiting.reset(index);
        const auto& knob = synth.knobs[index];
        if (knob.address.empty() || knob.full <= 0.0)
            continue;
        const auto place = std::clamp(static_cast<double>(out.value[index]) / engine::external_synth::knobMaximum, 0.0, 1.0);
        const auto step = std::max(1.0, knob.step);
        const auto value = std::clamp(std::round((knob.minimum + place * (knob.maximum - knob.minimum)) / step) * step, 0.0, knob.full);
        const auto channel = std::to_string(std::clamp(knob.channel > 0 ? knob.channel : synth.channel, 1, 16));
        const auto slash = knob.address.find('/');
        const auto address = knob.address.starts_with("sysex/") ? knob.address
                             : slash == std::string::npos       ? knob.address + "/" + channel
                                                                : knob.address.substr(0, slash) + "/" + channel + knob.address.substr(slash);
        auto messages = control::toMidiMessages({ address, value / knob.full });
        if (messages == out.last[index])
            continue;
        for (const auto& message : messages) {
            send(*out.device, message);
            out.budget -= static_cast<double>(message.size());
        }
        out.last[index] = std::move(messages);
    }
}

void MidiOuts::serve(Out& out, const std::uint64_t now, const double elapsed)
{
    const auto& synth = out.route.synth;
    const auto delay = synth && synth->returnBus != 0 ? 0 : delay_.load(std::memory_order_relaxed);
    if (out.device != nullptr)
        if (const auto openings = out.device->openings(); openings != out.openings) {
            // It was away, or comes now: it knows nothing of what was said.
            out.openings = openings;
            out.sounding.reset();
            out.pedals.reset();
            out.recall = synth.has_value();
        }
    if (synth && out.recall && out.device != nullptr && out.device->isOpen())
        sendProgram(out, now);
    for (;;) {
        if (!out.next) {
            TrackMidiOut::Event popped;
            if (!out.route.queue->ring.tryPop(popped))
                break;
            out.next = popped;
        }
        // (Half a millisecond early rather than a whole one late.)
        if (out.next->at + delay > now + 500'000)
            break;
        const auto event = *std::exchange(out.next, std::nullopt);
        if (event.knob < 0) {
            sendNote(out, event);
        } else if (synth) {
            const auto index = static_cast<std::size_t>(event.knob);
            if (index >= out.value.size())
                continue;
            // The card says every knob when it starts: those nobody set are
            // the program's own.
            const auto first = !out.known[index];
            out.known.set(index);
            if (first && !synth->touched[index] && event.value == synth->values[index]) {
                out.value[index] = event.value;
                continue;
            }
            if (out.value[index] != event.value || first)
                out.waiting.set(index);
            out.value[index] = event.value;
        }
    }
    if (synth && out.device != nullptr && out.device->isOpen())
        sendKnobs(out, now, elapsed);
}

void MidiOuts::serveClock(const std::uint64_t now)
{
    SongMidiClock::Event event;
    while (clock_.ring.tryPop(event))
        pulses_.emplace_back(++pulseCount_, event);
    const auto delay = delay_.load(std::memory_order_relaxed);
    auto oldest = pulseCount_;
    for (auto& port : clocked_) {
        for (const auto& [number, pulse] : pulses_) {
            if (number <= port.said)
                continue;
            if (pulse.at + (port.atOnce ? 0 : delay) > now + 500'000)
                break;
            port.said = number;
            // Where the song is, its start and its stop, for those who want it.
            if (pulse.bytes[0] == 0xf8 || port.transport)
                send(*port.device, { pulse.bytes.data(), pulse.size });
        }
        oldest = std::min(oldest, port.said);
    }
    while (!pulses_.empty() && pulses_.front().first <= oldest)
        pulses_.pop_front();
}

void MidiOuts::run()
{
    auto before = midi::monotonicNanoseconds();
    while (!threadShouldExit()) {
        {
            const base::ScopedLock hold(lock_);
            const auto now = midi::monotonicNanoseconds();
            const auto elapsed = static_cast<double>(now - before) * 1.0e-9;
            before = now;
            // The clock first: a start comes before the notes of its beat.
            serveClock(now);
            for (auto& out : outs_)
                serve(*out, now, elapsed);
        }
        wait(1);
    }
}

} // namespace cydaw::app
