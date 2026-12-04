#include "IrConditioner.hpp"
#include "SnapshotHistory.hpp"

#include <Convolve.hpp>
#include <Dft.hpp>
#include <Engine.hpp>
#include <Fft.hpp>
#include <GrainEngine.hpp>
#include <LiveIrEngine.hpp>

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <new>
#include <vector>

/* The capture and the rebuild run on the hop thread, so the only honest proof that they do not
   allocate is to count the allocations they make. One program replaces global operator new exactly
   once, which is why these legs are their own binary rather than more cases in LiveIrTests
   (M5 §3 rule 9). The oracle is the transform here: the leg certifies this code, not a platform
   engine's hop path. Item 04's engine legs join this file for the same reason. */
namespace
{
bool armAllocations = false;
long allocationCount = 0;

void* allocate(std::size_t size)
{
    if (armAllocations)
        ++allocationCount;
    void* memory = std::malloc(size != 0 ? size : 1);
    if (memory == nullptr)
        throw std::bad_alloc();
    return memory;
}

struct AllocationWatch
{
    AllocationWatch()
    {
        allocationCount = 0;
        armAllocations = true;
    }
    ~AllocationWatch() { armAllocations = false; }
};

constexpr int kHop = 128;
constexpr int kIrLength = 16384;
constexpr int kPartitions = kIrLength / kHop;
constexpr int kSpread = 4; ///< r at L_ir = 16384 and U = 100 ms (D-049's figure).

std::vector<float> stream(std::size_t count, unsigned seed)
{
    std::vector<float> out(count);
    for (std::size_t q = 0; q < count; ++q)
        out[q] = 0.25f * static_cast<float>(((q * 1103515245U + seed) % 2048U) / 1024.0 - 1.0);
    return out;
}
}

void* operator new(std::size_t size) { return allocate(size); }
void* operator new[](std::size_t size) { return allocate(size); }
void* operator new(std::size_t size, std::align_val_t alignment)
{
    static_cast<void>(alignment);
    return allocate(size);
}
void* operator new[](std::size_t size, std::align_val_t alignment)
{
    static_cast<void>(alignment);
    return allocate(size);
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete[](void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }
void operator delete[](void* memory, std::size_t) noexcept { std::free(memory); }
void operator delete(void* memory, std::align_val_t) noexcept { std::free(memory); }
void operator delete[](void* memory, std::align_val_t) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t, std::align_val_t) noexcept { std::free(memory); }
void operator delete[](void* memory, std::size_t, std::align_val_t) noexcept { std::free(memory); }

TEST_CASE("live ir: the tripwire counts one written allocation and counts none at all",
          "[live-ir][alloc]")
{
    /* F-019's control pair, and the check every zero below reads first: a zero from a dead counter
       is indistinguishable from a zero from a clean hop path. Counts are read inside the armed
       window and compared outside it, because Catch2 allocating for a CHECK while armed would
       otherwise be counted as the thing under test. */
    long withOneAllocation = -1;
    float readBack = 0.0f;
    {
        const AllocationWatch armed;
        auto* samples = new float[64];
        samples[63] = 0.5f;
        readBack = samples[63];
        withOneAllocation = allocationCount;
        delete[] samples;
    }
    INFO("one new float[64] inside an armed window counted " << withOneAllocation);
    CHECK(withOneAllocation == 1);
    ///< The buffer is written and read back so -O3 cannot delete the pair before the shim sees it.
    CHECK(readBack > 0.25f);

    double accumulator = 0.0;
    long withNoAllocation = -1;
    {
        const AllocationWatch armed;
        for (int i = 1; i <= 4096; ++i)
            accumulator += 1.0 / static_cast<double>(i);
        withNoAllocation = allocationCount;
    }
    INFO("4 096 additions inside an armed window counted " << withNoAllocation);
    CHECK(withNoAllocation == 0);
    ///< H(4 096) = 8.895 103 896 966: the loop has to survive the optimiser or the zero proves nothing.
    CHECK(accumulator == Catch::Approx(8.895103896966).margin(1e-9));
}

