#include "Convolve.hpp"

#include <Dft.hpp>

#include <catch_amalgamated.hpp>

#include <cstddef>
#include <cstdlib>
#include <new>
#include <vector>

/* The hop path must not allocate, and the only honest way to prove that is to count the
   allocations it makes. One program replaces global operator new exactly once, which is why these
   legs are their own binary rather than more cases in ConvolveTests (M5 §3 rule 9). The oracle is
   the transform here: the leg certifies this class, not a platform engine's hop path. */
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
constexpr int kPartitions = 32;
constexpr int kHops = 200;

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

TEST_CASE("convolve: the tripwire counts one written allocation and counts none at all",
          "[convolve][alloc]")
{
    /* F-019's control pair, and the check arm 5 reads first: a zero from a dead counter is
       indistinguishable from a zero from a clean hop path, so the counter is proven live in this
       binary before any zero in it means anything. Counts are read inside the armed window and
       compared outside it, because Catch2 allocating for a CHECK while armed would otherwise be
       counted as the thing under test. */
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

TEST_CASE("convolve: processHop allocates nothing across 200 hops", "[convolve][alloc]")
{
    fft::Dft backend(2 * kHop);
    convolve::UniformPartitionedConvolver convolver;
    convolver.prepare(kHop, kPartitions, backend);

    std::vector<float> partition(static_cast<std::size_t>(2 * kHop), 0.0f);
    for (int k = 0; k < kPartitions; ++k)
    {
        partition[0] = 0.5f;
        backend.forward(partition.data(), convolver.kernelSlot(0).row(k));
    }

    const auto in = stream(static_cast<std::size_t>(kHops) * kHop, 7U);
    std::vector<float> out(static_cast<std::size_t>(kHops) * kHop, 0.0f);

    double consumed = 0.0;
    long counted = -1;
    {
        const AllocationWatch armed;
        for (int hop = 0; hop < kHops; ++hop)
        {
            const float* inPtr = in.data() + static_cast<std::size_t>(hop) * kHop;
            float* outPtr = out.data() + static_cast<std::size_t>(hop) * kHop;
            convolver.processHop(inPtr, outPtr, 1.0f, 0.0f);
            consumed += static_cast<double>(outPtr[0]) + static_cast<double>(outPtr[kHop - 1]);
        }
        counted = allocationCount;
    }
    armAllocations = false;

    INFO(counted << " allocations over " << kHops << " hops");
    CHECK(counted == 0);
    // The output is consumed, so the hop loop is still there under -O3 and the zero is a zero hop
    // path rather than an optimised-away one (F-019).
    CHECK(consumed != 0.0);
}

TEST_CASE("convolve: reset, a kernel-slot write and a weight sweep allocate nothing",
          "[convolve][alloc]")
{
    fft::Dft backend(2 * kHop);
    convolve::UniformPartitionedConvolver convolver;
    convolver.prepare(kHop, kPartitions, backend);

    std::vector<float> partition(static_cast<std::size_t>(2 * kHop), 0.0f);
    std::vector<float> in(static_cast<std::size_t>(kHop), 0.125f);
    std::vector<float> out(static_cast<std::size_t>(kHop), 0.0f);
    convolver.processHop(in.data(), out.data(), 1.0f, 0.0f);

    double consumed = 0.0;
    long counted = -1;
    {
        const AllocationWatch armed;
        for (int round = 0; round < 64; ++round)
        {
            // A kernel update writes both slots in place: this is the shape item 05's rebuild has
            // to keep, and the shape that would put a reallocation on the audio thread.
            for (int k = 0; k < kPartitions; ++k)
            {
                partition[0] = 0.25f + static_cast<float>(k % 7) * 0.01f;
                backend.forward(partition.data(), convolver.kernelSlot(0).row(k));
                backend.forward(partition.data(), convolver.kernelSlot(1).row(k));
            }
            for (const float weight : { 1.0f, 0.75f, 0.5f, 0.25f, 0.0f, -0.4f })
            {
                convolver.processHop(in.data(), out.data(), weight, 1.0f - weight);
                consumed += static_cast<double>(out[kHop / 2]);
            }
            convolver.reset();
        }
        counted = allocationCount;
    }
    armAllocations = false;

    INFO(counted << " allocations over 64 rounds of kernel writes, weight sweeps and resets");
    CHECK(counted == 0);
    CHECK(consumed != 0.0);
}
