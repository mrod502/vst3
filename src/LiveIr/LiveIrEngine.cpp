#include "LiveIrEngine.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <stdexcept>

namespace liveir
{
namespace
{
bool isPowerOfTwo(int value) noexcept
{
    return value >= 2 && (value & (value - 1)) == 0;
}

void zeroKernel(convolve::KernelSpectra& kernel) noexcept
{
    const int rowFloats = kernel.transformSize() + 2;
    for (int partition = 0; partition < kernel.partitions(); ++partition)
        std::fill_n(kernel.row(partition), rowFloats, 0.0f);
}

/* The window in whole hops, rounded down. The spread is r = ceil(K / window), which keeps a build
   inside ceil(K / ceil(K / window)) <= window hops only while window is an integer: with a
   fractional window the ceil on r undershoots and the build finishes after the next deadline is
   already due, so the capture period becomes the build time and the filter never lands. At 48 kHz
   and H = 256 the shipped U = 100 ms is 18.75 hops, whose ceil-K overshoot is one hop. */
int windowHopsFor(double milliseconds, double sampleRate, int hop) noexcept
{
    const double samples = milliseconds * sampleRate * 0.001;
    if (!(samples >= static_cast<double>(hop)))
        return 1; ///< includes a NaN or a sub-hop request: one hop is the finest window there is
    return static_cast<int>(samples / static_cast<double>(hop));
}

/* The fade in whole hops, rounded up: the hop that lands past the requested length is the one that
   assigns w = 1, so the fade lasts the requested milliseconds within one hop (05 C7). */
int fadeHopsFor(double milliseconds, double sampleRate, int hop) noexcept
{
    const double samples = milliseconds * sampleRate * 0.001;
    if (!(samples > 0.0))
        return 1;
    return std::max(1, static_cast<int>(std::ceil(samples / static_cast<double>(hop))));
}

/** The house ramp (engine::MixEngine's Ramp with start 0 and target 1): progress over the length,
    the last step assigning the target rather than evaluating the line at 1.0. */
float fadeWeightAt(int step, int steps) noexcept
{
    if (step >= steps)
        return 1.0f;
    return static_cast<float>(step) / static_cast<float>(steps);
}
}

LiveIrEngine::LiveIrEngine(const grain::TransformFactory& factory) noexcept
    : transformFactory(&factory)
{
}

void LiveIrEngine::prepare(const engine::EngineConfig& config)
{
    const int length = config.irLength;
    const int hop = config.hop;
    if (length <= 0 || hop <= 0 || length % hop != 0)
        throw std::invalid_argument("IR length must be a positive multiple of the hop");
    if (!isPowerOfTwo(hop))
        throw std::invalid_argument("the hop must be a power of two >= 2, so F = 2P is one too");
    if (config.maxChannels <= 0)
        throw std::invalid_argument("channel capacity must be positive");

    /* R is a declaration the host acts on, so a figure above the wet path's own delay would have
       the host compensate for a delay this engine does not take (D-004). Below it is honest: the
       unclaimed part of W is part of the sound, the way mode 1's R < L is. */
    if (config.latencySamples < 0 || config.latencySamples > hop)
        throw std::invalid_argument("declared latency must lie within [0, hop]");

    /* Everything that can throw runs against locals, so a refused configuration leaves the members
       of the one that worked standing — the scheduler's discipline for a re-prepare. */
    auto nextTransform = transformFactory->create(2 * hop);
    assert(nextTransform != nullptr && nextTransform->size() == 2 * hop);

    std::vector<Channel> nextChannels(static_cast<std::size_t>(config.maxChannels));
    for (Channel& channel : nextChannels)
    {
        channel.snapshot.prepare(length, hop);
        channel.convolver.prepare(hop, length / hop, *nextTransform);
        channel.taps.assign(static_cast<std::size_t>(length), 0.0f);
    }
    conditioner.prepare(length, hop, *nextTransform);

    irLengthValue = length;
    hopValue = hop;
    partitionsValue = length / hop;
    sizeFValue = 2 * hop;
    reportedLatency = config.latencySamples;
    sampleRateValue = config.sampleRate;
    transform = std::move(nextTransform);
    channels = std::move(nextChannels);
    capture.assign(static_cast<std::size_t>(length), 0.0f);
    recomputeSchedule();

    reset();
}

void LiveIrEngine::reset()
{
    for (Channel& channel : channels)
    {
        channel.snapshot.reset();
        channel.convolver.reset();
        zeroKernel(channel.convolver.kernelSlot(0));
        zeroKernel(channel.convolver.kernelSlot(1));
        std::fill(channel.taps.begin(), channel.taps.end(), 0.0f);
    }
    std::fill(capture.begin(), capture.end(), 0.0f);
    conditioner.reset();

    // A fade is never resumed across a re-prepare: the machine restarts held, at (1, 0), with the
    // first hop due.
    phaseValue = Phase::Held;
    activeSlotValue = 0;
    buildCursorValue = 0;
    fadeStepValue = 0;
    hopsSinceCaptureValue = windowHopsValue;
    activeWeightValue = 1.0f;
    incomingWeightValue = 0.0f;
    weight0Value = 1.0f;
    weight1Value = 0.0f;
    flipAfterHop = false;
    captureCountValue = 0;
    supersededBuildCountValue = 0;
    transitionCountValue = 0;
}

void LiveIrEngine::setFrozen(bool frozen) noexcept
{
    if (frozen == frozenFlag)
        return;
    frozenFlag = frozen;
    // Releasing the hold *is* the capture (D-049): the deadline is already met, so the next hop
    // latches — superseding a build still in flight, which is the machine's only reachable supersede
    // now that r keeps every build inside the window that asked for it.
    if (!frozen)
        hopsSinceCaptureValue = windowHopsValue;
}

void LiveIrEngine::setUpdateIntervalMilliseconds(double milliseconds) noexcept
{
    if (milliseconds == updateIntervalMs)
        return;
    updateIntervalMs = milliseconds;
    recomputeSchedule();
}

void LiveIrEngine::setFadeMilliseconds(double milliseconds) noexcept
{
    if (milliseconds == fadeMs)
        return;
    fadeMs = milliseconds;
    recomputeSchedule();
}

const convolve::KernelSpectra& LiveIrEngine::activeKernel(int channel) const noexcept
{
    assert(channel >= 0 && channel < static_cast<int>(channels.size()));
    return channels[static_cast<std::size_t>(channel)].convolver.kernelSlot(activeSlotValue);
}

void LiveIrEngine::recomputeSchedule() noexcept
{
    if (hopValue <= 0 || partitionsValue <= 0)
    {
        windowHopsValue = 1;
        fadeHopsValue = 1;
        forwardsPerHopValue = 1;
        return;
    }
    windowHopsValue = windowHopsFor(updateIntervalMs, sampleRateValue, hopValue);
    fadeHopsValue = fadeHopsFor(fadeMs, sampleRateValue, hopValue);
    forwardsPerHopValue = (partitionsValue + windowHopsValue - 1) / windowHopsValue;
}

void LiveIrEngine::latchCapture(int numChannels) noexcept
{
    for (int c = 0; c < numChannels; ++c)
    {
        Channel& channel = channels[static_cast<std::size_t>(c)];
        channel.snapshot.read(capture.data());
        conditioner.condition(capture.data(), channel.taps.data());
    }
    buildCursorValue = 0;
    hopsSinceCaptureValue = 0;
    ++captureCountValue;
}

void LiveIrEngine::applyWeights() noexcept
{
    /* Equal-power, (√(1 - u), √u), applied unrenormalised: the blended kernel's energy is the figure
       05 C3 measures, and a gain coupled to it would hide exactly that (D-049). The endpoints stay
       exact — √0 and √1 are 0 and 1 — so a fade still opens at (1, 0) and closes at (0, 1). */
    const float ramp = phaseValue == Phase::Fading ? fadeWeightAt(fadeStepValue, fadeHopsValue)
                                                   : 0.0f;
    incomingWeightValue = std::sqrt(ramp);
    activeWeightValue = std::sqrt(1.0f - ramp);
    weight0Value = activeSlotValue == 0 ? activeWeightValue : incomingWeightValue;
    weight1Value = activeSlotValue == 0 ? incomingWeightValue : activeWeightValue;
    flipAfterHop = incomingWeightValue == 1.0f;
}

void LiveIrEngine::stepSchedule(int numChannels) noexcept
{
    const bool due = !frozenFlag && hopsSinceCaptureValue >= windowHopsValue;
    if (due && phaseValue == Phase::Held)
    {
        phaseValue = Phase::Building;
        latchCapture(numChannels);
    }
    else if (due && phaseValue == Phase::Building)
    {
        /* A newer capture wins: the build is discarded and restarted, never queued, because a queue
           of IRs is a delay line of filters. The rows the discarded pass wrote stay in the incoming
           slot until the restart overwrites them, and that slot is read at weight 0 for the whole of
           a build, so nothing it holds can reach a sample. */
        latchCapture(numChannels);
        ++supersededBuildCountValue;
    }
    // A deadline that lands inside a fade stays pending: cutting a fade short is the one
    // discontinuity this machine could cause itself, and a discarded fade cannot un-hear the part
    // of itself it already played.

    if (phaseValue == Phase::Building)
    {
        const int incomingSlot = 1 - activeSlotValue;
        bool complete = true;
        for (int c = 0; c < numChannels; ++c)
        {
            Channel& channel = channels[static_cast<std::size_t>(c)];
            const bool reachedLast = conditioner.refresh(channel.taps.data(),
                                                         channel.convolver.kernelSlot(incomingSlot),
                                                         buildCursorValue,
                                                         forwardsPerHopValue);
            complete = complete && reachedLast;
        }
        buildCursorValue = std::min(partitionsValue, buildCursorValue + forwardsPerHopValue);
        if (complete)
        {
            phaseValue = Phase::Fading;
            fadeStepValue = 0;
        }
    }

    if (phaseValue == Phase::Fading)
        ++fadeStepValue;

    applyWeights();
    ++hopsSinceCaptureValue;
}

void LiveIrEngine::processHop(const float* const* a, const float* const* b, float* const* out,
                              int numChannels)
{
    assert(numChannels > 0 && numChannels <= static_cast<int>(channels.size()));
    assert(hopValue > 0);

    for (int c = 0; c < numChannels; ++c)
        channels[static_cast<std::size_t>(c)].snapshot.push(b[c], hopValue);

    stepSchedule(numChannels);

    for (int c = 0; c < numChannels; ++c)
    {
        Channel& channel = channels[static_cast<std::size_t>(c)];
        channel.convolver.processHop(a[c], out[c], weight0Value, weight1Value);
    }

    if (flipAfterHop)
    {
        // The swap is an index flip, not a memcpy of K x (P+1) floats. The weights this hop applied
        // were exactly (0, 1) against the old numbering, so the exchange moves no sample; the pair
        // recomputes at the next hop's (1, 0) against the new active slot.
        activeSlotValue = 1 - activeSlotValue;
        phaseValue = Phase::Held;
        fadeStepValue = 0;
        flipAfterHop = false;
        ++transitionCountValue;
    }
}

std::size_t LiveIrEngine::footprintBytes() const noexcept
{
    std::size_t bytes = capture.size() * sizeof(float) + conditioner.scratchBytes();
    for (const Channel& channel : channels)
        bytes += channel.convolver.spectrumBytes() + channel.snapshot.footprintBytes()
                 + channel.taps.size() * sizeof(float);
    return bytes;
}
}