TEST_CASE("live ir: a capture and a completed spread rebuild allocate nothing", "[live-ir][alloc]")
{
    fft::Dft backend(2 * kHop);
    liveir::IrConditioner conditioner;
    conditioner.prepare(kIrLength, kHop, backend);

    convolve::UniformPartitionedConvolver convolver;
    convolver.prepare(kHop, kPartitions, backend);

    liveir::SnapshotHistory history;
    history.prepare(kIrLength, kHop);

    std::vector<float> capture(static_cast<std::size_t>(kIrLength), 0.0f);
    std::vector<float> taps(static_cast<std::size_t>(kIrLength), 0.0f);
    std::vector<float> hopSamples(static_cast<std::size_t>(kHop), 0.0f);

    double consumed = 0.0;
    long counted = -1;
    int completions = 0;
    {
        const AllocationWatch armed;
        for (int round = 0; round < 32; ++round)
        {
            // One rebuild per round: a capture off the live history, then the whole set forwarded
            // r partitions at a time, which is the shape 05's schedule drives. The completion
            // transition is inside the window, not just the steady part of the pass.
            for (int k = 0; k < kPartitions; ++k)
            {
                for (int i = 0; i < kHop; ++i)
                    hopSamples[static_cast<std::size_t>(i)]
                        = 0.2f * static_cast<float>((k + round) % 11) - 1.0f;
                history.push(hopSamples.data(), kHop);
            }

            bool complete = true;
            for (int first = 0; first < kPartitions; first += kSpread)
            {
                if (first == 0)
                {
                    history.read(capture.data());
                    conditioner.condition(capture.data(), taps.data());
                }
                complete = conditioner.refresh(taps.data(), convolver.kernelSlot(0), first,
                                               kSpread);
                consumed += static_cast<double>(convolver.kernelSlot(0).row(first)[0]);
            }
            if (complete)
                ++completions;

            history.reset();
        }
        counted = allocationCount;
    }
    armAllocations = false;

    INFO(counted << " allocations over 32 captures and spread rebuilds at L_ir=" << kIrLength
         << ", P=" << kHop << ", r=" << kSpread);
    CHECK(counted == 0);
    CHECK(completions == 32);
    ///< The rows are consumed, so the rebuild survives -O3 and the zero is a clean path (F-019).
    CHECK(consumed != 0.0);
    CHECK(std::isfinite(consumed));
}

