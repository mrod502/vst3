#include "IrEngineChecks.hpp"
#include "IrSnapshotChecks.hpp"
#include "IrUpdateChecks.hpp"

#include <Dft.hpp>
#include <GrainEngine.hpp>

#include <catch_amalgamated.hpp>

#include <memory>
#include <vector>

namespace
{
using liveircheck::Shape;

/** The oracle: no JUCE, no platform transform, no FFTW. F = 2P keeps the O(F^2) reference a
    reference rather than a campaign, which is what decides the hop used by each sweep. */
struct MakeOracle
{
    std::unique_ptr<fft::IFft> operator()(int sizeF) const
    {
        return std::make_unique<fft::Dft>(sizeF);
    }
} makeFft;

/** The same transform through the seam's injection point, which is how an Engine gets one. */
struct OracleFactory final : grain::TransformFactory
{
    std::unique_ptr<fft::IFft> create(int sizeF) const override
    {
        return std::make_unique<fft::Dft>(sizeF);
    }
} oracleFactory;

constexpr int kReferenceHop = 64;

/** The six shipped lengths and the two small ones a shape leg can also read at a glance. */
constexpr int kShapeLengths[] = { 512, 4096, 98304 };

/** The engine legs run at lengths the oracle can afford: its cost per hop is K transforms of F = 2P
    and the shipped lengths turn that into a campaign. The platform binary runs the same legs at
    L_ir = 16384, and the two agree case for case. */
constexpr int kEngineLengths[] = { 512, 1024, 4096 };
}

TEST_CASE("live ir: the snapshot window is one taper across the whole capture", "[live-ir]")
{
    // Criterion 1. A constant capture can only produce the window, so every sample — including each
    // interior partition boundary — is checked against the analytic Hann. Arm 6 (a window per
    // partition) reddens the interior boundaries and leaves the outer two green, which is the
    // partial green the plan records as the expected shape.
    for (const int length : kShapeLengths)
        liveircheck::expectOneTaperAcrossTheWholeCapture(makeFft, length, kReferenceHop);
}

TEST_CASE("live ir: the shipped kernel has unit L2 at every length and every shape", "[live-ir]")
{
    // Criterion 2. Reassembled from the slot's rows through the transform, so the figure is the
    // kernel that convolves, not the number condition() computed on the way in.
    for (const int length : liveir::irLengthValues)
        for (const Shape shape : { Shape::Noise, Shape::Tone, Shape::Clicks })
            liveircheck::expectUnitEnergyKernel(makeFft, length, kReferenceHop, shape, 20261130U);
}

TEST_CASE("live ir: unit-variance input tracks the input level within 1.5 dB", "[live-ir]")
{
    // Criterion 3's gated half, where unit L2 is an exact statement about variance.
    for (const int length : liveir::irLengthValues)
        liveircheck::expectUnitVarianceTracksTheInput(makeFft, length, 128, 777U);
}

TEST_CASE("live ir: level tracking is reported for coherent material", "[live-ir]")
{
    // Criterion 3's printed half: the deviation M9 argues from, gated at nothing. Coherence with
    // the kernel is the assumption's defeat condition and widening a gate would only hide it.
    for (const int length : kShapeLengths)
        liveircheck::reportLevelTrackingForCoherentMaterial(makeFft, length, 128, 9090U);
}

TEST_CASE("live ir: a silent capture gives an exact zero kernel and never divides", "[live-ir]")
{
    // Criterion 4, including the non-finite capture, which takes the same path because the hop
    // thread has nothing it can report to.
    for (const int length : { 128, 4096 })
        liveircheck::expectSilentCaptureGivesAnExactZeroKernel(makeFft, length, kReferenceHop);
}

TEST_CASE("live ir: a spread refresh walks the set and reports completion once", "[live-ir]")
{
    // The completion signal item 05's state machine waits for: exactly the partitions asked for,
    // nothing later, and the flag only on the pass that reaches the last row.
    for (const int length : { 4096, 16384 })
        liveircheck::expectRefreshWalksTheSetAndReportsCompletion(makeFft, length, kReferenceHop);
}

TEST_CASE("live ir: the folded sidechain hands the mean to the kernel", "[live-ir]")
{
    // Criterion 6. (chA, chB, chOut) = (1, 4, 1): the pointer the scheduler hands over is the fold,
    // the kernel it produces matches a mean summed in the harness, and it is measurably not the
    // channel-0 kernel.
    liveircheck::expectTheFoldedHandoverBuildsTheMeanKernel(makeFft, 128);
}

TEST_CASE("live ir: a stereo main with a mono sidechain broadcasts, it does not fold", "[live-ir]")
{
    // Criterion 6's family boundary: (2, 1, 2) hands both processed channels the one sidechain
    // channel, so the two kernels are identical by broadcast.
    liveircheck::expectTheBroadcastHandoverBuildsOneKernelPerChannelPair(makeFft, 128);
}

