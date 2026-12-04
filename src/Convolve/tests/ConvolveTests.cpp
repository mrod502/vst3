#include "ConvolveChecks.hpp"

#include <Dft.hpp>

#include <catch_amalgamated.hpp>

#include <memory>
#include <vector>

namespace
{
using convolvecheck::Case;

/** The oracle: no JUCE, no platform transform, no FFTW. F ≤ 1024 is where the O(F²) Dft is still
    a reference rather than a campaign, which is what decides the leg split. */
struct MakeOracle
{
    std::unique_ptr<fft::IFft> operator()(int sizeF) const
    {
        return std::make_unique<fft::Dft>(sizeF);
    }
} makeFft;
}

TEST_CASE("convolve: equals a naive time-domain linear convolution to 1e-5 · peak", "[convolve]")
{
    // Criterion 1. F = 2P, so these hops are the criterion's F ∈ {64, 128, 256, 1024}. The
    // partition counts straddle the delay line's power-of-two rounding: 2 and 4 need no rounding,
    // 3 and 5 turn it on, and every run outlasts two ring revolutions.
    for (const Case c : { Case { 32, 3 }, Case { 64, 2 }, Case { 128, 4 }, Case { 512, 5 } })
        convolvecheck::expectMatchesNaiveConvolution(makeFft, c, 20261125U);
}

TEST_CASE("convolve: a delta answers in both directions — delayed by P, then k·P more",
          "[convolve]")
{
    // Criterion 2. The identity filter (a tap at index 0) must reproduce the input delayed by
    // exactly one hop, and a tap sitting at the head of partition k must move that response by
    // k · P and nothing else — which is the leg arms 2, 3, 4 and 7 are measured against.
    for (const Case c : { Case { 64, 4 }, Case { 128, 3 }, Case { 32, 8 } })
        convolvecheck::expectDeltaAnswersInBothDirections(makeFft, c);
}

TEST_CASE("convolve: no callback plan reaches the DSP — byte-identical output", "[convolve]")
{
    // Criterion 3. The class sees one hop per call, so byte-exact is the honest rung: there is no
    // quantity here that a callback size could perturb within a tolerance.
    for (const Case c : { Case { 64, 4 }, Case { 128, 2 } })
        convolvecheck::expectCallbackPlanIsInvisible(makeFft, c, 4711U);
}

TEST_CASE("convolve: one delay line at (w0, w1) is the weighted mix of two convolvers",
          "[convolve]")
{
    // Criterion 4: X ⊛ (w0·H0 + w1·H1) == w0·(X ⊛ H0) + w1·(X ⊛ H1) over the pinned pairs,
    // including the deliberately unnormalised one. Item 05's kernel crossfade stands on this.
    for (const Case c : { Case { 64, 4 }, Case { 128, 3 } })
        convolvecheck::expectWeightedMixIsOneDelayLine(makeFft, c, 90210U);
}

TEST_CASE("convolve: prepare refuses every configuration it cannot honour", "[convolve]")
{
    // Criterion 7: hop ≤ 0 and a hop that is not a power of two (F = 2P has to be one), and
    // partitions < 1. A backend of the wrong size joins them: it is the same class of mistake and
    // it cannot be reported anywhere else.
    convolvecheck::expectPrepareRefusesUnusableConfigurations(makeFft);
}

TEST_CASE("convolve: the spectrum footprint is K × (P + 1) × 2 × 4 per store", "[convolve]")
{
    convolvecheck::expectSpectrumBytesAreTheArithmetic(makeFft);
}

TEST_CASE("convolve: reset returns a bit-identical stream and keeps the filter", "[convolve]")
{
    // Criterion 8, the GrainHistory claim: a loud take before the reset must not leak into the one
    // after it — which is the delay line and the frame, not the kernel slots.
    for (const Case c : { Case { 64, 4 }, Case { 128, 2 } })
        convolvecheck::expectResetIsFresh(makeFft, c, 60606U);
}

TEST_CASE("convolve: the never-read DC and Nyquist imaginary slots cannot reach the output",
          "[convolve]")
{
    // src/Fft's contract: bins[1] and bins[F + 1] may hold anything at all, including a NaN.
    // Poisoning both kernel slots is the half of that this class can violate, and it is absolute —
    // a byte-identical stream, not a tolerance (F-017).
    for (const Case c : { Case { 64, 4 }, Case { 128, 3 } })
        convolvecheck::expectNeverReadSlotsCannotReachTheOutput(makeFft, c, 24601U);
}
