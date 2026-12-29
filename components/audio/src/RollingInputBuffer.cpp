#include "loop_rigger/audio/RollingInputBuffer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace loop_rigger::audio {

struct RollingInputBuffer::Impl {
    std::vector<float> left;
    std::vector<float> right;
    int writePosition = 0;
    int validSamples = 0;
    int currentBlockStart = 0;
    int currentBlockSamples = 0;
};

RollingInputBuffer::RollingInputBuffer()
    : impl_(std::make_unique<Impl>())
{
}

RollingInputBuffer::~RollingInputBuffer() = default;
RollingInputBuffer::RollingInputBuffer(RollingInputBuffer&&) noexcept = default;
RollingInputBuffer& RollingInputBuffer::operator=(RollingInputBuffer&&) noexcept = default;

bool RollingInputBuffer::prepare(int historyCapacitySamples)
{
    if (historyCapacitySamples <= 0) {
        return false;
    }
    try {
        impl_->left.assign(static_cast<std::size_t>(historyCapacitySamples), 0.0F);
        impl_->right.assign(static_cast<std::size_t>(historyCapacitySamples), 0.0F);
        reset();
        return true;
    } catch (...) {
        impl_->left.clear();
        impl_->right.clear();
        reset();
        return false;
    }
}

void RollingInputBuffer::reset() noexcept
{
    impl_->writePosition = 0;
    impl_->validSamples = 0;
    impl_->currentBlockStart = 0;
    impl_->currentBlockSamples = 0;
}

float RollingInputBuffer::pushBlock(const float* left, const float* right, int sampleCount) noexcept
{
    const auto capacity = static_cast<int>(impl_->left.size());
    if (capacity <= 0 || sampleCount <= 0) {
        impl_->currentBlockSamples = 0;
        return 0.0F;
    }

    impl_->currentBlockStart = impl_->writePosition;
    impl_->currentBlockSamples = std::min(sampleCount, capacity);
    auto peak = 0.0F;
    for (int sample = 0; sample < sampleCount; ++sample) {
        const auto leftValue = left != nullptr ? left[sample] : 0.0F;
        const auto rightValue = right != nullptr ? right[sample] : leftValue;
        impl_->left[static_cast<std::size_t>(impl_->writePosition)] = leftValue;
        impl_->right[static_cast<std::size_t>(impl_->writePosition)] = rightValue;
        impl_->writePosition = (impl_->writePosition + 1) % capacity;
        peak = std::max(peak, std::max(std::abs(leftValue), std::abs(rightValue)));
    }
    impl_->validSamples = std::min(capacity, impl_->validSamples + sampleCount);
    if (sampleCount > capacity) {
        impl_->currentBlockStart = impl_->writePosition;
    }
    return peak;
}

StereoFrame RollingInputBuffer::currentBlockFrame(int sampleIndex) const noexcept
{
    const auto capacity = static_cast<int>(impl_->left.size());
    if (capacity <= 0 || sampleIndex < 0 || sampleIndex >= impl_->currentBlockSamples) {
        return {};
    }
    const auto position = (impl_->currentBlockStart + sampleIndex) % capacity;
    return {
        impl_->left[static_cast<std::size_t>(position)],
        impl_->right[static_cast<std::size_t>(position)]
    };
}

StereoFrame RollingInputBuffer::historyFrame(int samplesAgo) const noexcept
{
    const auto capacity = static_cast<int>(impl_->left.size());
    if (capacity <= 0 || samplesAgo < 0 || samplesAgo >= impl_->validSamples) {
        return {};
    }
    const auto position = (impl_->writePosition - 1 - samplesAgo + capacity) % capacity;
    return {
        impl_->left[static_cast<std::size_t>(position)],
        impl_->right[static_cast<std::size_t>(position)]
    };
}

StereoFrame RollingInputBuffer::frameBeforeCurrentBlock(int samplesBeforeStart) const noexcept
{
    if (samplesBeforeStart <= 0) {
        return {};
    }
    return historyFrame(impl_->currentBlockSamples + samplesBeforeStart - 1);
}

int RollingInputBuffer::currentBlockSize() const noexcept
{
    return impl_->currentBlockSamples;
}

int RollingInputBuffer::historySize() const noexcept
{
    return impl_->validSamples;
}

} // namespace loop_rigger::audio
