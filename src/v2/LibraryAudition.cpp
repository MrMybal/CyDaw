#include "LibraryAudition.h"

#include "Presets.h"
#include "SamplerMapFile.h"
#include "SoundModelFile.h"
#include "Studio.h"
#include "Widgets.h"

#include <cydaw/engine/Containers.h>
#include <cydaw/engine/InstrumentContainers.h>
#include <cydaw/engine/PolySynthGraph.h>

#include <algorithm>
#include <array>

namespace cydaw::v2 {

using cydaw::base::Text;
using library::Kind;
using Controller = app::AudioTrackController;
using What = LibraryCatalog::What;

namespace {

constexpr auto phraseKey = "library.phrase";
constexpr auto materialKey = "library.material";

double nowMs()
{
    return cydaw::base::Time::getMillisecondCounterHiRes();
}

// "F#2" as a MIDI note (C4: 60); -1 when it is not one.
int noteNumber(const Text& text)
{
    if (text.isEmpty())
        return -1;
    static constexpr std::array<int, 7> steps { 9, 11, 0, 2, 4, 5, 7 }; // A to G
    const auto letter = text[0];
    if (letter < 'A' || letter > 'G')
        return -1;
    auto note = steps[static_cast<std::size_t>(letter - 'A')];
    auto at = 1;
    if (text[at] == '#') {
        ++note;
        ++at;
    } else if (text[at] == 'b') {
        --note;
        ++at;
    }
    const auto octave = text.substring(at);
    return octave.isEmpty() ? -1 : (octave.getIntValue() + 1) * 12 + note;
}

struct Line {
    std::vector<Controller::SimulationNote> notes;
    double beats { 4.0 };
    double tail { 3.0 };
};

// What is played to hear an instrument, by what it is: a bass line low down,
// a held chord for a pad, a beat for a kit, a few notes and a chord else.
Line lineFor(const LibraryCatalog::Item& item, const LibraryAudition::Phrase phrase)
{
    Line line;
    const auto add = [&line](const int note, const double start, const double length, const float velocity) {
        line.notes.push_back({ note, start, length, velocity });
    };
    auto low = 0;
    auto high = 127;
    if (const auto dash = item.range.indexOf(Text::fromUTF8("\xe2\x80\x93")); dash > 0) {
        low = std::max(0, noteNumber(item.range.substring(0, dash).trim()));
        const auto top = noteNumber(item.range.substring(dash + 1).trim());
        high = top > low ? top : 127;
    }
    const auto drums = item.branch == "drums";
    const auto kit = drums && (item.what == What::sampled || item.key == "batterie");
    auto root = item.branch == "bass" ? 36 : item.branch == "plucked" && high < 72 ? 40 : item.branch == "pad" ? 48 : 60;
    if (drums)
        root = 36;
    // Inside what its recordings cover: by whole octaves.
    if (!drums) {
        while (root + 12 > high && root - 12 >= low)
            root -= 12;
        while (root < low && root + 12 <= 115)
            root += 12;
    }
    if (phrase == LibraryAudition::Phrase::note) {
        add(root, 0.0, 2.0, 0.8f);
        line.beats = 2.0;
        return line;
    }
    if (phrase == LibraryAudition::Phrase::chord && !drums) {
        for (const auto step : { 0, 3, 7, 10 })
            add(root + step, 0.0, 3.0, 0.72f);
        line.beats = 3.0;
        return line;
    }
    if (kit) {
        // The usual keys of a kit: kick, snare, closed and open hats.
        for (auto step = 0; step < 8; ++step)
            add(step == 7 ? 46 : 42, step * 0.5, 0.25, step % 2 == 0 ? 0.75f : 0.5f);
        for (const auto beat : { 0.0, 1.5, 2.0 })
            add(36, beat, 0.4, 0.9f);
        for (const auto beat : { 1.0, 3.0 })
            add(38, beat, 0.4, 0.85f);
        line.tail = 2.0;
        return line;
    }
    if (drums) {
        for (auto beat = 0; beat < 4; ++beat)
            add(root, beat, 0.5, beat == 0 ? 0.95f : 0.8f);
        line.tail = 2.0;
        return line;
    }
    if (item.branch == "bass") {
        static constexpr std::array<std::array<double, 3>, 6> steps { { { 0, 0.0, 0.9 }, { 0, 1.0, 0.4 }, { 12, 1.5, 0.4 },
                                                                        { 3, 2.0, 0.4 }, { 5, 2.5, 0.4 }, { 7, 3.0, 0.9 } } };
        for (const auto& step : steps)
            add(root + static_cast<int>(step[0]), step[1], step[2], 0.82f);
        return line;
    }
    if (item.branch == "pad" || item.branch == "chains") {
        for (const auto step : { 0, 7, 12, 15 })
            add(root + step, 0.0, 3.8, 0.7f);
        line.tail = 5.0;
        return line;
    }
    if (item.branch == "fx") {
        add(root, 0.0, 3.8, 0.85f);
        line.tail = 5.0;
        return line;
    }
    if (item.branch == "arp") {
        // It plays the notes itself: a chord held.
        for (const auto step : { 0, 3, 7, 12 })
            add(root + step, 0.0, 3.9, 0.8f);
        return line;
    }
    if (item.branch == "lead" || item.branch == "winds" || item.branch == "ensemble") {
        static constexpr std::array<std::array<double, 3>, 5> steps { { { 0, 0.0, 0.95 }, { 3, 1.0, 0.45 }, { 7, 1.5, 0.45 },
                                                                        { 10, 2.0, 0.95 }, { 7, 3.0, 1.0 } } };
        for (const auto& step : steps)
            add(root + static_cast<int>(step[0]), step[1], step[2], 0.8f);
        return line;
    }
    static constexpr std::array<int, 5> run { 0, 3, 7, 10, 12 };
    for (std::size_t step = 0; step < run.size(); ++step)
        if (step < 4)
            add(root + run[step], static_cast<double>(step) * 0.5, 0.45, 0.68f + 0.04f * static_cast<float>(step));
    for (const auto step : { 0, 3, 7, 12 })
        add(root + step, 2.0, 1.8, 0.76f);
    return line;
}

} // namespace

struct LibraryAudition::Built {
    Controller::Audition audition;
    engine::PolySynthGraphPlan plan;
    cydaw::base::File sample; // what an effect works on
};

LibraryAudition::LibraryAudition(Studio& studio) : studio_(studio)
{
    phrase_ = static_cast<Phrase>(std::clamp(static_cast<int>(studio_.samples().setting(phraseKey, 0)), 0, 2));
    material_ = static_cast<Material>(std::clamp(static_cast<int>(studio_.samples().setting(materialKey, 0)), 0, 3));
}

LibraryAudition::~LibraryAudition()
{
    studio_.engine().stopAudition();
    studio_.closeAudition();
}

void LibraryAudition::setPhrase(const Phrase phrase)
{
    if (phrase_ == phrase)
        return;
    phrase_ = phrase;
    studio_.samples().setSetting(phraseKey, static_cast<int>(phrase));
}

void LibraryAudition::setMaterial(const Material material)
{
    if (material_ == material)
        return;
    material_ = material;
    studio_.samples().setSetting(materialKey, static_cast<int>(material));
}

bool LibraryAudition::audible(const Item& item)
{
    return silence(item).isEmpty();
}

Text LibraryAudition::silence(const Item& item)
{
    if (item.kind == Kind::project)
        return ui::Ls("Un projet s'écoute une fois ouvert.", "A project is heard once it is open.");
    if (item.kind == Kind::bank)
        return ui::Ls("Écoutez ses sons un par un.", "Listen to its sounds one by one.");
    if (item.what == What::plugin)
        return ui::Ls("Un plug-in externe s'écoute une fois sur une piste.", "An external plug-in is heard once it is on a track.");
    if (item.instrument
        && (engine::instrument_container::isContainerType(item.key.toStdString())))
        return ui::Ls("Un assemblage d'instruments s'écoute une fois sur une piste.",
                      "A set of instruments is heard once it is on a track.");
    if (!item.instrument && item.kind == Kind::effect && item.branch == "containers")
        return ui::Ls("Un conteneur vide ne change pas le son.", "An empty container does not change the sound.");
    if (!item.instrument
        && (item.branch == "modulators" || item.branch == "technical" || item.key == "midi-monitor"
            || (item.branch == "utility" && item.kind == Kind::effect)))
        return ui::Ls("Rien à entendre : il mesure, il règle ou il sert à construire.",
                      "Nothing to hear: it measures, it sets, or it builds.");
    if (item.missing)
        return item.generated ? ui::Ls("Ses sons ne sont pas encore fabriqués.", "Its sounds are not made yet.")
                              : ui::Ls("Ses sons ne sont pas encore téléchargés.", "Its sounds are not downloaded yet.");
    return {};
}

float LibraryAudition::progress() const
{
    return state_ == State::playing ? static_cast<float>(studio_.engine().auditionProgress()) : 0.0f;
}

void LibraryAudition::fail(const Text& error)
{
    next_.reset();
    state_ = State::failed;
    error_ = error.isNotEmpty() ? error : ui::Ls("Impossible à écouter", "Cannot be heard");
}

void LibraryAudition::stop()
{
    next_.reset();
    studio_.engine().stopAudition();
    if (state_ != State::idle)
        endedAt_ = nowMs();
    state_ = State::idle;
}

void LibraryAudition::play(const Item& item)
{
    auto& engine = studio_.engine();
    if (engine.isSamplePreviewing())
        engine.stopSamplePreview();
    engine.stopAudition();
    id_ = item.id;
    error_.clear();
    next_.reset();
    if (const auto why = silence(item); why.isNotEmpty()) {
        fail(why);
        return;
    }
    const auto started = nowMs();
    Text error;
    studio_.withoutEditing([&] { next_ = build(item, error); });
    buildMs_ = nowMs() - started;
    if (next_ == nullptr) {
        fail(error);
        return;
    }
    state_ = State::loading;
    askedAt_ = nowMs();
    held_ = true;
}

void LibraryAudition::tick()
{
    auto& engine = studio_.engine();
    const auto now = nowMs();
    if (state_ == State::playing) {
        peak_ = engine.takeAuditionPeak();
        loudest_ = std::max(loudest_, peak_);
    }
    if (state_ == State::loading && next_ != nullptr) {
        // The last one fades first (a few milliseconds); a stopped sound card
        // would never let it.
        if (engine.isAuditioning()) {
            if (now - askedAt_ > 1'000.0)
                fail(ui::Ls("La carte son ne tourne pas", "The sound card is not running"));
            return;
        }
        if (next_->plan.sampler != nullptr && !app::SampleStore::instance().waitUntilReady(*next_->plan.sampler, 0)
            && now - askedAt_ < 6'000.0)
            return;
        if (next_->sample != cydaw::base::File())
            if (const auto read = engine.setAuditionSample(next_->sample); read.failed()) {
                fail(read.getErrorMessage());
                return;
            }
        next_->audition.plan = &next_->plan;
        const auto result = engine.startAudition(std::move(next_->audition));
        next_.reset();
        if (result.failed()) {
            fail(result.getErrorMessage());
            return;
        }
        state_ = State::playing;
        peak_ = loudest_ = 0.0f;
        return;
    }
    if (state_ == State::playing && !engine.isAuditioning()) {
        state_ = State::idle;
        endedAt_ = now;
    }
    // Its samples and its graph let go of, some time after.
    if (held_ && state_ != State::playing && state_ != State::loading && !engine.isAuditioning() && now - endedAt_ > 20'000.0) {
        held_ = false;
        engine.clearAudition();
        studio_.closeAudition();
    }
}

std::unique_ptr<LibraryAudition::Built> LibraryAudition::build(const Item& item, Text& error)
{
    const auto midi = item.instrument || item.notes;
    const auto track = Studio::auditionTrack(midi);
    auto& slot = studio_.openAudition(midi);
    auto& graph = slot.graph();
    const auto cardOf = [&graph](const Text& type) -> std::uint64_t {
        for (const auto& node : graph.editorNodes())
            if (node.typeKey == type)
                return node.id;
        return 0;
    };
    const auto failed = [&error](const cydaw::base::Result& result) {
        if (result.failed())
            error = result.getErrorMessage();
        return result.failed();
    };
    // What works on notes is heard through a synth.
    if (item.notes && !item.instrument && failed(studio_.replaceInstrument(track, "opale-instrument")))
        return nullptr;

    switch (item.what) {
    case What::device:
        if (item.instrument) {
            const auto instrument = Studio::instrumentOfCard(item.key);
            if (instrument.isNotEmpty() ? failed(studio_.replaceInstrument(track, instrument)) : failed(studio_.insertDevice(track, item.key)))
                return nullptr;
        } else if (failed(studio_.insertDevice(track, item.key))) {
            return nullptr;
        }
        break;
    case What::sampled:
        if (!studio_.applyInstrument(track, "factory:" + item.key, error))
            return nullptr;
        break;
    case What::mine:
        if (failed(studio_.insertLibraryDevice(track, item.file)))
            return nullptr;
        break;
    case What::preset: {
        const auto state = presets::read({ item.name, item.file, !item.personal }, "device", error);
        if (!state.isObject())
            return nullptr;
        if (const auto instrument = item.instrument ? Studio::instrumentOfCard(item.key) : Text(); instrument.isNotEmpty()) {
            if (failed(studio_.replaceInstrument(track, instrument)))
                return nullptr;
            const auto card = cardOf(item.key);
            if (card == 0 || !studio_.applyDevicePreset(track, card, state, error))
                return nullptr;
        } else if (failed(studio_.addDevicePreset(track, item.key, state, 0))) {
            return nullptr;
        }
        break;
    }
    case What::chain:
        if (item.instrument ? failed(studio_.replaceInstrument(track, item.key)) : failed(studio_.addFactoryChain(track, item.key, 0)))
            return nullptr;
        break;
    case What::myChain: {
        const auto state = presets::read({ item.name, item.file, !item.personal }, "chain", error);
        if (!state.isObject())
            return nullptr;
        if (item.instrument ? !studio_.applyChainPreset(track, state, error)
                            : failed(studio_.addEffectGraph(track, state.getProperty("graph", {}), item.name)))
            return nullptr;
        break;
    }
    case What::model: {
        cydaw::base::Value json;
        if (app::loadSoundModelFile(item.file, json, error) == nullptr || failed(studio_.replaceInstrument(track, "sound-model-synth")))
            return nullptr;
        const auto card = cardOf("sound-model");
        if (card == 0 || !graph.setNodeSoundModel(card, json, error))
            return nullptr;
        break;
    }
    default:
        error = silence(item);
        return nullptr;
    }

    // Nothing plays without its recordings: said, not heard as silence.
    for (const auto& node : graph.editorNodes())
        if (node.typeKey == "sampler" || node.typeKey == "batterie")
            if (const auto missing = studio_.banks().missingFor(graph.nodeSamplerJson(node.id)); !missing.empty()) {
                error = ui::Ls("Il lui manque des sons : ", "It lacks some sounds: ") + ui::sizeText(missing.bytes)
                        + ui::Ls(" à télécharger", " to download");
                return nullptr;
            }

    auto built = std::make_unique<Built>();
    auto& audition = built->audition;
    audition.chain = graph.nativeDspGraph();
    audition.instrument = midi;
    if (midi) {
        if (failed(graph.compilePolySynthGraph(built->plan)))
            return nullptr;
        audition.modulations = graph.editorVoiceModulations();
        auto played = item;
        // Heard through a synth, a note effect works on a chord.
        if (!item.instrument)
            played.branch = "arp";
        auto line = lineFor(played, item.instrument ? phrase_ : Phrase::phrase);
        audition.notes = std::move(line.notes);
        audition.lengthBeats = line.beats;
        audition.tailSeconds = line.tail;
        return built;
    }
    for (const auto& node : graph.editorNodes())
        if (node.typeKey.startsWith("graph-audio-output-")) {
            audition.monoOutput = graph.editorAudioChannels(node.id, 0, true) == 1;
            break;
        }
    auto material = material_;
    if (material == Material::lastSound && !cydaw::base::File::isAbsolutePath(lastSound_))
        material = Material::automatic;
    if (material == Material::automatic)
        material = item.branch == "eq" || item.branch == "creative" || item.key.endsWith("-sim") ? Material::chords : Material::drums;
    audition.lengthBeats = 8.0;
    audition.tailSeconds = item.branch == "space" ? 8.0 : 3.0;
    if (material == Material::lastSound) {
        audition.source = Controller::SimulationSource::sample;
        audition.sourceDb = 0.0f;
        built->sample = cydaw::base::File(lastSound_);
        // As long as the sound is, up to two bars.
        if (const auto* record = studio_.samples().find(lastSound_); record != nullptr && record->length > 0.0)
            audition.lengthBeats = std::clamp(record->length * studio_.engine().tempo() / 60.0, 0.5, 8.0);
    } else {
        audition.source = material == Material::drums ? Controller::SimulationSource::drums : Controller::SimulationSource::chords;
    }
    return built;
}

} // namespace cydaw::v2
