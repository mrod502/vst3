/** M7 `02` candidate benchmark: vendored transform backends against the engine the machine already
    provides, in `fft::IFft` shape at the shipped F set. Prints and exits 0; never in CTest.

    Arms (D-040 step 2, §0 A): `JuceFft` here (FFTW when its soname resolves, fallback under the
    stub-library arm — the identity line says which), pocketfft's free r2c/c2r (plan and trig tables
    rebuilt per call), and pocketfft with the runtime plan held and the 1-D contiguous path restated
    (tables built at construction; `pocketfft_r::exec` still takes an internal scratch allocation —
    counted, not guessed). Every number names the engine and the allocation count beside it. */

#include "AllocWatch.hpp"
#include "Fft.hpp"
#include "JuceFft.hpp"

#include <pocketfft_hdronly.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

namespace
{
using Clock = std::chrono::steady_clock;

/** pocketfft's free r2c/c2r: correct layout out of the box (bins are the complex half-spectrum with
    stride 8), but every call builds a plan (trig tables, shared_ptr) plus per-thread scratch. */
class PocketCallFft final : public fft::IFft
{
public:
    explicit PocketCallFft(int sizeF) noexcept : sizeValue(sizeF) {}

    int size() const noexcept override { return sizeValue; }

    void forward(const float* in, float* bins) const noexcept override
    {
        const pocketfft::shape_t shape{static_cast<std::size_t>(sizeValue)};
        const pocketfft::stride_t strideReal{static_cast<std::ptrdiff_t>(sizeof(float))};
        const pocketfft::stride_t strideComplex{static_cast<std::ptrdiff_t>(sizeof(complexOut))};
        pocketfft::r2c(shape, strideReal, strideComplex, 0, pocketfft::FORWARD, in,
                       reinterpret_cast<complexOut*>(bins), 1.0f);
    }

    void inverse(const float* bins, float* out) const noexcept override
    {
        const pocketfft::shape_t shape{static_cast<std::size_t>(sizeValue)};
        const pocketfft::stride_t strideReal{static_cast<std::ptrdiff_t>(sizeof(float))};
        const pocketfft::stride_t strideComplex{static_cast<std::ptrdiff_t>(sizeof(complexOut))};
        // BACKWARD, not FORWARD: the flag names c2r's own transform direction, and the true
        // inverse of r2c(FORWARD, 1) is c2r(BACKWARD, 1/F) — probe-verified, not inferred.
        pocketfft::c2r(shape, strideComplex, strideReal, 0, pocketfft::BACKWARD,
                       reinterpret_cast<const complexOut*>(bins), out,
                       1.0f / static_cast<float>(sizeValue));
    }

private:
    using complexOut = std::complex<float>;
    int sizeValue;
};

/** pocketfft with the plan held: construction builds the factor tables once; forward copies in,
    execs in place, and unpacks to the bins layout; inverse packs, execs with the 1/F folded into
    the exec factor, and copies out (the bins stay intact, as with `JuceFft`). The unpack/pack
    loops mirror the vendor's 1-D contiguous scalar path at this pinned revision, the inverse pack
    without negation (the vendored `general_c2r` negates only under its own FORWARD flag, which is
    the conjugate convention, not the pairing for round-trip identity). `pocketfft_r::exec`
    allocates its ping-pong scratch internally — the allocation counter is what makes that
    visible. */
class PocketPlanFft final : public fft::IFft
{
public:
    explicit PocketPlanFft(int sizeF)
        : sizeValue(sizeF), plan(static_cast<std::size_t>(sizeF)), scratch(
              static_cast<std::size_t>(sizeF), 0.0f)
    {
    }

    int size() const noexcept override { return sizeValue; }

    void forward(const float* in, float* bins) const noexcept override
    {
        const std::size_t length = static_cast<std::size_t>(sizeValue);
        std::copy_n(in, length, scratch.begin());
        plan.exec(scratch.data(), 1.0f, true);
        bins[0] = scratch[0];
        std::size_t i = 1;
        std::size_t bin = 1;
        for (; i + 1 < length; i += 2, ++bin)
        {
            bins[2 * bin] = scratch[i];
            bins[2 * bin + 1] = scratch[i + 1];
        }
        if (i < length)
            bins[2 * bin] = scratch[i];
    }

    void inverse(const float* bins, float* out) const noexcept override
    {
        const std::size_t length = static_cast<std::size_t>(sizeValue);
        scratch[0] = bins[0];
        std::size_t i = 1;
        std::size_t bin = 1;
        for (; i + 1 < length; i += 2, ++bin)
        {
            scratch[i] = bins[2 * bin];
            scratch[i + 1] = bins[2 * bin + 1];
        }
        if (i < length)
            scratch[i] = bins[2 * bin];
        plan.exec(scratch.data(), 1.0f / static_cast<float>(sizeValue), false);
        std::copy_n(scratch.begin(), length, out);
    }

private:
    int sizeValue;
    pocketfft::detail::pocketfft_r<float> plan;
    mutable std::vector<float> scratch;
};

struct EngineRow
{
    const char* name;
    std::unique_ptr<fft::IFft> fft;
    double pairUs = 0.0;
    long allocsPerExec = 0;
    double maxDeltaToBaseline = 0.0;
};

double runPair(fft::IFft& transform, const std::vector<float>& input, std::vector<float>& bins,
               std::vector<float>& output)
{
    constexpr int iterations = 100;
    for (int warm = 0; warm < 10; ++warm)
    {
        transform.forward(input.data(), bins.data());
        transform.inverse(bins.data(), output.data());
    }
    const auto start = Clock::now();
    for (int iteration = 0; iteration < iterations; ++iteration)
    {
        transform.forward(input.data(), bins.data());
        transform.inverse(bins.data(), output.data());
    }
    const auto stop = Clock::now();
    return std::chrono::duration<double, std::micro>(stop - start).count() / (2.0 * iterations);
}

double maxAbsDiff(const std::vector<float>& left, const std::vector<float>& right)
{
    double worst = 0.0;
    for (std::size_t i = 0; i < left.size(); ++i)
        worst = std::max(worst, static_cast<double>(std::abs(left[i] - right[i])));
    return worst;
}

double relativeWorst(const std::vector<float>& value, const std::vector<float>& against)
{
    double scale = 0.0;
    for (const float sample : against)
        scale = std::max(scale, static_cast<double>(std::abs(sample)));
    return maxAbsDiff(value, against) / std::max(1e-30, scale);
}
}

