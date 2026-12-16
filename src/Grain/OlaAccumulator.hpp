#pragma once

#include "RingSpan.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace grain
{
/** Sums successive grain results and hands out the H that become final each hop.

    One instance per output channel; one instance is driven by one thread. prepare allocates;
    every other method allocates nothing and is audio-thread safe.

    FIXED ORDER, and the order is the latency model: emit the H samples at the head and zero
    them, advance the head by H, then add scale · y[0, 2L−1) from the new head — which is why
    the emitted block is final and adding before emitting breaks F-005's delta anchor.

    M7 05 splits the add from that order: emitAndStage stages the arriving grain where the add
    used to run, and applyPending/flushPending run the add later. Nothing reads a staged slot
    before its deadline: the hop flushes before its emit, and each slot's contribution is read
    at the earliest by the hop after the one that staged it.

    Per-slot addition therefore stays in ascending grain order — grain k's whole add completes
    before grain k+1's can begin, because only one grain is ever staged. That is what makes
    the deferral byte-identical to the unflattened route, not merely close.

    The accumulator knows nothing about the reported latency R: R is a declaration and a dry-path
    delay, never a change to this arithmetic. */
class OlaAccumulator
{
public:
    /** @param grainLength L.
        @param hop         H, samples emitted per call.
        @param sizeF       F, a power of two >= 2L-1 and the ring capacity. */
    void prepare(int grainLength, int hop, int sizeF);

    /** Zeroes the ring and drops any staged add; what it drops is counted, not forgotten. */
    void reset() noexcept;

    /** Emit the final H, then stage y[0, 2L−1) for the deferred add; @p scale is applied by the
        add, exactly once. Staging raw y keeps `ring[s] += scale * y[i]` the single expression,
        so a slice applies bit-for-bit the arithmetic the unflattened add did. */
    void emitAndStage(const float* y, float scale, float* out) noexcept;

    /** Emit the final H with no grain staged: the layout-silent route (D-002), whose ring
        receives no contribution from prepare onward, so staging its zeros would only move cost. */
    void emitOnly(float* out) noexcept;

    /** Apply up to @p maxElements of the staged add, oldest offset first. @return elements applied. */
    int applyPending(int maxElements) noexcept;

    /** Apply the whole staged add — the deadline backstop every hop runs before its emit reads. */
    void flushPending() noexcept;

    bool hasPending() const noexcept { return pendingCursor < pendingCount; }

    int pendingElements() const noexcept { return pendingCount - pendingCursor; }

    /** Counters: staged == applied + pending at every point; reset moves pending to discarded. */
    std::uint64_t elementsStaged() const noexcept { return stagedElements; }
    std::uint64_t elementsApplied() const noexcept { return appliedElements; }
    std::uint64_t elementsDiscarded() const noexcept { return discardedElements; }

    /** Absolute output position of the next sample to emit; 0 at reset, +H per call. */
    std::int64_t head() const noexcept { return headPosition; }

private:
    /** The emit-order half of both emit paths: copy the H at the head out, zero them, advance. */
    void emitHead(float* out) noexcept;

    int grainLengthValue = 0;
    int hopValue = 0;
    int sizeFValue = 0;
    int liveLength = 0;
    std::size_t mask = 0;
    std::vector<float> ring;
    std::vector<float> staging; ///< one grain's raw y[0, 2L−1): the only deferral storage, capacity 2L−1
    std::int64_t headPosition = 0;
    std::int64_t pendingStart = 0;
    int pendingCursor = 0;
    int pendingCount = 0;
    float pendingScale = 0.0f;
    std::uint64_t stagedElements = 0;
    std::uint64_t appliedElements = 0;
    std::uint64_t discardedElements = 0;
};
}
