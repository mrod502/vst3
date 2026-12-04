/* M6 item 06's shell-side Catch2 program: the engine axis as a host meets it — the mode dial, the IR-length
   dial, the re-prepare they trigger, the latency the switch must not move, and the preset that has to keep
   every pre-mode file on the engine it was written for.

   Every case name starts with "mode: " because a case name is the only filter this repo has: `ctest -R
   ModeTests` selects nothing and exits 0 (M6 INDEX §3 rule 3). The binary is new rather than more cases in
   `ShellTests` so that `07`, which edits `ShellTests` and `CrossProductTests`, never touches a file this
   item owns (`06` §3-6).

   Nothing here sleeps. A dial move reaches `configureRings` through `parameterChanged` → `triggerAsyncUpdate`
   → `handleAsyncUpdate` (INDEX §3 rule 6), so a leg pokes the parameter, pumps the message thread and reads
   the report's `prepares=`/`skipped=` counters — the same pair §5.21 reads, through the same
   `harness::countersOf`. The pump is under test as much as the re-prepare is: arm 7 moves the re-prepare into
   `parameterChanged` and the counters-then-pump order in these legs is what reddens it.

   `main()` owns the startup the default Catch2 main cannot — the GUI initialiser that makes this thread the
   message thread (F-018), the logger filter that keeps the layout report out of the run's output, and the
   teardown order `Logger::~Logger` asserts on. */

#include <HarnessShell.hpp>

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <vector>

