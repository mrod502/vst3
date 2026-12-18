# CPU budget — `D-041`'s deadline, measured

M7 `01`'s cost table. Every figure carries the four coordinates (§3 rule 4 of the M7 index):
**host** aarch64 Linux container, 4 logical cores, gcc 13.3, `-O3` + LTO, asserts live (`-UNDEBUG`);
**engine** FFTW — `engine: FFTW | method: dlopen(RTLD_NOLOAD) then dlsym | symbol: fftwf_execute_dft_r2c`,
the stub arm's fallback figure beside it where taken; **build type** Release (`NDEBUG` set);
**alone** yes — `ENTANGLE_RUN_ALONE=1`, no other load on the host during the run. Date 2026-12-11.
Source: `tools/CpuBaseline quick` (800 hops per row, callback-bucketed) and
`tools/CpuBaseline stages` (200 `processHop` calls, `ENTANGLE_GRAIN_STAGE_TIMERS=ON`).

This container is a **screening gate, not §7 c1 compliance** (`D-041`): the reference-machine rows are
the user's to run, and a release-shaped binary on a runtime-only host gets the fallback engine (§5).

**No figure in this file is a metric.** Every table is one screening host's observation; hosts differ
materially (the M2/M6 hosts and this container disagree by multiples, in both directions), so nothing
here may be quoted as an acceptance number, a threshold, or a prediction. What transfers across hosts
is *ordering and structure* — which config is more expensive than which, where the cost lives, what
allocates — and each such claim names the hosts it was seen on. Remeasure on the target host before
any verdict.

## 1. Bound configurations — verdicts

Gate (`D-041` limb 1): over **all** callbacks, `max ≤ 1.00×` and `p99 ≤ 0.50×` the host block period.
`% core` is the `processHop`-alone mean against `D-008`'s 25 % report line (limb 2 — reported, not
re-decided).

### Mode 1, 48 kHz

| Config `(L, H)` | (chA, chB, chOut) | hostBlock | hop p50 µs | hop p99 µs | hop max µs | p99 / period | max / period | verdict |
|---|---|---|---|---|---|---|---|---|
| (1024, 512) | (1, 1, 1) | 64 | 26.5 | 26.7 | 40.3 | 2.0 % | 3.0 % | PASS |
| (1024, 512) | (2, 2, 2) | 64 | 52.9 | 57.0 | 85.9 | 4.0 % | 6.4 % | PASS |
| (1024, 512) | (2, 2, 2) | 512 | 55.0 | 60.5 | 74.1 | 0.6 % | 0.7 % | PASS |
| **(8192, 128)** shipped default | (1, 1, 1) | 64 | 240.7 | 280.0 | 333.7 | 20.3 % | 25.0 % | PASS |
| **(8192, 128)** shipped default | (2, 2, 2) | 64 | 485.1 | 699.3 | **1670.9** | 47.8 % | **108.3 %** | **FAIL** |
| **(8192, 128)** shipped default | (2, 2, 2) | 512 | 1939.0 | 2245.6 | 3374.5 | 21.1 % | 31.6 % | PASS |
| (16384, 128) | (1, 1, 1) | 64 | 645.1 | 1000.6 | 1655.0 | 67.4 % | 124.2 % | FAIL |
| (16384, 128) | (2, 2, 2) | 64 | 1307.2 | 1849.8 | 2701.9 | 131.2 % | 202.6 % | FAIL |
| (16384, 128) | (2, 2, 2) | 512 | 5224.8 | 7396.4 | 8232.4 | 69.3 % | 77.2 % | FAIL |
| (65536, 512) top corner | (2, 2, 2) | 512 | 7137.0 | 9537.9 | 10444.4 | 89.4 % | 97.9 % | FAIL |

This container is materially slower than the two hosts `D-041`'s ceiling was set on: the shipped
stereo default passes there (`F-007`: 237 µs spike ÷ 1333 µs period = 17.8 %) and fails here only on
`max` (108 %); `L = 16384` stereo at 64 measured 43.4 % there and 131 % here. The row set and the
verdicts are therefore **screening**: they rank configurations and localize the deadline risk
(stereo hop-boundary callbacks at hostBlock 64 and 96 kHz), and they do not adjudicate c1. The user's
reference runs (§6) do.

### Mode 1, 96 kHz — the deadline tightens from both ends

| Config `(L, H)` | (chA, chB, chOut) | hostBlock | hop p50 µs | p99 / period | max / period | verdict |
|---|---|---|---|---|---|---|
| (16384, 128) | (1, 1, 1) | 64 | 637.7 | 126.1 % | 237.0 % | FAIL |
| (16384, 128) | (2, 2, 2) | 64 | 1284.5 | 262.0 % | 390.9 % | FAIL |
| (16384, 128) | (1, 1, 1) | 512 | 2522.8 | 53.2 % | 71.8 % | FAIL (p99 > 50 %) |
| (16384, 128) | (2, 2, 2) | 512 | 5135.4 | 129.4 % | 133.9 % | FAIL |
| (65536, 512) | (1, 1, 1) | 512 | 3532.2 | 93.2 % | 126.3 % | FAIL |
| (65536, 512) | (2, 2, 2) | 512 | 7030.3 | 176.1 % | 230.2 % | FAIL |

