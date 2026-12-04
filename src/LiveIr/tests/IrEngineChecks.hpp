#pragma once

/** The item-04 acceptance legs: `liveir::LiveIrEngine` as the seam's second implementation.

    Two programs include this header — one on `fft::Dft`, one on `fft::JuceFft` — so the contract is
    proven against both transforms through one `grain::TransformFactory`. Every expectation comes
    from the harness's own Hann and its own copy of the input streams; the engine under test produces
    no part of what it is compared against (F-017). The allocation legs are absent here by design:
    they belong to the one binary that replaces `operator new`.

    The stream convention the delta legs depend on: hop n writes the block the host reads at hop n,
    and that block carries the convolution of the frames up to n-1, so an event at time t reaches the
    concatenated seam stream at t + hop. That offset is `W = P` and it is what criterion 1 measures,
    not an assumption in it.

    Every engine whose stream is compared against one of the per-hop models below is pinned to
    `pinPerHopRebuild` — 05's schedule at its floor, which is 04's every-hop rebuild. The update
    window, the spread and the crossfade are `IrUpdateChecks.hpp`'s subject. */

#include "IrSnapshotChecks.hpp"

#include <LiveIrEngine.hpp>

#include <ChannelMap.hpp>
#include <Engine.hpp>
#include <GrainEngine.hpp>
#include <HopScheduler.hpp>

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace liveircheck
{
/** The rate every leg here prepares at — the same one `engineConfigFor` writes. */
inline constexpr double kReferenceSampleRate = 48000.0;

/** The shell's four hop sizes, spelled out for the reason 03 spells them in its length-set leg: the
    JUCE-light test cannot read the shell's header and the leg is the cross-check between them. */
inline constexpr int kShippedHopValues[] = { 64, 128, 256, 512 };

inline double millisecondsOf(int samples) noexcept
{
    return 1000.0 * static_cast<double>(samples) / kReferenceSampleRate;
}

/** 05's schedule at its floor, which is 04's behaviour: a one-hop window and a one-hop fade make
    every hop latch, forward all K partitions and be heard in the same hop. The shipped default is
    `U` = 100 ms with a 50 ms crossfade, and no per-hop kernel model can predict a kernel that was
    latched a window ago — so every engine whose stream is compared against a per-hop model is
    pinned here, and `IrUpdateChecks.hpp` is where the window itself is under test.

    The fade is half a hop so the ceiling in `setFadeMilliseconds` cannot round a one-ulp-long
    half-hop up to two hops and make this a two-hop fade. */
inline void pinPerHopRebuild(liveir::LiveIrEngine& engine, int hop)
{
    engine.setUpdateIntervalMilliseconds(millisecondsOf(hop));
    engine.setFadeMilliseconds(millisecondsOf(hop) * 0.5);
}

inline engine::EngineConfig engineConfigFor(int irLength, int hop, int latency, int channels)
{
    engine::EngineConfig config;
    config.sampleRate = kReferenceSampleRate;
    config.hop = hop;
    config.maxChannels = channels;
    config.latencySamples = latency;
    config.grainLength = 0;
    config.irLength = irLength;
    return config;
}

inline std::vector<std::vector<float>> streamsOf(int channels, int samples, unsigned seed,
                                                 float amplitude = 0.25f)
{
    std::vector<std::vector<float>> out;
    for (int channel = 0; channel < channels; ++channel)
        out.push_back(noise(static_cast<std::size_t>(samples),
                            seed + static_cast<unsigned>(channel), amplitude));
    return out;
}

inline std::vector<std::vector<float>> silentStreamsOf(int channels, int samples)
{
    return std::vector<std::vector<float>>(
        static_cast<std::size_t>(channels), std::vector<float>(static_cast<std::size_t>(samples), 0.0f));
}

/** One engine's hop loop over a stretch of the given streams, written into @p out at frame @p from. */
inline void driveHops(liveir::LiveIrEngine& engine, int hop, int from, int hops,
                      const std::vector<std::vector<float>>& a,
                      const std::vector<std::vector<float>>& b, std::vector<std::vector<float>>& out)
{
    const int channels = static_cast<int>(a.size());
    std::vector<const float*> aPointers(static_cast<std::size_t>(channels));
    std::vector<const float*> bPointers(static_cast<std::size_t>(channels));
    std::vector<float*> outPointers(static_cast<std::size_t>(channels));
    for (int channel = 0; channel < channels; ++channel)
        outPointers[static_cast<std::size_t>(channel)] =
            out[static_cast<std::size_t>(channel)].data()
            + static_cast<std::ptrdiff_t>(from) * hop;

    for (int h = 0; h < hops; ++h)
    {
        const std::ptrdiff_t offset = static_cast<std::ptrdiff_t>(from + h) * hop;
        for (int channel = 0; channel < channels; ++channel)
        {
            aPointers[static_cast<std::size_t>(channel)] =
                a[static_cast<std::size_t>(channel)].data() + offset;
            bPointers[static_cast<std::size_t>(channel)] =
                b[static_cast<std::size_t>(channel)].data() + offset;
            outPointers[static_cast<std::size_t>(channel)] =
                out[static_cast<std::size_t>(channel)].data() + offset;
        }
        engine.processHop(aPointers.data(), bPointers.data(), outPointers.data(), channels);
    }
}

/** The hop loop, driven directly: no scheduler, so nothing but the seam is exercised. */
inline std::vector<std::vector<float>> runSeam(const grain::TransformFactory& factory, int irLength,
                                               int hop, int latency,
                                               const std::vector<std::vector<float>>& a,
                                               const std::vector<std::vector<float>>& b, int hops)
{
    liveir::LiveIrEngine engine(factory);
    engine.prepare(engineConfigFor(irLength, hop, latency, static_cast<int>(a.size())));
    pinPerHopRebuild(engine, hop);
    auto out = silentStreamsOf(static_cast<int>(a.size()), hops * hop);
    driveHops(engine, hop, 0, hops, a, b, out);
    return out;
}

/** The same streams through `HopScheduler`, which is what turns a host callback plan into hops. */
inline std::vector<std::vector<float>> runScheduled(const grain::TransformFactory& factory,
                                                    int irLength, int hop, int latency, int hostBlock,
                                                    const std::vector<std::vector<float>>& a,
                                                    const std::vector<std::vector<float>>& b,
                                                    int channelsOut)
{
    const int chA = static_cast<int>(a.size());
    const int chB = static_cast<int>(b.size());
    const int total = static_cast<int>(a[0].size());

    liveir::LiveIrEngine engine(factory);
    engine.prepare(engineConfigFor(irLength, hop, latency, channelsOut));
    pinPerHopRebuild(engine, hop);

    engine::HopScheduler scheduler(engine);
    engine::SchedulerConfig schedulerConfig;
    schedulerConfig.engine = engineConfigFor(irLength, hop, latency, channelsOut);
    schedulerConfig.channels = chA;
    schedulerConfig.sidechainChannels = chB;
    schedulerConfig.maxHostBlock = 2048;
    schedulerConfig.map = engine::ChannelMap::resolve(chA, chB, channelsOut).map;
    scheduler.prepare(schedulerConfig);

    auto out = silentStreamsOf(channelsOut, total);

    for (int done = 0; done < total; done += hostBlock)
    {
        const int chunk = std::min(hostBlock, total - done);
        std::vector<const float*> aPointers(static_cast<std::size_t>(chA));
        std::vector<const float*> bPointers(static_cast<std::size_t>(chB));
        std::vector<float*> outPointers(static_cast<std::size_t>(channelsOut));
        for (int channel = 0; channel < chA; ++channel)
            aPointers[static_cast<std::size_t>(channel)] =
                a[static_cast<std::size_t>(channel)].data() + done;
        for (int channel = 0; channel < chB; ++channel)
            bPointers[static_cast<std::size_t>(channel)] =
                b[static_cast<std::size_t>(channel)].data() + done;
        for (int channel = 0; channel < channelsOut; ++channel)
            outPointers[static_cast<std::size_t>(channel)] =
                out[static_cast<std::size_t>(channel)].data() + done;
        scheduler.process(aPointers.data(), chB > 0 ? bPointers.data() : nullptr,
                          outPointers.data(), channelsOut, chunk);
    }
    return out;
}

/** The harness's own kernel from its own capture: Hann, then unit L2, in double. */
inline std::vector<double> harnessTaps(const std::vector<float>& capture)
{
    std::vector<double> taps(capture.size(), 0.0);
    double energy = 0.0;
    for (std::size_t i = 0; i < capture.size(); ++i)
    {
        taps[i] = hannAt(static_cast<int>(i), static_cast<int>(capture.size()))
                  * static_cast<double>(capture[i]);
        energy += taps[i] * taps[i];
    }
    if (!(energy > 0.0) || !std::isfinite(energy))
        return std::vector<double>(capture.size(), 0.0);
    const double gain = 1.0 / std::sqrt(energy);
    for (double& tap : taps)
        tap *= gain;
    return taps;
}

/** The capture the engine holds at the end of hop @p hopIndex, below-zero absolute indices read as
    silence — the rule under test, applied by the reference too. */
inline std::vector<float> harnessCapture(const std::vector<float>& b, int hopIndex, int hop,
                                         int irLength)
{
    std::vector<float> capture(static_cast<std::size_t>(irLength), 0.0f);
    const std::ptrdiff_t base = static_cast<std::ptrdiff_t>(hopIndex + 1) * hop - irLength;
    for (int i = 0; i < irLength; ++i)
    {
        const std::ptrdiff_t index = base + i;
        if (index >= 0)
            capture[static_cast<std::size_t>(i)] = b[static_cast<std::size_t>(index)];
    }
    return capture;
}

/** C1: an impulse in A returns the conditioned kernel at the output, arriving one hop later — the
    block the host reads at hop n carries the convolution of the frames behind it.
    @p sidePeriodic swaps the capture for a hop-periodic carrier: `L/H` is an integer, so the carrier
    has the same phase at every hop boundary, which makes the kernel fixed for the whole run and
    leaves it deliberately asymmetric — a kernel read in the wrong order cannot land inside the rung. */
inline void expectADeltaInAreturnsTheKernelAtTheWetDelay(const grain::TransformFactory& factory,
                                                         int irLength, int hop, bool sidePeriodic)
{
    const int lengthHops = irLength / hop;
    const int probeHop = lengthHops + 1;
    const int hops = probeHop + lengthHops + 2;
    const int total = hops * hop;

    std::vector<float> side(static_cast<std::size_t>(total), 0.5f);
    if (sidePeriodic)
    {
        for (std::size_t n = 0; n < side.size(); ++n)
            side[n] = 0.5f * static_cast<float>(
                                 std::sin(2.0 * kPi * static_cast<double>(n)
                                          / static_cast<double>(hop)));
    }

    const int probe = probeHop * hop + 1;      // off the hop grid: F-035
    std::vector<float> mainStream(static_cast<std::size_t>(total), 0.0f);
    mainStream[static_cast<std::size_t>(probe)] = 1.0f;

    const auto out = runSeam(factory, irLength, hop, hop, { mainStream }, { side }, hops);
    REQUIRE(out.size() == 1);

    const auto want = harnessTaps(harnessCapture(side, probeHop, hop, irLength));
    const double peak = peakAbs(want);
    REQUIRE(peak > 0.0);
    const int start = probe + hop;

    INFO("L_ir=" << irLength << " hop=" << hop);
    // Silence before the response, on the rung rather than exactly: the impulse's frame reaches the
    // blocks around it through the transform, and the round trip leaves ~1e-11 of the kernel's own
    // scale where the analytic answer is zero.
    for (int i = 0; i < start; ++i)
    {
        INFO("i=" << i << " before the response");
        CHECK(std::abs(out[0][static_cast<std::size_t>(i)]) <= kShapeTolerance * peak);
    }

    double worst = 0.0;
    for (int k = 0; k < irLength; ++k)
    {
        const double got = out[0][static_cast<std::size_t>(start + k)];
        worst = std::max(worst, std::abs(got - want[static_cast<std::size_t>(k)]));
    }
    INFO("kernel peak=" << peak << " worst=" << worst << " rung=" << kShapeTolerance * peak);
    CHECK(worst <= kShapeTolerance * peak);

    // The window's own head is zero and the response is over one tap past the kernel. The tail tap is
    // not zero — a periodic Hann's last sample is small but real — and the shape loop above is what
    // pins it.
    CHECK(std::abs(out[0][static_cast<std::size_t>(start)]) <= kShapeTolerance * peak);
    CHECK(std::abs(out[0][static_cast<std::size_t>(start + irLength)]) <= kShapeTolerance * peak);

    if (sidePeriodic)
    {
        auto mirrored = want;
        std::reverse(mirrored.begin(), mirrored.end());
        const double away = maxAbsDiff(want, mirrored);
        INFO("distance from the mirrored kernel=" << away);
        CHECK(away > 0.5 * peak);
    }
}

/** C2: an impulse in B makes the wet path a unit-gain delay of A. The tap sits wherever the snapshot
    has carried the impulse and the delay beyond `P` is that position, which slides one hop every hop
    — so the reference resolves it per emitted block rather than once for the run. Position 0 is the
    window's own zero, the one hop whose capture is silent and whose output is silence with it. */
inline void expectADeltaInBdelaysTheInputStream(const grain::TransformFactory& factory, int irLength,
                                                int hop)
{
    const int lengthHops = irLength / hop;
    const int deltaHop = lengthHops + 1;
    const int hops = deltaHop + 2 * lengthHops + 2;
    const int total = hops * hop;
    const int deltaIndex = deltaHop * hop;

    std::vector<float> side(static_cast<std::size_t>(total), 0.0f);
    side[static_cast<std::size_t>(deltaIndex)] = 1.0f;
    const auto mainStream = streamsOf(1, total, 4202U);

    const auto out = runSeam(factory, irLength, hop, hop, mainStream, { side }, hops);
    REQUIRE(out.size() == 1);

    double peak = 0.0;
    for (const float sample : mainStream[0])
        peak = std::max(peak, static_cast<double>(std::abs(sample)));
    REQUIRE(peak > 0.0);

    double worst = 0.0;
    long copied = 0;
    long silenced = 0;
    for (int m = 0; m < total; ++m)
    {
        const int emitHop = m / hop;
        const int position = deltaIndex + irLength - (emitHop + 1) * hop;
        const bool inside = position >= 0 && position < irLength;
        const double taper = inside ? hannAt(position, irLength) : 0.0;

        const int from = m - hop - position;
        double want = 0.0;
        if (inside && taper > 0.0 && from >= 0)
            want = static_cast<double>(mainStream[0][static_cast<std::size_t>(from)]);
        if (inside && taper == 0.0)
            ++silenced;

        const double got = out[0][static_cast<std::size_t>(m)];
        worst = std::max(worst, std::abs(got - want));
        if (want != 0.0)
            ++copied;
    }
    INFO("L_ir=" << irLength << " hop=" << hop << " peak=" << peak << " worst=" << worst
         << " copied=" << copied << " silenced=" << silenced);
    CHECK(copied > irLength / 4);
    CHECK(silenced == hop);
    CHECK(worst <= kShapeTolerance * peak);
}

/** C3: the host's callback plan never reaches the DSP. Every plan `02` uses, at `R = H` (`F-006`
    keeps `R = 0` off the scheduler), byte-identical to each other and to the same streams driven one
    hop at a time at the seam, less the `R`-sample pre-fill the scheduler owes the declared latency. */
inline void expectCallbackPlanIsInvisibleAtTheSeam(const grain::TransformFactory& factory,
                                                   int irLength, int hop)
{
    const int hops = 2 * (irLength / hop) + 6;
    const int total = hops * hop;
    const auto a = streamsOf(1, total, 4303U);
    const auto b = streamsOf(1, total, 4304U);
    const auto seam = runSeam(factory, irLength, hop, hop, a, b, hops);
    REQUIRE(seam.size() == 1);

    std::vector<float> baseline;
    for (const int block : { 1, 2, 7, 127, 128, 129, 256, 1024 })
    {
        const auto streamed = runScheduled(factory, irLength, hop, hop, block, a, b, 1);
        REQUIRE(streamed.size() == 1);
        REQUIRE(streamed[0].size() == static_cast<std::size_t>(total));

        INFO("hostBlock=" << block);
        if (baseline.empty())
            baseline = streamed[0];

        for (std::size_t i = 0; i < streamed[0].size(); ++i)
        {
            INFO("i=" << i << " against the first plan");
            CHECK(streamed[0][i] == baseline[i]);

            const double want = i >= static_cast<std::size_t>(hop)
                                    ? static_cast<double>(seam[0][i - static_cast<std::size_t>(hop)])
                                    : 0.0;
            INFO("i=" << i << " against the hop-at-a-time seam run shifted by R");
            CHECK(std::abs(static_cast<double>(streamed[0][i]) - want) == 0.0);
        }
    }
}

/** C4: the two delays are different members of one object and a leg tells them apart, at every
    configuration in the shipped set and against mode 1, which shares `R` and not `W`. */
inline void expectTheTwoDelaysPerConfiguration(const grain::TransformFactory& factory)
{
    for (const int irLength : liveir::irLengthValues)
    {
        for (const int hop : kShippedHopValues)
        {
            for (const int latency : { 0, hop / 2, hop })
            {
                liveir::LiveIrEngine engine(factory);
                engine.prepare(engineConfigFor(irLength, hop, latency, 2));

                INFO("L_ir=" << irLength << " hop=" << hop << " R=" << latency);
                CHECK(engine.wetDelaySamples() == hop);
                CHECK(engine.latencySamples() == latency);
                CHECK(engine.irLength() == irLength);
                CHECK(engine.partitions() == irLength / hop);
                CHECK(engine.transformSize() == 2 * hop);
            }
        }
    }

    for (const int hop : kShippedHopValues)
    {
        for (const int length : { 2 * hop, 8 * hop })
        {
            for (const int latency : { 0, hop / 2, hop })
            {
                auto config = engineConfigFor(length, hop, latency, 1);
                config.grainLength = length;
                grain::GrainConvolutionEngine modeOne(factory);
                liveir::LiveIrEngine modeTwo(factory);
                modeOne.prepare(config);
                modeTwo.prepare(config);

                INFO("hop=" << hop << " length=" << length << " R=" << latency);
                CHECK(modeTwo.latencySamples() == modeOne.latencySamples());
                CHECK(modeTwo.wetDelaySamples() == hop);
                CHECK(modeOne.wetDelaySamples() == length);
                CHECK(modeTwo.wetDelaySamples() != modeOne.wetDelaySamples());
            }
        }
    }
}

/** C6: nothing survives `reset()`. The second take's first hops are byte-identical to the same hops
    on an engine that never ran the first take, which is the only way the delay line — the state a
    `reset()` that touches only histories leaves behind — can show up. */
inline void expectNothingSurvivesReset(const grain::TransformFactory& factory, int irLength, int hop)
{
    const int lengthHops = irLength / hop;
    const int firstTake = 2 * lengthHops + 4;
    const int secondTake = lengthHops + 3;

    const auto firstA = streamsOf(2, firstTake * hop, 4505U, 0.9f);
    const auto firstB = streamsOf(2, firstTake * hop, 4506U, 0.9f);
    const auto secondA = streamsOf(2, secondTake * hop, 4507U);
    const auto secondB = streamsOf(2, secondTake * hop, 4508U);

    liveir::LiveIrEngine warm(factory);
    warm.prepare(engineConfigFor(irLength, hop, hop, 2));
    liveir::LiveIrEngine fresh(factory);
    fresh.prepare(engineConfigFor(irLength, hop, hop, 2));
    pinPerHopRebuild(warm, hop);
    pinPerHopRebuild(fresh, hop);

    auto afterReset = silentStreamsOf(2, secondTake * hop);
    auto neverRan = silentStreamsOf(2, secondTake * hop);

    auto discard = silentStreamsOf(2, firstTake * hop);
    driveHops(warm, hop, 0, firstTake, firstA, firstB, discard);
    warm.reset();
    driveHops(warm, hop, 0, secondTake, secondA, secondB, afterReset);
    driveHops(fresh, hop, 0, secondTake, secondA, secondB, neverRan);

    for (int channel = 0; channel < 2; ++channel)
    {
        for (int i = 0; i < secondTake * hop; ++i)
        {
            INFO("channel=" << channel << " i=" << i << " (second take, after reset)");
            CHECK(afterReset[static_cast<std::size_t>(channel)][static_cast<std::size_t>(i)]
                  == neverRan[static_cast<std::size_t>(channel)][static_cast<std::size_t>(i)]);
        }
    }
}

/** C1/C2's "and nothing else": with one side silent the wet path has nothing to convolve, so a dry
    leak or a sidechain leak shows up as a non-zero stream where the model says silence. */
inline void expectNeitherInputReachesTheOutputUnconvolved(const grain::TransformFactory& factory,
                                                          int irLength, int hop)
{
    const int hops = 3 * (irLength / hop) + 4;
    const int total = hops * hop;

    const auto busy = streamsOf(1, total, 4101U);
    const auto quiet = silentStreamsOf(1, total);

    const auto withQuietMain = runSeam(factory, irLength, hop, hop, quiet, busy, hops);
    const auto withQuietSide = runSeam(factory, irLength, hop, hop, busy, quiet, hops);

    for (int leg = 0; leg < 2; ++leg)
    {
        const auto& out = leg == 0 ? withQuietMain : withQuietSide;
        INFO("leg " << leg << (leg == 0 ? ": A silent" : ": B silent"));
        REQUIRE(out.size() == 1);
        for (std::size_t i = 0; i < out[0].size(); ++i)
        {
            INFO("i=" << i);
            CHECK(std::abs(out[0][i]) == 0.0f);
        }
    }
}

/** C5's totality half, where Catch2 may allocate: a run that carries a non-finite sample through the
    sidechain and out the other end, with nothing allowed to escape `processHop`. */
inline void expectProcessHopIsTotal(const grain::TransformFactory& factory, int irLength, int hop)
{
    const int hops = 2 * (irLength / hop) + 4;
    const int total = hops * hop;
    auto a = streamsOf(2, total, 4151U);
    auto b = streamsOf(2, total, 4152U);
    b[0][static_cast<std::size_t>(hops * hop / 3)] = std::numeric_limits<float>::quiet_NaN();
    b[1][static_cast<std::size_t>(hops * hop / 2)] = std::numeric_limits<float>::infinity();

    liveir::LiveIrEngine engine(factory);
    engine.prepare(engineConfigFor(irLength, hop, hop, 2));
    pinPerHopRebuild(engine, hop);
    auto out = silentStreamsOf(2, total);

    CHECK_NOTHROW(driveHops(engine, hop, 0, hops, a, b, out));

    // The capture that carried it is silent, so the non-finite sample cannot reach the stream — and
    // the count says the refusal happened rather than the sample being averaged away.
    for (int channel = 0; channel < 2; ++channel)
        for (std::size_t i = 0; i < out[static_cast<std::size_t>(channel)].size(); ++i)
        {
            INFO("channel=" << channel << " i=" << i);
            CHECK(std::isfinite(out[static_cast<std::size_t>(channel)][i]));
        }
    CHECK(engine.silentKernelCount() > 0);
}

/** C7: with `L_ir ≫ hop` the first hops are ordinary — finite, and what one formula produces: the
    kernel built from a capture that is mostly below-zero silence, convolved with the A samples that
    exist. No warm-up state and no special case appear in either the engine or the reference. */
inline void expectTheFirstHopsAreNotSpecial(const grain::TransformFactory& factory, int irLength,
                                            int hop, int hops)
{
    const int total = hops * hop;
    const auto a = streamsOf(1, total, 4607U);
    const auto b = streamsOf(1, total, 4608U);

    const auto out = runSeam(factory, irLength, hop, 0, a, b, hops);
    REQUIRE(out.size() == 1);

    double peak = 0.0;
    for (int m = 0; m < total; ++m)
    {
        const int emitHop = m / hop;
        const auto taps = harnessTaps(harnessCapture(b[0], emitHop, hop, irLength));
        for (const double tap : taps)
            peak = std::max(peak, std::abs(tap));

        double want = 0.0;
        for (int k = 0; k < irLength; ++k)
        {
            const int from = m - hop - k;
            if (from < 0)
                break;
            want += taps[static_cast<std::size_t>(k)]
                    * static_cast<double>(a[0][static_cast<std::size_t>(from)]);
        }
        const double got = out[0][static_cast<std::size_t>(m)];
        INFO("hop=" << emitHop << " m=" << m << " want=" << want << " got=" << got);
        CHECK(std::isfinite(got));
        CHECK(std::abs(got - want) <= kShapeTolerance * peak);
    }

    // Continuous across the boundary the cold capture sits on: the largest step inside the first two
    // hops stays at the kernel's own scale rather than jumping.
    double worstStep = 0.0;
    for (int i = 1; i < std::min(2 * hop, total); ++i)
    {
        const double step = std::abs(static_cast<double>(out[0][static_cast<std::size_t>(i)])
                                     - static_cast<double>(out[0][static_cast<std::size_t>(i - 1)]));
        worstStep = std::max(worstStep, step);
    }
    INFO("largest step across the cold start=" << worstStep << " kernel peak=" << peak);
    CHECK(worstStep <= 2.0 * peak);
}

/** C8: the same input twice is byte-identical, and a run whose two halves carry the same period is
    byte-identical across its own halves — a state that depends on elapsed hops rather than on the
    signal shows there and nowhere else. */
inline void expectDeterminismAndHalfPeriodicity(const grain::TransformFactory& factory, int irLength,
                                                int hop)
{
    const int lengthHops = irLength / hop;
    const int periodHops = lengthHops + 3;
    const int warmupHops = lengthHops + 1;
    const int hops = warmupHops + 2 * periodHops;
    const int total = hops * hop;
    const int periodSamples = periodHops * hop;

    auto a = silentStreamsOf(1, total);
    auto b = silentStreamsOf(1, total);
    const auto periodA = noise(static_cast<std::size_t>(periodSamples), 4708U);
    const auto periodB = noise(static_cast<std::size_t>(periodSamples), 4709U);
    for (int m = 0; m < total; ++m)
    {
        a[0][static_cast<std::size_t>(m)] = periodA[static_cast<std::size_t>(m % periodSamples)];
        b[0][static_cast<std::size_t>(m)] = periodB[static_cast<std::size_t>(m % periodSamples)];
    }

    const auto first = runSeam(factory, irLength, hop, hop, a, b, hops);
    const auto second = runSeam(factory, irLength, hop, hop, a, b, hops);
    REQUIRE(first.size() == second.size());
    REQUIRE(first[0].size() == second[0].size());

    for (std::size_t i = 0; i < first[0].size(); ++i)
    {
        INFO("i=" << i << " two takes of one input");
        CHECK(first[0][i] == second[0][i]);
    }

    const std::size_t offset = static_cast<std::size_t>(warmupHops) * hop;
    for (int i = 0; i < periodSamples; ++i)
    {
        INFO("i=" << i << " half n against half n+1 of the same run");
        CHECK(first[0][offset + static_cast<std::size_t>(i)]
              == first[0][offset + static_cast<std::size_t>(periodSamples + i)]);
    }
}

/** C9: every refusal, and the configuration that stood before the refused call still standing —
    report before any member moves, which is the scheduler's discipline for a re-prepare. */
inline void expectPrepareRefusesAndLeavesTheStandingConfiguration(
    const grain::TransformFactory& factory, int irLength, int hop)
{
    const int hops = 3;
    const int total = hops * hop;
    const auto a = streamsOf(2, total, 4809U);
    const auto b = streamsOf(2, total, 4810U);

    liveir::LiveIrEngine standing(factory);
    standing.prepare(engineConfigFor(irLength, hop, hop, 2));
    // Pinned before the refusals as well: a refused prepare leaves the standing configuration
    // standing, and its schedule is part of that configuration.
    pinPerHopRebuild(standing, hop);
    const auto reference = runSeam(factory, irLength, hop, hop, a, b, hops);

    for (const int badLength : { 0, -1, -4096 })
    {
        INFO("L_ir=" << badLength);
        CHECK_THROWS_AS(standing.prepare(engineConfigFor(badLength, hop, hop, 2)),
                        std::invalid_argument);
    }
    for (const int badLength : { hop + 1, 4 * hop + 1, 12 * hop + 7 })
    {
        INFO("L_ir=" << badLength);
        CHECK_THROWS_AS(standing.prepare(engineConfigFor(badLength, hop, hop, 2)),
                        std::invalid_argument);
    }
    for (const int channels : { 0, -2 })
    {
        INFO("maxChannels=" << channels);
        CHECK_THROWS_AS(standing.prepare(engineConfigFor(irLength, hop, hop, channels)),
                        std::invalid_argument);
    }
    for (const int latency : { -1, hop + 1, 4 * hop })
    {
        INFO("R=" << latency);
        CHECK_THROWS_AS(standing.prepare(engineConfigFor(irLength, hop, latency, 2)),
                        std::invalid_argument);
    }
    for (const int badHop : { 3, 96, 100 })
    {
        INFO("hop=" << badHop);
        CHECK_THROWS_AS(standing.prepare(engineConfigFor(badHop * 4, badHop, 0, 2)),
                        std::invalid_argument);
    }

    CHECK(standing.wetDelaySamples() == hop);
    CHECK(standing.latencySamples() == hop);
    CHECK(standing.irLength() == irLength);

    auto after = silentStreamsOf(2, total);
    driveHops(standing, hop, 0, hops, a, b, after);
    REQUIRE(after.size() == reference.size());
    for (std::size_t channel = 0; channel < reference.size(); ++channel)
    {
        REQUIRE(after[channel].size() == reference[channel].size());
        for (std::size_t i = 0; i < reference[channel].size(); ++i)
        {
            INFO("channel=" << channel << " i=" << i);
            CHECK(after[channel][i] == reference[channel][i]);
        }
    }
}

/** C6's other half, and `03` arm 7's subject: what the map handed over is what the kernel is built
    from. A broadcast side repeats one stream to every processed channel, so the scheduled stream is
    the seam stream byte for byte; a consolidated side hands over the fold, so the scheduled stream is
    the seam run on the harness's own mean and far from the run on any one channel it could have
    picked instead. */
inline void expectTheResolvedHandoverReachesEveryChannel(const grain::TransformFactory& factory,
                                                         int irLength, int hop)
{
    const int hops = 2 * (irLength / hop) + 4;
    const int total = hops * hop;

    const auto broadcastA = streamsOf(2, total, 4901U);
    const auto broadcastB = streamsOf(1, total, 4902U);
    const auto stereo = runScheduled(factory, irLength, hop, hop, hop, broadcastA, broadcastB, 2);
    REQUIRE(stereo.size() == 2);
    for (int channel = 0; channel < 2; ++channel)
    {
        const auto single = runSeam(factory, irLength, hop, hop,
                                    { broadcastA[static_cast<std::size_t>(channel)] },
                                    { broadcastB[0] }, hops);
        REQUIRE(single.size() == 1);
        for (std::size_t i = 0; i < stereo[0].size(); ++i)
        {
            const double want = i >= static_cast<std::size_t>(hop)
                                    ? static_cast<double>(single[0][i - static_cast<std::size_t>(hop)])
                                    : 0.0;
            INFO("broadcast channel " << channel << " i=" << i);
            CHECK(std::abs(static_cast<double>(stereo[static_cast<std::size_t>(channel)][i]) - want)
                  == 0.0);
        }
    }

    const auto foldA = streamsOf(1, total, 4903U);
    const auto foldB = streamsOf(4, total, 4904U);
    const auto folded = runScheduled(factory, irLength, hop, hop, hop, foldA, foldB, 1);
    REQUIRE(folded.size() == 1);

    std::vector<float> mean(static_cast<std::size_t>(total), 0.0f);
    for (int i = 0; i < total; ++i)
    {
        float sum = 0.0f;
        for (int channel = 0; channel < 4; ++channel)
            sum += foldB[static_cast<std::size_t>(channel)][static_cast<std::size_t>(i)];
        mean[static_cast<std::size_t>(i)] = sum * 0.25f;
    }
    const auto meanRun = runSeam(factory, irLength, hop, hop, foldA, { mean }, hops);
    const auto channelZeroRun = runSeam(factory, irLength, hop, hop, foldA, { foldB[0] }, hops);
    REQUIRE(meanRun.size() == 1);
    REQUIRE(channelZeroRun.size() == 1);

    std::vector<double> want(static_cast<std::size_t>(total), 0.0);
    std::vector<double> got(static_cast<std::size_t>(total), 0.0);
    std::vector<double> picked(static_cast<std::size_t>(total), 0.0);
    for (int i = 0; i < total; ++i)
    {
        const std::size_t source = i >= static_cast<std::size_t>(hop)
                                       ? static_cast<std::size_t>(i - hop)
                                       : 0U;
        want[static_cast<std::size_t>(i)] = i >= static_cast<std::size_t>(hop)
                                                ? static_cast<double>(meanRun[0][source])
                                                : 0.0;
        got[static_cast<std::size_t>(i)] = static_cast<double>(folded[0][static_cast<std::size_t>(i)]);
        picked[static_cast<std::size_t>(i)] = i >= static_cast<std::size_t>(hop)
                                                  ? static_cast<double>(channelZeroRun[0][source])
                                                  : 0.0;
    }
    const double peak = peakAbs(want);
    REQUIRE(peak > 0.0);
    const double worst = maxAbsDiff(got, want);
    const double away = maxAbsDiff(got, picked);
    INFO("folded vs the mean: peak=" << peak << " worst=" << worst);
    CHECK(worst <= kShapeTolerance * peak);
    INFO("folded vs sidechain channel 0: " << away);
    CHECK(away > 0.5 * peak);
}

/** C4's corollary at the seam: `R` is a declaration the host acts on, so no figure in [0, P] moves a
    sample. Through the shell it moves the pre-fill, which is criterion 3's shifted comparison. */
inline void expectDeclaredLatencyMovesNoSample(const grain::TransformFactory& factory, int irLength,
                                               int hop)
{
    const int hops = 2 * (irLength / hop) + 4;
    const int total = hops * hop;
    const auto a = streamsOf(2, total, 4911U);
    const auto b = streamsOf(2, total, 4912U);

    std::vector<std::vector<float>> baseline;
    for (const int latency : { 0, hop / 2, hop })
    {
        const auto run = runSeam(factory, irLength, hop, latency, a, b, hops);
        REQUIRE(run.size() == 2);
        if (baseline.empty())
        {
            baseline = run;
            continue;
        }
        for (std::size_t channel = 0; channel < run.size(); ++channel)
        {
            for (std::size_t i = 0; i < run[channel].size(); ++i)
            {
                INFO("R=" << latency << " channel=" << channel << " i=" << i);
                CHECK(run[channel][i] == baseline[channel][i]);
            }
        }
    }
}

/** D-032 B's record: the footprint at the shipped configurations, named, from the object that owns
    the storage rather than from a model of it. */
inline void reportFootprintAtTheShippedConfigurations(const grain::TransformFactory& factory,
                                                      int channels)
{
    std::printf("live ir footprint, %d processed channel%s\n", channels,
                channels == 1 ? "" : "s");
    for (const int irLength : liveir::irLengthValues)
    {
        for (const int hop : { 64, 128 })
        {
            liveir::LiveIrEngine engine(factory);
            engine.prepare(engineConfigFor(irLength, hop, hop, channels));
            std::printf("  L_ir=%-6d hop=%-4d K=%-5d F=%-5d bytes=%zu\n", irLength, hop,
                        engine.partitions(), engine.transformSize(), engine.footprintBytes());
        }
    }
}
}
