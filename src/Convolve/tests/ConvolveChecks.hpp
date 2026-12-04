#pragma once

/** The item-02 acceptance legs, written against the class rather than a backend.

    Included by two test programs — one driving fft::Dft (the oracle, JUCE-light) and one driving
    fft::JuceFft (the platform transform) — so "both backends" is one set of assertions run twice.
    The allocation legs are deliberately absent: they belong to the one binary that replaces
    operator new. */

#include "Convolve.hpp"

#include <Fft.hpp>

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <stdexcept>
#include <utility>
#include <vector>

namespace convolvecheck
{
/** An inverse of a spectral product leaves ~1e-8 where the exact result is zero, so the silence
    around a delta sits on this rung rather than on the ladder's exact-zero one — the same figure
    and the same reason as grain's kDeltaTolerance. */
constexpr double kDeltaTolerance = 1e-5;

/** √0.5, the equal-power weight, written out rather than computed so the pair is a literal. */
constexpr float kRootOneHalf = 0.70710678118654752f;

struct Case
{
    int hop;
    int partitions;
};

inline int transformSizeOf(const Case& c) noexcept { return 2 * c.hop; }

/** Enough hops to fill the filter, turn the delay line over more than once and keep the tail of a
    delta response in view. */
inline int hopsFor(const Case& c) noexcept { return 3 * c.partitions + 8; }

/** The weight pairs criterion 4 pins. They are written literally here because an expectation read
    back out of the class under test could not witness a law change (F-017). */
inline constexpr std::array<std::pair<float, float>, 6> kPinnedWeights {
    std::pair<float, float> { 1.0f, 0.0f },    std::pair<float, float> { 0.0f, 1.0f },
    std::pair<float, float> { 0.25f, 0.75f },  std::pair<float, float> { 0.5f, 0.5f },
    std::pair<float, float> { kRootOneHalf, kRootOneHalf },
    std::pair<float, float> { 1.3f, -0.4f },
};

inline std::vector<float> noise(std::size_t count, unsigned seed, float amplitude = 0.25f)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> spread(-amplitude, amplitude);
    std::vector<float> out(count);
    for (float& sample : out)
        sample = spread(rng);
    return out;
}

/** A white filter of K·P taps scaled to unit L2 energy, which is the convention mode 2's kernel
    arrives at. Unit energy keeps the streams near unity, so criterion 4's rung can stay absolute
    instead of quietly becoming relative. */
inline std::vector<float> taps(int hop, int partitions, unsigned seed)
{
    const auto raw = noise(static_cast<std::size_t>(hop) * static_cast<std::size_t>(partitions),
                           seed, 1.0f);
    double energy = 0.0;
    for (const float tap : raw)
        energy += static_cast<double>(tap) * static_cast<double>(tap);
    REQUIRE(energy > 0.0);

    const float scale = static_cast<float>(1.0 / std::sqrt(energy));
    std::vector<float> out(raw.size());
    for (std::size_t q = 0; q < raw.size(); ++q)
        out[q] = static_cast<float>(static_cast<double>(raw[q]) * static_cast<double>(scale));
    return out;
}

inline double sampleAt(const std::vector<float>& x, std::int64_t index) noexcept
{
    if (index < 0 || index >= static_cast<std::int64_t>(x.size()))
        return 0.0;
    return static_cast<double>(x[static_cast<std::size_t>(index)]);
}

inline double peakAbs(const std::vector<float>& v)
{
    double peak = 0.0;
    for (const float sample : v)
        peak = std::max(peak, static_cast<double>(std::abs(sample)));
    return peak;
}

inline double peakAbs(const std::vector<double>& v)
{
    double peak = 0.0;
    for (const double sample : v)
        peak = std::max(peak, std::abs(sample));
    return peak;
}

inline double maxAbsDiff(const std::vector<float>& got, const std::vector<double>& want)
{
    double worst = 0.0;
    for (std::size_t q = 0; q < got.size(); ++q)
        worst = std::max(worst, std::abs(static_cast<double>(got[q]) - want[q]));
    return worst;
}

/** Writes a filter into a kernel slot, one forward per partition — the shape a kernel update takes. */
inline void fillKernel(convolve::KernelSpectra& slot, const std::vector<float>& filter, int hop,
                       const fft::IFft& fft)
{
    REQUIRE(static_cast<int>(filter.size()) == slot.partitions() * hop);

    std::vector<float> partition(static_cast<std::size_t>(2 * hop), 0.0f);
    for (int k = 0; k < slot.partitions(); ++k)
    {
        std::copy_n(filter.data() + static_cast<std::size_t>(k) * static_cast<std::size_t>(hop),
                    hop,
                    partition.data());
        fft.forward(partition.data(), slot.row(k));
    }
}

