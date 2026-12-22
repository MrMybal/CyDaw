#include <algorithm>
#include <cmath>
#include <cydaw/audio/Sources.h>
#include <mutex>
#include <stdexcept>
namespace cydaw::audio {
struct AudioTransportSource::Native {
  // The source and what is prepared for it: changed by the control thread
  // under this lock, which the audio thread only tries (a block of silence
  // while the source is being replaced, never a wait nor a source gone).
  std::mutex ownership;
  PositionableAudioSource *input{};
  std::unique_ptr<BufferingAudioSource> buffered;
  int channels = 2;
  double rate = 48000;
  int maximumFrames = 512;
  bool configured{}, prepared{};
  TransportControl control;
  std::atomic<float> gain{1};
  std::atomic<std::int64_t> length{};
  int fadeFrames{};
  // The audio thread's.
  SampleBuffer<float> scratch;
  std::int64_t frame{};
  bool running{};
  float lastGain = 1;
  BlockTimeline timeline;

  void prepare() {
    if (!input)
      return;
    input->prepareToPlay(maximumFrames, rate);
    scratch.setSize(channels, maximumFrames);
    frame = std::int64_t(std::llround(control.position() * rate));
    lastGain = gain.load();
    length = std::max<std::int64_t>(0, input->getTotalLength());
    prepared = true;
  }
  void release() {
    if (prepared && input)
      input->releaseResources();
    prepared = false;
    scratch.setSize(0, 0);
  }
  // `count` frames from `frame`, added into `block` from `offset`, the level
  // going from one gain to another. How many were there.
  int add(const AudioSourceChannelInfo &block, int offset, int count,
          float from, float to) {
    if (input->getNextReadPosition() != frame)
      input->setNextReadPosition(frame);
    SampleBuffer<float> view(scratch.getArrayOfWritePointers(), channels,
                             count);
    view.clear();
    input->getNextAudioBlock({&view, 0, count});
    view.applyGainRamp(0, count, from, to);
    for (int ch = 0; ch < std::min(block.buffer->getNumChannels(), channels);
         ++ch)
      block.buffer->addFrom(ch, block.startSample + offset, view, ch, 0, count);
    return count;
  }
};
AudioTransportSource::AudioTransportSource()
    : native_(std::make_unique<Native>()) {}
AudioTransportSource::~AudioTransportSource() { releaseResources(); }
void AudioTransportSource::setSource(PositionableAudioSource *input,
                                     int readAhead,
                                     ReadAheadScheduler *scheduler,
                                     double rateHint, int channels) {
  auto &n = *native_;
  if (input && readAhead > 0 && !scheduler)
    throw std::invalid_argument("A read-ahead scheduler is required");
  std::lock_guard guard(n.ownership);
  n.release();
  n.buffered.reset();
  if (input && readAhead > 0)
    n.buffered = std::make_unique<BufferingAudioSource>(
        input, *scheduler, false, readAhead, channels, true);
  n.input = n.buffered ? n.buffered.get() : input;
  n.channels = std::clamp(channels, 1, 64);
  if (!n.configured && std::isfinite(rateHint) && rateHint > 0)
    n.rate = rateHint;
  n.length = n.input ? std::max<std::int64_t>(0, n.input->getTotalLength()) : 0;
  n.control.play(false);
  n.control.seek(0);
  n.running = false;
  if (n.configured)
    n.prepare();
}
void AudioTransportSource::prepareToPlay(int frames, double rate) {
  auto &n = *native_;
  std::lock_guard guard(n.ownership);
  n.release();
  n.maximumFrames = std::max(1, frames);
  n.rate = std::isfinite(rate) && rate > 0 ? rate : 48000;
  n.configured = true;
  n.prepare();
}
void AudioTransportSource::releaseResources() {
  auto &n = *native_;
  std::lock_guard guard(n.ownership);
  n.configured = false;
  n.release();
}
void AudioTransportSource::setGate(const TransportGate *gate) noexcept {
  native_->control.setGate(gate);
}
void AudioTransportSource::setFadeFrames(int frames) noexcept {
  native_->fadeFrames = std::max(0, frames);
}
void AudioTransportSource::start() noexcept { native_->control.play(true); }
void AudioTransportSource::stop() noexcept { native_->control.play(false); }
bool AudioTransportSource::isPlaying() const noexcept {
  return native_->control.plays();
}
void AudioTransportSource::setPosition(double seconds) noexcept {
  native_->control.seek(seconds);
}
void AudioTransportSource::join() noexcept { native_->control.join(); }
double AudioTransportSource::getCurrentPosition() const noexcept {
  return native_->control.position();
}
double AudioTransportSource::getLengthInSeconds() const noexcept {
  return double(native_->length.load()) / native_->rate;
}
const BlockTimeline &AudioTransportSource::blockTimeline() const noexcept {
  return native_->timeline;
}
void AudioTransportSource::setGain(float gain) noexcept {
  native_->gain = std::isfinite(gain) ? std::max(0.f, gain) : 0;
}
void AudioTransportSource::getNextAudioBlock(
    const AudioSourceChannelInfo &block) {
  block.clearActiveBufferRegion();
  auto &n = *native_;
  if (!block.buffer || block.numSamples <= 0)
    return;
  std::unique_lock guard(n.ownership, std::try_to_lock);
  if (!guard || !n.prepared || !n.input)
    return;
  double seconds{};
  const bool jumps = n.control.takeSeek(seconds);
  const bool was = n.running;
  n.running = n.control.takeOrder(was);
  const float gain = n.gain.load();
  // What it was playing goes out over a few frames, cut neither by a stop
  // nor by a jump; it is heard again from where it stopped.
  if (was && n.fadeFrames > 0 && (jumps || !n.running)) {
    const auto at = n.frame;
    const int tail =
        std::min({n.fadeFrames, n.maximumFrames, block.numSamples});
    n.add(block, 0, tail, n.lastGain, 0);
    n.frame = at;
  }
  n.input->takeOrders();
  if (jumps) {
    n.frame = std::int64_t(std::llround(seconds * n.rate));
    if (const auto total = n.input->getTotalLength(); !n.input->isLooping())
      n.frame = std::min(n.frame, std::max<std::int64_t>(0, total));
  }
  n.timeline = {double(n.frame) / n.rate, n.running ? 1. / n.rate : 0.};
  if (n.running) {
    for (int offset = 0; offset < block.numSamples;) {
      const auto total = n.input->getTotalLength();
      const bool loops = n.input->isLooping() && total > 0;
      if (!loops && n.frame >= total) {
        n.running = false;
        break;
      }
      int count = std::min(n.maximumFrames, block.numSamples - offset);
      if (!loops)
        count = int(std::min<std::int64_t>(count, total - n.frame));
      n.add(block, offset, count, n.lastGain, gain);
      n.lastGain = gain;
      // The source knows its loop: where it is now is where it goes on from.
      const auto now = n.input->getNextReadPosition();
      if (const auto jump = n.input->lastJump(); jump.at >= 0) {
        n.timeline.wrapAt = offset + jump.at;
        n.timeline.wrapTo = double(jump.to) / n.rate;
      } else if (now < n.frame + count && now != n.frame) {
        // Back at its start.
        n.timeline.wrapAt =
            offset + count - int(std::clamp<std::int64_t>(now, 0, count));
        n.timeline.wrapTo = 0;
      }
      n.frame = now == n.frame ? n.frame + count : now;
      offset += count;
    }
    if (!n.input->isLooping() && n.frame >= n.input->getTotalLength())
      n.running = false;
    if (!n.running)
      n.control.ended();
  }
  n.lastGain = gain;
  n.length = std::max<std::int64_t>(0, n.input->getTotalLength());
  n.control.publish(double(n.frame) / n.rate);
}
} // namespace cydaw::audio
