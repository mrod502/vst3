#include "IrEngineChecks.hpp"
#include "IrSnapshotChecks.hpp"
#include "IrUpdateChecks.hpp"

#include <GrainEngine.hpp>
#include <JuceFft.hpp>

#include <catch_amalgamated.hpp>

#include <memory>
#include <vector>

namespace
{
using liveircheck::Shape;

/* The legs that name no backend — the length set's divisibility and the history's wrap — run once,
   in the oracle binary. Every leg here is the same assertion set, driven by the platform
   transform. */

/** The platform transform: whatever juce::dsp::FFT installs at runtime — vDSP on Apple, FFTW here
    (F-034), so a leg that only passes against one engine is a leg that has not run yet. */
struct MakePlatform
{
    std::unique_ptr<fft::IFft> operator()(int sizeF) const
    {
        return std::make_unique<fft::JuceFft>(sizeF);
    }
} platform;

/** The same transform through the seam's injection point, which is how an Engine gets one. The
    platform binary is where the shipped `L_ir` runs the engine legs at full length: the oracle's K
    forwards per hop would turn that sweep into a campaign. */
struct PlatformFactory final : grain::TransformFactory
{
    std::unique_ptr<fft::IFft> create(int sizeF) const override
    {
        return std::make_unique<fft::JuceFft>(sizeF);
    }
} platformFactory;

constexpr int kReferenceHop = 64;
constexpr int kShapeLengths[] = { 512, 4096, 98304 };
constexpr int kEngineLengths[] = { 512, 1024, 4096 };
}

TEST_CASE("live ir: JuceFft snapshot window is one taper across the whole capture", "[live-ir-juce]")
{
    for (const int length : kShapeLengths)
        liveircheck::expectOneTaperAcrossTheWholeCapture(platform, length, kReferenceHop);
}

TEST_CASE("live ir: JuceFft kernel has unit L2 at every length and every shape", "[live-ir-juce]")
{
    for (const int length : liveir::irLengthValues)
        for (const Shape shape : { Shape::Noise, Shape::Tone, Shape::Clicks })
            liveircheck::expectUnitEnergyKernel(platform, length, kReferenceHop, shape, 20261130U);
}

TEST_CASE("live ir: JuceFft unit-variance input tracks the input level within 1.5 dB",
          "[live-ir-juce]")
{
    for (const int length : liveir::irLengthValues)
        liveircheck::expectUnitVarianceTracksTheInput(platform, length, 128, 777U);
}

TEST_CASE("live ir: JuceFft silent capture gives an exact zero kernel", "[live-ir-juce]")
{
    for (const int length : { 128, 4096 })
        liveircheck::expectSilentCaptureGivesAnExactZeroKernel(platform, length, kReferenceHop);
}

TEST_CASE("live ir: JuceFft spread refresh walks the set and reports completion", "[live-ir-juce]")
{
    for (const int length : { 4096, 16384 })
        liveircheck::expectRefreshWalksTheSetAndReportsCompletion(platform, length, kReferenceHop);
}

TEST_CASE("live ir: JuceFft folded sidechain hands the mean to the kernel", "[live-ir-juce]")
{
    liveircheck::expectTheFoldedHandoverBuildsTheMeanKernel(platform, 128);
}

TEST_CASE("live ir: JuceFft broadcast handover builds one kernel per channel pair", "[live-ir-juce]")
{
    liveircheck::expectTheBroadcastHandoverBuildsOneKernelPerChannelPair(platform, 128);
}

TEST_CASE("live ir: JuceFft conditioner refuses every configuration it cannot honour",
          "[live-ir-juce]")
{
    liveircheck::expectPrepareRefusesUnusableConfigurations(platform);
}

TEST_CASE("live ir: JuceFft neither input reaches the engine output unconvolved", "[live-ir-juce]")
{
    for (const int length : { 256, 1024 })
        liveircheck::expectNeitherInputReachesTheOutputUnconvolved(platformFactory, length,
                                                                  kReferenceHop);
}

TEST_CASE("live ir: JuceFft delta in the input returns the kernel, one hop late", "[live-ir-juce]")
{
    // 04 C1 on the platform transform, including the shipped default length the oracle cannot afford.
    for (const int length : kEngineLengths)
        for (const bool carrier : { false, true })
            liveircheck::expectADeltaInAreturnsTheKernelAtTheWetDelay(platformFactory, length,
                                                                     kReferenceHop, carrier);
    for (const int length : { 16384, 32768 })
        liveircheck::expectADeltaInAreturnsTheKernelAtTheWetDelay(platformFactory, length, 128, true);
    liveircheck::expectADeltaInAreturnsTheKernelAtTheWetDelay(platformFactory, 32768, 64, true);
}

TEST_CASE("live ir: JuceFft delta in the IR returns the input delayed", "[live-ir-juce]")
{
    for (const int length : kEngineLengths)
        liveircheck::expectADeltaInBdelaysTheInputStream(platformFactory, length, kReferenceHop);
    liveircheck::expectADeltaInBdelaysTheInputStream(platformFactory, 16384, 128);
}

TEST_CASE("live ir: JuceFft host callback plan never reaches the engine", "[live-ir-juce]")
{
    liveircheck::expectCallbackPlanIsInvisibleAtTheSeam(platformFactory, 4096, 128);
}