/** One hop per call, straight out of the stream. */
inline std::vector<float> runStream(convolve::UniformPartitionedConvolver& convolver,
                                    const std::vector<float>& in, float weight0, float weight1)
{
    const int hop = convolver.hop();
    const int hops = static_cast<int>(in.size()) / hop;
    std::vector<float> out(static_cast<std::size_t>(hops) * static_cast<std::size_t>(hop), 0.0f);

    const float* inPtr = in.data();
    float* outPtr = out.data();
    for (int k = 0; k < hops; ++k)
    {
        convolver.processHop(inPtr, outPtr, weight0, weight1);
        inPtr += hop;
        outPtr += hop;
    }
    return out;
}

/** The same stream arriving in callbacks of @p block samples, staged into hops by the caller — the
    path an engine takes, and the one that would drop or double a sample if the class kept state
    across anything but its own buffers. The tail shorter than a hop stays in the stage, exactly as
    a scheduler leaves it. */
inline std::vector<float> runStaged(convolve::UniformPartitionedConvolver& convolver,
                                    const std::vector<float>& in, int block, float weight0,
                                    float weight1)
{
    const int hop = convolver.hop();
    std::vector<float> stage(static_cast<std::size_t>(hop), 0.0f);
    std::vector<float> out;
    out.reserve(in.size());

    int filled = 0;
    for (std::size_t q = 0; q < in.size(); ++q)
    {
        stage[static_cast<std::size_t>(filled)] = in[q];
        ++filled;
        if (filled < hop)
            continue;

        const float* inPtr = stage.data();
        const int emitted = static_cast<int>(out.size());
        out.resize(out.size() + static_cast<std::size_t>(hop));
        convolver.processHop(inPtr, out.data() + emitted, weight0, weight1);
        filled = 0;
    }
    return out;
}

/** The convolution of the stream against the filter in double, at the delay this class owes:
    want[q] = Σ_m filter[m] · in[q − delay − m], with the stream read as silence outside itself.

    Deliberately nothing in common with the product — no transform, no ring, no partition — so
    agreement is evidence rather than tautology (F-017). */
inline std::vector<double> naiveStream(const std::vector<float>& in, const std::vector<float>& filter,
                                       int delay)
{
    std::vector<double> out(in.size(), 0.0);
    for (std::size_t q = 0; q < in.size(); ++q)
    {
        const std::int64_t last = static_cast<std::int64_t>(q) - delay;
        double acc = 0.0;
        for (std::size_t m = 0; m < filter.size(); ++m)
        {
            const std::int64_t source = last - static_cast<std::int64_t>(m);
            if (source < 0)
                break;
            acc += static_cast<double>(filter[m]) * sampleAt(in, source);
        }
        out[q] = acc;
    }
    return out;
}

/** Criterion 1: the class equals a naive time-domain linear convolution to 1e-5 · peak. */
template <typename MakeFft>
inline void expectMatchesNaiveConvolution(const MakeFft& makeFft, const Case& c, unsigned seed)
{
    const auto fft = makeFft(transformSizeOf(c));

    convolve::UniformPartitionedConvolver convolver;
    convolver.prepare(c.hop, c.partitions, *fft);
    CHECK(convolver.transformSize() == transformSizeOf(c));
    CHECK(convolver.latencySamples() == c.hop);
    CHECK(convolver.partitions() == c.partitions);

    const int total = hopsFor(c) * c.hop;
    const auto in = noise(static_cast<std::size_t>(total), seed);
    const auto filter = taps(c.hop, c.partitions, seed + 1U);
    fillKernel(convolver.kernelSlot(0), filter, c.hop, *fft);

    const auto got = runStream(convolver, in, 1.0f, 0.0f);
    const auto want = naiveStream(in, filter, c.hop);

    REQUIRE(got.size() == want.size());
    const double peak = peakAbs(want);
    REQUIRE(peak > 0.0);
    const double worst = maxAbsDiff(got, want);
    INFO("seed=" << seed);
    INFO("H=" << c.hop << " K=" << c.partitions << " F=" << transformSizeOf(c)
         << " hops=" << hopsFor(c) << " peak=" << peak << " worst=" << worst);
    CHECK(worst <= 1e-5 * peak);
}

