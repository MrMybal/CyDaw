#include "NativeHostedPlugin.h"
#include <chrono>
#include <cyaudio/plugins/PluginWorker.h>
#include <cydaw/base/LegacyPluginState.h>
#include <cydaw/base/Utilities.h>
#include <iostream>
#include <stdexcept>
#include <thread>
using namespace cydaw;
void require(bool okay, const char *reason) {
  if (!okay)
    throw std::runtime_error(reason);
}
// A VST3 instrument that takes the wheel and the bend on every channel, the
// pedal on the first, and nothing else (ControlledVst3Fixture.cpp).
void controlledVst3(const char *path) {
  namespace controllers = midi::controllers;
  plugins::NativeHostedPlugin plugin;
  base::Text error;
  plugins::NativePluginFormat format(cyaudio::PluginFormat::vst3, "VST3");
  std::vector<std::unique_ptr<plugins::HostedMetadata>> found;
  format.findAllTypesForFile(found, base::Text(path));
  require(!found.empty(), format.lastError.toRawUTF8());
  require(plugin.load(base::File(path), found.front()->descriptiveName, cyaudio::PluginFormat::vst3, "VST3", error), error.toRawUTF8());
  constexpr int frames = 480;
  plugin.setOffline(true);
  const auto began = std::chrono::steady_clock::now();
  plugin.prepareToPlay(48000, frames);
  std::cout << "prepared, its controllers known, in "
            << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count() << " ms\n";

  for (int channel = 1; channel <= 16; ++channel)
    for (int what = 0; what < controllers::count; ++what)
      if (controllers::exists(what))
        require(plugin.takesController(channel, what)
                    == (what == controllers::modulation || what == controllers::pitchBend || (what == controllers::sustain && channel == 1)),
                "it knows what the plug-in takes on each channel");

  audio::SampleBuffer<float> buffer(2, frames);
  cyaudio::PluginTransport time;
  // One block of what is sent, then two for it to come out.
  const auto level = [&](std::initializer_list<midi::Message> sent) {
    auto loudest = 0.f;
    for (int block = 0; block < 4; ++block) {
      midi::EventBuffer events;
      if (block == 0)
        for (const auto &message : sent)
          events.addEvent(message, 0);
      buffer.clear();
      require(plugin.processRealtime(buffer, 0, frames, time, &events) || block == 0, "its block is played");
      if (block == 3)
        loudest = buffer.getMagnitude(0, 0, frames);
    }
    return loudest;
  };
  using midi::Message;
  (void)level({});
  require(std::abs(level({Message::noteOn(1, 60, .8f)}) - .25f) < .002f, "a note sounds");
  require(std::abs(level({Message::controllerEvent(1, 1, 64), Message::controllerEvent(1, 7, 3), Message::controllerEvent(1, 11, 9)})
                   - .25f * 64 / 127) < .002f,
          "the wheel moves it; what it does not take is left out, and stops nothing");
  require(std::abs(level({Message::controllerEvent(3, 1, 127)}) - .25f) < .002f, "on another channel too");
  require(std::abs(level({Message::controllerEvent(1, 64, 127), Message::noteOff(1, 60)}) - .125f) < .002f, "its own pedal holds the note");
  require(level({Message::controllerEvent(1, 64, 0)}) < 1e-6f, "and lets it go");
  // The third channel's pedal is not its own: the host holds the note.
  require(std::abs(level({Message::noteOn(3, 62, .8f), Message::controllerEvent(3, 64, 127), Message::noteOff(3, 62)}) - .25f) < .002f,
          "a pedal it does not take is held by the host");
  require(level({Message::controllerEvent(3, 64, 0)}) < 1e-6f, "and let go by it");
  plugin.releaseResources();
}
int main(int argc, char **argv) {
  if (argc == 3 && std::string_view(argv[1]) == "--cydsp-worker")
    return cyaudio::runPluginWorker(argv[2]);
  try {
    if (argc == 3 && std::string_view(argv[1]) == "--vst3") {
      controlledVst3(argv[2]);
      std::cout << "VST3 controllers passed\n";
      return 0;
    }
    base::MemoryBlock decoded;
    require(base::decodeLegacyStateBytes("3.AIzP", decoded) &&
                decoded.getSize() == 3 &&
                std::memcmp(decoded.getData(), "ABC", 3) == 0,
            "historical six-bit state encoding decodes");
    require(!base::decodeLegacyStateBytes("999999999.A", decoded),
            "oversized legacy state rejected");

    const auto script =
        base::File::getSpecialLocation(base::File::tempDirectory)
            .getNonexistentChildFile("cydaw-native-tempo", ".jsfx");
    struct Cleanup {
      base::File file;
      ~Cleanup() { file.deleteFile(); }
    } cleanup{script};
    require(
        script.replaceWithText("desc:Native tempo "
                               "test\nslider1:-6<-60,12,.1>Gain\n@block\ngain="
                               "tempo/120;\n@sample\nspl0*=gain;spl1*=gain;\n"),
        "test script writes");
    plugins::NativeHostedPlugin plugin;
    base::Text error;
    const auto loaded = plugin.load(script, "jsfx", cyaudio::PluginFormat::jsfx, "JSFX", error);
    require(loaded, error.toRawUTF8());
    cyaudio::PluginTransport time;
    time.hasTempo = true;
    time.tempo = 60;
    plugin.setTransport(&time);
    plugin.prepareToPlay(48000, 480);
    audio::SampleBuffer<float> buffer(2, 480);
    midi::EventBuffer events;
    auto render = [&] {
      for (int ch = 0; ch < 2; ++ch)
        std::fill_n(buffer.getWritePointer(ch), 480, .25f);
      plugin.processBlock(buffer, events);
      return buffer.getMagnitude(0, 0, 480);
    };
    require(std::abs(render() - .125f) < 1e-6f, "JSFX 60 BPM gain");
    time.tempo = 120;
    require(std::abs(render() - .25f) < 1e-6f,
            "JSFX tempo returns to 120 without attenuation");
    // The realtime bridge uses these two nonblocking calls, including variable
    // sizes.
    audio::SampleBuffer<float> shortBlock(2, 17);
    for (int ch = 0; ch < 2; ++ch)
      std::fill_n(shortBlock.getWritePointer(ch), 17, .5f);
    plugin.submitBlock(shortBlock, events);
    plugin
        .pump(); // Reconfiguration must not invalidate the outstanding ticket.
    auto collected = cyaudio::Status::would_block;
    for (int attempt = 0;
         attempt < 500 && collected == cyaudio::Status::would_block;
         ++attempt) {
      collected = plugin.collectBlock(shortBlock, events);
      if (collected == cyaudio::Status::would_block)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    require(collected == cyaudio::Status::ok,
            "variable block returns same ticket");
    for (int ch = 0; ch < 2; ++ch)
      for (int i = 0; i < 17; ++i)
        require(std::abs(shortBlock.getSample(ch, i) - .5f) < 1e-6f,
                "same-cycle samples have no fixed pipeline delay");
    require(plugin.getLatencySamples() == 0,
            "no additional SDK pipeline block");
    base::MemoryBlock state;
    plugin.getStateInformation(state);
    require(state.getSize() > 0, "native script state saves");
    plugin.setStateInformation(state.getData(), int(state.getSize()));
    require(std::abs(render() - .25f) < 1e-6f,
            "script continues after state roundtrip");
    plugin.releaseResources();
    if (argc > 1) {
      plugins::NativeHostedPlugin lv2;
      const auto lv2Loaded = lv2.load(base::File(argv[1]), "urn:cydaw:0x43594457:0x47505253",
                                     cyaudio::PluginFormat::lv2, "LV2", error);
      require(lv2Loaded, error.toRawUTF8());
      require(lv2.getNumPrograms() >= 2, "LV2 presets discovered");
      base::MemoryBlock a, b;
      lv2.getStateInformation(a);
      lv2.setCurrentProgram(1);
      require(lv2.getCurrentProgram() == 1, "LV2 selection tracked");
      lv2.getStateInformation(b);
      require(a != b, "LV2 preset changes native state");
    }
    std::cout << "Native plugin tempo, state and preset contracts passed "
                 "without JUCE\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
