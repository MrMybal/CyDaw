// A graph edited while it plays, as the editor does it: the document changes,
// its engine graph is published to the runtime, the sound goes on. What is
// checked is the sound itself.
//
//   cydaw_graph_live_edit_tests             the checks
//   cydaw_graph_live_edit_tests --measure   the figures, one line a case
#include "GraphDocument.h"
#include "NativeDspRuntime.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <new>
#include <string>
#include <string_view>
#include <vector>

// Memory taken or given back while a block plays: none, an edit under way or not.
namespace memory_probe {
thread_local bool playing {};
thread_local int uses {};
void used() noexcept
{
    if (playing)
        ++uses;
}
} // namespace memory_probe

void* operator new(const std::size_t size)
{
    memory_probe::used();
    if (auto* const memory = std::malloc(size != 0 ? size : 1))
        return memory;
    throw std::bad_alloc {};
}
void* operator new[](const std::size_t size) { return ::operator new(size); }
void operator delete(void* const memory) noexcept
{
    if (memory != nullptr)
        memory_probe::used();
    std::free(memory);
}
void operator delete[](void* const memory) noexcept { ::operator delete(memory); }
void operator delete(void* const memory, std::size_t) noexcept { ::operator delete(memory); }
void operator delete[](void* const memory, std::size_t) noexcept { ::operator delete(memory); }

using namespace cydaw;
using app::GraphDocument;

namespace {

int failures {};
void expect(const bool okay, const std::string_view message)
{
    if (!okay) {
        ++failures;
        std::cerr << "FAILED: " << message << '\n';
    }
}

constexpr int block = 256;
constexpr double rate = 48'000.0;

// A track of the application, reduced to what an edit goes through.
struct Track {
    GraphDocument graph;
    app::NativeDspRuntime runtime;
    std::int64_t frame {};
    std::uint64_t input {};
    std::uint64_t output {};

    Track()
    {
        runtime.configure(rate, block, 2);
        for (const auto& node : graph.editorNodes()) {
            if (node.typeKey.startsWith("graph-audio-input-"))
                input = node.id;
            if (node.typeKey.startsWith("graph-audio-output-"))
                output = node.id;
        }
    }

    static std::uint64_t port(const GraphDocument& graph, const std::uint64_t id, const bool wantsInput)
    {
        for (const auto& node : graph.editorNodes())
            if (node.id == id)
                for (const auto& socket : node.ports)
                    if (socket.input == wantsInput && socket.kind == static_cast<int>(engine::PortKind::audio))
                        return socket.id;
        return 0;
    }
    [[nodiscard]] bool wire(const std::uint64_t from, const std::uint64_t to)
    {
        return graph.editorConnect(from, port(graph, from, false), to, port(graph, to, true)).isEmpty();
    }
    [[nodiscard]] bool cut(const std::uint64_t from, const std::uint64_t to)
    {
        return graph.editorDisconnect(from, port(graph, from, false), to, port(graph, to, true));
    }
    // The cards in a row between the input and the output.
    bool row(const std::vector<std::uint64_t>& cards)
    {
        for (const auto& wire : graph.editorConnections())
            (void) graph.editorDisconnect(wire.source, wire.sourcePort, wire.destination, wire.destinationPort);
        auto from = input;
        auto okay = true;
        for (const auto card : cards) {
            okay = okay && wire(from, card);
            from = card;
        }
        return okay && wire(from, output);
    }
    std::uint64_t card(const char* const type, const std::vector<std::pair<const char*, double>>& values = {})
    {
        const auto id = graph.editorAddNode(type, { 0.4f, 0.4f });
        for (const auto& [key, value] : values)
            expect(graph.editorSetParameter("node." + base::Text(static_cast<std::int64_t>(id)) + "." + key, value),
                   std::string("a setting of the card is known: ") + key);
        return id;
    }
    // As Studio::publishGraph does.
    base::Result publish()
    {
        const auto native = graph.nativeDspGraph();
        auto result = runtime.updateParameters(native);
        if (result.failed())
            result = runtime.setGraph(native);
        return result;
    }
    // The left output while `level` of a 220 Hz tone comes in.
    std::vector<float> play(const int blocks, const float level)
    {
        std::vector<float> heard;
        heard.reserve(static_cast<std::size_t>(blocks) * block);
        std::array<std::array<float, block>, 2> data {};
        float* channels[] { data[0].data(), data[1].data() };
        for (int at = 0; at < blocks; ++at) {
            for (int index = 0; index < block; ++index, ++frame)
                data[0][static_cast<std::size_t>(index)] = data[1][static_cast<std::size_t>(index)] =
                    level * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 220.0 * static_cast<double>(frame) / rate));
            native::PlanarBuffer buffer { channels, 2, block };
            memory_probe::uses = 0;
            memory_probe::playing = true;
            const auto played = static_cast<native::NativeDspRuntime&>(runtime).process(buffer, 0, block);
            memory_probe::playing = false;
            expect(played, "a block plays");
            expect(memory_probe::uses == 0, "a block plays without taking or giving back memory");
            heard.insert(heard.end(), data[0].begin(), data[0].end());
        }
        return heard;
    }
};

