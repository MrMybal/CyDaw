#pragma once
#include "SampleBuffer.h"
#include "Transport.h"
#include <atomic>
#include <cyaudio/sources/AudioTransport.h>
#include <cydaw/base/Thread.h>
namespace cydaw::audio {
struct AudioSourceChannelInfo {
  SampleBuffer<float> *buffer{};
  int startSample{}, numSamples{};
  AudioSourceChannelInfo() = default;
  AudioSourceChannelInfo(SampleBuffer<float> *data, int first, int count)
      : buffer(data), startSample(first), numSamples(count) {}
  explicit AudioSourceChannelInfo(SampleBuffer<float> &data)
      : buffer(&data), numSamples(data.getNumSamples()) {}
  void clearActiveBufferRegion() const noexcept {
    if (buffer)
      buffer->clear(startSample, numSamples);
  }
};
class AudioSource {
public:
  virtual ~AudioSource() = default;
  virtual void prepareToPlay(int maximumFrames, double sampleRate) = 0;
  virtual void releaseResources() = 0;
  virtual void getNextAudioBlock(const AudioSourceChannelInfo &) = 0;
};
class MixerAudioSource final : public AudioSource {
  struct Native;
  std::unique_ptr<Native> native_;

public:
  MixerAudioSource();
  ~MixerAudioSource();
  void addInputSource(AudioSource *, bool deleteWhenRemoved);
  void removeInputSource(AudioSource *);
  void removeAllInputs();
  void prepareToPlay(int, double) override;
  void releaseResources() override;
  void getNextAudioBlock(const AudioSourceChannelInfo &) override;
};
class PositionableAudioSource : public AudioSource {
public:
  virtual void setNextReadPosition(std::int64_t) = 0;
  virtual std::int64_t getNextReadPosition() const = 0;
  virtual std::int64_t getTotalLength() const = 0;
  virtual bool isLooping() const = 0;
  // A transport calls this at each of its blocks, playing or not, before it
  // moves or reads: what was asked of the source takes effect there.
  virtual void takeOrders() {}
  // Where in the last block its position jumped (its loop came back, another
  // sound took over), and to what; none: `at` is negative.
  struct Jump {
    int at = -1;
    std::int64_t to{};
  };
  virtual Jump lastJump() const { return {}; }
  virtual void setLooping(bool) = 0;
};
class ReadAheadScheduler final : public base::Thread {
  struct Registry;
  std::unique_ptr<Registry> registry_;

public:
  struct Task {
    std::mutex lifetime;
    bool active = true;
    virtual ~Task() = default;
    virtual bool fillOne() = 0;
  };
  explicit ReadAheadScheduler(base::Text name);
  ~ReadAheadScheduler() override;
  void add(const std::shared_ptr<Task> &);
  void remove(const std::shared_ptr<Task> &);
  void run() override;
};
// Background cache for application-rendered sources (including custom stretch
// and pitch curves). The callback only borrows prepared pages using bounded
// CAS. Beside what follows the position it keeps ready the start of the places
// it may be sent to (its cues: a loop's start, where the transport is about to
// go), so a jump there has no gap. Asleep it keeps nothing but its cues, and
// gives the rest of its memory back.
class BufferingAudioSource final : public PositionableAudioSource {
  struct Native;
  std::unique_ptr<Native> native_;

public:
  BufferingAudioSource(PositionableAudioSource *, ReadAheadScheduler &,
                       bool ownSource, int readAheadFrames, int channels = 2,
                       bool prefillOnPrepare = true);
  ~BufferingAudioSource() override;
  void prepareToPlay(int maximumFrames, double rate) override;
  void releaseResources() override;
  void getNextAudioBlock(const AudioSourceChannelInfo &) override;
  void setNextReadPosition(std::int64_t) override;
  std::int64_t getNextReadPosition() const override;
  std::int64_t getTotalLength() const override;
  bool isLooping() const override;
  void setLooping(bool) override;
  // Where playback may jump, kept ready until said otherwise (negative: no
  // longer). Any thread but the audio one.
  static constexpr int cueCount = 2;
  void setCue(int slot, std::int64_t position) noexcept;
  // Whether what follows its position is read ahead (yes until said
  // otherwise). Any thread.
  void setAwake(bool) noexcept;
  // `frames` from there are in the cache.
  bool holds(std::int64_t position, int frames) const noexcept;
  bool waitForReady(int frames, int timeoutMs = 2000) const;
  std::uint64_t underruns() const noexcept;
};
// Plays a source from anywhere, at the sample rate given to prepare: orders
// are taken at the start of a block (with a gate, a whole group of them at
// once), the position reported is where the source is, its loop included.
class AudioTransportSource final : public AudioSource {
  struct Native;
  std::unique_ptr<Native> native_;

public:
  AudioTransportSource();
  ~AudioTransportSource();
  void setSource(PositionableAudioSource *, int readAheadFrames = 0,
                 ReadAheadScheduler *scheduler = nullptr,
                 double sourceRateHint = 0, int maximumChannels = 2);
  void prepareToPlay(int maximumFrames, double rate) override;
  void releaseResources() override;
  void getNextAudioBlock(const AudioSourceChannelInfo &) override;
  // Shared by the transports that start, stop and jump together.
  void setGate(const TransportGate *) noexcept;
  // How long what was playing takes to go out at a stop or a jump (0: cut).
  void setFadeFrames(int frames) noexcept;
  void start() noexcept;
  void stop() noexcept;
  // To where the gate's session is, in step with it.
  void join() noexcept;
  bool isPlaying() const noexcept;
  void setPosition(double seconds) noexcept;
  double getCurrentPosition() const noexcept;
  double getLengthInSeconds() const noexcept;
  // Where the block just rendered lies (the audio thread's).
  const BlockTimeline &blockTimeline() const noexcept;
  void setGain(float gain) noexcept;
};
} // namespace cydaw::audio
