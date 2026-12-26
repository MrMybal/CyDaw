#pragma once
#include <array>
#include <atomic>
#include <bitset>
#include <cyaudio/plugins/Plugin.h>
#include <cydaw/audio/SampleBuffer.h>
#include <cydaw/base/File.h>
#include <cydaw/base/Value.h>
#include <cydaw/midi/Controllers.h>
#include <cydaw/midi/EventBuffer.h>
#include <limits>
namespace cydaw::plugins {
struct HostedMetadata {
  base::Text name, manufacturerName, version, category, pluginFormatName,
      descriptiveName, fileOrIdentifier;
  int numInputChannels{}, numOutputChannels{};
  bool isInstrument{};
  base::Text createIdentifierString() const {
    return pluginFormatName + ":" + descriptiveName;
  }
};
class NativeHostedPlugin;
class NativeParameter {
  friend class NativeHostedPlugin;
  NativeHostedPlugin *owner{};
  // Main-thread text cache, invalidated by value changes or metadata rebuild.
  mutable double textValue_ = std::numeric_limits<double>::quiet_NaN();
  mutable base::Text text_;

public:
  cyaudio::PluginParameter info;
  std::atomic<double> value{};
  std::atomic<double> sent{std::numeric_limits<double>::quiet_NaN()};
  float getValue() const {
    return info.maximum > info.minimum ? float((value.load() - info.minimum) /
                                               (info.maximum - info.minimum))
                                       : 0;
  }
  void setValue(float v) {
    if (std::isfinite(v))
      value = info.minimum +
              std::clamp(double(v), 0., 1.) * (info.maximum - info.minimum);
  }
  void setValueNotifyingHost(float v) { setValue(v); }
  base::Text getName(int count) const {
    return base::Text(info.name).substring(0, count);
  }
  base::Text getLabel() const { return base::Text(info.units); }
  bool isAutomatable() const { return info.automatable && !info.readOnly; }
  bool isDiscrete() const { return info.stepped; }
  bool isBoolean() const {
    return info.stepped && info.maximum - info.minimum == 1;
  }
  base::Text getCurrentValueAsText() const;
};
class NativePluginEditor {
  struct Impl;
  std::unique_ptr<Impl> impl_;

public:
  explicit NativePluginEditor(NativeHostedPlugin &);
  ~NativePluginEditor();
  int getWidth() const;
  int getHeight() const;
  bool nativeInterface() const;
  void setVisible(bool);
  bool isVisible() const;
  void toFront(bool);
  void resize(unsigned, unsigned);
  void closeRequested();
  void refreshParameters();
};
class NativeHostedPlugin {
  friend class NativeParameter;
  friend class NativePluginEditor;
  std::unique_ptr<cyaudio::PluginProvider> provider_;
  cyaudio::PluginInstance plugin_;
  std::vector<std::unique_ptr<NativeParameter>> controls_;
  base::Array<NativeParameter *> parameters_;
  std::vector<cyaudio::AudioBuffer<float>> inputStorage_, outputStorage_;
  std::vector<cyaudio::AudioBlock<const float>> inputs_;
  std::vector<cyaudio::AudioBlock<float>> outputs_;
  cyaudio::PluginEventBuffer events_, result_;
  cyaudio::PluginPrepareOptions options_;
  bool prepared_{}, offline_{}, audioPending_{};
  std::uint64_t audioTicket_{};
  int latency_{}, preset_ = -1;
  const cyaudio::PluginTransport *transport_{};
  NativePluginEditor *editor_{};
  void refreshDescription();
  struct Program {
    base::Text name;
    std::vector<std::uint8_t> state;
  };
  std::vector<Program> programs_;
  int currentProgram_{};
  base::File workerExecutable_;
  void *handoffContext_{};
  void (*handoff_)(void *, bool) noexcept {};
  unsigned controlDepth_{};
  bool polling_{}, deferredEditorControl_{};
  void beginControl();
  void endControl();
  unsigned streamFill_{};
  std::array<std::bitset<128>, 16> heldNotes_;
  std::array<std::bitset<128>, 16> pedalNotes_;
  std::bitset<16> pedals_;
  // Of each channel, the controllers, bend and pressure the plug-in takes
  // (midi::controllers' numbers), and whether it was found out since its
  // description last changed.
  std::array<std::bitset<midi::controllers::count>, 16> controllersTaken_;
  bool controllersKnown_{};
  void learnControllers();

public:
  bool takesController(int channel, int what) const {
    return channel >= 1 && channel <= 16 && midi::controllers::exists(what) &&
           controllersTaken_[std::size_t(channel - 1)].test(std::size_t(what));
  }

private:
  bool streamReady_{};
  cyaudio::PluginTransport streamTransport_;
  std::atomic<std::uint64_t> streamMissed_{};
  std::atomic<int> streamFailure_{};
  void loadLv2Programs(const base::File &);
  void syncValues();
  void flushValues();

public:
  // Main-thread editor/control handoff. The parent owns the audio callback
  // gate.
  class ControlScope final {
    NativeHostedPlugin &owner_;

