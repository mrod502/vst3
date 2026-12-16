# Engine

The processing seam the plugin shell drives, plus the scheduler that feeds it. JUCE-light: no JUCE
header here, and the library links only `Container` and `Dsp`, so it compiles and tests as a console
program with no `AudioProcessor`.

```
Engine.hpp / PassthroughEngine.hpp   the seam, and a bit-exact copy implementation
MixEngine.hpp                        the host controls: blend, gain, bypass, the three stages
TraceSink.hpp                        the per-hop reading a display may borrow, and its record type
ChannelMap.hpp                       which source each output reads, per side
LayoutGate.hpp                       whether a layout may exist at all
ReconfigureKey.hpp                   what a prepared transport was built for
HopScheduler.hpp/.cpp                rings, hop clock, latency pre-fill, channel pointers
```

## The seam

```cpp
virtual void prepare(const EngineConfig&) = 0;
virtual void reset() = 0;
virtual int  latencySamples() const = 0;
virtual int  wetDelaySamples() const { return latencySamples(); }
virtual void processHop(const float* const* a, const float* const* b,
                        float* const* out, int numChannels) = 0;
virtual void processPending() noexcept {}
```

`processPending()` is the inter-callback step of deferred, deadline-safe work — the overlap-add a grain
staged at the previous boundary (`05`, `D-043`). `HopScheduler` steps it once per non-empty callback,
before that callback's hops; the default no-op keeps engines without deferral unchanged.

`EngineConfig{sampleRate, hop, maxChannels, latencySamples, grainLength, irLength, sidechainPresent}` is
the whole world view an Engine gets — each engine reads the length field that applies to it and leaves the
other at 0. `sidechainPresent` is derived by `HopScheduler::prepare` from the side width it resolved: false
only when every B slot lands on `kSilentSource`, the `chB == 0` state `D-002` exposes (`D-051`) — a
prepare-time layout fact, never a sample read.
`processHop` is allocation-free, deterministic, unaware of `hostBlock`, and adds no
delay beyond what `latencySamples()` declares. Either input side may be narrower than
`numChannels` and one pointer may appear in several slots — `numChannels` counts *processed*
channels, never a bus width — so per-channel state is keyed by index, not by address. A repeated B pointer
is *also* the signal `grain::GrainConvolutionEngine` shares B spectra over (`D-019`, M7 `04`): `prepare`
hands one address per distinct B source, so slots of one source alias by construction.

## MixEngine

`out = clip( g · [ β · ( w_dry · A + w_wet · block(conv) ) + (1 − β) · A ] )`, with `t = |p|`,
`w_dry = sinf(t·π/2)`, `w_wet = cosf(t·π/2)`, `β` the bypass crossfade and `g` the gain dial converted
from dB. The shell hands `p = q − 1` from its `[0, 1]` dial, so **the domain this stage is ever asked
for is `p ∈ [-1, 0]` and the dry bus is always A** — dry B reaches the output at no position, and there
is no dry-bus selection left in the coefficient fill (D-038). `mixLawWeights` is a function of `p` over
the whole `[-1, 1]` and must stay correct at both signs even though the dial cannot reach them. It snaps
`t == 0` to (0, 1) and `t >= 1` to (1, 0), because `cosf(pi/2f)` is `-4.37e-08` and a wet term surviving
at a hard-dry dial makes "the dry endpoint is the pure dry render" unmeasurable. The no-sidechain pin
that forces `p = -1` is the shell's (`EngineChain.h`), not this stage's.

| `p` | the dial | `w_dry` | `w_wet` | the sum holds |
|---|---|---|---|---|
| `-1` | `q = 0` | 1 | 0 exactly | dry A, bit-exact |
| `-0.5` | `q = 0.5` | √2⁄2 | √2⁄2 | equal power |
| `0` | `q = 1`, the default | 0 exactly | 1 | the convolution alone |

- **Chain order is fixed:** `conv → DcBlocker → LevelNormalizer → sum → g → SoftClipper`. Only
  `conv` passes through the stages — A reaches the sum unfiltered, which keeps the `p = -1` endpoint
  bit-exact. Blocker-before-normalizer is load-bearing: swapped, the normalizer reads the DC inside
  its envelope and applies the reciprocal gain instead of the tone ratio.
