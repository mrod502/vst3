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
    if (engine::ChannelMap::resolve(row.chA, row.chB, row.chOut).status
        != engine::ChannelMapStatus::ok)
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
    if (row.mode == 1)
        engine = std::make_unique<grain::GrainConvolutionEngine>(factory);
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
    config.map = engine::ChannelMap::resolve(row.chA, row.chB, row.chOut).map;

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

    for (int channel = 0; channel < row.chA; ++channel)
        aPtrs[static_cast<std::size_t>(channel)] = a[static_cast<std::size_t>(channel)].data();
    for (int channel = 0; channel < row.chB; ++channel)
        bPtrs[static_cast<std::size_t>(channel)] = b[static_cast<std::size_t>(channel)].data();
    for (int channel = 0; channel < row.chOut; ++channel)
        outPtrs[static_cast<std::size_t>(channel)] =
            outs[static_cast<std::size_t>(channel)].data();
    const int workRuns = std::max(1, static_cast<int>(hopSamples.size()));
    for (int k = 0; k < workRuns; ++k)
    {
        const auto start = Clock::now();
        engine->processHop(aPtrs.data(), bPtrs.data(), outPtrs.data(), row.chOut);
        out->workUs.push_back(
            std::chrono::duration<double, std::micro>(Clock::now() - start).count());
    }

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
                " mean=%8.2f p50=%8.2f p99=%8.2f max=%8.2f | idle n=%-4zu mean=%6.2f max=%6.2f\n",
                row.mode, row.rate / 1000.0, row.length, row.hop, row.chA, row.chB, row.chOut,
                row.chOut, row.hostBlock,
                nameOf(row.role), m.hop.n, m.hop.meanUs, m.hop.p50Us, m.hop.p99Us, m.hop.maxUs,
                m.idle.n, m.idle.meanUs, m.idle.maxUs);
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
                && other.row.hostBlock == entry.row.hostBlock && other.row.chA == entry.row.chA
                && other.row.chB == entry.row.chB && other.row.chOut < entry.row.chOut)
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

    for (const int length : {16384, 98304})
        for (const int hop : {128, 512})
            for (const int channels : {1, 2})
                for (const int hostBlock : {64, 512})
                    add(2, 48000.0, length, hop, channels, channels, channels, hostBlock,
                        Role::bound);
    return rows;
}

void printHeader(bool quick, const fft::JuceFft& probe)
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
                quick ? "quick" : "long",
                std::getenv("ENTANGLE_RUN_ALONE") != nullptr ? "yes" : "no");
    std::printf("engine: %s | method: %s | object: %s | symbol: %s\n", identity.name,
                identity.method, identity.soname, identity.symbol);
    std::printf("gains: forward=%.3f inverse=%.3f — cannot name an engine (D-006); the line above"
                " does (D-040)\n",
                probe.forwardGain(), probe.inverseGain());
    std::printf("deadline: max <= 1.00x and p99 <= 0.50x the host block period, over all callbacks;"
                " ratio denominator: the median hop-boundary callback of the same row (D-041)\n\n");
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
    const bool quick = argc < 2 || std::string_view(argv[1]) != "long";
    const int hopCount = quick ? 800 : 3000;
    const JuceFactory factory;
    const fft::JuceFft probe(4096);

    printHeader(quick, probe);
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