TEST_CASE("live ir: a hundred transitions and slot flips allocate nothing", "[live-ir][alloc]")
{
    /* C8. Everything 05 adds to the hop thread, inside one armed window: latches, spread forwards,
       the completion transition, superseded restarts and the index flip. A release is the only
       reachable supersede now that r keeps every build inside the window that asked for it, so the
       intervention this loop applies is a freeze and a release across a build — one per build, which
       is also what keeps the restarts and the flips alternating.

       1 024 taps at the file's hop is eight partitions: a four-hop window gives r = 2 and a four-hop
       build, a two-hop fade, and a capture every five hops. The run is long enough that the counts
       below are a rate, not a coincidence. */
    struct OracleFactory final : grain::TransformFactory
    {
        std::unique_ptr<fft::IFft> create(int sizeF) const override
        {
            return std::make_unique<fft::Dft>(sizeF);
        }
    } factory;

    constexpr int kChannels = 1;
    constexpr int kUpdateIrLength = 1024;
    constexpr int kWindowHops = 4;
    constexpr int kFadeHops = 2;
    // Whole-hop millisecond figures, half an ulp clear of the boundary in each direction: the window
    // floors and the fade ceils, so a figure landing exactly on the boundary is a coin toss.
    constexpr double kUpdateMs = 1000.0 * (kWindowHops * kHop + 1) / 48000.0;
    constexpr double kFadeMs = 1000.0 * (kFadeHops * kHop - 1) / 48000.0;
    constexpr int kWarmupHops = kUpdateIrLength / kHop + 4;
    constexpr int kRunHops = 1200;
    constexpr int kInterventionHops = 9; ///< two more than the five-hop period: one per build.

    liveir::LiveIrEngine engine(factory);
    engine::EngineConfig config;
    config.sampleRate = 48000.0;
    config.hop = kHop;
    config.maxChannels = kChannels;
    config.latencySamples = kHop;
    config.irLength = kUpdateIrLength;
    engine.prepare(config);
    engine.setUpdateIntervalMilliseconds(kUpdateMs);
    engine.setFadeMilliseconds(kFadeMs);
    engine.reset();
    CHECK(engine.updateWindowHops() == kWindowHops);
    CHECK(engine.fadeHops() == kFadeHops);
    CHECK(engine.forwardsPerHop() == 2);

    std::vector<std::vector<float>> a;
    std::vector<std::vector<float>> b;
    for (int channel = 0; channel < kChannels; ++channel)
    {
        a.push_back(stream(static_cast<std::size_t>(kWarmupHops + kRunHops) * kHop,
                           71U + static_cast<unsigned>(channel)));
        b.push_back(stream(static_cast<std::size_t>(kWarmupHops + kRunHops) * kHop,
                           83U + static_cast<unsigned>(channel)));
    }
    auto out = a;

    std::vector<const float*> aPointers(static_cast<std::size_t>(kChannels));
    std::vector<const float*> bPointers(static_cast<std::size_t>(kChannels));
    std::vector<float*> outPointers(static_cast<std::size_t>(kChannels));

    const auto runOneHop = [&](int hopIndex) {
        const std::ptrdiff_t offset = static_cast<std::ptrdiff_t>(hopIndex) * kHop;
        for (int channel = 0; channel < kChannels; ++channel)
        {
            aPointers[static_cast<std::size_t>(channel)] =
                a[static_cast<std::size_t>(channel)].data() + offset;
            bPointers[static_cast<std::size_t>(channel)] =
                b[static_cast<std::size_t>(channel)].data() + offset;
            outPointers[static_cast<std::size_t>(channel)] =
                out[static_cast<std::size_t>(channel)].data() + offset;
        }
        engine.processHop(aPointers.data(), bPointers.data(), outPointers.data(), kChannels);
        return std::abs(out[0][static_cast<std::size_t>(offset)]);
    };

    for (int h = 0; h < kWarmupHops; ++h)
        runOneHop(h);

    const std::int64_t transitionsAtStart = engine.transitionCount();
    const std::int64_t supersedesAtStart = engine.supersededBuildCount();
    double consumed = 0.0;
    long counted = -1;
    std::int64_t transitions = 0;
    std::int64_t supersedes = 0;
    {
        const AllocationWatch armed;
        for (int h = 0; h < kRunHops; ++h)
        {
            const int phase = h % kInterventionHops;
            if (phase == 1)
                engine.setFrozen(true);
            else if (phase == 2)
                engine.setFrozen(false);
            consumed += static_cast<double>(runOneHop(kWarmupHops + h));
        }
        transitions = engine.transitionCount() - transitionsAtStart;
        supersedes = engine.supersededBuildCount() - supersedesAtStart;
        counted = allocationCount;
    }
    armAllocations = false;

    INFO(counted << " allocations over " << kRunHops << " hops at L_ir=" << kUpdateIrLength
         << ", P=" << kHop << ": " << transitions << " transitions and " << supersedes
         << " superseded restarts");
    CHECK(counted == 0);
    CHECK(transitions >= 100);
    CHECK(supersedes >= 10);
    ///< The output is consumed, so the hop survives -O3 and the zero is a clean path (F-019).
    CHECK(consumed > 0.0);
    CHECK(std::isfinite(consumed));
}