- **A stage that is not installed is not applied at all.** The blocker and clipper come from the
  three-argument constructor (the two-argument one installs neither); the normalizer arrives through
  `installLevelNormalizer` and is asserted present at install time, because it is sized for the hop
  in `prepare`.
- **No gain and no delay of its own.** `wetDelaySamples()` forwards untouched; `latencySamples()`
  currently returns `0` — a hand change the user keeps (2026-12-02), which flattens the declaration
  across a mode switch and leaves it below both engines' own `W` by choice, not by oversight
  (`docs/decisions.md` F-036 records the call, and four `MixEngineTests` legs are red because of it).
  The dry path needs no buffer because the scheduler's pre-fill delays everything it drains, dry
  included. Bypass crossfades rather than reroutes, so it never moves the declared latency.
- **Ramps are in the sample domain:** `setBlendTarget` / `setOutputGainTarget` / `setBypassTarget`
  step once per output sample — 20 ms for blend and gain, 10 ms for bypass, the last step assigning
  the target exactly. A ramp length is milliseconds, never host callbacks. `prepare` and `reset` snap.
  The level targets (`setNormalisationAmountTarget`, `setSilenceFloorTarget`) are deliberately not
  ramped here — the applied gain is already continuous along the hop — and both no-op with no stage
  installed.

## Trace publication

`installTraceSink(TraceSink)` sits beside `installLevelNormalizer` and for the same reason: what a display
reads is *installed from above*, never reached through an accessor into the stage. The sink is a non-owning
borrow of a `container::TraceRing<TraceSnapshot>` the shell owns; an empty sink is the parked state and costs
one null test per hop.

- **One snapshot per published hop, for every processed channel** — `hopIndex`, the channel count, and
  `{envelopeA, envelopeB, envelopeConv, gainDb}` per channel: the four figures the level stage already
  publishes, copied by value into a fixed 144-byte record. The stage's own getters stay the hop thread's; the
  ring is what crosses, and the reader never dereferences a live detector (D-027).
- **Publication needs a stage as well as a sink** — the call is guarded on `levelNormalizer != nullptr` too, so
  a chain with no level stage publishes nothing and the panels say `idle` rather than drawing a flat line that
  reads as a held signal.
- **A fresh record per hop, never a member edited in place**: channels the hop did not write hold the zero the
  snapshot was constructed with, not a previous hop's leftover. `hopIndex` counts published hops and `prepare`
  resets it, so a display can tell a re-prepare from a continuing stream.
- Nothing on this path allocates, blocks or fails: the ring laps its oldest slot rather than refusing the new
  one, and an absent sink is one branch.

## ChannelMap

`ChannelMap::resolve(chA, chB, channelsOut, capacity = kMaxChannels)` answers one question — how
many channels are processed, and which source does each read on each side — once, off the audio
thread. It is the only place the channel rule lives; the gate and the scheduler both consume it and
neither may re-derive it.

Rules in check order: a side broadcasts channel 0 **exactly when it has one channel**; the sides must
agree when both are multi-channel; **a mono main with a wider sidechain consolidates** (one processed
channel, the sidechain as the arithmetic mean of its channels); `channelsOut ≤ max(chA, chB)`, or
exactly 1 once consolidation applies. Fewer outputs select the leading channels.

- **The rule keys on the main bus and is not symmetric** in (`chA`, `chB`): `(1, 4)` is one
  consolidated channel, `(4, 1)` is four broadcast channels.
- **`kConsolidatedSource` (`0xFFFE`)** marks a consolidated B slot. The mean itself is computed by
  `HopScheduler`, which owns the one mono hop it lands in, so nothing in `Dsp`, `Fft` or `Grain`
  reads across channels. It is a source selector, not a flag, and it sits outside every real index
  range — a consumer that treats it as an index fails out of range rather than quietly reading
  channel 0.
- **`kSilentSource` (`0xFFFF`)** marks every B slot when `chB == 0`. A missing sidechain and a mono
  sidechain are different states; collapsing them would turn "no sidechain" into "convolve against
  the dry bus". `chA == 0` is `empty` — A is mandatory.
- **Statuses, not exceptions:** `ok`, `empty`, `asymmetric`, `countMismatch`, `exceedsCapacity`, in
  that precedence, so a gate can report *which* rule rejected a layout. A rejected map is
  value-initialised. `kMaxChannels` is 8, `capacity` above it is clamped, and the ceiling binds the
  **bus** widths — a 9-wide sidechain on a mono main is `exceedsCapacity` even though the fold
  processes one channel.
