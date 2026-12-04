#pragma once

/** The item-03 acceptance legs, written against the conditioning chain rather than a backend.

    Included by two test programs — one driving fft::Dft (the oracle, JUCE-light) and one driving
    fft::JuceFft (the platform transform) — so "both backends" is one set of assertions run twice.
    The allocation legs are deliberately absent: they belong to the one binary that replaces
    operator new. */

#include "IrConditioner.hpp"
#include "IrLengths.hpp"
#include "SnapshotHistory.hpp"

#include <ChannelMap.hpp>
#include <Convolve.hpp>
#include <Fft.hpp>
#include <HopScheduler.hpp>

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <random>
#include <stdexcept>
#include <vector>

namespace liveircheck
{
constexpr double kPi = 3.14159265358979323846;

/** 03 C2's rung on the reassembled kernel's L2 norm. */
constexpr double kEnergyTolerance = 1e-6;

/** The rung 03's shape legs and 04's delta legs share: a float FFT round trip leaves ~1e-7 of the
    local magnitude, so a shape is pinned at 1e-5 · peak and nothing looser. */
constexpr double kShapeTolerance = 1e-5;

/** ±1.5 dB: the gate C3 puts on uncorrelated input, where unit L2 is an exact statement about
    variance rather than an approximation of one. */
constexpr double kLevelTrackingDb = 1.5;

/** √3, so a uniform draw in [−√3, √3] has unit variance and the ratio a leg measures is the
    kernel's, not the generator's. */
constexpr float kUnitVarianceAmplitude = 1.7320508075688772f;

inline double hannAt(int index, int length) noexcept
{
    return 0.5 * (1.0 - std::cos(2.0 * kPi * static_cast<double>(index)
                                 / static_cast<double>(length)));
}

inline std::vector<float> noise(std::size_t count, unsigned seed,
                                float amplitude = 0.25f)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> spread(-amplitude, amplitude);
    std::vector<float> out(count);
    for (float& sample : out)
        sample = spread(rng);
    return out;
}

/** Three material shapes: what the derivation is about (noise), what it is not about (a tone,
    whose energy sits in one bin), and what a kernel with a hole in it responds to (clicks). */
enum class Shape
{
    Noise,
    Tone,
    Clicks,
};

inline const char* nameOf(Shape shape) noexcept
{
    switch (shape)
    {
        case Shape::Noise:
            return "noise";
        case Shape::Tone:
            return "tone";
        case Shape::Clicks:
            return "clicks";
    }
    return "?";
}

inline std::vector<float> material(Shape shape, std::size_t count, unsigned seed)
{
    switch (shape)
    {
        case Shape::Noise:
            return noise(count, seed, kUnitVarianceAmplitude);
        case Shape::Tone:
        {
            std::vector<float> out(count);
            for (std::size_t i = 0; i < count; ++i)
                out[i] = 0.5f * static_cast<float>(
                                   std::sin(2.0 * kPi * static_cast<double>(i) / 41.0));
            return out;
        }
        case Shape::Clicks:
        {
            auto out = noise(count, seed, 0.01f);
            std::mt19937 rng(seed + 1U);
            std::uniform_real_distribution<float> spread(-1.0f, 1.0f);
            for (std::size_t i = 17; i < count; i += 257)
                out[i] = spread(rng);
            return out;
        }
    }
    return {};
}

inline double l2Norm(const std::vector<double>& v)
{
    double energy = 0.0;
    for (const double sample : v)
        energy += sample * sample;
    return std::sqrt(energy);
}

inline double peakAbs(const std::vector<double>& v)
{
    double peak = 0.0;
    for (const double sample : v)
        peak = std::max(peak, std::abs(sample));
    return peak;
}

inline double maxAbsDiff(const std::vector<double>& a, const std::vector<double>& b)
{
    double worst = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i)
        worst = std::max(worst, std::abs(a[i] - b[i]));
    return worst;
}

inline double rmsOf(const std::vector<float>& v, std::size_t from, std::size_t to)
{
    double energy = 0.0;
    for (std::size_t i = from; i < to; ++i)
        energy += static_cast<double>(v[i]) * static_cast<double>(v[i]);
    return std::sqrt(energy / static_cast<double>(to - from));
}

