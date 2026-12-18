# tools

Harnesses, test programs and measurement instruments. Nothing here ships.

| Target | Kind | What it is |
|---|---|---|
| `EntangleHarnessCore` | static lib, JUCE-light | `Stream`, the sample-rate/block/tolerance constants, the three `Shape`s, 11 seeded generators, the block-plan helpers, the eight metrics |
| `EntangleHarnessShell` | static lib, links `vstplug`; three TUs | the `BusSetup` layouts, the drivers, the render routes, the three expectations with their optional `FailDump`, `writeWav`, `ReportLogFilter`, **the one accepted-layout table** (`acceptedLayouts()` plus the comparison helpers) and **the one parameter-order table** (`shippedParameterOrder()`, §5.22 C6 and the `mode:` positional leg both weigh it — two copies of a file format is the bug the lift exists to prevent). `HarnessShell.cpp` holds the layouts and the drivers, `HarnessShellReference.cpp` the routes that build a chain with no shell in it, `HarnessShellMatrix.cpp` the layout table and the cell models — a subject split under the 500-line rule, not a second copy of anything |
| `EntangleAllocWatch` | INTERFACE | `AllocWatch.hpp` + `entangle_enable_alloc_watch(<target>)`, which appends the one `AllocWatchShim.cpp` to one binary |
| `OfflineRender` | console app, in CTest | renders through the plugin's shared code and prints a numbered section log — one CTest case, not a suite |
| `ShellTests` | Catch2, in CTest | `"harness: "` cases — shell identity, block-plan invariance, the dry path delayed by `R`, generator reproducibility, the failure dump, the tripwire controls, the two run-set patterns' identity; plus `"live ir: "`/`"live ir long: "` — a delta in A through the shell landing on the tap a delta in B wrote, at the dial's shortest `L_ir` and at the shipped pair |
| `CrossProductTests` | Catch2, in CTest | the accepted-layout × callback-plan matrix, run over **both modes** — the mode rides on `MatrixCell`, not on a second table; the quick arm at H = 512 / `L` = 1024 (mode 1) and H = 512 / `L_ir` = 4096 (mode 2), the long arms carrying the `"cross product long: "` prefix at the shipped H = 128 / `L` = 8192 and H = 128 / `L_ir` = 16384 |
| `ModeTests` | Catch2, in CTest | `"mode: "` cases — the engine axis as a host meets it: the mode and IR-length dials, the re-prepare they defer (flushed with `handleUpdateNowIfNeeded`, never a wait), the latency a switch must not move, the dry endpoint under the live-IR engine, the parameter positions a saved preset addresses and their by-id round trip, and the dropout table D-048 owes |
| `UiProbe` | Catch2, in CTest | `"ui: probe: "` — the kit's and the display panels' pixels, sampled from an offscreen `paintEntireComponent` |
| `UiAllocTests` | Catch2, in CTest | `"ui: alloc: "` — allocations inside one paint, as equalities against the same drawing without the kit |
| `CpuBaseline` | console app, **not** in CTest | per-callback cost figures with `D-041` deadline verdicts: sweep over processed {1,2,4,8} × hostBlock {32,64,512} × both modes (`quick`/`long` arms), `stages` for the `F-042` stage split (needs `-DENTANGLE_GRAIN_STAGE_TIMERS=ON`), `row N` to run one sweep row alone, and `spectra` for the `04` B-side geometry table — shared-pointer,
  distinct-pointer and layout-silent hops at the shipped default, medians of interleaved batches with
  transforms/hop printed (`F-046`). The axis arm carries `(2, 0, 2)`, the layout-silent shape, and every
  mode-1 sweep row prints its `transforms executed per processHop`. First lines name host/build/engine; the engine is `fft::JuceFft::engineIdentity()`, forced to `JUCE fallback` by a stub library — `mkdir -p build/<cfg>/fft-stub && cc -shared -o build/<cfg>/fft-stub/libfftw3f.so -xc /dev/null && LD_LIBRARY_PATH=build/<cfg>/fft-stub tools/CpuBaseline` |
| `PrepareFootprint` | console app, **not** in CTest | live bytes per configuration, printed after a host/build-type/engine line |
| `FftBackendBench` | console app, **not** in CTest | `02`'s candidate ladder: `JuceFft` vs pocketfft free `r2c`/`c2r` vs a held `pocketfft_r` plan restated in `IFft` shape, at the shipped `F` set, each row carrying µs/exec, the allocation count of one `forward`+`inverse` pair (`EntangleAllocWatch`, with a runtime-sized control allocation printed first — a fixed-size pair is elided, `F-019`), and the worst relative delta against the baseline engine. The watch sees `operator new` only; what the held-plan `exec` does through the vendor's own allocator it cannot (`F-044`) — the stub-library arm of `CpuBaseline`'s recipe turns the baseline into the fallback |

## Rules

- **The harness is the only place a chain is assembled besides `EngineChain.h`.**
  `EntangleHarnessShell` links `vstplug` and adds no shell `.cpp` of its own, so the shell a leg renders
  and the plugin a VST3 bundle loads are the same object code. Adding a shell source to this archive
  compiles and links green while the harness's copy silently serves instead of the plugin's.
- **One `operator new` replacement per binary.** An allocation-counting program owns the hook alone;
  `entangle_enable_alloc_watch` applied twice to a target is a silent no-op, and what stays a
  duplicate-symbol error is a *second, different* replacement reaching the same link line.
- **New shell legs go in `ShellTests`, `CrossProductTests` or `ModeTests`, not into `OfflineRender`.** A section
  may be migrated out of the monolith only by its own item, with its own mutation proof.