TEST_CASE("live ir: the length set partitions at every shipped hop", "[live-ir]")
{
    // Criterion 7: the list is dyadic and divides every hop the shell offers; 3000 does not.
    liveircheck::expectTheLengthSetPartitionsAtEveryShippedHop();
}

TEST_CASE("live ir: the conditioner refuses every configuration it cannot honour", "[live-ir]")
{
    liveircheck::expectPrepareRefusesUnusableConfigurations(makeFft);
}

TEST_CASE("live ir: the snapshot history reads silence below zero", "[live-ir]")
{
    // The rule the capture leans on for its first take, and the wrap it has to survive to keep it.
    for (const int length : { 512, 4096, 16384, 98304 })
        liveircheck::expectTheHistoryReadsSilenceBelowZero(length, 128);
}

TEST_CASE("live ir: neither input reaches the engine output unconvolved", "[live-ir]")
{
    // 04 C1 and C2's "and nothing else" half: with one side silent the wet path has nothing to
    // convolve, so a dry leak or a sidechain leak shows as a non-zero stream.
    for (const int length : { 256, 1024 })
        liveircheck::expectNeitherInputReachesTheOutputUnconvolved(oracleFactory, length,
                                                                   kReferenceHop);
}

TEST_CASE("live ir: a delta in the input returns the kernel, one hop late", "[live-ir]")
{
    // 04 C1. The capture is either constant — the only thing that can produce the window itself —
    // or a hop-periodic carrier, which is stationary under the snapshot's slide and asymmetric, so
    // a kernel read in the wrong order lands nowhere near the rung.
    for (const int length : kEngineLengths)
        for (const bool carrier : { false, true })
            liveircheck::expectADeltaInAreturnsTheKernelAtTheWetDelay(oracleFactory, length,
                                                                     kReferenceHop, carrier);
}

TEST_CASE("live ir: a delta in the IR returns the input delayed", "[live-ir]")
{
    // 04 C2. The tap's position in the capture is the delay beyond W, and it slides one hop every
    // hop, so the reference resolves it per block; the block whose tap sits at the window's zero is
    // the silent capture and emits silence.
    for (const int length : kEngineLengths)
        liveircheck::expectADeltaInBdelaysTheInputStream(oracleFactory, length, kReferenceHop);
}

TEST_CASE("live ir: the host callback plan never reaches the engine", "[live-ir]")
{
    // 04 C3, at R = H: F-006 keeps R = 0 off the scheduler, and the R = 0 proof is the leg below.
    liveircheck::expectCallbackPlanIsInvisibleAtTheSeam(oracleFactory, 512, kReferenceHop);
}

TEST_CASE("live ir: the two delays are different members at every configuration", "[live-ir]")
{
    // 04 C4: W = P = hop and R = what the shell declared, over the shipped length set, and against
    // mode 1, which shares the declaration and not the delay.
    liveircheck::expectTheTwoDelaysPerConfiguration(oracleFactory);
}

TEST_CASE("live ir: nothing survives reset", "[live-ir]")
{
    // 04 C6: the second take's first hops are byte-identical to the same hops on an engine that
    // never ran the first, which is what the spectrum delay line — not the histories — is caught by.
    liveircheck::expectNothingSurvivesReset(oracleFactory, 512, kReferenceHop);
}

TEST_CASE("live ir: the first hops are not special", "[live-ir]")
{
    // 04 C7. L_ir ≫ hop: the reference convolves the model's own captures, below-zero silence
    // included, and the first emitted block falls out of the same formula as the steady state.
    liveircheck::expectTheFirstHopsAreNotSpecial(oracleFactory, 4096, kReferenceHop, 3);
    liveircheck::expectTheFirstHopsAreNotSpecial(oracleFactory, 98304, kReferenceHop, 2);
}

TEST_CASE("live ir: two takes are byte-identical and so are a run's own halves", "[live-ir]")
{
    // 04 C8. The second half compares against the first on a run whose input repeats every half: a
    // state that depends on elapsed hops rather than on the signal has nowhere else to show.
    liveircheck::expectDeterminismAndHalfPeriodicity(oracleFactory, 512, kReferenceHop);
}

TEST_CASE("live ir: the resolved handover reaches every channel", "[live-ir]")
{
    // 04 C6's channel half and 03 arm 7's subject: a broadcast side repeats one stream, a
    // consolidated side hands the fold, and the kernel is built from what it was given.
    liveircheck::expectTheResolvedHandoverReachesEveryChannel(oracleFactory, 512, kReferenceHop);
}

TEST_CASE("live ir: the declared latency moves no sample", "[live-ir]")
{
    // The seam's share of the R-is-common rule: R ∈ [0, P] changes the host's compensation and the
    // scheduler's pre-fill, never a hop's arithmetic.
    liveircheck::expectDeclaredLatencyMovesNoSample(oracleFactory, 512, kReferenceHop);
}

TEST_CASE("live ir: prepare refuses and leaves the standing configuration", "[live-ir]")
{
    // 04 C9. Every refusal reports before a member moves, so the configuration that was standing
    // still produces the stream it produced before the refused call.
    liveircheck::expectPrepareRefusesAndLeavesTheStandingConfiguration(oracleFactory, 1024,
                                                                      kReferenceHop);
}

