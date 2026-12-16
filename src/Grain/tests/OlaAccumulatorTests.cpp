#include "AllocationWatch.hpp"

#include <OlaAccumulator.hpp>

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <random>
#include <vector>

namespace
{
constexpr float kPoison = std::numeric_limits<float>::quiet_NaN();

int nextPow2(int v)
{
    int p = 1;
    while (p < v)
        p <<= 1;
    return p;
}

/** The accumulator's own arithmetic, written out with no ring: grain k (1-based) lands at
    absolute output position k*H, so out[q] = sum_k scale · y_k[q − k·H].

    Contributions are summed in hop order from 0.0f, the same sequence the ring produces, so the
    comparison below is bit-exact rather than tolerant. */
std::vector<float> naiveOverlapAdd(const std::vector<std::vector<float>>& grains, int hop,
                                   int length, int streamLength, float scale)
{
    const int live = 2 * length - 1;
    std::vector<float> out(static_cast<std::size_t>(streamLength), 0.0f);
    for (std::size_t k = 0; k < grains.size(); ++k)
    {
        const std::int64_t base = static_cast<std::int64_t>(k + 1) * hop;
        const float* y = grains[k].data();
        for (int j = 0; j < live; ++j)
        {
            const std::int64_t q = base + j;
            if (q >= streamLength)
                break;
            out[static_cast<std::size_t>(q)] += scale * y[static_cast<std::size_t>(j)];
        }
    }
    return out;
}

std::vector<float> noiseLength(int count, unsigned seed)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> spread(-1.0f, 1.0f);
    std::vector<float> out(static_cast<std::size_t>(count));
    for (float& sample : out)
        sample = spread(rng);
    return out;
}

std::vector<float> poisonedGrain(int length, unsigned seed)
{
    const int sizeF = nextPow2(2 * length - 1);
    auto y = noiseLength(sizeF, seed);
    ///< Only y[0, 2L-1) is valid; the backend leaves junk past the linear convolution length.
    std::fill_n(y.begin() + (2 * length - 1), sizeF - (2 * length - 1), kPoison);
    return y;
}

/** How the driver drains between hops. Every pattern must emit the identical stream: that is the
    accumulator's half of c1 — the slicing of the add never reaches the samples. */
enum class Drain
{
    FlushBeforeEmit, ///< one step per hop: applyPending over the whole grain, like processHop does
    Slivered         ///< partial applyPending(7) steps between hops, the flush backstops the rest
};

std::vector<float> driveStream(const std::vector<std::vector<float>>& grains, int length, int hop,
                               float scale, Drain drain)
{
    const int sizeF = nextPow2(2 * length - 1);
    grain::OlaAccumulator ola;
    ola.prepare(length, hop, sizeF);

    std::vector<float> emitted;
    std::vector<float> block(static_cast<std::size_t>(hop), kPoison);
    for (std::size_t k = 0; k < grains.size(); ++k)
    {
        switch (drain)
        {
            case Drain::FlushBeforeEmit:
                ola.flushPending();
                break;
            case Drain::Slivered:
                while (ola.hasPending())
                    ola.applyPending(7);
                break;
        }
        std::fill(block.begin(), block.end(), kPoison);
        ola.emitAndStage(grains[k].data(), scale, block.data());
        emitted.insert(emitted.end(), block.begin(), block.end());
    }
    ola.flushPending();
    return emitted;
}

std::vector<std::vector<float>> grainSet(int length, int hopCount, unsigned seed)
{
    std::vector<std::vector<float>> grains;
    const int sizeF = nextPow2(2 * length - 1);
    for (int k = 0; k < hopCount; ++k)
    {
        if (k % 3 == 0)
        {
            ///< all-ones over the valid span, junk after it
            std::vector<float> y(static_cast<std::size_t>(sizeF), kPoison);
            std::fill_n(y.begin(), 2 * length - 1, 1.0f);
            grains.push_back(std::move(y));
        }
        else if (k % 3 == 1)
        {
            std::vector<float> y(static_cast<std::size_t>(sizeF), kPoison);
            std::fill_n(y.begin(), 2 * length - 1, 0.0f);
            y[0] = 1.0f;
            y[length] = -0.5f;
            grains.push_back(std::move(y));
        }
        else
        {
            grains.push_back(poisonedGrain(length, seed + static_cast<unsigned>(k)));
        }
    }
    return grains;
}
}

