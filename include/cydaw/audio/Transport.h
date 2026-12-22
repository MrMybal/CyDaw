#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

// What every transport of a session shares: how a command given to several of
// them reaches the audio thread in one block, how one is asked to play and to
// go somewhere without a lock, and where the block being rendered lies on the
// timeline.
namespace cydaw::audio {

// Where each frame of the block being rendered lies on the timeline, in
// seconds, a loop's return in the middle of it included. The audio thread's.
struct BlockTimeline {
    double start {};
    double step {}; // seconds a frame; 0 while stopped
    int wrapAt { std::numeric_limits<int>::max() };
    double wrapTo {};

    [[nodiscard]] double at(const double frame) const noexcept
    {
        return frame < static_cast<double>(wrapAt) ? start + frame * step
                                                   : wrapTo + (frame - static_cast<double>(wrapAt)) * step;
    }
    [[nodiscard]] bool moving() const noexcept { return step > 0.0; }
};

// A block in pieces of one stretch of the timeline each, none longer than
// asked: `each(first frame, count, seconds of the first)`.
template <typename Each>
void overPieces(const BlockTimeline& timeline, const int frames, const int longest, Each&& each)
{
    for (int done = 0; done < frames;) {
        auto count = std::min(std::max(1, longest), frames - done);
        if (done < timeline.wrapAt)
            count = std::min(count, timeline.wrapAt - done);
        each(done, count, timeline.at(done));
        done += count;
    }
}

// A stretch played over and over, in frames.
struct LoopFrames {
    bool on {};
    std::int64_t start {};
    std::int64_t end { 1 };

    [[nodiscard]] static LoopFrames of(const bool on, const double startSeconds, const double endSeconds, const double rate) noexcept
    {
        const auto first = static_cast<std::int64_t>(std::llround(std::max(0.0, startSeconds) * rate));
        return { on, first, std::max(first + 1, static_cast<std::int64_t>(std::llround(std::max(0.0, endSeconds) * rate))) };
    }
    [[nodiscard]] std::int64_t wrapped(const std::int64_t frame) const noexcept
    {
        return on && frame >= end ? start + (frame - end) % (end - start) : frame;
    }
};

// Where the last blocks lay, for what comes out late: a sound that went
// through a chain of so many frames of latency is that far behind the
// transport, the other side of a loop's return or of a jump included. The
// audio thread's.
class TimelineTrail final {
public:
    void follow(const BlockTimeline& block, const int frames) noexcept
    {
        if (frames <= 0)
            return;
        add(frame_, block.start, block.step);
        if (block.wrapAt >= 0 && block.wrapAt < frames)
            add(frame_ + block.wrapAt, block.wrapTo, block.step);
        frames_ = frames;
        frame_ += frames;
    }
    // The last block followed, `late` frames before.
    [[nodiscard]] BlockTimeline behind(const int late) const noexcept
    {
        const auto first = frame_ - frames_ - std::max(0, late);
        auto index = last_;
        for (std::size_t tries = 1; tries < lines_.size() && lines_[index].from > first && lines_[index].from > 0; ++tries)
            index = (index + lines_.size() - 1) % lines_.size();
        const auto& line = lines_[index];
        BlockTimeline block { line.at(first), line.step };
        if (index != last_) {
            const auto& next = lines_[(index + 1) % lines_.size()];
            if (const auto until = next.from - first; until < frames_) {
                block.wrapAt = static_cast<int>(std::max<std::int64_t>(0, until));
                block.wrapTo = next.start;
                block.step = std::max(block.step, next.step);
            }
        }
        return block;
    }

private:
    struct Line {
        std::int64_t from {};
        double start {};
        double step {};
        [[nodiscard]] double at(const std::int64_t frame) const noexcept
        {
            return std::max(0.0, start + static_cast<double>(frame - from) * step);
        }
    };
    void add(const std::int64_t from, const double start, const double step) noexcept
    {
        const auto& line = lines_[last_];
        if (step == line.step && std::abs(start - (line.start + static_cast<double>(from - line.from) * step)) < 1.0e-7)
            return;
        last_ = (last_ + 1) % lines_.size();
        lines_[last_] = { from, start, step };
    }