- **Resolved at prepare time, copied by value onto the audio path:** trivially copyable, 36 bytes at
  the ceiling, both `static_assert`ed, with the shipped mappings pinned in `ChannelMapTests`.

## LayoutGate

`gateLayout(chA, chB, chOut)` answers *may this layout exist* for `isBusesLayoutSupported` and for
the shell's prepare. It calls `resolve` on every path, keeps `resolve`'s status in `rule`, and adds
the two rules the map cannot see: `chA ≤ kMaxMainBusChannels` (2) and `chOut == chA`.

| chA | chB | chOut | verdict | `rule` | processed |
|---|---|---|---|---|---|
| 1 | 0 / 1 | 1 | accepted | ok | 1 |
| 1 | 2…8 | 1 | accepted | ok | 1 (consolidated) |
| 1 | 9 | 1 | refused | exceedsCapacity | 0 |
| 2 | 0 / 1 / 2 | 2 | accepted | ok | 2 |
| 2 | 3…9 | 2 | refused | asymmetric | 0 |
| 3…8 | any | = chA | refused | `resolve`'s answer | 0 |
| any | any | ≠ chA | refused | `resolve`'s answer | 0 |
| 0 | any | any | refused | empty | 0 |
| any | any | 0 | refused | empty | 0 |

- `chB <= chA` is a necessary condition, **not** the decision procedure — read that way it admits 22
  triples this gate refuses. The gate is compared against `resolve`, never against prose.
- The width line is a deferral, not a law: `resolve` takes an 8-wide main today. Opening it is a
  one-constant edit, gated on the revisit triggers in D-021.
- **Count-blind by construction**: every `AudioChannelSet` with the same channel count gets the same
  verdict, named surround and ambisonic sets included. That is not a claim of surround support.
- The answer is 12 bytes, trivially copyable, `static_assert`ed. `processed` is what `configureRings`
  uses as `activeChannels`, so gate and scheduler config cannot disagree.

## ReconfigureKey

Names the configuration a prepared transport was built for, so a re-prepare is earned rather than
assumed: `sampleRate`, `hostBlock`, `channels`, `sidechainChannels`, `outputChannels`, `hop`,
`grainLength`, `irLength`, `mode`, compared by defaulted `operator==`.

- The fields are the ones the rings, the engine and the pre-fill were built from. Blend, gain,
  bypass and the level dials are absent: those move through targets, not geometry.
- **`grainLength` is the post-clamp value** — the shell's `clampGrainLength` maps several dial
  positions onto one running length, and only the running length sizes buffers.
- **Each engine's length is 0 where that engine is not installed** (the `EngineConfig` convention),
  so the IR dial moves without disturbing a grain transport and vice versa (D-047). `mode` is the
  shell's builder axis as a number — Engine never interprets it — and the two separate length
  fields are what stop a grain `8192` → IR `8192` switch reading as already prepared (D-048).
  Because that switch also changes a length, no shell leg can show `mode` is compared at all
  (F-038): `reconfigure: mode alone forces a re-prepare` is its only witness.
- **`maxHostBlock` is not a field** — it is `maxHostBlockFor(hostBlock)`; storing both gives two
  places to disagree.
- Equality only, no policy: allowance is `LayoutGate`'s, consequences are the shell's
  `configureRings`. 40 bytes (`double` + 8 `int`, no tail padding), `static_assert`ed; the shell
  holds it in a `std::optional`, and the refusal path **clears** it, so a configuration that was
  never built can never be "already prepared".

## HopScheduler

Owns the per-channel A and B input rings and the output ring. Per callback: append what arrived,
fire `processHop` only while every input holds a full `H`, then drain exactly the sample count that
arrived. A zero-length callback returns without touching state.

- **Samples out == samples in, always** — including `numSamples == 0`, `< H`, and `> H` (several hops
  in one call). Short delivery asserts rather than padding with zeros.
- **No partial hops**, so behaviour cannot depend on `hostBlock`.
- **A missing sidechain cannot stall the hop clock** — pass `bIn == nullptr`; B is silence at ingest
  and at hop read, and an absent bus is never read as channel 0.