TEST_CASE("OlaAccumulator emits exactly a naive overlap-add, impulse and all-ones grains",
          "[ola]")
{
    struct Case
    {
        int length;
        int hop;
    };

    for (const Case c : {Case{64, 32}, Case{64, 16}, Case{64, 8}, Case{64, 64},
                         Case{256, 128}, Case{256, 64}, Case{256, 32}, Case{255, 85}})
        for (const int hopCount : {1, 3, 17, 200})
    {
        const float scale = 0.125f;
        const auto grains = grainSet(c.length, hopCount, 20261027U);

        std::vector<std::vector<float>> emittedByDrain;
        emittedByDrain.push_back(driveStream(grains, c.length, c.hop, scale,
                                             Drain::FlushBeforeEmit));
        emittedByDrain.push_back(
            driveStream(grains, c.length, c.hop, scale, Drain::Slivered));

        const auto ref = naiveOverlapAdd(grains, c.hop, c.length,
                                         static_cast<int>(emittedByDrain[0].size()), scale);
        for (const auto& emitted : emittedByDrain)
        {
            REQUIRE(emitted.size() == ref.size());
            INFO("L=" << c.length << " H=" << c.hop << " hops=" << hopCount);
            for (std::size_t q = 0; q < emitted.size(); ++q)
            {
                INFO("q=" << q << " got=" << emitted[q] << " want=" << ref[q]);
                CHECK(emitted[q] == ref[q]);
            }
        }
    }
}

TEST_CASE("OlaAccumulator first output hop is the startup prefix and nothing before it leaks",
          "[ola]")
{
    const int length = 64;
    const int hop = 16;
    grain::OlaAccumulator ola;
    ola.prepare(length, hop, nextPow2(2 * length - 1));

    std::vector<float> y(static_cast<std::size_t>(nextPow2(2 * length - 1)), kPoison);
    std::fill_n(y.begin(), 2 * length - 1, 0.0f);
    y[0] = 2.0f;

    std::vector<float> block(static_cast<std::size_t>(hop), kPoison);
    ola.emitAndStage(y.data(), 1.0f, block.data());
    for (float sample : block)
        CHECK(sample == 0.0f);

    ola.flushPending();

    ///< the grain lands at absolute position H, which is exactly the next block.
    ola.emitAndStage(y.data(), 1.0f, block.data());
    CHECK(block[0] == 2.0f);
    for (int i = 1; i < hop; ++i)
        CHECK(block[static_cast<std::size_t>(i)] == 0.0f);
}

TEST_CASE("OlaAccumulator goes exactly silent ceil((2L-1)/H) hops after one loud grain",
          "[ola]")
{
    struct Case
    {
        int length;
        int hop;
    };

    for (const Case c : {Case{64, 32}, Case{64, 16}, Case{64, 8}, Case{64, 64},
                         Case{256, 64}, Case{255, 85}})
    {
        const int sizeF = nextPow2(2 * c.length - 1);
        grain::OlaAccumulator ola;
        ola.prepare(c.length, c.hop, sizeF);

        std::vector<float> loud(static_cast<std::size_t>(sizeF), kPoison);
        std::fill_n(loud.begin(), 2 * c.length - 1, 3.0f);
        std::vector<float> quiet(static_cast<std::size_t>(sizeF), kPoison);
        std::fill_n(quiet.begin(), 2 * c.length - 1, 0.0f);

        std::vector<float> block(static_cast<std::size_t>(c.hop), kPoison);
        std::vector<bool> blockHasEnergy;

        const int tailHops = (2 * c.length - 1) / c.hop + 4;
        for (int k = 0; k <= tailHops; ++k)
        {
            ola.flushPending();
            ola.emitAndStage(k == 0 ? loud.data() : quiet.data(), 1.0f, block.data());
            bool any = false;
            for (float sample : block)
            {
                CHECK(sample == sample); ///< NaN poison never reaches the output
                any |= (sample != 0.0f);
            }
            blockHasEnergy.push_back(any);
        }
        ola.flushPending();

        ///< Call 1 emits the silent startup prefix; energy then spans ceil((2L-1)/H) calls.
        const int firstAllZeroCall = 1 + (2 * c.length - 1 + c.hop - 1) / c.hop;
        INFO("L=" << c.length << " H=" << c.hop << " firstAllZeroCall=" << firstAllZeroCall);
        for (std::size_t call = static_cast<std::size_t>(firstAllZeroCall);
             call < blockHasEnergy.size(); ++call)
            CHECK_FALSE(blockHasEnergy[call]);

        ///< ...and the boundary is tight: the call just before it still carries energy.
        CHECK(blockHasEnergy[static_cast<std::size_t>(firstAllZeroCall) - 1]);
    }
}

