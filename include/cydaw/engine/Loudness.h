#pragma once

#include <cstdint>
#include <memory>

// A sound's loudness as ITU-R BS.1770 measures it: K-weighted (a high shelf
// then a high-pass), mean squares over 400 ms blocks overlapping by 75 %,
// blocks under -70 LUFS left out, then those more than 10 LU under the rest.
// The surround speakers at the sides weigh 1.41 (in every format that has
// them: 4.0, 5.0, 5.1, 7.0, 7.1), the LFE nothing, every other channel 1.

namespace cydaw::engine {

// Measured as the sound comes, a piece after the other (a long file is never
// whole in memory).
class LoudnessMeter final {
public:
    LoudnessMeter(int channelCount, double sampleRate);
    ~LoudnessMeter();
    LoudnessMeter(const LoudnessMeter&) = delete;
    LoudnessMeter& operator=(const LoudnessMeter&) = delete;
    void add(const float* const* channels, int frames);
    // Of what came so far: as integratedLoudness gives it.
    [[nodiscard]] double integrated() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

// Integrated loudness in LUFS; -70 or less for silence (and shorter than a
// block: what there is, as one block).
[[nodiscard]] double integratedLoudness(const float* const* channels, int channelCount, std::int64_t frames,
                                        double sampleRate);

} // namespace cydaw::engine
