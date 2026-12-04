# Convolve

Uniform partitioned convolution of one stream against one filter, on the `fft::IFft` seam.
JUCE-light. Mode 2's wet path, and nothing else: it does not know what an IR is, what a snapshot is,
what a mode is, or how many channels exist — the engine that owns it loops channels the way
`GrainConvolutionEngine` does with one scratch set reused across channels.

| Header | Holds |
|---|---|
| `Convolve.hpp` | `convolve::KernelSpectra`, `convolve::UniformPartitionedConvolver` |

## The seam

```cpp
void prepare(int hop, int partitions, const fft::IFft& backend);   // P, K, the F = 2P transform
void reset() noexcept;
KernelSpectra& kernelSlot(int index);                              // 0 active, 1 incoming
void processHop(const float* in, float* out, float weight0, float weight1) noexcept;
int latencySamples() const noexcept;                               // == P
```

Per hop: the frame of the last two partitions (`F = 2P` of contiguous time) is forwarded once into
a delay line of partition spectra; the accumulator sums `(weight0·slot0[k] + weight1·slot1[k]) ·
X[n−1−k]` over the `K` partitions; one inverse; the last `P` of its `2P` samples are emitted.

`KernelSpectra` row `k` holds exactly what `forward` writes for the filter's `k`-th length-`P`
partition zero-padded to `F`, so a filter update is `K` forwards into rows that were sized at
prepare — `row()` is the only write path and it never reallocates.

## Time and gain

`P = H`, `F = 2P` (`D-047`). The kernel's partition `k` pairs with the frame of hop `n−1−k` — one
*behind* the newest, so the inverse's valid half (overlap-save; the first `P` samples carry the
circular wrap and are never read) is the block belonging to hop `n−1`. **That index base is the
latency model**: the emitted stream is the convolution delayed by exactly `P` samples, a delta
kernel reproduces its input shifted by `P`, and a tap at the head of partition `k` moves the
response by `k·P` more. The delta is probed off the hop boundary as well as on it, because `F = 2P`
makes the reversal a conjugate introduces fix `0` and `P` — an aligned delta cannot see correlation
(`F-035`). With `P = H` the figure equals the hop mode 1 declares, so mode 2's wet onset lands on the
dry path.

`multiplyHalfSpectrum` carries no scale and the inverse carries `1/F`, so this class carries none
either — a second factor would cost `20·log10(F)` dB (`F-004`). The wet scalar mode 2 needs is
computed once by whoever owns the filter.

Two kernel slots share one delay line because convolution is linear:

```
α·(X ⊛ H₀) + β·(X ⊛ H₁)  =  X ⊛ (α·H₀ + β·H₁)
```

for every `α, β`, not only `α + β = 1`. The weights are read per hop and never interpreted, so the
whole family of linear mix laws is available to the kernel-update layer above at the cost of one
delay line and one accumulate pass.

## The delay line

`K` rows of `F + 2` floats, capacity rounded up to the power of two and indexed through
`grain::segmentsFor` — this library links `Grain` for `RingSpan` alone, so no caller open-codes a
mask and `Grain` itself does not change. The `K` reads happen **before** the hop's write, because
when the ring holds exactly `K` rows the row being written is the one partition `K−1` reads. Rows
never yet written are silence, which is the entire startup behaviour.

## Threading

`prepare` allocates and throws `std::invalid_argument` on a hop below 2 or not a power of two, on
`partitions < 1`, and on a backend whose size is not `2·hop`. `processHop` and `reset` allocate
nothing, take no lock, throw nothing and know nothing about `hostBlock`. One instance is driven by
one thread; the scratch is per-instance and unsynchronised.

## Build and test

```bash
cmake --build build/release --target Convolve -j4
ctest --test-dir build/release -R "convolve:" --output-on-failure
```

Never `-R Convolve` — a target-named filter matches no case name, prints nothing and exits 0.

Three binaries, all cases prefixed `"convolve: "`: `ConvolveTests` on the `fft::Dft` oracle (the
naive reference bounds the leg split, so equivalence runs at `F ≤ 1024`), `ConvolveEngineJuceTests`
on the platform transform through one shared assertion header (`tests/ConvolveChecks.hpp`), and
`ConvolveAllocTests` for the no-allocation legs — its own binary because a program replaces
`operator new` exactly once, and it proves its counter live before any zero in it means anything
(`F-019`).

## Decisions

D-046 (custom convolver on the seam, none adopted), D-047 (`P = H`, `F = 2P`, `W = P`), F-004 (no
second scale factor), F-035 (an on-grid delta cannot see a conjugate, so the latency leg probes off-grid
too) — `docs/decisions.md`.