TEST_CASE("OlaAccumulator output is linear in scale and the scale is applied exactly once",
          "[ola]")
{
    const int length = 128;
    const int hop = 32;
    const int sizeF = nextPow2(2 * length - 1);

    auto runWith = [&](float scale) {
        grain::OlaAccumulator ola;
        ola.prepare(length, hop, sizeF);
        const auto grainY = poisonedGrain(length, 4242U);
        std::vector<float> out;
        std::vector<float> block(static_cast<std::size_t>(hop), kPoison);
        for (int k = 0; k < 24; ++k)
        {
            ola.flushPending();
            ola.emitAndStage(grainY.data(), scale, block.data());
            out.insert(out.end(), block.begin(), block.end());
        }
        ola.flushPending();
        return out;
    };

    const auto unit = runWith(1.0f);
    const auto half = runWith(0.5f);
    const auto zero = runWith(0.0f);

    REQUIRE(unit.size() == half.size());
    for (std::size_t q = 0; q < unit.size(); ++q)
    {
        INFO("q=" << q);
        CHECK(zero[q] == 0.0f);
        ///< scale 0.5 is a power of two, so halving is exact: a double-applied scale is 0.25.
        CHECK(half[q] == unit[q] * 0.5f);
    }
}

TEST_CASE("OlaAccumulator reset gives bit-identical output to a fresh instance, pending or not",
          "[ola]")
{
    const int length = 64;
    const int hop = 16;
    const int sizeF = nextPow2(2 * length - 1);
    const auto grains = grainSet(length, 30, 991U);

    auto run = [&](bool reuse, bool resetWithPending) {
        grain::OlaAccumulator ola;
        ola.prepare(length, hop, sizeF);
        if (reuse)
        {
            std::vector<float> warm(static_cast<std::size_t>(hop), kPoison);
            for (int k = 0; k < 13; ++k)
            {
                ola.flushPending();
                ola.emitAndStage(grains[static_cast<std::size_t>(k)].data(), 0.75f, warm.data());
            }
            if (!resetWithPending)
                ola.flushPending();
            else
                ola.applyPending(3); ///< leave staged work for reset() to swallow
            const auto leftover = ola.pendingElements();
            ola.reset();
            CHECK(ola.pendingElements() == 0);
            CHECK(ola.elementsStaged() == ola.elementsApplied() + ola.elementsDiscarded());
            CHECK(ola.elementsDiscarded() >= leftover);
        }
        std::vector<float> out;
        std::vector<float> block(static_cast<std::size_t>(hop), kPoison);
        for (int k = 0; k < 30; ++k)
        {
            ola.flushPending();
            ola.emitAndStage(grains[static_cast<std::size_t>(k)].data(), 0.75f, block.data());
            out.insert(out.end(), block.begin(), block.end());
        }
        ola.flushPending();
        return out;
    };

    const auto fresh = run(false, false);
    const auto reused = run(true, false);
    const auto reusedMidDeferral = run(true, true);
    REQUIRE(fresh.size() == reused.size());
    for (std::size_t q = 0; q < fresh.size(); ++q)
    {
        INFO("q=" << q);
        CHECK(reused[q] == fresh[q]);
        CHECK(reusedMidDeferral[q] == fresh[q]);
    }
}