inline double toDb(double ratio)
{
    return 20.0 * std::log10(ratio);
}

/** The kernel a slot holds, read back through the transform: the inverse of row k contributes that
    partition's P taps, which is exactly what the forward put in. Built here rather than read out of
    the conditioner, so the expectation is not the component under test's own output (F-017). */
template <typename MakeFft>
inline std::vector<double> reassembleKernel(const MakeFft& makeFft,
                                            const convolve::KernelSpectra& slot)
{
    const auto fft = makeFft(slot.transformSize());
    const int sizeF = slot.transformSize();
    const int partitionSize = sizeF / 2;

    std::vector<double> taps(static_cast<std::size_t>(slot.partitions())
                             * static_cast<std::size_t>(partitionSize),
                             0.0);
    std::vector<float> block(static_cast<std::size_t>(sizeF), 0.0f);
    for (int k = 0; k < slot.partitions(); ++k)
    {
        fft->inverse(slot.row(k), block.data());
        for (int i = 0; i < partitionSize; ++i)
            taps[static_cast<std::size_t>(k * partitionSize + i)]
                = static_cast<double>(block[static_cast<std::size_t>(i)]);
    }
    return taps;
}

/** C1: the taper is one window over the whole capture, not one per partition. A constant capture
    can only produce the window itself, so the comparison is against the analytic Hann and every
    interior partition boundary is checked by the same loop. */
template <typename MakeFft>
inline void expectOneTaperAcrossTheWholeCapture(const MakeFft& makeFft, int irLength, int hop)
{
    const auto fft = makeFft(2 * hop);
    liveir::IrConditioner conditioner;
    conditioner.prepare(irLength, hop, *fft);

    convolve::KernelSpectra slot;
    slot.prepare(irLength / hop, 2 * hop);

    const std::vector<float> capture(static_cast<std::size_t>(irLength), 1.0f);
    conditioner.build(capture.data(), slot);

    const auto kernel = reassembleKernel(makeFft, slot);
    REQUIRE(kernel.size() == static_cast<std::size_t>(irLength));

    double windowEnergy = 0.0;
    for (int i = 0; i < irLength; ++i)
        windowEnergy += hannAt(i, irLength) * hannAt(i, irLength);
    const double scale = 1.0 / std::sqrt(windowEnergy);

    std::vector<double> want(static_cast<std::size_t>(irLength));
    for (int i = 0; i < irLength; ++i)
        want[static_cast<std::size_t>(i)] = hannAt(i, irLength) * scale;

    const double peak = peakAbs(want);
    REQUIRE(peak > 0.0);
    const double worst = maxAbsDiff(kernel, want);
    INFO("L_ir=" << irLength << " hop=" << hop << " peak=" << peak << " worst=" << worst);
    CHECK(worst <= kShapeTolerance * peak);

    // The endpoints by name: the taper reaches zero at the head and the far tail of one window, not
    // a second window restarting. Exact zero is not available here — the read-back is the inverse of
    // a spectral product, which leaves ~1e-8 where the answer is zero — so the endpoint is pinned on
    // the same rung as the rest of the shape.
    CHECK(std::abs(kernel.front()) <= kShapeTolerance * peak);
    CHECK(std::abs(kernel.back() - want.back()) <= kShapeTolerance * peak);
}

/** C2: unit L2 is what ships, for every length in the set and every material shape. */
template <typename MakeFft>
inline void expectUnitEnergyKernel(const MakeFft& makeFft, int irLength, int hop, Shape shape,
                                   unsigned seed)
{
    const auto fft = makeFft(2 * hop);
    liveir::IrConditioner conditioner;
    conditioner.prepare(irLength, hop, *fft);

    convolve::KernelSpectra slot;
    slot.prepare(irLength / hop, 2 * hop);

    const auto capture = material(shape, static_cast<std::size_t>(irLength), seed);
    conditioner.build(capture.data(), slot);
    const auto kernel = reassembleKernel(makeFft, slot);
    REQUIRE(kernel.size() == static_cast<std::size_t>(irLength));

    const double norm = l2Norm(kernel);
    INFO("L_ir=" << irLength << " hop=" << hop << " shape=" << nameOf(shape)
         << " ||h||_2=" << norm << " deviation=" << std::abs(norm - 1.0));
    CHECK(std::abs(norm - 1.0) <= kEnergyTolerance);
}

