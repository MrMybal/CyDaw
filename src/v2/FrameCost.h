#pragma once

#include <algorithm>
#include <chrono>

namespace cydaw::v2 {

// How long something drawn each frame takes, kept until it is asked for (the
// frame_times command): a check that the interface stays light, whatever it
// shows. The interface's thread.
class FrameCost final {
public:
    class Scope final {
    public:
        explicit Scope(FrameCost& cost) noexcept : cost_(cost) {}
        ~Scope() { cost_.add(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count()); }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        FrameCost& cost_;
        std::chrono::steady_clock::time_point start_ { std::chrono::steady_clock::now() };
    };
    void add(const double milliseconds) noexcept
    {
        ++count_;
        total_ += milliseconds;
        worst_ = std::max(worst_, milliseconds);
    }
    void reset() noexcept { *this = {}; }
    [[nodiscard]] int count() const noexcept { return count_; }
    [[nodiscard]] double mean() const noexcept { return count_ > 0 ? total_ / count_ : 0.0; }
    [[nodiscard]] double worst() const noexcept { return worst_; }

private:
    int count_ {};
    double total_ {};
    double worst_ {};
};

} // namespace cydaw::v2