    std::array<Line, 16> lines_ {};
    std::size_t last_ {};
    std::int64_t frame_ {};
    int frames_ {};
};

// Commands meant together (every track's start, a seek of all of them). The
// control thread gives each the group's serial; the audio thread admits, at
// the start of a block, the groups wholly given by then. A group is never
// split between two blocks, whatever the order the tracks are rendered in.
class TransportGate final {
public:
    // While one lives, what the control thread asks is one group.
    class Together final {
    public:
        explicit Together(TransportGate& gate) noexcept : gate_(gate) { ++gate_.depth_; }
        ~Together()
        {
            if (--gate_.depth_ == 0)
                gate_.committed_.fetch_add(1, std::memory_order_release);
        }
        Together(const Together&) = delete;
        Together& operator=(const Together&) = delete;

    private:
        TransportGate& gate_;
    };

    [[nodiscard]] std::uint64_t serial() const noexcept
    {
        return committed_.load(std::memory_order_relaxed) + (depth_ > 0 ? 1u : 0u);
    }
    // The song's loop, for all that follows the song: it changes between two
    // blocks, for every track at once. The control thread.
    void setLoop(const bool on, const double startSeconds, const double endSeconds) noexcept
    {
        asked_.version.fetch_add(1, std::memory_order_acq_rel); // odd: being written
        asked_.write(on, startSeconds, endSeconds);
        asked_.version.fetch_add(1, std::memory_order_release);
    }
    // The song's place as the current block starts, in seconds, and its loop
    // as the block found it: any thread.
    [[nodiscard]] double session() const noexcept { return session_.load(std::memory_order_relaxed); }
    [[nodiscard]] LoopFrames loop(const double rate) const noexcept
    {
        return LoopFrames::of(taken_.on.load(std::memory_order_relaxed), taken_.start.load(std::memory_order_relaxed),
                              taken_.end.load(std::memory_order_relaxed), rate);
    }

    // ---- The audio thread ----
    // Before any track of the block; then where the block lies on the song,
    // and the frame the session's clock counts as it starts (it goes on over
    // a loop's return).
    void beginBlock() noexcept
    {
        admitted_.store(committed_.load(std::memory_order_acquire), std::memory_order_relaxed);
        // Being changed right now: the next block's.
        const auto version = asked_.version.load(std::memory_order_acquire);
        if ((version & 1u) != 0 || version == taken_.version.load(std::memory_order_relaxed))
            return;
        const auto on = asked_.on.load(std::memory_order_relaxed);
        const auto start = asked_.start.load(std::memory_order_relaxed);
        const auto end = asked_.end.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (asked_.version.load(std::memory_order_relaxed) != version)
            return;
        taken_.write(on, start, end);
        taken_.version.store(version, std::memory_order_relaxed);
    }
    void setSession(const BlockTimeline& song, const int frames, const std::int64_t clockFrame) noexcept
    {
        session_.store(song.start, std::memory_order_relaxed);
        clockFrame_ = clockFrame;
        trail_.follow(song, frames);
    }
    [[nodiscard]] std::int64_t clockFrame() const noexcept { return clockFrame_; }
    // The block on the song, for a sound that many frames late.
    [[nodiscard]] BlockTimeline songBehind(const int late) const noexcept { return trail_.behind(late); }
    [[nodiscard]] bool admits(const std::uint64_t serial) const noexcept
    {
        return serial <= admitted_.load(std::memory_order_relaxed);
    }

private:
    struct Loop {
        std::atomic<std::uint64_t> version {};
        std::atomic<bool> on {};
        std::atomic<double> start {};
        std::atomic<double> end {};
        void write(const bool loops, const double from, const double to) noexcept
        {
            on.store(loops, std::memory_order_relaxed);
            start.store(from, std::memory_order_relaxed);
            end.store(to, std::memory_order_relaxed);
        }
    };
    Loop asked_;
    Loop taken_;
    std::atomic<std::uint64_t> committed_ {};
    // Everything, until somebody marks the blocks.
    std::atomic<std::uint64_t> admitted_ { std::numeric_limits<std::uint64_t>::max() };
    std::atomic<double> session_ {};
    std::int64_t clockFrame_ {};
    TimelineTrail trail_;
    int depth_ {};
};

// One transport's orders: whether it plays, where it goes. The control thread
// writes them, the audio thread takes them at the start of a block; a place
// asked for is never overwritten by the block that was being rendered.
class TransportControl final {
public:
    void setGate(const TransportGate* gate) noexcept { gate_ = gate; }

