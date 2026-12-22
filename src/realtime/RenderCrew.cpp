#include <cydaw/realtime/RenderCrew.h>

#include <cydaw/audio/Denormals.h>

#include <algorithm>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#endif
#if defined(_M_IX86) || defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace cydaw::realtime {
namespace {

void breathe() noexcept
{
#if defined(_M_IX86) || defined(_M_X64) || defined(__SSE2__)
    _mm_pause();
#elif defined(__aarch64__) && !defined(_MSC_VER)
    __asm__ __volatile__("yield");
#else
    std::this_thread::yield();
#endif
}

// As urgent as the sound card's own thread, or a block waits for a helper
// that waits for its turn.
void becomeUrgent() noexcept
{
#if defined(_WIN32)
    // (Looked up, not linked: absent, the priority alone has to do.)
    using Join = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
    static const auto join = [] {
        const auto library = LoadLibraryExW(L"avrt.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return library != nullptr ? reinterpret_cast<Join>(reinterpret_cast<void*>(GetProcAddress(library, "AvSetMmThreadCharacteristicsW")))
                                  : nullptr;
    }();
    DWORD task = 0;
    if (join == nullptr || join(L"Pro Audio", &task) == nullptr)
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    SetThreadDescription(GetCurrentThread(), L"CyDAW render");
#else
    // Allowed or not (the system's real-time limits): it works either way.
    sched_param wanted {};
    wanted.sched_priority = std::clamp(60, sched_get_priority_min(SCHED_RR), sched_get_priority_max(SCHED_RR));
    (void) pthread_setschedparam(pthread_self(), SCHED_RR, &wanted);
#endif
}

} // namespace

int RenderCrew::fitting() noexcept
{
    // Logical cores: two of them are often one real one.
    const auto cores = static_cast<int>(std::thread::hardware_concurrency());
    return std::clamp(cores / 2 - 1, 0, 7);
}

void RenderCrew::start(const int helpers)
{
    if (helpers == size())
        return;
    stop();
    stopping_.store(false);
    for (int index = 0; index < helpers; ++index)
        helpers_.emplace_back([this] { help(); });
}

void RenderCrew::stop()
{
    if (helpers_.empty())
        return;
    stopping_.store(true);
    serial_.fetch_add(1);
    serial_.notify_all();
    for (auto& helper : helpers_)
        helper.join();
    helpers_.clear();
}

void RenderCrew::run(const Piece piece, void* const context, const int count) noexcept
{
    if (count <= 0)
        return;
    if (helpers_.empty() || count == 1) {
        for (int index = 0; index < count; ++index)
            piece(context, index, false);
        return;
    }
    const auto serial = serial_.load(std::memory_order_relaxed) + 1;
    const auto first = static_cast<std::uint64_t>(serial) << 32;
    next_.store(first | closed, std::memory_order_release);
    piece_.store(piece, std::memory_order_release);
    context_.store(context, std::memory_order_release);
    count_.store(count, std::memory_order_release);
    done_.store(0, std::memory_order_relaxed);
    next_.store(first, std::memory_order_release);
    serial_.store(serial, std::memory_order_release);
    serial_.notify_all();
    take(serial, false);
    // Only what the helpers hold is left.
    for (int turn = 0; done_.load(std::memory_order_acquire) < count; ++turn)
        if (turn < 4'000)
            breathe();
        else
            std::this_thread::yield();
}

void RenderCrew::take(const std::uint32_t serial, const bool helper) noexcept
{
    auto next = next_.load(std::memory_order_acquire);
    while (static_cast<std::uint32_t>(next >> 32) == serial) {
        const auto index = next & indexMask;
        // Read before the piece is taken: had another run begun meanwhile,
        // next_ is no longer the same and nothing is taken.
        const auto count = count_.load(std::memory_order_acquire);
        const auto piece = piece_.load(std::memory_order_acquire);
        auto* const context = context_.load(std::memory_order_acquire);
        if (index == closed || index >= static_cast<std::uint64_t>(count))
            return;
        if (!next_.compare_exchange_weak(next, next + 1, std::memory_order_acq_rel, std::memory_order_acquire))
            continue;
        piece(context, static_cast<int>(index), helper);
        done_.fetch_add(1, std::memory_order_release);
        next = next_.load(std::memory_order_acquire);
    }
}

void RenderCrew::help() noexcept
{
    becomeUrgent();
    const cydaw::audio::ScopedNoDenormals noDenormals;
    // (Started between two runs: what there is to do comes after.)
    auto seen = serial_.load(std::memory_order_acquire);
    while (!stopping_.load(std::memory_order_acquire)) {
        // Another run often follows at once (the buses after the tracks).
        for (int turn = 0; turn < 400 && serial_.load(std::memory_order_acquire) == seen; ++turn)
            breathe();
        serial_.wait(seen, std::memory_order_acquire);
        if (stopping_.load(std::memory_order_acquire))
            return;
        seen = serial_.load(std::memory_order_acquire);
        take(seen, true);
    }
}

} // namespace cydaw::realtime
