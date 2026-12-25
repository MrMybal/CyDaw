#include "GraphProbes.h"

#include "Theme.h"
#include "Widgets.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ranges>

namespace cydaw::v2 {

using ui::L;

namespace {
// The readings of the last frames, for who asks from outside the editor.
struct Latest {
    const GraphSlot* shown {};
    GraphProbes::Socket socket;
    GraphProbes::Reading reading;
    int frame {};
};
std::vector<Latest>& latestReadings()
{
    static std::vector<Latest> kept;
    return kept;
}
} // namespace

const GraphProbes::Reading* GraphProbes::latest(const GraphSlot& shown, const Socket& socket)
{
    for (const auto& kept : latestReadings())
        if (kept.shown == &shown && kept.socket == socket && ImGui::GetFrameCount() - kept.frame < 60)
            return &kept.reading;
    return nullptr;
}

void GraphProbes::look(const Place& place, const std::vector<Socket>& sockets, DeviceSignals& signals)
{
    if (sockets.empty()) {
        // Nothing looked at costs nothing.
        watched_.clear();
        engine_.clear();
        notesBegun_ = false;
        shape_ = sound_ = 0;
        return;
    }
    const auto time = ImGui::GetTime();
    auto again = place.root != place_.root || place.shown != place_.shown || place.path != place_.path || engine_.empty();
    place_ = place;
    if (place.root != nullptr) {
        // Where the signals are made: again when a cable or a card changed,
        // once settled for a setting.
        const auto& graph = place.root->graph();
        if (graph.editorSoundSerial() + 1 != sound_) {
            sound_ = graph.editorSoundSerial() + 1;
            settled_ = time + 0.25;
        }
        again = again || shape_ != graph.editorShapeSerial() + 1 || (settled_ > 0.0 && time >= settled_);
        if (again) {
            shape_ = graph.editorShapeSerial() + 1;
            if (time >= settled_)
                settled_ = 0.0;
            engine_.clear();
            for (const auto& [key, id] : graph.editorEngineNodes())
                engine_.emplace(key, id);
        }
    }
    std::erase_if(watched_, [&sockets](const auto& entry) { return std::ranges::find(sockets, entry.first) == sockets.end(); });
    std::vector<app::NativeDspRuntime::TapRequest> taps;
    std::uint32_t stages {};
    for (const auto& socket : sockets) {
        const auto [found, first] = watched_.try_emplace(socket);
        if (first || again)
            resolve(socket, found->second);
        for (const auto& tap : found->second.taps)
            if (std::ranges::none_of(taps, [&tap](const auto& other) { return other.nodeId == tap.nodeId && other.input == tap.input; }))
                taps.push_back(tap);
        if (found->second.stage >= 0)
            stages |= 1u << static_cast<unsigned>(std::min(found->second.stage, 31));
    }
    if (!taps.empty() || stages != 0)
        signals.watch(std::move(taps), stages);
}

void GraphProbes::resolve(const Socket& socket, Watched& watched)
{
    auto& reading = watched.reading;
    watched.taps.clear();
    watched.values.clear();
    watched.stage = -1;
    watched.signal = {};
    const auto* graph = place_.root != nullptr ? &place_.root->graph() : place_.shown != nullptr ? &place_.shown->graph() : nullptr;
    if (graph == nullptr)
        return;
    watched.signal = graph->editorSignalAt(place_.root != nullptr ? place_.path : std::vector<std::uint64_t> {}, socket.node, socket.port, socket.input);
    const auto& signal = watched.signal;
    reading.kind = signal.kind;
    using State = Reading::State;
    if (socket.input && !signal.fed) {
        reading.state = State::unplugged;
        return;
    }
    if (place_.root == nullptr) {
        reading.state = State::notPlayed;
        return;
    }
    if (signal.kind == 1) {
        // Before the voices: how many of the track's MIDI effects they went
        // through.
        if (std::ranges::any_of(signal.sources, [](const auto& source) { return source.entry; }) || !signal.midiEffects.empty())
            watched.stage = static_cast<int>(signal.midiEffects.size());
        reading.state = watched.stage >= 0 ? State::still : State::inVoices;
        return;
    }
    std::vector<std::uint64_t> made;
    auto unmeasured = false;
    for (const auto& source : signal.sources) {
        // The engine keeps a card's first value.
        if (signal.kind == 2 && source.type == "transport-reader" && source.port != "tempo" && source.port.isNotEmpty())
            unmeasured = true;
        if (const auto found = engine_.find(source.key); found != engine_.end() && std::ranges::find(made, found->second) == made.end())
            made.push_back(found->second);
    }
    const auto into = signal.into != 0 ? engine_.find(signal.into) : engine_.end();
    if (made.empty() && !(signal.kind == 0 && into != engine_.end())) {
        reading.state = place_.values ? State::still : State::inVoices;
        return;
    }
    reading.state = unmeasured ? State::unmeasured : State::still;
    if (signal.kind == 2)
        watched.values = made;
    else if (made.size() > 1 && into != engine_.end())
        watched.taps.push_back({ into->second, true });
    else if (!made.empty())
        for (const auto id : made | std::views::take(3))
            watched.taps.push_back({ id, false });
    else
        watched.taps.push_back({ into->second, true });
}

void GraphProbes::read(const DeviceSignals& signals)
{
    if (watched_.empty())
        return;
    const auto now = ImGui::GetTime();
    using State = Reading::State;
    std::vector<std::pair<std::uint64_t, float>> values;
    auto valuesRead = false;
    std::vector<engine::MidiTap::Event> events;
    auto eventsRead = false;
    for (auto& [socket, watched] : watched_) {
        auto& reading = watched.reading;
        const auto step = now - watched.sampled >= 1.0 / 62.0;
        const auto take = [&](const float value) {
            if (!std::isfinite(value))
                return;
            if (!reading.hasValue || std::abs(reading.value - value) > 1.0e-6f)
                watched.fresh = now;
            reading.value = value;
            reading.hasValue = true;
            if (step) {
                watched.sampled = now;
                reading.history[static_cast<std::size_t>(reading.write)] = value;
                reading.write = (reading.write + 1) % historyLength;
                reading.historyCount = std::min(historyLength, reading.historyCount + 1);
            }
            reading.state = now - watched.fresh < 0.5 ? State::live : State::still;
        };
        if (reading.kind == 2 && place_.values && place_.shown != nullptr) {
            // A modulation graph's: each card says its own.
            const auto card = watched.signal.sources.empty() ? socket.node : 0;
            for (const auto& source : watched.signal.sources)
                for (const auto& node : place_.shown->graph().editorConnections())
                    if (node.destination == socket.node && node.destinationPort == socket.port
                        && app::GraphDocument::editorCardKey({}, node.source) == source.key)
                        if (const auto value = place_.shown->graph().editorControlValue(node.source))
                            take(*value);
            if (!socket.input || card != 0)
                if (const auto value = place_.shown->graph().editorControlValue(socket.node))
                    take(*value);
            continue;
        }
        if (!watched.values.empty() && reading.state != State::unmeasured) {
            if (!std::exchange(valuesRead, true))
                values = signals.controls();
            auto sum = 0.0f;
            auto found = false;
            for (const auto id : watched.values)
                if (const auto at = std::ranges::find(values, id, &std::pair<std::uint64_t, float>::first); at != values.end()) {
                    sum += at->second;
                    found = true;
                }
            if (found)
                take(sum);
            continue;
        }
        if (!watched.taps.empty()) {
            auto fresh = false;
            auto left = 0.0f;
            auto right = 0.0f;
            auto first = true;
            for (const auto& tap : watched.taps) {
                engine::AudioAnalysisFrame frame;
                if (!signals.readWatched(tap.nodeId, tap.input, frame))
                    continue;
                reading.channels = std::max(reading.channels, static_cast<int>(frame.channelCount));
                // (A tap keeps the samples only.)
                auto peak = 0.0f;
                for (std::uint32_t at = 0; at < frame.waveformCount; ++at)
                    peak = std::max(peak, std::abs(frame.waveform[at]));
                left = std::max({ left, frame.peak[0], peak });
                right = std::max({ right, frame.channelCount > 1 ? frame.peak[1] : frame.peak[0], peak });
                if (!std::exchange(first, false))
                    continue;
                if (frame.sequence != watched.sequence) {
                    watched.sequence = frame.sequence;
                    watched.fresh = now;
                    fresh = true;
                    // From where it goes up through zero, so a steady sound
                    // stands still; one point in two of what is left.
                    const auto count = static_cast<int>(frame.waveformCount);
                    const auto length = std::min(count / 2, static_cast<int>(reading.wave.size()) * 4);
                    auto start = std::max(0, count - length);
                    for (auto at = std::max(1, count - length * 2); at < count - length; ++at)
                        if (frame.waveform[static_cast<std::size_t>(at - 1)] <= 0.0f && frame.waveform[static_cast<std::size_t>(at)] > 0.0f) {
                            start = at;
                            break;
                        }
                    reading.waveCount = std::min(static_cast<int>(reading.wave.size()), length / 4);
                    for (auto at = 0; at < reading.waveCount; ++at)
                        reading.wave[static_cast<std::size_t>(at)] = frame.waveform[static_cast<std::size_t>(start + at * 4)];
                }
            }
            const auto decibels = [](const float gain) { return gain > 1.0e-6f ? 20.0f * std::log10(gain) : -120.0f; };
            if (fresh) {
                // Up at once, down as a meter.
                const auto fall = static_cast<float>(std::clamp(now - watched.sampled, 0.0, 0.5)) * 24.0f;
                watched.sampled = now;
                reading.leftDb = std::max(decibels(left), reading.leftDb - fall);
                reading.rightDb = std::max(decibels(right), reading.rightDb - fall);
            }
            const auto recent = now - watched.fresh < 0.3;
            if (!recent) {
                reading.leftDb = reading.rightDb = -120.0f;
                reading.waveCount = 0;
            }
            reading.state = recent && std::max(reading.leftDb, reading.rightDb) > -90.0f ? State::live : State::still;
            continue;
        }
        if (watched.stage >= 0) {
            if (!std::exchange(eventsRead, true)) {
                std::uint32_t clock {};
                const auto next = signals.readNotes(notesBegun_ ? notesRead_ : 0, events, clock);
                // What came before it was looked at is not news.
                if (!std::exchange(notesBegun_, true))
                    events.clear();
                notesRead_ = next;
            }
            for (const auto& event : events) {
                if (event.stage != watched.stage || (event.status & 0xf0) == 0x80 || ((event.status & 0xf0) == 0x90 && event.data2 == 0))
                    continue;
                reading.notes.push_back({ event.at, event.status, event.data1, event.data2, now });
                watched.fresh = now;
            }
            if (reading.notes.size() > 12)
                reading.notes.erase(reading.notes.begin(), reading.notes.end() - 12);
            reading.state = now - watched.fresh < 1.0 ? State::live : State::still;
        }
    }
    auto& kept = latestReadings();
    std::erase_if(kept, [this](const auto& entry) { return entry.shown == place_.shown || ImGui::GetFrameCount() - entry.frame > 60; });
    for (const auto& [socket, watched] : watched_)
        kept.push_back({ place_.shown, socket, watched.reading, ImGui::GetFrameCount() });
}

const GraphProbes::Reading* GraphProbes::reading(const Socket& socket) const
{
    const auto found = watched_.find(socket);
    return found != watched_.end() ? &found->second.reading : nullptr;
}

std::string GraphProbes::noteText(const Note& note)
{
    static constexpr const char* names[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    char text[48] {};
    switch (note.status & 0xf0) {
        case 0x90: std::snprintf(text, sizeof(text), "%s%d  %d", names[note.data1 % 12], note.data1 / 12 - 1, note.data2); break;
        case 0xb0: std::snprintf(text, sizeof(text), "CC %d  %d", note.data1, note.data2); break;
        case 0xe0: std::snprintf(text, sizeof(text), "Bend %+.2f", (note.data1 + note.data2 * 128 - 8192) / 8192.0); break;
        case 0xd0: std::snprintf(text, sizeof(text), "Pressure  %d", note.data1); break;
        case 0xa0: std::snprintf(text, sizeof(text), "%s%d  ~%d", names[note.data1 % 12], note.data1 / 12 - 1, note.data2); break;
        default: std::snprintf(text, sizeof(text), "%02X %02X %02X", note.status, note.data1, note.data2); break;
    }
    return text;
}

ImVec2 GraphProbes::size(const int kind, const float fontSize)
{
    return { fontSize * (kind == 1 ? 9.5f : 12.0f), fontSize * (kind == 1 ? 4.7f : 3.7f) };
}

void GraphProbes::draw(ImDrawList* list, const Reading& reading, const ImVec2 min, const ImVec2 max, const ImU32 colour)
{
    const auto& p = theme::palette();
    const auto font = ImGui::GetFontSize();
    using State = Reading::State;
    if (const auto* why = reading.state == State::notPlayed    ? L("Pas joué en ce moment", "Not playing now")
                          : reading.state == State::inVoices   ? L("Fait dans chaque note : pas un seul signal", "Made in each note: no single signal")
                          : reading.state == State::unplugged  ? L("Rien n'y arrive", "Nothing comes in")
                          : reading.state == State::unmeasured ? L("Cette sortie n'est pas mesurée", "This output is not measured")
                                                               : nullptr) {
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.85f);
        const auto width = max.x - min.x;
        const auto extent = ImGui::CalcTextSize(why, nullptr, false, width);
        list->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(min.x + (width - extent.x) * 0.5f, (min.y + max.y - extent.y) * 0.5f), p.textDim,
                      why, nullptr, width);
        ImGui::PopFont();
        return;
    }
    char text[48] {};
    if (reading.kind == 0) {
        // The wave, filling its height, and how loud it is under it.
        const auto bars = std::max(5.0f, font * 0.42f);
        const auto textWidth = font * 3.6f;
        const ImVec2 to(max.x, max.y - bars - font * 0.3f);
        const auto middle = (min.y + to.y) * 0.5f;
        list->AddLine(ImVec2(min.x, middle), ImVec2(max.x, middle), theme::alpha(p.lineStrong, 0.6f));
        auto top = 1.0e-4f;
        for (auto at = 0; at < reading.waveCount; ++at)
            top = std::max(top, std::abs(reading.wave[static_cast<std::size_t>(at)]));
        if (reading.waveCount > 1) {
            std::array<ImVec2, 256> points;
            const auto height = (to.y - min.y) * 0.46f;
            for (auto at = 0; at < reading.waveCount; ++at)
                points[static_cast<std::size_t>(at)] = { min.x + (max.x - min.x) * static_cast<float>(at) / static_cast<float>(reading.waveCount - 1),
                                                          middle - reading.wave[static_cast<std::size_t>(at)] / top * height };
            list->AddPolyline(points.data(), reading.waveCount, colour, std::max(1.2f, font * 0.09f));
        }
        const auto across = max.x - min.x - textWidth;
        const auto stereo = reading.channels > 1;
        for (auto side = 0; side < (stereo ? 2 : 1); ++side) {
            const auto decibels = side == 0 ? reading.leftDb : reading.rightDb;
            const auto high = stereo ? bars * 0.42f : bars * 0.7f;
            const auto y = max.y - bars + static_cast<float>(side) * bars * 0.54f;
            list->AddRectFilled(ImVec2(min.x, y), ImVec2(min.x + across, y + high), theme::alpha(p.lineStrong, 0.45f), high * 0.5f);
            const auto full = std::clamp((decibels + 60.0f) / 60.0f, 0.0f, 1.0f);
            if (full > 0.0f)
                list->AddRectFilled(ImVec2(min.x, y), ImVec2(min.x + across * full, y + high), decibels > -0.1f ? p.meterHigh : colour, high * 0.5f);
        }
        const auto loudest = std::max(reading.leftDb, reading.rightDb);
        std::snprintf(text, sizeof(text), loudest > -99.0f ? "%.1f dB" : "-inf dB", static_cast<double>(loudest));
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.8f);
        const auto extent = ImGui::CalcTextSize(text);
        list->AddText(ImVec2(max.x - extent.x, max.y - bars * 0.5f - extent.y * 0.5f), p.text, text);
        ImGui::PopFont();
        return;
    }
    if (reading.kind == 1) {
        if (reading.notes.empty()) {
            ImGui::PushFont(nullptr, ui::currentFontBase() * 0.85f);
            ui::centredText(list, min, max, p.textDim, L("Aucune note encore", "No note yet"));
            ImGui::PopFont();
            return;
        }
        // The last ones, the newest at the foot and the brightest.
        const auto now = ImGui::GetTime();
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.9f);
        const auto row = ImGui::GetFontSize() * 1.18f;
        const auto rows = std::max(1, static_cast<int>((max.y - min.y) / row));
        auto y = max.y - row;
        for (auto at = reading.notes.rbegin(); at != reading.notes.rend() && at - reading.notes.rbegin() < rows; ++at, y -= row) {
            const auto age = static_cast<float>(std::clamp((now - at->seen) / 3.0, 0.0, 1.0));
            const auto label = noteText(*at);
            list->AddText(ImVec2(min.x + row * 0.75f, y), theme::mix(p.text, p.textFaint, age), label.c_str());
            if (now - at->seen < 0.12)
                list->AddCircleFilled(ImVec2(min.x + row * 0.3f, y + row * 0.42f), row * 0.2f, colour);
        }
        ImGui::PopFont();
        return;
    }
    // A value: written, and how it moved over the last seconds.
    if (!reading.hasValue) {
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.85f);
        ui::centredText(list, min, max, p.textDim, L("Aucune valeur encore", "No value yet"));
        ImGui::PopFont();
        return;
    }
    std::snprintf(text, sizeof(text), "%.4g", static_cast<double>(reading.value));
    ImGui::PushFont(theme::boldFont(), ui::currentFontBase());
    const auto high = ImGui::GetFontSize();
    list->AddText(ImVec2(min.x, min.y), p.text, text);
    ImGui::PopFont();
    auto low = reading.value;
    auto top = reading.value;
    for (auto at = 0; at < reading.historyCount; ++at) {
        const auto value = reading.history[static_cast<std::size_t>((reading.write - 1 - at + historyLength) % historyLength)];
        low = std::min(low, value);
        top = std::max(top, value);
    }
    if (top - low > 1.0e-6f) {
        ImGui::PushFont(nullptr, ui::currentFontBase() * 0.75f);
        std::snprintf(text, sizeof(text), "%.3g .. %.3g", static_cast<double>(low), static_cast<double>(top));
        const auto extent = ImGui::CalcTextSize(text);
        list->AddText(ImVec2(max.x - extent.x, min.y + high - extent.y), p.textDim, text);
        ImGui::PopFont();
    }
    const ImVec2 from(min.x, min.y + high + font * 0.25f);
    list->AddRectFilled(from, max, theme::alpha(p.lineStrong, 0.18f), 2.0f);
    const auto range = std::max(1.0e-6f, top - low);
    std::array<ImVec2, historyLength> points;
    auto count = 0;
    for (auto at = reading.historyCount - 1; at >= 0; --at, ++count) {
        const auto value = reading.history[static_cast<std::size_t>((reading.write - 1 - at + historyLength) % historyLength)];
        const auto t = top - low > 1.0e-6f ? (value - low) / range : 0.5f;
        points[static_cast<std::size_t>(count)] = { max.x - (max.x - min.x) * static_cast<float>(at) / static_cast<float>(historyLength - 1),
                                                     max.y - 2.0f - t * (max.y - from.y - 4.0f) };
    }
    if (count > 1)
        list->AddPolyline(points.data(), count, colour, std::max(1.2f, font * 0.09f));
}

} // namespace cydaw::v2
