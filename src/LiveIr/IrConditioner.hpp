#pragma once

#include <Convolve.hpp>
#include <Fft.hpp>
#include <Window.hpp>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace liveir
{
/** The conditioning chain that turns one sidechain capture into a convolution kernel.

    The order is the decision: capture → edge window → unit-L2 normalise → partition → forward.
    Normalising before the window would scale something that is not what convolves; partitioning
    before the window would apply K tapers instead of one.

    Unit L2 is the whole gain convention — for input whose samples are uncorrelated a unit-energy
    kernel leaves the variance alone (Var(y) = Var(x)·‖h‖²), so the level stage above sees a stream
    that tracks its input without a scalar being tuned after the fact. Coherent material is that
    assumption's defeat condition and it is a listening question, not a tolerance. No second factor
    appears anywhere: multiplyHalfSpectrum takes none and the inverse carries 1/F, so one more
    scalar would cost 20·log10(F) dB (F-004).

    A capture with no energy (and one whose squared magnitude is not finite) gains nothing and never
    divides: the taps are left zero and a counter moves, following the level stage's rule for a
    reading it cannot use.

    The kernel's L_ir taps are written to a store the caller owns, because a rebuild spread across
    hops must keep one capture's taps while the stream moves on; the conditioner itself holds the
    window, the transform borrow and the arithmetic, so one instance serves every channel in
    sequence. prepare allocates and throws; condition and refresh allocate nothing, throw nothing
    and touch nothing but their arguments and their own pre-built state. One instance is driven by
    one thread. */
class IrConditioner
{
public:
    /** Sizes the window and the partition scratch for one configuration.

        @param irLength      L_ir, the capture length; a multiple of @p partitionSize.
        @param partitionSize P = H, a power of two >= 2.
        @param backend       an fft::IFft of size F = 2P; non-owning borrow, must outlive this.
        @throws std::invalid_argument on L_ir <= 0, on L_ir not a multiple of P, on a P below 2 or
            not a power of two, or on a backend that is not F = 2P. */
    void prepare(int irLength, int partitionSize, const fft::IFft& backend);

    /** The whole chain into @p dst: window, normalise, partition, K forwards.

        @param capture L_ir samples, oldest first — what SnapshotHistory::read writes.
        @param dst     this configuration's kernel slot; the same store refresh() walks. */
    void build(const float* capture, convolve::KernelSpectra& dst) noexcept;

    /** Window and normalise one capture into the caller's store of L_ir taps.

        @return the gain applied, which is 1.0 on the silent path with the store left zero — the
            figure is returned rather than stored, because each channel's capture has its own. */
    float condition(const float* capture, float* taps) noexcept;

    /** Forwards partitions [firstPartition, firstPartition + count) of @p taps into @p dst's rows,
        clamped to the set. @p firstPartition walks the set upward from 0 and @p count is the
        spread schedule's per-hop allowance.

        @return true when the range reached the last partition, so the slot holds one complete
            capture — the completion signal the update state machine above waits for. */
    bool refresh(const float* taps, convolve::KernelSpectra& dst, int firstPartition,
                 int count) noexcept;

    /** Zeroes the silent-capture count. The window and the transform borrow are configuration, not
        take state, so this is the only thing a new take could inherit. */
    void reset() noexcept { silentCaptureCount = 0; }

    /** Captures this conditioner refused for want of energy — the hop thread's count, read through
        the same kind of accessor as the level stage's. */
    std::int64_t silentKernelCount() const noexcept { return silentCaptureCount; }

    int partitions() const noexcept { return partitionCount; }

    int irLength() const noexcept { return irLengthValue; }

    int partitionSize() const noexcept { return partitionSizeValue; }

    int transformSize() const noexcept { return sizeFValue; }

    /** The two working buffers, in bytes — one set reused across channels, which is what the
        engine's footprint figure adds to the per-channel stores. */
    std::size_t scratchBytes() const noexcept
    {
        return (scratch.size() + partition.size()) * sizeof(float);
    }

private:
    const fft::IFft* transform = nullptr; ///< non-owning borrow, set by prepare

    int irLengthValue = 0;
    int partitionSizeValue = 0;
    int partitionCount = 0;
    int sizeFValue = 0;
    std::int64_t silentCaptureCount = 0;

    grain::GrainWindow window { 1, grain::GrainWindow::Kind::PeriodicHann };
    std::vector<float> scratch;   ///< L_ir: build()'s tap store, unused by the spread path
    std::vector<float> partition; ///< F, zero above the partition's P so only [0, P) is written
};
}
