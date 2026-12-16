/** Per-callback cost of both engines against `D-041`'s deadline: which configurations a host could
    actually run, and how far inside its block period each one lands. Prints and exits 0 — it is
    never registered with CTest (tools/AGENTS.md); the budget table it feeds is docs/cpu-budget.md. */

#include "CpuBaselineSweep.hpp"

#include "GrainEngine.hpp"
#include "HopScheduler.hpp"
#include "JuceFft.hpp"

#include <LiveIrEngine.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <random>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>
#endif

namespace
{
class JuceFactory final : public grain::TransformFactory
{
public:
    [[nodiscard]] std::unique_ptr<fft::IFft> create(int sizeF) const override
    {
        return std::make_unique<fft::JuceFft>(sizeF);
    }
};

using Clock = std::chrono::steady_clock;

enum class Role
{
    bound,  ///< `D-041` binds this configuration: the verdict is the item's answer
    ref,    ///< reference only — no host can reach this processed count today (`kMaxMainBusChannels`)
    report  ///< printed for continuity with `D-008` / `F-007`, not bound
};

const char* nameOf(Role role) noexcept
{
    switch (role)
    {
        case Role::bound:
            return "bound";
        case Role::ref:
            return "ref";
        case Role::report:
            return "report";
    }
    return "?";
}

/** One row of the sweep. `length` is `L` in mode 1 and `L_ir` in mode 2; the processed count is
    `chOut`, which is what the Engine is driven with and not either bus width (D-018). */
struct Row
{
    int mode;
    double rate;
    int length;
    int hop;
    int chA;
    int chB;
    int chOut;
    int hostBlock;
    Role role;
};

struct Measured
{
    std::vector<double> workUs;
    cpusweep::Stats hop;
    cpusweep::Stats idle;
    cpusweep::Stats all;
    cpusweep::Stats work;
    double corePercent = 0.0;
    int buildingHops = 0;
    int fadingHops = 0;
    double buildingMeanUs = 0.0;
    double fadingMeanUs = 0.0;
    int forwardsPerHop = 0;
    int windowHops = 0;
    int grainTransformsPerHop = -1;  ///< mode 1: the engine's own count for the last direct hop
};

std::vector<float> makeNoise(std::size_t samples, unsigned seed)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> spread(-0.25f, 0.25f);
    std::vector<float> data(samples);
    for (float& sample : data)
        sample = spread(rng);
    return data;
}

/** Runs @p hopCount hops of one configuration through the real scheduler and times every callback.
    Rows are sized in hops rather than callbacks so a row sees the same number of hop boundaries at
    every host block; `R = H` because `HopScheduler` drains what its pre-fill holds (F-006), which
    moves where the host cuts the stream and not what the hop costs. */