namespace
{
using harness::applyLayout;
using harness::blocksSummingTo;
using harness::choiceIndex;
using harness::configure;
using harness::constantStream;
using harness::countersOf;
using harness::expectDelayedBitExact;
using harness::expectIdentical;
using harness::indexOfHop;
using harness::kDefault;
using harness::kMaxBlock;
using harness::kSampleRate;
using harness::kStereoWithB;
using harness::kTightest;
using harness::makeProcessor;
using harness::noiseStream;
using harness::render;
using harness::renderSwept;
using harness::ReportCounters;
using harness::reportField;
using harness::setBlendDial;
using harness::setChoice;
using harness::Shape;
using harness::shellOf;
using harness::shippedParameterOrder;
using harness::Stream;

/** Runs the re-prepare the dial deferred, and hands back the counters it left behind.

    `parameterChanged` → `triggerAsyncUpdate` has already marked the update pending by the time the poke
    returns; `handleUpdateNowIfNeeded` is JUCE's own flush — it runs the pending `handleAsyncUpdate` on the
    spot and does nothing when nothing is pending, which is the whole shape of the route these legs weigh.
    It is also the only way to drive that route here: `MessageManager::runDispatchLoopUntil` is behind
    JUCE_MODAL_LOOPS_PERMITTED, which is 0 in this build, and a timed wait is what INDEX §3 rule 6 forbids — a
    mode-change leg proves the re-prepare, it does not wait for one. No wall clock enters any verdict below. */
ReportCounters flush(EntangleAudioProcessor &shell)
{
    shell.handleUpdateNowIfNeeded();
    return countersOf(shell.layoutReport());
}

int indexOfIrLength(int length)
{
    for (int index = 0; index < static_cast<int>(EntangleAudioProcessor::irLengthValues.size()); ++index)
        if (EntangleAudioProcessor::irLengthValues[static_cast<std::size_t>(index)] == length)
            return index;
    return -1;
}

bool isAutomatable(juce::AudioProcessor &processor, const juce::String &parameterId)
{
    auto *parameter = shellOf(processor).apvts.getParameter(parameterId);
    return parameter != nullptr && parameter->isAutomatable();
}

/* ------------------------------------------------------------------ dropout */

/** What one switch leaves in the stream, counted over a window that starts at the switch.

    Two figures, because a re-prepare leaves two marks: the output ring's latency pre-fill arrives as
    silence, and the parameter ramps snap onto their targets (D-038), which reads as a sample-to-sample step
    larger than the material makes anywhere else. Both are printed and gated at nothing (`06` §0 E): the
    milestone struck the click criterion and owes the number instead, which `09` collects. */
struct Dropout
{
    int silentSamples = 0;
    int longestSilentRun = 0;
    double peakStep = 0.0;
};

Dropout measureDropout(const Stream &out, int from, int window)
{
    Dropout dropout;
    if (out.empty())
        return dropout;

    const int available = static_cast<int>(out[0].size());
    const int begin = std::max(from, 1);
    const int end = std::min(available, from + window);

    int run = 0;
    for (int i = begin; i < end; ++i)
    {
        const double sample = out[0][static_cast<std::size_t>(i)];
        const double previous = out[0][static_cast<std::size_t>(i - 1)];
        /* Silent is bit-exact zero, not a threshold — both engines' silent windows are exact zeros, so any
           non-zero sample means the output restarted. Written as a magnitude test to stay out of -Wfloat-equal. */
        if (std::abs(sample) <= 0.0)
        {
            ++dropout.silentSamples;
            ++run;
            dropout.longestSilentRun = std::max(dropout.longestSilentRun, run);
        }
        else
        {
            run = 0;
        }
        dropout.peakStep = std::max(dropout.peakStep, std::abs(sample - previous));
    }
    return dropout;
}

/** One transport that switches engine part-way through, on a callback boundary.

    The blocks are exactly one hop each, so the switch lands at `switchAt * hop` with nothing to infer, and
    the re-prepare is driven through the `AsyncUpdater` inside the gesture — the route the product takes, not
    a synchronous shortcut around it. */
struct SwitchedRun
{
    Stream out;
    ReportCounters counters;
    int switchSample = 0;
};

SwitchedRun runSwitched(juce::AudioProcessor &processor, const Stream &a, const Stream &b, int hop,
                        int callbacks, int switchAt, int modeIndexAfter)
{
    const std::vector<int> blocks(static_cast<std::size_t>(callbacks), hop);
    auto &shell = shellOf(processor);
    const int preparedBefore = countersOf(shell.layoutReport()).prepares;
    bool landed = false;

    SwitchedRun run;
    run.switchSample = switchAt * hop;

    run.out = renderSwept(
        processor, a, &b, blocks,
        [&](int callback)
        {
            if (callback != switchAt)
                return;
            if (!setChoice(processor, EntangleAudioProcessor::modeParameterId, modeIndexAfter))
                return;
            flush(shell);
            landed = countersOf(shell.layoutReport()).prepares == preparedBefore + 1;
        });

    INFO("mode switch " << (landed ? "landed" : "DID NOT LAND") << " at callback " << switchAt);
    run.counters = countersOf(shell.layoutReport());
    return run;
}

/** The same material, the same length, no switch: the control the dropout figures are told against, so
    "silent" and "discontinuous" read against what this stream does without a re-prepare rather than against
    a threshold nobody calibrated. */
Stream runUnswitched(juce::AudioProcessor &processor, const Stream &a, const Stream &b, int hop,
                     int callbacks)
{
    const std::vector<int> blocks(static_cast<std::size_t>(callbacks), hop);
    return render(processor, a, &b, blocks);
}

/** Brings the transport up on the mode the row needs, counting the prepares the setup itself caused. */
void setUpMode(juce::AudioProcessor &processor, const Shape &shape, int modeIndex)
{
    auto &shell = shellOf(processor);
    REQUIRE(configure(processor, kStereoWithB, shape));
    if (modeIndex != 0)
    {
        REQUIRE(setChoice(processor, EntangleAudioProcessor::modeParameterId, modeIndex));
        REQUIRE(flush(shell).prepares == 2);
    }
    REQUIRE(setBlendDial(processor, 0.6f));
}
}

