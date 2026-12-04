#include "IrConditioner.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace liveir
{
void IrConditioner::prepare(int irLength, int partitionSize, const fft::IFft& backend)
{
    if (irLength <= 0)
        throw std::invalid_argument("live ir: the IR length must be positive");
    if (partitionSize < 2 || (partitionSize & (partitionSize - 1)) != 0)
        throw std::invalid_argument("live ir: the partition size must be a power of two >= 2");
    if (irLength % partitionSize != 0)
        throw std::invalid_argument("live ir: the IR length must be a multiple of the partition");
    if (backend.size() != 2 * partitionSize)
        throw std::invalid_argument("live ir: the transform must be F = 2P");

    irLengthValue = irLength;
    partitionSizeValue = partitionSize;
    partitionCount = irLength / partitionSize;
    sizeFValue = 2 * partitionSize;
    transform = &backend;
    silentCaptureCount = 0;

    window = grain::GrainWindow(irLength, grain::GrainWindow::Kind::PeriodicHann);
    scratch.assign(static_cast<std::size_t>(irLength), 0.0f);
    partition.assign(static_cast<std::size_t>(sizeFValue), 0.0f);
}

void IrConditioner::build(const float* capture, convolve::KernelSpectra& dst) noexcept
{
    assert(transform != nullptr);
    assert(dst.partitions() == partitionCount && dst.transformSize() == sizeFValue);

    condition(capture, scratch.data());
    refresh(scratch.data(), dst, 0, partitionCount);
}

float IrConditioner::condition(const float* capture, float* taps) noexcept
{
    assert(transform != nullptr);

    double energy = 0.0;
    for (int i = 0; i < irLengthValue; ++i)
    {
        const double tapered
            = static_cast<double>(window[i]) * static_cast<double>(capture[i]);
        taps[i] = static_cast<float>(tapered);
        energy += tapered * tapered;
    }

    /* A capture with no energy has no reciprocal, and one that overflowed the sum has no usable
       kernel either; both leave zeros, which is the level stage's rule for a reading it cannot
       turn into a gain. energy > 0 is false for a NaN sum, so this is one test of the figure. */
    if (!(energy > 0.0) || !std::isfinite(energy))
    {
        std::fill_n(taps, static_cast<std::size_t>(irLengthValue), 0.0f);
        ++silentCaptureCount;
        return 1.0f;
    }

    const float gain = static_cast<float>(1.0 / std::sqrt(energy));
    for (int i = 0; i < irLengthValue; ++i)
        taps[i] = static_cast<float>(static_cast<double>(taps[i]) * static_cast<double>(gain));
    return gain;
}

bool IrConditioner::refresh(const float* taps, convolve::KernelSpectra& dst, int firstPartition,
                            int count) noexcept
{
    assert(transform != nullptr);
    assert(dst.partitions() == partitionCount && dst.transformSize() == sizeFValue);
    assert(firstPartition >= 0 && firstPartition <= partitionCount);

    const int last = std::min(partitionCount, firstPartition + std::max(count, 0));
    for (int k = firstPartition; k < last; ++k)
    {
        std::copy_n(taps + static_cast<std::size_t>(k) * static_cast<std::size_t>(partitionSizeValue),
                    partitionSizeValue,
                    partition.data());
        transform->forward(partition.data(), dst.row(k));
    }
    return last >= partitionCount;
}
}
