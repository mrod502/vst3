# Decision log — pending decisions

**Scope.** Only entries where action is still owed: decisions accepted and not yet carried out, refusals and
parked options with a live reopen trigger, and named obligations no entry has discharged. A landed decision is
not here — the code, its tests and the package `AGENTS.md` are its specification. The full history (every
D-xxx/F-xxx entry, its figures and its campaigns) is in git: `git log --follow -p docs/decisions.md`. An id
below names that history, not a live entry.

| Id | What stands | Action owed | Reopen / trigger |
|---|---|---|---|
| D-006 licence leg | FFTW (GPLv2+) links into every non-Apple build | Choose the release route **before first distribution** | First distribution |
| D-043 | Spike flattening is a switch; the look-ahead side ships dark | M7 `05` landed the backend (dark side = the `lookAheadHops` seam, not a pipeline); container hand-over discharged 2026-12-16 | the selector milestone (with `OfflineRender` §5.30/§5.31, spent there) |
| D-020 | Normalisation ships per channel; no linked mode | The inter-channel gain-delta figure, then a listen | The figure or the user's listen |
| D-050 | No vendored FFT backend; `02` stands as an option | None while macOS is the primary target | Windows / FFTW-less Linux coverage prioritised |
| D-045 M8 leg | Symmetric mode-2 variant struck, parked in M8 | M8 decides | M8 takes it, or a per-channel IR is asked for |
| D-042 | No intrinsics layer, no xsimd | None | A hop loop a compiler fails to vectorise; a backend swap; a wide main bus |
| D-046 | Mode 2's convolver is custom on the `IFft` seam; no third-party convolver | None | Any third-party convolver proposal |
| — | Nine open rows, three opened at M7 close-out | See **Open obligations** | Various |

## D-006 (licence leg) — FFTW exposure, blocking before first distribution

`JUCE_DSP_USE_SHARED_FFTW=1` is set PUBLIC on non-Apple platforms (`src/FftJuce/CMakeLists.txt`), so FFTW
(GPLv2-or-later) links into every non-Apple build and a linked plugin is a combined work. The Apple path never
touches FFTW. **Choose between a GPL release, an FFTW commercial licence, or a fallback-only binary behind a
build flag — before distributing anything.** The flag is a one-line change in `src/FftJuce/CMakeLists.txt`; its
cost is the engine fallback's 4.8× hop price (git F-042) on hosts with neither vDSP nor FFTW. D-050 leaves the
JUCE adapter compiled in, so the exposure stands whatever macOS ships.

## D-043 — Spike flattening behind a switch; the look-ahead selector is a later milestone

The spike-flattening schedule is a switch and M7 `05` is the **backend behind it, not the switch**. The shipped
case is 0 ms: the movable stages (overlap-add + padding — 4.6 % of the boundary callback at the shipped default,
10.2 % at the `L` = 65536 corner) move inside the emit horizon; no work buys look-ahead and no host-visible
latency figure changes. `05`'s criteria are measured on the 0-latency default; its OfflineRender legs may
exercise the dark look-ahead path only. It adds no parameter, no UI, no `R` change.

`05`'s rulings as implemented: the dark side is one prepare-time seam — `EngineConfig::lookAheadHops`, rejected
non-zero at prepare — and no look-ahead pipeline code exists; one staging ring per channel, grain *k* fully
applied before grain *k+1*, the add drained by the scheduler's per-callback `processPending` step. The dev-host
figures (`05` §10, FFTW): peak relief only where idle callbacks exist — shipped-default hop p99 −0.9…−4.9 % with
mean flat, top corner −9.5 % p99 / −4.0 % mean — while `hostBlock` ≥ `H` pays +1…+3 % (the staging pass has no
idle home), and the JUCE fallback shape shows no default win at all. Byte-identical outputs, no `D-041` flip.

**Pending:** a future milestone exposing a `look-ahead` selector — with its own parameter, UI and decision entry.
Until that entry exists, nothing may expose or enable look-ahead. The container hand-over ran 2026-12-16
(`vstplug_VST3` links; `OfflineRender` and the quick/long sets pass; `PrepareFootprint` restated — the staging
ring is `2L−1` floats per processed channel, exactly the `05` §11 figures, confirmed by allocation size; the
pre-`05` subtraction on that container was not run). `OfflineRender` §5.30/§5.31 carry unspent to the selector
milestone — their guarantees are decided by the unit legs and by `OfflineRender`'s green pass, and a new section
owes its own item and mutation proof.

## D-020 — Normalisation stays per-channel; linking sits behind a measurement

Shipped state: `dsp::LevelNormalizer` decides per channel — `gain = (√(envA · envB) / envConv)^amount`, floor
gate per channel — so a hard-panned or level-asymmetric stereo pair receives different gain on each channel,
and a channel below the −60 dB floor sits at unity while its partner moves by up to ±36 dB. That is image
steering, and it is why a linked option is worth asking about.

**Owed before any linking decision:** the inter-channel gain delta the level stage produces on decorrelated
stereo, per shipped hop. A console harness can produce that delta; it cannot decide audibility, which stays
with a named host — a host-only criterion never counts as measured. Until then: no linked mode, no new
parameter. The entry that changes this one must name the delta it was decided against.