std::unique_ptr<Measured> measure(const Row& row, int hopCount,
                                  const grain::TransformFactory& factory)
{
    const auto resolved = engine::ChannelMap::resolve(row.chA, row.chB, row.chOut);
    if (resolved.status != engine::ChannelMapStatus::ok)
        return nullptr;
    const int warmupHops = std::max(2, static_cast<int>(0.2 * row.rate / row.hop));
    const long callbacks = (static_cast<long>(hopCount) + warmupHops) * row.hop / row.hostBlock + 1;
    const std::size_t total = static_cast<std::size_t>(callbacks + 1)
                              * static_cast<std::size_t>(row.hostBlock);

    auto out = std::make_unique<Measured>();
    std::vector<std::vector<float>> a;
    std::vector<std::vector<float>> b;
    std::vector<std::vector<float>> outs;
    for (int channel = 0; channel < row.chA; ++channel)
        a.push_back(makeNoise(total, 20261210U + static_cast<unsigned>(channel)));
    for (int channel = 0; channel < row.chB; ++channel)
        b.push_back(makeNoise(total, 777000U + static_cast<unsigned>(channel)));
    for (int channel = 0; channel < row.chOut; ++channel)
        outs.emplace_back(total, 0.0f);

    std::vector<const float*> aPtrs(static_cast<std::size_t>(row.chA));
    std::vector<const float*> bPtrs(static_cast<std::size_t>(row.chB));
    std::vector<float*> outPtrs(static_cast<std::size_t>(row.chOut));

    engine::EngineConfig engineConfig;
    engineConfig.sampleRate = row.rate;
    engineConfig.hop = row.hop;
    engineConfig.maxChannels = row.chOut;
    engineConfig.latencySamples = row.hop;
    engineConfig.grainLength = row.mode == 1 ? row.length : 0;
    engineConfig.irLength = row.mode == 2 ? row.length : 0;

    std::unique_ptr<engine::Engine> engine;
    liveir::LiveIrEngine* liveIr = nullptr;
    grain::GrainConvolutionEngine* grain = nullptr;
    if (row.mode == 1)
    {
        auto grainEngine = std::make_unique<grain::GrainConvolutionEngine>(factory);
        grain = grainEngine.get();
        engine = std::move(grainEngine);
    }
    else
    {
        auto mode2 = std::make_unique<liveir::LiveIrEngine>(factory);
        liveIr = mode2.get();
        engine = std::move(mode2);
    }
    engine->prepare(engineConfig);

    engine::SchedulerConfig config;
    config.engine = engineConfig;
    config.channels = row.chA;
    config.sidechainChannels = row.chB;
    config.maxHostBlock = row.hostBlock;
    config.map = resolved.map;

    engine::HopScheduler scheduler(*engine);
    scheduler.prepare(config);

    auto runCallback = [&](long position) {
        for (int channel = 0; channel < row.chA; ++channel)
            aPtrs[static_cast<std::size_t>(channel)] =
                a[static_cast<std::size_t>(channel)].data() + position;
        for (int channel = 0; channel < row.chB; ++channel)
            bPtrs[static_cast<std::size_t>(channel)] =
                b[static_cast<std::size_t>(channel)].data() + position;
        for (int channel = 0; channel < row.chOut; ++channel)
            outPtrs[static_cast<std::size_t>(channel)] =
                outs[static_cast<std::size_t>(channel)].data() + position;
        scheduler.process(aPtrs.data(), bPtrs.data(), outPtrs.data(), row.chOut, row.hostBlock);
    };

    std::vector<double> hopSamples;
    std::vector<double> idleSamples;
    std::vector<double> building;
    std::vector<double> fading;
    hopSamples.reserve(static_cast<std::size_t>(hopCount));
    idleSamples.reserve(static_cast<std::size_t>(callbacks));

    for (long k = 0; k < callbacks; ++k)
    {
        const std::uint64_t hopsBefore = scheduler.hopCount();
        const auto start = Clock::now();
        runCallback(k * row.hostBlock);
        const double us =
            std::chrono::duration<double, std::micro>(Clock::now() - start).count();
        if (hopsBefore == scheduler.hopCount())
        {
            idleSamples.push_back(us);
            continue;
        }
        if (liveIr != nullptr)
        {
            if (liveIr->phase() == liveir::Phase::Building)
                building.push_back(us);
            else if (liveIr->phase() == liveir::Phase::Fading)
                fading.push_back(us);
        }
        hopSamples.push_back(us);
    }

    out->buildingHops = static_cast<int>(building.size());
    out->fadingHops = static_cast<int>(fading.size());
    if (!building.empty())
        out->buildingMeanUs = cpusweep::summarise(building).meanUs;
    if (!fading.empty())
        out->fadingMeanUs = cpusweep::summarise(fading).meanUs;
    if (liveIr != nullptr)
    {
        out->forwardsPerHop = liveIr->forwardsPerHop();
        out->windowHops = liveIr->updateWindowHops();
    }

    /* processHop indexes its pointer arrays by processed slot, the way HopScheduler builds hopA and
       hopB: a shared or consolidated or silent B slot has no entry in the source-width pointer set,
       and handing the engine the source arrays reads past them at (2, 1, 2). */
    std::vector<float> zeros(static_cast<std::size_t>(row.hop), 0.0f);
    std::vector<const float*> workA(static_cast<std::size_t>(row.chOut));
    std::vector<const float*> workB(static_cast<std::size_t>(row.chOut));
    for (int slot = 0; slot < row.chOut; ++slot)
    {
        workA[static_cast<std::size_t>(slot)] = a[static_cast<std::size_t>(resolved.map.a[slot])].data();
        const std::uint16_t source = resolved.map.b[slot];
        const float* slotB = nullptr;
        if (source == engine::kSilentSource)
            slotB = zeros.data();
        else if (source == engine::kConsolidatedSource)
            slotB = b[0].data();
        else
            slotB = b[static_cast<std::size_t>(source)].data();
        workB[static_cast<std::size_t>(slot)] = slotB;
    }
    for (int channel = 0; channel < row.chOut; ++channel)
        outPtrs[static_cast<std::size_t>(channel)] =
            outs[static_cast<std::size_t>(channel)].data();
    const int workRuns = std::max(1, static_cast<int>(hopSamples.size()));
    for (int k = 0; k < workRuns; ++k)
    {
        const auto start = Clock::now();
        engine->processHop(workA.data(), workB.data(), outPtrs.data(), row.chOut);
        // One deferred step per callback, as HopScheduler pays it; without this the staged
        // add silently lands back inside the very number this loop exists to flatten.
        engine->processPending();
        out->workUs.push_back(
            std::chrono::duration<double, std::micro>(Clock::now() - start).count());
    }

    out->grainTransformsPerHop = grain != nullptr ? grain->transformsLastHop() : -1;
    out->hop = cpusweep::summarise(hopSamples);
    out->idle = cpusweep::summarise(idleSamples);
    std::vector<double> every = hopSamples;
    every.insert(every.end(), idleSamples.begin(), idleSamples.end());
    out->all = cpusweep::summarise(every);
    out->work = cpusweep::summarise(out->workUs);
    out->corePercent = out->work.meanUs * 1e-6 * (row.rate / row.hop) * 100.0;
    return out;
}

