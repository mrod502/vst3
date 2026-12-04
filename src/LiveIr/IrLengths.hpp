#pragma once

#include <array>

namespace liveir
{
/** The IR lengths the product offers, in samples.

    A choice list rather than a range, for the reason `hopValues` and `grainLengthValues` have one:
    there is no quantum to tile, so F-010 cannot bite. The list is rate-relative in the same way
    mode 1's `L` is — 98304 is 2.05 s at 48 kHz and 1.02 s at 96 kHz — and the top of it is the
    memory arithmetic, not a taste (M6 INDEX §9.1). Whether that top is *usable* is M9's listen. */
inline constexpr std::array<int, 6> irLengthValues { 4096, 8192, 16384, 32768, 65536, 98304 };

/** 16384 — about 0.34 s at the reference rate. */
inline constexpr int defaultIrLengthIndex = 2;

inline constexpr int defaultIrLength = irLengthValues[static_cast<std::size_t>(defaultIrLengthIndex)];

/** @return whether @p irLength can be split into whole P = @p hop partitions. The shell's parameter
        and the engine's prepare ask this one question rather than each keeping a rule. */
constexpr bool partitionableAt(int irLength, int hop) noexcept
{
    return irLength > 0 && hop > 0 && irLength % hop == 0;
}
}