/** Runs one stream through the convolver this kernel drives, one hop per call. */
inline std::vector<float> runThroughKernel(convolve::UniformPartitionedConvolver& convolver,
                                           const std::vector<float>& in)
{
    const int hop = convolver.hop();
    const int hops = static_cast<int>(in.size()) / hop;
    std::vector<float> out(static_cast<std::size_t>(hops) * static_cast<std::size_t>(hop), 0.0f);

    const float* inPtr = in.data();
    float* outPtr = out.data();
    for (int k = 0; k < hops; ++k)
    {
        convolver.processHop(inPtr, outPtr, 1.0f, 0.0f);
        inPtr += hop;
        outPtr += hop;
    }
    return out;
}

struct LevelTracking
{
    double irLength = 0.0;
    double inputDb = 0.0;
    double wetDb = 0.0;
    double deviationDb = 0.0;
};

/** Builds the kernel from the tail of @p sidechain, streams @p main through it and compares the RMS
    of the two over the window where the whole kernel is engaged. */
template <typename MakeFft>
inline LevelTracking measureLevelTracking(const MakeFft& makeFft, int irLength, int hop,
                                          const std::vector<float>& main,
                                          const std::vector<float>& sidechain, unsigned seed,
                                          std::size_t measuredTarget)
{
    const auto fft = makeFft(2 * hop);
    liveir::IrConditioner conditioner;
    conditioner.prepare(irLength, hop, *fft);

    convolve::UniformPartitionedConvolver convolver;
    convolver.prepare(hop, irLength / hop, *fft);

    const auto capture = sidechain;
    conditioner.build(capture.data(), convolver.kernelSlot(0));

    const auto out = runThroughKernel(convolver, main);
    REQUIRE(static_cast<int>(out.size()) == static_cast<int>(main.size()));
    for (const float sample : out)
        REQUIRE(std::isfinite(sample));

    // The tail window, where the kernel's oldest tap is reading real input: the stream needs
    // irLength + 2·hop of history before the wet level means what the derivation says.
    const std::size_t measured = std::min<std::size_t>(main.size() / 2, measuredTarget);
    REQUIRE(measured > 0);

    const double inRms = rmsOf(main, main.size() - measured, main.size());
    const double wetRms = rmsOf(out, main.size() - measured, main.size());
    INFO("seed=" << seed << " L_ir=" << irLength << " hop=" << hop << " measured=" << measured);
    return { static_cast<double>(irLength), toDb(inRms), toDb(wetRms), toDb(wetRms / inRms) };
}

/** C3's gated row: uncorrelated input, unit variance, every length in the set. */
template <typename MakeFft>
inline void expectUnitVarianceTracksTheInput(const MakeFft& makeFft, int irLength, int hop,
                                             unsigned seed)
{
    const int total = irLength + 2 * hop + 32768;
    const auto sidechain = noise(static_cast<std::size_t>(irLength), seed, kUnitVarianceAmplitude);
    const auto mainStream = noise(static_cast<std::size_t>(total), seed + 1U, kUnitVarianceAmplitude);

    const auto tracking = measureLevelTracking(makeFft, irLength, hop, mainStream, sidechain, seed,
                                               32768);
    INFO("noise at L_ir=" << irLength << " input=" << tracking.inputDb << " dB wet="
         << tracking.wetDb << " dB deviation=" << tracking.deviationDb << " dB");
    CHECK(std::abs(tracking.deviationDb) <= kLevelTrackingDb);
}

/** C3's printed rows: coherent and sparse material, where the assumption's defeat condition lives.
    Gated at nothing — the deviation is M9's listening figure, not a tolerance to widen. */
template <typename MakeFft>
inline void reportLevelTrackingForCoherentMaterial(const MakeFft& makeFft, int irLength, int hop,
                                                   unsigned seed)
{
    const int total = irLength + 2 * hop + 4096;
    for (const Shape shape : { Shape::Noise, Shape::Tone, Shape::Clicks })
    {
        const auto sidechain = material(shape, static_cast<std::size_t>(irLength), seed);
        const auto mainStream = noise(static_cast<std::size_t>(total), seed + 1U,
                                      kUnitVarianceAmplitude);
        const auto tracking = measureLevelTracking(makeFft, irLength, hop, mainStream, sidechain,
                                                   seed, 4096);
        std::printf("live ir level tracking: L_ir=%6d hop=%d kernel=%-6s input=%7.2f dB wet=%7.2f dB deviation=%+7.2f dB\n",
                    irLength, hop, nameOf(shape), tracking.inputDb, tracking.wetDb,
                    tracking.deviationDb);
    }
}

