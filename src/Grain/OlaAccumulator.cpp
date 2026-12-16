#include "OlaAccumulator.hpp"

#include <algorithm>

namespace grain
{
void OlaAccumulator::prepare(int grainLength, int hop, int sizeF)
{
    assert(grainLength > 0 && hop > 0 && sizeF > 0);
    assert(grainLength % hop == 0);
    assert(sizeF >= 2 * grainLength - 1);
    assert((sizeF & (sizeF - 1)) == 0);

    grainLengthValue = grainLength;
    hopValue = hop;
    sizeFValue = sizeF;
    liveLength = 2 * grainLength - 1;

    const std::size_t capacity = powerOfTwoAtLeast(static_cast<std::size_t>(sizeF));
    mask = capacity - 1;
    ring.assign(capacity, 0.0f);
    staging.assign(static_cast<std::size_t>(liveLength), 0.0f);
    headPosition = 0;
    pendingStart = 0;
    pendingCursor = 0;
    pendingCount = 0;
    pendingScale = 0.0f;
    stagedElements = 0;
    appliedElements = 0;
    discardedElements = 0;
}

void OlaAccumulator::reset() noexcept
{
    discardedElements += static_cast<std::uint64_t>(pendingCount - pendingCursor);
    std::fill(ring.begin(), ring.end(), 0.0f);
    pendingCursor = 0;
    pendingCount = 0;
    headPosition = 0;
}

void OlaAccumulator::emitHead(float* out) noexcept
{
    const RingSegments emitted = segmentsFor(ring.size(), headPosition, hopValue);
    const auto* first = ring.data() + emitted.firstOffset;
    std::copy_n(first, emitted.firstCount, out);
    std::copy_n(ring.data(), emitted.secondCount, out + emitted.firstCount);

    std::fill_n(ring.data() + emitted.firstOffset, emitted.firstCount, 0.0f);
    std::fill_n(ring.data(), emitted.secondCount, 0.0f);

    headPosition += hopValue;
}

void OlaAccumulator::emitOnly(float* out) noexcept
{
    emitHead(out);
}

void OlaAccumulator::emitAndStage(const float* y, float scale, float* out) noexcept
{
    assert(pendingCursor >= pendingCount); ///< one staged grain at a time; flush before re-staging

    emitHead(out);

    std::copy_n(y, liveLength, staging.begin());
    pendingStart = headPosition;
    pendingScale = scale;
    pendingCursor = 0;
    pendingCount = liveLength;
    stagedElements += static_cast<std::uint64_t>(liveLength);
}

int OlaAccumulator::applyPending(int maxElements) noexcept
{
    const int remaining = pendingCount - pendingCursor;
    const int count = remaining < maxElements ? remaining : maxElements;
    if (count <= 0)
        return 0;

    const RingSegments added = segmentsFor(ring.size(), pendingStart + pendingCursor, count);
    auto* destination = ring.data();
    for (int i = 0; i < added.firstCount; ++i)
        destination[added.firstOffset + static_cast<std::size_t>(i)]
            += pendingScale * staging[static_cast<std::size_t>(pendingCursor + i)];
    for (int i = 0; i < added.secondCount; ++i)
        destination[static_cast<std::size_t>(i)]
            += pendingScale * staging[static_cast<std::size_t>(pendingCursor + added.firstCount + i)];

    pendingCursor += count;
    appliedElements += static_cast<std::uint64_t>(count);
    return count;
}

void OlaAccumulator::flushPending() noexcept
{
    applyPending(pendingCount - pendingCursor);
}
}
