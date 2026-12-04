#pragma once

#include "IrConditioner.hpp"
#include "SnapshotHistory.hpp"

#include <Convolve.hpp>
#include <Engine.hpp>
#include <Fft.hpp>
#include <GrainEngine.hpp>

#include <cstddef>
#include <memory>
#include <vector>

namespace liveir
{
/** Where the kernel-update state machine stands (D-049): one active kernel, at most one build in
    flight, no queue. */
enum class Phase
{
    Held,     ///< one active kernel at weight 1, nothing building
    Building, ///< r forwards per hop land in the incoming slot
    Fading,   ///< the weights move from (1, 0) to (0, 1) over the fade window
};

inline const char* nameOf(Phase phase) noexcept
{
    switch (phase)
    {
        case Phase::Held:
            return "held";
        case Phase::Building:
            return "building";
        case Phase::Fading:
            return "fading";
    }
    return "?";
}

/** Mode 2: A convolved with a rolling snapshot of the sidechain used as the impulse response (D-045).

    Per hop, per channel: push B into the snapshot, step the kernel-update schedule, then run one hop
    of A through one partitioned convolver at the two kernel weights. The schedule is the three
    phases of `Phase`: a capture is latched every update window, its forwards are spread r at a hop
    into the incoming slot, and the two slots crossfade on the one delay line.

    Two delays, deliberately different. The kernel is `L_ir` taps whose first partition is the
    capture's oldest sample, and the convolver's uniform-partition model puts a whole partition in
    front of its own output, so the physical wet delay is `W = P = H`: a transient in A stops
    arriving `L` late and arrives one hop late instead. `wetDelaySamples()` reports that.
    `latencySamples()` reports the `R` the shell was configured with and nothing else, so a mode
    change at the same `R` moves no host compensation and no dry-path delay (D-047, D-048).

    The capture is latched at one hop and read there and then, so a build that spans hops is built
    from the history as of its latch, not from the moving stream; the snapshot keeps rolling while it
    builds. The kernel in force at hop n is therefore conditioned from B through the end of the hop
    that latched it, and the block the convolver emits at hop n is the one belonging to hop n-1 — B
    leads the block it shapes by one hop, which the shell's `R` delay on the sidechain path pays for.

    prepare allocates for the maximum configuration and throws on an unusable one; processHop
    allocates nothing, takes no lock, throws nothing and knows nothing about `hostBlock`. The schedule
    setters are hop-thread calls, the way the mix and level targets are (`src/Engine/AGENTS.md`):
    nothing reaches this state from the message thread without `suspendProcessing`. One instance is
    driven by one thread. */
class LiveIrEngine final : public engine::Engine
{
public:
    /** @param factory the `fft::IFft` injection point shared with mode 1; must outlive the engine. */
    explicit LiveIrEngine(const grain::TransformFactory& factory) noexcept;

    /** @throws std::invalid_argument when L_ir is not a positive multiple of the hop, the channel
        capacity is not positive, or R falls outside [0, P] — a larger declaration would have the
        host compensate for a delay this engine does not take. Nothing moves before the last check,
        so a refused call leaves the previous configuration running. */
    void prepare(const engine::EngineConfig&) override;

    /** Zeroes the snapshots, the spectrum delay lines and both kernel slots, clears the
        silent-capture count and snaps the schedule to `(1, 0)` in `Held` — a fade is never resumed
        across a re-prepare — so the first hop of a new take is the first hop of a fresh engine. */
    void reset() override;

    int latencySamples() const noexcept override { return reportedLatency; }

    /** W = P = H: the wet path's own delay, from the convolver's partition model, never from R. */
    int wetDelaySamples() const noexcept override { return hopValue; }

    void processHop(const float* const* a, const float* const* b, float* const* out,
                    int numChannels) override;

    /** A **hold**, not a bypass: frozen stops a *new* capture starting, while a build already in
        flight still completes and still fades, so the kernel is stable within one transition and a
        frozen engine keeps convolving a live stream. Releasing the hold **is** the capture — it
        starts on the next hop (D-049), superseding a build that is still in flight. */
    void setFrozen(bool frozen) noexcept;

    /** The period between latches, `U`, in milliseconds: a length is never a callback count
        (D-011, D-038). It lands on whole hops downward — a window of 1.7 hops is 1 — so a shorter
        window is never missed. D-049's floor is that `r` forwards fit in a hop's budget at the top
        of the `L_ir` set; nothing here caps `r`, which is what keeps the floor honest. */
    void setUpdateIntervalMilliseconds(double milliseconds) noexcept;

    /** The crossfade length, in milliseconds, landing on whole hops **upward**: a kernel exists only
        at hop boundaries, so a fade shorter than one hop is one hop, and the last step assigns the
        target exactly. 50 ms over the shipped hop set is 37.5 weight steps at `H = 64` and 4.7 at
        `H = 512` — the coarsest crossfade in the product, deliberately. */
    void setFadeMilliseconds(double milliseconds) noexcept;

    bool frozen() const noexcept { return frozenFlag; }

    Phase phase() const noexcept { return phaseValue; }

    /** The weight pair the last hop's convolve applied, law-facing: `(√(1 - u), √u)` against the
        active kernel and the incoming one, whatever physical slot each is (D-049's equal-power law,
        applied unrenormalised). The last hop of a fade reads exactly `(0, 1)`. */
    float activeWeight() const noexcept { return activeWeightValue; }

    float incomingWeight() const noexcept { return incomingWeightValue; }