/** Runs one filter of @p partitions partitions against a delta at @p n0 and returns the stream. */
template <typename MakeFft>
inline std::vector<float> runDeltaProbe(const MakeFft& makeFft, const Case& c, int n0,
                                        const std::vector<float>& filter)
{
    const auto fft = makeFft(transformSizeOf(c));
    const int total = (3 * c.partitions + 6) * c.hop;
    std::vector<float> in(static_cast<std::size_t>(total), 0.0f);
    in[static_cast<std::size_t>(n0)] = 1.0f;

    convolve::UniformPartitionedConvolver convolver;
    convolver.prepare(c.hop, c.partitions, *fft);
    fillKernel(convolver.kernelSlot(0), filter, c.hop, *fft);
    return runStream(convolver, in, 1.0f, 0.0f);
}

/** Criterion 2, one delta in the filter at tap index @p tap: the whole response is the input delta
    at n0 + P + tap and nothing else — one assertion on the index, one on the amplitude, and the
    exact-zero rung everywhere else. */
template <typename MakeFft>
inline void expectDeltaFilterAnswersAtOneIndex(const MakeFft& makeFft, const Case& c, int n0, int tap)
{
    std::vector<float> filter(static_cast<std::size_t>(c.hop * c.partitions), 0.0f);
    filter[static_cast<std::size_t>(tap)] = 1.0f;
    const auto got = runDeltaProbe(makeFft, c, n0, filter);

    const std::size_t want = static_cast<std::size_t>(n0) + static_cast<std::size_t>(c.hop + tap);
    REQUIRE(want < got.size());

    std::size_t loudest = 0;
    double worstAway = 0.0;
    for (std::size_t q = 0; q < got.size(); ++q)
    {
        const double magnitude = std::abs(static_cast<double>(got[q]));
        if (magnitude > std::abs(static_cast<double>(got[loudest])))
            loudest = q;
        if (q != want)
            worstAway = std::max(worstAway, magnitude);
    }

    INFO("H=" << c.hop << " K=" << c.partitions << " n0=" << n0 << " tap=" << tap
         << " want=" << want << " loudest=" << loudest
         << " value=" << got[want] << " worst elsewhere=" << worstAway);
    CHECK(loudest == want);
    CHECK(std::abs(static_cast<double>(got[want]) - 1.0) <= kDeltaTolerance);
    CHECK(worstAway <= kDeltaTolerance);
}

/** Criterion 2, both directions: the identity filter delays the input by exactly P and a delta in
    partition k moves that answer by k · P. An off-grid input delta is probed as well — the hop
    boundary is a fixed point of the mod-F reversal, so a conjugate moves nothing that sits on it. */
template <typename MakeFft>
inline void expectDeltaAnswersInBothDirections(const MakeFft& makeFft, const Case& c)
{
    for (const int n0 : { c.hop, c.hop + 1 })
    {
        expectDeltaFilterAnswersAtOneIndex(makeFft, c, n0, 0);

        for (int k = 0; k < c.partitions; ++k)
        {
            expectDeltaFilterAnswersAtOneIndex(makeFft, c, n0, k * c.hop);
            expectDeltaFilterAnswersAtOneIndex(makeFft, c, n0, k * c.hop + 1);
        }
    }
}

/** Criterion 3: callback size never reaches the DSP, so the same stream through any callback plan
    is byte-identical. Byte-exact is the honest rung here — the class sees only hops. */
template <typename MakeFft>
inline void expectCallbackPlanIsInvisible(const MakeFft& makeFft, const Case& c, unsigned seed)
{
    const auto fft = makeFft(transformSizeOf(c));
    const int total = hopsFor(c) * c.hop;
    const auto in = noise(static_cast<std::size_t>(total), seed);
    const auto filter = taps(c.hop, c.partitions, seed + 77U);
    INFO("seed=" << seed);

    std::vector<float> baseline;
    for (const int block : { 1, 7, 32, 64, 128, 512, 1000, 2048 })
    {
        convolve::UniformPartitionedConvolver convolver;
        convolver.prepare(c.hop, c.partitions, *fft);
        fillKernel(convolver.kernelSlot(0), filter, c.hop, *fft);
        const auto out = runStaged(convolver, in, block, 1.0f, 0.0f);

        INFO("block=" << block);
        if (baseline.empty())
        {
            baseline = out;
            CHECK(static_cast<int>(out.size()) == total);
            continue;
        }
        REQUIRE(out.size() == baseline.size());
        for (std::size_t q = 0; q < out.size(); ++q)
        {
            INFO("q=" << q);
            CHECK(out[q] == baseline[q]);
        }
    }

    ///< The direct hop-at-a-time delivery, which is the "one call" half of the criterion.
    convolve::UniformPartitionedConvolver direct;
    direct.prepare(c.hop, c.partitions, *fft);
    fillKernel(direct.kernelSlot(0), filter, c.hop, *fft);
    const auto straight = runStream(direct, in, 1.0f, 0.0f);
    REQUIRE(straight.size() == baseline.size());
    for (std::size_t q = 0; q < baseline.size(); ++q)
    {
        INFO("q=" << q);
        CHECK(straight[q] == baseline[q]);
    }
}

