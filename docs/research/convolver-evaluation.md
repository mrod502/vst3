# Convolver screening: mode 2's partitioned convolver, build versus adopt

**Screened 2026-11-25** for M6 item `01`. Four candidate implementations read against
`plan/M6-live-ir-mode.md` §5. No benchmark, no integration, no third-party source under `src/` or `tools/`.
**The four `##` sections are the candidates.** Ahead of them: the eight requirements every table is keyed to,
the pins those sections cite, and the grid; behind them, the recommendation and what this record does not settle.

Every licence and behaviour below was read out of the source at the commit in **Pins** on the date above. Nothing is
quoted from memory, from a README's summary of a file, or from a licence-detection tool.

**Outcome: none adopted.** Mode 2's convolver is custom, on the `fft::IFft` seam — `D-046`, discharged by this
document.

### The eight requirements

Numbered in `01` §0 A's order, so a later reader can check coverage against the spec rather than against this file.
R2 and R8 need a candidate running *inside* an engine; the only engine integrable before the choice is made is the
custom convolver this screening exists to dismiss, so those two rows carry their owner's item number instead of a
measurement. No rejection here rests on anything except R1–R8 or M6 §5.

| Row | Requirement | How it is read here |
|---|---|---|
| **R1** | Real-time-safe kernel replacement — no allocation on the audio thread, or a clean double instance | The kernel-set path line by line: what it allocates, what it locks, what it wipes |
| **R2** | Fixed-length kernel replacement at the update rate, CPU per update | Whether a fixed-length in-place update exists at all. **The figure: `04`, `09`** |
| **R3** | Latency equals what the documentation claims | The documented figure, quoted, against what the code can be made to produce. The impulse proof: `04` |
| **R4** | Output independent of `hostBlock` | Does it own its hop, or take the caller's block as its partition? |
| **R5** | Shared kernel spectrum across channels (M4's mono-broadcast case) | One kernel store serving N processed channels, or N copies of it |
| **R6** | Per-sample gain and normalisation conventions | Every factor applied to the kernel between the caller's hand and the output. An undocumented one costs `20·log10(F)` dB (F-004) |
| **R7** | Licence | From the pinned source, naming the file it is written in |
| **R8** | CPU at the baseline configurations | **Not obtainable for a rejected candidate. The figure: `09`** |

### Pins

| Candidate | Upstream | Pin | Branch | Checked |
|---|---|---|---|---|
| **C1a** `chowdsp::ConvolutionEngine` | `Chowdhury-DSP/chowdsp_utils` | `e97b826ef3de0b0fd92b15cb2e286076f678d8b9` | master | 2026-11-25 |
| **C1b** `chowdsp_convolution` | `Chowdhury-DSP/chowdsp_convolution` | `f35640a3b7da37ec8d7ae39a27741e8753592c30` | main | 2026-11-25 |
| ↳ transform dependency `chowdsp_fft` | `Chowdhury-DSP/chowdsp_fft` | `d951429994ef1095fc2bfe9d2573ed6dcfcff44d` | main | 2026-11-25 |
| **C2** `fftconvolver::FFTConvolver` | `HiFi-LoFi/FFTConvolver` | `f2cdeb04c42141d2caec19ca4f137398b2a76b85` | `non-uniform` (the repo's HEAD) | 2026-11-25 |
| **C3** `juce::dsp::Convolution` | the pinned `juce/` submodule | `454fe891acc8204f99f4ef1e3a28c84b1a4da145` — JUCE 9.0.4 (`juce/CMakeLists.txt:37`) | detached | 2026-11-25 |
| **C4** `WDL_ConvolutionEngine` | `justinfrankel/WDL` | `6a67ec5788ca6ee252b19cd8071796db49d763a7` | main | 2026-11-25 |

### The grid — four candidates × eight requirements

`✓` as read · `✗` as read · `~` partly · `→` the row is declined and names the item that produces the figure.
32 cells, none blank. The basis for every verdict is that candidate's section below.

| Candidate | R1 kernel swap | R2 fixed len / per update | R3 latency claim | R4 `hostBlock` | R5 shared spectrum | R6 gain convention | R7 licence | R8 CPU baseline |
|---|---|---|---|---|---|---|---|---|
| **C1a** chowdsp (utils) | ✓ in place, locked swap | → `04`, `09` | ✗ "around a block size" | ✗ block *is* the partition | ✗ per instance | ✗ no stated scale | GPLv3, no permissive option | → `09` |
| **C1b** chowdsp_convolution | ✓ caller-owned storage | → `04`, `09` | ~ exactly `block_size` | ✗ block *is* the partition | ✓ one IR, N channels | ✗ scale behind `void* fft` | BSD-3; dependency unlicensed | → `09` |
| **C2** FFTConvolver | ✗ `init` only, reallocates | → `04`, `09` | ✗ claims 0, not settable | ✓ owns its partition | ✗ mono, per instance | ✓ documented, matches ours | MIT | → `09` |
| **C3** `juce::dsp::Convolution` | ✗ rebuilds the engine off-thread | → `04`, `09` | ✗ documented as an inequality | ✗ partition from `ProcessSpec` | ✗ per channel, 2-ch ceiling | ✗ three factors, one magic | JUCE EULA or AGPLv3 | → `09` |
| **C4** WDL `convoengine` | ✗ reallocates and wipes | → `04`, `09` | ~ exactly `fft_size/2`, needs look-ahead | ~ owns `fft_size/2`, queue-paced | ✓ one impulse serves N | ✗ scale folded into the kernel | zlib-style, per file | → `09` |

## C1 — chowdsp

Two artifacts, both screened, because the overview names one and chowdsp ships the other.
`plan/00-overview.md` lists "chowdsp `ConvolutionEngine`", which is **C1a**. The convolution code chowdsp ships now
is **C1b**, a separate C-ABI library, and C1b is what an adopter would be handed in 2026. A screening that read only
the named artifact would have missed the one candidate that passes R1 and R5, and would have rejected chowdsp for a
licence its current library does not carry.

### C1a — `chowdsp::ConvolutionEngine` (`chowdsp_utils`)

Self-description: "A stripped-back Convolution engine based on `juce::dsp::Convolution` … specifically meant to be
used for linear-phase filters, where the filter might change, but the IR size remains constant"
(`modules/dsp/chowdsp_dsp_utils/Convolution/chowdsp_ConvolutionEngine.h:5-7`). The nearest thing among the four to
what mode 2 wants, and the closest read too — it runs the same algorithm as JUCE's.

| Row | Read | Basis |
|---|---|---|
| R1 | **Passes.** `setNewIR` writes into segment buffers allocated in the constructor and calls nothing that grows them | `chowdsp_ConvolutionEngine.cpp:86-107` — no `updateSegmentsIfNecessary` on that path |
| R1 | The smooth swap the header recommends is a **second engine instance behind a `SpinLock`** | `chowdsp_ConvolutionEngine.h:9-38`; `Convolution/chowdsp_IRTransfer.h:26-28`, `:66` |
| R2 | → `04`, `09` for the figure. All `numSegments` forward transforms run inside the one call, so nothing is spreadable | `chowdsp_ConvolutionEngine.cpp:88-106` |
| R3 | Claims `processSamples` = "processes samples with zero latency" and `processSamplesWithAddedLatency` = "with **(around)** a block size of latency". No getter | `chowdsp_ConvolutionEngine.h:64-68` |
| R4 | **Fails.** The partition is the caller's block: `blockSize = nextPowerOfTwo(maxBlockSize)`, `fftSize = blockSize > 128 ? 2 * blockSize : 4 * blockSize`, and both are `const` — a different callback size means a new object | `chowdsp_ConvolutionEngine.cpp:8-9`; `chowdsp_ConvolutionEngine.h:86-87` |
| R4 | At `blockSize ≤ 128` the transform is `4P`, the input ring triples, and the forward transform runs once per *chunk* of the caller's block | `chowdsp_ConvolutionEngine.cpp:12`, `:123`, `:130` |
| R5 | **Fails.** Kernel spectra are a member of the instance; the documented stereo case is two engines, so the kernel is stored twice | `chowdsp_ConvolutionEngine.h:94`, `:14` |
| R6 | **Fails.** No scale is documented, and the layout is JUCE's repacked half-spectrum with Nyquist parked at `samples[fftSize]` — not `fft::IFft`'s `F + 2` interleaved bins | `chowdsp_ConvolutionEngine.cpp:266-278`, `:290` against `src/Fft/Fft.hpp:6-16` |
| R7 | **GPLv3** — module declaration `license: GPLv3`, module version 2.4.0. The repository licenses each module separately and sells the way out: "If you are making a proprietary or closed source app … please contact chowdsp@gmail.com for non-GPL licensing options" | `modules/dsp/chowdsp_dsp_utils/chowdsp_dsp_utils.h:6`, `:14`; `LICENSE.md:3`, `:5`, `:7` |
| R8 | → `09` for the figure. Not obtainable: C1a was never integrated | — |

**Rejected on R4, R5 and R6.** R4 cannot be argued around: at the shipping default hop of 128
(`src/Entangle/EntangleProcessor.h:84`, `hopValues {64, 128, 256, 512}`) its partition is the callback and its
transform is `4P`, where `D-047` fixes `P = H`, `F = 2P`. The licence is recorded, not used as the reason — R7 says
GPLv3 with no permissive option, which would force the answer to D-006's open distribution row, but the engine fails
the contract before the licence is reached.

### C1b — `chowdsp_convolution` (the library chowdsp ships now)

C ABI, header `chowdsp_convolution.h`, built as a compiled library. The strongest candidate on the two requirements
the others fail, and the one that still cannot be used.

| Row | Read | Basis |
|---|---|---|
| R1 | **Passes, best of the four.** Every object reports the bytes it needs and constructs into caller-owned storage; loading a kernel is a write into storage sized at create | `chowdsp_convolution.h:110`, `:123`, `:205`, `:223`; `chowdsp_convolution.cpp:134-150` |
| R2 | → `04`, `09`. `load_ir` re-derives the segment count from the length handed to it and transforms all of it in the one call; capacity is fixed at create, so a fixed `L_ir` is representable | `chowdsp_convolution.cpp:134-140`, `:113` |
| R3 | Claims zero latency for `process_samples`, and for `process_samples_with_latency` "a added `config->block_size` samples of latency" — the only exact figure any of the four documents, but `block_size` is the caller's block rounded up, so `W = P` holds only where the two coincide | `chowdsp_convolution.h:290-297`; `chowdsp_convolution.cpp:45-49` |
| R4 | **Fails.** `block_size = next_pow2(max_block_size)`; `fft_size = block_size > 128 ? 2 * block_size : 4 * block_size`; the state's segment ring triples at `block_size ≤ 128` | `chowdsp_convolution.cpp:45-49`, `:433`, `:566` |
| R5 | **Passes.** One mono `IR_Uniform`, one process state carrying N channels — "useful for convolving a monophonic IR with multiple channels" | `chowdsp_convolution.h:219`, `:223` |
| R6 | **Fails.** The transform is `chowdsp_fft`, reached through an opaque `void* fft`; no scale is stated at this seam, so whether the inverse carries `1/F` is unreadable from the header and unfixable from the caller | `chowdsp_convolution.h:19-24`; `chowdsp_convolution.cpp:62` |
| R7 | **BSD-3-Clause** (`LICENSE:1-3`, "Copyright (c) 2025, Jatin Chowdhury"). Its transform dependency is a separate question: `chowdsp_fft` carries **no licence file at all** at its pin — the tree is `CMakeLists.txt`, `README.md`, sources, and a copyright block in `chowdsp_fft.h:1-30` whose text is an FFTPACK-derived permission | pins above; `chowdsp_fft` tree listed at `d951429…` |
| R8 | → `09` | — |

**Rejected on R4, R6 and `D-049`'s crossfade shape.** The crossfade point decides it alone:
`Process_Uniform_State` owns `input_data`, `output_data` and `overlap_data` (`chowdsp_convolution.h:39-48`), so two
kernel slots crossfaded means two process states, which means **two input delay lines** — precisely the cost `D-049`
refused when it re-shaped method (a) onto one line. Convolution is linear, so one history against two kernels is the
cheaper and correct shape, and this API cannot express it. R6 compounds it: the transform behind `void* fft` is not
`fft::IFft`, so `02`'s equivalence legs against `fft::Dft` (M6 §5: "Both FFT backends are supported from the first
leg") could not run, and `D-040`'s rule that a cost figure names its FFT engine would be answered by a dependency's
choice rather than ours.

## C2 — `fftconvolver::FFTConvolver`

The only candidate whose transform convention already matches this repository's, and the only one that owns its hop.
Also the only one that cannot change its kernel without reallocating.

| Row | Read | Basis |
|---|---|---|
| R1 | **Fails.** `init()` is the only way to give it a kernel. It `reset()`s — deleting every segment — then `new`s a `SplitComplex` per partition. No in-place path exists in the class | `FFTConvolver.cpp:85` (`init`), `:60-83` (`reset`), `:117`, `:123`; API at `FFTConvolver.h:66`, `:74`, `:79` |
| R1 | Its own real-time claim is true and beside the point: "no allocations … during processing (all necessary allocations and preparations take place during initialization)" — by design, initialization happens once | `FFTConvolver.h:48-52` |
| R2 | → `04`, `09`. The fixed-length premise fails before any measurement: `init` walks the IR back over every sample below `1e-6` and derives `_segCount` from what survives, so a faded capture changes the partition count, the footprint and the per-hop cost on every refresh | `FFTConvolver.cpp:95-99`, `:107` |
| R3 | Claims "The convolver works without 'latency' … the output always is the convolved input for each processing call". Read against `process()`, the claim is honest overlap-add. It is also `W = 0`, and there is no setting to move it | `FFTConvolver.h:44-45`; `FFTConvolver.cpp:147-200` |
| R4 | **Passes.** `_blockSize = NextPowerOf2(blockSize)` at init and `_segSize = 2 * _blockSize`; `process(input, output, len)` takes no block parameter and buffers internally. One caveat for the cost row: the forward transform runs once per partial chunk | `FFTConvolver.cpp:105-106`, `:165` |
| R5 | **Fails.** Mono I/O; `_segments` and `_segmentsIR` are private with no setter, so N channels means N instances and N copies of the kernel spectrum, and no externally computed spectrum can be handed in | `FFTConvolver.h:74`, `:86-87` |
| R6 | **Passes, and matches.** "Complex data is handled in split-complex format … arrays of length (size/2+1) representing bins from DC to Nyquist" and "Output is 'ready to use' (all scaling etc. is already handled internally)" — the same half-spectrum extent and the same normalisation placement as `fft::IFft`. `Sample` is `float` | `AudioFFT.h:35-40`; `Utilities.h:187`; against `src/Fft/Fft.hpp:6-16` |
| R7 | **MIT** (`COPYING.txt:1-3`, reproduced verbatim in `FFTConvolver.h:1-21`). Its `AudioFFT` states the same ("AudioFFT uses the quite liberal MIT license") and notes that linking FFTW3 or Apple Accelerate is the adopter's licence decision | `AudioFFT.h:65`, `:50-56` |
| R8 | → `09` | — |

**Rejected on R1, R2's fixed-length premise, R3 and R5.** `W = 0` is the interesting one: it is not a false claim,
it is a different engine. M6 §7 row 6 asserts `R = W = hop` in both modes and `D-047` fixes `W = P`; a convolver
pinned at zero latency cannot report `P` through `wetDelaySamples()` unless the milestone renegotiates that decision
for an engine whose only advantage is that it does not need a hop — and the hop is already paid, because the
scheduler owns it.

## C3 — `juce::dsp::Convolution`

Reachable with no new dependency, which is exactly why it needed reading. The option an implementer reaches for
first, and the one that would put a thread, a mutex, three gain factors and a whole-engine rebuild inside mode 2.

| Row | Read | Basis |
|---|---|---|
| R1 | **Fails.** A kernel change constructs a *replacement engine*: `setImpulseResponse` → `engine.set(makeEngine())`, and `makeEngine()` builds a new `MultichannelEngine`, which allocates a `ConvolutionEngine` per channel, six `AudioBuffer`s and two `FFT` objects each. Locks on the way in (`std::mutex`) and out (`SpinLock` try-lock) | `juce/modules/juce_dsp/frequency/juce_Convolution.cpp:764`, `:774`, `:785-800`, `:466-471`, `:163`, `:166-170`, `:190`, `:678-695`, `:751` |
| R1 | The rebuild runs on **its own background thread** (`BackgroundMessageQueue : private Thread`, started in the queue's constructor). The header's threading note is explicit that loading in practice means calling from the audio thread, and the caller hands it an `AudioBuffer<float>&&`, so the buffer holding a live snapshot is built wherever the caller stands | `juce_Convolution.cpp:82`, `:144`, `:869`, `:1261`; `juce_Convolution.h:100-105` |
| R2 | → `04`, `09`. There is no fixed-length in-place update; the update *is* the rebuild, and `maxBufferSize` is re-derived from the `ProcessSpec` each time | `juce_Convolution.cpp:795-800` |
| R3 | Claims an inequality, not a figure: "If the requested latency is zero, the actual latency will also be zero. For requested latencies greater than zero, the actual latency will **always at least as large as** the requested latency." The code honours it by snapping — `latency = (required <= 0) ? 0 : jmax(64, nextPowerOfTwo(required))`, then `MultichannelEngine::latency = isZeroDelayIn ? 0 : maxBufferSize`. Reachable set `{0, 2^ceil(max(callback, requested))}` — never "exactly `P`" by request | `juce_Convolution.h:127-135`, `:266-272`; `juce_Convolution.cpp:742`, `:459`, `:795-797` |
| R4 | **Fails.** The partition comes from the spec, not from a configured hop: `maxBufferSize` — the callback size, or its next power of two — is passed as the engine's `maxBlockSize`, whose constructor turns it into `2×` or `4×` | `juce_Convolution.cpp:795-799`, `:161-165`; one forward transform per callback chunk at `:244-251` |
| R5 | **Fails.** `constexpr auto numChannels = 2`; one head engine per channel, each holding its own impulse segments; output channels past the engine's count are copies of channel 0 | `juce_Convolution.cpp:464`, `:476`, `:445-446`, `:534-536` |
| R6 | **Fails, three factors.** `Normalise::yes` scales the IR by `0.125f / sqrt(sumSquaredMagnitude)` — documented only as "optionally normalise the impulse response amplitude"; `Normalise::no` instead applies `originalSampleRate / processSpec.sampleRate`; `Trim::yes` shortens the IR at a −80 dB threshold; `Stereo` and `fixNumChannels` decide what the kernel's channels are at all | `juce_Convolution.cpp:623-628`, `:792`, `:573`, `:553-568`; `juce_Convolution.h:223` |
| R7 | **JUCE End User Licence Agreement or AGPLv3**, per the file header of the pinned submodule | `juce_Convolution.h:5-31`; pin above |
| R8 | → `09` | — |

**Rejected on R1, R4, R5, R6 and M6 §5.** The kernel is the input mode 2 exists to compute — a faded, unit-L2
snapshot of the sidechain at a length the engine declared — and each of those three properties is something C3
changes on the way in. The `0.125` is F-004 raw: a factor inside someone else's function, absent from the header, on
the path between `03`'s normalisation and the output. R1 is decisive beside `D-049`, which closed the worker-thread
question: a kernel path whose implementation *is* a background thread reopens it by adoption.

## C4 — WDL `convoengine`

The non-uniform reference `plan/00-overview.md` lists, read across both of its classes. It gets the partitioning
shape right and the kernel replacement catastrophically wrong.

| Row | Read | Basis |
|---|---|---|
| R1 | **Fails.** `SetImpulse` reallocates the whole kernel store (`imp.Resize`, `zflag.Resize`, `new ImpChannelInfo` when the channel count grows) and sets `m_proc_nch = -1`, so the next `Add()` re-enters its setup branch and re-sizes *and zeroes* every channel's history: allocation and an in-flight state wipe on the processing thread, at every kernel change | `WDL/convoengine.cpp:139`, `:163`, `:168-169`, `:221-222`, `:396`, `:417-427` |
| R2 | → `04`, `09`. Length and transform are both inferred unless forced: the default `fft_size` is the smallest power of two ≥ `2 × impulse_len`, capped at 32768 | `WDL/convoengine.cpp:145-150`, `:198-203` |
| R3 | Claims exactly `fft_size/2` and returns it — with a caveat in the header that decides the API: "this library needs to have lookahead ability in order to process samples. Calling `Add(somevalue)` may produce `Avail() < somevalue`" | `WDL/convoengine.h:94`, `:25`; `WDL/convoengine.cpp:277` |
| R4 | **Partly.** It owns its block — `sz = m_fft_size/2`, consumed in exact units from an internal queue — and `Add` takes any `len`. But the DSP runs *inside* `Avail(want)`, and `m_combinebuf.Resize` sits on that path | `WDL/convoengine.cpp:465`, `:473`, `:477`, `:505-513` |
| R5 | **Passes.** `srcc = ch % m_impdata.GetSize()`: one impulse channel serves every processing channel; a duplicated multi-channel impulse is collapsed back to mono by comparison, and a mono impulse against a stereo pair switches to a pair-packed "2× processing mode" | `WDL/convoengine.cpp:485`, `:152-161`, `:490-497` |
| R6 | **Fails.** `WDL_fft(x, len, isInverse)` documents that the inverse "expects … input scaled by 1.0/len"; the engine satisfies that by folding `scale = 1.0/fft_size` into the **stored kernel**, so a unit-L2 time-domain kernel is not unit-L2 where it lives. Silence is then judged per partition against an absolute threshold on that stored kernel, so how much work a hop does depends on the kernel's level | `WDL/fft.h:60-62`; `WDL/convoengine.cpp:214`, `:241`, `:255-262` |
| R7 | **zlib/libpng-style permissive**, travelling per file: the text is in the source header ("This software is provided 'as-is' … Permission is granted to anyone to use this software for any purpose, including commercial applications"). The repository carries **no top-level licence file** at the pin | `WDL/convoengine.h:1-19`; tree checked at `6a67ec5…` |
| R8 | → `09` | — |

`WDL_ConvolutionEngine_Div` is the non-uniform half (`convoengine.h:151-175`): one `WDL_ConvolutionEngine` per
sub-partition, `new`ed inside its `SetImpulse` (`convoengine.cpp:720`, `:754`), reporting the first sub-engine's
latency (`:786-788`). That is M8's shape, out of scope here, and it inherits the same kernel-replacement behaviour.

**Rejected on R1, R2's fixed-length premise, R3's shape and R6.** `SetImpulse` is not a kernel update, it is a
reconfiguration that discards the engine's state — at a 100 ms refresh that is ten stream resets a second, which is
the discontinuity M6 §7 row 4 exists to bound. The rejection deserves attention because the rest of it is right:
`F = 2P`, latency `P`, one impulse serving N channels.

### Recommendation

Build `convolve::UniformPartitionedConvolver` on `fft::IFft` — `D-046`, which this document discharges rather than
argues. No candidate clears R1–R8 and M6 §5 together, and none could express `D-047`'s `P = H`, `F = 2P` across the
shipped hop set: every JUCE-derived engine (C1a, C1b, C3) derives its partition from the caller's callback and pays
`4P` at `H ≤ 128`, which is the default.

**What the custom engine takes from the candidates, because a screening that copies nothing is a dismissal:**

| Taken from | What | Where it lands |
|---|---|---|
| C4 | `F = 2P`, block `= P`, physical wet delay `= P` — the shape three candidates get wrong | `02`'s partitioning; `04`'s `wetDelaySamples()` |
| C4 | One impulse store indexed by `channel % impulseChannels` | `03`'s kernel store against `ChannelMap`'s broadcast and fold — the mono-broadcast case costs one spectrum set, not N |
| C1b | The contract shape: report the bytes, construct into caller-owned storage, load a kernel as a write into storage already sized | `02`'s `prepare`; `05`'s kernel slots |
| C2 | A scaling statement in the header, next to the layout, before the first implementation | already `src/Fft/Fft.hpp:6-16`; `02` inherits it, `03`'s unit-L2 rides on it |
| C3 | The negative: never let the kernel path resample, trim or re-gain what the caller normalised | `03` owns the one gain convention; nothing between it and the spectral product |

### The licence column, and why the gate never fires

**None adopted.** The overview's rule that every adoption gets a log entry covering licence, version pin, why chosen
and how to remove is never exercised, so nothing here asserts a licence as a project commitment — only as a fact
about a pinned file.

- D-006's "**Blocking before first distribution:** choose between a GPL release, an FFTW commercial licence, or …"
  and `D-040`'s permissive-backend row are **unchanged by this screening**: nothing landed that could answer or
  worsen them.
- F-034's finding — the engine that runs here is FFTW, the engine a release binary finds is the fallback — stays
  **one question for both engines**, not two. Mode 2 reaches its transform through `fft::IFft` as mode 1 does, which
  is a consequence of the recommendation rather than a hope about it.
- Two candidates carry an unresolved licence fact worth recording even though neither is adopted: C1a has no
  permissive option at all (`LICENSE.md:5` sells one), and C1b's transform dependency ships no licence file at its
  pin. A future adoption of either inherits that question with it.

### What reopens this

`D-046` reopens on one event, and this document carries its own defeat condition so a recommendation cannot outlive
its evidence: **`02` measured against M6 §5's contract and failing it** — an allocation inside `processHop`, an
output that moves with `hostBlock`, a spectral product that does not match `fft::Dft`, or a wet delay that is not
`W = P` — with the measured figure written beside this sentence. That is `02`'s legs, named here and not run here.

The two declined columns are the other thing this document does not settle, and neither is a gap in the screening:
CPU per kernel update belongs to `04`, where a kernel update exists, and CPU at the baseline configurations to `09`,
where the engine that ships does. A number for a rejected candidate would measure something nobody integrates.

### Out of scope, stated so it is not mistaken for an omission

No integration, no adapter class, no benchmark, no change to `fft::IFft` or to `grain::TransformFactory`
(`src/Grain/GrainEngine.hpp:23`), no decision about which backend a released bundle ships (`D-040` keeps that the
user's), no wide main bus, no non-uniform convolver or zero-latency head (M7 §4.7, M8), no edit to `src/Grain`,
`src/Engine` or `juce/`. The symmetrized variant is M8's, by `D-045`.