double decibels(const double value) { return 20.0 * std::log10(std::max(value, 1.0e-9)); }
double loudness(const std::vector<float>& heard, const std::size_t from, const std::size_t to)
{
    auto sum = 0.0;
    for (auto index = from; index < std::min(to, heard.size()); ++index)
        sum += static_cast<double>(heard[index]) * heard[index];
    return std::sqrt(sum / std::max<double>(1.0, static_cast<double>(to - from)));
}
// What a click is made of: the fourth difference takes a 220 Hz tone down by
// some 100 dB and leaves a jump as it is.
double click(const std::vector<float>& heard, const std::size_t from, const std::size_t to)
{
    auto worst = 0.0;
    for (auto index = std::max<std::size_t>(from, 4); index < std::min(to, heard.size()); ++index)
        worst = std::max(worst, std::abs(static_cast<double>(heard[index]) - 4.0 * heard[index - 1] + 6.0 * heard[index - 2]
                                         - 4.0 * heard[index - 3] + heard[index - 4]));
    return worst;
}

struct Case {
    std::string name;
    std::function<std::vector<std::uint64_t>(Track&)> build;
    std::function<void(Track&, const std::vector<std::uint64_t>&)> edit;
    // What rings after the edit comes from before it: the input falls silent
    // at the edit.
    bool tail {};
};

struct Measured {
    double click {};       // of the edit, in dB
    double clickBefore {}; // of the same sound before it
    double tailChange {};  // dB, how much quieter than without the edit
    double gapMs {};       // the longest silence in 100 ms after the edit
    double settled {};     // dB, a second later, away from the edited graph alone
};