/** C4: no energy means no kernel and no division — the exact-zero rung, a finite output, and the
    counter moved once. */
template <typename MakeFft>
inline void expectSilentCaptureGivesAnExactZeroKernel(const MakeFft& makeFft, int irLength, int hop)
{
    const auto fft = makeFft(2 * hop);
    liveir::IrConditioner conditioner;
    conditioner.prepare(irLength, hop, *fft);

    convolve::KernelSpectra slot;
    slot.prepare(irLength / hop, 2 * hop);

    const std::vector<float> silence(static_cast<std::size_t>(irLength), 0.0f);
    const std::int64_t before = conditioner.silentKernelCount();
    conditioner.build(silence.data(), slot);

    CHECK(conditioner.silentKernelCount() == static_cast<std::int64_t>(before + 1));

    const auto kernel = reassembleKernel(makeFft, slot);
    REQUIRE(kernel.size() == static_cast<std::size_t>(irLength));
    for (std::size_t i = 0; i < kernel.size(); ++i)
    {
        INFO("tap " << i);
        CHECK(kernel[i] == 0.0);
    }

    // And a stream through it stays finite and silent rather than picking up a NaN from a gain that
    // was never computable.
    convolve::UniformPartitionedConvolver convolver;
    convolver.prepare(hop, irLength / hop, *fft);
    conditioner.build(silence.data(), convolver.kernelSlot(0));
    const auto in = noise(static_cast<std::size_t>(4 * hop), 4242U, 0.5f);
    const auto out = runThroughKernel(convolver, in);
    REQUIRE(out.size() == static_cast<std::size_t>(4 * hop));
    for (std::size_t i = 0; i < out.size(); ++i)
    {
        INFO("out " << i);
        CHECK(out[i] == 0.0f);
    }

    // A capture carrying a non-finite sample takes the same path rather than dividing by a sum that
    // is not a number: the host's bus is the boundary, and the hop path may not report what it finds.
    for (const float poison : { std::numeric_limits<float>::infinity(),
                                std::numeric_limits<float>::quiet_NaN() })
    {
        std::vector<float> broken(static_cast<std::size_t>(irLength), 0.25f);
        broken[static_cast<std::size_t>(irLength) / 2] = poison;
        std::vector<float> taps(static_cast<std::size_t>(irLength), 1.0f);

        const std::int64_t counted = conditioner.silentKernelCount();
        const float poisonGain = conditioner.condition(broken.data(), taps.data());
        CHECK(poisonGain == 1.0f);
        CHECK(conditioner.silentKernelCount() == counted + 1);
        for (std::size_t i = 0; i < taps.size(); ++i)
        {
            INFO("tap " << i << " poison=" << poison);
            CHECK(taps[i] == 0.0f);
        }
    }
}

/** C5's structural half, shared with the alloc binary: a refresh does exactly the partitions it is
    told to and says so only when the set is complete. */
template <typename MakeFft>
inline void expectRefreshWalksTheSetAndReportsCompletion(const MakeFft& makeFft, int irLength,
                                                         int hop)
{
    const auto fft = makeFft(2 * hop);
    liveir::IrConditioner conditioner;
    conditioner.prepare(irLength, hop, *fft);

    const int partitions = irLength / hop;
    convolve::KernelSpectra slot;
    slot.prepare(partitions, 2 * hop);

    const auto capture = noise(static_cast<std::size_t>(irLength), 97U, 0.4f);
    std::vector<float> taps(static_cast<std::size_t>(irLength));
    conditioner.condition(capture.data(), taps.data());

    // A pass in 7-partition steps, so a completion signal that fired early would show as a row the
    // slot never got: compare against the finished kernel written by one whole-chain build.
    convolve::KernelSpectra whole;
    whole.prepare(partitions, 2 * hop);
    conditioner.build(capture.data(), whole);

    bool complete = true;
    int written = 0;
    for (int first = 0; first < partitions; first += 7)
    {
        const int count = std::min(7, partitions - first);
        complete = conditioner.refresh(taps.data(), slot, first, count);
        CHECK(complete == (first + count >= partitions));
        written += count;

        for (int k = 0; k < partitions; ++k)
        {
            const bool expected = k < written;
            for (int bin = 0; bin < slot.bins(); ++bin)
            {
                const double got = std::abs(static_cast<double>(slot.row(k)[2 * bin]));
                const double reference = std::abs(static_cast<double>(whole.row(k)[2 * bin]));
                INFO("partition " << k << " bin " << bin << " written=" << written);
                if (expected)
                    CHECK(got == reference);
                else
                    CHECK(got == 0.0);
            }
        }
    }
    CHECK(complete);
    CHECK(written == partitions);
}

