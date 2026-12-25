#include "LoopbackDevice.h"
#include <cydaw/midi/SimulatedPorts.h>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <vector>

namespace cydaw::integration {
namespace {
// The card is pulled out while the file CYDAW_TEST_CARD_OUT names is there.
bool pulledOut() {
  static const auto mark = [] {
#if defined(_MSC_VER)
    char *value = nullptr;
    std::size_t size = 0;
    (void)_dupenv_s(&value, &size, "CYDAW_TEST_CARD_OUT");
    std::filesystem::path path = value != nullptr ? value : "";
    std::free(value);
#else
    const auto *value = std::getenv("CYDAW_TEST_CARD_OUT");
    std::filesystem::path path = value != nullptr ? value : "";
#endif
    return path;
  }();
  std::error_code ignored;
  return !mark.empty() && std::filesystem::exists(mark, ignored);
}

// As a cable from the outputs to the inputs of a sound card: what is made for
// frame n comes back at n + the output's latency + the input's, no sooner than
// the next block, as with a real one.
class LoopbackDevice final : public audio::Device, audio::DeviceCallback {
  std::unique_ptr<audio::Device> clock_;
  audio::DeviceCallback *callback_{};
  audio::ChannelSet inputs_;
  std::array<std::vector<float>, 2> line_;
  std::array<std::vector<float>, 2> back_;
  std::size_t write_{};
  int inputLatency_{}, outputLatency_{};

  void audioDeviceAboutToStart(audio::Device *) override {
    const auto block = getCurrentBufferSizeSamples();
    outputLatency_ = 2 * block + 113;
    inputLatency_ = block + 57;
    for (auto &line : line_)
      line.assign(std::size_t(inputLatency_ + outputLatency_ + 2 * block), 0.f);
    for (auto &back : back_)
      back.assign(std::size_t(std::max(1, block)), 0.f);
    write_ = 0;
    callback_->audioDeviceAboutToStart(this);
  }
  void audioDeviceStopped() override { callback_->audioDeviceStopped(); }
  void audioDeviceError(const base::Text &error) override {
    callback_->audioDeviceError(error);
  }
  void audioDeviceIOCallbackWithContext(
      const float *const *, int, float *const *out, int outs, int frames,
      const audio::DeviceCallbackContext &context) override {
    const auto size = line_[0].size();
    if (frames > int(back_[0].size()))
      return;
    const auto delay = std::size_t(inputLatency_ + outputLatency_);
    std::array<const float *, 2> in{};
    const int wanted = std::min(2, inputs_.countNumberOfSetBits());
    for (int ch = 0; ch < wanted; ++ch) {
      for (int n = 0; n < frames; ++n)
        back_[ch][n] = line_[ch][(write_ + std::size_t(n) + size - delay) % size];
      in[ch] = back_[ch].data();
    }
    if (wanted > 0) {
      std::array<float *, 2> back{back_[0].data(), back_[1].data()};
      if (midi::simulated::synthPlugged())
        for (int ch = 0; ch < wanted; ++ch)
          std::fill_n(back[ch], frames, 0.0f);
      midi::simulated::playSynth(back.data(), wanted, frames,
                                 getCurrentSampleRate(), inputLatency_);
    }
    callback_->audioDeviceIOCallbackWithContext(in.data(), wanted, out, outs,
                                                frames, context);
    for (int ch = 0; ch < 2; ++ch)
      for (int n = 0; n < frames; ++n)
        line_[ch][(write_ + std::size_t(n)) % size] = ch < outs ? out[ch][n] : 0.f;
    write_ = (write_ + std::size_t(frames)) % size;
  }

public:
  explicit LoopbackDevice(std::unique_ptr<audio::Device> clock)
      : Device(clock->getName(), clock->getTypeName()), clock_(std::move(clock)) {}
  ~LoopbackDevice() override { clock_->close(); }
  base::TextList getInputChannelNames() override {
    base::TextList names;
    names.add("Loop 1");
    names.add("Loop 2");
    return names;
  }
  base::TextList getOutputChannelNames() override { return clock_->getOutputChannelNames(); }
  base::Array<double> getAvailableSampleRates() override { return clock_->getAvailableSampleRates(); }
  base::Array<int> getAvailableBufferSizes() override { return clock_->getAvailableBufferSizes(); }
  int getDefaultBufferSize() override { return clock_->getDefaultBufferSize(); }
  base::Text open(const audio::ChannelSet &in, const audio::ChannelSet &out, double rate, int frames) override {
    inputs_ = in;
    return clock_->open({}, out, rate, frames);
  }
  void start(audio::DeviceCallback *callback) override {
    callback_ = callback;
    clock_->start(this);
  }
  void stop() override { clock_->stop(); }
  void close() override { clock_->close(); }
  bool isOpen() override { return clock_->isOpen(); }
  bool isPlaying() override { return !pulledOut() && clock_->isPlaying(); }
  base::Text getLastError() override { return clock_->getLastError(); }
  int getCurrentBufferSizeSamples() override { return clock_->getCurrentBufferSizeSamples(); }
  double getCurrentSampleRate() override { return clock_->getCurrentSampleRate(); }
  int getCurrentBitDepth() override { return 32; }
  audio::ChannelSet getActiveInputChannels() const override { return inputs_; }
  audio::ChannelSet getActiveOutputChannels() const override { return clock_->getActiveOutputChannels(); }
  int getInputLatencyInSamples() override { return inputLatency_; }
  int getOutputLatencyInSamples() override { return outputLatency_; }
};

class LoopbackType final : public audio::DeviceType {
  std::unique_ptr<audio::DeviceType> clock_;

public:
  explicit LoopbackType(std::unique_ptr<audio::DeviceType> clock)
      : DeviceType(clock->getTypeName()), clock_(std::move(clock)) {}
  void scanForDevices() override { clock_->scanForDevices(); }
  // The same names on both sides: one card.
  base::TextList getDeviceNames(bool) const override {
    return pulledOut() ? base::TextList{} : clock_->getDeviceNames(false);
  }
  int getDefaultDeviceIndex(bool) const override { return clock_->getDefaultDeviceIndex(false); }
  int getIndexOfDevice(audio::Device *device, bool) const override {
    return device != nullptr ? getDeviceNames(false).indexOf(device->getName()) : -1;
  }
  bool hasSeparateInputsAndOutputs() const override { return true; }
  audio::Device *createDevice(const base::Text &output, const base::Text &) override {
    std::unique_ptr<audio::Device> clock(clock_->createDevice(output, {}));
    return clock != nullptr ? new LoopbackDevice(std::move(clock)) : nullptr;
  }
};
} // namespace

std::unique_ptr<audio::DeviceType> createLoopbackDeviceType(std::unique_ptr<audio::DeviceType> clock) {
  return std::make_unique<LoopbackType>(std::move(clock));
}
} // namespace cydaw::integration
