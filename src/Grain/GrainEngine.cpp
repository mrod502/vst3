#include "GrainEngine.hpp"

#include <cassert>
#include <limits>
#include <stdexcept>

#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
#include <chrono>
#endif

namespace grain
{
namespace
{
int nextPowerOfTwoAtLeast(int value) noexcept
{
    int size = 1;
    while (size < value)
        size <<= 1;
    return size;
}

#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
using StageClock = std::chrono::steady_clock;

double nsSince(StageClock::time_point start) noexcept
{
    return std::chrono::duration<double, std::nano>(StageClock::now() - start).count();
}
#endif
}

GrainConvolutionEngine::GrainConvolutionEngine(const TransformFactory& factory) noexcept
    : transformFactory(&factory)
{
}

void GrainConvolutionEngine::prepare(const engine::EngineConfig& config)
{
    const int length = config.grainLength;
    const int hop = config.hop;
    if (length <= 0 || hop <= 0 || length % hop != 0)
        throw std::invalid_argument("grain length must be a positive multiple of the hop");

    /* R is a declaration the host acts on, so an out-of-range value would have the host
       compensate for a delay this engine does not have. The engine can honour any R in [0, L]
       without changing its arithmetic; outside it there is nothing to report honestly. */
    if (config.latencySamples < 0 || config.latencySamples > length)
        throw std::invalid_argument("declared latency must lie within [0, grain length]");

    if (config.maxChannels <= 0)
        throw std::invalid_argument("channel capacity must be positive");

    /* The look-ahead arm of D-043 is dark: the seam exists so the selector milestone can drive
       it, and until then a non-zero declaration would promise a latency re-phase this engine
       does not run. Rejected here, validated before any member is assigned. */
    if (config.lookAheadHops != 0)
        throw std::invalid_argument("look-ahead is dark until its selector exists (D-043)");

    grainLengthValue = length;
    hopValue = hop;
    sizeFValue = nextPowerOfTwoAtLeast(2 * length - 1);
    reportedLatency = config.latencySamples;
    sidechainSilent = !config.sidechainPresent;
    wetGain = static_cast<float>(1.0 / idealColaSum(length, hop));
    window = GrainWindow(length, GrainWindow::Kind::PeriodicHann);
    transform = transformFactory->create(sizeFValue);
    assert(transform != nullptr && transform->size() == sizeFValue);

    channels.resize(static_cast<std::size_t>(config.maxChannels));
    for (Channel& channel : channels)
    {
        channel.a.prepare(length, hop, sizeFValue);
        channel.b.prepare(length, hop, sizeFValue);
        channel.ola.prepare(length, hop, sizeFValue);
        channel.a.reset();
        channel.b.reset();
        channel.ola.reset();
    }

    grainA.assign(static_cast<std::size_t>(sizeFValue), 0.0f);
    grainB.assign(static_cast<std::size_t>(sizeFValue), 0.0f);
    spectrumA.assign(static_cast<std::size_t>(sizeFValue) + 2, 0.0f);
    spectrumB.assign(static_cast<std::size_t>(sizeFValue) + 2, 0.0f);
    spectrumProduct.assign(static_cast<std::size_t>(sizeFValue) + 2, 0.0f);
    impulse.assign(static_cast<std::size_t>(sizeFValue), 0.0f);
}

void GrainConvolutionEngine::reset()
{
    for (Channel& channel : channels)
    {
        channel.a.reset();
        channel.b.reset();
        channel.ola.reset();
    }
}

void GrainConvolutionEngine::processPending() noexcept
{
#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
    auto lap = StageClock::now();
#endif
    for (Channel& channel : channels)
        channel.ola.applyPending(std::numeric_limits<int>::max());
#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
    stageTimes.drainNs += nsSince(lap);
#endif
}

std::uint64_t GrainConvolutionEngine::deferredStaged() const noexcept
{
    std::uint64_t total = 0;
    for (const Channel& channel : channels)
        total += channel.ola.elementsStaged();
    return total;
}

std::uint64_t GrainConvolutionEngine::deferredApplied() const noexcept
{
    std::uint64_t total = 0;
    for (const Channel& channel : channels)
        total += channel.ola.elementsApplied();
    return total;
}

std::uint64_t GrainConvolutionEngine::deferredDiscarded() const noexcept
{
    std::uint64_t total = 0;
    for (const Channel& channel : channels)
        total += channel.ola.elementsDiscarded();
    return total;
}

int GrainConvolutionEngine::deferredPending() const noexcept
{
    int pending = 0;
    for (const Channel& channel : channels)
        pending += channel.ola.pendingElements();
    return pending;
}

void GrainConvolutionEngine::processHop(const float* const* a, const float* const* b,
                                        float* const* out, int numChannels)
{
    assert(numChannels > 0 && numChannels <= static_cast<int>(channels.size()));
    assert(grainLengthValue > 0);

    transformsInLastHop = 0;

    /* A sidechain that is silent by layout (chB == 0, D-002): every b[c] is the scheduler's
       silence, so the product of any grain with it and that product's inverse are zero. Skip the
       pushes, extracts, both forwards, the multiply and the inverse, and run only the emit-and-add
       with the all-+0.0f impulse prepare wrote (and that no silent hop overwrites): the accumulator
       adds zero, so the wet stream is bit-for-bit the all-+0.0f the full arithmetic yields, and the
       emit order — the latency model — is untouched. Decided at prepare, never from samples (0 C). */
    if (sidechainSilent)
    {
        for (int c = 0; c < numChannels; ++c)
        {
            Channel& channel = channels[static_cast<std::size_t>(c)];
#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
            auto drain = StageClock::now();
#endif
            channel.ola.flushPending(); ///< never pending on this layout; the counters say so
#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
            stageTimes.drainNs += nsSince(drain);
            auto lap = StageClock::now();
#endif
            channel.ola.emitOnly(out[c]);
#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
            stageTimes.olaNs += nsSince(lap);
#endif
        }
#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
        stageTimes.hopCalls += 1;
#endif
        return;
    }

    /* D-019: two processed slots that resolve to the same B source are handed the same address by
       HopScheduler, so their B grains are the same bytes and one forward serves both. spectrumB is
       written only by the B forward and read only by the multiply, so the shared spectrum survives
       the aliased slot's iteration untouched; the first slot's forward must precede the multiply
       that reads it. Slots with distinct pointers each run their own forward, byte-for-byte the
       per-channel path. The count of distinct pointers is not assumed — the comparison fires for
       however many slots alias, or none. */
    const float* spectrumBSource = nullptr;
    for (int c = 0; c < numChannels; ++c)
    {
        Channel& channel = channels[static_cast<std::size_t>(c)];
        const bool shareSpectrumB = (c > 0) && (b[c] == spectrumBSource);

        /* The staged add of the previous hop must reach the ring before this emit reads the
           slots it covers — the deadline backstop of M7 05, a no-op when processPending already
           drained between the callbacks. */
#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
        auto drain = StageClock::now();
#endif
        channel.ola.flushPending();
#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
        stageTimes.drainNs += nsSince(drain);
#endif

#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
        auto lap = StageClock::now();
#endif
        channel.a.push(a[c], hopValue);
        channel.b.push(b[c], hopValue);
#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
        stageTimes.pushNs += nsSince(lap);
        lap = StageClock::now();
#endif
        channel.a.extractWindowed(window.data(), grainA.data());
        if (!shareSpectrumB)
            channel.b.extractWindowed(window.data(), grainB.data());
#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
        stageTimes.extractNs += nsSince(lap);
        lap = StageClock::now();
#endif
        transform->forward(grainA.data(), spectrumA.data());
        if (!shareSpectrumB)
        {
            transform->forward(grainB.data(), spectrumB.data());
            spectrumBSource = b[c];
        }
#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
        stageTimes.forwardNs += nsSince(lap);
        lap = StageClock::now();
#endif
        fft::multiplyHalfSpectrum(spectrumA.data(), spectrumB.data(), spectrumProduct.data(),
                                  sizeFValue);
#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
        stageTimes.multiplyNs += nsSince(lap);
        lap = StageClock::now();
#endif
        transform->inverse(spectrumProduct.data(), impulse.data());
#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
        stageTimes.inverseNs += nsSince(lap);
        lap = StageClock::now();
#endif
        channel.ola.emitAndStage(impulse.data(), wetGain, out[c]);

        const int channelTransforms = 3 - (shareSpectrumB ? 1 : 0);
        transformsExecutedValue += static_cast<std::uint64_t>(channelTransforms);
        transformsInLastHop = transformsInLastHop + channelTransforms;
#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
        stageTimes.olaNs += nsSince(lap);
    }
    stageTimes.hopCalls += 1;
#else
    }
#endif
}
}