TEST_CASE("live ir: push and read on the snapshot history allocate nothing across the wrap",
          "[live-ir][alloc]")
{
    liveir::SnapshotHistory history;
    history.prepare(kIrLength, kHop);

    std::vector<float> in = stream(static_cast<std::size_t>(4 * kIrLength), 11U);
    std::vector<float> capture(static_cast<std::size_t>(kIrLength), 0.0f);

    double consumed = 0.0;
    long counted = -1;
    {
        const AllocationWatch armed;
        for (std::size_t q = 0; q < in.size(); q += static_cast<std::size_t>(kHop))
        {
            history.push(in.data() + q, kHop);
            history.read(capture.data());
            consumed += static_cast<double>(capture[0]) + static_cast<double>(capture.back());
        }
        counted = allocationCount;
    }
    armAllocations = false;

    INFO(counted << " allocations over " << in.size() / static_cast<std::size_t>(kHop)
         << " pushes and reads, several ring revolutions");
    CHECK(counted == 0);
    CHECK(consumed != 0.0);
}

TEST_CASE("live ir: the engine's hop loop allocates nothing", "[live-ir][alloc]")
{
    /* 04 C5's hop path: push, one r-partition forward, and one convolved hop per channel, with
       nothing on the way. The warm-up fills the capture: over a cold one the first output samples are
       exactly zero, so a leg that counted and then read non-silence would have measured nothing. The
       transition-heavy sibling below is 05 C8. */
    struct OracleFactory final : grain::TransformFactory
    {
        std::unique_ptr<fft::IFft> create(int sizeF) const override
        {
            return std::make_unique<fft::Dft>(sizeF);
        }
    } factory;

    constexpr int kChannels = 2;
    constexpr int kEngineIrLength = 4096;
    constexpr int kWarmupHops = kEngineIrLength / kHop + 2;
    constexpr int kHops = 32;

    liveir::LiveIrEngine engine(factory);
    engine::EngineConfig config;
    config.sampleRate = 48000.0;
    config.hop = kHop;
    config.maxChannels = kChannels;
    config.latencySamples = kHop;
    config.irLength = kEngineIrLength;
    engine.prepare(config);
    CHECK(engine.footprintBytes() > 0);

    std::vector<std::vector<float>> a;
    std::vector<std::vector<float>> b;
    for (int channel = 0; channel < kChannels; ++channel)
    {
        a.push_back(stream(static_cast<std::size_t>(kWarmupHops + kHops) * kHop,
                           21U + static_cast<unsigned>(channel)));
        b.push_back(stream(static_cast<std::size_t>(kWarmupHops + kHops) * kHop,
                           37U + static_cast<unsigned>(channel)));
    }
    auto out = a;

    std::vector<const float*> aPointers(static_cast<std::size_t>(kChannels));
    std::vector<const float*> bPointers(static_cast<std::size_t>(kChannels));
    std::vector<float*> outPointers(static_cast<std::size_t>(kChannels));

    const auto runOneHop = [&](int hopIndex) {
        const std::ptrdiff_t offset = static_cast<std::ptrdiff_t>(hopIndex) * kHop;
        for (int channel = 0; channel < kChannels; ++channel)
        {
            aPointers[static_cast<std::size_t>(channel)] =
                a[static_cast<std::size_t>(channel)].data() + offset;
            bPointers[static_cast<std::size_t>(channel)] =
                b[static_cast<std::size_t>(channel)].data() + offset;
            outPointers[static_cast<std::size_t>(channel)] =
                out[static_cast<std::size_t>(channel)].data() + offset;
        }
        engine.processHop(aPointers.data(), bPointers.data(), outPointers.data(), kChannels);
        return std::abs(out[0][static_cast<std::size_t>(offset)]);
    };

    for (int h = 0; h < kWarmupHops; ++h)
        runOneHop(h);

    double consumed = 0.0;
    long counted = -1;
    {
        const AllocationWatch armed;
        for (int h = kWarmupHops; h < kWarmupHops + kHops; ++h)
            consumed += static_cast<double>(runOneHop(h));
        counted = allocationCount;
    }
    armAllocations = false;

    INFO(counted << " allocations over " << kHops << " steady-state hops at L_ir="
         << kEngineIrLength << ", P=" << kHop << ", " << kChannels << " channels");
    CHECK(counted == 0);
    ///< The output is consumed, so the hop survives -O3 and the zero is a clean path (F-019).
    CHECK(consumed > 0.0);
    CHECK(std::isfinite(consumed));
    CHECK(engine.silentKernelCount() == 0);
}
