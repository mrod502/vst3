#include "ConvolveChecks.hpp"

#include <Dft.hpp>
#include <JuceFft.hpp>

#include <catch_amalgamated.hpp>

#include <memory>
#include <vector>

namespace
{
using convolvecheck::Case;

/** The platform transform: whatever juce::dsp::FFT installs at runtime — vDSP on Apple, FFTW here
    (F-034), so a leg that only passes against one engine is a leg that has not run yet. */
struct MakePlatform
{
    std::unique_ptr<fft::IFft> operator()(int sizeF) const
    {
        return std::make_unique<fft::JuceFft>(sizeF);
    }
} platform;

/** The oracle, so this binary can hold the shipped configuration against a known-correct transform
    in one process. */
struct MakeOracle
{
    std::unique_ptr<fft::IFft> operator()(int sizeF) const
    {
        return std::make_unique<fft::Dft>(sizeF);
    }
} oracle;
}

TEST_CASE("convolve: JuceFft equals a naive time-domain linear convolution to 1e-5 · peak",
          "[convolve-juce]")
{
    for (const Case c : { Case { 32, 3 }, Case { 64, 2 }, Case { 128, 4 }, Case { 512, 5 } })
        convolvecheck::expectMatchesNaiveConvolution(platform, c, 20261125U);
}

TEST_CASE("convolve: JuceFft delta answers in both directions — delayed by P, then k·P more",
          "[convolve-juce]")
{
    for (const Case c : { Case { 64, 4 }, Case { 128, 3 }, Case { 32, 8 } })
        convolvecheck::expectDeltaAnswersInBothDirections(platform, c);
}

TEST_CASE("convolve: JuceFft sees no callback plan — byte-identical output", "[convolve-juce]")
{
    for (const Case c : { Case { 64, 4 }, Case { 128, 2 } })
        convolvecheck::expectCallbackPlanIsInvisible(platform, c, 4711U);
}

TEST_CASE("convolve: JuceFft one delay line at (w0, w1) is the weighted mix of two convolvers",
          "[convolve-juce]")
{
    for (const Case c : { Case { 64, 4 }, Case { 128, 3 } })
        convolvecheck::expectWeightedMixIsOneDelayLine(platform, c, 90210U);
}

TEST_CASE("convolve: JuceFft reset returns a bit-identical stream and keeps the filter",
          "[convolve-juce]")
{
    for (const Case c : { Case { 64, 4 }, Case { 128, 2 } })
        convolvecheck::expectResetIsFresh(platform, c, 60606U);
}

TEST_CASE("convolve: JuceFft never-read DC and Nyquist imaginary slots cannot reach the output",
          "[convolve-juce]")
{
    for (const Case c : { Case { 64, 4 }, Case { 128, 3 } })
        convolvecheck::expectNeverReadSlotsCannotReachTheOutput(platform, c, 24601U);
}

TEST_CASE("convolve: the platform transform and the oracle produce the same stream",
          "[convolve-juce]")
{
    // Criterion 6. Both backends run the same arithmetic on the same samples, so a factor the
    // adapter failed to divide out lands here as a level offset rather than as a 20·log10(F) dB
    // surprise downstream (F-004). The rung is 1e-5 · peak, the reference rung: K weighted products
    // accumulate on both sides identically, so only the transform's own rounding separates them.
    for (const Case c : { Case { 64, 4 }, Case { 128, 3 }, Case { 256, 2 } })
        convolvecheck::expectBackendsAgree(platform, oracle, c, 13579U, 1e-5);
}

TEST_CASE("convolve: the shipped hop and IR length run on the platform transform",
          "[convolve-juce]")
{
    // Criterion 6's JUCE-only half: H = 128 is defaultHopIndex's value and K = 128 is the shipped
    // 341 ms IR at P = H, so this is F = 2H = 256 at the configuration the product actually runs —
    // a size the O(F²) oracle can still check, while the naive time-domain reference for a 16 384
    // -tap filter (3 · 10⁸ double MACs) is not what a leg here can afford. The naive rung ran at
    // F ≤ 1024 in the oracle binary.
    constexpr int kShippedHop = 128;
    constexpr int kShippedPartitions = 128;
    constexpr int kHops = 150;

    const Case c { kShippedHop, kShippedPartitions };
    const int total = kHops * kShippedHop;
    const auto in = convolvecheck::noise(static_cast<std::size_t>(total), 24680U);
    const auto filter = convolvecheck::taps(kShippedHop, kShippedPartitions, 1357U);
    INFO("seed=24680 H=" << kShippedHop << " K=" << kShippedPartitions
         << " filter taps=" << kShippedHop * kShippedPartitions);

    fft::JuceFft backend(2 * kShippedHop);
    INFO("installed forward gain=" << backend.forwardGain()
         << " inverse gain=" << backend.inverseGain());

    convolve::UniformPartitionedConvolver platformConvolver;
    platformConvolver.prepare(kShippedHop, kShippedPartitions, backend);
    convolvecheck::fillKernel(platformConvolver.kernelSlot(0), filter, kShippedHop, backend);
    const auto got = convolvecheck::runStream(platformConvolver, in, 1.0f, 0.0f);

    auto reference = oracle(2 * kShippedHop);
    convolve::UniformPartitionedConvolver oracleConvolver;
    oracleConvolver.prepare(kShippedHop, kShippedPartitions, *reference);
    convolvecheck::fillKernel(oracleConvolver.kernelSlot(0), filter, kShippedHop, *reference);
    const auto want = convolvecheck::runStream(oracleConvolver, in, 1.0f, 0.0f);

    REQUIRE(got.size() == want.size());
    const double peak = convolvecheck::peakAbs(want);
    REQUIRE(peak > 0.0);
    const double worst = convolvecheck::maxAbsDiff(
        got, std::vector<double>(want.begin(), want.end()));

    // The footprint of one channel set, printed against the model M6 §9.1 counts (three stores of
    // K × (P + 1) × 2 floats); D-047's cost basis is that arithmetic, so the figure belongs here.
    const double bytes = static_cast<double>(platformConvolver.spectrumBytes());
    INFO("worst=" << worst << " peak=" << peak << " spectrum bytes per channel set=" << bytes
         << " (" << bytes / 1024.0 << " KiB) latencySamples="
         << platformConvolver.latencySamples());
    CHECK(worst <= 1e-5 * peak);
    CHECK(platformConvolver.spectrumBytes()
          == 3 * static_cast<std::size_t>(kShippedPartitions)
             * static_cast<std::size_t>(kShippedHop + 1) * 2u * sizeof(float));
}
