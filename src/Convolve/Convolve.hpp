#pragma once

#include <Fft.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace convolve
{
/** One filter as K partitions of half-spectrum: row k is the F-point transform of the filter's
    k-th length-P partition.

    A row holds exactly the F + 2 floats fft::IFft::forward writes for a partition placed in the
    buffer's first half and zero-padded to F, so a filter update is K forwards and nothing else.
    prepare allocates and zeroes and row() is the only write path, so an update lands in place and
    never reallocates. The imaginary slots of DC and Nyquist are never read (src/Fft), so a writer
    may leave them holding anything at all. */
class KernelSpectra
{
public:
    /** Sized by UniformPartitionedConvolver::prepare, which is the place a bad configuration can
        still be reported; by the time this runs, it has been checked.

        @param partitions    K >= 1.
        @param transformSize F = 2P, a power of two >= 4. */
    void prepare(int partitions, int transformSize);

    /** @return row @p partition as F + 2 floats, writable so a kernel update fills one in place. */
    float* row(int partition) noexcept;

    const float* row(int partition) const noexcept;

    int partitions() const noexcept { return partitionCount; }

    int transformSize() const noexcept { return sizeFValue; }

    int bins() const noexcept { return binCount; } ///< F/2 + 1 == P + 1

    std::size_t bytes() const noexcept;

private:
    int partitionCount = 0;
    int sizeFValue = 0;
    int binCount = 0;
    std::vector<float> rows; ///< K * (F + 2) floats, sized once by prepare
};

/** Uniform partitioned convolution of one stream against one filter, on the fft::IFft seam.

    One instance, one stream, one filter set: no notion of an IR, a snapshot, a window, a mode or
    a channel count lives here. The engine that owns this loops channels the way
    grain::GrainConvolutionEngine does, reusing one scratch set in sequence.

    Per hop — P samples in, P samples out:

    - the frame of the last two partitions (the previous hop followed by this one, F = 2P of
      contiguous time) is forwarded once and stored in a delay line of partition spectra;
    - the accumulator sums (weight0·slot0[k] + weight1·slot1[k]) · X[n-1-k] over the K partitions,
      one weighted mix of the two kernel slots against one shared delay line — which is all
      convolution's linearity owes a crossfade between two filters, so the weight pair is read and
      never interpreted, and any linear law the caller picks is a filter this class can run;
    - one inverse, and the last P of its 2P samples are emitted.

    Latency model, stated before the code that honours it. Kernel partition k pairs with the frame
    of hop n-1-k — one *behind* the newest, so the inverse's valid half (overlap-save; the first P
    samples carry the circular wrap of the frame and are never read) is the output block belonging
    to hop n-1. The emitted stream is the convolution delayed by exactly P samples:
    latencySamples() is that figure, an input event first sounds P samples later, and a delta
    kernel reproduces its input shifted by P. D-047 fixes P = hop, so mode 2's physical delay is
    the number mode 1 declares and the wet onset lands on the dry path.

    prepare allocates and throws on an unusable configuration; processHop and reset allocate
    nothing, take no lock, throw nothing, know nothing about hostBlock, and read no UI state. One
    instance is driven by one thread; nothing here includes a JUCE header. */
class UniformPartitionedConvolver
{
public:
    /** Sizes every buffer for one configuration and zeroes it. Call it again to reconfigure.

        @param hop       P = H samples per hop, a power of two >= 2 — F = 2P has to be one too.
        @param partitions K >= 1, the filter's partition count; the filter is K·P samples long.
        @param backend   an fft::IFft of size F = 2·hop; non-owning borrow, must outlive this.
        @throws std::invalid_argument on a hop below 2 or not a power of two, on partitions < 1,
            or on a backend that is not the transform this configuration asks for. Every refusal
            is reported here because nothing on the hop path may report one later. */
    void prepare(int hop, int partitions, const fft::IFft& backend);

    /** Zeroes the frame, the input spectrum delay line and the hop index, so one take cannot leak
        into the next. The two kernel slots are the filter rather than the stream and survive: a
        caller mid-kernel-crossfade keeps its filter across a reset. */
    void reset() noexcept;

    /** @return kernel slot @p index — 0 is the active filter, 1 the incoming one — whose rows a
        filter update writes. @p index must be 0 or 1. */
    KernelSpectra& kernelSlot(int index) noexcept;

    const KernelSpectra& kernelSlot(int index) const noexcept;

    /** One hop in, one hop out: P samples read from @p in, P written to @p out, kernel slot 0 at
        @p weight0 and slot 1 at @p weight1. The weights are read per hop and never interpreted, so
        neither needs to be in [0, 1] and they need not sum to anything. @p in is fully consumed
        before @p out is written, so the two may alias. */
    void processHop(const float* in, float* out, float weight0, float weight1) noexcept;

    /** The lag this class introduces, in samples: P, one hop (D-047). Not a declared host
        latency — that stays the engine's figure, and the two are equal by the decision. */
    int latencySamples() const noexcept { return hopValue; }

    int hop() const noexcept { return hopValue; }

    int partitions() const noexcept { return partitionCount; }

    int transformSize() const noexcept { return sizeFValue; }

    /** The three spectrum stores — the input delay line and the two kernel slots — in bytes. The
        delay line's capacity is the power of two >= K, so at a power-of-two K this is exactly
        K·(P+1)·2·4 bytes per store, which is the footprint M6's cost model counts per channel. */
    std::size_t spectrumBytes() const noexcept;

private:
    /** @return the delay-line row for absolute hop @p index; a row never written is silence. */
    const float* historyRow(std::int64_t index) const noexcept;

    /** Copies this hop's forward into its delay-line row. */
    void storeHistoryRow(std::int64_t index) noexcept;

    const fft::IFft* transform = nullptr; ///< non-owning borrow, set by prepare

    int hopValue = 0;
    int partitionCount = 0;
    int sizeFValue = 0;
    int binCount = 0;
    int rowFloats = 0; ///< F + 2

    std::size_t historySlots = 0; ///< power of two >= K; grain::RingSpan owns the wrap
    std::int64_t hopIndex = 0;

    std::vector<float> frame;       ///< F samples: [previous hop | this hop], the forward's input
    std::vector<float> newestRow;   ///< F + 2, the forward's output before it enters the ring
    std::vector<float> mixedRow;    ///< F + 2, the accumulated spectrum of one hop
    std::vector<float> impulse;     ///< F, the inverse's output; its last P samples are emitted
    std::vector<float> history;     ///< historySlots * (F + 2) floats

    std::array<KernelSpectra, 2> kernels;
};
}