## D-050 — No vendored FFT backend; option `02` stands (refusal, reopenable)

Neither pocketfft nor PFFFT is adopted: macOS always resolves vDSP, and the engine fallback a carried backend
could replace (git F-034) exists only on Windows and FFTW-less Linux. `02` left the running order as an
**option inside M7** — it blocks nothing and is taken up only if Windows / FFTW-less Linux coverage becomes a
priority. The source stays pinned at `2b80f5e8` in the user's untracked store so the option reopens at the cost
of one session — on a fresh clone the store is absent and `FftBackendBench` will not compile (Open obligations);
on reopen,
start from its §12 arms table and git F-044, revisit the decision, do not re-derive it. `02` closes as
*deferred*, never as *done*.

**Never, whichever arm wins:** ship the held-plan pocketfft wrapper unpatched — its `exec` takes one `malloc`
per call through a path the project's `operator new` tripwire cannot see (a false c3).

## D-042 — No intrinsics layer, no xsimd (refusal)

GCC 13 already vectorises every hop loop (alias-versioned); `restrict` changed no measurement; the biggest
linear loop is memory-bandwidth-bound, where intrinsics cannot win (git F-045). **Reopens on:** a host whose
compiler report shows any hop loop *not* vectorised; a backend swap that changes what the loops are fed; a
widened main bus (D-021 B) moving the loops' working set across a cache cliff. The render-digest pins in
`GrainEngineTests` are the standing guard — they fail on a bit, the regression shape a hand-written vector path
brings.

## D-046 — No third-party convolver (refusal)

Mode 2's convolver is custom, on the `fft::IFft` seam; the 2026-11-25 screening adopted none of the candidates.
Re-raising a third-party convolver needs a fresh entry and the AGENTS §8 licence-and-build decision.

## D-045 (M8 leg) — the symmetric mode-2 variant is parked, not refused

Mode 2 is asymmetric: the sidechain snapshot is the IR, A streams — the same one-sound-modulates-the-other
shape mode 1 has. The symmetrized variant (kernel from the main input, output fed by the sidechain) and its
null test were struck from M6 and **parked in M8**. If M8 takes it, it owes the kernel-side normalisation
F-013 left unanswered. Separately: a per-channel IR is the user's call and costs `N ×` the kernel memory plus
an `irLength × chB` parameter grid.

## Open obligations

Rows named as owed by landed entries, each with an answer path outside this repo:

| Row | Owed by | What closes it |
|---|---|---|
| Every row of `docs/host-layout-matrix.md` | D-023 | The layout-report line verbatim from a real host — no host has loaded the plugin; a container answer does not count |
| The reference-machine CPU rows of M7 §7 c1 | D-041 | User-run rows on the reference machines — written up as R1–R3 in `docs/host-layout-matrix.md` §3.1. A container run is a screening gate only: every container figure is an FFTW figure while a release-shaped binary finds the fallback (F-034) |
| Reference-host confirmation of the per-channel cost curve; host-matrix row P5 (surround-bus naming); the wide-bus footprint row | F-043, D-021 B, D-022 C | Reference runs; the wide-bus legs only once a wider main bus is on the table — `kMaxMainBusChannels` stays 2 |
| The `R = 0` latency representation | F-006 | A D-004 policy call between pre-filling `max(R, H−1)` and letting the drain assert tolerate a short first callback; `HopScheduler` cannot drive `R = 0` at `hostBlock < H` today |
| Allocation-shim audit | F-019 | The repo's other six `operator new` shims checked against the `-O3` trap: an untouched `new`/`delete` pair is optimised away and the counter reads zero; control allocations must be sized at runtime |
| `OfflineRender` §5.30 and §5.31 — carried unspent; the M7 container hand-over around them (`vstplug_VST3` link, `OfflineRender` run, `PrepareFootprint` restatement, quick/long sets) discharged 2026-12-16 | D-043 | Spend both at the look-ahead selector milestone, where the same legs can exercise the non-zero seam; a new section owes its own item and mutation proof (`tools/AGENTS.md`) |
| `trace ring: a racing writer cannot tear a record` fails on the screening container — in the full quick set (torn 2, ordering false) and 8/8 in isolation (ordering false) — and on the M7 `04` dev host in both trees | M7 close-out (2026-12-16), `M7-impl-plan/INDEX.md` §4/§11 | An investigation item against `container::TraceRing`, or against the leg's ascending-delivery premise. Pre-M7 code — no M7 commit touches `src/Container` — so a real defect surfaced, not an M7 regression; every quick count from those hosts names this row |
| `FftBackendBench` cannot compile at HEAD: it includes `pocketfft_hdronly.h` from the untracked `${CMAKE_SOURCE_DIR}/pocketfft`, absent from a fresh clone — `make build` is red there | D-050 | A named storage route for the pinned revision (submodule entry or vendored copy with licence text) before `02` reopens; until then `02`'s "reopens at the cost of one session" holds only on hosts still holding the store |
| The `JuceFft.cpp:31` power-of-two guard | F-008 | Convert it to `jassert` — it sits in a JUCE-including TU, so `NDEBUG` compiles it out at `Release` |
