#pragma once

/** The item-05 acceptance legs: the kernel-update schedule, the latch, the freeze and the crossfade
    between two filters on one delay line.

    Two programs include this header — one on `fft::Dft`, one on `fft::JuceFft` — so the machine is
    proven through both transforms on one assertion set. The allocation legs are absent here by
    design: they belong to the one binary that replaces `operator new`.

    Three things set these legs apart from 04's. A transition's expectation is a **typed table** the
    leg writes out from its own three numbers — window, fade, partitions — never a figure read back
    off the engine, so a change of law reddens it instead of agreeing with itself (F-017). The
    discontinuous reference for the ordering leg is selected by the **harness**, by configuring a
    one-hop fade: the engine has no parameter, no dial and no shell call site that reaches it, which
    is `grain::GrainWindow::Kind`'s `Rectangular` shape — a value the library holds and the shipped
    builder never picks. And ρ, the quantity the fade-law argument rests on, is measured from the two
    captures and printed, never assumed to be what the plan expected.

    The schedule legs name the window and fade in milliseconds and check the whole-hop figures they
    resolve to; the arithmetic they are checked against (`expectedWindowHopsAtRate`,
    `expectedFadeHopsAtRate`, `expectedCapturePeriod`) is restated here for the same reason. */

#include "IrEngineChecks.hpp"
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
#include <cstdio>
#include <initializer_list>
#include <utility>
#include <vector>