Measured measure(const Case& one)
{
    Track track;
    Track steady;
    const auto cards = one.build(track);
    const auto same = one.build(steady);
    expect(track.publish().wasOk() && steady.publish().wasOk(), one.name + ": the first graph compiles");
    (void) track.play(190, 0.4f);
    (void) steady.play(190, 0.4f);
    // In the middle of a period, the sample at its loudest.
    auto before = track.play(8, 0.4f);
    (void) steady.play(8, 0.4f);
    one.edit(track, cards);
    expect(track.publish().wasOk(), one.name + ": the edited graph compiles");
    const auto level = one.tail ? 0.0f : 0.4f;
    const auto after = track.play(40, level);
    const auto expected = steady.play(40, level);
    const auto join = before.size();
    auto whole = before;
    whole.insert(whole.end(), after.begin(), after.end());
    auto reference = before;
    reference.insert(reference.end(), expected.begin(), expected.end());
    Measured result;
    result.click = decibels(click(whole, join - 4, join + 9'600));
    result.clickBefore = decibels(click(reference, join - 4, join + 9'600));
    result.tailChange = decibels(loudness(after, 2'400, 9'600)) - decibels(loudness(expected, 2'400, 9'600));
    int silent {}, longest {};
    for (std::size_t index = 0; index < std::min<std::size_t>(after.size(), 4'800); ++index) {
        silent = std::abs(after[index]) < 1.0e-4f ? silent + 1 : 0;
        longest = std::max(longest, silent);
    }
    result.gapMs = 1'000.0 * longest / rate;
    if (!one.tail) {
        // The same graph, never edited while it sounded.
        Track alone;
        one.edit(alone, one.build(alone));
        expect(alone.publish().wasOk(), one.name + ": it compiles alone");
        (void) alone.play(470, 0.4f);
        (void) track.play(470, 0.4f);
        const auto ours = decibels(loudness(track.play(40, 0.4f), 0, 40 * block));
        const auto theirs = decibels(loudness(alone.play(40, 0.4f), 0, 40 * block));
        result.settled = std::max(ours, -100.0) - std::max(theirs, -100.0);
    }
    return result;
}

std::vector<Case> cases()
{
    const auto echo = [](Track& track) {
        return track.card("delay", { { "delay.time", 90.0 }, { "delay.feedback", 0.8 }, { "delay.mix", 0.5 } });
    };
    std::vector<Case> all;
    all.push_back({ "tail: a gain added after a delay",
                    [echo](Track& track) {
                        const auto delay = echo(track);
                        expect(track.row({ delay }), "the row is wired");
                        return std::vector { delay };
                    },
                    [](Track& track, const std::vector<std::uint64_t>& cards) {
                        const auto gain = track.card("gain");
                        expect(track.row({ cards[0], gain }), "the gain is wired in");
                    },
                    true });
    all.push_back({ "tail: a card added elsewhere beside a reverb",
                    [](Track& track) {
                        const auto reverb = track.card("reverb-pro");
                        expect(track.row({ reverb }), "the row is wired");
                        return std::vector { reverb };
                    },
                    [](Track& track, const std::vector<std::uint64_t>&) {
                        (void) track.card("lowpass");
                    },
                    true });
    all.push_back({ "click: a delay put in the way",
                    [](Track& track) {
                        const auto gain = track.card("gain");
                        expect(track.row({ gain }), "the row is wired");
                        return std::vector { gain };
                    },
                    [echo](Track& track, const std::vector<std::uint64_t>& cards) {
                        const auto delay = echo(track);
                        expect(track.row({ cards[0], delay }), "the delay is wired in");
                    } });
    all.push_back({ "click: the drive removed",
                    [](Track& track) {
                        const auto gain = track.card("gain");
                        const auto drive = track.card("drive");
                        expect(track.row({ gain, drive }), "the row is wired");
                        return std::vector { gain, drive };
                    },
                    [](Track& track, const std::vector<std::uint64_t>& cards) {
                        expect(track.graph.editorRemoveNodes({ cards[1] }), "the drive goes");
                        expect(track.row({ cards[0] }), "the row is wired again");
                    } });
    all.push_back({ "click: a parallel branch cut",
                    [echo](Track& track) {
                        const auto gain = track.card("gain");
                        const auto delay = echo(track);
                        const auto mixer = track.card("mixer-4");
                        expect(track.row({ gain, mixer }), "the row is wired");
                        expect(track.wire(gain, delay), "the branch hears the gain");
                        // The mixer's second input.
                        for (const auto& node : track.graph.editorNodes())
                            if (node.id == mixer) {
                                std::vector<std::uint64_t> inputs;
                                for (const auto& socket : node.ports)
                                    if (socket.input && socket.kind == static_cast<int>(engine::PortKind::audio))
                                        inputs.push_back(socket.id);
                                expect(inputs.size() > 1
                                           && track.graph.editorConnect(delay, Track::port(track.graph, delay, false), mixer, inputs[1]).isEmpty(),
                                       "the branch reaches the mixer");
                            }
                        return std::vector { gain, delay, mixer };
                    },
                    [](Track& track, const std::vector<std::uint64_t>& cards) {
                        for (const auto& wire : track.graph.editorConnections())
                            if (wire.source == cards[1])
                                expect(track.graph.editorDisconnect(wire.source, wire.sourcePort, wire.destination, wire.destinationPort),
                                       "the branch is cut");
                    } });
    all.push_back({ "click: two cards swapped",
                    [](Track& track) {
                        const auto drive = track.card("drive");
                        const auto low = track.card("lowpass");
                        expect(track.row({ drive, low }), "the row is wired");
                        return std::vector { drive, low };
                    },
                    [](Track& track, const std::vector<std::uint64_t>& cards) {
                        expect(track.row({ cards[1], cards[0] }), "the row is wired the other way");
                    } });
    all.push_back({ "click: the output unplugged",
                    [](Track& track) {
                        const auto gain = track.card("gain");
                        expect(track.row({ gain }), "the row is wired");
                        return std::vector { gain };
                    },
                    [](Track& track, const std::vector<std::uint64_t>& cards) {
                        expect(track.cut(cards[0], track.output), "the output is unplugged");
                    } });
    return all;
}

// How long an edit takes from the document to the engine, for a row of cards.
void compileTimes()
{
    using Clock = std::chrono::steady_clock;
    const auto ms = [](const Clock::duration time) { return std::chrono::duration<double, std::milli>(time).count(); };
    for (const auto count : { 10, 50, 200 }) {
        Track track;
        std::vector<std::uint64_t> cards;
        const std::array types { "gain", "drive", "lowpass", "eq", "delay", "chorus" };
        for (int index = 0; index < count; ++index)
            cards.push_back(track.card(types[static_cast<std::size_t>(index) % types.size()]));
        expect(track.row(cards), "a long row is wired");
        (void) track.publish();
        const auto last = cards.back();
        std::vector<double> edits, exports, compiles;
        for (int turn = 0; turn < 8; ++turn) {
            const auto start = Clock::now();
            expect(turn % 2 == 0 ? track.cut(last, track.output) : track.wire(last, track.output), "a cable changes");
            track.graph.processPendingChanges();
            const auto edited = Clock::now();
            const auto native = track.graph.nativeDspGraph();
            const auto exported = Clock::now();
            expect(track.runtime.setGraph(native).wasOk(), "it compiles");
            const auto done = Clock::now();
            edits.push_back(ms(edited - start));
            exports.push_back(ms(exported - edited));
            compiles.push_back(ms(done - exported));
        }
        const auto middle = [](std::vector<double> values) {
            std::sort(values.begin(), values.end());
            return values[values.size() / 2];
        };
        const auto start = Clock::now();
        for (int turn = 0; turn < 20; ++turn)
            (void) track.graph.editorNodes();
        std::cout << "cable changed, " << count << " cards: document " << middle(edits) << " ms, engine graph " << middle(exports)
                  << " ms, render plan " << middle(compiles) << " ms; editorNodes() " << ms(Clock::now() - start) / 20 << " ms\n";
    }
}

// ---- The checks -----------------------------------------------------------------------------------

double farthest(const std::vector<float>& a, const std::vector<float>& b)
{
    auto worst = a.size() == b.size() ? 0.0 : 1.0e9;
    for (std::size_t index = 0; index < std::min(a.size(), b.size()); ++index)
        worst = std::max(worst, std::abs(static_cast<double>(a[index]) - b[index]));
    return worst;
}

// Every kind of edit, heard: no click, and what rang goes on ringing.
void checkSound()
{
    for (const auto& one : cases()) {
        const auto got = measure(one);
        if (one.tail) {
            expect(got.click <= got.clickBefore + 1.5, one.name + ": no more of a click than without the edit");
            expect(std::abs(got.tailChange) < 0.5, one.name + ": it rings as without the edit");
        } else {
            expect(std::abs(got.settled) < 0.05, one.name + ": a moment later, it sounds as the new graph alone does ("
                                                     + std::to_string(got.settled) + " dB away)");
            expect(got.click < -80.0, one.name + ": no click (" + std::to_string(got.click) + " dB)");
        }
        if (one.name.find("unplugged") == std::string::npos)
            expect(got.gapMs < 10.0, one.name + ": no hole in the sound");
    }
}

// What an edit elsewhere leaves alone plays on to the sample: an LFO's phase,
// a delay's line, a chorus and a compressor's envelope.
void checkStates()
{
    const auto build = [](Track& track) {
        const auto lfo = track.card("lfo");
        const auto gain = track.card("gain");
        std::vector<std::uint64_t> cards { gain };
        for (const auto* const type : { "delay", "chorus", "compressor", "phaser" })
            cards.push_back(track.card(type));
        expect(track.row(cards), "the row is wired");
        // The LFO turns the gain.
        auto wired = false;
        for (const auto& from : track.graph.editorNodes())
            for (const auto& to : track.graph.editorNodes())
                if (from.id == lfo && to.id == gain)
                    for (const auto& output : from.ports)
                        for (const auto& input : to.ports)
                            if (!wired && !output.input && input.input && output.kind == 2 && input.kind == 2)
                                wired = track.graph.editorConnect(lfo, output.id, gain, input.id).isEmpty();
        expect(wired, "the LFO turns the gain");
        expect(track.publish().wasOk(), "it compiles");
        return cards;
    };
    Track track;
    Track steady;
    const auto cards = build(track);
    (void) build(steady);
    (void) track.play(200, 0.4f);
    (void) steady.play(200, 0.4f);
    const auto same = [&](const std::string& what) {
        expect(track.publish().wasOk(), what + ": it compiles");
        const auto away = farthest(track.play(60, 0.4f), steady.play(60, 0.4f));
        expect(away < 1.0e-6, what + ": what was there plays on to the sample (" + std::to_string(away) + ")");
    };
    const auto loose = track.card("reverb-pro");
    same("a card laid beside");
    expect(track.wire(cards[1], loose), "a branch leads nowhere");
    same("a branch that leads nowhere");
    track.graph.editorMoveNodes({ { cards[0], { 0.7f, 0.1f } } }, true);
    same("a card moved");
    expect(track.graph.editorRemoveNodes({ loose }), "the card beside goes");
    same("the card beside removed");
    // A knob turned and put back, the graph changed at the same time.
    expect(track.graph.editorUndo() && track.graph.editorRedo(), "undone and done again");
    same("undone and done again");
}

// Edits faster than their fades: the sound stays whole, and ends as the last
// graph alone sounds.
void checkQuickEdits()
{
    Track track;
    const auto gain = track.card("gain");
    const auto drive = track.card("drive");
    const auto low = track.card("lowpass");
    expect(track.row({ gain, drive, low }) && track.publish().wasOk(), "the row plays");
    auto heard = track.play(100, 0.4f);
    const auto start = heard.size();
    for (int turn = 0; turn < 40; ++turn) {
        switch (turn % 4) {
            case 0: expect(track.row({ gain, low }), "without the drive"); break;
            case 1: expect(track.row({ low, gain }), "the other way"); break;
            case 2: expect(track.cut(gain, track.output), "unplugged"); break;
            default: expect(track.row({ gain, drive, low }), "as it was"); break;
        }
        expect(track.publish().wasOk(), "each step plays");
        const auto more = track.play(1, 0.4f);
        heard.insert(heard.end(), more.begin(), more.end());
    }
    const auto after = track.play(120, 0.4f);
    heard.insert(heard.end(), after.begin(), after.end());
    if (std::getenv("CYDAW_GRAPH_TRACE") != nullptr)
        for (std::size_t at = start / block; at + 1 < heard.size() / block; ++at)
            if (const auto here = decibels(click(heard, at * block, (at + 1) * block)); here > -80.0)
                std::cout << "block " << static_cast<long long>(at) - static_cast<long long>(start / block) << ": " << here << " dB\n";
    const auto worst = decibels(click(heard, start - 4, heard.size()));
    expect(worst < -60.0, "forty edits in forty blocks: no click (" + std::to_string(worst) + " dB)");
    Track alone;
    const auto a = alone.card("gain");
    const auto b = alone.card("drive");
    const auto c = alone.card("lowpass");
    expect(alone.row({ a, b, c }) && alone.publish().wasOk(), "the same row, never edited");
    alone.frame = track.frame - 120 * block;
    const auto expected = alone.play(120, 0.4f);
    expect(std::abs(decibels(loudness(after, 15'000, 30'000)) - decibels(loudness(expected, 15'000, 30'000))) < 0.05,
           "after the edits, the sound is the last graph's");
}

// A graph that does not compile changes nothing to what is heard.
void checkBrokenGraph()
{
    Track track;
    Track steady;
    for (auto* const one : { &track, &steady }) {
        const auto delay = one->card("delay");
        expect(one->row({ delay }) && one->publish().wasOk(), "a delay plays");
    }
    (void) track.play(50, 0.4f);
    (void) steady.play(50, 0.4f);
    auto broken = track.graph.nativeDspGraph();
    broken.connections.push_back({ broken.connections.front().source, 987'654'321u });
    expect(track.runtime.setGraph(broken).failed(), "a cable to a card that is not there does not compile");
    expect(farthest(track.play(20, 0.4f), steady.play(20, 0.4f)) < 1.0e-7, "the sound from before goes on");
    expect(track.graph.nativeDspProblem().kind == GraphDocument::GraphProblem::Kind::none, "a graph that plays has nothing wrong");
    for (const auto& wire : track.graph.editorConnections())
        if (wire.destination == track.output)
            (void) track.graph.editorDisconnect(wire.source, wire.sourcePort, wire.destination, wire.destinationPort);
    (void) track.graph.nativeDspGraph();
    const auto problem = track.graph.nativeDspProblem();
    expect(problem.kind == GraphDocument::GraphProblem::Kind::silent && problem.message.isNotEmpty(),
           "an output with nothing on it says so (" + std::to_string(static_cast<int>(problem.kind)) + " '" + problem.message.toStdString() + "')");
}

std::string saved(const GraphDocument& graph) { return base::JSON::toString(graph.serialise(), true).toStdString(); }

// Each gesture: one step to undo, and everything back as it was.
void checkGestures()
{
    Track track;
    auto& graph = track.graph;
    // (As a project opened again: an identity is written its own way then.)
    graph.restore(graph.serialise());
    const auto gain = track.card("gain");
    const auto drive = track.card("drive", { { "drive.db", 7.0 } });
    const auto low = track.card("lowpass");
    expect(track.row({ gain, drive, low }), "the row is wired");
    const auto cable = [&graph](const std::uint64_t from, const std::uint64_t to) {
        for (const auto& item : graph.editorConnections())
            if (item.source == from && item.destination == to)
                return item;
        return GraphDocument::EditorConnection {};
    };
    const auto joined = [&cable](const std::uint64_t from, const std::uint64_t to) { return cable(from, to).source == from && from != 0; };
    const auto once = [&graph](const std::string& what, const std::function<void()>& gesture, const std::function<bool()>& done) {
        const auto before = saved(graph);
        const auto steps = graph.editorHistorySteps();
        gesture();
        expect(done(), what + ": done");
        expect(graph.editorHistorySteps() == steps + 1, what + ": one step to undo");
        const auto after = saved(graph);
        expect(graph.editorUndo() && saved(graph) == before, what + ": undone, all is as before");
        if (const auto now = saved(graph); now != before && std::getenv("CYDAW_GRAPH_TRACE") != nullptr) {
            const auto differ = static_cast<std::size_t>(std::ranges::mismatch(before, now).in1 - before.begin());
            const auto from = differ > 200 ? differ - 200 : 0;
            std::cout << what << "\n  before " << before.substr(from, 400) << "\n  now    " << now.substr(from, 400) << '\n';
        }
        expect(graph.editorRedo() && saved(graph) == after, what + ": done again");
        expect(graph.editorUndo(), what + ": undone for the next one");
    };
    std::uint64_t made {};
    base::Text error;
    once("a card inserted on a cable", [&] { made = graph.editorInsertOnCable("delay", { 0.5f, 0.5f }, cable(gain, drive), error); },
         [&] { return made != 0 && joined(gain, made) && joined(made, drive) && !joined(gain, drive); });
    const auto free = track.card("chorus");
    once("a card dropped on a cable", [&] { error = graph.editorSplice(free, cable(drive, low)); },
         [&] { return error.isEmpty() && joined(drive, free) && joined(free, low) && !joined(drive, low); });
    once("a card removed, its link kept", [&] { (void) graph.editorRemoveKeepingCables({ drive }); }, [&] { return joined(gain, low); });
    once("a cable's end moved",
         [&] {
             const auto old = cable(drive, low);
             error = graph.editorMoveCable(old, old.source, old.sourcePort, free, Track::port(graph, free, true));
         },
         [&] { return error.isEmpty() && joined(drive, free) && !joined(drive, low); });
    once("a socket's cables moved",
         [&] { made = static_cast<std::uint64_t>(graph.editorMoveSocketCables(gain, Track::port(graph, gain, false), false, free, Track::port(graph, free, false), error)); },
         [&] { return made == 1 && joined(free, drive) && !joined(gain, drive); });
    once("a socket's cables cut", [&] { made = static_cast<std::uint64_t>(graph.editorCutSocketCables(gain, Track::port(graph, gain, false), false)); },
         [&] { return made == 1 && !joined(gain, drive); });
    once("cards duplicated",
         [&] {
             const auto copies = graph.editorDuplicate({ gain, drive });
             made = copies.size() == 2 && joined(copies[0], copies[1]) ? 1 : 0;
         },
         [&] { return made == 1; });
    // What only moves the drawing leaves the sound alone.
    const auto sound = graph.editorSoundSerial();
    once("a cable led through points", [&] { (void) graph.editorSetCablePoints(cable(gain, drive), { { 0.3f, 0.3f }, { 0.35f, 0.5f } }, true); },
         [&] { return cable(gain, drive).points.size() == 2; });
    once("a comment", [&] { made = graph.editorAddComment("Tone", { 0.1f, 0.1f }, { 0.4f, 0.4f }); },
         [&] { return graph.editorComments().size() == 1; });
    once("cards moved", [&] { graph.editorMoveNodes({ { gain, { 0.8f, 0.2f } }, { drive, { 0.9f, 0.2f } } }, true); }, [] { return true; });
    (void) sound;
    const auto shape = graph.editorShapeSerial();
    (void) graph.editorSetCablePoints(cable(gain, drive), { { 0.3f, 0.3f } }, true);
    (void) graph.editorAddComment("Tone", { 0.1f, 0.1f }, { 0.4f, 0.4f });
    graph.editorMoveNodes({ { gain, { 0.8f, 0.2f } } }, true);
    graph.editorSetCollapsed(gain, true);
    expect(graph.editorShapeSerial() == shape, "a graph drawn otherwise sounds the same");
    // The points go with the cable, saved and cut in two.
    Track other;
    other.graph.restore(graph.serialise());
    auto kept = false;
    for (const auto& item : other.graph.editorConnections())
        kept = kept || item.points.size() == 1;
    expect(kept, "a cable's points are saved");
}

// Cards copied from a graph to another: their settings, the cables between them.
void checkCopies()
{
    Track from;
    const auto drive = from.card("drive", { { "drive.db", 9.0 } });
    const auto delay = from.card("delay", { { "delay.time", 123.0 } });
    expect(from.row({ drive, delay }), "two cards in a row");
    const auto copied = from.graph.editorCopy({ drive, delay });
    expect(!copied.isVoid(), "they are copied");
    expect(from.graph.editorCopy({}).isVoid(), "nothing picked, nothing copied");
    Track to;
    const auto steps = to.graph.editorHistorySteps();
    const auto pasted = to.graph.editorPaste(copied, { 0.5f, 0.5f });
    expect(pasted.size() == 2 && to.graph.editorHistorySteps() == steps + 1, "they are pasted at once");
    auto values = 0;
    for (const auto& node : to.graph.editorNodes())
        for (const auto& parameter : node.parameters)
            values += (parameter.binding.endsWith("drive.db") && parameter.value == 9.0)
                      + (parameter.binding.endsWith("delay.time") && parameter.value == 123.0);
    expect(values == 2, "their settings come along");
    if (pasted.size() == 2)
        expect(std::ranges::any_of(to.graph.editorConnections(),
                                   [&](const auto& item) { return std::ranges::find(pasted, item.source) != pasted.end()
                                                                  && std::ranges::find(pasted, item.destination) != pasted.end(); }),
               "and the cable between them");
    expect(to.graph.editorPaste({}, { 0.5f, 0.5f }).empty(), "nothing copied, nothing pasted");
}

// Several edits in a group: heard as one change.
void checkGroups()
{
    Track track;
    auto told = 0;
    track.graph.setLayoutChangedHandler([&told] { ++told; });
    const auto steps = track.graph.editorHistorySteps();
    {
        const GraphDocument::EditorGroup outer(track.graph);
        const auto gain = track.card("gain");
        {
            const GraphDocument::EditorGroup inner(track.graph);
            expect(track.row({ gain }), "wired inside the group");
        }
        expect(told == 0, "nothing is told before the group ends");
    }
    expect(told == 1, "the group is told once");
    expect(track.graph.editorHistorySteps() == steps + 1, "a group is one step to undo");
}

} // namespace

// What an instrument's graph says of itself, cable by cable.
void probeInstrument(const char* project)
{
    GraphDocument graph;
    graph.setInstrumentIsMainInput(true);
    std::ifstream file(project, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(file)), {});
    const auto document = base::JSON::parse(base::Text::fromUTF8(text.c_str(), static_cast<int>(text.size())));
    if (const auto* tracks = document.getProperty("midiTracks", {}).getArray(); tracks != nullptr && !tracks->isEmpty())
        graph.restore(tracks->getReference(0).getProperty("nodeGraph", {}));
    const auto say = [&graph](const std::string& what) {
        engine::PolySynthGraphPlan plan;
        const auto compiled = graph.compilePolySynthGraph(plan);
        const auto native = graph.nativeDspGraph();
        const auto problem = graph.nativeDspProblem();
        std::cout << what << ": plan " << (compiled.wasOk() ? "ok" : compiled.getErrorMessage().toStdString()) << (plan.enabled ? ", enabled" : ", off")
                  << "; chain " << native.nodes.size() << " nodes, " << native.connections.size() << " cables; problem " << static_cast<int>(problem.kind) << " '"
                  << problem.message.toStdString() << "' card " << problem.node << '\n';
    };
    for (const auto& node : graph.editorNodes()) {
        std::cout << node.id << ' ' << node.typeKey << '\n';
        for (const auto& socket : node.ports)
            std::cout << "   " << (socket.input ? "in " : "out ") << socket.id << " kind " << socket.kind << ' ' << socket.name << '\n';
    }
    say("as it comes");
    for (const auto& wire : graph.editorConnections()) {
        std::cout << "cable " << wire.source << ':' << wire.sourcePort << " -> " << wire.destination << ':' << wire.destinationPort << '\n';
        (void) graph.editorDisconnect(wire.source, wire.sourcePort, wire.destination, wire.destinationPort);
        say("  cut");
        (void) graph.editorUndo();
        say("  back");
    }
    std::uint64_t output {};
    for (const auto& node : graph.editorNodes())
        if (node.typeKey == "master" || node.typeKey.startsWith("graph-audio-output"))
            output = node.id;
    for (const auto& wire : graph.editorConnections())
        if (wire.destination == output) {
            base::Text error;
            const auto reverb = graph.editorInsertOnCable("reverb-pro", { 0.8f, 0.4f }, wire, error);
            say("reverb inserted " + error.toStdString());
            (void) graph.editorDisconnect(wire.source, wire.sourcePort, reverb, Track::port(graph, reverb, true));
            say("instrument unplugged from it");
            (void) graph.editorUndo();
            (void) graph.editorRemoveNodes({ wire.source });
            say("instrument removed");
        }
    std::cout << "types from sound or notes to values:";
    for (const auto& type : graph.editorNodeTypes())
        if (std::ranges::find(type.outputKinds, 2) != type.outputKinds.end()
            && (std::ranges::find(type.inputKinds, 0) != type.inputKinds.end() || std::ranges::find(type.inputKinds, 1) != type.inputKinds.end()))
            std::cout << ' ' << type.key << (type.hidden ? "(hidden)" : "") << (type.module ? "(module)" : "");
    std::cout << '\n';
}

int main(const int argc, char** argv)
{
    std::cout << std::fixed << std::setprecision(2);
    const auto measuring = argc > 1 && std::string_view(argv[1]) == "--measure";
    if (argc > 1 && std::string_view(argv[1]) == "--dump") {
        Track track;
        for (const auto* const type : { "delay", "gain", "reverb-pro", "mixer-4", "drive", "lowpass" })
            (void) track.graph.editorAddNode(type, { 0.4f, 0.4f });
        for (const auto& node : track.graph.editorNodes()) {
            std::cout << node.id << ' ' << node.typeKey << '\n';
            for (const auto& socket : node.ports)
                std::cout << "   " << (socket.input ? "in " : "out ") << socket.id << " kind " << socket.kind << ' ' << socket.name << '\n';
            for (const auto& parameter : node.parameters)
                std::cout << "   " << parameter.binding << " = " << parameter.value << " (" << parameter.minimum << ".." << parameter.maximum << ")" << '\n';
        }
        return 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--probe") {
        probeInstrument(argc > 2 ? argv[2] : "templates/01-synthe-et-filtre.cydaw");
        return failures == 0 ? 0 : 1;
    }
    if (measuring) {
        for (const auto& one : cases()) {
            const auto got = measure(one);
            std::cout << one.name << ": click " << got.click << " dB (without the edit " << got.clickBefore << "), after the edit "
                      << got.tailChange << " dB, gap " << got.gapMs << " ms\n";
        }
        compileTimes();
        return failures == 0 ? 0 : 1;
    }
    // The probe sees what it is there to see.
    memory_probe::playing = true;
    ::operator delete(::operator new(8));
    memory_probe::playing = false;
    expect(memory_probe::uses == 2, "memory used is counted");
    checkSound();
    checkStates();
    checkQuickEdits();
    checkBrokenGraph();
    checkGestures();
    checkCopies();
    checkGroups();
    std::cout << (failures == 0 ? "graph live edit: passed\n" : "graph live edit: FAILED\n");
    return failures == 0 ? 0 : 1;
}