/** C6: the kernel comes from the pointer the map handed over, which for a mono main and a wider
    sidechain is the scheduler's fold — not from channel 0, and not from a rule re-derived here. */
class SidechainTap final : public engine::Engine
{
public:
    void prepare(const engine::EngineConfig& config) override
    {
        hop = config.hop;
    }

    void reset() override
    {
        seen.clear();
    }

    int latencySamples() const override { return 0; }

    void processHop(const float* const* a, const float* const* b, float* const* out,
                    int numChannels) override
    {
        static_cast<void>(a);
        for (int channel = 0; channel < numChannels; ++channel)
        {
            auto& row = seen[static_cast<std::size_t>(channel)];
            row.insert(row.end(), b[channel], b[channel] + hop);
        }
        for (int channel = 0; channel < numChannels; ++channel)
            std::fill_n(out[channel], hop, 0.0f);
    }

    int hop = 0;
    std::vector<std::vector<float>> seen;
};

struct Handover
{
    std::vector<std::vector<float>> byProcessed; ///< what the Engine was handed, per processed channel
    std::vector<std::vector<float>> sidechain;   ///< the chB streams that went in
};

inline Handover runHandover(int chA, int chB, int chOut, int hop, int hops)
{
    const int total = hops * hop;
    SidechainTap tap;
    tap.seen.assign(static_cast<std::size_t>(chOut), {});

    engine::HopScheduler scheduler(tap);
    engine::SchedulerConfig schedulerConfig;
    schedulerConfig.engine.hop = hop;
    schedulerConfig.engine.maxChannels = chOut;
    schedulerConfig.engine.latencySamples = 0;
    schedulerConfig.channels = chA;
    schedulerConfig.sidechainChannels = chB;
    schedulerConfig.maxHostBlock = 2048;
    schedulerConfig.map = engine::ChannelMap::resolve(chA, chB, chOut).map;
    scheduler.prepare(schedulerConfig);

    Handover handover;
    std::vector<const float*> a(static_cast<std::size_t>(chA));
    std::vector<const float*> b(static_cast<std::size_t>(chB));
    std::vector<float*> out(static_cast<std::size_t>(chOut));
    std::vector<std::vector<float>> aStream;
    for (int channel = 0; channel < chA; ++channel)
    {
        aStream.push_back(noise(static_cast<std::size_t>(total),
                                1000U + static_cast<unsigned>(channel)));
        a[static_cast<std::size_t>(channel)] = aStream.back().data();
    }
    for (int channel = 0; channel < chB; ++channel)
    {
        handover.sidechain.push_back(noise(static_cast<std::size_t>(total),
                                           2000U + static_cast<unsigned>(channel)));
        b[static_cast<std::size_t>(channel)] = handover.sidechain.back().data();
    }
    std::vector<std::vector<float>> outStream(
        static_cast<std::size_t>(chOut), std::vector<float>(static_cast<std::size_t>(total), 0.0f));
    for (int channel = 0; channel < chOut; ++channel)
        out[static_cast<std::size_t>(channel)] = outStream[static_cast<std::size_t>(channel)].data();

    // One callback carrying the whole stream: the handover is what this leg is about, not the plan.
    scheduler.process(a.data(), b.data(), out.data(), chOut, total);
    REQUIRE(scheduler.hopCount() == static_cast<std::uint64_t>(hops));

    handover.byProcessed = tap.seen;
    return handover;
}

