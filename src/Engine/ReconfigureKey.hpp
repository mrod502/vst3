#pragma once

#include <type_traits>

namespace engine
{
/** The configuration a prepare has already realised, so the next one can be skipped (D-022 B).

    The shell's `configureRings` is reached from `prepareToPlay`, from `processorLayoutsChanged` and from the
    four dials that decide what the transport is built for — hop, grain length, mode and IR length — through
    `AsyncUpdater`. Before this key every arrival rebuilt every ring,
    re-prepared the engine — which rebuilds the transform and zeroes the grain history — and re-applied the
    latency pre-fill, so a host that re-applies an unchanged layout on session load dropped the tail of the
    previous one. Equality of this key is what makes "nothing changed" decidable instead of assumed.

    The nine fields are the *inputs* to `configureRings`, not its outputs, and the three lengths are the dial
    values **after** `EntangleAudioProcessor::clampGrainLength`: a dial move the clamp swallows changes nothing
    the engine can see, so it must not re-prepare. Each engine's length is 0 where that engine is not installed
    (the convention `EngineConfig` states), so the length of the engine that is not running can move without
    disturbing the one that is (D-047). `mode` is the shell's builder axis as a number — Engine never
    interprets it — and it is what keeps the two lengths from being one field: with a single length, a switch
    from grain `8192` to IR `8192` compares equal, the guard skips the rebuild and the grain engine keeps
    running behind a dial that says live IR. `sidechainChannels` carries the sidechain-enabled bit,
    because `configureRings` writes 0 when the bus is disabled and D-002 keeps that distinct from mono.
    `maxHostBlock` is not a field — it is `maxHostBlockFor(hostBlock)`, and holding both would be a second
    place for the two to disagree.

    Plain data and equality, nothing else. The decision to prepare or return stays in `configureRings`, beside
    the gate call that decides whether the triple may exist, so the layout rule and the reconfigure rule keep
    one home each (M4 `INDEX.md` §3 rule 2). A value-initialised key describes a 0 Hz, 0-block, 0-channel
    configuration no prepare can realise; the shell keeps the "never prepared" state in a `std::optional`
    rather than depending on that, so a first prepare can never be skipped.
*/
struct ReconfigureKey
{
    double sampleRate = 0.0;
    int hostBlock = 0;            ///< the host's callback size as prepared, before the floor of D-022 A
    int channels = 0;             ///< chA — the main input width
    int sidechainChannels = 0;    ///< chB — 0 means the sidechain bus is absent (D-002)
    int outputChannels = 0;       ///< chOut — equal to chA on every layout the gate accepts (D-018)
    int hop = 0;                  ///< H, straight off the dial
    int grainLength = 0;          ///< L, after the clamp — the length that actually runs
    int irLength = 0;             ///< L_ir where the live-IR engine is installed, 0 where it is not
    int mode = 0;                 ///< the shell's builder axis (D-048): 0 grain, 1 live IR

    friend constexpr bool operator==(const ReconfigureKey&, const ReconfigureKey&) noexcept = default;
};

/* The bound is `sizeof(double) + 8 * sizeof(int)` — 8 + 32 = 40, and a 8-aligned struct of 40 bytes carries no
   tail padding, so this is met exactly rather than with room to spare. It is what keeps the key a small
   value-copied thing: a field that pushes it past the arithmetic reddens the compile, and the fix is to ask
   whether the field belongs here, not to widen the bound. */
static_assert(sizeof(ReconfigureKey) <= sizeof(double) + 8 * sizeof(int),
              "ReconfigureKey outgrew the bound documented beside it");
static_assert(std::is_trivially_copyable_v<ReconfigureKey>,
              "The key is copied by value on the message thread and compared against the running one");
static_assert(ReconfigureKey{} != ReconfigureKey{48000.0, 4096, 2, 2, 2, 128, 8192, 16384, 1},
              "A value-initialised key must never match a configuration a host can be given — it is the "
              "fallback a default-constructed sentinel would compare against");
}