void printRow(const Row& row, const Measured& m)
{
    const double periodUs = 1e6 * static_cast<double>(row.hostBlock) / row.rate;
    const cpusweep::Deadline deadline = cpusweep::againstDeadline(m.all, periodUs);

    std::printf("m%d %gk L=%6d H=%4d (%d,%d,%d) processed=%d block=%3d %-6s | hop n=%-4zu"
                " mean=%8.2f p50=%8.2f p99=%8.2f max=%8.2f | idle n=%-4zu mean=%6.2f"
                " p50=%6.2f p99=%6.2f max=%6.2f\n",
                row.mode, row.rate / 1000.0, row.length, row.hop, row.chA, row.chB, row.chOut,
                row.chOut, row.hostBlock,
                nameOf(row.role), m.hop.n, m.hop.meanUs, m.hop.p50Us, m.hop.p99Us, m.hop.maxUs,
                m.idle.n, m.idle.meanUs, m.idle.p50Us, m.idle.p99Us, m.idle.maxUs);
    std::printf("    processHop alone: mean=%8.2f p99=%8.2f max=%8.2f us -> %5.2f%% of one core"
                " | period=%8.1f us  p99=%5.1f%% max=%5.1f%%  %s  (hop median %.2f us, ratio to max"
                " %.2fx)\n",
                m.work.meanUs, m.work.p99Us, m.work.maxUs, m.corePercent, deadline.periodUs,
                100.0 * deadline.p99Fraction, 100.0 * deadline.maxFraction,
                row.role == Role::bound ? (deadline.passes() ? "PASS" : "FAIL") : nameOf(row.role),
                m.hop.p50Us, m.hop.maxUs / std::max(1e-9, m.hop.p50Us));
    if (row.mode == 2)
        std::printf("    rebuild: r=%d forwards/hop over %d-hop window | building hops n=%d"
                    " mean=%.2f us | fading hops n=%d mean=%.2f us\n",
                    m.forwardsPerHop, m.windowHops, m.buildingHops, m.buildingMeanUs,
                    m.fadingHops, m.fadingMeanUs);
    if (row.mode == 1)
        std::printf("    transforms executed per processHop: %d\n", m.grainTransformsPerHop);
}

struct SlopeEntry
{
    Row row;
    double workMeanUs;
};

