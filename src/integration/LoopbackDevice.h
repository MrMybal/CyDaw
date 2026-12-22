#pragma once
#include <cydaw/audio/Devices.h>
#include <memory>
namespace cydaw::integration {
// For the tests: a sound card whose outputs come back to its inputs after the
// latency it declares, driven by another type's device (the null one). What is
// recorded can then be compared, to the sample, with what was played.
std::unique_ptr<audio::DeviceType> createLoopbackDeviceType(std::unique_ptr<audio::DeviceType> clock);
} // namespace cydaw::integration