TEST_CASE("mode: a mode switch re-prepares exactly once and the record names the engine")
{
    /* C1. The counters are the witness — `prepares` advanced by exactly one, and then not again — and the
       engine's identity is the report's mode word, never a DSP member (INDEX §3 rule 6: no leg reads a
       member to decide whether the switch took). */
    auto processor = makeProcessor();
    auto &shell = shellOf(*processor);
    REQUIRE(configure(*processor, kStereoWithB, kTightest));

    const auto before = countersOf(shell.layoutReport());
    REQUIRE(before.prepares == 1);
    REQUIRE(reportField(shell.layoutReport(), "mode") == "grain");

    /* The route before the result: the poke marks the update pending and re-prepares nothing on the spot.
       Arm 7 — `configureRings` called from `parameterChanged` — reddens this pair before anything below it
       runs, which is where INDEX §3 rule 6's "proves, does not wait" earns its keep. */
    REQUIRE(setChoice(*processor, EntangleAudioProcessor::modeParameterId, 1));
    REQUIRE(shell.isUpdatePending());
    CHECK(countersOf(shell.layoutReport()).prepares == before.prepares);

    const auto switched = flush(shell);
    CHECK(switched.prepares == before.prepares + 1);
    CHECK(switched.skipped == before.skipped);
    CHECK(reportField(shell.layoutReport(), "mode") == "liveir");

    /* The flush consumed the one update it was handed, and nothing re-arms it: a second flush with no new
       arrival — what a running dispatch loop would amount to here — changes neither counter. */
    CHECK_FALSE(shell.isUpdatePending());
    const auto settled = flush(shell);
    CHECK(settled.prepares == switched.prepares);
    CHECK(settled.skipped == switched.skipped);

    /* And back: mode 1 is reachable again, and the way back is another single re-prepare. */
    REQUIRE(setChoice(*processor, EntangleAudioProcessor::modeParameterId, 0));
    CHECK(flush(shell).prepares == settled.prepares + 1);
    CHECK(reportField(shell.layoutReport(), "mode") == "grain");
}

TEST_CASE("mode: a mode move with no rate prepared declines, and the next prepare lands it")
{
    /* `06` §7's risk, run: the dial can move while the host is stopped, and `reconfigureSafely` declines
       when `getSampleRate()` is still 0 — the same degradation the layout path already had, and the same
       recovery: the prepare the host eventually makes builds the mode the dial asks for. The route is the
       one §5.21 C2 walks for the layout, through the same counters. */
    auto processor = makeProcessor();
    auto &shell = shellOf(*processor);
    REQUIRE(applyLayout(*processor, kStereoWithB));
    REQUIRE(processor->getSampleRate() <= 0.0);
    REQUIRE(countersOf(shell.layoutReport()).prepares == 0);

    REQUIRE(setChoice(*processor, EntangleAudioProcessor::modeParameterId, 1));
    REQUIRE(shell.isUpdatePending());
    const auto declined = flush(shell);

    CHECK(declined.prepares == 0);
    CHECK(declined.skipped == 0);

    processor->setRateAndBufferSizeDetails(kSampleRate, kMaxBlock);
    processor->prepareToPlay(kSampleRate, kMaxBlock);
    CHECK(reportField(shell.layoutReport(), "mode") == "liveir");
    CHECK(countersOf(shell.layoutReport()).prepares == 1);
}

