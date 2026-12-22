#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cydaw/audio/Sources.h>
#include <limits>
namespace cydaw::audio {
struct ReadAheadScheduler::Registry {
  std::mutex mutex;
  std::vector<std::shared_ptr<Task>> tasks;
};
ReadAheadScheduler::ReadAheadScheduler(base::Text name)
    : base::Thread(std::move(name)), registry_(std::make_unique<Registry>()) {}
ReadAheadScheduler::~ReadAheadScheduler() { stopThread(-1); }
void ReadAheadScheduler::add(const std::shared_ptr<Task> &task) {
  {
    std::lock_guard guard(registry_->mutex);
    registry_->tasks.push_back(task);
  }
  if (!isThreadRunning())
    startThread();
  notify();
}
void ReadAheadScheduler::remove(const std::shared_ptr<Task> &task) {
  if (!task)
    return;
  {
    std::lock_guard guard(task->lifetime);
    task->active = false;
  }
  std::lock_guard guard(registry_->mutex);
  std::erase(registry_->tasks, task);
}
void ReadAheadScheduler::run() {
  while (!threadShouldExit()) {
    std::vector<std::shared_ptr<Task>> tasks;
    {
      std::lock_guard guard(registry_->mutex);
      tasks = registry_->tasks;
    }
    bool work = false;
    for (const auto &task : tasks) {
      if (threadShouldExit())
        break;
      std::lock_guard guard(task->lifetime);
      if (task->active)
        work = task->fillOne() || work;
    }
    if (!work)
      wait(1);
  }
}
struct BufferingAudioSource::Native {
  static constexpr auto nowhere = std::numeric_limits<std::int64_t>::min();
  // Free (0), being read (how many read it) or being filled (-1). Its samples
  // are made when it is filled, and given back when the source sleeps.
  struct Page {
    SampleBuffer<float> samples;
    std::atomic<int> access{};
    std::int64_t first = nowhere;
  };
  struct Cue {
    std::atomic<std::int64_t> wanted{-1};
    std::vector<std::unique_ptr<Page>> pages;
    std::int64_t filled = nowhere; // the scheduler's
  };
  struct Cache final : ReadAheadScheduler::Task {
    PositionableAudioSource *source{};
    std::vector<std::unique_ptr<Page>> pages;
    std::array<Cue, cueCount> cues;
    int frames{}, channels{};
    std::atomic<std::int64_t> position{};
    std::atomic<std::uint64_t> misses{};
    // Asleep, only its cues are kept ready.
    std::atomic<bool> awake{true};
    // The scheduler owns these markers; control invalidation holds
    // Task::lifetime.
    std::int64_t readyFirst = nowhere;