void printSlopes(const std::vector<SlopeEntry>& entries)
{
    std::printf("\nchannel slope (processHop mean; 1.00x is perfectly linear per channel)\n");
    for (const auto& entry : entries)
    {
        const SlopeEntry* base = nullptr;
        for (const auto& other : entries)
        {
            if (other.row.mode == entry.row.mode && other.row.rate == entry.row.rate
                && other.row.length == entry.row.length && other.row.hop == entry.row.hop
                && other.row.hostBlock == entry.row.hostBlock && other.row.chOut < entry.row.chOut
                && entry.row.chA == entry.row.chOut && other.row.chA == other.row.chOut)
                base = base == nullptr || other.row.chOut > base->row.chOut ? &other : base;
        }
        if (base == nullptr)
            continue;
        std::printf("  m%d %gk L=%6d H=%4d block=%3d : %d->%d channels %.2fx  (%.2f -> %.2f us)%s\n",
                    entry.row.mode, entry.row.rate / 1000.0, entry.row.length, entry.row.hop,
                    entry.row.hostBlock,
                    base->row.chOut, entry.row.chOut,
                    entry.workMeanUs / std::max(1e-9, base->workMeanUs), base->workMeanUs,
                    entry.workMeanUs, entry.row.chOut > 2 ? "  [reference only]" : "");
    }
}

std::vector<Row> sweepRows(bool quick)
{
    std::vector<Row> rows;
    auto add = [&](int mode, double rate, int length, int hop, int chA, int chB, int chOut,
                   int hostBlock, Role role) {
        rows.push_back(Row {mode, rate, length, hop, chA, chB, chOut, hostBlock, role});
    };

    /* Mode 1 at 48 kHz. The three rows D-008 and F-007 were measured on stay in the quick arm so
       the new figures line up with the old ones; the corners are what D-041 binds. */
    const std::vector<std::pair<int, int>> shapes =
        quick ? std::vector<std::pair<int, int>> {{512, 128},  {1024, 256}, {2048, 512},
                                                  {1024, 512}, {8192, 128}, {16384, 128},
                                                  {65536, 512}}
              : std::vector<std::pair<int, int>> {
                    {1024, 128}, {2048, 128}, {4096, 128}, {8192, 128}, {16384, 128},
                    {1024, 512}, {2048, 512}, {4096, 512}, {8192, 512}, {65536, 512}};
    for (const auto& [length, hop] : shapes)
        for (const int channels : {1, 2})
            for (const int hostBlock : {32, 64, 512})
            {
                const bool corner = (length == 1024 && hop == 512) || (length == 8192 && hop == 128)
                                    || (length == 16384 && hop == 128)
                                    || (length == 65536 && hop == 512);
                const bool topOfTheSet = length == 65536;
                const Role role =
                    corner && (hostBlock == 512 || (hostBlock == 64 && !topOfTheSet))
                        ? Role::bound
                        : Role::report;
                add(1, 48000.0, length, hop, channels, channels, channels, hostBlock, role);
            }

    /* 96 kHz tightens the deadline from both ends: twice the hops per second and half the period. */
    for (const auto& [length, hop] : std::vector<std::pair<int, int>> {{16384, 128}, {65536, 512}})
        for (const int channels : {1, 2})
            for (const int hostBlock : {64, 512})
                add(1, 96000.0, length, hop, channels, channels, channels, hostBlock,
                    hostBlock == 512 || length != 65536 ? Role::bound : Role::report);

    /* Processed counts above 2 are unreachable through the shell (kMaxMainBusChannels, D-018): they
       are D-021 B's curve, not a budget row. */
    for (const auto& [length, hop] : std::vector<std::pair<int, int>> {{8192, 128}, {32768, 512}})
        for (const int channels : {4, 8})
            for (const int hostBlock : {64, 512})
                add(1, 48000.0, length, hop, channels, channels, channels, hostBlock, Role::ref);

    /* The axis arm: same total bus width, different processed count, so the rows must differ. */
    add(1, 48000.0, 8192, 128, 1, 8, 1, 64, Role::ref);
    add(1, 48000.0, 8192, 128, 2, 1, 2, 64, Role::ref);
    /* M7 04 arm (B): the sidechain absent by layout — the shape whose hops can skip their work. */
    add(1, 48000.0, 8192, 128, 2, 0, 2, 64, Role::ref);

    for (const int length : {16384, 98304})
        for (const int hop : {128, 512})
            for (const int channels : {1, 2})
                for (const int hostBlock : {64, 512})
                    add(2, 48000.0, length, hop, channels, channels, channels, hostBlock,
                        Role::bound);
    return rows;
}