TEST_CASE("mode: the declared latency is the hop in both engines and a switch restates it")
{
    /* C2 — D-047 measured in the product, and nothing more than that: no measured-delay assertion (INDEX §5
       forbids it, and mode 2 is where it reads most tempting).
       The second half is what makes "does not move" mean *restated* rather than *left alone*: the declaration
       is parked at a figure no host ever gets, and the switch's prepare has to overwrite it. Arm 8 — skip
       `setLatencySamples` on a mode switch — reddens that leg and nothing else; the control at the end is
       what stops it passing for the wrong reason, because an arrival the guard declines must leave the park
       in place. */
    for (const int hop : EntangleAudioProcessor::hopValues)
    {
        CAPTURE(hop);
        auto processor = makeProcessor();
        auto &shell = shellOf(*processor);
        REQUIRE(configure(*processor, kStereoWithB, Shape{hop, 1024}));
        REQUIRE(processor->getLatencySamples() == hop);

        /* Parked before *every* switch, not just one of them: a mutation that skips the declaration on the
           way into mode 2 would leave the park in place and still read the hop by accident on the way back. */
        processor->setLatencySamples(0);
        REQUIRE(setChoice(*processor, EntangleAudioProcessor::modeParameterId, 1));
        REQUIRE(flush(shell).prepares == 2);
        CHECK(processor->getLatencySamples() == hop);
        CHECK(reportField(shell.layoutReport(), "R") == juce::String(hop));
        CHECK(reportField(shell.layoutReport(), "mode") == "liveir");

        processor->setLatencySamples(0);
        REQUIRE(setChoice(*processor, EntangleAudioProcessor::modeParameterId, 0));
        REQUIRE(flush(shell).prepares == 3);
        CHECK(processor->getLatencySamples() == hop);

        processor->setLatencySamples(0);
        processor->processorLayoutsChanged();
        const auto after = countersOf(shell.layoutReport());
        CHECK(after.prepares == 3);
        CHECK(after.skipped == 1);
        CHECK(processor->getLatencySamples() == 0);
    }
}

TEST_CASE("mode: dry at q = 0 is the main input delayed by R with the live-IR engine installed")
{
    /* C3. The law is untouched, so `q = 0` is dry A whatever stands below it: at p = -1 the wet weight is
       exactly 0.0f and the dry weight exactly 1.0f (`mixLawWeights`'s endpoint pin), which makes the stream
       bit-exact rather than merely close. Both engines are rendered and compared with each other as well as
       with A delayed — "the law does not know the mode" is the claim, and a mode branch inside it (arm 5)
       separates the two streams even where both still look like dry A. */
    const Shape shape = kTightest;
    const int total = 8 * shape.chosen;
    const auto a = noiseStream(2, total, 7370U, 0.3f);
    const auto b = noiseStream(2, total, 7371U, 0.3f);
    const auto plan = blocksSummingTo(total, 0);

    auto grainMode = makeProcessor();
    REQUIRE(configure(*grainMode, kStereoWithB, shape));
    REQUIRE(setBlendDial(*grainMode, 0.0f));
    const auto dryGrain = render(*grainMode, a, &b, plan);

    auto liveIr = makeProcessor();
    auto &liveShell = shellOf(*liveIr);
    REQUIRE(configure(*liveIr, kStereoWithB, shape));
    REQUIRE(setChoice(*liveIr, EntangleAudioProcessor::modeParameterId, 1));
    REQUIRE(flush(liveShell).prepares == 2);
    REQUIRE(setBlendDial(*liveIr, 0.0f));
    const auto dryLive = render(*liveIr, a, &b, plan);

    REQUIRE(reportField(liveShell.layoutReport(), "mode") == "liveir");
    CHECK(expectDelayedBitExact(dryGrain, a, grainMode->getLatencySamples(),
                                "mode: q = 0 on the grain engine is A delayed by R"));
    CHECK(expectDelayedBitExact(dryLive, a, liveIr->getLatencySamples(),
                                "mode: q = 0 on the live-IR engine is A delayed by R"));
    CHECK(expectIdentical(dryLive, dryGrain, "mode: the dry endpoint is the same stream in both modes"));
}