/** Criterion 4: one delay line at (w₀, w₁) is the weighted mix of two independent convolvers at
    the same weights — the identity item 05's crossfade is built on, gated rather than asserted. */
template <typename MakeFft>
inline void expectWeightedMixIsOneDelayLine(const MakeFft& makeFft, const Case& c, unsigned seed)
{
    const auto fft = makeFft(transformSizeOf(c));
    const int total = hopsFor(c) * c.hop;
    const auto in = noise(static_cast<std::size_t>(total), seed);
    const auto first = taps(c.hop, c.partitions, seed + 3U);
    const auto second = taps(c.hop, c.partitions, seed + 4U);
    INFO("seed=" << seed);

    convolve::UniformPartitionedConvolver slot0;
    slot0.prepare(c.hop, c.partitions, *fft);
    fillKernel(slot0.kernelSlot(0), first, c.hop, *fft);
    const auto stream0 = runStream(slot0, in, 1.0f, 0.0f);

    convolve::UniformPartitionedConvolver slot1;
    slot1.prepare(c.hop, c.partitions, *fft);
    fillKernel(slot1.kernelSlot(0), second, c.hop, *fft);
    const auto stream1 = runStream(slot1, in, 1.0f, 0.0f);

    for (const auto& [weight0, weight1] : kPinnedWeights)
    {
        // A freshly prepared convolver per weight pair, so every run starts on silence and the
        // comparison is between three takes of one stream rather than one take continuing after
        // another. A re-prepare rather than reset() keeps this leg independent of criterion 8.
        convolve::UniformPartitionedConvolver both;
        both.prepare(c.hop, c.partitions, *fft);
        fillKernel(both.kernelSlot(0), first, c.hop, *fft);
        fillKernel(both.kernelSlot(1), second, c.hop, *fft);

        const auto got = runStream(both, in, weight0, weight1);
        REQUIRE(got.size() == stream0.size());

        std::vector<double> want(stream0.size(), 0.0);
        double peak = 0.0;
        for (std::size_t q = 0; q < got.size(); ++q)
        {
            want[q] = static_cast<double>(weight0) * static_cast<double>(stream0[q])
                      + static_cast<double>(weight1) * static_cast<double>(stream1[q]);
            peak = std::max(peak, std::abs(want[q]));
        }
        const double worst = maxAbsDiff(got, want);
        INFO("H=" << c.hop << " K=" << c.partitions << " weights=(" << weight0 << ", " << weight1
             << ") peak=" << peak << " worst=" << worst);
        CHECK(worst <= 1e-6);
    }
}

/** Criterion 6's cross-backend half: the two transforms agree on one stream, which is the leg
    that would catch a per-backend factor this class failed to inherit. */
template <typename MakeFft, typename OtherFft>
inline void expectBackendsAgree(const MakeFft& makeFft, const OtherFft& other, const Case& c,
                                unsigned seed, double toleranceTimesPeak)
{
    const int total = hopsFor(c) * c.hop;
    const auto in = noise(static_cast<std::size_t>(total), seed);
    const auto filter = taps(c.hop, c.partitions, seed + 9U);
    INFO("seed=" << seed);

    auto firstFft = makeFft(transformSizeOf(c));
    convolve::UniformPartitionedConvolver platform;
    platform.prepare(c.hop, c.partitions, *firstFft);
    fillKernel(platform.kernelSlot(0), filter, c.hop, *firstFft);
    const auto got = runStream(platform, in, 1.0f, 0.0f);

    auto secondFft = other(transformSizeOf(c));
    convolve::UniformPartitionedConvolver oracle;
    oracle.prepare(c.hop, c.partitions, *secondFft);
    fillKernel(oracle.kernelSlot(0), filter, c.hop, *secondFft);
    const auto want = runStream(oracle, in, 1.0f, 0.0f);

    REQUIRE(got.size() == want.size());
    const double peak = peakAbs(want);
    REQUIRE(peak > 0.0);
    const double worst = maxAbsDiff(got, std::vector<double>(want.begin(), want.end()));
    INFO("H=" << c.hop << " K=" << c.partitions << " peak=" << peak << " worst=" << worst);
    CHECK(worst <= toleranceTimesPeak * peak);
}