Every 96 kHz row this container can reach fails the limb-1 gate at hostBlock 64 — at 96 kHz the
shipped `L = 16384`-class settings need host block ≥ 256 to have a chance, mirroring what `D-008`
found at 48 kHz for `L = 65536`.

### Mode 2 — duration *and* the rebuild beside it

`D-041`: mode 2's constraint is memory bandwidth and its spike candidate is the `D-049` rebuild
deadline, so each row prints the rebuild schedule with the duration verdict.

| `L_ir`, `H` | (chA, chB, chOut) | hostBlock | hop p99 µs | p99 / period | verdict | rebuild |
|---|---|---|---|---|---|---|
| 16384, 128 | (2, 2, 2) | 64 | 151.7 | 11.4 % | PASS | r=4/hop over 37-hop window; building-hop mean 79.7 µs |
| 16384, 128 | (2, 2, 2) | 512 | 386.3 | 3.6 % | PASS | |
| 16384, 512 | (2, 2, 2) | 64 | 186.9 | 14.0 % | PASS | r=4/hop over 9-hop window |
| 98304, 128 | (2, 2, 2) | 64 | 561.2 | **85.9 % → FAIL** (max 115.9 %) | FAIL | r=22/hop over 9-hop window; building-hop mean 199.6 µs |
| 98304, 128 | (2, 2, 2) | 512 | 386.3 | 3.9 % | PASS | |
| 98304, 512 | (2, 2, 2) | 64 | 659.2 | **89.3 % → FAIL** (max 176.8 %) | FAIL | r=22/hop over 9-hop window |
| 98304, 512 | (2, 2, 2) | 512 | 809.4 | 7.6 % | PASS | |

Mono rows at every mode-2 config PASS (top corner mono: p99 39.5 % / 36.8 % of a 64-sample period).
The mode-2 boundary callback never approaches mode 1's — the hop's FFT is size `2P` against mode 1's
`2L` — and the rebuild, spread per `D-049`, does not create a worse callback than the hop itself
(building hops run ~1.3–2.5× the plain hop mean, under the period everywhere measured).

## 2. Reference-only rows — `D-021 B`'s curve

Processed counts above 2 are unreachable through the shell (`kMaxMainBusChannels = 2`); these rows
are the per-channel cost curve `D-019` and `D-021 B` asked for, not budget rows.

| Config | channels | hop mean µs | slope |
|---|---|---|---|
| (8192, 128) block 64 | 1 → 2 | 245.1 → 509.6 | 2.08× |
| (8192, 128) block 64 | 2 → 4 | 509.6 → 970.4 | 1.90× (reference) |
| (8192, 128) block 64 | 4 → 8 | 970.4 → 2008.6 | 2.07× (reference) |
| (32768, 512) block 64 | 4 → 8 | 6634.8 → 12794.3 | 1.93× (reference) |

The per-channel slope holds at 1.9–2.1× through 8 processed channels at both the shipping shape and
the cache-stressing `L = 32768` shape: no L2/L3 cliff appeared on this host. Axis arm: `(1,8,1)`→1
processes one channel for 242.4 µs against `(2,1,2)`'s 488.0 µs — **2.01× at equal total bus width**,
confirming the sweep (and the curve) is indexed by processed count, not bus width.

## 3. Stage split of the hop (instrumented build, `ENTANGLE_GRAIN_STAGE_TIMERS=ON`)

Per hop, stereo, µs and share of the directly measured `processHop`; sum-check within 10 % at all
three configs (measured −0.1 %, −1.0 %, −0.0 %). FTZ note: the console runs without FTZ; the plugin's
`ScopedNoDenormals` lives in the shell's callback, and the ±0.25-noise inputs pay no denormal cost.

| Stage | shipped (8192, 128) F=16384 | short corner (1024, 512) F=2048 | top corner (65536, 512) F=131072 |
|---|---|---|---|
| push (2 × H) | 0.53 (0.1 %) | 0.41 (0.8 %) | 4.24 (0.1 %) |
| extract + pad × 2 | 11.86 (2.4 %) | 1.25 (2.4 %) | 441.60 (6.0 %) |
| forwards × 2 | 282.44 (57.6 %) | 29.94 (56.5 %) | 3959.34 (53.5 %) |
| multiply | 18.30 (3.7 %) | 2.30 (4.3 %) | 497.61 (6.7 %) |
| inverse | 165.91 (33.8 %) | 17.24 (32.5 %) | 2186.41 (29.5 %) |
| overlap-add | 10.62 (2.2 %) | 1.34 (2.5 %) | 312.49 (4.2 %) |
| **hop direct** | **490.21** | **52.99** | **7404.35** |