namespace liveircheck
{
/** D-049's shipped figures, spelled here rather than read from the engine, so changing a default is
    a change this file has to make on purpose. */
inline constexpr double kShippedIntervalMs = 100.0;
inline constexpr double kShippedFadeMs = 50.0;

/** The window and fade the transition legs run: ten weight steps over a twenty-hop window, so the
    mid-fade ramp is exactly `(0.5, 0.5)` and the equal-power pair is one square root away. */
inline constexpr int kFadeSteps = 10;
inline constexpr int kWindowHops = 20;

/** A millisecond figure that resolves to exactly `hops` whole hops under the engine's floor — one
    sample past the boundary, so a half-ulp cannot round the floor down a hop. */
inline double updateMsCovering(int hops, int hopSamples)
{
    return 1000.0 * static_cast<double>(hops * hopSamples + 1) / kReferenceSampleRate;
}

/** A millisecond figure that resolves to exactly `hops` whole hops under the engine's ceiling — one
    sample short, for the same reason in the other direction. */
inline double fadeMsCovering(int hops, int hopSamples)
{
    return 1000.0 * static_cast<double>(hops * hopSamples - 1) / kReferenceSampleRate;
}

/** The window in whole hops, rounded down and floored at one: the rule
    `setUpdateIntervalMilliseconds` documents, restated so a leg cannot agree with the code under it. */
inline int expectedWindowHopsAtRate(int hop, double milliseconds, double sampleRate)
{
    const double samples = milliseconds * sampleRate * 0.001;
    if (!(samples >= static_cast<double>(hop)))
        return 1;
    return static_cast<int>(samples / static_cast<double>(hop));
}

/** The fade in whole hops, rounded up and floored at one. */
inline int expectedFadeHopsAtRate(int hop, double milliseconds, double sampleRate)
{
    const double samples = milliseconds * sampleRate * 0.001;
    if (!(samples > 0.0))
        return 1;
    return std::max(1, static_cast<int>(std::ceil(samples / static_cast<double>(hop))));
}

/** The period the schedule settles into, in hops: `U` rounded down to whole hops, stretched by a
    build-and-fade that needs longer than that, because a fade in flight is never cut. */
inline int expectedCapturePeriod(int windowHops, int buildHops, int fadeHops)
{
    return std::max(windowHops, buildHops + fadeHops - 1);
}

/** The hop the first whole-length capture is latched on. Before it the snapshot still carries
    below-zero silence, so two kernels captured that early are two truncated copies of one material
    rather than the two captures `U` apart that a level or a correlation leg is about. */
inline int firstFullCaptureHop(int irLength, int hop, int period)
{
    const int needed = irLength / hop - 1;
    if (needed <= 0)
        return 0;
    return period * ((needed + period - 1) / period);
}

/** max |x[n] − 2x[n−1] + x[n−2]| over every channel — `harness::secondDifferencePeak` restated the
    way this file's `hannAt` is: a src/ test does not reach into tools/, so the arithmetic is quoted
    rather than linked, and `tools/harness/HarnessStream.cpp` is the definition it keeps matching.
    Unnormalised and absolute on purpose: the leg below reads it as an ordering, which is the half
    that survives the metric M5 `04` eventually replaces it with. */
inline double secondDifferencePeak(const std::vector<std::vector<float>>& stream,
                                   std::size_t fromSample = 0)
{
    double worst = 0.0;
    for (const auto& channel : stream)
        for (std::size_t i = std::max<std::size_t>(2, fromSample); i < channel.size(); ++i)
        {
            const double second = std::abs(static_cast<double>(channel[i])
                                           - 2.0 * static_cast<double>(channel[i - 1])
                                           + static_cast<double>(channel[i - 2]));
            worst = std::max(worst, second);
        }
    return worst;
}

/** One hop of the machine as the hop thread left it. */
struct HopRecord
{
    liveir::Phase phase = liveir::Phase::Held;
    float activeWeight = 1.0f;
    float incomingWeight = 0.0f;
    int cursor = 0;
    int forwards = 0;
    int outstanding = 0;
    std::int64_t captures = 0;
    std::int64_t supersedes = 0;
    std::int64_t transitions = 0;
};

/** An engine at one schedule, ready to drive. Nothing here pins the rebuild: these legs *are* the
    schedule, so they name it in milliseconds and read back the hops it resolved to. */
inline liveir::LiveIrEngine scheduledEngine(const grain::TransformFactory& factory, int irLength,
                                            int hop, int latency, int channels, double updateMs,
                                            double fadeMs)
{
    liveir::LiveIrEngine engine(factory);
    engine.prepare(engineConfigFor(irLength, hop, latency, channels));
    engine.setUpdateIntervalMilliseconds(updateMs);
    engine.setFadeMilliseconds(fadeMs);
    // After the setters, because `reset()` is what puts `hopsSinceCapture` on the new window: a leg
    // whose window is longer than the shipped default at this hop must still latch on hop 0.
    engine.reset();
    return engine;
}

/** Drive `hops` hops from hop index `from`, recording the machine after every one. */
inline void driveRecorded(liveir::LiveIrEngine& engine, int hop, int from, int hops,
                          const std::vector<std::vector<float>>& a,
                          const std::vector<std::vector<float>>& b,
                          std::vector<std::vector<float>>& out, std::vector<HopRecord>& records)
{
    for (int h = 0; h < hops; ++h)
    {
        driveHops(engine, hop, from + h, 1, a, b, out);
        records.push_back(HopRecord {engine.phase(), engine.activeWeight(), engine.incomingWeight(),
                                     engine.buildCursor(), engine.forwardsPerHop(),
                                     engine.outstandingBuilds(), engine.captureCount(),
                                     engine.supersededBuildCount(), engine.transitionCount()});
    }
}

/** A whole run: the stream and one `HopRecord` per hop. */
struct TransitionRun
{
    std::vector<std::vector<float>> out;
    std::vector<HopRecord> hops;
};

inline TransitionRun driveRun(liveir::LiveIrEngine& engine, int hop, int channels, int hops,
                              const std::vector<std::vector<float>>& a,
                              const std::vector<std::vector<float>>& b)
{
    TransitionRun run;
    run.out = silentStreamsOf(channels, hops * hop);
    driveRecorded(engine, hop, 0, hops, a, b, run.out, run.hops);
    return run;
}

/** Drive from hop `from` until the machine is back in `Held` with at least `captures` latches, or
    until `budget` hops have gone by. Returns how many it drove. */
inline int driveUntilHeld(liveir::LiveIrEngine& engine, int hop, int from, std::int64_t captures,
                          int budget, const std::vector<std::vector<float>>& a,
                          const std::vector<std::vector<float>>& b,
                          std::vector<std::vector<float>>& out, std::vector<HopRecord>& records)
{
    int driven = 0;
    while (driven < budget)
    {
        driveRecorded(engine, hop, from + driven, 1, a, b, out, records);
        ++driven;
        if (records.back().captures >= captures && records.back().phase == liveir::Phase::Held)
            break;
    }
    return driven;
}

/** What the shipped millisecond pair resolves to at every rate, hop and length, with the one
    invariant the spread rests on: `r` forwards a hop finish the set inside the window that asked for
    it, so a build is never still running when the next deadline falls. */
inline void reportScheduleFiguresAndBounds(const grain::TransformFactory& factory)
{
    std::printf("live ir update schedule, U = %.0f ms, fade = %.0f ms (D-049)\n", kShippedIntervalMs,
                kShippedFadeMs);
    for (const double rate : {48000.0, 96000.0})
    {
        for (const int hop : kShippedHopValues)
        {
            for (const int irLength : liveir::irLengthValues)
            {
                engine::EngineConfig config = engineConfigFor(irLength, hop, hop, 1);
                config.sampleRate = rate;
                liveir::LiveIrEngine engine(factory);
                engine.prepare(config);
                engine.setUpdateIntervalMilliseconds(kShippedIntervalMs);
                engine.setFadeMilliseconds(kShippedFadeMs);

                const int partitions = engine.partitions();
                const int window = expectedWindowHopsAtRate(hop, kShippedIntervalMs, rate);
                const int fade = expectedFadeHopsAtRate(hop, kShippedFadeMs, rate);
                const int forwards = (partitions + window - 1) / window;
                const int buildHops = (partitions + forwards - 1) / forwards;

                INFO("rate=" << rate << " hop=" << hop << " L_ir=" << irLength);
                CHECK(engine.updateWindowHops() == window);
                CHECK(engine.fadeHops() == fade);
                CHECK(engine.forwardsPerHop() == forwards);
                INFO("a build of " << buildHops << " hops must land inside the " << window
                                   << "-hop window that asked for it");
                CHECK(buildHops <= window);

                if (rate == 48000.0)
                    std::printf("  hop=%-4d L_ir=%-6d K=%-5d window=%-3d r=%-4d build=%-4d fade=%-3d"
                                " period=%d hops\n",
                                hop, irLength, partitions, window, forwards, buildHops, fade,
                                expectedCapturePeriod(window, buildHops, fade));
            }
        }
    }
}

/** C1: the transition stream is the weighted mix of two held runs, at the pairs this leg typed. */
inline void expectTheTransitionIsTheMixOfTwoHeldRuns(const grain::TransformFactory& factory,
                                                     int irLength, int hop)
{
    /* Eight partitions, a twenty-hop window and a ten-step fade: r = 1, the build takes 8 hops, the
       fade runs hops 7..16, and the next capture is due on hop 20. Everything below is arithmetic on
       those three numbers, written out as a table rather than asked of the engine. */
    constexpr int window = kWindowHops;
    constexpr int steps = kFadeSteps;
    const int partitions = irLength / hop;
    REQUIRE(partitions == 8);

    const int forwards = (partitions + window - 1) / window;
    const int buildHops = (partitions + forwards - 1) / forwards;
    REQUIRE(forwards == 1);
    const int period = expectedCapturePeriod(window, buildHops, steps);
    const int firstFade = buildHops - 1;
    const int secondLatch = period;
    const int secondFade = secondLatch + buildHops - 1;
    const int hops = secondFade + steps + 3;

    const auto a = streamsOf(1, hops * hop, 5011U);
    const auto b = streamsOf(1, hops * hop, 5012U);

    liveir::LiveIrEngine moved = scheduledEngine(factory, irLength, hop, hop, 1,
                                                 updateMsCovering(window, hop),
                                                 fadeMsCovering(steps, hop));
    CHECK(moved.updateWindowHops() == window);
    CHECK(moved.fadeHops() == steps);
    CHECK(moved.forwardsPerHop() == forwards);
    const TransitionRun run = driveRun(moved, hop, 1, hops, a, b);

    std::vector<std::pair<float, float>> wantWeights(static_cast<std::size_t>(hops),
                                                     std::make_pair(1.0f, 0.0f));
    std::vector<liveir::Phase> wantPhases(static_cast<std::size_t>(hops), liveir::Phase::Held);
    const auto fill = [&](int latchHop) {
        for (int n = latchHop; n < latchHop + buildHops - 1; ++n)
            wantPhases[static_cast<std::size_t>(n)] = liveir::Phase::Building;
        for (int s = 1; s <= steps; ++s)
        {
            const int n = latchHop + buildHops - 1 + s - 1;
            const float u = static_cast<float>(s) / static_cast<float>(steps);
            wantWeights[static_cast<std::size_t>(n)]
                = std::make_pair(std::sqrt(1.0f - u), std::sqrt(u));
            // The hop that assigns (0, 1) also flips the slots, so it is recorded back in `Held`.
            wantPhases[static_cast<std::size_t>(n)]
                = s < steps ? liveir::Phase::Fading : liveir::Phase::Held;
        }
    };
    fill(0);
    fill(secondLatch);

    for (int n = 0; n < hops; ++n)
    {
        const HopRecord& record = run.hops[static_cast<std::size_t>(n)];
        INFO("hop=" << n << " phase=" << nameOf(record.phase) << " got=(" << record.activeWeight
                    << ", " << record.incomingWeight << ") want=(" << wantWeights[n].first << ", "
                    << wantWeights[n].second << ")");
        CHECK(record.phase == wantPhases[static_cast<std::size_t>(n)]);
        CHECK(record.activeWeight == wantWeights[static_cast<std::size_t>(n)].first);
        CHECK(record.incomingWeight == wantWeights[static_cast<std::size_t>(n)].second);
    }

    // The refused law, named, so this leg is shown to reject it rather than merely not to have it.
    const int midHop = secondFade + steps / 2 - 1;
    const HopRecord& mid = run.hops[static_cast<std::size_t>(midHop)];
    INFO("hop=" << midHop << " mid-fade pair=(" << mid.activeWeight << ", " << mid.incomingWeight
         << ") linear would be (0.5, 0.5)");
    CHECK(mid.incomingWeight == std::sqrt(0.5f));
    CHECK(mid.activeWeight == std::sqrt(0.5f));
    CHECK(std::abs(mid.incomingWeight - 0.5f) > 0.2f);

    CHECK(run.hops.back().captures == 2);
    CHECK(run.hops.back().transitions == 2);
    CHECK(run.hops.back().supersedes == 0);

    /* The two arms, each holding one filter across the stretch the mix is checked over: `oldHeld`
       latches on hop 0 and is held from hop 1; `newHeld` is held from the start and released on the
       hop the transition engine latches its second capture. Both run a one-hop fade, so each is on
       its new kernel on the hop the transition's second fade opens. */
    const double updateMs = updateMsCovering(window, hop);
    const double hardFadeMs = fadeMsCovering(1, hop);

    auto oldStream = silentStreamsOf(1, hops * hop);
    liveir::LiveIrEngine oldHeld = scheduledEngine(factory, irLength, hop, hop, 1, updateMs,
                                                   hardFadeMs);
    std::vector<HopRecord> oldRecords;
    driveRecorded(oldHeld, hop, 0, 1, a, b, oldStream, oldRecords);
    oldHeld.setFrozen(true);
    driveRecorded(oldHeld, hop, 1, hops - 1, a, b, oldStream, oldRecords);
    REQUIRE(oldRecords.back().captures == 1);
    REQUIRE(oldRecords.back().transitions == 1);

    auto newStream = silentStreamsOf(1, hops * hop);
    liveir::LiveIrEngine newHeld = scheduledEngine(factory, irLength, hop, hop, 1, updateMs,
                                                   hardFadeMs);
    newHeld.setFrozen(true);
    std::vector<HopRecord> newRecords;
    driveRecorded(newHeld, hop, 0, secondLatch, a, b, newStream, newRecords);
    newHeld.setFrozen(false);
    driveRecorded(newHeld, hop, secondLatch, hops - secondLatch, a, b, newStream, newRecords);
    REQUIRE(newRecords.back().captures == 1);
    REQUIRE(newRecords.back().transitions == 1);

    // Steady state first, exact: before the second latch the transition engine *is* the held arm.
    for (int n = firstFade + steps; n < secondLatch; ++n)
        for (int i = n * hop; i < (n + 1) * hop; ++i)
        {
            INFO("hop=" << n << " i=" << i << " steady state against the held kernel");
            CHECK(run.out[0][static_cast<std::size_t>(i)] == oldStream[0][static_cast<std::size_t>(i)]);
        }

    double worst = 0.0;
    for (int n = secondFade; n < hops; ++n)
    {
        const int step = n - secondFade + 1;
        // The same pair the engine resolves, in the same precision, so the mix rung is the convolver's
        // rounding and not a difference between how the two compute a square root.
        const float ramp = step >= steps ? 1.0f : static_cast<float>(step) / static_cast<float>(steps);
        const double onNew = std::sqrt(ramp);
        const double onOld = std::sqrt(1.0f - ramp);
        for (int i = n * hop; i < (n + 1) * hop; ++i)
        {
            const std::size_t index = static_cast<std::size_t>(i);
            const double wantSample = onOld * static_cast<double>(oldStream[0][index])
                                      + onNew * static_cast<double>(newStream[0][index]);
            worst = std::max(worst, std::abs(static_cast<double>(run.out[0][index]) - wantSample));
        }
    }
    INFO("L_ir=" << irLength << " hop=" << hop << " worst transition error=" << worst
         << " against 1e-6 absolute");
    CHECK(worst <= 1e-6);
}

/** One arm of the ordering leg: its stream and the machine's per-hop record. */
struct SwapArm
{
    std::vector<std::vector<float>> out;
    std::vector<HopRecord> hops;
    /** The captures latched before and after this arm's fade trigger: both arms have to swap the
        same two kernels for the ordering to mean anything. */
    std::int64_t latchedBefore = 0;
    std::int64_t latchedAfter = 0;
    std::int64_t transitionsBefore = 0;
    std::int64_t transitionsAfter = 0;
};

/** C2: the shipped fade scores below a hard swap of the same two kernels.

    An ordering between two runs of one engine that differ only in the harness's fade setting, because
    the metric's absolute calibration is M5 `04`'s unfinished work. Both arms warm up at the shipped
    fade and change it only for the transition under test, so they latch the same two captures on the
    same hop, make exactly one swap each, and hold. The warm-up runs to the first whole-length
    capture: a shorter one swaps kernels whose taps the delay line cannot reach yet, and the metric
    scores two streams of zeros and reports the ordering as a tie.

    The window is a quarter of the kernel rather than `U` = 100 ms, because that is the shipped
    default's 70 % overlap at every length: at 100 ms and `H` = 64 the window is one hop, the two
    captures are 99.9 % the same material, and the swap the metric is asked to see falls below its own
    floor. A steady tone is the material — its own second difference is its curvature, ~9e-5 — so the
    only step large enough to be in the metric is the one the kernel change makes. */
inline void expectTheFadeScoresBelowAHardSwap(const grain::TransformFactory& factory, int irLength,
                                              int hop, bool requireOrder)
{
    const int partitions = irLength / hop;
    const int window = std::max(2, partitions / 4);
    const int forwards = (partitions + window - 1) / window;
    const int buildHops = (partitions + forwards - 1) / forwards;
    const int fadeHops = expectedFadeHopsAtRate(hop, kShippedFadeMs, kReferenceSampleRate);
    const int period = expectedCapturePeriod(window, buildHops, fadeHops);
    /* A capture taken before the history holds a whole IR puts its taps in the newest partitions,
       and a partition that old reads input the run has not fed yet: the swap is inaudible and both
       arms score the same zeros. The warm-up therefore runs to the first whole-length capture and
       the landing of the kernel it builds, which is where a transition has something to change. */
    const int warmup = firstFullCaptureHop(irLength, hop, period) + buildHops + fadeHops - 1;
    const int budget = buildHops + fadeHops + 4;
    const int tail = 4;
    const int hops = warmup + budget + tail;

    auto tone = [&](std::size_t count) {
        std::vector<float> out(count);
        for (std::size_t n = 0; n < count; ++n)
            out[n] = 0.5f * static_cast<float>(
                                 std::sin(2.0 * kPi * static_cast<double>(n) * 100.0
                                          / kReferenceSampleRate));
        return out;
    };
    const std::vector<std::vector<float>> a {tone(static_cast<std::size_t>(hops * hop))};
    const auto b = streamsOf(1, hops * hop, 5021U);
    const double updateMs = updateMsCovering(window, hop);

    const auto runArm = [&](double swapFadeMs) {
        liveir::LiveIrEngine engine = scheduledEngine(factory, irLength, hop, hop, 1, updateMs,
                                                      kShippedFadeMs);
        SwapArm arm;
        arm.out = silentStreamsOf(1, hops * hop);
        driveRecorded(engine, hop, 0, warmup, a, b, arm.out, arm.hops);
        arm.latchedBefore = engine.captureCount();
        arm.transitionsBefore = engine.transitionCount();
        engine.setFadeMilliseconds(swapFadeMs);
        engine.setFrozen(true);
        engine.setFrozen(false);
        const int driven = driveUntilHeld(engine, hop, warmup, arm.latchedBefore + 1, budget, a, b,
                                          arm.out, arm.hops);
        engine.setFrozen(true);
        // Filled to the same hop count in both arms: an undriven tail is a truncation edge, and a
        // truncation edge is the loudest thing in a second-difference metric.
        driveRecorded(engine, hop, warmup + driven, hops - warmup - driven, a, b, arm.out, arm.hops);
        arm.latchedAfter = engine.captureCount();
        arm.transitionsAfter = engine.transitionCount();
        return arm;
    };

    const SwapArm faded = runArm(kShippedFadeMs);
    const SwapArm swapped = runArm(fadeMsCovering(1, hop));

    /* The control the ordering rests on: identical up to the trigger — same captures, same hop — and
       exactly one swap each after it. The warm-up streams are byte-identical because the fade setting
       moves on the hop the transition starts, so anything the two streams differ in is the
       transition. */
    REQUIRE(faded.latchedBefore == swapped.latchedBefore);
    REQUIRE(faded.latchedAfter == faded.latchedBefore + 1);
    REQUIRE(swapped.latchedAfter == swapped.latchedBefore + 1);
    REQUIRE(faded.transitionsAfter == faded.transitionsBefore + 1);
    REQUIRE(swapped.transitionsAfter == swapped.transitionsBefore + 1);
    for (std::size_t i = 0; i < static_cast<std::size_t>(warmup) * hop; ++i)
    {
        INFO("warm-up sample " << i << " differs between the arms");
        CHECK(faded.out[0][i] == swapped.out[0][i]);
    }

    /* Scored from the hop the trigger latches on, where the two arms first can differ: the warm-up is
       byte-identical and carries the run's own first audible sample — a step out of silence, which
       sets a peak both arms would share and read as a tie. */
    const std::size_t scoreFrom = static_cast<std::size_t>(warmup) * hop;
    const double fadedScore = secondDifferencePeak(faded.out, scoreFrom);
    const double swappedScore = secondDifferencePeak(swapped.out, scoreFrom);
    const double ratio = swappedScore > 0.0 ? fadedScore / swappedScore : 0.0;
    std::printf("  L_ir=%-6d hop=%-4d K=%-5d window=%-4d fade=%-3d second-difference peak:"
                " fade=%.6g swap=%.6g ratio=%.4f\n",
                irLength, hop, partitions, window, fadeHops, fadedScore, swappedScore, ratio);
    INFO("L_ir=" << irLength << " hop=" << hop << " fade=" << fadedScore
         << " hard swap=" << swappedScore);
    CHECK(swappedScore > 0.0);
    // Both arms carry material: a leg whose streams are silent scores 0 = 0 and reads as a pass.
    CHECK(fadedScore > 0.0);
    if (requireOrder)
        CHECK(fadedScore < swappedScore);
}

/** The two material extremes the fade law is argued over. Broadband: a capture `U` later is the same
    window onto uncorrelated samples. A hop-periodic carrier: the snapshot holds one waveform at every
    hop boundary, so every capture is the same filter. */
enum class BlendMaterial
{
    Broadband,
    Stationary,
};

inline std::vector<float> blendStream(BlendMaterial material, std::size_t count, int hop,
                                      unsigned seed)
{
    if (material == BlendMaterial::Stationary)
    {
        std::vector<float> out(count);
        for (std::size_t n = 0; n < count; ++n)
            out[n] = 0.5f * static_cast<float>(
                                 std::sin(2.0 * kPi * static_cast<double>(n % hop)
                                          / static_cast<double>(hop)));
        return out;
    }
    return noise(count, seed, kUnitVarianceAmplitude);
}

/** C3's analytic half: the blended kernel's energy through the fade, tabulated for every length,
    several `U` and both material extremes. Two unit-L2 kernels of tap-index correlation ρ blend to
    `α² + β² + 2αβρ`, so the deviation is a function of ρ alone.
    ρ is *not* set by how much the two captures overlap in time: two captures of broadband material
    share samples at indices `D` apart, and a white stream is uncorrelated at any non-zero lag, so ρ
    sits at 0 whatever `U` is — the correlation §0 B expected from a 70 % overlap belongs to material
    that repeats, which is the carrier row. */
inline void reportMidFadeDeviation(std::initializer_list<double> intervalsMs, int hop)
{
    constexpr int steps = 40; ///< finer than any shipped fade, so the extremum of the ramp is found
    for (const BlendMaterial material : { BlendMaterial::Broadband, BlendMaterial::Stationary })
    {
        std::printf("live ir mid-fade energy at hop=%d, %s sidechain\n", hop,
                    material == BlendMaterial::Broadband ? "broadband" : "hop-periodic carrier");
        std::printf("  %-8s %-6s %-8s %-9s %-11s %s\n", "L_ir", "U", "overlap", "rho", "linear",
                    "equal-power");
        for (const double intervalMs : intervalsMs)
        {
            for (const int irLength : liveir::irLengthValues)
            {
                const int window = expectedWindowHopsAtRate(hop, intervalMs, kReferenceSampleRate);
                const int firstFull = irLength / hop - 1;
                const std::size_t total
                    = static_cast<std::size_t>((firstFull + window + 1) * hop);
                const auto b = blendStream(material, total, hop, 5031U);

                const auto held = harnessTaps(harnessCapture(b, firstFull, hop, irLength));
                const auto next = harnessTaps(harnessCapture(b, firstFull + window, hop, irLength));

                double correlation = 0.0;
                for (std::size_t i = 0; i < next.size(); ++i)
                    correlation += held[i] * next[i];

                double linearMin = 1.0;
                double equalMax = 1.0;
                for (int s = 1; s < steps; ++s)
                {
                    const double w = static_cast<double>(s) / static_cast<double>(steps);
                    const double cross = 2.0 * w * (1.0 - w) * correlation;
                    linearMin = std::min(linearMin, (1.0 - w) * (1.0 - w) + w * w + cross);
                    equalMax = std::max(equalMax,
                                        (1.0 - w) + w + std::sqrt(4.0 * w * (1.0 - w)) * correlation);
                }
                // The ramp is an energy ratio; toDb is a level ratio, so the square root first.
                const double linearDb = toDb(std::sqrt(std::max(linearMin, 1e-300)));
                const double equalDb = toDb(std::sqrt(std::max(equalMax, 1e-300)));
                const double overlap = std::max(
                    0.0, 1.0 - static_cast<double>(window * hop) / static_cast<double>(irLength));
                const bool shipped = intervalMs == kShippedIntervalMs && irLength == 16384;

                std::printf("  %-8d %-6.0f %-8.3f %+9.4f %+10.2f dB %+9.2f dB%s\n", irLength,
                            intervalMs, overlap, correlation, linearDb, equalDb,
                            shipped ? "  <- shipped default pair" : "");

                INFO("L_ir=" << irLength << " U=" << intervalMs << " rho=" << correlation);
                CHECK(correlation <= 1.0 + 1e-9);
                CHECK(correlation >= -1.0 - 1e-9);
                if (shipped)
                {
                    const bool broadband = material == BlendMaterial::Broadband;
                    /* The premise the chosen law rests on, gated rather than printed: a sidechain
                       that keeps changing is uncorrelated between captures however much the two
                       windows overlap in time, and a repeating one is perfectly correlated. Reverse
                       either figure and the law below is chosen on a table that no longer holds. */
                    CHECK((broadband ? std::abs(correlation) <= 0.15 : correlation >= 0.99));
                    // C3's gate on the shipped law, and the corner it buys that at.
                    CHECK((broadband ? std::abs(equalDb) <= 1.5 : equalDb >= 2.9));
                }
            }
        }
    }
}

/** C3's measured half: the level the engine's own output lands at mid-fade against its level on the
    hop the capture was latched, at the shipped pair and over seeds. Predicted from the same two
    captures' ρ at the weight the run actually applied, so the two halves must agree. */
inline void measureMidFadeOutputLevel(const grain::TransformFactory& factory, int irLength, int hop,
                                      unsigned seeds)
{
    const int partitions = irLength / hop;
    const int window = expectedWindowHopsAtRate(hop, kShippedIntervalMs, kReferenceSampleRate);
    const int fadeHops = expectedFadeHopsAtRate(hop, kShippedFadeMs, kReferenceSampleRate);
    const int forwards = (partitions + window - 1) / window;
    const int buildHops = (partitions + forwards - 1) / forwards;
    const int period = expectedCapturePeriod(window, buildHops, fadeHops);
    const int fullHop = firstFullCaptureHop(irLength, hop, period);
    const int warmup = fullHop + buildHops + fadeHops - 1;
    const int budget = buildHops + fadeHops + 4;
    const int hops = warmup + budget;

    const auto b = streamsOf(1, hops * hop, 5041U);
    const double updateMs = updateMsCovering(window, hop);
    const double fadeMs = fadeMsCovering(fadeHops, hop);

    /* The two kernels the fade blends: the capture latched on the last warm-up transition and the one
       the release latches on the hop after it. Both whole-length windows, which is what the warm-up
       out to `fullHop` is for. */
    const auto held = harnessTaps(harnessCapture(b[0], fullHop, hop, irLength));
    const auto landing = harnessTaps(harnessCapture(b[0], warmup, hop, irLength));
    double correlation = 0.0;
    for (std::size_t i = 0; i < held.size(); ++i)
        correlation += held[i] * landing[i];

    double summed = 0.0;
    double squared = 0.0;
    int trials = 0;
    double appliedWeight = 0.0;
    double appliedActive = 1.0;
    for (unsigned seed = 0; seed < seeds; ++seed)
    {
        const auto a = streamsOf(1, hops * hop, 5051U + seed, kUnitVarianceAmplitude);
        liveir::LiveIrEngine engine = scheduledEngine(factory, irLength, hop, hop, 1, updateMs, fadeMs);
        auto out = silentStreamsOf(1, hops * hop);
        std::vector<HopRecord> records;
        driveRecorded(engine, hop, 0, warmup, a, b, out, records);
        CHECK(records.back().phase == liveir::Phase::Held);
        engine.setFrozen(true);
        engine.setFrozen(false);
        driveRecorded(engine, hop, warmup, budget, a, b, out, records);

        int midHop = warmup;
        double nearest = 2.0;
        for (std::size_t n = static_cast<std::size_t>(warmup); n < records.size(); ++n)
        {
            const double distance = std::abs(records[n].incomingWeight - 0.5);
            if (distance < nearest)
            {
                nearest = distance;
                midHop = static_cast<int>(n);
            }
        }
        appliedWeight = records[static_cast<std::size_t>(midHop)].incomingWeight;
        appliedActive = records[static_cast<std::size_t>(midHop)].activeWeight;
        // The latch hop itself is pure held kernel: the build it starts is heard at weight 0.
        const double before = rmsOf(out[0], static_cast<std::size_t>(warmup) * hop,
                                    static_cast<std::size_t>(warmup + 1) * hop);
        const double middle = rmsOf(out[0], static_cast<std::size_t>(midHop) * hop,
                                    static_cast<std::size_t>(midHop + 1) * hop);
        if (before > 0.0 && middle > 0.0)
        {
            const double decibels = toDb(middle / before);
            summed += decibels;
            squared += decibels * decibels;
            ++trials;
        }
    }

    const double mean = trials != 0 ? summed / static_cast<double>(trials) : 0.0;
    const double sigma
        = trials > 1
              ? std::sqrt(std::max(0.0, squared / static_cast<double>(trials) - mean * mean))
              : 0.0;
    /* The energy the reported pair predicts for kernels of this correlation, computed from the pair
       and not from a law: the leg's job is that what the engine says it applied explains what its
       output does. */
    const double active = appliedActive;
    const double incoming = appliedWeight;
    const double predicted = toDb(std::sqrt(std::max(
        1e-12, active * active + incoming * incoming + 2.0 * active * incoming * correlation)));

    std::printf("  measured mid-fade level at L_ir=%-6d hop=%-4d pair=(%.2f, %.2f): %+.2f dB over "
                "%d runs (rho=%+.4f predicts %+.2f dB, run-to-run sigma %.2f dB)\n",
                irLength, hop, active, incoming, mean, trials, correlation, predicted, sigma);
    INFO("L_ir=" << irLength << " hop=" << hop << " measured=" << mean << " dB predicted=" << predicted
         << " dB rho=" << correlation);
    CHECK(trials == static_cast<int>(seeds));
    CHECK(std::abs(mean) <= 1.5);
    CHECK(std::abs(mean - predicted) <= 0.5);
}

/** C4: over 10⁴ hops the spread never exceeds its bound, every build lands inside the window that
    asked for it, the phase returns to `Held` on exactly the hop its fade assigns `(0, 1)`, and the
    capture period is the arithmetic the schedule is made of — not one hop earlier or later. */
inline void expectTheScheduleStaysInsideItsBounds(const grain::TransformFactory& factory,
                                                  int irLength, int hop, int windowHops, int fadeHops,
                                                  int totalHops)
{
    const int partitions = irLength / hop;
    const int forwards = (partitions + windowHops - 1) / windowHops;
    const int buildHops = (partitions + forwards - 1) / forwards;
    const int period = expectedCapturePeriod(windowHops, buildHops, fadeHops);
    REQUIRE(buildHops <= windowHops);

    const auto a = streamsOf(1, totalHops * hop, 5061U);
    const auto b = streamsOf(1, totalHops * hop, 5062U);
    liveir::LiveIrEngine engine = scheduledEngine(factory, irLength, hop, hop, 1,
                                                 updateMsCovering(windowHops, hop),
                                                 fadeMsCovering(fadeHops, hop));
    CHECK(engine.forwardsPerHop() == forwards);
    CHECK(engine.updateWindowHops() == windowHops);
    CHECK(engine.fadeHops() == fadeHops);
    const TransitionRun run = driveRun(engine, hop, 1, totalHops, a, b);

    std::int64_t captures = 0;
    std::int64_t transitions = 0;
    int lastCaptureHop = 0;
    for (std::size_t n = 0; n < run.hops.size(); ++n)
    {
        const HopRecord& record = run.hops[n];
        INFO("hop=" << n << " phase=" << nameOf(record.phase) << " cursor=" << record.cursor);
        CHECK(record.forwards == forwards);
        CHECK(record.outstanding <= 1);
        // The hop a capture latches on is already its first build hop, so the count moves before the
        // phase invariants read the hop it happened on.
        if (record.captures > captures)
        {
            if (captures > 0)
            {
                INFO("the capture at hop " << n << " must fall on the period " << period);
                CHECK(static_cast<int>(n) - lastCaptureHop == period);
            }
            captures = record.captures;
            lastCaptureHop = static_cast<int>(n);
        }
        if (record.phase == liveir::Phase::Building)
            CHECK(n - static_cast<std::size_t>(lastCaptureHop)
                  <= static_cast<std::size_t>(buildHops - 2));
        if (record.phase == liveir::Phase::Fading)
        {
            // The slot becomes fadable only once the whole set has been forwarded into it.
            CHECK(record.cursor == partitions);
            CHECK(record.incomingWeight > 0.0f);
        }
        if (record.transitions > transitions)
        {
            transitions = record.transitions;
            CHECK(static_cast<int>(n) - lastCaptureHop == buildHops + fadeHops - 2);
            CHECK(record.activeWeight == 0.0f);
            CHECK(record.incomingWeight == 1.0f);
        }
    }

    const std::int64_t wantCaptures = 1 + (totalHops - 1) / period;
    INFO("captures=" << captures << " transitions=" << transitions << " period=" << period
         << " over " << totalHops << " hops");
    CHECK(captures == wantCaptures);
    CHECK(captures - transitions <= 1);
    CHECK(transitions >= 1);
    CHECK(run.hops.back().supersedes == 0);
}

/** C5: frozen means bytes. The active kernel is the same bytes across ten update windows and the
    stream is the same bytes twice over — and unfrozen, both move, or the leg watches nothing. */
inline void expectFrozenMeansBytes(const grain::TransformFactory& factory, int irLength, int hop,
                                   int windowHops, int fadeHops)
{
    const int partitions = irLength / hop;
    const int forwards = (partitions + windowHops - 1) / windowHops;
    const int buildHops = (partitions + forwards - 1) / forwards;
    const int warmup = buildHops + fadeHops - 1;
    const int windows = 10;
    const int period = expectedCapturePeriod(windowHops, buildHops, fadeHops);
    const int hops = warmup + windows * period;

    const auto a = streamsOf(2, hops * hop, 5071U);
    const auto b = streamsOf(2, hops * hop, 5072U);
    const double updateMs = updateMsCovering(windowHops, hop);
    const double fadeMs = fadeMsCovering(fadeHops, hop);

    const auto runFrozen = [&] {
        liveir::LiveIrEngine engine = scheduledEngine(factory, irLength, hop, hop, 2, updateMs, fadeMs);
        auto out = silentStreamsOf(2, hops * hop);
        std::vector<HopRecord> records;
        driveRecorded(engine, hop, 0, warmup, a, b, out, records);
        engine.setFrozen(true);
        // `activeKernel` is the slot the hop thread reads at weight 1 - w, which is the only thing a
        // hold promises to stop changing.
        const convolve::KernelSpectra& kernel = engine.activeKernel(0);
        const std::size_t row = static_cast<std::size_t>(kernel.transformSize() + 2);
        std::vector<float> reference(row * static_cast<std::size_t>(kernel.partitions()), 0.0f);
        for (int k = 0; k < kernel.partitions(); ++k)
            std::copy_n(kernel.row(k), kernel.transformSize() + 2, reference.data() + k * row);
        for (int w = 0; w < windows; ++w)
        {
            const int from = warmup + w * period;
            driveRecorded(engine, hop, from, period, a, b, out, records);
            const convolve::KernelSpectra& now = engine.activeKernel(0);
            for (int k = 0; k < now.partitions(); ++k)
                for (int i = 0; i < now.transformSize() + 2; ++i)
                {
                    INFO("window=" << w << " partition=" << k << " i=" << i);
                    CHECK(now.row(k)[static_cast<std::size_t>(i)]
                          == reference[k * row + static_cast<std::size_t>(i)]);
                }
            CHECK(records.back().captures == 1);
            CHECK(records.back().transitions == 1);
        }
        return out;
    };

    const auto first = runFrozen();
    const auto second = runFrozen();
    for (int channel = 0; channel < 2; ++channel)
        for (int i = warmup * hop; i < hops * hop; ++i)
        {
            INFO("channel=" << channel << " i=" << i << " two frozen runs of one seed");
            CHECK(first[static_cast<std::size_t>(channel)][static_cast<std::size_t>(i)]
                  == second[static_cast<std::size_t>(channel)][static_cast<std::size_t>(i)]);
        }

    liveir::LiveIrEngine moving = scheduledEngine(factory, irLength, hop, hop, 2, updateMs, fadeMs);
    auto movingOut = silentStreamsOf(2, hops * hop);
    std::vector<HopRecord> movingRecords;
    driveRecorded(moving, hop, 0, hops, a, b, movingOut, movingRecords);
    double apart = 0.0;
    for (std::size_t i = static_cast<std::size_t>(warmup) * hop; i < movingOut[0].size(); ++i)
        apart = std::max(apart, static_cast<double>(std::abs(movingOut[0][i] - first[0][i])));
    INFO("the unfrozen run of the same streams is " << apart << " away after "
                                                    << movingRecords.back().captures << " captures");
    CHECK(movingRecords.back().captures > 1);
    CHECK(apart > 0.0);
}

/** C6: the build is built from the capture it latched, not from the one under it now — the kernel
    that lands is the one-shot conditioning of the latched window, and the sidechain material that
    arrived while it was being built moves neither the kernel nor one sample of the stream. */
template <typename MakeFft>
inline void expectTheLatchFreezesTheCapture(const MakeFft& makeFft,
                                            const grain::TransformFactory& factory, int irLength,
                                            int hop, int windowHops)
{
    const int partitions = irLength / hop;
    const int forwards = (partitions + windowHops - 1) / windowHops;
    const int buildHops = (partitions + forwards - 1) / forwards;
    REQUIRE(buildHops > 2);
    const int fadeHops = 1;
    const int hops = windowHops;

    const auto a = streamsOf(1, hops * hop, 5081U);
    const auto steady = streamsOf(1, hops * hop, 5082U);
    const auto other = noise(static_cast<std::size_t>(hops * hop), 5099U, 4.0f);
    const double updateMs = updateMsCovering(windowHops, hop);
    const double fadeMs = fadeMsCovering(fadeHops, hop);

    /* The latch is on hop 0 and its build fills hops 0..buildHops-1, so every sample after the first
       hop arrives *while* the kernel is being made. The control replaces the latch hop instead — the
       one hop a latched build does read. */
    auto duringBuild = steady;
    for (int n = hop; n < buildHops * hop; ++n)
        duringBuild[0][static_cast<std::size_t>(n)] = other[static_cast<std::size_t>(n)];
    auto atLatch = steady;
    for (int n = 0; n < hop; ++n)
        atLatch[0][static_cast<std::size_t>(n)] = other[static_cast<std::size_t>(n)];

    liveir::LiveIrEngine latchedEngine = scheduledEngine(factory, irLength, hop, hop, 1, updateMs,
                                                         fadeMs);
    liveir::LiveIrEngine chasedEngine = scheduledEngine(factory, irLength, hop, hop, 1, updateMs,
                                                        fadeMs);
    liveir::LiveIrEngine controlEngine = scheduledEngine(factory, irLength, hop, hop, 1, updateMs,
                                                         fadeMs);
    const TransitionRun latched = driveRun(latchedEngine, hop, 1, hops, a, steady);
    const TransitionRun chased = driveRun(chasedEngine, hop, 1, hops, a, duringBuild);
    const TransitionRun control = driveRun(controlEngine, hop, 1, hops, a, atLatch);

    REQUIRE(latched.hops.back().captures == 1);
    REQUIRE(chased.hops.back().captures == 1);
    REQUIRE(control.hops.back().transitions == 1);

    const auto want = harnessTaps(harnessCapture(steady[0], 0, hop, irLength));
    const auto got = reassembleKernel(makeFft, latchedEngine.activeKernel(0));
    const auto alsoGot = reassembleKernel(makeFft, chasedEngine.activeKernel(0));
    const auto shifted = reassembleKernel(makeFft, controlEngine.activeKernel(0));
    const double peak = peakAbs(want);
    REQUIRE(peak > 0.0);
    INFO("latched kernel peak=" << peak << " worst=" << maxAbsDiff(got, want));
    CHECK(maxAbsDiff(got, want) <= kShapeTolerance * peak);
    CHECK(maxAbsDiff(alsoGot, want) <= kShapeTolerance * peak);
    INFO("the control's kernel is " << maxAbsDiff(shifted, want) << " from the latched one");
    CHECK(maxAbsDiff(shifted, want) > kShapeTolerance * peak);

    for (std::size_t i = 0; i < latched.out[0].size(); ++i)
    {
        INFO("i=" << i << " the build hops carried different sidechain material");
        CHECK(latched.out[0][i] == chased.out[0][i]);
    }

    double apart = 0.0;
    for (std::size_t i = static_cast<std::size_t>(buildHops - 1) * hop; i < latched.out[0].size(); ++i)
        apart = std::max(apart,
                         static_cast<double>(std::abs(latched.out[0][i] - control.out[0][i])));
    INFO("replacing the latched hop instead moves the stream by " << apart);
    CHECK(apart > 0.0);
}

/** One callback of the plan under C7: samples fed, and the pair the machine had applied by then. */
struct CallbackRecord
{
    int samplesFed = 0;
    float activeWeight = 1.0f;
    float incomingWeight = 0.0f;
};

/** C7: the fade is a length in milliseconds, not a count of callbacks. Driven at the largest shipped
    hop so both callback plans land on the hop grid, at the shipped default pair, and measured on the
    second fade — the first is a fade-in from the zero kernel, the second is the one the product
    repeats for its whole life. */
inline void expectTheFadeLengthIgnoresTheCallbackPlan(const grain::TransformFactory& factory,
                                                      int irLength, int hop)
{
    const double updateMs = kShippedIntervalMs;
    const double fadeMs = kShippedFadeMs;
    const int partitions = irLength / hop;
    const int windowHops = expectedWindowHopsAtRate(hop, updateMs, kReferenceSampleRate);
    const int fadeHops = expectedFadeHopsAtRate(hop, fadeMs, kReferenceSampleRate);
    const int forwards = (partitions + windowHops - 1) / windowHops;
    const int buildHops = (partitions + forwards - 1) / forwards;
    const int period = expectedCapturePeriod(windowHops, buildHops, fadeHops);
    const int hops = 2 * period + buildHops + fadeHops + 2;

    const auto a = streamsOf(1, hops * hop, 5101U);
    const auto b = streamsOf(1, hops * hop, 5102U);

    std::vector<int> spans;
    std::vector<std::vector<std::vector<float>>> streams;
    for (const int hostBlock : {32, 512})
    {
        liveir::LiveIrEngine engine = scheduledEngine(factory, irLength, hop, hop, 1, updateMs, fadeMs);
        engine::HopScheduler scheduler(engine);
        engine::SchedulerConfig schedulerConfig;
        schedulerConfig.engine = engineConfigFor(irLength, hop, hop, 1);
        schedulerConfig.channels = 1;
        schedulerConfig.sidechainChannels = 1;
        schedulerConfig.maxHostBlock = 2048;
        schedulerConfig.map = engine::ChannelMap::resolve(1, 1, 1).map;
        scheduler.prepare(schedulerConfig);

        auto out = silentStreamsOf(1, hops * hop);
        std::vector<CallbackRecord> callbacks;
        for (int done = 0; done < hops * hop; done += hostBlock)
        {
            const int chunk = std::min(hostBlock, hops * hop - done);
            const float* inA[1] = {a[0].data() + done};
            const float* inB[1] = {b[0].data() + done};
            float* outP[1] = {out[0].data() + done};
            scheduler.process(inA, inB, outP, 1, chunk);
            callbacks.push_back(CallbackRecord {done + chunk, engine.activeWeight(),
                                                engine.incomingWeight()});
        }

        // The second run of weights above zero: a fade between two real kernels. The pair keeps
        // reporting (0, 1) until the next hop's weights are computed, so only a value strictly
        // between opens an episode and the hop that assigns 1 closes it.
        int episode = 0;
        int firstFed = -1;
        int lastFed = -1;
        int distinctSteps = 0;
        float previous = 0.0f;
        bool inside = false;
        for (const CallbackRecord& callback : callbacks)
        {
            const float w = callback.incomingWeight;
            if (!inside)
            {
                if (!(w > 0.0f && w < 1.0f))
                    continue;
                ++episode;
                inside = true;
                firstFed = callback.samplesFed;
                lastFed = callback.samplesFed;
                distinctSteps = 0;
                previous = 0.0f;
            }
            lastFed = callback.samplesFed;
            if (w != previous)
            {
                ++distinctSteps;
                previous = w;
            }
            if (w == 1.0f)
            {
                inside = false;
                if (episode == 2)
                    break;
            }
        }

        const int span = lastFed - firstFed + hop;
        INFO("hostBlock=" << hostBlock << " episode=" << episode << " first=" << firstFed
             << " last=" << lastFed << " span=" << span << " steps=" << distinctSteps
             << " fadeHops=" << fadeHops);
        REQUIRE(episode == 2);
        REQUIRE(firstFed > 0);
        CHECK(distinctSteps == fadeHops);
        CHECK(span == fadeHops * hop);
        // 50 ms at the reference rate within one hop: the hop is the finest unit a weight has.
        CHECK(std::abs(span - static_cast<int>(kShippedFadeMs * kReferenceSampleRate * 0.001)) <= hop);
        spans.push_back(span);
        streams.push_back(out);
    }

    CHECK(spans[0] == spans[1]);
    for (std::size_t i = 0; i < streams[0][0].size(); ++i)
    {
        INFO("i=" << i << " hostBlock 32 against 512");
        CHECK(streams[0][0][i] == streams[1][0][i]);
    }
}

/** C9: a transition never enters `fading` with an incomplete slot, and a superseded build leaves
    nothing audible behind it. The reference is an engine held from the start, whose slot still holds
    what `reset()` left there — so while the machine under test is still building its *first* kernel,
    its output must be exactly that reference's silence. */
inline void expectNoPartialKernelEverFadesIn(const grain::TransformFactory& factory, int irLength,
                                             int hop, int windowHops, int fadeHops)
{
    const int partitions = irLength / hop;
    const int forwards = (partitions + windowHops - 1) / windowHops;
    const int buildHops = (partitions + forwards - 1) / forwards;
    REQUIRE(buildHops > 4);
    const int hops = buildHops + fadeHops + 3 * windowHops;

    const auto a = streamsOf(1, hops * hop, 5111U);
    const auto b = streamsOf(1, hops * hop, 5112U);
    const double updateMs = updateMsCovering(windowHops, hop);
    const double fadeMs = fadeMsCovering(fadeHops, hop);

    liveir::LiveIrEngine silenceEngine = scheduledEngine(factory, irLength, hop, hop, 1, updateMs,
                                                         fadeMs);
    silenceEngine.setFrozen(true);
    auto silence = silentStreamsOf(1, hops * hop);

    liveir::LiveIrEngine engine = scheduledEngine(factory, irLength, hop, hop, 1, updateMs, fadeMs);
    auto out = silentStreamsOf(1, hops * hop);
    std::vector<HopRecord> records;

    int interrupted = 0;
    bool landed = false;
    for (int n = 0; n < hops; ++n)
    {
        driveRecorded(engine, hop, n, 1, a, b, out, records);
        driveHops(silenceEngine, hop, n, 1, a, b, silence);
        const HopRecord& record = records.back();
        INFO("hop=" << n << " phase=" << nameOf(record.phase) << " cursor=" << record.cursor);
        CHECK(record.outstanding <= 1);
        if (record.phase == liveir::Phase::Building)
        {
            CHECK(record.cursor < partitions);
            CHECK(record.incomingWeight == 0.0f);
            CHECK(record.activeWeight == 1.0f);
        }
        if (record.phase == liveir::Phase::Fading)
        {
            CHECK(record.cursor == partitions);
            landed = true;
        }
        if (!landed && record.incomingWeight == 0.0f)
            for (int i = n * hop; i < (n + 1) * hop; ++i)
            {
                INFO("hop=" << n << " i=" << i << " mid-build against the no-kernel reference");
                CHECK(out[0][static_cast<std::size_t>(i)] == silence[0][static_cast<std::size_t>(i)]);
            }

        if (!landed && interrupted < 3 && record.phase == liveir::Phase::Building && record.cursor > 0)
        {
            // Releasing a hold *is* the capture (D-049), so the next hop supersedes this build. A
            // copy: the record below is pushed after this one and the vector may move.
            const HopRecord superseded = records.back();
            engine.setFrozen(true);
            engine.setFrozen(false);
            driveRecorded(engine, hop, n + 1, 1, a, b, out, records);
            driveHops(silenceEngine, hop, n + 1, 1, a, b, silence);
            ++n;
            const HopRecord& after = records.back();
            INFO("supersede at hop " << n << ": cursor was " << superseded.cursor << ", now "
                                     << after.cursor);
            CHECK(after.supersedes == superseded.supersedes + 1);
            CHECK(after.captures == superseded.captures + 1);
            CHECK(after.phase == liveir::Phase::Building);
            CHECK(after.cursor == forwards);
            CHECK(after.incomingWeight == 0.0f);
            ++interrupted;
        }
    }

    INFO("interrupts=" << interrupted << " landed=" << landed);
    CHECK(interrupted == 3);
    CHECK(landed);
    CHECK(engine.supersededBuildCount() == 3);
    CHECK(engine.transitionCount() >= 1);

    double heard = 0.0;
    for (std::size_t i = 0; i < out[0].size(); ++i)
        heard = std::max(heard, static_cast<double>(std::abs(out[0][i] - silence[0][i])));
    INFO("the stream moved " << heard << " away from the no-kernel reference");
    CHECK(heard > 0.0);
}

/** F-021's absolute half, at the top of the `L_ir` set: the kernel that lands is the one-shot
    conditioning of the capture its latch read, tap for tap, read back through the transform. */
template <typename MakeFft>
inline void expectTheLandedKernelIsTheOneShotBuild(const MakeFft& makeFft,
                                                   const grain::TransformFactory& factory,
                                                   int irLength, int hop, int windowHops)
{
    const int partitions = irLength / hop;
    const int forwards = (partitions + windowHops - 1) / windowHops;
    const int buildHops = (partitions + forwards - 1) / forwards;
    const int fadeHops = 1;
    const int period = expectedCapturePeriod(windowHops, buildHops, fadeHops);
    const int fullHop = firstFullCaptureHop(irLength, hop, period);
    // The flip that lands the build latched on `fullHop` happens on hop fullHop + build + fade - 2,
    // and the hop after it is already the next latch: the run ends on the flip, not past it.
    const int hops = fullHop + buildHops + fadeHops - 1;

    const auto a = streamsOf(1, hops * hop, 5121U);
    const auto b = streamsOf(1, hops * hop, 5122U);
    liveir::LiveIrEngine engine = scheduledEngine(factory, irLength, hop, hop, 1,
                                                 updateMsCovering(windowHops, hop),
                                                 fadeMsCovering(fadeHops, hop));
    CHECK(engine.forwardsPerHop() == forwards);
    auto out = silentStreamsOf(1, hops * hop);
    std::vector<HopRecord> records;
    driveRecorded(engine, hop, 0, hops, a, b, out, records);
    REQUIRE(records.back().phase == liveir::Phase::Held);

    const int landedLatch = period * static_cast<int>(records.back().captures - 1);
    INFO("captures=" << records.back().captures << " landed from the latch on hop " << landedLatch
         << " of " << hops);
    REQUIRE(landedLatch == fullHop);

    const auto want = harnessTaps(harnessCapture(b[0], landedLatch, hop, irLength));
    const auto got = reassembleKernel(makeFft, engine.activeKernel(0));
    REQUIRE(got.size() == want.size());
    const double peak = peakAbs(want);
    REQUIRE(peak > 0.0);
    const double worst = maxAbsDiff(got, want);
    std::printf("  landed kernel at L_ir=%-6d hop=%-4d K=%-5d r=%-4d: peak=%.6g worst=%.3g"
                " rung=%.3g\n",
                irLength, hop, partitions, forwards, peak, worst, kShapeTolerance * peak);
    INFO("L_ir=" << irLength << " worst=" << worst << " rung=" << kShapeTolerance * peak);
    CHECK(worst <= kShapeTolerance * peak);

    double energy = 0.0;
    for (const double tap : got)
        energy += tap * tap;
    INFO("L2 of the landed kernel=" << std::sqrt(energy));
    CHECK(std::abs(std::sqrt(energy) - 1.0) <= kEnergyTolerance);
}
}