TEST_CASE("mode: grain 8192 to IR 8192 re-prepares, and an arrival that changes nothing still skips")
{
    /* C4 — the trap INDEX §8 entry 11 names, run with the two lengths numerically equal so the only thing
       that can tell the two configurations apart is the mode field. `Lrun` before the switch and `Lir` after
       it are the same number, and the re-prepare happens anyway; drop `mode` from the key and the guard
       reads the switch as already prepared.
       The legs around it are D-047's other limb and D-022 B's mirror: a dial the installed engine never
       reads must not disturb it, and an arrival that changes nothing must still rebuild nothing. */
    auto processor = makeProcessor();
    auto &shell = shellOf(*processor);
    REQUIRE(configure(*processor, kStereoWithB, kDefault));

    /* Move the IR dial to the number the grain dial holds — while the grain engine is still installed. The
       dial is not unread (the AsyncUpdater fired and `configureRings` ran), it is unread *by this engine*:
       the length reaches only the installed one, so the key does not change and the arrival is declined. */
    const int irIndex = indexOfIrLength(kDefault.chosen);
    REQUIRE(irIndex >= 0);
    REQUIRE(setChoice(*processor, EntangleAudioProcessor::irLengthParameterId, irIndex));
    REQUIRE(shell.isUpdatePending());
    const auto afterIrDial = flush(shell);

    /* The route ran and the guard declined it: one arrival more on the skipped side, none on the prepared
       one. A dial that reached the installed engine would read prepares == 2 here instead. */
    CHECK(afterIrDial.prepares == 1);
    CHECK(afterIrDial.skipped == 1);

    const auto before = shell.layoutReport();
    REQUIRE(reportField(before, "mode") == "grain");
    REQUIRE(reportField(before, "Lrun") == "8192");
    REQUIRE(reportField(before, "Lir") == "0");

    REQUIRE(setChoice(*processor, EntangleAudioProcessor::modeParameterId, 1));
    REQUIRE(flush(shell).prepares == 2);

    const auto after = shell.layoutReport();
    const auto switched = countersOf(after);
    INFO("before: " << before.toRawUTF8());
    INFO("after:  " << after.toRawUTF8());
    CHECK(reportField(after, "mode") == "liveir");
    CHECK(reportField(after, "Lir") == "8192");
    CHECK(reportField(after, "Lrun") == "0");
    CHECK(reportField(before, "Lrun") == reportField(after, "Lir"));
    CHECK(switched.prepares == 2);

    /* The same dial read the other way: with the live-IR engine installed it *is* the configuration, so a step
       down the length list earns a prepare. Drop `irLength` from the key (arm 2) and this is the leg that goes
       quiet — a mode 2 transport that stops tracking the only dial that sizes its kernel. */
    const int shorterIr = indexOfIrLength(kDefault.chosen / 2);
    REQUIRE(shorterIr >= 0);
    REQUIRE(setChoice(*processor, EntangleAudioProcessor::irLengthParameterId, shorterIr));
    REQUIRE(flush(shell).prepares == 3);
    CHECK(reportField(shell.layoutReport(), "Lir") == juce::String(kDefault.chosen / 2));

    /* The mirror: the same rate, the same block, the same everything — still skips, so D-022 B's guard
       survives the two extra fields. */
    processor->setRateAndBufferSizeDetails(kSampleRate, kMaxBlock);
    processor->prepareToPlay(kSampleRate, kMaxBlock);
    const auto replayed = countersOf(shell.layoutReport());
    CHECK(replayed.prepares == 3);
    CHECK(replayed.skipped == switched.skipped + 1);
}

