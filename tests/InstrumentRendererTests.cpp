#include "GraphPolySynthRenderer.h"
// The exported plug-in's processor, whatever its format: this program stands
// for the project an export generates.
#include "../src/native_plugin/NativeProcessor.cpp"
#include <cydaw/audio/FiniteGuard.h>
#include <chrono>
#include <iostream>
#include <stdexcept>
using namespace cydaw;
void require(bool okay, const char *message) {
  if (!okay)
    throw std::runtime_error(message);
}
engine::PolySynthGraphPlan sine() {
  engine::PolySynthGraphPlan p;
  p.enabled = true;
  p.waveform = engine::PolyOscillatorWaveform::sine;
  p.oscillatorLevel = .15f;
  p.attackSeconds = .0001f;
  p.decaySeconds = .0001f;
  p.sustainLevel = 1;
  p.releaseSeconds = .005f;
  return p;
}
int crossings(const audio::SampleBuffer<float> &samples) {
  int count = 0;
  for (int i = 65; i < samples.getNumSamples(); ++i)
    if (samples.getSample(0, i - 1) <= 0 && samples.getSample(0, i) > 0)
      ++count;
  return count;
}
// ---- The exported processor ----
engine::PolySynthGraphPlan exportedPlan;
engine::NativeDspNodeKind exportedEffect = engine::NativeDspNodeKind::passthrough;
bool exportedSynth = true;
// An LFO on the song's quarter notes moves its gain.
bool exportedLfo = false;
namespace cydaw::native {
// Its bundle's Resources folder: no file there unless a test puts one.
std::filesystem::path exportedResources;
std::string exportedVoice;
std::filesystem::path findResource(const std::string &name) {
  const auto file = exportedResources / name;
  std::error_code error;
  return !exportedResources.empty() && std::filesystem::is_regular_file(file, error) ? file : std::filesystem::path{};
}
Definition makeDefinition() {
  Definition d;
  d.voiceAssets = exportedVoice;
  d.synth = d.acceptsMidi = exportedSynth;
  d.buses = {{"Out", 2, false}};
  if (!exportedSynth)
    d.buses.push_back({"In", 2, true});
  ParameterDefinition gain;
  gain.id = 1;
  gain.key = gain.binding = "card3.gain.db";
  gain.node = 3;
  gain.minimum = -60;
  gain.maximum = 12;
  d.parameters = {gain};
  if (const auto *effect = engine::effectForKind(exportedEffect))
    for (const auto &known : effect->parameters) {
      ParameterDefinition p;
      p.id = uint32_t(d.parameters.size()) + 1;
      p.key = p.binding = "card2." + std::string(known.suffix);
      p.node = 2;
      p.minimum = known.minimum;
      p.maximum = known.maximum;
      p.initial = known.defaultValue;
      d.parameters.push_back(p);
    }
  return d;
}
engine::NativeDspGraph makeAudioGraph() {
  engine::NativeDspGraph g;
  engine::NativeDspNode effect{2, exportedEffect};
  if (const auto *known = engine::effectForKind(exportedEffect))
    engine::applyEffectDefaults(*known, effect.parameters);
  g.nodes = {{1, engine::NativeDspNodeKind::input}, effect,
             {3, engine::NativeDspNodeKind::gain},
             {4, engine::NativeDspNodeKind::output}};
  g.connections = {{1, 2}, {2, 3}, {3, 4}};
  g.outputNodeId = 4;
  if (exportedLfo) {
    engine::NativeDspNode lfo{5, engine::NativeDspNodeKind::modLfo};
    const auto *known = engine::effectForKind(lfo.kind);
    engine::applyEffectDefaults(*known, lfo.parameters);
    if (const auto *sync = engine::effectParameter(*known, "sync"))
      engine::setEffectValue(lfo.parameters, *sync, 5);
    g.nodes.push_back(lfo);
    g.modulations = {{5, 3, 1, 2, "gain-db", 1, .25f, -120, 24}};
  }
  return g;
}
engine::PolySynthGraphPlan makeInstrumentPlan() {
  return exportedSynth ? exportedPlan : engine::PolySynthGraphPlan{};
}
} // namespace cydaw::native
struct Exported {
  native::NativeProcessor processor;
  std::vector<float> heard;
  double beats{}, bpm{120};
  bool playing{};
  float input{};
  explicit Exported(int block = 512) {
    require(processor.prepare(48000, block), "the exported processor prepares");
  }
  // Plays `frames` in blocks of `block`, `events` in the first one.
  void play(int frames, std::vector<engine::MidiEffectEvent> events = {},
            int block = 512) {
    std::vector<float> left(size_t(block), input), right(size_t(block), input);
    for (int done = 0; done < frames; done += block) {
      std::fill(left.begin(), left.end(), input);
      std::fill(right.begin(), right.end(), input);
      float *channels[]{left.data(), right.data()};
      const native::NativeBlock::Bus bus{channels, 2};
      native::NativeBlock data;
      if (!exportedSynth)
        data.inputs = {&bus, 1};
      data.output = channels;
      data.channels = 2;
      data.frames = std::min(block, frames - done);
      data.clock.beatsPerMinute = bpm;
      data.clock.playing = playing;
      data.clock.quarterNotes = beats;
      if (done == 0)
        data.midi = events;
      require(processor.process(data), "the exported processor plays");
      heard.insert(heard.end(), left.begin(), left.begin() + data.frames);
    }
  }
  // Its pitch over the last `count` frames.
  double hertz(size_t count) const {
    int crossings = 0;
    size_t first = 0, last = 0;
    for (size_t i = heard.size() - count + 1; i < heard.size(); ++i)
      if (heard[i - 1] <= 0 && heard[i] > 0) {
        if (crossings++ == 0)
          first = i;
        last = i;
      }
    return crossings > 1 ? (crossings - 1) * 48000.0 / double(last - first) : 0;
  }
  float steepest(size_t from) const {
    float step = 0;
    for (size_t i = from; i < heard.size(); ++i)
      step = std::max(step, std::abs(heard[i] - heard[i - 1]));
    return step;
  }
  float loudest(size_t count) const {
    float peak = 0;
    for (size_t i = heard.size() - count; i < heard.size(); ++i)
      peak = std::max(peak, std::abs(heard[i]));
    return peak;
  }
};
engine::MidiEffectEvent event(int status, int a, int b, int at = 0) {
  engine::MidiEffectEvent e;
  e.status = uint8_t(status);
  e.data1 = uint8_t(a);
  e.data2 = uint8_t(b);
  e.offset = uint32_t(at);
  return e;
}
double noteHertz(double note) { return 440 * std::pow(2, (note - 69) / 12); }
bool near(double value, double expected) {
  return std::abs(value / expected - 1) < .004;
}
void exportedInstrumentPlaysAsInCyDaw() {
  exportedPlan = sine();
  exportedPlan.attackSeconds = .005f;
  exportedPlan.filterCutoffHz = 20000;
  // One note at a time: the note still held comes back when the last one
  // is let go.
  for (int mode : {1, 2}) {
    exportedPlan.voiceMode = mode;
    Exported mono;
    mono.play(9600, {event(0x90, 57, 100)});
    require(near(mono.hertz(4800), noteHertz(57)), "a mono export plays its note");
    mono.play(9600, {event(0x90, 64, 100)});
    require(near(mono.hertz(4800), noteHertz(64)), "a mono export takes the next note");
    mono.play(9600, {event(0x80, 64, 0)});
    require(near(mono.hertz(4800), noteHertz(57)), "a mono export goes back to the held note");
    mono.play(9600, {event(0x80, 57, 0)});
    require(mono.loudest(4800) < 1e-4f, "a mono export falls silent with its last key");
    // A sine at .15 climbs by .0065 a sample at 330 Hz.
    require(mono.steepest(2400) < .012f, "a mono export goes from note to note without a click");
  }
  exportedPlan.voiceMode = 0;
  exportedPlan.voiceCount = 1;
  Exported single;
  single.play(9600, {event(0x90, 57, 100)});
  single.play(9600, {event(0x90, 64, 100, 77)});
  require(single.steepest(2400) < .012f, "an export's stolen voice does not click");
  exportedPlan.voiceCount = 8;

  // Every channel's wheel bends its own notes, by two semitones here; a
  // Prisme's by its setting.
  Exported bent;
  bent.play(9600, {event(0xe0, 127, 127), event(0x90, 69, 100)});
  require(near(bent.hertz(4800), noteHertz(71)), "the wheel bends an export up by two semitones");
  bent.play(9600, {event(0xe0, 0, 64)});
  require(near(bent.hertz(4800), noteHertz(69)), "the wheel at rest gives the note back");
  Exported other;
  other.play(9600, {event(0xe4, 0, 0), event(0x94, 69, 100)});
  require(near(other.hertz(4800), noteHertz(67)), "another channel's wheel bends as far");
  exportedPlan.waveform = engine::PolyOscillatorWaveform::prism;
  exportedPlan.prismValues[size_t(engine::prism::voiceBase + engine::prism::voiceBendRange)] = 12;
  exportedPlan.prismTables = engine::prism::resolveTables(exportedPlan.prismValues, {});
  const auto period = [](const Exported &sound) {
    // Where it looks most like itself: its waveform crosses zero as it likes.
    const auto from = sound.heard.size() - 9000;
    double best = -1e30;
    int found = 0;
    for (int lag = 60; lag <= 500; ++lag) {
      double product = 0;
      for (size_t i = from; i + 500 < sound.heard.size(); ++i)
        product += double(sound.heard[i]) * sound.heard[i + size_t(lag)];
      if (product > best * 1.02) {
        best = product;
        found = lag;
      }
    }
    return found;
  };
  Exported prism;
  prism.play(14400, {event(0x90, 57, 100)});
  const auto rest = period(prism);
  prism.play(14400, {event(0xe0, 127, 127)});
  const auto up = period(prism);
  if (std::abs(double(rest) / up - 2) >= .03)
    std::cerr << "Prisme's period " << rest << " then " << up << '\n';
  require(std::abs(double(rest) / up - 2) < .03, "a Prisme's wheel bends by its own range");
  exportedPlan = sine();
}
// A sampler's samples are all there at the first block (an offline export
// plays it at once); without its file, the plug-in says so and looks again.
void exportedSamplesAreThereFromTheFirstNote() {
  const auto folder = std::filesystem::temp_directory_path() /
                      ("cydaw-exported-voice-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(folder);
  exportedPlan = sine();
  exportedPlan.waveform = engine::PolyOscillatorWaveform::sampler;
  exportedPlan.oscillatorLevel = 1;
  exportedPlan.filterCutoffHz = 20000;
  exportedPlan.samplerValues = engine::defaultSamplerValues();
  native::exportedResources = folder;
  native::exportedVoice = "Voice.cyvoice";
  {
    Exported missing;
    missing.play(4800, {event(0x90, 60, 100)});
    require(missing.loudest(4800) == 0, "an export without its samples is silent");
    require(missing.processor.notice().find("Voice.cyvoice") != std::string::npos, "it says which file is missing");
    // Thirty seconds of a long note, far more than a head: read whole.
    engine::SamplerMap map;
    engine::SamplerZone zone;
    zone.sample = std::make_shared<engine::SampleData>();
    zone.sample->path = "Long.wav";
    zone.sample->channels = 1;
    zone.sample->sampleRate = 48000;
    zone.sample->frames = 48000 * 30;
    for (std::int64_t i = 0; i < zone.sample->frames; ++i)
      zone.sample->pcm.push_back(std::int16_t(std::lround(12000 * std::sin(double(i) * .05))));
    zone.sample->ready = true;
    zone.rootNote = 60;
    map.zones = {zone};
    std::ofstream out(folder / "Voice.cyvoice", std::ios::binary);
    std::string error;
    require(engine::writeVoiceAssets(out, &map, [](const auto &sample) { return sample; }, nullptr, error),
            "the voice data is written");
    out.close();
    require(missing.processor.prepare(48000, 512) && missing.processor.notice().empty(),
            "its file put back, the next start finds it");
    missing.heard.clear();
    missing.play(4800, {event(0x90, 60, 100)});
    require(missing.loudest(4800) > .01f, "and it plays");
  }
  Exported first;
  first.play(512, {event(0x90, 60, 100)});
  require(first.loudest(512) > .01f, "the first note sounds in the first block");
  // As fast as it can, to the end of the sample: nothing is waited for.
  first.play(48000 * 29);
  require(first.loudest(4800) > .01f, "a long sample plays whole, faster than real time");
  native::exportedVoice.clear();
  native::exportedResources.clear();
  exportedPlan = sine();
  std::error_code error;
  std::filesystem::remove(folder / "Voice.cyvoice", error);
  std::filesystem::remove(folder, error);
}
void exportedSoundIsTheSameInAnyBlock() {
  exportedPlan = sine();
  const auto played = [](int block) {
    Exported e;
    e.play(block, {event(0x90, 60, 100, 5), event(0x90, 60, 0, 9), event(0x90, 67, 90, 9)}, block);
    e.play(4096 - block, {}, block);
    return e.heard;
  };
  const auto whole = played(512), small = played(64);
  float apart = 0;
  for (size_t i = 0; i < whole.size(); ++i)
    apart = std::max(apart, std::abs(whole[i] - small[i]));
  require(apart < 1e-5f, "an export plays the same in blocks of 64 and of 512");
}
void exportedClockIsItsHosts() {
  // The host's quarter note, which its tempo changes moved away from the
  // seconds: here the seconds do not even say.
  exportedSynth = false;
  exportedLfo = true;
  const auto levelAt = [](double beat, double bpm) {
    Exported e;
    e.input = .1f;
    e.playing = true;
    e.beats = beat;
    e.bpm = bpm;
    e.play(256, {}, 256);
    return e.heard.back();
  };
  require(levelAt(40.25, 90) > 2 * levelAt(40.75, 90), "a synced LFO of an export follows its host's beat");
  require(std::abs(levelAt(8.25, 60) - levelAt(40.25, 60)) < 1e-4f, "the same beat of a bar sounds the same");
  require(engine::SessionClock::beatAt(1, 60) == 1, "a block's clock ends with it");
  exportedLfo = false;
  exportedSynth = true;
}
void exportedValuesAndLatencyFollow() {
  exportedSynth = false;
  exportedEffect = engine::NativeDspNodeKind::passthrough;
  {
    // A value set is heard, and stays, blocks after.
    Exported e;
    e.input = .5f;
    e.play(4096);
    require(std::abs(e.heard.back() - .5f) < 1e-3f, "an exported effect lets the sound through");
    e.processor.setParameter(1, -20);
    e.play(8192);
    require(std::abs(e.heard.back() - .05f) < 1e-3f, "a value set is heard, and stays");
    e.input = std::numeric_limits<float>::quiet_NaN();
    e.play(512);
    e.input = .5f;
    e.play(1024);
    require(audio::allFinite(e.heard.data(), int(e.heard.size())) && std::abs(e.heard.back() - .05f) < 1e-3f,
            "a broken value sent by the host does not come out, and passes");
  }
  // Every effect, each of its knobs turned all the way: the latency told
  // before a block plays is the one it then plays with.
  int moving = 0;
  for (const auto &effect : engine::effectCatalogue) {
    using Group = engine::EffectGroup;
    if (effect.midi || effect.group == Group::control || effect.group == Group::container)
      continue;
    exportedEffect = effect.kind;
    Exported e;
    auto &p = e.processor;
    for (const auto &parameter : p.definition().parameters) {
      const auto before = p.latency();
      p.setParameter(parameter.id, before == 0 || parameter.initial == parameter.minimum ? parameter.maximum
                                                                                          : parameter.minimum);
      const auto after = p.latency();
      if (after != before) {
        ++moving;
        require(p.movesLatency(parameter.id), "the parameter that moves the latency is known to");
      }
      p.setParameter(parameter.id, parameter.initial);
    }
    e.play(1024);
    require(p.playedLatency() == p.latency(), "the latency told is the one played");
    require(!p.movesLatency(77777), "an unknown parameter moves nothing");
  }
  require(moving > 0, "effects tell their new latency before a block plays");
  exportedEffect = engine::NativeDspNodeKind::passthrough;
  exportedSynth = true;
}
// The same in CyDAW's own preview: voices given over and the wheel.
void previewVoicesGiveWay() {
  app::GraphPolySynthRenderer renderer;
  renderer.prepare(48000);
  auto plan = sine();
  plan.attackSeconds = .005f;
  plan.voiceMode = 1;
  plan.filterCutoffHz = 20000;
  renderer.setPlan(plan);
  midi::EventBuffer events;
  events.addEvent(cyaudio::midiPitchBend(1, 16383), 0);
  events.addEvent(cyaudio::midiNoteOn(1, 57, 127), 0);
  events.addEvent(cyaudio::midiNoteOn(1, 64, 127), 4833);
  events.addEvent(cyaudio::midiNoteOff(1, 64), 9601);
  audio::SampleBuffer<float> samples(2, 19200);
  renderer.render(samples, events, 0, 19200);
  float step = 0;
  for (int i = 2400; i < 19200; ++i)
    step = std::max(step, std::abs(samples.getSample(0, i) - samples.getSample(0, i - 1)));
  require(step < .015f, "one note at a time, without a click");
  int crossings = 0, first = 0, last = 0;
  for (int i = 14400; i < 19200; ++i)
    if (samples.getSample(0, i - 1) <= 0 && samples.getSample(0, i) > 0) {
      if (crossings++ == 0)
        first = i;
      last = i;
    }
  require(crossings > 4 && near((crossings - 1) * 48000.0 / (last - first), noteHertz(59)),
          "the held note comes back, bent by the wheel");
  renderer.release();
}
int main() {
  try {
    app::GraphPolySynthRenderer renderer;
    renderer.prepare(48000);
    renderer.setPlan(sine());
    midi::EventBuffer events;
    require(events.addEvent(cyaudio::midiNoteOn(1, 69, 100), 32),
            "Core note on event");
    events.addEvent(cyaudio::midiController(1, 64, 127), 64);
    events.addEvent(cyaudio::midiNoteOff(1, 69), 128);
    events.addEvent(cyaudio::midiController(1, 64, 0), 512);
    audio::SampleBuffer<float> samples(2, 2048);
    renderer.render(samples, events, 0, 2048);
    require(samples.getMagnitude(0, 32) == 0,
            "sample-accurate native instrument start");
    require(samples.getRMSLevel(0, 256, 128) > .01f,
            "sustain retains released key");
    require(samples.getRMSLevel(0, 1500, 512) < 1e-5f,
            "sustain release finishes voice tail");
    renderer.release();
    renderer.prepare(48000);
    renderer.setPlan(sine());
    events.clear();
    events.addEvent(cyaudio::midiNoteOn(1, 69, 127), 0);
    samples.clear();
    renderer.render(samples, events, 0, 2048);
    const int base = crossings(samples);
    require(base > 14 && base < 22, "native A4 oscillator frequency");
    renderer.release();
    renderer.prepare(48000);
    renderer.setPlan(sine());
    events.clear();
    events.addEvent(cyaudio::midiPitchBend(2, 12288), 0);
    events.addEvent(cyaudio::midiNoteOn(2, 69, 127), 0);
    samples.clear();
    renderer.render(samples, events, 0, 2048);
    const int bent = crossings(samples);
    require(bent >= base * 1.8 && bent <= base * 2.2,
            "channel expression bends the native voice by twelve semitones");
    require(events.rejectedEvents() == 0, "prepared MIDI events are retained");
    renderer.release();
    previewVoicesGiveWay();
    exportedInstrumentPlaysAsInCyDaw();
    exportedSamplesAreThereFromTheFirstNote();
    exportedSoundIsTheSameInAnyBlock();
    exportedValuesAndLatencyFollow();
    exportedClockIsItsHosts();
    std::cout << "Actual native instrument timing, sustain, release, frequency "
                 "and expression passed without JUCE\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