    /** The whole-hop figures the two millisecond setters resolved to at this rate and hop. */
    int updateWindowHops() const noexcept { return windowHopsValue; }

    int fadeHops() const noexcept { return fadeHopsValue; }

    /** `r`, the forwards per hop the spread schedule writes: `ceil(K / updateWindowHops())`, so a
        build cannot overrun the window that asked for it. */
    int forwardsPerHop() const noexcept { return forwardsPerHopValue; }

    /** Partitions already forwarded into the incoming slot in the build in flight; `partitions()`
        once the slot is complete. */
    int buildCursor() const noexcept { return buildCursorValue; }

    /** 0 or 1, always: there is one incoming slot and no queue behind it (D-049). */
    int outstandingBuilds() const noexcept { return phaseValue == Phase::Building ? 1 : 0; }

    /** Latches since the last reset, supersedes included, and the supersedes among them. */
    std::int64_t captureCount() const noexcept { return captureCountValue; }

    std::int64_t supersededBuildCount() const noexcept { return supersededBuildCountValue; }

    /** Completed transitions since the last reset: each one ended with weights exactly `(0, 1)`. */
    std::int64_t transitionCount() const noexcept { return transitionCountValue; }

    /** The kernel in force on @p channel — the slot the hop thread reads at weight `1 - w`. A
        read-only borrow for the legs that measure a filter rather than a stream; nothing outside the
        hop thread writes it. The physical slot alternates as transitions land, so a leg that wants
        the same filter across a flip asks here, not for a slot number. */
    const convolve::KernelSpectra& activeKernel(int channel) const noexcept;

    int irLength() const noexcept { return irLengthValue; }

    int hop() const noexcept { return hopValue; }

    int partitions() const noexcept { return partitionsValue; }

    int transformSize() const noexcept { return sizeFValue; }

    /** Captures refused for want of energy since the last reset — the hop thread's count. */
    std::int64_t silentKernelCount() const noexcept { return conditioner.silentKernelCount(); }

    /** Every owned buffer at the current configuration, in bytes: the per-channel spectrum stores,
        the per-channel snapshots and the scratch reused across channels. The footprint leg prints
        this rather than a model of it (D-032 B); the borrowed transform's own storage is the
        backend's and is not in the figure. */
    std::size_t footprintBytes() const noexcept;

private:
    /** Everything one processed channel owns. State is keyed by channel index, never by pointer
        address, so a broadcast or consolidated side repeating one pointer still gets independent
        per-channel snapshots and kernels (Engine.hpp). */
    struct Channel
    {
        SnapshotHistory snapshot;
        convolve::UniformPartitionedConvolver convolver;
        /** L_ir: the latched capture's conditioned taps, which outlive the hop they were read on
            because the forwards that turn them into a kernel are spread over the hops after it.
            One store per channel — the conditioner itself keeps no per-channel state. */
        std::vector<float> taps;
    };

    /** D-049's opening figures. `U` ships with a derived floor and no derived ceiling; the fade is
        short against program material and is the coarsest in the product. */
    static constexpr double kUpdateIntervalMs = 100.0;
    static constexpr double kFadeMs = 50.0;

    /** The one hop's bookkeeping, in the order it happens: due, latch, spread, fade weight. */
    void stepSchedule(int numChannels) noexcept;

    /** Latches this hop's capture on every channel: read the snapshot, condition it into that
        channel's tap store, zero the cursor. A supersede calls the same thing — a newer capture
        wins, and the partial forwards already in the incoming slot are overwritten before the slot
        is ever read at a non-zero weight. */
    void latchCapture(int numChannels) noexcept;

    /** Resolves the two millisecond figures and `r` against the current rate, hop and K. */
    void recomputeSchedule() noexcept;

    /** The weight pair for the slots as they are numbered now: the law is equal-power, and the pair
        is what the convolver is handed, so a flip moves the weights, not the spectra. */
    void applyWeights() noexcept;

    const grain::TransformFactory* transformFactory; ///< non-owning borrow
    std::unique_ptr<fft::IFft> transform;            ///< F = 2P, one per engine, borrowed by each convolver

    IrConditioner conditioner;

    int irLengthValue = 0;
    int hopValue = 0;      ///< H = P (D-047): the hop, the partition and the wet delay are one number
    int partitionsValue = 0;
    int sizeFValue = 0;
    int reportedLatency = 0;
    double sampleRateValue = 0.0;

    double updateIntervalMs = kUpdateIntervalMs;
    double fadeMs = kFadeMs;
    int windowHopsValue = 1;
    int fadeHopsValue = 1;
    int forwardsPerHopValue = 1;

    bool frozenFlag = false;
    bool flipAfterHop = false;
    Phase phaseValue = Phase::Held;
    int activeSlotValue = 0;       ///< which of the convolver's two slots is the filter in force
    int buildCursorValue = 0;
    int fadeStepValue = 0;
    std::int64_t hopsSinceCaptureValue = 1; ///< equals the window after reset, so the first hop is due
    float activeWeightValue = 1.0f;           ///< the law's pair, held after the hop that applied it
    float incomingWeightValue = 0.0f;
    float weight0Value = 1.0f;               ///< the pair handed to the convolver, slot-numbered
    float weight1Value = 0.0f;
    std::int64_t captureCountValue = 0;
    std::int64_t supersededBuildCountValue = 0;
    std::int64_t transitionCountValue = 0;

    std::vector<Channel> channels;
    std::vector<float> capture; ///< L_ir: the read target, one set reused across channels in sequence
};
}
