#include "Convolve.hpp"

#include <RingSpan.hpp>

#include <algorithm>
#include <cassert>
#include <stdexcept>

namespace convolve
{
void KernelSpectra::prepare(int partitions, int transformSize)
{
    assert(partitions >= 1);
    assert(transformSize >= 4 && (transformSize & (transformSize - 1)) == 0);

    partitionCount = partitions;
    sizeFValue = transformSize;
    binCount = transformSize / 2 + 1;
    rows.assign(static_cast<std::size_t>(partitions)
                    * static_cast<std::size_t>(transformSize + 2),
                0.0f);
}

float* KernelSpectra::row(int partition) noexcept
{
    assert(partition >= 0 && partition < partitionCount);
    return rows.data() + static_cast<std::size_t>(partition)
                       * static_cast<std::size_t>(sizeFValue + 2);
}

const float* KernelSpectra::row(int partition) const noexcept
{
    assert(partition >= 0 && partition < partitionCount);
    return rows.data() + static_cast<std::size_t>(partition)
                       * static_cast<std::size_t>(sizeFValue + 2);
}

std::size_t KernelSpectra::bytes() const noexcept
{
    return rows.size() * sizeof(float);
}

void UniformPartitionedConvolver::prepare(int hop, int partitions, const fft::IFft& backend)
{
    if (hop < 2 || (hop & (hop - 1)) != 0)
        throw std::invalid_argument("convolve: hop must be a power of two >= 2, because F = 2P");
    if (partitions < 1)
        throw std::invalid_argument("convolve: a filter needs at least one partition");
    const int sizeF = 2 * hop;
    if (backend.size() != sizeF)
        throw std::invalid_argument("convolve: the transform must be F = 2P");

    transform = &backend;
    hopValue = hop;
    partitionCount = partitions;
    sizeFValue = sizeF;
    binCount = sizeF / 2 + 1;
    rowFloats = sizeF + 2;

    // The power of two is what lets grain::segmentsFor own the wrap; K rows are enough because the
    // K reads happen before the write, so the oldest row is still in place when it is needed.
    historySlots = grain::powerOfTwoAtLeast(static_cast<std::size_t>(partitions));
    hopIndex = 0;

    frame.assign(static_cast<std::size_t>(sizeF), 0.0f);
    newestRow.assign(static_cast<std::size_t>(rowFloats), 0.0f);
    mixedRow.assign(static_cast<std::size_t>(rowFloats), 0.0f);
    impulse.assign(static_cast<std::size_t>(sizeF), 0.0f);
    history.assign(historySlots * static_cast<std::size_t>(rowFloats), 0.0f);

    kernels[0].prepare(partitions, sizeF);
    kernels[1].prepare(partitions, sizeF);
}

void UniformPartitionedConvolver::reset() noexcept
{
    std::fill(frame.begin(), frame.end(), 0.0f);
    std::fill(history.begin(), history.end(), 0.0f);
    hopIndex = 0;
}

KernelSpectra& UniformPartitionedConvolver::kernelSlot(int index) noexcept
{
    assert(index == 0 || index == 1);
    return kernels[static_cast<std::size_t>(index)];
}

const KernelSpectra& UniformPartitionedConvolver::kernelSlot(int index) const noexcept
{
    assert(index == 0 || index == 1);
    return kernels[static_cast<std::size_t>(index)];
}

void UniformPartitionedConvolver::processHop(const float* in, float* out, float weight0,
                                             float weight1) noexcept
{
    assert(hopValue > 0 && partitionCount > 0);

    std::copy_n(frame.data() + hopValue, hopValue, frame.data());
    std::copy_n(in, hopValue, frame.data() + hopValue);
    transform->forward(frame.data(), newestRow.data());

    std::fill_n(mixedRow.data(), static_cast<std::size_t>(rowFloats), 0.0f);

    // The K reads precede this hop's write: when the ring holds exactly K rows, the row this hop
    // writes is also the one partition K-1 reads, so storing first would hand that partition a
    // frame one hop too new.
    const int lastBin = binCount - 1;
    for (int partition = 0; partition < partitionCount; ++partition)
    {
        const float* past = historyRow(hopIndex - 1 - partition);
        const float* active = kernels[0].row(partition);
        const float* incoming = kernels[1].row(partition);

        // DC and Nyquist are real and their imaginary slots are never read (src/Fft), so these two
        // bins multiply as reals and never touch slot 1 or slot F + 1 of any buffer.
        mixedRow[0] += (weight0 * active[0] + weight1 * incoming[0]) * past[0];
        mixedRow[sizeFValue] += (weight0 * active[sizeFValue] + weight1 * incoming[sizeFValue])
                                * past[sizeFValue];
        for (int bin = 1; bin < lastBin; ++bin)
        {
            const float filterReal = weight0 * active[2 * bin] + weight1 * incoming[2 * bin];
            const float filterImag = weight0 * active[2 * bin + 1] + weight1 * incoming[2 * bin + 1];
            const float inputReal = past[2 * bin];
            const float inputImag = past[2 * bin + 1];
            mixedRow[2 * bin] += filterReal * inputReal - filterImag * inputImag;
            mixedRow[2 * bin + 1] += filterReal * inputImag + filterImag * inputReal;
        }
    }
    mixedRow[1] = 0.0f;
    mixedRow[sizeFValue + 1] = 0.0f;

    storeHistoryRow(hopIndex);
    transform->inverse(mixedRow.data(), impulse.data());

    // Overlap-save: impulse[0, P) carries the circular wrap of the frame and is never emitted;
    // impulse[P, 2P) is the block of hop n-1, which is the whole of the P-sample delay.
    std::copy_n(impulse.data() + hopValue, hopValue, out);
    ++hopIndex;
}

std::size_t UniformPartitionedConvolver::spectrumBytes() const noexcept
{
    return (historySlots + 2 * static_cast<std::size_t>(partitionCount))
           * static_cast<std::size_t>(rowFloats) * sizeof(float);
}

const float* UniformPartitionedConvolver::historyRow(std::int64_t index) const noexcept
{
    const grain::RingSegments slot = grain::segmentsFor(historySlots, index, 1);
    return history.data() + slot.firstOffset * static_cast<std::size_t>(rowFloats);
}

void UniformPartitionedConvolver::storeHistoryRow(std::int64_t index) noexcept
{
    const grain::RingSegments slot = grain::segmentsFor(historySlots, index, 1);
    std::copy_n(newestRow.begin(),
                rowFloats,
                history.begin() + static_cast<std::ptrdiff_t>(slot.firstOffset)
                                    * static_cast<std::ptrdiff_t>(rowFloats));
}
}
