#include "EntangleProcessor.h"

#include <PanelGeometry.hpp>

namespace
{
/** The report's two gate words. The harness keeps its own mapping and compares this one
    against it field by field, so a report that names a verdict the gate did not return
    reddens a leg rather than quietly describing a layout that is not running. */
const char* gateVerdictText(engine::LayoutVerdict verdict) noexcept
{
    switch (verdict)
    {
        case engine::LayoutVerdict::accepted:
            return "accepted";
        case engine::LayoutVerdict::mainWidth:
            return "mainWidth";
        case engine::LayoutVerdict::mainCountMismatch:
            return "mainCountMismatch";
        case engine::LayoutVerdict::channelRule:
            return "channelRule";
    }
    return "unknown";
}

const char* gateRuleText(engine::ChannelMapStatus status) noexcept
{
    switch (status)
    {
        case engine::ChannelMapStatus::ok:
            return "ok";
        case engine::ChannelMapStatus::empty:
            return "empty";
        case engine::ChannelMapStatus::asymmetric:
            return "asymmetric";
        case engine::ChannelMapStatus::countMismatch:
            return "countMismatch";
        case engine::ChannelMapStatus::exceedsCapacity:
            return "exceedsCapacity";
    }
    return "unknown";
}

/* The report's engine word. Lowercase and unspaced like every other value on the line, because the reader
   splits on spaces: the control's own words are `Grain` and `Live IR` and the record's are these two. */
const char* engineModeText(entangle::EngineMode mode) noexcept
{
    return mode == entangle::EngineMode::LiveIr ? "liveir" : "grain";
}

/* The counters are formatted where the report is read, not where its body was built: a declined arrival
   never reaches refreshLayoutReport, so this is the only outside view of a skipped re-prepare. Callers
   hold layoutReportLock. */
juce::String layoutReportCounters(int prepares, int skipped)
{
    return "entangle layout prepares=" + juce::String(prepares)
           + " skipped=" + juce::String(skipped) + " ";
}
}

void EntangleAudioProcessor::installTracePublication (double sampleRateToUse, int hop)
{
    /* The window is the panels', read here because the shell is the one place both halves are visible
       (AGENTS §8). +1 so a full window always fits rather than lapping itself by one hop at the exact
       boundary; the ring rounds up to a power of two, and its capacity is the figure `traceDepth` reports. */
    const auto hops = sampleRateToUse > 0.0 && hop > 0
                          ? static_cast<std::size_t> (ui::kTraceWindowSeconds * sampleRateToUse
                                                      / static_cast<double> (hop) + 1.0)
                          : 1;

    const juce::ScopedLock scoped (traceLock);

    /* Park, rebuild, re-borrow: the sink is read on the hop path and is not atomic, so the swap is staged
       through the null state rather than pointing at a ring that is half-replaced. */
    engine->installTraceSink ({});
    traceRing = std::make_unique<container::TraceRing<engine::TraceSnapshot>> (hops);
    engine->installTraceSink (engine::TraceSink {traceRing.get()});
}

std::size_t EntangleAudioProcessor::traceWindow (std::span<engine::TraceSnapshot> destination) const
{
    const juce::ScopedLock scoped (traceLock);
    return traceRing != nullptr ? traceRing->peekNewestInto (destination) : 0;
}

bool EntangleAudioProcessor::traceLatest (engine::TraceSnapshot& destination) const
{
    const juce::ScopedLock scoped (traceLock);
    return traceRing != nullptr && traceRing->newest (destination);
}

double EntangleAudioProcessor::traceSecondsPerHop() const noexcept
{
    return engineConfig.sampleRate > 0.0 && engineConfig.hop > 0
               ? static_cast<double> (engineConfig.hop) / engineConfig.sampleRate
               : 0.0;
}

std::size_t EntangleAudioProcessor::traceDepth() const noexcept
{
    const juce::ScopedLock scoped (traceLock);
    return traceRing != nullptr ? traceRing->capacity() : 0;
}

juce::String EntangleAudioProcessor::layoutReport() const
{
    const juce::ScopedLock scoped(layoutReportLock);
    return layoutReportCounters(prepareCount, skippedArrivalCount) + layoutReportBody;
}

/* The one place the report is written (D-023 B): the configuration just built, read back off the live buses
   rather than from `chain`, so a field that disagrees with an accessor is a bug in one of the two. The log
   line goes out only when a message manager exists and this thread is it — `writeToLog` can block. */
void EntangleAudioProcessor::refreshLayoutReport(const engine::LayoutDecision& decision,
                                                 const entangle::ChainConfig& chain,
                                                 double sampleRateToUse, int samplesPerBlock)
{
    auto describeBus = [](const char* name, const juce::AudioProcessor::Bus* bus)
    {
        if (bus == nullptr)
            return juce::String(name) + "=0 " + juce::String(name) + "Name=[none] " + name + "En=0";

        const auto& set = bus->getCurrentLayout();
        return juce::String(name) + "=" + juce::String(set.size())
               + " " + name + "Name=[" + set.getDescription() + "]"
               + " " + name + "En=" + juce::String(bus->isEnabled() ? 1 : 0);
    };

    juce::String body;
    juce::String report;
    {
        const juce::ScopedLock scoped(layoutReportLock);
        ++prepareCount;

        body = "inBuses=" + juce::String(getBusCount(true))
               + " outBuses=" + juce::String(getBusCount(false))
               + " " + describeBus("mainIn", getBus(true, 0))
               + " " + describeBus("side", getBus(true, 1))
               + " " + describeBus("mainOut", getBus(false, 0))
               + " gate=" + gateVerdictText(decision.verdict)
               + "/" + gateRuleText(decision.rule)
               + " processed=" + juce::String(decision.processed)
               + " outCh=" + juce::String(getTotalNumOutputChannels())
               + " rate=" + juce::String(sampleRateToUse)
               + " hop=" + juce::String(chain.hop)
               + " mode=" + juce::String(engineModeText(chain.mode))
               + " Lreq=" + juce::String(requestedGrainLengthSamples())
               + " Lrun=" + juce::String(chain.grainLength)
               + " Lir=" + juce::String(chain.irLength)
               + " R=" + juce::String(getLatencySamples())
               + " block=" + juce::String(samplesPerBlock) + "/"
               + juce::String(chain.maxHostBlock)
               + " sideActive=" + juce::String(sidechainActive ? 1 : 0)
               + " blendEff=" + juce::String(effectiveBlendPosition(), 3);

        layoutReportBody = body;
        report = layoutReportCounters(prepareCount, skippedArrivalCount) + body;
    }

    if (juce::MessageManager::existsAndIsCurrentThread())
        juce::Logger::writeToLog(report);
}