- **Cost and footprint programs are not assertions.** `CpuBaseline` and `PrepareFootprint` print figures
  and exit 0; wall-clock and byte counts on a shared host are not pass/fail signals, which is why they
  stay out of CTest.
- **A second instrument for a second reader goes in `tools/harness/` as a header.** `FontNameTable.hpp`
  reads a face's `name`, `head`, `hhea` and `cmap` tables out of raw bytes, so a leg can weigh what JUCE
  reports (and which glyphs it thinks exist) against what the file says; header-only means it rides the
  harness include path with no archive to update. `LiveIrSchedule.hpp` is the same shape for mode 2: the
  kernel-update machine's `window`/`r`/`buildHops`/`period`/fade weights, restated from `src/LiveIr`'s
  documented rules so a shell-side leg can *predict* where a kernel is heard instead of asking the engine
  where it was (`F-017`). The seam's own restatement for the legs that can reach the engine stays in
  `src/LiveIr/tests/IrUpdateChecks.hpp`.
- **A filtered run that matched nothing exits 0.** Filter on case-name prefixes, never target names:
  `ctest -R OfflineRender` and `ctest -R ShellTests` select zero tests and pass. The two run sets are
  quick = `ctest --test-dir build/<config> -E "OfflineRender|long:"` and long = `ctest --test-dir
  build/<config> -R "OfflineRender|long:"`. The `:` matches the marker at the end of a long prefix
  (`"cross product long: "`, `"live ir long: "`) and not the word *long* inside a quick case, so one rule
  — anything an item marks long by prefix — selects every long arm and nothing else. The naming consequence is
  binding: a long arm is `"<prefix> long: "` and the bare word *long* appears nowhere else in a case name, because a
  pattern that cannot tell a marker from prose will drop the case (F-040). The two patterns partition the registry —
  `ctest -N` gives registered = quick + long — so a run-set change is checked by that arithmetic, not by review.
- **Artefact paths follow the target kind.** `OfflineRender` and `PrepareFootprint` are
  `juce_add_console_app`, so they land in `tools/<Target>_artefacts/Release/<Target>`; `CpuBaseline` is
  `build/<config>/tools/CpuBaseline` and `ShellTests` `build/<config>/tools/harness/tests/ShellTests`.
  Prefer `ctest`, which knows where each went. `ShellTests --dump-wavs` only runs its dump leg when the
  binary is invoked directly, so a `Skipped` line in a CTest run is the honest state.

## Build and test

```bash
R="${BUILD_ROOT:-build}/release"
cmake --build "$R" --target OfflineRender ShellTests CrossProductTests ModeTests -j4
ctest --test-dir "$R" -R OfflineRender --output-on-failure
ctest --test-dir "$R" -E "OfflineRender|long:" --output-on-failure
ctest --test-dir "$R" -R "OfflineRender|long:" --output-on-failure
"$R/tools/PrepareFootprint_artefacts/Release/PrepareFootprint"
```

`OfflineRender`'s sections: §5.1–§5.18 the DSP and lifecycle anchors, §5.19 the re-prepare guard inside
a real `setBusesLayout`, §5.20 the channel matrix, §5.21 the layout report, §5.22 the editor shell,
§5.23 the two display panels and the publication behind them — a snapshot against the level stage's own
getters on a transport that has stopped, the window the shell sized at prepare, the derived axes, the
spread figure recorded rather than judged, `idle`, the counted half of a quiet tick, the three
components in the cells `03` left empty, and the words no trace crosses — the M11 `03` ink pads, fed
bands that cross every word row, sampled for trace tint, emptiness and field containment; their
per-pixel blend legality is `UiProbe`'s leg at the same figures.

**§5.22 is where the sheet's words are decided**, in three of its legs. *C1 measures every word against the room
the `paint()` gives it* — 75 rows at 595, 1190 and 2380 px: the six `ui::Text`, four bar labels and their values,
three rotated captions, two choice-bar items, the meter's number — through `ui::Theme::measureText`, the same
`GlyphArrangement` route the paint takes, gated at **zero** deficit. Room is never the component's own rect: a
rotated caption's is `ui::RotatedPlacement::extentPx`, a bar label's is the label column, a value's is the body less
the inset; vertically it is `ui::stackReservePx` (first line's ink plus one unrounded pitch per extra line) against
the reserve the placer handed the box. The same section prints the squeeze each role asked for against the scale the
font carries, and the digit pairs (`1024` against `8192`) both pitched and unpitched. *C9 walks the words*: the
blend, grain and layout sentences against the strings that write them, then the naming table — every control's own
word, and the rule that no control ships unnamed. *The face row* prints each embedded face's PostScript name
(`nameID 6`, read out of the bytes with `tools/harness/FontNameTable.hpp`, because JUCE reports the typographic pair
instead), cap/x/hhea per em against what draws, the ten digit advances, and per role the cap against the figure the
previous face produced (F-030, D-037).

*The dial's legs are the blend's, and D-038 re-asked all four against a `proportional` dial.* C2 asserts the
`blend` control is the proportional one; C3 counts the pixels no *pair* of tokens can make and requires every one
of them on the live dial — the wedge's antialiased edge over the face over the sheet — with none on the inert one;
C5 walks `q ∈ {0, 0.25, 0.5, 0.75, 1}` requiring a sweep within 0.001 turn of `q`, fill strictly growing, **zero**
`ink` inside the disc at every position and a plain `track` face at `q = 0`; C9 compares the readout's sentences
verbatim, the no-sidechain pin clause included. The blend value any leg writes goes through
`harness::setBlendDial`, which fails the run on a figure outside `[0, 1]` rather than letting a leftover `p` read
as a legal `q`.
§5.21 swaps the installed `juce::Logger` for a counting one, so it runs last and `main()` filters the
log to keep the other sections' output byte-identical between runs.