void printHeader(const char* arm, const fft::JuceFft& probe)
{
    const auto identity = probe.engineIdentity();
    const char* arch =
#if defined(__aarch64__)
        "aarch64";
#elif defined(__x86_64__)
        "x86-64";
#else
        "unknown arch"
#endif
        ;
    const char* system =
#if defined(__linux__)
        "Linux"
#elif defined(__APPLE__)
        "macOS"
#else
        "unknown system"
#endif
        ;
#if defined(__unix__) || defined(__APPLE__)
    const long cores = sysconf(_SC_NPROCESSORS_ONLN);
#else
    const long cores = 0;
#endif
    std::printf("host: %s %s, %ld logical cores | build: %s | arm: %s | ran alone: %s\n", arch,
                system, cores,
#if defined(NDEBUG)
                "NDEBUG set (Release flags)",
#else
                "NDEBUG unset (asserts live)",
#endif
                arm,
                std::getenv("ENTANGLE_RUN_ALONE") != nullptr ? "yes" : "no");
    std::printf("engine: %s | method: %s | object: %s | symbol: %s\n", identity.name,
                identity.method, identity.soname, identity.symbol);
    std::printf("gains: forward=%.3f inverse=%.3f — cannot name an engine (D-006); the line above"
                " does (D-040)\n",
                probe.forwardGain(), probe.inverseGain());
    std::printf("deadline: max <= 1.00x and p99 <= 0.50x the host block period, over all callbacks;"
                " ratio denominator: the median hop-boundary callback of the same row (D-041)\n\n");
}

#if defined(ENTANGLE_GRAIN_STAGE_TIMERS)
/** The M7 01 stage split: per-hop cost of each stage group against the directly measured hop, at
    the shipped default and the two corners D-008 admits. Driven straight through processHop on
    stereo noise, the same seam the sweep's "processHop alone" rows use. */
void stageTable(const grain::TransformFactory& factory)
{
    struct StageConfig
    {
        int length;
        int hop;
        const char* what;
    };
    const StageConfig configs[] = {
        {8192, 128, "shipped default"},
        {1024, 512, "short corner (D-008)"},
        {65536, 512, "top corner (D-008)"}};
    const int hopCount = 200;

    std::printf("stage split: stereo (2,2,2), %d processHop calls per config, instrumented build\n",
                hopCount);
    std::printf("denormals: no FTZ in this console — the plugin's ScopedNoDenormals lives in the\n"
                "           shell's processBlock; the ±0.25 noise inputs make no denormal cost here.\n\n");
    for (const StageConfig& config : configs)
    {
        engine::EngineConfig engineConfig;
        engineConfig.sampleRate = 48000.0;
        engineConfig.hop = config.hop;
        engineConfig.maxChannels = 2;
        engineConfig.latencySamples = config.hop;
        engineConfig.grainLength = config.length;
        grain::GrainConvolutionEngine engine(factory);
        engine.prepare(engineConfig);

        std::vector<float> inA = makeNoise(static_cast<std::size_t>(config.hop), 4242U);
        std::vector<float> inB = makeNoise(static_cast<std::size_t>(config.hop), 909U);
        std::vector<float> out0(static_cast<std::size_t>(config.hop), 0.0f);
        std::vector<float> out1(static_cast<std::size_t>(config.hop), 0.0f);
        std::vector<const float*> in {inA.data(), inB.data()};
        std::vector<const float*> b {inB.data(), inA.data()};
        std::vector<float*> out {out0.data(), out1.data()};

        double hopUs = 0.0;
        for (int k = 0; k < hopCount; ++k)
        {
            const auto start = Clock::now();
            engine.processHop(in.data(), b.data(), out.data(), 2);
            // The drain is inter-callback work in the shipped shape; step it here so the
            // "drain" row measures the staged add instead of staying at zero.
            engine.processPending();
            hopUs += std::chrono::duration<double, std::micro>(Clock::now() - start).count();
        }
        const auto counters = engine.stageCounters();
        const double divisor = static_cast<double>(counters.hopCalls);
        hopUs /= divisor;
        const double stages[7] = {counters.pushNs,  counters.extractNs, counters.forwardNs,
                                  counters.multiplyNs, counters.inverseNs, counters.olaNs,
                                  counters.drainNs};
        const char* names[7] = {"push (2 x hop)", "extract (2, no pad)", "forwards (2)",
                                "multiply", "inverse", "emit+stage (2)", "drain (staged add)"};
        double sum = 0.0;
        std::printf("%s: L=%d H=%d F=%d\n", config.what, config.length, config.hop,
                    engine.transformSize());
        for (int s = 0; s < 7; ++s)
        {
            const double us = stages[s] / divisor * 1e-3;
            sum += us;
            std::printf("    %-18s %9.2f us/hop  %5.1f%%\n", names[s], us, 100.0 * us / hopUs);
        }
        const double delta = (sum - hopUs) / hopUs * 100.0;
        std::printf("    %-18s %9.2f us/hop\n", "sum", sum);
        std::printf("    %-18s %9.2f us/hop  sum-minus-direct %+0.1f%%  %s the 10%% bound\n\n",
                    "processHop", hopUs, delta, std::abs(delta) <= 10.0 ? "within" : "OUTSIDE");
    }
}
#else
void stageTable(const grain::TransformFactory&)
{
    std::printf("stage timers compiled OFF: reconfigure with -DENTANGLE_GRAIN_STAGE_TIMERS=ON,\n"
                "rebuild CpuBaseline, and rerun `CpuBaseline stages` for the M7 01 split.\n");
}
#endif