  public:
    explicit ControlScope(NativeHostedPlugin &owner) : owner_(owner) {
      owner_.beginControl();
    }
    ~ControlScope() { owner_.endControl(); }
    ControlScope(const ControlScope &) = delete;
    ControlScope &operator=(const ControlScope &) = delete;
  };
  void setControlHandoff(void *context,
                         void (*handoff)(void *, bool) noexcept) {
    handoffContext_ = context;
    handoff_ = handoff;
  }
  void resetRealtimePipeline() noexcept;
  HostedMetadata description;
  NativeHostedPlugin();
  ~NativeHostedPlugin();
  void setWorkerExecutable(const base::File &file) { workerExecutable_ = file; }
  bool load(const base::File &, const base::Text &id, cyaudio::PluginFormat,
            const base::Text &format, base::Text &error);
  const base::Text &getName() const { return description.name; }
  void fillInPluginDescription(HostedMetadata &d) const { d = description; }
  const base::Array<NativeParameter *> &getParameters() const {
    return parameters_;
  }
  int getTotalNumInputChannels() const { return description.numInputChannels; }
  int getTotalNumOutputChannels() const {
    return description.numOutputChannels;
  }
  int getLatencySamples() const { return latency_; }
  void setOffline(bool value) { offline_ = value; }
  void setTransport(const cyaudio::PluginTransport *t) { transport_ = t; }
  void prepareToPlay(double, int);
  void releaseResources();
  // Worker event loop: submit once, then poll collect while servicing UI.
  // These operations never wait. The device callback lives in the parent.
  void submitBlock(audio::SampleBuffer<float> &, midi::EventBuffer &);
  cyaudio::Status collectBlock(audio::SampleBuffer<float> &,
                               midi::EventBuffer &);
  // Synchronous convenience for offline validation only, not the realtime loop.
  void processBlock(audio::SampleBuffer<float> &, midi::EventBuffer &);
  // Prepared fixed-latency streaming: no wait, allocation or throw. Partial
  // application blocks share one maximumFrames-sized SDK quantum.
  bool processRealtime(audio::SampleBuffer<float> &, int start, int count,
                       const cyaudio::PluginTransport &,
                       const midi::EventBuffer * = nullptr) noexcept;
  const cyaudio::PluginDescription &ports() const { return *plugin_.description(); }
  cyaudio::PluginSleepInfo sleepInfo() const noexcept { return plugin_.sleepInfo(); }
  std::uint64_t missedBlocks() const noexcept { return streamMissed_.load(); }
  cyaudio::Status realtimeFailure() const noexcept {
    return static_cast<cyaudio::Status>(streamFailure_.load());
  }
  cyaudio::Status pollRequests(std::uint32_t &) noexcept;
  void applyRequests(std::uint32_t);
  void getStateInformation(base::MemoryBlock &);
  void setStateInformation(const void *, int);
  bool hasEditor() const;
  std::unique_ptr<NativePluginEditor> createEditor();
  void pump();
  int getNumPrograms() const;
  int getCurrentProgram() const;
  base::Text getProgramName(int) const;
  void setCurrentProgram(int);
};
base::Text nativeScriptDiagnostics(const base::File &);
class NativePluginFormat {
  cyaudio::PluginFormat format_;
  base::Text name_;

public:
  base::Text lastError;
  NativePluginFormat(cyaudio::PluginFormat format, base::Text name)
      : format_(format), name_(std::move(name)) {}
  void findAllTypesForFile(std::vector<std::unique_ptr<HostedMetadata>> &,
                           const base::Text &);
  std::unique_ptr<NativeHostedPlugin>
  createInstanceFromDescription(const HostedMetadata &, double, int,
                                base::Text &);
};
} // namespace cydaw::plugins
