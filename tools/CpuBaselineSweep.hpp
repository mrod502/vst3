#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

namespace cpusweep
{
/** Per-bucket callback cost, in microseconds; `summarise` sorts its argument in place. */
struct Stats
{
    std::size_t n = 0;
    double meanUs = 0.0;
    double p50Us = 0.0;
    double p99Us = 0.0;
    double maxUs = 0.0;
};

inline double quantileUs(std::vector<double>& samples, double rank)
{
    if (samples.empty())
        return 0.0;
    std::sort(samples.begin(), samples.end());
    const auto index = static_cast<std::size_t>(rank * static_cast<double>(samples.size() - 1));
    return samples[index];
}

inline Stats summarise(std::vector<double>& samples)
{
    Stats stats;
    stats.n = samples.size();
    if (samples.empty())
        return stats;
    double sum = 0.0;
    for (const double sample : samples)
        sum += sample;
    stats.meanUs = sum / static_cast<double>(samples.size());
    std::sort(samples.begin(), samples.end());
    stats.p50Us = samples[samples.size() / 2];
    stats.p99Us = quantileUs(samples, 0.99);
    stats.maxUs = samples.back();
    return stats;
}

/** `D-041` limb 1: max ≤ 1.00 and p99 ≤ 0.50 of the host's block period, over all callbacks. The
    period is samples / rate so the same verdict travels across rates; `p99Limit` is stated in the
    entry, not tuned per row. */
struct Deadline
{
    double periodUs = 0.0;
    double p99Fraction = 0.0;
    double maxFraction = 0.0;
    bool withinP99 = false;
    bool withinMax = false;

    [[nodiscard]] bool passes() const noexcept { return withinP99 && withinMax; }
};

inline Deadline againstDeadline(const Stats& all, double periodUs, double p99Limit = 0.5)
{
    Deadline deadline;
    deadline.periodUs = periodUs;
    if (periodUs <= 0.0)
        return deadline;
    deadline.p99Fraction = all.p99Us / periodUs;
    deadline.maxFraction = all.maxUs / periodUs;
    deadline.withinP99 = deadline.p99Fraction <= p99Limit;
    deadline.withinMax = deadline.maxFraction <= 1.0;
    return deadline;
}
}