/** The M7 04 discriminator table: hops of the shipped default against the B-side geometries,
    batched and interleaved so no geometry wins on cache warmth alone and the medians of the
    per-batch means — not any single pass — are the figures the item quotes (F-045's lesson). */
void spectraArm(const grain::TransformFactory& factory)
{
    constexpr int length = 8192;
    constexpr int hop = 128;
    constexpr int channels = 2;
    constexpr int batches = 7;
    constexpr int hopsPerBatch = 200;

    const std::vector<float> a0 = makeNoise(static_cast<std::size_t>(hop), 5150U);
    const std::vector<float> a1 = makeNoise(static_cast<std::size_t>(hop), 5151U);
    const std::vector<float> b0 = makeNoise(static_cast<std::size_t>(hop), 9090U);
    const std::vector<float> b1 = makeNoise(static_cast<std::size_t>(hop), 9091U);
    std::vector<float> out0(static_cast<std::size_t>(hop), 0.0f);
    std::vector<float> out1(static_cast<std::size_t>(hop), 0.0f);
    const std::vector<const float*> a{a0.data(), a1.data()};
    const std::vector<const float*> bShared{b0.data(), b0.data()};
    const std::vector<const float*> bDistinct{b0.data(), b1.data()};
    std::vector<float*> out{out0.data(), out1.data()};

    auto makeEngine = [&](bool sidechainPresent) {
        auto engine = std::make_unique<grain::GrainConvolutionEngine>(factory);
        engine::EngineConfig config;
        config.sampleRate = 48000.0;
        config.hop = hop;
        config.maxChannels = channels;
        config.latencySamples = hop;
        config.grainLength = length;
        config.sidechainPresent = sidechainPresent;
        engine->prepare(config);
        return engine;
    };
    auto shared = makeEngine(true);
    auto distinct = makeEngine(true);
    /* The silent geometry is the prepare-time chB == 0 state the scheduler derives; its b
       pointers carry zeros, as the scheduler's silence buffer does. */
    std::vector<float> zeros(static_cast<std::size_t>(hop), 0.0f);
    const std::vector<const float*> bSilent{zeros.data(), zeros.data()};
    auto silent = makeEngine(false);

    auto drive = [&](grain::GrainConvolutionEngine& engine, const std::vector<const float*>& b) {
        for (int k = 0; k < hopsPerBatch; ++k)
            engine.processHop(a.data(), b.data(), out.data(), channels);
    };
    auto timed = [&](grain::GrainConvolutionEngine& engine, const std::vector<const float*>& b) {
        const auto start = Clock::now();
        drive(engine, b);
        return std::chrono::duration<double, std::micro>(Clock::now() - start).count()
               / hopsPerBatch;
    };

    drive(*shared, bShared);  // warm every engine into the full-ring steady state
    drive(*distinct, bDistinct);
    drive(*silent, bSilent);

    std::printf("spectra arm: (2,b,2) L=%d H=%d F=%d, %d batches x %d hops, interleaved\n",
                length, hop, shared->transformSize(), batches, hopsPerBatch);
    std::vector<double> sharedMed;
    std::vector<double> distinctMed;
    std::vector<double> silentMed;
    for (int batch = 0; batch < batches; ++batch)
    {
        sharedMed.push_back(timed(*shared, bShared));
        distinctMed.push_back(timed(*distinct, bDistinct));
        silentMed.push_back(timed(*silent, bSilent));
        std::printf("  batch %d: shared %8.1f  distinct %8.1f  silent %7.1f us/hop\n", batch,
                    sharedMed.back(), distinctMed.back(), silentMed.back());
    }
    const auto median = [](std::vector<double> v) {
        std::sort(v.begin(), v.end());
        return v[v.size() / 2];
    };
    std::printf("median: shared %8.1f  distinct %8.1f  silent %7.1f us/hop\n",
                median(sharedMed), median(distinctMed), median(silentMed));
    std::printf("transforms/hop: shared %d  distinct %d  silent %d\n",
                shared->transformsLastHop(), distinct->transformsLastHop(),
                silent->transformsLastHop());
}