/** Criterion 7: every configuration that cannot work is refused where a refusal can still be
        reported. */
template <typename MakeFft>
inline void expectPrepareRefusesUnusableConfigurations(const MakeFft& makeFft)
{
    const auto right = makeFft(256);
    const auto tooSmall = makeFft(128);
    const auto tooLarge = makeFft(1024);

    for (const int hop : { 0, -1, -128, 1, 3, 96, 100, 129 })
    {
        convolve::UniformPartitionedConvolver convolver;
        INFO("hop=" << hop);
        CHECK_THROWS_AS(convolver.prepare(hop, 4, *right), std::invalid_argument);
    }

    for (const int partitions : { 0, -1, -40 })
    {
        convolve::UniformPartitionedConvolver convolver;
        INFO("partitions=" << partitions);
        CHECK_THROWS_AS(convolver.prepare(128, partitions, *right), std::invalid_argument);
    }

    for (const int other : { 128, 1024 })
    {
        convolve::UniformPartitionedConvolver convolver;
        INFO("backend F=" << other);
        CHECK_THROWS_AS(convolver.prepare(128, 4, other == 128 ? *tooSmall : *tooLarge),
                        std::invalid_argument);
    }

    for (const int hop : { 2, 4, 64, 128, 256, 512 })
        for (const int partitions : { 1, 4, 128 })
        {
            const auto fft = makeFft(2 * hop);
            convolve::UniformPartitionedConvolver convolver;
            INFO("hop=" << hop << " K=" << partitions);
            CHECK_NOTHROW(convolver.prepare(hop, partitions, *fft));
            CHECK(convolver.hop() == hop);
            CHECK(convolver.partitions() == partitions);
            CHECK(convolver.latencySamples() == hop);
        }
}

/** Criterion 7's figure: the three spectrum stores against K × (P + 1) × 2 × 4 per store. */
template <typename MakeFft>
inline void expectSpectrumBytesAreTheArithmetic(const MakeFft& makeFft)
{
    for (const Case c : { Case { 128, 128 }, Case { 64, 32 }, Case { 512, 512 } })
    {
        const auto fft = makeFft(transformSizeOf(c));
        convolve::UniformPartitionedConvolver convolver;
        convolver.prepare(c.hop, c.partitions, *fft);

        const std::size_t perStore
            = static_cast<std::size_t>(c.partitions) * static_cast<std::size_t>(c.hop + 1) * 2u
              * sizeof(float);
        INFO("H=" << c.hop << " K=" << c.partitions << " bytes=" << convolver.spectrumBytes()
             << " K·(P+1)·2·4 per store=" << perStore);
        CHECK(convolver.spectrumBytes() == 3 * perStore);
        CHECK(convolver.kernelSlot(0).bytes() == perStore);
    }

    // The delay line rounds up to a power of two — the cost of the power of two Container documents
    // — so a K that is not one shows the rounding rather than the model.
    const Case rounded { 128, 768 };
    const auto fft = makeFft(transformSizeOf(rounded));
    convolve::UniformPartitionedConvolver convolver;
    convolver.prepare(rounded.hop, rounded.partitions, *fft);
    const std::size_t row = static_cast<std::size_t>(rounded.hop + 1) * 2u * sizeof(float);
    const std::size_t want = (1024u + 2u * static_cast<std::size_t>(rounded.partitions)) * row;
    INFO("K=768 bytes=" << convolver.spectrumBytes() << " want=" << want);
    CHECK(convolver.spectrumBytes() == want);
}

/** Criterion 8: after reset the next take cannot leak from the one before it, bit for bit — the
    GrainHistory claim, tested the way mode 1 tests it. */
