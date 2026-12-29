#pragma once

#include "loop_rigger/audio/AudioTypes.h"

#include <memory>

namespace loop_rigger::audio {

class RollingInputBuffer {
public:
    RollingInputBuffer();
    ~RollingInputBuffer();

    RollingInputBuffer(RollingInputBuffer&&) noexcept;
    RollingInputBuffer& operator=(RollingInputBuffer&&) noexcept;

    RollingInputBuffer(const RollingInputBuffer&) = delete;
    RollingInputBuffer& operator=(const RollingInputBuffer&) = delete;

    // Allocates the rolling history. Call while audio processing is stopped.
    bool prepare(int historyCapacitySamples);
    void reset() noexcept;

    // Copies one input block into prepared storage and returns its absolute peak.
    // A null left channel is silence; a null right channel duplicates left.
    float pushBlock(const float* left, const float* right, int sampleCount) noexcept;

    StereoFrame currentBlockFrame(int sampleIndex) const noexcept;
    StereoFrame frameBeforeCurrentBlock(int samplesBeforeStart) const noexcept;
    StereoFrame historyFrame(int samplesAgo) const noexcept;
    int currentBlockSize() const noexcept;
    int historySize() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace loop_rigger::audio
