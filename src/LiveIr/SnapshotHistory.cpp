#include "SnapshotHistory.hpp"

#include <RingSpan.hpp>

#include <algorithm>
#include <cstddef>

namespace liveir
{
void SnapshotHistory::prepare(int irLength, int hop)
{
    assert(irLength > 0 && hop > 0);
    assert(irLength % hop == 0);

    irLengthValue = irLength;
    hopValue = hop;
    ring.assign(grain::powerOfTwoAtLeast(static_cast<std::size_t>(irLength)), 0.0f);
    writtenCount = 0;
}

void SnapshotHistory::reset() noexcept
{
    std::fill(ring.begin(), ring.end(), 0.0f);
    writtenCount = 0;
}

void SnapshotHistory::push(const float* x, int count) noexcept
{
    assert(count == hopValue);

    const grain::RingSegments span = grain::segmentsFor(ring.size(), writtenCount, count);
    std::copy_n(x, span.firstCount, ring.begin() + static_cast<std::ptrdiff_t>(span.firstOffset));
    if (span.secondCount > 0)
        std::copy_n(x + span.firstCount, span.secondCount, ring.begin());

    writtenCount += count;
}

void SnapshotHistory::read(float* dst) const noexcept
{
    const int unavailable
        = static_cast<int>(std::max<std::int64_t>(0, irLengthValue - writtenCount));
    const int available = irLengthValue - unavailable;

    std::fill_n(dst, unavailable, 0.0f);

    const grain::RingSegments span
        = grain::segmentsFor(ring.size(), writtenCount - available, available);
    std::copy_n(ring.begin() + static_cast<std::ptrdiff_t>(span.firstOffset),
                span.firstCount,
                dst + unavailable);
    if (span.secondCount > 0)
        std::copy_n(ring.begin(), span.secondCount, dst + unavailable + span.firstCount);
}
}