    enum class Fill { there, busy, filled };
    Fill fill(Page &page, std::int64_t target) {
      int free = 0;
      if (!page.access.compare_exchange_strong(free, -1,
                                               std::memory_order_acquire))
        return Fill::busy;
      if (page.first == target) {
        page.access.store(0, std::memory_order_release);
        return Fill::there;
      }
      if (page.samples.getNumSamples() != frames)
        page.samples.setSize(channels, frames);
      source->setNextReadPosition(target);
      source->getNextAudioBlock({&page.samples, 0, frames});
      page.first = target;
      page.access.store(0, std::memory_order_release);
      return Fill::filled;
    }
    // The next page missing among `count` from `first`, filled: true when one
    // was. `complete`: none is missing.
    bool fillAhead(std::int64_t first, std::size_t from, std::size_t to,
                   bool &complete) {
      for (auto ahead = from; ahead < to; ++ahead) {
        const auto target = first + std::int64_t(ahead) * frames;
        switch (fill(*pages[std::size_t(target / frames) % pages.size()],
                     target)) {
        case Fill::filled:
          return true;
        case Fill::busy:
          complete = false;
          break;
        case Fill::there:
          break;
        }
      }
      return false;
    }
    bool fillCue(Cue &cue) {
      const auto wanted = cue.wanted.load(std::memory_order_acquire);
      if (wanted < 0) {
        cue.filled = nowhere;
        return freeOne(cue.pages);
      }
      if (cue.filled == wanted)
        return false;
      const auto first = wanted / frames * frames;
      bool complete = true;
      for (std::size_t ahead = 0; ahead < cue.pages.size(); ++ahead)
        switch (
            fill(*cue.pages[ahead], first + std::int64_t(ahead) * frames)) {
        case Fill::filled:
          return true;
        case Fill::busy:
          complete = false;
          break;
        case Fill::there:
          break;
        }
      if (complete)
        cue.filled = wanted;
      return false;
    }
    bool fillOne() override {
      if (!awake.load(std::memory_order_acquire)) {
        for (auto &cue : cues)
          if (fillCue(cue))
            return true;
        readyFirst = nowhere;
        return freeOne(pages);
      }
      const auto wanted =
          std::max<std::int64_t>(0, position.load(std::memory_order_acquire));
      const auto first = wanted / frames * frames;
      // A complete unchanged window needs no page ownership traffic. Readers
      // do not mutate page contents; seeks and loop changes invalidate this.
      const bool ready = first == readyFirst;
      bool complete = true;
      // What is about to be heard, then where it may jump, then the rest.
      const auto near = std::min<std::size_t>(2, pages.size());
      if (!ready && fillAhead(first, 0, near, complete))
        return true;
      for (auto &cue : cues)
        if (fillCue(cue))
          return true;
      if (ready)
        return false;
      if (fillAhead(first, near, pages.size(), complete))
        return true;
      if (complete)
        readyFirst = first;
      return false;
    }
    // One page's memory given back.
    static bool freeOne(std::vector<std::unique_ptr<Page>> &pages) {
      for (const auto &page : pages) {
        int free = 0;
        if (page->samples.getNumSamples() == 0 ||
            !page->access.compare_exchange_strong(free, -1,
                                                  std::memory_order_acquire))
          continue;
        page->first = nowhere;
        page->samples = SampleBuffer<float>();
        page->access.store(0, std::memory_order_release);
        return true;
      }
      return false;
    }
    void invalidate(Page &page) {
      int free = 0;
      if (page.access.compare_exchange_strong(free, -1,
                                              std::memory_order_acquire)) {
        page.first = nowhere;
        page.access.store(0, std::memory_order_release);
      }
    }
    // The page holding the frames from `first`, taken for reading (its access
    // to give back), or none.
    Page *take(std::int64_t first) const noexcept {
      const auto held = [first](Page &page) {
        auto readers = page.access.load(std::memory_order_relaxed);
        do {
          if (readers < 0)
            return false;
        } while (!page.access.compare_exchange_weak(
            readers, readers + 1, std::memory_order_acquire,
            std::memory_order_relaxed));
        if (page.first == first)
          return true;
        page.access.fetch_sub(1, std::memory_order_release);
        return false;
      };
      if (auto &page = *pages[std::size_t(first / frames) % pages.size()];
          held(page))
        return &page;
      for (const auto &cue : cues) {
        const auto wanted = cue.wanted.load(std::memory_order_acquire);
        if (wanted < 0)
          continue;
        const auto index = (first - wanted / frames * frames) / frames;
        if (index >= 0 && index < std::int64_t(cue.pages.size()) &&
            held(*cue.pages[std::size_t(index)]))
          return cue.pages[std::size_t(index)].get();
      }
      return nullptr;
    }
    bool ready(std::int64_t at, int count) const noexcept {
      while (count > 0) {
        const auto first = at / frames * frames;
        auto *page = take(first);
        if (!page)
          return false;
        page->access.fetch_sub(1, std::memory_order_release);
        const int n = std::min(count, frames - int(at - first));
        count -= n;
        at += n;
      }
      return true;
    }
  };
  std::array<std::atomic<std::int64_t>, cueCount> cuesWanted{-1, -1};
  std::atomic<bool> awake{true};
  PositionableAudioSource *source{};
  std::unique_ptr<PositionableAudioSource> owner;
  ReadAheadScheduler *scheduler{};
  int ahead{}, channels{};
  bool prefill{};
  std::shared_ptr<Cache> cache;
  std::int64_t initial{};
};
BufferingAudioSource::BufferingAudioSource(PositionableAudioSource *source,
                                           ReadAheadScheduler &scheduler,
                                           bool own, int ahead, int channels,
                                           bool prefill)
    : native_(std::make_unique<Native>()) {
  auto &n = *native_;
  n.source = source;
  if (own)
    n.owner.reset(source);
  n.scheduler = &scheduler;
  n.ahead = std::max(1024, ahead);
  n.channels = std::clamp(channels, 1, 64);
  n.prefill = prefill;
}
BufferingAudioSource::~BufferingAudioSource() { releaseResources(); }
void BufferingAudioSource::prepareToPlay(int maximum, double rate) {
  releaseResources();
  auto &n = *native_;
  if (!n.source)
    return;
  n.source->prepareToPlay(maximum, rate);
  auto cache = std::make_shared<Native::Cache>();
  cache->source = n.source;
  cache->position = n.initial;
  cache->frames = std::max(1024, maximum * 2);
  cache->channels = n.channels;
  const int pageCount =
      std::max(4, (n.ahead + cache->frames - 1) / cache->frames);
  for (int page = 0; page < pageCount; ++page)
    cache->pages.push_back(std::make_unique<Native::Page>());
  // A quarter of a second, and the rest of its first page.
  const int held = int(std::ceil(rate * 0.25 / cache->frames)) + 1;
  cache->awake = n.awake.load();
  for (int slot = 0; slot < cueCount; ++slot) {
    auto &cue = cache->cues[std::size_t(slot)];
    for (int page = 0; page < held; ++page)
      cue.pages.push_back(std::make_unique<Native::Page>());
    cue.wanted = n.cuesWanted[std::size_t(slot)].load();
  }
  n.cache = cache;
  n.scheduler->add(cache);
  if (n.prefill)
    waitForReady(std::max(1, maximum));
}
void BufferingAudioSource::releaseResources() {
  auto &n = *native_;
  if (n.cache) {
    n.initial = n.cache->position.load();
    n.scheduler->remove(n.cache);
    n.cache.reset();
    n.source->releaseResources();
  }
}
void BufferingAudioSource::setNextReadPosition(std::int64_t at) {
  auto &n = *native_;
  if (n.cache)
    n.cache->position.store(std::max<std::int64_t>(0, at),
                            std::memory_order_release);
  else
    n.initial = std::max<std::int64_t>(0, at);
}
std::int64_t BufferingAudioSource::getNextReadPosition() const {
  auto &n = *native_;
  auto at = n.cache ? n.cache->position.load() : n.initial;
  const auto length = getTotalLength();
  return isLooping() && length > 0 ? at % length : at;
}
std::int64_t BufferingAudioSource::getTotalLength() const {
  return native_->source ? native_->source->getTotalLength() : 0;
}
bool BufferingAudioSource::isLooping() const {
  return native_->source && native_->source->isLooping();
}
void BufferingAudioSource::setLooping(bool loop) {
  auto &n = *native_;
  if (!n.source)
    return;
  n.source->setLooping(loop);
  if (n.cache) {
    std::lock_guard guard(n.cache->lifetime);
    n.cache->readyFirst = Native::nowhere;
    for (const auto &page : n.cache->pages)
      n.cache->invalidate(*page);
    for (auto &cue : n.cache->cues) {
      cue.filled = Native::nowhere;
      for (const auto &page : cue.pages)
        n.cache->invalidate(*page);
    }
  }
}
void BufferingAudioSource::getNextAudioBlock(
    const AudioSourceChannelInfo &block) {
  block.clearActiveBufferRegion();
  auto &n = *native_;
  auto *cache = n.cache.get();
  if (!cache || !block.buffer || block.numSamples <= 0)
    return;
  auto at = cache->position.load(std::memory_order_acquire);
  int written = 0;
  bool missed = false;
  while (written < block.numSamples) {
    const auto first = at / cache->frames * cache->frames;
    const int offset = int(at - first),
              count =
                  std::min(block.numSamples - written, cache->frames - offset);
    if (auto *page = cache->take(first)) {
      for (int ch = 0;
           ch < std::min(block.buffer->getNumChannels(), cache->channels); ++ch)
        block.buffer->copyFrom(ch, block.startSample + written, page->samples,
                               ch, offset, count);
      page->access.fetch_sub(1, std::memory_order_release);
    } else
      missed = true;
    written += count;
    at += count;
  }
  cache->position.store(at, std::memory_order_release);
  if (missed)
    cache->misses.fetch_add(1, std::memory_order_relaxed);
}
void BufferingAudioSource::setCue(int slot, std::int64_t at) noexcept {
  auto &n = *native_;
  if (slot < 0 || slot >= cueCount)
    return;
  at = std::max<std::int64_t>(-1, at);
  n.cuesWanted[std::size_t(slot)].store(at, std::memory_order_relaxed);
  if (n.cache)
    n.cache->cues[std::size_t(slot)].wanted.store(at,
                                                  std::memory_order_release);
}
void BufferingAudioSource::setAwake(bool awake) noexcept {
  auto &n = *native_;
  n.awake.store(awake, std::memory_order_relaxed);
  if (n.cache && n.cache->awake.load(std::memory_order_relaxed) != awake)
    n.cache->awake.store(awake, std::memory_order_release);
}
bool BufferingAudioSource::holds(std::int64_t at, int frames) const noexcept {
  auto &n = *native_;
  return n.cache && n.cache->ready(std::max<std::int64_t>(0, at), frames);
}
bool BufferingAudioSource::waitForReady(int frames, int timeout) const {
  auto &n = *native_;
  if (!n.cache)
    return false;
  const auto end = std::chrono::steady_clock::now() +
                   std::chrono::milliseconds(std::max(0, timeout));
  do {
    if (n.cache->ready(n.cache->position.load(std::memory_order_acquire),
                       frames))
      return true;
    base::Thread::sleep(1);
  } while (std::chrono::steady_clock::now() < end);
  return false;
}
std::uint64_t BufferingAudioSource::underruns() const noexcept {
  return native_->cache ? native_->cache->misses.load(std::memory_order_relaxed)
                        : 0;
}
} // namespace cydaw::audio