TEST_CASE("mode: the two new parameters are appended, and the order a saved preset addresses is unchanged")
{
    /* C5's file-format half, and D-048's preset trap. A saved VST3 preset addresses parameters by **index**, so
       the declaration order is the file format; this leg pins it as the same table §5.22 weighs, from one place
       in the harness. Register either newcomer before `blend` (arm 3) and this case reddens while the round trip
       below stays green — that asymmetry is the difference between a file-format bug and a value bug, so the two
       halves are separate cases rather than sections of one. */
    auto reference = makeProcessor();
    const auto &declared = reference->getParameters();
    const auto &order = shippedParameterOrder();

    REQUIRE(declared.size() == static_cast<int>(order.size()));
    for (std::size_t index = 0; index < order.size(); ++index)
    {
        CAPTURE(index);
        const auto *parameter = dynamic_cast<const juce::RangedAudioParameter *>(
            declared[index]);
        const juce::String id = parameter != nullptr ? parameter->getParameterID()
                                                     : juce::String("<missing>");
        CHECK(id == order[index]);
    }
    /* The two positional choices where a saved preset expects them, and the two newcomers last. */
    CHECK(order[1] == EntangleAudioProcessor::hopParameterId);
    CHECK(order[2] == EntangleAudioProcessor::grainLengthParameterId);
    CHECK(order[7] == EntangleAudioProcessor::modeParameterId);
    CHECK(order[8] == EntangleAudioProcessor::irLengthParameterId);
}

TEST_CASE("mode: the preset round trip carries both new parameters by id, and a file from before the mode axis lands on grain")
{
    /* C5's value half: read into an instance configured differently on purpose, so a load that ignored the file
       would show — the same discipline §5.10's C4 holds its own round trip to. */
    auto writer = makeProcessor();
    REQUIRE(configure(*writer, kStereoWithB, kDefault));
    REQUIRE(setChoice(*writer, EntangleAudioProcessor::modeParameterId, 1));
    REQUIRE(setChoice(*writer, EntangleAudioProcessor::irLengthParameterId, 4));
    juce::MemoryBlock state;
    writer->getStateInformation(state);
    REQUIRE(state.getSize() > 0);

    auto reader = makeProcessor();
    REQUIRE(configure(*reader, kStereoWithB, kTightest));
    reader->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    CHECK(choiceIndex(*reader, EntangleAudioProcessor::modeParameterId) == 1);
    CHECK(choiceIndex(*reader, EntangleAudioProcessor::irLengthParameterId) == 4);
    CHECK(choiceIndex(*reader, EntangleAudioProcessor::hopParameterId) == indexOfHop(kDefault.hop));
    CHECK(choiceIndex(*reader, EntangleAudioProcessor::grainLengthParameterId) == 3);

    /* And a file from before the mode axis existed — the current state minus its last two children, the way
       §5.10 builds its legacy state, with the removals checked because a child that failed to go away makes
       the legacy leg pass while testing the current format. */
    auto legacyState = shellOf(*writer).apvts.copyState();
    const auto irChild = legacyState.getChildWithProperty("id", EntangleAudioProcessor::irLengthParameterId);
    const auto modeChild = legacyState.getChildWithProperty("id", EntangleAudioProcessor::modeParameterId);
    REQUIRE(irChild.isValid());
    REQUIRE(modeChild.isValid());
    const int childrenBefore = legacyState.getNumChildren();
    legacyState.removeChild(legacyState.indexOf(irChild), nullptr);
    legacyState.removeChild(legacyState.indexOf(modeChild), nullptr);
    CHECK(legacyState.getNumChildren() == childrenBefore - 2);

    const auto legacy = legacyState.toXmlString();
    auto beforeMode = makeProcessor();
    REQUIRE(configure(*beforeMode, kStereoWithB, kTightest));
    beforeMode->setStateInformation(legacy.toRawUTF8(), legacy.getNumBytesAsUTF8());
    CHECK(choiceIndex(*beforeMode, EntangleAudioProcessor::modeParameterId) == EntangleAudioProcessor::defaultModeIndex);
    CHECK(choiceIndex(*beforeMode, EntangleAudioProcessor::irLengthParameterId)
          == EntangleAudioProcessor::defaultIrLengthIndex);
    CHECK_FALSE(choiceIndex(*beforeMode, EntangleAudioProcessor::modeParameterId) == 1);
}

