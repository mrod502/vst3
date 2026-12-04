# LiveIr

Mode 2: the rolling sidechain snapshot, the conditioning that turns one capture into a convolution
kernel, the length list the shell's dial is drawn from, and the engine that runs them. JUCE-light. It
does not know what a mode is or how many channels exist; `engine::MixEngine` decides which engine is
installed and this one drives `src/Convolve` with the kernels built here.

| Header | Holds |
|---|---|
| `SnapshotHistory.hpp` | `liveir::SnapshotHistory` — the last `L_ir` samples of one sidechain stream on one channel |
| `IrConditioner.hpp` | `liveir::IrConditioner` — window → unit-L2 → partition → forward, and the silent-capture counter |
| `IrLengths.hpp` | `irLengthValues`, `defaultIrLength`, `partitionableAt` — the shipped `L_ir` set |
| `LiveIrEngine.hpp` | `liveir::LiveIrEngine` — mode 2's `engine::Engine`: the two delays, the update state machine and the per-hop assembly |

## The capture

`SnapshotHistory` is engine-side by necessity: the scheduler's rings are one host callback plus a hop
and are drained every callback, so nothing upstream retains `L_ir` and a capture cannot be read out of
`HopScheduler`. It is **not** `grain::GrainHistory` — that class documents `sizeF >= 2L-1` because mode
1's extraction feeds a `2L-1` linear convolution, and mode 2 transforms `F = 2P`, one to two orders of
magnitude smaller. Reusing it would mean misusing its precondition, so this library links `Grain` for
`RingSpan` (the wrap), `GrainWindow` (the taper) and `TransformFactory` (the backend injection) and
changes nothing there.

`push` takes exactly `H`; `read` writes the last `L_ir` samples oldest-first. **Absolute indices below
zero read as silence**, which is what makes the first capture after `prepare` need no special case
rather than a warm-up state. The ring is the power of two ≥ `L_ir` — at `L_ir = 98304` that is 131072
slots, the cost of mask indexing (`src/Container` states the same trade).

## The conditioning chain

```
capture → edge window → unit-L2 normalise → partition → forward
```

The order is the decision. Normalising before the window scales something that is not what convolves;
partitioning before the window applies `K` tapers instead of one — leg 1 compares every sample against
the analytic Hann, so an interior boundary shows as a step and a per-partition taper shows as
discontinuity everywhere but the head.

`condition` writes the windowed, normalised taps to a store the **caller** owns, and `refresh`
forwards `count` of them into a kernel slot, returning whether the range reached the last partition.
A rebuild spread across hops must keep one capture's taps while the stream moves on, so the taps
outlive the call; the conditioner keeps no per-channel state, which is what lets one instance serve
every channel in sequence. `build` is the whole chain in one call over its own scratch.

## Gain

Unit L2 is the whole gain convention, and mode 2 has no wet scalar:

```
y[n] = Σ_k h[k]·x[n−k]        Var(y) = Var(x)·‖h‖₂²      ⇒   ‖h‖₂ = 1  ⇒  Var(y) = Var(x)
```

