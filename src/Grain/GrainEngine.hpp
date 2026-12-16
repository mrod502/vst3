#pragma once

#include "GrainHistory.hpp"
#include "OlaAccumulator.hpp"
#include "Window.hpp"

#include <Engine.hpp>
#include <Fft.hpp>
#include <Spectral.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace grain
{
/** Builds the transform of a size the engine only knows at prepare time.

    The engine cannot construct its own backend: the seam lives in Fft and the JUCE-backed
    implementation is a separate library, so the caller supplies one. Owning the choice here is
    also what lets the tests run the identical engine on the Dft oracle and on the real backend. */
class TransformFactory
{
public:
    virtual ~TransformFactory() = default;

    [[nodiscard]] virtual std::unique_ptr<fft::IFft> create(int sizeF) const = 0;
};

/** Mode 1: windowed grains of A and B, linearly cross-convolved by FFT, overlap-added.

    Per hop, per channel: push both signals; extract the windowed, zero-padded grain of each;
    forward both; multiply the half-spectra out-of-place; inverse; emit-and-stage (the add is
    deferred — OlaAccumulator, M7 05).

    The B side is computed once per distinct b pointer within a hop (D-019). A slot given a
    pointer another slot already transformed has the same bytes in its history, and spectrumB
    outlives the loop iteration it was written in — the multiply is its only reader — so the
    aliased slot skips its own extract and forward, byte-identically.

    When prepared with sidechainPresent == false, a hop convolves against layout silence
    (D-002): the pushes, extracts, both forwards, the multiply and the inverse are all skipped
    — a zero B makes the product and its inverse zero — and only the emit runs, staging nothing,
    so the accumulator's order, which is the latency model, stays exactly as written.

    M7 05 flattens the spike: each hop flushes the previous grain's staged add before its own
    emit, stages its impulse where the add used to run, and processPending applies the staged
    add in the callbacks between boundaries. The emitted stream is byte-identical because the
    one-grain staging window keeps per-slot order ascending in grain index, as the add did.

    Time origin: a grain starting at s is complete at real time s+L and its result sample j is
    emitted at output position s+L+j, so the physical wet delay is exactly L and the engine adds
    nothing beyond it. R, the declared latency, is therefore an independent choice in [0, L]:
    it changes what the host compensates for and what M3 delays the dry path by, never this
    arithmetic. F is derived from L as nextPow2(2L-1), the linear-convolution length; the
    accumulator's live span is 2L-1, which is what makes F a sufficient ring.

    The provisional wet gain is 1/C with C = L/(2H), the Hann COLA sum computed once here. That
    is the whole gain table: the transform owns 1/F and every backend factor, so a second factor
    here would cost 20·log10(F) dB (F-004).

    prepare allocates and throws on an unusable config; processHop allocates nothing, takes no
    lock and is audio-thread safe. One instance is driven by one thread. */
class GrainConvolutionEngine final : public engine::Engine
{
public:
    /** @param factory borrows nothing; must outlive the engine. */
    explicit GrainConvolutionEngine(const TransformFactory& factory) noexcept;

    /** @throws std::invalid_argument when L is not a positive multiple of H, or R falls outside
        [0, L]. Both are prepare-time mistakes: reporting them here is what keeps processHop
        total (§8), and R outside that range would declare a latency the engine cannot honour. */
    void prepare(const engine::EngineConfig&) override;

    void reset() override;

    int latencySamples() const override { return reportedLatency; }

    int wetDelaySamples() const override { return grainLengthValue; }

    void processHop(const float* const* a, const float* const* b, float* const* out,
                    int numChannels) override;

    /** M7 05: apply every channel's staged overlap-add in full; see engine::Engine::processPending. */
    void processPending() noexcept override;

    /** The deferral's c5 witnesses, summed over channels: staged == applied + pending at every
        point, and reset moves pending work to discarded rather than letting it leak. */
    std::uint64_t deferredStaged() const noexcept;
    std::uint64_t deferredApplied() const noexcept;
    std::uint64_t deferredDiscarded() const noexcept;
    int deferredPending() const noexcept;

    /** F, the transform size derived from L. */
    int transformSize() const noexcept { return sizeFValue; }

    /** The transform-count witness D-019 asks for: forward+inverse calls made by processHop,
        cumulative and in the most recent hop. A hop runs 3 per channel when every B pointer is
        distinct, 2 per channel plus one shared B when they alias, and 0 for a silent layout; a
        scheduler that stopped handing out aliased B buffers shows up here as a raised count. */
    std::uint64_t transformsExecuted() const noexcept { return transformsExecutedValue; }
    int transformsLastHop() const noexcept { return transformsInLastHop; }

#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
    /** Cumulative processHop stage time in nanoseconds, summed over the channels each hop call
        processed, and the number of hop calls. Compiled only with ENTANGLE_GRAIN_STAGE_TIMERS=ON
        (instrument builds); the clock reads land inside the hop, so figures from such a build are
        labelled instrumented. */
    struct StageCounters
    {
        double pushNs = 0.0;
        double extractNs = 0.0;
        double forwardNs = 0.0;
        double multiplyNs = 0.0;
        double inverseNs = 0.0;
        double olaNs = 0.0;   ///< emit-and-stage at the boundary; the add itself moved to drainNs
        double drainNs = 0.0; ///< staged-add application: processPending steps and boundary flushes
        std::uint64_t hopCalls = 0;
    };

    StageCounters stageCounters() const noexcept { return stageTimes; }
    void clearStageCounters() noexcept { stageTimes = {}; }
#endif

private:
    const TransformFactory* transformFactory; ///< non-owning borrow
    std::unique_ptr<fft::IFft> transform;

    int grainLengthValue = 0;
    int hopValue = 0;
    int sizeFValue = 0;
    int reportedLatency = 0;
    float wetGain = 1.0f;
    bool sidechainSilent = false;
    std::uint64_t transformsExecutedValue = 0;
    int transformsInLastHop = 0;

    GrainWindow window{1, GrainWindow::Kind::PeriodicHann};

    struct Channel
    {
        GrainHistory a;
        GrainHistory b;
        OlaAccumulator ola;
    };
    std::vector<Channel> channels;

    /** One scratch set, reused across channels in sequence: nothing from one channel's
        pipeline survives into the next, so per-channel scratch would only multiply the
        footprint. Sized in prepare to F and F + 2. */
    std::vector<float> grainA;
    std::vector<float> grainB;
    std::vector<float> spectrumA;
    std::vector<float> spectrumB;
    std::vector<float> spectrumProduct;
    std::vector<float> impulse;

#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
    StageCounters stageTimes;
#endif
};
}
