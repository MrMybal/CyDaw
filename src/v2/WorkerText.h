#pragma once

#include <cydaw/base/Text.h>

#include <atomic>

// L() and Ls() are the interface thread's. A worker's message is written with
// this, from any thread: in French when the interface is, else in English.

namespace cydaw::v2::ui {

// Kept up to date by the interface, once a frame.
inline std::atomic<bool> workersWriteFrench { true };

[[nodiscard]] inline cydaw::base::Text workerText(const char* const french, const char* const english)
{
    return cydaw::base::Text::fromUTF8(workersWriteFrench.load(std::memory_order_relaxed) ? french : english);
}

} // namespace cydaw::v2::ui
