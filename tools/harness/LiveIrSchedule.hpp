#pragma once

#include <algorithm>
#include <cmath>

/** What the mode-2 kernel-update machine does, restated from the rules `src/LiveIr/AGENTS.md` states, for a leg
    that has to *predict* a mode-2 stream instead of asking the engine what it produced (F-017). The seam legs
    restate the same arithmetic in `src/LiveIr/tests/IrUpdateChecks.hpp` against the engine's own accessors; this
    copy is for the shell-side binaries, which cannot reach those headers and must not reach the engine either.

    Nothing here reads a live engine, and the figures are the shipped ones: `U` = 100 ms, fade = 50 ms. A change
    to either number is a change to the product's documented schedule and reddens the legs that predict it, which
    is the point of writing them down rather than reading them back. */
namespace liveirmodel
{
inline constexpr double kUpdateIntervalMs = 100.0;
inline constexpr double kFadeMs = 50.0;

struct Schedule
{
    int windowHops = 1;     ///< hops between latch deadlines, `U` rounded down
    int fadeHops = 1;       ///< weight steps in a transition, rounded up
    int forwardsPerHop = 1; ///< `r`, the partitions forwarded per hop during a build
    int buildHops = 1;      ///< hops a build takes: `ceil(K / r)`
    int period = 1;         ///< hops between latches, once the machine settles
};

/** @p hop and @p irLength are samples; a length that is not a whole number of partitions is refused upstream at
    the engine's `prepare`, so the figures below assume it is. */
inline Schedule scheduleFor(int hop, int irLength, double sampleRate)
{
    const double windowSamples = kUpdateIntervalMs * sampleRate * 0.001;
    const double fadeSamples = kFadeMs * sampleRate * 0.001;
    const int partitions = irLength / hop;

    Schedule schedule;
    schedule.windowHops = windowSamples >= hop ? static_cast<int>(windowSamples / hop) : 1;
    schedule.fadeHops = std::max(1, static_cast<int>(std::ceil(fadeSamples / hop)));
    schedule.forwardsPerHop = (partitions + schedule.windowHops - 1) / schedule.windowHops;
    schedule.buildHops = (partitions + schedule.forwardsPerHop - 1) / schedule.forwardsPerHop;
    schedule.period = std::max(schedule.windowHops, schedule.buildHops + schedule.fadeHops - 1);
    return schedule;
}

/** The hop a latch belongs to: latches land on multiples of the period once the machine settles — the build ends
    at `buildHops - 1`, the fade runs for `fadeHops` and a deadline inside a fade is deferred, which is what
    makes the period the larger of the two figures. */
inline int latchHopOf(int hopIndex, const Schedule &schedule)
{
    return (hopIndex / schedule.period) * schedule.period;
}

/** The transition's progress at a hop, in `[0, 1]`: nothing while the incoming slot is still being written —
    it is read at weight 0 for the whole of a build, so no partial kernel reaches a sample — then one step per
    hop until the last step assigns the target exactly. */
inline double fadeProgressAt(int hopIndex, const Schedule &schedule)
{
    const int sinceLatch = hopIndex - latchHopOf(hopIndex, schedule);
    const int fadeStart = schedule.buildHops - 1;
    if (sinceLatch < fadeStart)
        return 0.0;
    const int step = sinceLatch - fadeStart + 1;
    return step >= schedule.fadeHops ? 1.0 : static_cast<double>(step) / static_cast<double>(schedule.fadeHops);
}

/** The equal-power pair `(√(1 - u), √u)`, unrenormalised, as the machine hands it to the convolver. Their sum is
    the gain a stream sees when the two slots hold the same filter: 1 outside a fade and up to √2 inside one. */
inline double activeWeightAt(int hopIndex, const Schedule &schedule)
{
    const double u = fadeProgressAt(hopIndex, schedule);
    return std::sqrt(1.0 - u);
}

inline double incomingWeightAt(int hopIndex, const Schedule &schedule)
{
    return std::sqrt(fadeProgressAt(hopIndex, schedule));
}

/** Hops a run must feed before the kernel in force is conditioned from a capture that holds a whole `L_ir`.
    Latch 0 reads a cold history and AGENTS records what follows: `F-039` — such a capture puts all its energy at
    tap indices the delay line has not heard input at yet, so the wet output is exactly silent. By the second
    latch's flip the machine is running on a warm kernel, and a leg that scores anything before then measures
    silence and calls it a tie. */
inline int warmUpHops(const Schedule &schedule)
{
    return 2 * schedule.period;
}
}