So the convolved stream tracks the input's level by construction and the level stage above needs
nothing mode-specific. **The defeat condition is coherence** — a kernel that correlates with the input
is outside the derivation, and the shipped chain is measured rather than argued there: unit-variance
noise is gated at ±1.5 dB at every `L_ir`, tonal and sparse material are printed and gated at nothing
(M9's listen, not a tolerance to widen). Measured with unit-variance noise as the program material and
`L_ir = 512…98304`: a noise kernel lands within 0.15 dB, a tone kernel +0.70 dB, a click kernel within
0.08 dB.

Mode 1's `1/C` is a different problem and stays in mode 1: it divides a Hann COLA sum, and there is no
COLA sum here. **No second factor anywhere** — `multiplyHalfSpectrum` takes none and the inverse
carries `1/F`, so one more scalar costs `20·log10(F)` dB (`F-004`).

## A capture with no energy

`‖w·x‖₂ = 0` gains nothing and never divides: the taps are left zero, the gain is reported as `1.0`
and `silentKernelCount()` moves. A capture carrying a non-finite sample takes the same path — the
sidechain bus is a system boundary and the hop thread has nothing it can report to. This follows the
level stage's rule for a reading it cannot turn into a gain, and it is a counter on the hop thread
read through an accessor, never a log line.

Withholding a silent capture rather than swapping it in is a policy about *swaps*, so it lives with the
update state machine, not here.

## The engine

```
B ──► SnapshotHistory ──► L_ir capture ──► condition ──► taps ──► refresh ──► incoming slot ─┐
                                                                             active slot ────┤
A ──────────────────────────────────────────────────────────────────► UniformPartitionedConvolver ──► out
```

`LiveIrEngine` is mode 2's `engine::Engine`: per hop, per channel, push `H` of B, step the update
machine, run one hop of A through one convolver at the machine's current weight pair.

* **A build is spread across hops and two kernels meet on one delay line.** The machine below owns
  when a capture is taken, how fast its partitions are forwarded, and what the two weights are.
* **B leads the block it shapes by one hop.** The kernel in force at hop `n` is conditioned from B
  through the end of hop `n`, and the convolver emits hop `n−1`'s block at that hop: in the
  concatenated stream an event at time `t` in A appears at `t + H`. The shell's `R` delay on the
  sidechain path pays for it.
* **The two delays are different members.** `wetDelaySamples()` is `W = P = H` — the convolver puts a
  whole partition in front of its output and no smaller figure is honest — and `latencySamples()` is
  the `R` the shell was configured with, nothing else (D-047). A mode change at the same `R` moves no
  host compensation and no dry-path delay; the wet onset moves relative to the dry by `L − P`, and
  that is what mode 2 is.
* **Kernel state is keyed by channel index, never by pointer address**, so a broadcast side repeating
  one pointer and a consolidated side handing over one mean both get per-channel snapshots and
  kernels. The `L_ir` capture scratch is one set reused across channels in sequence: nothing from one
  channel's pipeline survives into the next, so per-channel scratch is the same arithmetic (arm 8).
  The per-channel *tap* store is the exception — a build outlives the hop its capture was read on, so
  each channel keeps `L_ir` taps and forwards from them (`L_ir` per channel, counted in
  `footprintBytes()`).

## The update machine

`U` and the fade are millisecond figures resolved to whole hops at the rate and hop in force: the
window **down** — a window is a deadline and rounding one up moves it — and the fade **up**, because a
kernel exists only at hop boundaries and the hop that lands past the requested length is the one that
assigns the target.

```
      due                set forwarded              w = 1
Held ─────► Building ─────────────────► Fading ─────────────► Held  (slot indices exchange)
              │
              └─ supersede: a newer capture restarts the build
```

| Figure | Rule |
|---|---|
| `window` | `floor(U·sr/1000/H)`, minimum 1 — hops between deadlines. |
| `r` | `ceil(K / window)` forwards per hop, so `buildHops = ceil(K / r) ≤ window`: a build never outlives the window that asked for it. |
| `fade` | `ceil(fadeMs·sr/1000/H)`, minimum 1. |
| `p` | `max(window, buildHops + fadeHops − 1)` — the period the machine actually keeps, because a deadline inside a fade is deferred. Captures after `n` hops: `1 + (n−1)/p`. |

At 48 kHz with the shipped `U = 100 ms` and `fade = 50 ms`, `p` is 101–111 hops (135–148 ms) at
`H = 64`, 50–55 at 128, 25–27 at 256 and 12–13 at 512: **the dial is the deadline, not the period**,
and the difference is the fade. `r` is `H`-dependent for the same reason — `L_ir = 98304` needs 21
forwards per hop at `H` 64 and 128 and 22 at 256 and 512, where a rounded window says 21 everywhere.

* **The latch freezes the capture.** The deadline hop reads the snapshot and conditions it into the
  channel's tap store once; every forward of that build reads those taps, whatever the sidechain does
  afterwards.
* **A newer capture wins a build in flight** — restart, never queue, because a queue of IRs is a delay
  line of filters. The rows a discarded pass wrote sit in the incoming slot until the restart
  overwrites them, and that slot is read at weight 0 for the whole of a build, so no partial kernel can
  reach a sample. Since `r` keeps every build inside its own window, a deadline can only overtake a
  build that a hold delayed: **supersede is reachable only through `setFrozen`**, and
  `supersededBuildCount()` is the counter that says it happened.
* **A fade is never cut short**, which is what stretches `p`.
* **The flip is an index exchange,** not a copy of `K × (P+1)` floats. The hop that assigns `(0, 1)`
  applies it against the old numbering, then exchanges the slots; the next hop reads `(1, 0)` against
  the new active one. `transitionCount()` moves on that hop.
* **`setFrozen(true)` stops deadlines only** — a build and a fade in flight run out. **Releasing is the
  capture**: the deadline counts as met, so the next hop latches. Frozen means the same kernel and the
  same bytes, not a silent engine.

### The weight law

Two kernel slots and one input-spectrum delay line make the filter per bin `w0·slot0 + w1·slot1`, so
any weight pair is a filter `src/Convolve` can run and the mix identity
`y = α·(a∗h₀) + β·(a∗h₁)` holds to float rounding (05 C1 measures it at 1e-6 absolute).

The law is **equal-power**: with `u = step/fade`, the pair is `(√(1−u), √u)`, applied unrenormalised.
Two unit-L2 kernels of tap-index correlation `ρ` blend to energy `α² + β² + 2αβρ`, so the mid-fade
level deviation is a function of `ρ` and nothing else:

| Material | `ρ` | linear `(1−u, u)` | equal-power `(√(1−u), √u)` |
|---|---|---|---|
| A sidechain that keeps changing (broadband) | ≈ 0 | −3.0 dB | **0.0 dB** |
| A sidechain that repeats (hop-periodic) | +1 | 0.0 dB | +3.0 dB |

`ρ` is a *tap-index* correlation, not a measure of how much the two capture windows overlap in time:
consecutive captures share samples at an index offset `D`, a broadband stream is uncorrelated at any
non-zero `D`, and `ρ` therefore sits at 0 whatever `U` is (measured `−0.0121` at the shipped pair). A
repeating sidechain gives `ρ = 1` at every `U`. No convex pair is flat at both corners; the shipped law
is flat where the sidechain changes and pays for it with a +3 dB bump where it repeats (D-049). A
renormalising blend is refused: only a divisor of `√(α² + β² + 2αβρ)` is flat at both corners — dividing
the pair by its sum lands at the same −3 dB as linear does — and that divisor is a gain coupled to the
figure under measurement, while the level stage downstream is built to answer the level, not to have it
hidden.

## The `L_ir` set

`{4096, 8192, 16384, 32768, 65536, 98304}`, default `16384` (~0.34 s at 48 kHz). A choice list for the
reason `hopValues` and `grainLengthValues` are lists: there is no range to tile, so `F-010`'s quantum
trap has no subject. Every member is a multiple of every shipped hop — `partitionableAt` is the one
rule and a leg asserts it against the shell's four hop sizes, so a member that does not divide fails
at the leg rather than at `prepare`. Sample counts are rate-relative in the same way mode 1's `L` is:
98304 is 2.05 s at 48 kHz and 1.02 s at 96 kHz.

## Threading

`prepare` allocates and throws `std::invalid_argument` on `L_ir <= 0`, a `P` below 2 or not a power of
two, `L_ir` not a multiple of `P`, or a backend that is not `F = 2P` — the one place a configuration
error can still be reported. The engine's `prepare` also refuses a channel capacity below 1 and an `R`
outside `[0, P]`, and every check reads a member before any of them moves one, so a refused call leaves
the configuration that was standing still running. `push`, `read`, `condition`, `refresh` and
`processHop` allocate nothing, take no lock, throw nothing and know nothing about `hostBlock`; a
non-finite sample in B takes the silent-capture path, so the output stays finite. The update setters
(`setFrozen`, `setUpdateIntervalMilliseconds`, `setFadeMilliseconds`) are `noexcept` and allocate
nothing, but they move the members the hop reads, so they belong on the hop thread until the shell's
parameter path puts an atomic in front of them. One instance is driven by one thread; nothing here is
synchronised.

## Build and test

```bash
cmake --build build/release --target LiveIr -j4
ctest --test-dir build/release -R "live ir:" --output-on-failure
```

Never `-R LiveIr` — a target-named filter matches no case name, prints nothing and exits 0.

Three binaries, all cases prefixed `"live ir: "`: `LiveIrTests` on the `fft::Dft` oracle,
`LiveIrJuceTests` on the platform transform through one shared assertion header
(`tests/IrSnapshotChecks.hpp` for the capture and the chain, `tests/IrEngineChecks.hpp` for the
engine's stream legs, `tests/IrUpdateChecks.hpp` for the update machine), and `LiveIrAllocTests` for
the no-allocation legs — its own binary because a program replaces `operator new` exactly once, and it
proves its counter live before any zero in it means anything (`F-019`). The legs that name no backend
run once, in the oracle binary. The engine's stream legs run at `L_ir` the oracle can afford (its cost
per hop is `K` forwards); the platform binary runs the same legs at the shipped lengths. An engine
leg's expectations are computed in the leg from the same capture the engine would have read — never
read back out of the engine (`F-017`).

One case is prefixed `"live ir long: "` — the absolute tap-for-tap check of the kernel that lands at
`L_ir = 98304`, plus the ordering leg at the two lengths the quick set cannot afford. The quick set is
therefore `-E "OfflineRender|long:"`, not `-E "OfflineRender|cross product long"`.

Two traps the update legs record in code: a run shorter than the engine's own history puts a capture's
taps in partitions the delay line has not heard input at yet, so the stream is exactly silent and a
metric over it reads a tie (`F-039`) — warm up past the first whole-length capture, and score only the
stretch where the arms can differ; and an undriven tail is a truncation edge, the loudest thing in a
second-difference metric, so both arms of a comparison run to the same hop count.

## Decisions

D-045 (the sidechain snapshot is the IR), D-047 (`P = H`, `F = 2P`), D-049 (the update machine, the
equal-power law and what it pays for), F-004 (no second scale factor), F-039 (a cold capture is
silent, not quiet) — `docs/decisions.md`.
