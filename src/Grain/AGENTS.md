# Grain

Mode 1's wet path: windowed grains of A and B, linearly cross-convolved by FFT, overlap-added.
JUCE-light; the transform arrives through `grain::TransformFactory`, so the identical engine runs
against `fft::Dft` and `fft::JuceFft`.

## The seam

`grain::GrainConvolutionEngine final : engine::Engine`. Per hop, per channel:

```
push both → extract both windowed → forward both → multiplyHalfSpectrum → inverse → emitAndStage
```

The staged add is not paid at the boundary: `processPending()` drains it between callbacks and
`processHop` flushes what remains before the next emit reads the slots it covers (M7 `05`, `D-043`).
Two schedule variants ride above that sequence (`D-051`), and neither touches the emit order — a per-channel
emit-then-stage every hop **is** the latency model:

* **Shared B spectrum** (`D-019`, implemented by M7 `04`): one B forward per *distinct* `b[c]` address per hop;
  a slot whose pointer repeats the one already forwarded reuses that spectrum. `spectrumB` is written only by
  the B forward and read only by the multiply, and the first slot's forward precedes every read. Distinct
  pointers run their own forwards — at `(2, 2, 2)` the loop is the five-call path byte-for-byte.
  `transformsExecuted()` / `transformsLastHop()` assert the aliasing instead of assuming it: the count is
  3 per channel, minus one per aliased slot (`F-046`: −15.4 % of a `(2, 1, 2)` hop).
* **Layout-silent B** (`EngineConfig::sidechainPresent == false` — resolved `chB == 0`, `D-002`): the hop runs
  `emitOnly` only — nothing is staged on that layout, so the deferral counters stay 0 from prepare onward;
  the pushes,
  extracts, forwards, multiply and inverse all produce zero from the layout, so they are skipped and the wet
  stream is exact zeros. Decided at prepare, never from samples — a routed sidechain carrying zeros still does
  every transform (a leg pins the counter at 3 per channel; `D-044` stays refused).

`grain::TransformFactory::create(int sizeF)` is the only injection point; the engine cannot build its
own backend, because the JUCE implementation is a separate library.

| Piece | Contract |
|---|---|
| `GrainHistory` | last `L` samples of one signal on one channel; `extractWindowed` writes `dst[0,L) = w[i]·x[t−L+i]` and zeroes `dst[L,F)`. Absolute indices below zero read as silence, so the first grain needs no special case |
| `OlaAccumulator` | emit `H` at head → zero them → advance head by `H` → stage `scale·y[0,2L−1)` at the new head; `applyPending(max)` / `flushPending()` run the add later, ascending slot order, one staged grain at a time, from a staging ring of capacity `F` per channel. **That front order is the latency model**; `staged = applied + pending` holds at every point, `reset()` discards and counts (`elementsDiscarded`). Silent layouts call `emitOnly` and stage nothing |
| `GrainWindow` | periodic Hann `0.5·(1 − cos(2πi/L))`, built in `double`, cast once. `colaSumAtPhase` / `idealColaSum` = `L/(2H)` — the taper `src/LiveIr` conditions an IR snapshot with |
| `RingSpan` | shared power-of-two wrap arithmetic, so no caller open-codes a mask — reused by `src/Convolve` and `src/LiveIr`, each of which links this library for it and changes nothing here |

## Time and gain

A grain starting at `s` is complete at `s+L` and its result sample `j` is emitted at `s+L+j`, so the
**physical wet delay is exactly `L`** and the engine adds nothing beyond it. `latencySamples()`
returns the declared `R ∈ [0, L]` — an independent choice that sets what the host compensates and the
dry-path delay, never this arithmetic. `wetDelaySamples()` reports `L` for diagnostics.

`F = nextPow2(2L−1)`, the linear-convolution length; the accumulator's live span is `2L−1`, which is
what makes `F` a sufficient ring.

Wet gain is `1/C` with `C = L/(2H)`, computed once in `prepare`. That is the whole gain table: the
transform owns `1/F` and every backend factor, so a second factor here would cost `20·log10(F)` dB.
Because `multiplyHalfSpectrum` takes **no conjugate**, the inverse is a convolution of span `2L−1`,
which is what makes the delta anchor exact.

## Threading

`prepare` allocates, builds the transform and throws `std::invalid_argument` on an unusable config
(`L` not a positive multiple of `H`; `R` outside `[0, L]`; non-positive channel capacity).
`processHop` allocates nothing, takes no lock and throws nothing. One instance is driven by one
thread; scratch is one set reused across channels, sized in `prepare` to `F` and `F+2`.

## Build and test

```bash
cmake --build build/release --target Grain -j4
ctest --test-dir build/release -R grain --output-on-failure
```

Two programs run one shared set of assertions (`tests/GrainEngineChecks.hpp`): `GrainTests` on the
`Dft` oracle, `GrainEngineJuceTests` on the platform transform. `GrainEngineTests.cpp` also carries a
hand-built `ManualPipeline`, proven bit-identical to the engine, which lets a test run the same
arithmetic behind a window the engine will never install.

`R = 0` through `HopScheduler` at `hostBlock < H` aborts on an empty output ring, so block-size
invariance runs at `R = H` and `R = 0` is proven at the engine seam.

## Decisions

F-004, F-005, F-006 — `docs/decisions.md`.