int main()
{
    const fft::JuceFft probe(4096);
    const auto identity = probe.engineIdentity();
    std::printf("host: aarch64 Linux container | build: Release, asserts live | engine baseline: %s"
                " | symbol: %s\n",
                identity.name, identity.symbol);
    std::printf("pocketfft submodule commit 2b80f5e8 (root pocketfft/), r2c/c2r free path and"
                " held-plan path\n\n");

    {
        const allocwatch::Watch watch;
        static volatile std::size_t controlSize = 4096;
        char* control = new char[controlSize];
        control[0] = 1;
        delete[] control;
        std::printf("live control: one explicit new seen by the counter as %ld\n\n",
                   allocwatch::allocations);
    }

    std::printf("%-8s %12s %12s %12s %8s %8s | %9s %9s\n", "F", "JuceFft us", "PocketCall us",
                "PocketPlan us", "call/x", "plan/x", "al/call", "al/plan");
    for (const int sizeF : {2048, 4096, 8192, 16384, 32768, 65536, 131072})
    {
        std::vector<float> input(static_cast<std::size_t>(sizeF));
        for (std::size_t i = 0; i < input.size(); ++i)
            input[i] = static_cast<float>((i * 2654435761U >> 8) % 65536U) / 32768.0f - 1.0f;
        std::vector<float> bins(static_cast<std::size_t>(sizeF) + 2, 0.0f);
        std::vector<float> output(static_cast<std::size_t>(sizeF), 0.0f);

        EngineRow baseline {"JuceFft", std::make_unique<fft::JuceFft>(sizeF)};
        baseline.pairUs = runPair(*baseline.fft, input, bins, output);
        {
            const allocwatch::Watch watch;
            baseline.fft->forward(input.data(), bins.data());
            baseline.fft->inverse(bins.data(), output.data());
            baseline.allocsPerExec = allocwatch::allocations;
        }
        std::vector<float> baselineBins(bins);
        std::vector<float> baselineOut(output);

        EngineRow perCall {"PocketCall", std::make_unique<PocketCallFft>(sizeF)};
        std::fill(bins.begin(), bins.end(), 0.0f);
        std::fill(output.begin(), output.end(), 0.0f);
        perCall.pairUs = runPair(*perCall.fft, input, bins, output);
        {
            const allocwatch::Watch watch;
            perCall.fft->forward(input.data(), bins.data());
            perCall.fft->inverse(bins.data(), output.data());
            perCall.allocsPerExec = allocwatch::allocations;
        }
        perCall.maxDeltaToBaseline =
            std::max(relativeWorst(std::vector<float>(bins.begin(), bins.end()), baselineBins),
                     relativeWorst(std::vector<float>(output.begin(), output.end()), baselineOut));

        EngineRow heldPlan {"PocketPlan", std::make_unique<PocketPlanFft>(sizeF)};
        std::fill(bins.begin(), bins.end(), 0.0f);
        std::fill(output.begin(), output.end(), 0.0f);
        heldPlan.pairUs = runPair(*heldPlan.fft, input, bins, output);
        {
            const allocwatch::Watch watch;
            heldPlan.fft->forward(input.data(), bins.data());
            heldPlan.fft->inverse(bins.data(), output.data());
            heldPlan.allocsPerExec = allocwatch::allocations;
        }
        heldPlan.maxDeltaToBaseline =
            std::max(relativeWorst(std::vector<float>(bins.begin(), bins.end()), baselineBins),
                     relativeWorst(std::vector<float>(output.begin(), output.end()), baselineOut));

        std::printf("%-8d %12.2f %12.2f %12.2f %8.2f %8.2f | %10ld %10ld   maxrel %+.1e/%+.1e\n",
                    sizeF, baseline.pairUs, perCall.pairUs, heldPlan.pairUs,
                    perCall.pairUs / baseline.pairUs, heldPlan.pairUs / baseline.pairUs,
                    perCall.allocsPerExec, heldPlan.allocsPerExec, perCall.maxDeltaToBaseline,
                    heldPlan.maxDeltaToBaseline);
    }
    std::printf("\nallocs count one forward+inverse pair (c3 asks for zero; F-019's control above"
                " proves the counter can see one).\n");
    std::printf("maxrel = worst relative |bins or out| delta against JuceFft at the same input"
                " (F-034: engines are not byte-identical; the ladder is the item's c6)\n");
    return 0;
}