TEST_CASE("OlaAccumulator emits H samples per call and advances the head by exactly H",
          "[ola]")
{
    const int length = 512;
    const int hop = 64;
    grain::OlaAccumulator ola;
    ola.prepare(length, hop, nextPow2(2 * length - 1));

    std::vector<float> y(static_cast<std::size_t>(nextPow2(2 * length - 1)), kPoison);
    std::fill_n(y.begin(), 2 * length - 1, 0.25f);
    std::vector<float> block(static_cast<std::size_t>(hop), kPoison);

    for (int k = 1; k <= 300; ++k) ///< far more than one ring revolution at F = 1024
    {
        ola.flushPending();
        std::fill(block.begin(), block.end(), kPoison);
        ola.emitAndStage(y.data(), 1.0f, block.data());
        INFO("call=" << k);
        for (float sample : block)
            CHECK(sample == sample);
        CHECK(ola.head() == static_cast<std::int64_t>(k) * hop);
    }
}

TEST_CASE("OlaAccumulator deferral counters balance at every point in a mixed pattern", "[ola]")
{
    const int length = 128;
    const int hop = 32;
    grain::OlaAccumulator ola;
    ola.prepare(length, hop, nextPow2(2 * length - 1));
    const auto grains = grainSet(length, 40, 51423U);

    std::mt19937 rng(20261215U);
    std::uniform_int_distribution<int> bite(1, 40);
    std::vector<float> block(static_cast<std::size_t>(hop), 0.0f);

    for (std::size_t k = 0; k < grains.size(); ++k)
    {
        ola.flushPending();
        ola.emitAndStage(grains[k].data(), 0.25f, block.data());
        CHECK(ola.pendingElements() == 2 * length - 1);
        CHECK(ola.elementsStaged() == ola.elementsApplied() + ola.pendingElements());
        while (ola.hasPending())
            ola.applyPending(bite(rng));
        CHECK(ola.pendingElements() == 0);
        CHECK(ola.elementsStaged() == ola.elementsApplied());
    }
}

TEST_CASE("OlaAccumulator's flush is observable: reading without it misses the staged add",
          "[ola]")
{
    const int length = 64;
    const int hop = 16;
    const int sizeF = nextPow2(2 * length - 1);
    const auto grain = poisonedGrain(length, 80808U);

    grain::OlaAccumulator drained;
    grain::OlaAccumulator stale;
    drained.prepare(length, hop, sizeF);
    stale.prepare(length, hop, sizeF);

    std::vector<float> block(static_cast<std::size_t>(hop), 0.0f);

    ///< Both hop 1: emit the startup prefix and stage the grain.
    drained.emitAndStage(grain.data(), 1.0f, block.data());
    stale.emitAndStage(grain.data(), 1.0f, block.data());

    ///< Hop 2 with the flush: the staged grain is in the ring. Without it: it is not.
    drained.flushPending();
    std::vector<float> drainedOut(static_cast<std::size_t>(hop), 0.0f);
    std::vector<float> staleOut(static_cast<std::size_t>(hop), 0.0f);
    drained.emitOnly(drainedOut.data());
    stale.emitOnly(staleOut.data());

    bool differs = false;
    for (int i = 0; i < hop; ++i)
        differs |= drainedOut[static_cast<std::size_t>(i)] != staleOut[static_cast<std::size_t>(i)];
    CHECK(differs); ///< §5(a)'s witness: move the flush and a red leg exists.

    CHECK(drainedOut[0] == grain[0]); ///< the staged y[0] lands exactly where the emit reads it
}

TEST_CASE("OlaAccumulator allocates nothing after prepare", "[ola]")
{
    const int length = 2048;
    const int hop = 512;
    grain::OlaAccumulator ola;
    ola.prepare(length, hop, nextPow2(2 * length - 1));

    std::vector<float> y(static_cast<std::size_t>(nextPow2(2 * length - 1)), 0.5f);
    std::vector<float> block(static_cast<std::size_t>(hop), 0.0f);

    for (int warmUp = 0; warmUp < 4; ++warmUp)
    {
        ola.flushPending();
        ola.emitAndStage(y.data(), 0.5f, block.data());
    }
    ola.flushPending();

    long observed = 0;
    {
        AllocationWatch watch;
        for (int k = 0; k < 400; ++k)
        {
            ola.flushPending();
            ola.emitAndStage(y.data(), 0.5f, block.data());
            ola.applyPending(1000);
        }
        ola.flushPending();
        observed = alloc::count();
    }
    CHECK(observed == 0);
}