/** Builds one kernel and reads it back, so a leg compares kernels rather than spectra. */
template <typename MakeFft>
inline std::vector<double> kernelFrom(const MakeFft& makeFft, int irLength, int hop,
                                      const std::vector<float>& capture)
{
    const auto fft = makeFft(2 * hop);
    liveir::IrConditioner conditioner;
    conditioner.prepare(irLength, hop, *fft);

    convolve::KernelSpectra slot;
    slot.prepare(irLength / hop, 2 * hop);
    conditioner.build(capture.data(), slot);
    return reassembleKernel(makeFft, slot);
}

/** C6: the kernel comes from the pointer the map handed over, which for a mono main and a wider
    sidechain is the scheduler's fold — the mean, not channel 0 and not a rule re-derived here. */
template <typename MakeFft>
inline void expectTheFoldedHandoverBuildsTheMeanKernel(const MakeFft& makeFft, int hop)
{
    const int irLength = 4 * hop;
    const int chB = 4;
    const auto handover = runHandover(1, chB, 1, hop, irLength / hop);
    REQUIRE(handover.byProcessed.size() == 1);
    REQUIRE(handover.byProcessed[0].size() == static_cast<std::size_t>(irLength));

    // The model's mean is summed here, in double, so agreement says the fold reached the kernel —
    // and the component under test did not produce its own expectation (F-017).
    std::vector<float> mean(static_cast<std::size_t>(irLength), 0.0f);
    for (int i = 0; i < irLength; ++i)
    {
        double acc = 0.0;
        for (int channel = 0; channel < chB; ++channel)
            acc += static_cast<double>(handover.sidechain[static_cast<std::size_t>(channel)]
                                           [static_cast<std::size_t>(i)]);
        mean[static_cast<std::size_t>(i)] = static_cast<float>(acc / static_cast<double>(chB));
    }

    const auto shipped = kernelFrom(makeFft, irLength, hop, handover.byProcessed[0]);
    const auto want = kernelFrom(makeFft, irLength, hop, mean);
    REQUIRE(shipped.size() == want.size());

    const double peak = peakAbs(want);
    REQUIRE(peak > 0.0);
    const double worst = maxAbsDiff(shipped, want);
    INFO("chB=" << chB << " hop=" << hop << " peak=" << peak << " worst=" << worst);
    CHECK(worst <= kShapeTolerance * peak);

    // The other half of the claim: the folded kernel is not the one channel 0 would give, which is
    // what separates "inherited the fold" from "read the first pointer it could find".
    const auto fromChannelZero = kernelFrom(makeFft, irLength, hop, handover.sidechain[0]);
    const double away = maxAbsDiff(shipped, fromChannelZero);
    INFO("distance from the channel-0 kernel=" << away << " (kernel peak " << peak << ")");
    CHECK(away > 0.5 * peak);
}

/** C6's family boundary: with a stereo main and a mono sidechain nothing folds, so each processed
    channel is handed sidechain channel 0 and the kernels are identical by broadcast, not by fold. */
template <typename MakeFft>
inline void expectTheBroadcastHandoverBuildsOneKernelPerChannelPair(const MakeFft& makeFft, int hop)
{
    const int irLength = 4 * hop;
    const auto handover = runHandover(2, 1, 2, hop, irLength / hop);
    REQUIRE(handover.byProcessed.size() == 2);

    for (int channel = 0; channel < 2; ++channel)
    {
        const auto& seen = handover.byProcessed[static_cast<std::size_t>(channel)];
        REQUIRE(seen.size() == handover.sidechain[0].size());
        for (std::size_t i = 0; i < seen.size(); ++i)
        {
            INFO("channel " << channel << " i=" << i);
            CHECK(seen[i] == handover.sidechain[0][i]);
        }
    }

    const auto first = kernelFrom(makeFft, irLength, hop, handover.byProcessed[0]);
    const auto second = kernelFrom(makeFft, irLength, hop, handover.byProcessed[1]);
    REQUIRE(first.size() == second.size());
    CHECK(maxAbsDiff(first, second) == 0.0);
}

/** C7: the shipped set is a choice list and every member partitions at every hop the shell offers.
    The hop set is src/Entangle/EntangleProcessor.h's `hopValues` written out, because the
    JUCE-light library cannot read the shell's header and the leg is the cross-check between them. */