template <typename MakeFft>
inline void expectResetIsFresh(const MakeFft& makeFft, const Case& c, unsigned seed)
{
    const auto fft = makeFft(transformSizeOf(c));
    const int total = hopsFor(c) * c.hop;
    const auto in = noise(static_cast<std::size_t>(total), seed);
    const auto other = noise(static_cast<std::size_t>(total), seed + 5U);
    const auto filter = taps(c.hop, c.partitions, seed + 11U);
    INFO("seed=" << seed);

    std::vector<float> baseline;
    {
        convolve::UniformPartitionedConvolver fresh;
        fresh.prepare(c.hop, c.partitions, *fft);
        fillKernel(fresh.kernelSlot(0), filter, c.hop, *fft);
        baseline = runStream(fresh, in, 1.0f, 0.0f);
    }
    REQUIRE(peakAbs(baseline) > 0.0);

    convolve::UniformPartitionedConvolver convolver;
    convolver.prepare(c.hop, c.partitions, *fft);
    fillKernel(convolver.kernelSlot(0), filter, c.hop, *fft);
    runStream(convolver, other, 1.0f, 0.0f);
    convolver.reset();
    const auto afterReset = runStream(convolver, in, 1.0f, 0.0f);

    REQUIRE(afterReset.size() == baseline.size());
    for (std::size_t q = 0; q < baseline.size(); ++q)
    {
        INFO("q=" << q);
        CHECK(afterReset[q] == baseline[q]);
    }

    ///< A re-prepare is the other way back, and it also clears the filter.
    convolver.prepare(c.hop, c.partitions, *fft);
    fillKernel(convolver.kernelSlot(0), filter, c.hop, *fft);
    const auto afterReprepare = runStream(convolver, in, 1.0f, 0.0f);
    for (std::size_t q = 0; q < baseline.size(); ++q)
    {
        INFO("q=" << q);
        CHECK(afterReprepare[q] == baseline[q]);
    }

    // A reset leaves the two kernel slots alone — the filter is not stream state — so a caller in
    // the middle of a kernel crossfade keeps it across a take boundary.
    convolve::UniformPartitionedConvolver keeps;
    keeps.prepare(c.hop, c.partitions, *fft);
    fillKernel(keeps.kernelSlot(1), filter, c.hop, *fft);
    keeps.reset();
    double survives = 0.0;
    for (int k = 0; k < keeps.kernelSlot(1).partitions(); ++k)
        for (int b = 0; b < keeps.kernelSlot(1).bins() * 2; ++b)
            survives = std::max(survives, std::abs(static_cast<double>(keeps.kernelSlot(1).row(k)[b])));
    INFO("largest kernel-slot bin after reset=" << survives);
    CHECK(survives > 0.0);
}

/** The Fft contract's never-read slots cannot reach the output: DC and Nyquist imaginary bins of a
    kernel row are written garbage and no sample may change. */
template <typename MakeFft>
inline void expectNeverReadSlotsCannotReachTheOutput(const MakeFft& makeFft, const Case& c,
                                                     unsigned seed)
{
    const auto fft = makeFft(transformSizeOf(c));
    const int total = hopsFor(c) * c.hop;
    const auto in = noise(static_cast<std::size_t>(total), seed);
    const auto filter = taps(c.hop, c.partitions, seed + 13U);
    INFO("seed=" << seed);

    auto runWithPoison = [&](bool poison) {
        convolve::UniformPartitionedConvolver convolver;
        convolver.prepare(c.hop, c.partitions, *fft);
        fillKernel(convolver.kernelSlot(0), filter, c.hop, *fft);
        if (poison)
        {
            for (int k = 0; k < convolver.kernelSlot(0).partitions(); ++k)
            {
                convolver.kernelSlot(0).row(k)[1] = std::numeric_limits<float>::quiet_NaN();
                convolver.kernelSlot(0).row(k)[2 * c.hop + 1]
                    = std::numeric_limits<float>::quiet_NaN();
            }
            for (int k = 0; k < convolver.kernelSlot(1).partitions(); ++k)
            {
                convolver.kernelSlot(1).row(k)[1] = std::numeric_limits<float>::quiet_NaN();
                convolver.kernelSlot(1).row(k)[2 * c.hop + 1]
                    = std::numeric_limits<float>::quiet_NaN();
            }
        }
        return runStream(convolver, in, 0.5f, 0.5f);
    };

    const auto clean = runWithPoison(false);
    const auto poisoned = runWithPoison(true);

    REQUIRE(! clean.empty());
    REQUIRE(peakAbs(poisoned) > 0.0);
    for (std::size_t q = 0; q < clean.size(); ++q)
    {
        INFO("q=" << q);
        CHECK(poisoned[q] == clean[q]);
    }
}
}