- **`SchedulerConfig` counts sources; `map.channels` counts what is processed.** Rings and hop scratch
  are allocated per *source* on the way in and per *processed* channel on the way out. The two differ
  exactly in the consolidation family, and sizing B scratch by the processed count overflows.
- **Broadcast is a repeated pointer, not a copy** — `prepare` resolves the map into `hopA`/`hopB`
  once and `process` never consults it again.
- **The fold is the only cross-channel read** — a `kConsolidatedSource` B slot sums the `chB` sources
  into one mono hop, scaled once by `1/chB` after the sum, between the B hop-reads and `processHop`.
  It never writes into a source slice and adds no allocation to the callback.
- **`prepare` refuses a map it cannot honour** — a processed count outside `[1, kMaxChannels]` or an
  index naming a ring that does not exist throws `std::invalid_argument` *before* any member moves,
  leaving the previous configuration standing. This is the seam's one place a caller error can be
  reported.
- **Latency lives in the pre-fill** — `prepare` writes `latencySamples` zeros into the output ring,
  which is what makes exact-count delivery possible.

## Capacity bounds

Derived in `prepare`, never guessed at a call site.

| Ring | Bound |
|---|---|
| input (A, B) | `maxHostBlock + hop` — at most `hop - 1` leftover plus one callback |
| output | `latencySamples + maxHostBlock` — pre-fill plus one callback's production |
| hop scratch | `hop * channels` per buffer, contiguous because the Engine contract is |

There are `chA` A rings, `chB` B rings and `map.channels` output rings, with hop scratch split the
same way plus one `hop`-sized fold buffer when the map consolidates. A side narrower than the
processed count therefore costs *less* memory, never a copy. `CircularBuffer` rounds each capacity up
to a power of two — see `src/Container`. A re-prepare at a narrower triple releases the rings it no
longer needs and keeps the hop scratch's high-water capacity.

## Threading

`prepare` allocates and is message-thread/host-thread only. `process` and `reset` allocate nothing,
lock nothing and touch only pre-allocated state. The scheduler borrows the `Engine&`; the shell owns
its lifetime. The mix and level targets are plain members: `processBlock` writes them on the audio
thread, and message-thread writes happen with `suspendProcessing(true)` held, so no lock and no
atomic is needed.

The trace sink follows the same discipline and it is worth naming exactly how far that goes: the sink holds
a raw pointer and is **not** atomic, so it is swapped only while processing is suspended, staged through the
empty state (park → rebuild the ring → re-borrow). The hop path therefore sees either the old sink or the
new one, never a ring half-replaced. The ring itself is SPSC: the hop thread is its only writer, the message
thread its only reader.

## Build and test

```bash
cmake --build build/release --target Engine -j4
./build/release/src/Engine/tests/EngineTests        # scheduler
./build/release/src/Engine/tests/MixEngineTests     # law, stages, ramps, chain order
./build/release/src/Engine/tests/ChannelMapTests    # channel map
./build/release/src/Engine/tests/LayoutGateTests    # layout gate
./build/release/src/Engine/tests/ReconfigureTests   # key + ring accounting
ctest --test-dir build/release -R "channel map" --output-on-failure
ctest --test-dir build/release -R "layout gate" --output-on-failure
ctest --test-dir build/release -R "reconfigure" --output-on-failure
ctest --test-dir build/release -R "publishes" --output-on-failure
```

Five binaries because a test that counts allocations replaces global `operator new`, and a program may
define that once. **Never filter by target name** — `ctest -R EngineTests` selects nothing and exits 0.
Case names carry the prefix: `"channel map"`, `"layout gate"`, `"reconfigure"`, `"level stage runs after"`,
`"publishes"` (the two trace-sink legs, one of which counts allocations on the hop path).
The byte-level claims live in `ReconfigureTests` and run on Linux only: the ledger that weighs them needs every
allocation in the process to come through this shim, which Mach-O's two-level namespace does not give (F-027).
There those three legs report Skipped and the counted legs still run. What the guard does inside a real
`setBusesLayout` is `OfflineRender` §5.19, which needs an `AudioProcessor` and may not define the hook.

## Decisions

D-004, D-010, D-011, D-017, D-018, D-021, D-022, D-027, D-038 (the law's reachable domain is `[-1, 0]`) —
`docs/decisions.md`.