    // ---- The control thread ----
    void play(const bool on) noexcept { order_.store(serial() << 1u | (on ? 1u : 0u), std::memory_order_release); }
    void seek(const double seconds) noexcept { ask(std::isfinite(seconds) ? std::max(0.0, seconds) : 0.0); }
    // To where the session is when the order is taken: in step with it.
    void join() noexcept { ask(-1.0); }

    // ---- Any thread ----
    [[nodiscard]] bool plays() const noexcept { return (order_.load(std::memory_order_acquire) & 1u) != 0; }
    [[nodiscard]] double position() const noexcept
    {
        return pending() ? wanted() : position_.load(std::memory_order_relaxed);
    }
    // A place was asked for and not gone to yet.
    [[nodiscard]] bool pending() const noexcept
    {
        return reached_.load(std::memory_order_acquire) != asked_.load(std::memory_order_acquire);
    }

    // ---- The audio thread ----
    // Where to go, once for each place asked for.
    [[nodiscard]] bool takeSeek(double& seconds) noexcept
    {
        const auto asked = asked_.load(std::memory_order_acquire);
        if (asked == taken_ || !admitted(seekSerial_.load(std::memory_order_relaxed)))
            return false;
        seconds = wanted();
        taken_ = asked;
        return true;
    }
    // Whether it plays this block, `now` being how it was.
    [[nodiscard]] bool takeOrder(const bool now) noexcept
    {
        const auto order = order_.load(std::memory_order_acquire);
        if (!admitted(order >> 1u))
            return now;
        obeyed_ = order;
        return (order & 1u) != 0;
    }
    // It came to its end by itself (an order given meanwhile stands).
    void ended() noexcept
    {
        auto order = obeyed_;
        if (order_.compare_exchange_strong(order, order & ~std::uint64_t { 1 }, std::memory_order_acq_rel))
            obeyed_ = order & ~std::uint64_t { 1 };
    }
    void publish(const double seconds) noexcept
    {
        position_.store(seconds, std::memory_order_relaxed);
        reached_.store(taken_, std::memory_order_release);
    }

private:
    void ask(const double seconds) noexcept
    {
        seekSerial_.store(serial(), std::memory_order_relaxed);
        wanted_.store(seconds, std::memory_order_relaxed);
        asked_.fetch_add(1, std::memory_order_release);
    }
    [[nodiscard]] double wanted() const noexcept
    {
        const auto seconds = wanted_.load(std::memory_order_relaxed);
        return seconds >= 0.0 ? seconds : gate_ != nullptr ? gate_->session() : 0.0;
    }
    [[nodiscard]] std::uint64_t serial() const noexcept { return gate_ != nullptr ? gate_->serial() : 0; }
    [[nodiscard]] bool admitted(const std::uint64_t serial) const noexcept { return gate_ == nullptr || gate_->admits(serial); }

    const TransportGate* gate_ {};
    std::atomic<std::uint64_t> order_ {}; // the group's serial, then whether it plays
    std::atomic<std::uint64_t> seekSerial_ {};
    std::atomic<double> wanted_ {};
    std::atomic<std::uint64_t> asked_ {};
    std::atomic<std::uint64_t> reached_ {};
    std::atomic<double> position_ {};
    std::uint64_t taken_ {};  // the audio thread's
    std::uint64_t obeyed_ {}; // the audio thread's
};

} // namespace cydaw::audio