inline void expectTheLengthSetPartitionsAtEveryShippedHop()
{
    static constexpr int kShippedHopValues[] = { 64, 128, 256, 512 };

    for (const int length : liveir::irLengthValues)
        for (const int hop : kShippedHopValues)
        {
            INFO("L_ir=" << length << " hop=" << hop);
            CHECK(liveir::partitionableAt(length, hop));
        }

    // The leg that would fire if someone added 3000, and the two degenerate cases the same rule
    // refuses.
    CHECK_FALSE(liveir::partitionableAt(3000, 128));
    CHECK_FALSE(liveir::partitionableAt(0, 128));
    CHECK_FALSE(liveir::partitionableAt(4096, 0));
    CHECK(liveir::defaultIrLength == 16384);
}

/** The conditioner's own prepare rejections — the one place they can still be reported. */
template <typename MakeFft>
inline void expectPrepareRefusesUnusableConfigurations(const MakeFft& makeFft)
{
    const auto right = makeFft(256);
    const auto wrongSize = makeFft(512);

    for (const int length : { 0, -1, -8192 })
    {
        liveir::IrConditioner conditioner;
        INFO("L_ir=" << length);
        CHECK_THROWS_AS(conditioner.prepare(length, 128, *right), std::invalid_argument);
    }

    for (const int length : { 4000, 4097, 12 * 128 + 1 })
    {
        liveir::IrConditioner conditioner;
        INFO("L_ir=" << length);
        CHECK_THROWS_AS(conditioner.prepare(length, 128, *right), std::invalid_argument);
    }

    for (const int partition : { 0, 1, 3, 96, 100 })
    {
        // P is checked before divisibility and before the backend, so a length that would divide
        // evenly still reports the partition itself.
        liveir::IrConditioner conditioner;
        INFO("P=" << partition);
        CHECK_THROWS_AS(conditioner.prepare(4095, partition, *makeFft(4)), std::invalid_argument);
    }

    {
        liveir::IrConditioner conditioner;
        CHECK_THROWS_AS(conditioner.prepare(4096, 128, *wrongSize), std::invalid_argument);
    }

    for (const int length : { 2, 128, 4096, 98304 })
        for (const int hop : { 2, 64, 128, 512 })
        {
            if (!liveir::partitionableAt(length, hop))
                continue;
            const auto fft = makeFft(2 * hop);
            liveir::IrConditioner conditioner;
            INFO("L_ir=" << length << " hop=" << hop);
            CHECK_NOTHROW(conditioner.prepare(length, hop, *fft));
            CHECK(conditioner.partitions() == length / hop);
            CHECK(conditioner.transformSize() == 2 * hop);
            CHECK(conditioner.silentKernelCount() == 0);
        }
}

/** The below-zero-silence rule the capture leans on, and the wrap it has to survive. */
inline void expectTheHistoryReadsSilenceBelowZero(int irLength, int hop)
{
    liveir::SnapshotHistory history;
    history.prepare(irLength, hop);

    std::vector<float> capture(static_cast<std::size_t>(irLength), 1.0f);
    history.read(capture.data());
    for (std::size_t i = 0; i < capture.size(); ++i)
        CHECK(capture[i] == 0.0f);

    const int pushedHops = irLength / hop + 3;
    std::vector<float> all(static_cast<std::size_t>(pushedHops) * static_cast<std::size_t>(hop));
    for (std::size_t i = 0; i < all.size(); ++i)
        all[i] = static_cast<float>(i % 97U) - 48.0f;

    for (int k = 0; k < pushedHops; ++k)
        history.push(all.data() + static_cast<std::size_t>(k) * static_cast<std::size_t>(hop), hop);

    history.read(capture.data());
    const std::size_t base = all.size() - static_cast<std::size_t>(irLength);
    for (int i = 0; i < irLength; ++i)
    {
        INFO("i=" << i);
        CHECK(capture[static_cast<std::size_t>(i)] == all[base + static_cast<std::size_t>(i)]);
    }

    // The first capture after a reset is the silent one again, and the counter restarts with it.
    history.reset();
    CHECK(history.written() == 0);
    history.read(capture.data());
    for (std::size_t i = 0; i < capture.size(); ++i)
        CHECK(capture[i] == 0.0f);
}
}
