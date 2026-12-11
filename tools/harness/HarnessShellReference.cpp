#include "HarnessShell.hpp"

#include <DcBlocker.hpp>
#include <GrainEngine.hpp>
#include <HopScheduler.hpp>
#include <SoftClipper.hpp>

#include "JuceTransformFactory.h"

#include <cmath>
#include <vector>

namespace harness
{

/** The shipped chain with no shell in it, built by the same builder the shell calls
    (entangle::makeChain) at the configuration the shell is configured to. §5.1 — anything the
    shell converts, delays or gains shows up here and nowhere else. Composing the chain a second way
    would stop this comparing against what ships, which is why the builder is shared.

    The variant is part of the leg's identity, not a switch on convenience: M3 item 2 criterion C1
    requires every leg to say which chain it runs on, because an anchor measured through a chain that
    has quietly gained a high-pass no longer pins the engine's gain. */
Stream renderReference(const Shape &shape, const Stream &a, const Stream &b, int channels,
                       int sidechainChannels, const std::vector<int> &blocks,
                       const MixSetting &mix,
                       entangle::ChainVariant variant, entangle::EngineMode mode, int irLength)
{
    static const JuceTransformFactory factory; ///< outlives every engine built below it
    auto wet = entangle::makeChain(factory, mode, variant);

    entangle::ChainConfig chain;
    chain.sampleRate = kSampleRate;
    chain.hop = shape.hop;
    /* The shell's own rule, mirrored so the reference is sized the way the product sizes: each engine's
       length is 0 where that engine is not the installed one. */
    chain.mode = mode;
    chain.grainLength = mode == entangle::EngineMode::Grain
                            ? EntangleAudioProcessor::clampGrainLength(shape.chosen, shape.hop)
                            : 0;
    chain.irLength = mode == entangle::EngineMode::LiveIr ? irLength : 0;
    chain.channels = channels;
    chain.sidechainChannels = sidechainChannels;
    chain.outputChannels = channels;
    chain.maxHostBlock = EntangleAudioProcessor::maxHostBlockFor(kMaxBlock);

    const engine::SchedulerConfig config = entangle::makeSchedulerConfig(chain);
    /* The resolved count, not the bus width: for every configuration the harness drives today the two
        agree, and writing the pointer arrays from the map is what keeps this harness resolving the way
        the product does rather than by index (EngineChain.h's "one builder, two callers"). */
    const int processed = config.map.channels;

    /* Targets before prepare so the coefficients snap onto them, then again on every callback — the
        order EntangleAudioProcessor uses in configureRings and processBlock. A static setting makes
        the two identical; the point of mirroring it is that a moving one stays comparable. */
    const float effectiveDial = entangle::effectiveBlend(mix.dial, sidechainChannels > 0);
    wet->setBlendTarget(effectiveDial);
    wet->setOutputGainTarget(mix.gainDb);
    wet->setBypassTarget(mix.bypass);
    wet->setNormalisationAmountTarget(mix.normalisationAmount);
    wet->setSilenceFloorTarget(mix.floorDb);

    engine::HopScheduler scheduler(*wet);
    scheduler.prepare(config);
    scheduler.reset();

    const int total = totalOf(blocks);
    Stream out(static_cast<std::size_t>(processed),
               std::vector<float>(static_cast<std::size_t>(total),
                                  std::numeric_limits<float>::quiet_NaN()));

    int position = 0;
    for (const int samples : blocks)
    {
        wet->setBlendTarget(effectiveDial);
        wet->setOutputGainTarget(mix.gainDb);
        wet->setBypassTarget(mix.bypass);
        wet->setNormalisationAmountTarget(mix.normalisationAmount);
        wet->setSilenceFloorTarget(mix.floorDb);

        /* Source pointers in, processed pointers out, exactly as the shell hands over its bus arrays:
           the scheduler is what turns the map into the repeated pointer (broadcast) or the folded mean,
           so a harness that pre-resolved by index would be comparing something the product never runs. */
        std::vector<const float *> aPtrs(static_cast<std::size_t>(channels));
        std::vector<const float *> bPtrs(static_cast<std::size_t>(sidechainChannels));
        std::vector<float *> outPtrs(static_cast<std::size_t>(processed));
        for (int channel = 0; channel < channels; ++channel)
            aPtrs[static_cast<std::size_t>(channel)] =
                a[static_cast<std::size_t>(channel)].data() + position;
        for (int channel = 0; channel < sidechainChannels; ++channel)
            bPtrs[static_cast<std::size_t>(channel)] =
                b[static_cast<std::size_t>(channel)].data() + position;
        for (int channel = 0; channel < processed; ++channel)
            outPtrs[static_cast<std::size_t>(channel)] =
                out[static_cast<std::size_t>(channel)].data() + position;

        scheduler.process(aPtrs.data(),
                          sidechainChannels > 0 ? bPtrs.data() : nullptr, outPtrs.data(),
                          processed, samples);
        position += samples;
    }
    return out;
}

/** The wet stream alone — the grain engine with no law in front of it — which is what the shell renders at
    q = 1, where the dry weight is exactly 0 and the wet weight exactly 1. */
Stream renderPureWet(const Shape &shape, const Stream &a, const Stream &b, int channels,
                     int sidechainChannels, const std::vector<int> &blocks)
{
    static const JuceTransformFactory factory;
    grain::GrainConvolutionEngine wet(factory);

    entangle::ChainConfig chain;
    chain.sampleRate = kSampleRate;
    chain.hop = shape.hop;
    chain.grainLength = EntangleAudioProcessor::clampGrainLength(shape.chosen, shape.hop);
    chain.channels = channels;
    chain.sidechainChannels = sidechainChannels;
    chain.outputChannels = channels;
    chain.maxHostBlock =
        std::max(kMaxBlock, EntangleAudioProcessor::maxHostBlockSamples);

    const engine::SchedulerConfig config = entangle::makeSchedulerConfig(chain);
    const int processed = config.map.channels;

    engine::HopScheduler scheduler(wet);
    scheduler.prepare(config);
    scheduler.reset();

    const int total = totalOf(blocks);
    Stream out(static_cast<std::size_t>(processed),
               std::vector<float>(static_cast<std::size_t>(total), 0.0f));

    int position = 0;
    for (const int samples : blocks)
    {
        std::vector<const float *> aPtrs(static_cast<std::size_t>(channels));
        std::vector<const float *> bPtrs(static_cast<std::size_t>(sidechainChannels));
        std::vector<float *> outPtrs(static_cast<std::size_t>(processed));
        for (int channel = 0; channel < channels; ++channel)
            aPtrs[static_cast<std::size_t>(channel)] =
                a[static_cast<std::size_t>(channel)].data() + position;
        for (int channel = 0; channel < sidechainChannels; ++channel)
            bPtrs[static_cast<std::size_t>(channel)] =
                b[static_cast<std::size_t>(channel)].data() + position;
        for (int channel = 0; channel < processed; ++channel)
            outPtrs[static_cast<std::size_t>(channel)] =
                out[static_cast<std::size_t>(channel)].data() + position;

        scheduler.process(aPtrs.data(),
                          sidechainChannels > 0 ? bPtrs.data() : nullptr, outPtrs.data(),
                          processed, samples);
        position += samples;
    }
    return out;
}

/* The two safety stages re-applied by hand to a raw wet stream, in the chain's order: block the convolved
   samples, fold the law's centre coefficient in, clip last. Duplicated from MixEngine::processHop on purpose,
   so the shipped chain is asserted against something independent of itself. */
Stream shapedBySafetyStages(const Stream &raw, float gainDb, bool blockDc, bool clip)
{
    Stream out = raw;
    dsp::DcBlocker blocker;
    if (blockDc)
        blocker.prepare(kSampleRate, static_cast<int>(out.size()));
    dsp::SoftClipper clipper;
    const float gain = static_cast<float>(std::pow(10.0, static_cast<double>(gainDb) / 20.0));

    for (std::size_t channel = 0; channel < out.size(); ++channel)
    {
        auto &samples = out[channel];
        if (blockDc)
            blocker.processChannel(channel, samples.data(), samples.size());
        if (gain != 1.0f)
            for (auto &sample : samples)
                sample = gain * sample;
        if (clip)
            clipper.processChannel(samples.data(), samples.size());
    }
    return out;
}

}