TEST_CASE("mode: neither new parameter is automatable, and the automatable ones still are")
{
    /* C6, asserted off the parameter objects rather than off the layout call. The `true` rows are the armed
       control: a JUCE default that flipped, or a check that reads `false` for everything, reddens one of
       these instead of passing quietly. */
    auto processor = makeProcessor();

    struct AutomatableExpectation
    {
        const char *id;
        bool automatable;
        const char *what;
    };
    const std::vector<AutomatableExpectation> expectations{
        {EntangleAudioProcessor::modeParameterId.toRawUTF8(), false, "mode re-prepares, so it is not automatable (D-048)"},
        {EntangleAudioProcessor::irLengthParameterId.toRawUTF8(), false, "IR length re-prepares, so it is not automatable"},
        {EntangleAudioProcessor::hopParameterId.toRawUTF8(), false, "hop was already not automatable"},
        {EntangleAudioProcessor::grainLengthParameterId.toRawUTF8(), false,
         "grain length was already not automatable"},
        {EntangleAudioProcessor::blendParameterId.toRawUTF8(), true, "blend is automatable"},
        {EntangleAudioProcessor::outputGainParameterId.toRawUTF8(), true, "output gain is automatable"},
        {EntangleAudioProcessor::normalisationAmountParameterId.toRawUTF8(), true,
         "normalisation amount is automatable"},
        {EntangleAudioProcessor::silenceFloorParameterId.toRawUTF8(), true,
         "the silence floor is automatable"},
    };

    for (const auto &expectation : expectations)
    {
        CAPTURE(expectation.id);
        INFO(expectation.what);
        CHECK(isAutomatable(*processor, juce::String(expectation.id)) == expectation.automatable);
    }
}

TEST_CASE("mode: the same switch sequence twice gives identical counters and identical streams")
{
    /* C9, both ways. Two fresh processors driven by the same sequence agree sample for sample and counter for
       counter; and the re-prepare is the deferred one — the counters do not move until the pending update is
       flushed, which is the hazard `parameterChanged`'s own comment names and arm 7 mutates. The route check
       is the last block: a poke with no flush leaves the report naming the old engine. */
    const Shape shape = kTightest;
    const int callbacks = 48;
    const int switchAt = callbacks / 3;
    const int total = callbacks * shape.hop;

    const auto a = noiseStream(2, total, 9091U, 0.3f);
    const auto b = noiseStream(2, total, 9092U, 0.3f);

    const auto runOnce = [&]
    {
        auto processor = makeProcessor();
        REQUIRE(configure(*processor, kStereoWithB, shape));
        REQUIRE(setBlendDial(*processor, 0.6f));
        return runSwitched(*processor, a, b, shape.hop, callbacks, switchAt, 1);
    };

    const auto runA = runOnce();
    const auto runB = runOnce();

    CHECK(runA.counters.prepares == 2);
    CHECK(runA.counters.prepares == runB.counters.prepares);
    CHECK(runA.counters.skipped == runB.counters.skipped);
    CHECK(expectIdentical(runA.out, runB.out, "mode: the same switch sequence twice, bit for bit"));

    auto processor = makeProcessor();
    auto &shell = shellOf(*processor);
    REQUIRE(configure(*processor, kStereoWithB, shape));
    REQUIRE(setChoice(*processor, EntangleAudioProcessor::modeParameterId, 1));
    CHECK(countersOf(shell.layoutReport()).prepares == 1);
    CHECK(reportField(shell.layoutReport(), "mode") == "grain");
    REQUIRE(flush(shell).prepares == 2);
    CHECK(reportField(shell.layoutReport(), "mode") == "liveir");
}