TEST_CASE("live ir: processHop is total across a non-finite capture", "[live-ir]")
{
    // 04 C5's second half: the sidechain is a system boundary, so a NaN and an inf in B take the
    // silent-capture path and the hop returns finite samples instead of an exception.
    liveircheck::expectProcessHopIsTotal(oracleFactory, 1024, 128);
}

TEST_CASE("live ir: the engine footprint is reported at the shipped configurations", "[live-ir]")
{
    // D-032 B: the figure is printed from the object that owns the storage, naming the configuration
    // it belongs to, so 09's cost record quotes a measured number rather than §9.1's arithmetic.
    liveircheck::reportFootprintAtTheShippedConfigurations(oracleFactory, 1);
    liveircheck::reportFootprintAtTheShippedConfigurations(oracleFactory, 2);
}

TEST_CASE("live ir: the shipped schedule fits every build inside its window", "[live-ir]")
{
    // 05's figures leg: U = 100 ms and a 50 ms fade resolved to whole hops at every rate, hop and
    // length, with the invariant D-049's `r` exists to buy — a build never outlives the window that
    // asked for it. The period column is the stretch a fade in flight adds, which is the figure the
    // capture actually happens every.
    liveircheck::reportScheduleFiguresAndBounds(oracleFactory);
}

TEST_CASE("live ir: a transition is the weighted mix of the two held kernels", "[live-ir]")
{
    // 05 C1. Eight partitions at each row — what the leg's typed weight and phase tables are written
    // for — and the four rows are the whole shipped hop set.
    constexpr std::pair<int, int> configurations[]
        = { { 512, 64 }, { 1024, 128 }, { 2048, 256 }, { 4096, 512 } };
    for (const auto& configuration : configurations)
        liveircheck::expectTheTransitionIsTheMixOfTwoHeldRuns(oracleFactory, configuration.first,
                                                              configuration.second);
}

TEST_CASE("live ir: the shipped fade scores below a hard swap of the same kernels", "[live-ir]")
{
    // 05 C2's affordable rows; the platform binary runs the rest of the length set and the long arm
    // the top of it. An ordering, with both scores and the ratio printed.
    for (const int length : { 4096, 8192 })
        liveircheck::expectTheFadeScoresBelowAHardSwap(oracleFactory, length, kReferenceHop, true);
}

TEST_CASE("live ir: mid-fade energy stays within 1.5 dB at the shipped default pair", "[live-ir]")
{
    // 05 C3. The table is the (L, U, overlap, rho, deviation) figure `09` inherits, gated at nothing
    // but the shipped pair; the measured half runs the engine itself and has to agree with the ρ the
    // two captures give.
    liveircheck::reportMidFadeDeviation({ 25.0, 50.0, 100.0, 200.0, 400.0 }, 128);
    liveircheck::measureMidFadeOutputLevel(oracleFactory, 16384, 128, 8U);
}

TEST_CASE("live ir: the schedule stays inside its bound over 10^4 hops", "[live-ir]")
{
    // 05 C4: r, the outstanding-build count, the build-lands-inside-its-window rule, the hop the
    // phase returns to `held` on, and the capture count over 10 000 hops — all checked against the
    // leg's own arithmetic, not against the engine.
    liveircheck::expectTheScheduleStaysInsideItsBounds(oracleFactory, 4096, kReferenceHop, 20, 10,
                                                       10000);
}

TEST_CASE("live ir: frozen means the same bytes across ten update windows", "[live-ir]")
{
    // 05 C5, including the control the leg would otherwise be silent about: unfrozen, the same
    // streams produce a different kernel and a different stream.
    liveircheck::expectFrozenMeansBytes(oracleFactory, 1024, kReferenceHop, 20, 10);
}

TEST_CASE("live ir: the latch freezes the capture the build is made from", "[live-ir]")
{
    // 05 C6. The kernel that lands is the one-shot conditioning of the latched window even though
    // the sidechain changed under the build, and the hop the latch did read is not one of the free
    // ones.
    liveircheck::expectTheLatchFreezesTheCapture(makeFft, oracleFactory, 1024, kReferenceHop, 20);
}

TEST_CASE("live ir: the fade is a length in milliseconds, not a callback count", "[live-ir]")
{
    // 05 C7: the same 50 ms at hostBlock 32 and 512 — same span in samples, same weight steps, last
    // pair exactly (0, 1), streams byte-identical.
    liveircheck::expectTheFadeLengthIgnoresTheCallbackPlan(oracleFactory, 16384, 512);
}

TEST_CASE("live ir: no partial kernel ever fades in", "[live-ir]")
{
    // 05 C9. Three builds interrupted mid-set by a release, against an engine whose slot still holds
    // the reset zero: while a build is running the machine is that silence, and `fading` is entered
    // only with the whole set forwarded.
    liveircheck::expectNoPartialKernelEverFadesIn(oracleFactory, 1024, kReferenceHop, 20, 10);
}
