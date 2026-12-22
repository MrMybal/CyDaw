#pragma once

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

// A few threads that share an audio block's work with the thread it was asked
// of. Pieces that do not depend on each other are handed over together; the
// caller takes its part of them and goes on once all are done. Nothing is
// allocated nor locked by the caller: a counter to take pieces from, another
// for those done, and a wake-up.
namespace cydaw::realtime {

class RenderCrew final {
public:
    // One piece: `context` as given to run(), `helper` on another thread than
    // the caller's (what the caller keeps per thread is not there).
    using Piece = void (*)(void* context, int index, bool helper) noexcept;

    RenderCrew() = default;
    ~RenderCrew() { stop(); }
    RenderCrew(const RenderCrew&) = delete;
    RenderCrew& operator=(const RenderCrew&) = delete;

    // How many a machine is worth: the callback's thread, the interface's and
    // one for the rest of the system keep a core each.
    [[nodiscard]] static int fitting() noexcept;

    // A control thread's, while no run() is going on.
    void start(int helpers);
    void stop();
    [[nodiscard]] int size() const noexcept { return static_cast<int>(helpers_.size()); }

    // Each of the `count` pieces once. One caller at a time.
    void run(Piece piece, void* context, int count) noexcept;

private:
    static constexpr std::uint64_t indexMask = 0xffff'ffffu;
    // No piece to take: between two runs.
    static constexpr std::uint64_t closed = indexMask;

    void help() noexcept;
    // The pieces of run `serial` still to be taken, by whoever comes.
    void take(std::uint32_t serial, bool helper) noexcept;

    // What a run is made of. Written while next_ is closed; a helper late
    // from the run before takes nothing: its serial is not the one there.
    std::atomic<Piece> piece_ {};
    std::atomic<void*> context_ {};
    std::atomic<int> count_ {};
    alignas(64) std::atomic<std::uint64_t> next_ { closed }; // serial, then the next piece
    alignas(64) std::atomic<int> done_ {};
    alignas(64) std::atomic<std::uint32_t> serial_ {};       // what the helpers wait on
    std::atomic<bool> stopping_ {};
    std::vector<std::thread> helpers_;
};

} // namespace cydaw::realtime