TEST_CASE("live ir: JuceFft the two delays are different members at every configuration",
          "[live-ir-juce]")
{
    liveircheck::expectTheTwoDelaysPerConfiguration(platformFactory);
}

TEST_CASE("live ir: JuceFft nothing survives reset", "[live-ir-juce]")
{
    liveircheck::expectNothingSurvivesReset(platformFactory, 1024, 128);
}

TEST_CASE("live ir: JuceFft the first hops are not special", "[live-ir-juce]")
{
    liveircheck::expectTheFirstHopsAreNotSpecial(platformFactory, 4096, 128, 3);
    liveircheck::expectTheFirstHopsAreNotSpecial(platformFactory, 98304, 128, 2);
}

TEST_CASE("live ir: JuceFft two takes are byte-identical and so are a run's own halves",
          "[live-ir-juce]")
{
    liveircheck::expectDeterminismAndHalfPeriodicity(platformFactory, 1024, 128);
}

TEST_CASE("live ir: JuceFft the resolved handover reaches every channel", "[live-ir-juce]")
{
    liveircheck::expectTheResolvedHandoverReachesEveryChannel(platformFactory, 1024, 128);
}

TEST_CASE("live ir: JuceFft the declared latency moves no sample", "[live-ir-juce]")
{
    liveircheck::expectDeclaredLatencyMovesNoSample(platformFactory, 1024, 128);
}

TEST_CASE("live ir: JuceFft processHop is total across a non-finite capture", "[live-ir-juce]")
{
    liveircheck::expectProcessHopIsTotal(platformFactory, 1024, 128);
}

TEST_CASE("live ir: JuceFft prepare refuses and leaves the standing configuration", "[live-ir-juce]")
{
    liveircheck::expectPrepareRefusesAndLeavesTheStandingConfiguration(platformFactory, 1024, 128);
}

TEST_CASE("live ir: JuceFft the shipped schedule fits every build inside its window",
          "[live-ir-juce]")
{
    liveircheck::reportScheduleFiguresAndBounds(platformFactory);
}

TEST_CASE("live ir: JuceFft a transition is the weighted mix of the two held kernels",
          "[live-ir-juce]")
{
    // 05 C1 on the platform transform: eight partitions per row, the two largest hops the row set
    // offers. The mix rung is the convolver's own rounding, so this is where a second backend either
    // reproduces the identity or says where its per-bin filter differs.
    for (const auto& configuration : { std::make_pair(2048, 256), std::make_pair(4096, 512) })
        liveircheck::expectTheTransitionIsTheMixOfTwoHeldRuns(platformFactory, configuration.first,
                                                              configuration.second);
}

TEST_CASE("live ir: JuceFft the shipped fade scores below a hard swap of the same kernels",
          "[live-ir-juce]")
{
    // 05 C2's shipped lengths; the top of the set is the long arm below.
    for (const int length : { 16384, 32768 })
        liveircheck::expectTheFadeScoresBelowAHardSwap(platformFactory, length, kReferenceHop, true);
}

TEST_CASE("live ir: JuceFft mid-fade level agrees with the pair it reports", "[live-ir-juce]")
{
    // 05 C3's measured half on the platform transform — the analytic table is backend-free and runs
    // once, in the oracle binary.
    liveircheck::measureMidFadeOutputLevel(platformFactory, 16384, 256, 16U);
}

TEST_CASE("live ir: JuceFft the schedule stays inside its bound over 10^4 hops", "[live-ir-juce]")
{
    liveircheck::expectTheScheduleStaysInsideItsBounds(platformFactory, 16384, 256, 18, 10, 10000);
}

TEST_CASE("live ir: JuceFft frozen means the same bytes across ten update windows",
          "[live-ir-juce]")
{
    liveircheck::expectFrozenMeansBytes(platformFactory, 1024, 128, 20, 10);
}

TEST_CASE("live ir: JuceFft the latch freezes the capture the build is made from", "[live-ir-juce]")
{
    liveircheck::expectTheLatchFreezesTheCapture(platform, platformFactory, 2048, 128, 20);
}

TEST_CASE("live ir: JuceFft the fade is a length in milliseconds, not a callback count",
          "[live-ir-juce]")
{
    liveircheck::expectTheFadeLengthIgnoresTheCallbackPlan(platformFactory, 16384, 512);
}

TEST_CASE("live ir: JuceFft no partial kernel ever fades in", "[live-ir-juce]")
{
    liveircheck::expectNoPartialKernelEverFadesIn(platformFactory, 2048, 128, 20, 10);
}

TEST_CASE("live ir long: JuceFft the kernel that lands at the top of the length set is the one-shot "
          "build",
          "[live-ir-juce]")
{
    // 05's long arm (F-021): an absolute tap-for-tap expectation at L_ir = 98304, not a ratio, plus
    // the ordering leg at the two lengths the quick set cannot afford.
    liveircheck::expectTheLandedKernelIsTheOneShotBuild(platform, platformFactory, 98304,
                                                        kReferenceHop, 20);
    for (const int length : { 65536, 98304 })
        liveircheck::expectTheFadeScoresBelowAHardSwap(platformFactory, length, kReferenceHop, true);
}
