#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace liveir
{
/** The last L_ir samples of one sidechain stream on one channel — the IR's raw material.

    One instance per channel, owned by the engine. The scheduler's rings are one host callback plus
    a hop and are drained every callback, so nothing upstream retains L_ir samples and the capture
    cannot be read out of the scheduler (M6 INDEX §5).

    prepare allocates; push and read allocate nothing, so both are audio-thread safe. One instance
    is driven by one thread. */
class SnapshotHistory
{
public:
    /** @param irLength L_ir, the window a capture reads; a multiple of @p hop.
        @param hop      H, the step between pushes.

        Both are checked by the caller's prepare, which is the place a bad configuration can still
        be reported; the tripwires below restate the invariants for the TU that instantiates them. */
    void prepare(int irLength, int hop);

    /** Zeroes the ring and restarts the counter, so a re-prepared engine cannot leak the previous
        take into its first capture. */
    void reset() noexcept;

    /** @param count must be H. */
    void push(const float* x, int count) noexcept;

    /** dst[0, L_ir) = the last L_ir samples, oldest first.

        Absolute indices below zero read as silence, which is what makes the first capture after
        reset fall out of the same code path instead of needing a special case. */
    void read(float* dst) const noexcept;

    int irLength() const noexcept { return irLengthValue; }

    int hop() const noexcept { return hopValue; }

    std::int64_t written() const noexcept { return writtenCount; }

    /** The ring itself, in bytes: the power of two >= L_ir, so the footprint the engine prints
        counts what mask indexing actually costs. */
    std::size_t footprintBytes() const noexcept { return ring.size() * sizeof(float); }

private:
    int irLengthValue = 0;
    int hopValue = 0;
    std::vector<float> ring; ///< power of two >= L_ir; grain::segmentsFor owns the wrap
    std::int64_t writtenCount = 0;
};
}