The transforms are **89–91 % of the hop at every shape** (`F-042`). Consequences fixed before the
optimising items start: `03`'s linear-loop target is the 2–4 % per-loop share with a 3 % keep
threshold it will mostly not clear; `04`'s ceiling is 1 of 6 transforms ≈ 15 %; `05`'s movable set
(overlap-add + padding, the FFT cannot move without look-ahead) is **4.6 % at the shipped default,
10.2 % at the top corner** — the movable fraction `D-043` is decided against.

## 3.1 B-side geometries of one hop (M7 `04`, `F-046`, `D-051`)

Shipped default (8192, 128), stereo main; medians of 7 interleaved 200-hop batches (`CpuBaseline spectra`),
dev host Pi (aarch64, gcc 12.2, `-O3`, FFTW via a user-local unversioned soname), run alone. `(2, 0, 2)` is
the layout-silent sidechain whose hop runs only emit-and-add. Screening-container leg added 2026-12-16
(`CpuBaseline spectra`, FFTW probed, alone): shared 419.5 against distinct 491.9 µs/hop = **−14.7 %**, silent
0.4 µs/hop, counters 5/6/0 — the shape reproduces; the *before* column stays dev-host only, and the
reference-machine legs stay outstanding (§6).

| B side | transforms/hop before → after | hop µs before → after |
|---|---|---|
| distinct pointers `(2, 2, 2)` | 6 → 6 (control) | 486 → 483 (noise) |
| shared pointer `(2, 1, 2)` | 6 → **5** | 486 → **408 (−15.4 %)** |
| layout-silent `(2, 0, 2)` | 6 → **0** | 479 → **8.2 (−98.3 %, 0.30 % of a core)** |

Before-figures come from the committed engine run with a pre-counter instrument, so its count is by code
(3 per channel); the shared and distinct arms measured equal there — geometry was invisible until `04`.

## 4. Adapter attribution

The forwards/inverse columns include `JuceFft`'s copy-in/copy-out and scale passes (~4 F element
touches per hop per channel) — a vendored backend behind `IFft` removes the copies, not the FFT. The
forwards column also carries FFTW's unaligned plan (`F-034`): JUCE asks for `FFTW_UNALIGNED|ESTIMATE`;
alignment is the second thing a direct backend can buy.

## 5. Engine coverage — the fallback figure

Shipped default `(8192, 128, 2, 2, 2)` hostBlock 64, same host/build, engines named:

| Engine | hop mean µs | `processHop` alone µs |
|---|---|---|
| FFTW (probed: `fftwf_execute_dft_r2c` resolved) | 501.8 | 509.6 |
| JUCE fallback (`LD_LIBRARY_PATH` stub: no candidate symbol resolved) | 2430.8 | 2649.7 |

**A fallback penalty of multiples, at the shipped default** — 4.8× on this container, and the
structural cause is host-independent (`F-034`: the fallback's real-input path runs a full complex
transform of the padded input plus a copy stage). The ratio is host-specific and not a metric; the
*existence* of a multiples-fold gap for a release binary on a runtime-only host is what `D-040`'s
carried backend exists to close. `02`'s candidate does not have to beat FFTW; it has to move the
fallback toward 1 on the hosts that find it.

## 6. Handed over, not run here

The container has no sampling profiler (`perf_event_paranoid=2`, no perf/valgrind) and is not a host.
These belong to the reference machines; the binary and config names are identical to §1 so the tables
compare:

```bash
# macOS — Instruments against the running host, 60 s, while the shipped default plays:
instruments record --attach <DAW-process> --time-limit 60 --template Time System -o m7-01.trace
# Windows — with WPA: wpr -start CPU -start Profile; play the same config; wpr -stop m7-01.etl
# Both: also run the instruments and quote the first lines (host, build, engine — the stub arm with
# the library renamed, per tools/AGENTS.md):
"$R/tools/CpuBaseline"            # sweep + verdicts
"$R/tools/CpuBaseline stages"     # needs -DENTANGLE_GRAIN_STAGE_TIMERS=ON
"$R/tools/PrepareFootprint_artefacts/Release/PrepareFootprint" | head -2
```

## 7. What `01` settles and what stays open

* **`D-021 B`'s cost trigger: settled** — the per-channel curve to 8 processed channels is §2, and it
  is linear within noise (1.9–2.1× per doubling) on this host. The other two triggers **stay open**:
  `D-022 C`'s prepare-time footprint row and `docs/host-layout-matrix.md` row P5 (how hosts name
  surround buses). A wide main is still refused by `kMaxMainBusChannels`; one settled trigger of
  three is not permission to move the constant.
* **`D-019`'s precondition: met** — the curve exists (§2) and the pointer sharing that `04` needs is
  already provided by `HopScheduler::prepare`; `04` implements against the 1-of-6 ceiling.
* **`D-043`: still owed by the user** — the movable fraction it is decided against is measured (§3):
  4.6 % shipped, 10.2 % top corner.
* **§7 c1 on the reference machines: open** — §6 is the handoff; this table is a screening pass.