TEST_CASE("mode: the dropout across a switch is measured and printed, per hop and per direction")
{
    /* C8 — the figure D-048 owes in place of the click criterion it struck, printed and gated at nothing
       (`06` §0 E; §7's rule that a mode change may not be described as inaudible). Each row is one switch at
       one hop: silent samples, the longest silent run and the largest sample-to-sample step in the window
       after the switch, each beside the same window of the same material with no switch — so the numbers say
       what the re-prepare added, not what the material looks like. `09` collects them.

       The gate at the bottom is the instrument's own control, not a tolerance on the figures above: a probe
       that reports nothing in a window that has nothing would print eight reassuring zeros. */
    const int callbacks = 48;
    const int switchAt = callbacks / 3;

    struct Direction
    {
        const char *name;
        int setupIndex;
        int switchIndex;
    };
    const Direction directions[] = {{"grain->liveir", 0, 1}, {"liveir->grain", 1, 0}};

    std::cout << "       dropout across one engine switch, window 4096 samples from the switch (or the end),"
                 " one host callback per hop:\n"
                 "       hop  direction        silent  longest  peak step   |  control silent  step\n";

    for (const int hop : EntangleAudioProcessor::hopValues)
    {
        const int total = callbacks * hop;
        const auto a = noiseStream(2, total, 424242U, 0.3f);
        const auto b = noiseStream(2, total, 808080U, 0.3f);
        const int window = std::min(4096, total - switchAt * hop);
        const Shape shape{hop, 1024};

        for (const auto &direction : directions)
        {
            auto switched = makeProcessor();
            setUpMode(*switched, shape, direction.setupIndex);
            const auto run = runSwitched(*switched, a, b, hop, callbacks, switchAt,
                                        direction.switchIndex);
            const auto dropout = measureDropout(run.out, run.switchSample, window);

            auto control = makeProcessor();
            setUpMode(*control, shape, direction.setupIndex);
            const auto quiet = runUnswitched(*control, a, b, hop, callbacks);
            const auto baseline = measureDropout(quiet, run.switchSample, window);

            INFO("hop " << hop << " " << direction.name << ": switch at sample " << run.switchSample
                        << ", prepares " << run.counters.prepares);
            CHECK(run.counters.prepares == (direction.setupIndex == 0 ? 2 : 3));

            std::cout << "       " << std::setw(4) << hop << "  " << direction.name << "  " << std::setw(7)
                      << dropout.silentSamples << "  " << std::setw(7) << dropout.longestSilentRun << "  "
                      << std::fixed << std::setprecision(5) << std::setw(9) << dropout.peakStep << "   |  "
                      << std::setw(14) << baseline.silentSamples << "  " << std::setprecision(5)
                      << std::setw(9) << baseline.peakStep << "\n";
        }
    }

    /* The instrument's own control, so a zero in the table above is the switch and not a dead probe: a
       gated stream of 100 samples with one non-zero at index 10 reads 98 silent in a window that starts at
       index 1 — the sample at index 0 is only ever read as the previous value — with the longest run the 89
       after the gap, and a window of white noise has no silent run at all. */
    Stream gated = constantStream(1, 100, 0.0f);
    gated[0][10] = 0.5f;
    const auto probe = measureDropout(gated, 0, 100);
    CHECK(probe.silentSamples == 98);
    CHECK(probe.longestSilentRun == 89);
    CHECK(measureDropout(noiseStream(1, 2048, 515051U, 0.4f), 0, 2048).longestSilentRun == 0);
}

int main(int argc, char **argv)
{
    /* The same startup ShellTests needs and for the same reasons: the APVTS flush timer needs a message
       manager, and constructing one claims this thread as the message thread (F-018) — which is also why the
       filter below is needed, since every prepare on this thread writes a report line. */
    juce::ScopedJuceInitialiser_GUI gui;
    harness::ReportLogFilter logFilter;
    juce::Logger::setCurrentLogger(&logFilter);

    Catch::Session session;
    const int result = session.run(argc, argv);

    /* Logger::~Logger asserts that it is not destroying the installed logger: compiled out in Release,
       fatal in Debug, so the uninstall is unconditional. */
    juce::Logger::setCurrentLogger(nullptr);
    return result;
}
