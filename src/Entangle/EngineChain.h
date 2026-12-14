#pragma once

#include <DcBlocker.hpp>
#include <GrainEngine.hpp>
#include <HopScheduler.hpp>
#include <LevelNormalizer.hpp>
#include <LiveIrEngine.hpp>
#include <MixEngine.hpp>
#include <SoftClipper.hpp>

#include <memory>

namespace entangle
{
/** Which engine the builder installs (D-048).

    A second axis, deliberately not folded into `ChainVariant`: the four variants name what stands between the
    engine and a measurement, so a leg that says `RawWet` must not also be silently saying which engine ran.
    The engine is chosen here and nowhere below the shell — nothing in `MixEngine`, the safety stages,
    `ChannelMap`, `LayoutGate` or `HopScheduler` reads a mode.

    `Grain` is 0 because the mode parameter is *appended* to the preset's parameter list: a state written before
    mode existed has nothing to read, so index 0 must be the engine every saved preset already means. */
enum class EngineMode
{
    Grain,  ///< mode 1: the cross-convolution of the A and B grains — what has shipped
    LiveIr  ///< mode 2: A convolved with the rolling sidechain snapshot (D-045)
};

/** Everything the shipped chain needs to be sized, decided off the audio thread. */
struct ChainConfig
{
    double sampleRate = 0.0;
    int hop = 0;
    int grainLength = 0;
    int irLength = 0;                ///< L_ir when `mode` is LiveIr; 0 for the grain engine, which has none
    int channels = 0;          ///< chA, the main input width.
    int sidechainChannels = 0; ///< 0 means the sidechain bus is absent (D-002)
    int outputChannels = 0;    ///< the main output width; equal to chA for every layout the gate takes
    int maxHostBlock = 0;
    EngineMode mode = EngineMode::Grain; ///< which engine `makeChain` installs
};

/** Which of the chains the builder can compose.

    Shipped is what the plugin runs and what every leg that speaks about the product measures. RawWet
    leaves the safety stages out, which is the only way to assert engine physics — the delta anchor's
    shape, gain and arrival — against a stream that has not been reshaped on purpose. M3 item 2
    criterion C1: a leg names the variant it runs on, or the anchor stops pinning the engine's gain
    the day a filter lands in front of it.

    ClipperOnly exists for criterion B6: the DC blocker reshapes the anchor's envelope by design, so
    an arrival index compared across Shipped and RawWet measures the filter. With only the clipper in
    front of the engine, any movement of the arrival index can only be a delay in that stage.

    NoNormalizer is the shipped chain minus the level stage. M3 item 4 criterion C2 compares the delta
    anchor's onset against a render with no correction, and C3 prints the L-spread table with the stage
    beside the same table without it. Both need a named variant for the same reason as RawWet: without
    one, the baseline is whatever the builder happened to install that day. */
enum class ChainVariant
{
    Shipped,
    RawWet,
    ClipperOnly,
    NoNormalizer
};

/** The composition that ships: the M3 mix law over whichever engine `mode` names, with the DC blocker and the
    level normalizer on the convolved stream and the soft clipper on the output (decision C's order, D-016 for
    the stage between them). The mode chooses the engine and nothing else — the law, the safety stages, their
    order and the latency declaration are the same chain either way, which is what lets `D-047` say a switch
    moves no host compensation.

    One builder, two callers — EntangleAudioProcessor and OfflineRender's §5.1 reference render.
    Where the chain is assembled in two places, the harness silently stops comparing what ships and
    the shell-identity and wet-path legs become self-fulfilling. */
inline std::unique_ptr<engine::MixEngine> makeChain(
    const grain::TransformFactory& factory, EngineMode mode, ChainVariant variant)
{
    std::unique_ptr<engine::Engine> wet;
    if (mode == EngineMode::LiveIr)
        wet = std::make_unique<liveir::LiveIrEngine>(factory);
    else
        wet = std::make_unique<grain::GrainConvolutionEngine>(factory);
    if (variant == ChainVariant::RawWet)
        return std::make_unique<engine::MixEngine>(std::move(wet));
    if (variant == ChainVariant::ClipperOnly)
        return std::make_unique<engine::MixEngine>(std::move(wet), nullptr,
                                                   std::make_unique<dsp::SoftClipper>());

    auto chain = std::make_unique<engine::MixEngine>(
        std::move(wet), std::make_unique<dsp::DcBlocker>(),
        std::make_unique<dsp::SoftClipper>());
    if (variant != ChainVariant::NoNormalizer)
        chain->installLevelNormalizer(std::make_unique<dsp::LevelNormalizer>());
    return chain;
}

inline std::unique_ptr<engine::MixEngine> makeShippedChain(
    const grain::TransformFactory& factory)
{
    return makeChain(factory, EngineMode::Grain, ChainVariant::Shipped);
}

/** The ring configuration for one prepare, R included.

    R is the M1 placeholder policy of D-004 — one hop — and this is the only place it is written, so
    the shell and the harness can never be measuring two different latency models. It is the hop for
    whichever engine the mode installs: mode 2's own `W` is `P = H` (`D-047`), so a mode switch
    re-declares the same figure and moves no host compensation and no dry-path delay.

    This is where the M4 map is turned into ring sizes (D-017 as amended by D-018): the map it resolves
    is what the scheduler turns into pointers, and the engine is sized by the processed count rather than
    by either bus width. It consumes the map and does not decide the layout — `engine::gateLayout`
    (LayoutGate.hpp) owns "may this layout exist at all" (D-021), and `configureRings` asks it before
    trusting what comes back here. A `map.channels` of 0 means the rule serves no channel set for these
    widths — prepare nothing and let the host hear silence; the status a host should be given is the
    verdict `gateLayout` returns for the same triple. */
inline engine::SchedulerConfig makeSchedulerConfig(const ChainConfig& chain)
{
    const engine::ResolvedChannelMap resolved =
        engine::ChannelMap::resolve(chain.channels, chain.sidechainChannels, chain.outputChannels);

    engine::EngineConfig engineConfig;
    engineConfig.sampleRate = chain.sampleRate;
    engineConfig.hop = chain.hop;
    engineConfig.maxChannels = resolved.map.channels;
    engineConfig.latencySamples = chain.hop;
    engineConfig.grainLength = chain.grainLength;
    engineConfig.irLength = chain.irLength;
    /* chB == 0 is the one layout where every B slot reads the silent source (D-002); the flag
       tells the engine its B side is zero for the life of this prepare. HopScheduler derives
       the same fact from the side width it validates, so the two cannot disagree. */
    engineConfig.sidechainPresent = chain.sidechainChannels > 0;

    engine::SchedulerConfig schedulerConfig;
    schedulerConfig.engine = engineConfig;
    schedulerConfig.channels = chain.channels;
    schedulerConfig.sidechainChannels = chain.sidechainChannels;
    schedulerConfig.maxHostBlock = chain.maxHostBlock;
    schedulerConfig.map = resolved.map;
    return schedulerConfig;
}

/** The law position that actually runs, from the dial's q in [0, 1] (D-011's pin, D-038's range).

    The one place the dial's domain and the law's meet, so the shift cannot be applied twice. With no
    sidechain bus the pin is q = 0 — p stays -1 — and the dial keeps its value, which is why the editor
    and the layout report show this figure rather than the dial's (src/Entangle/AGENTS.md has the pin's
    preset consequence). */
inline float effectiveBlend(float dialQ, bool sidechainActive) noexcept
{
    return sidechainActive ? dialQ - 1.0f : -1.0f;
}
}