void axisCheck(const std::vector<SlopeEntry>& entries)
{
    const SlopeEntry* consolidated = nullptr;
    const SlopeEntry* stereo = nullptr;
    for (const auto& entry : entries)
    {
        if (entry.row.chA == 1 && entry.row.chB == 8)
            consolidated = &entry;
        if (entry.row.chA == 2 && entry.row.chB == 1)
            stereo = &entry;
    }
    if (consolidated == nullptr || stereo == nullptr)
        return;
    const double ratio = stereo->workMeanUs / std::max(1e-9, consolidated->workMeanUs);
    std::printf("\naxis arm (1,8,1)->1 against (2,1,2)->2: %.2fx — %s\n", ratio,
                ratio > 1.1 ? "the sweep indexes the processed count"
                            : "EQUAL ROWS: the sweep is indexing the wrong quantity");
}
}

int main(int argc, char** argv)
{
    const std::string_view arg = argc < 2 ? "quick" : std::string_view(argv[1]);
    const JuceFactory factory;
    const fft::JuceFft probe(4096);

    if (arg == "row" && argc >= 3)
    {
        const auto rows = sweepRows(true);
        const int index = std::atoi(argv[2]);
        if (index < 0 || static_cast<std::size_t>(index) >= rows.size())
        {
            std::printf("row %d outside 0..%zu\n", index, rows.size() - 1);
            return 2;
        }
        const Row& row = rows[static_cast<std::size_t>(index)];
        std::printf("row %d: m%d %gk L=%d H=%d (%d,%d,%d) block=%d\n", index, row.mode, row.rate,
                    row.length, row.hop, row.chA, row.chB, row.chOut, row.hostBlock);
        const auto resolved = engine::ChannelMap::resolve(row.chA, row.chB, row.chOut);
        std::printf("resolve: status=%d channels=%d a0=%u b0=%u\n", static_cast<int>(resolved.status),
                    resolved.map.channels, resolved.map.a[0], resolved.map.b[0]);
        const std::unique_ptr<Measured> measured = measure(row, 60, factory);
        if (measured == nullptr)
        {
            std::printf("REFUSED by the channel rule\n");
            return 2;
        }
        printRow(row, *measured);
        return 0;
    }

    if (arg == "stages")
    {
        printHeader("stages", probe);
        stageTable(factory);
        return 0;
    }

    if (arg == "spectra")
    {
        printHeader("spectra", probe);
        spectraArm(factory);
        return 0;
    }

    const bool quick = arg != "long";
    const int hopCount = quick ? 800 : 3000;
    printHeader(quick ? "quick" : "long", probe);
    std::printf("%d hops per row\n\n", hopCount);

    std::vector<SlopeEntry> entries;
    for (const auto& row : sweepRows(quick))
    {
        const std::unique_ptr<Measured> measured = measure(row, hopCount, factory);
        if (measured == nullptr)
        {
            std::printf("m%d L=%d H=%d (%d,%d,%d) block=%d : REFUSED by the channel rule\n", row.mode,
                        row.length, row.hop, row.chA, row.chB, row.chOut, row.hostBlock);
            continue;
        }
        printRow(row, *measured);
        entries.push_back(SlopeEntry {row, measured->work.meanUs});
    }

    printSlopes(entries);
    axisCheck(entries);
    return 0;
}
