#include "HarnessShell.hpp"

#include <cmath>

namespace harness
{

/* juce::AudioChannelSet is not a literal type, so these are const rather than constexpr. */
const BusSetup kStereoWithB{"stereo-with-b", juce::AudioChannelSet::stereo(), true,
                            juce::AudioChannelSet::stereo()};
const BusSetup kStereoNoB{"stereo-no-b", juce::AudioChannelSet::stereo(), false,
                          juce::AudioChannelSet::stereo()};
const BusSetup kMonoNoB{"mono-no-b", juce::AudioChannelSet::mono(), false,
                        juce::AudioChannelSet::stereo()};
/* The family D-021 A makes host-selectable: a mono main whose sidechain is wider than the main, which
   resolves to one consolidated channel. Stereo here reproduces the shape §5.17 measures through the
   builder; the 8-wide variant is the ceiling, and the only one no leg could reach before this item. */
const BusSetup kMonoWithB{"mono-with-b", juce::AudioChannelSet::mono(), true,
                          juce::AudioChannelSet::stereo()};
const BusSetup kMonoWithEightB{"mono-with-8-b", juce::AudioChannelSet::mono(), true,
                               juce::AudioChannelSet::discreteChannels(8)};
/* The four layouts no leg above used: the whole broadcast family — the mono main with one sidechain
   channel and the stereo main with one — and two of the consolidated widths the matrix samples (odd
   non-dyadic 1/3 and 1/5; 2 and 8 are sampled above). Callers read them through their own cell table,
   which carries the expected mapping next to each. */
const BusSetup kMonoWithMonoB{"mono-with-1-b", juce::AudioChannelSet::mono(), true,
                              juce::AudioChannelSet::mono()};
const BusSetup kStereoWithMonoB{"stereo-with-1-b", juce::AudioChannelSet::stereo(), true,
                                juce::AudioChannelSet::mono()};
const BusSetup kMonoWithThreeB{"mono-with-3-b", juce::AudioChannelSet::mono(), true,
                               juce::AudioChannelSet::discreteChannels(3)};
const BusSetup kMonoWithFiveB{"mono-with-5-b", juce::AudioChannelSet::mono(), true,
                              juce::AudioChannelSet::discreteChannels(5)};
/* The three widths that take the accepted set to twelve triples: 4 is the second dyadic reciprocal, 6
   and 7 the second pair of non-dyadic ones, and 7 is the widest sidechain that is neither the ceiling
   nor sampled above. */
const BusSetup kMonoWithFourB{"mono-with-4-b", juce::AudioChannelSet::mono(), true,
                              juce::AudioChannelSet::discreteChannels(4)};
const BusSetup kMonoWithSixB{"mono-with-6-b", juce::AudioChannelSet::mono(), true,
                             juce::AudioChannelSet::discreteChannels(6)};
const BusSetup kMonoWithSevenB{"mono-with-7-b", juce::AudioChannelSet::mono(), true,
                               juce::AudioChannelSet::discreteChannels(7)};

std::unique_ptr<juce::AudioProcessor> makeProcessor()
{
    return std::unique_ptr<juce::AudioProcessor>(createPluginFilter());
}

EntangleAudioProcessor &shellOf(juce::AudioProcessor &processor)
{
    return static_cast<EntangleAudioProcessor &>(processor);
}

int indexOfHop(int hop)
{
    for (int index = 0; index < static_cast<int>(EntangleAudioProcessor::hopValues.size()); ++index)
        if (EntangleAudioProcessor::hopValues[static_cast<std::size_t>(index)] == hop)
            return index;
    return -1;
}

int indexOfLength(int length)
{
    for (int index = 0; index < static_cast<int>(EntangleAudioProcessor::grainLengthValues.size());
         ++index)
        if (EntangleAudioProcessor::grainLengthValues[static_cast<std::size_t>(index)] == length)
            return index;
    return -1;
}

bool setChoice(juce::AudioProcessor &processor, const juce::String &parameterId, int index)
{
    auto *choice = dynamic_cast<juce::AudioParameterChoice *>(
        shellOf(processor).apvts.getParameter(parameterId));
    if (choice == nullptr)
    {
        std::cout << "  FAIL no choice parameter named " << parameterId << "\n";
        return false;
    }
    *choice = index; ///< notifies the host, exactly as a host poke would
    return true;
}

bool setFloat(juce::AudioProcessor &processor, const juce::String &parameterId, float value)
{
    return setParameter<juce::AudioParameterFloat>(processor, parameterId, value, "float");
}

bool setBool(juce::AudioProcessor &processor, const juce::String &parameterId, bool value)
{
    return setParameter<juce::AudioParameterBool>(processor, parameterId, value, "bool");
}

/** The parameter's denormalised value straight out of the APVTS, for a leg that has to compare what
    a state load produced rather than what a render sounded like. */
float parameterValue(juce::AudioProcessor &processor, const juce::String &parameterId)
{
    auto *raw = shellOf(processor).apvts.getRawParameterValue(parameterId);
    return raw != nullptr ? raw->load() : std::numeric_limits<float>::quiet_NaN();
}

int choiceIndex(juce::AudioProcessor &processor, const juce::String &parameterId)
{
    auto *choice = dynamic_cast<juce::AudioParameterChoice *>(
        shellOf(processor).apvts.getParameter(parameterId));
    return choice != nullptr ? choice->getIndex() : -1;
}

/* The declaration order of makeLayout(), spelled from the ids so a rename moves it and a reorder does not.
   The first two choices are what a saved preset indexes by, so this list is the file format; mode and
   IR length arrive at the end, which is the only place an appended parameter can arrive (INDEX §3 rule 5). */
const std::vector<juce::String> &shippedParameterOrder()
{
    static const std::vector<juce::String> order {
        EntangleAudioProcessor::blendParameterId,
        EntangleAudioProcessor::hopParameterId,
        EntangleAudioProcessor::grainLengthParameterId,
        EntangleAudioProcessor::outputGainParameterId,
        EntangleAudioProcessor::bypassParameterId,
        EntangleAudioProcessor::normalisationAmountParameterId,
        EntangleAudioProcessor::silenceFloorParameterId,
        EntangleAudioProcessor::modeParameterId,
        EntangleAudioProcessor::irLengthParameterId};
    return order;
}

juce::String reportField(const juce::String &report, const juce::String &key)
{
    const auto padded = " " + report + " ";
    const auto at = padded.indexOf(" " + key + "=");
    if (at < 0)
        return {};

    const auto value = padded.substring(at + key.length() + 2);
    if (!value.startsWith("["))
        return value.upToFirstOccurrenceOf(" ", false, false);

    const auto close = value.indexOf("]");
    return close < 0 ? value : value.substring(0, close + 1);
}

ReportCounters countersOf(const juce::String &report)
{
    return {reportField(report, "prepares").getIntValue(),
            reportField(report, "skipped").getIntValue()};
}

bool applyLayout(juce::AudioProcessor &processor, const BusSetup &bus)
{
    auto layout = processor.getBusesLayout();
    layout.getChannelSet(true, 0) = bus.mainSet;
    layout.getChannelSet(false, 0) = bus.mainSet;
    layout.getChannelSet(true, 1) =
        bus.withSidechain ? bus.sideSet : juce::AudioChannelSet::disabled();
    if (!processor.setBusesLayout(layout))
    {
        std::cout << "FAIL " << bus.name << ": layout rejected\n";
        return false;
    }
    return true;
}

bool configure(juce::AudioProcessor &processor, const BusSetup &bus, const Shape &shape,
               entangle::EngineMode mode, int irLength)
{
    if (!applyLayout(processor, bus))
        return false;
    if (!setChoice(processor, EntangleAudioProcessor::hopParameterId, indexOfHop(shape.hop)))
        return false;
    if (!setChoice(processor, EntangleAudioProcessor::grainLengthParameterId,
                   indexOfLength(shape.chosen)))
        return false;
    /* Both dials before the prepare, which is where `configureRings` reads them and the only place an engine is
       installed (D-048). A grain cell leaves the IR dial alone: it sizes nothing there, and writing it would
       move a figure a mode-1 leg never asked about. */
    if (mode != entangle::EngineMode::Grain)
    {
        if (!setChoice(processor, EntangleAudioProcessor::modeParameterId,
                       static_cast<int>(mode)))
            return false;
        int irIndex = -1;
        for (int index = 0; index < static_cast<int>(EntangleAudioProcessor::irLengthValues.size()); ++index)
            if (EntangleAudioProcessor::irLengthValues[static_cast<std::size_t>(index)] == irLength)
                irIndex = index;
        if (irIndex < 0)
        {
            std::cout << "FAIL no IR length " << irLength << " on the dial\n";
            return false;
        }
        if (!setChoice(processor, EntangleAudioProcessor::irLengthParameterId, irIndex))
            return false;
    }

    processor.setRateAndBufferSizeDetails(kSampleRate, kMaxBlock);
    processor.prepareToPlay(kSampleRate, kMaxBlock);
    return true;
}

Stream render(juce::AudioProcessor &processor, const Stream &in, const Stream *sideIn,
              const std::vector<int> &blocks)
{
    return renderSwept(processor, in, sideIn, blocks, [](int) {});
}

namespace
{
/** A leg label is not a file name: labels carry parentheses, commas and spaces. */
juce::String dumpFileName(const char *label)
{
    juce::String name;
    for (const char *c = label; *c != '\0'; ++c)
    {
        const bool word = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z')
                          || (*c >= '0' && *c <= '9');
        name += word ? *c : '-';
    }
    return name;
}

/** The one place a failing expectation writes its evidence, so every hook behaves alike: one file per red leg
    named after the leg, never one per differing sample, and nothing at all when the run did not ask for audio. */
bool dumped(const char *what, FailDump dump, const Stream &offending)
{
    if (dump.directory != nullptr)
    {
        const juce::File target = dump.directory->getChildFile(dumpFileName(what) + ".wav");
        if (writeWav(target, offending))
            std::cout << "       wrote " << target.getFullPathName().toRawUTF8() << "\n";
    }
    return false;
}
}

bool expectIdentical(const Stream &got, const Stream &want, const char *what, FailDump dump)
{
    if (got.size() != want.size())
    {
        std::cout << "  FAIL " << what << ": " << got.size() << " channels vs " << want.size()
                  << "\n";
        return dumped(what, dump, got);
    }
    for (std::size_t channel = 0; channel < got.size(); ++channel)
    {
        if (got[channel].size() != want[channel].size())
        {
            std::cout << "  FAIL " << what << ": ch" << channel << " length "
                      << got[channel].size() << " vs " << want[channel].size() << "\n";
            return dumped(what, dump, got);
        }
        for (std::size_t i = 0; i < got[channel].size(); ++i)
        {
            if (got[channel][i] != want[channel][i])
            {
                std::cout << "  FAIL " << what << ": ch" << channel << " n" << i << " got "
                          << got[channel][i] << " want " << want[channel][i] << "\n";
                return dumped(what, dump, got);
            }
        }
    }
    std::cout << "  ok   " << what << "\n";
    return true;
}

bool expectDelayedBitExact(const Stream &out, const Stream &in, int latency, const char *what, FailDump dump)
{
    for (std::size_t channel = 0; channel < out.size(); ++channel)
    {
        for (std::size_t i = 0; i < out[channel].size(); ++i)
        {
            const float expected = i < static_cast<std::size_t>(latency)
                                       ? 0.0f
                                       : in[channel][i - static_cast<std::size_t>(latency)];
            if (out[channel][i] != expected)
            {
                std::cout << "  FAIL " << what << ": ch" << channel << " n" << i << " got "
                          << out[channel][i] << " want " << expected << "\n";
                return dumped(what, dump, out);
            }
        }
    }
    std::cout << "  ok   " << what << ": bit-exact, delayed by " << latency << "\n";
    return true;
}

bool expectFinite(const Stream &out, const char *what, FailDump dump)
{
    for (std::size_t channel = 0; channel < out.size(); ++channel)
        for (std::size_t i = 0; i < out[channel].size(); ++i)
            if (!std::isfinite(out[channel][i]))
            {
                std::cout << "  FAIL " << what << ": non-finite at ch" << channel << " n" << i
                          << " = " << out[channel][i] << "\n";
                return dumped(what, dump, out);
            }
    std::cout << "  ok   " << what << ": no NaN, no inf\n";
    return true;
}

bool writeWav(const juce::File &file, const Stream &data)
{
    juce::WavAudioFormat format;
    auto fileStream = std::make_unique<juce::FileOutputStream>(file);
    if (!fileStream->openedOk())
    {
        std::cout << "  FAIL cannot open " << file.getFullPathName().toRawUTF8() << "\n";
        return false;
    }

    const auto options = juce::AudioFormatWriterOptions{}
                             .withSampleRate(kSampleRate)
                             .withChannelLayout(data.size() > 1 ? juce::AudioChannelSet::stereo()
                                                                : juce::AudioChannelSet::mono())
                             .withBitsPerSample(32)
                             .withSampleFormat(
                                 juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);

    std::unique_ptr<juce::OutputStream> stream = std::move(fileStream);
    auto writer = format.createWriterFor(stream, options);
    if (writer == nullptr)
    {
        std::cout << "  FAIL writer for " << file.getFileName().toRawUTF8() << "\n";
        return false;
    }

    std::vector<const float *> channels(data.size());
    for (std::size_t channel = 0; channel < data.size(); ++channel)
        channels[channel] = data[channel].data();

    const bool written = writer->writeFromFloatArrays(
        channels.data(), static_cast<int>(data.size()),
        static_cast<int>(data.empty() ? 0 : data[0].size()));
    writer.reset();

    if (!written)
        std::cout << "  FAIL write " << file.getFileName().toRawUTF8() << "\n";
    return written;
}

/** One render with the three mix parameters parked at a setting.

    Every pass starts from reset(), which snaps the mix stage's coefficients onto their targets, so
    what these legs measure is a settled state. The ramps themselves are the Engine console tests'
    subject — they need a stub wet source to be bit-exact about, which the shell cannot offer. */
Stream renderAt(juce::AudioProcessor &processor, const Stream &a, const Stream *b, float dial,
                float gainDb, bool bypassed, const std::vector<int> &blocks)
{
    if (!setBlendDial(processor, dial)
        || !setFloat(processor, EntangleAudioProcessor::outputGainParameterId, gainDb)
        || !setBool(processor, EntangleAudioProcessor::bypassParameterId, bypassed))
        return {};
    return render(processor, a, b, blocks);
}

const MixSetting kMatrixMix{1.0f, 0.0f, false, 0.0f, dsp::LevelNormalizer::defaultFloorDb};

bool parkLevelStage(juce::AudioProcessor &processor)
{
    return setFloat(processor, EntangleAudioProcessor::normalisationAmountParameterId, 0.0f);
}

juce::String describe(const StreamDelta &delta)
{
    if (delta.shapeMismatch)
        return juce::String("shape mismatch (max ") + juce::String::formatted("%.3e", delta.worst) + ")";
    return juce::String::formatted("max %.3e at ch%d n%u%s", delta.worst,
                                   static_cast<int>(delta.channel),
                                   static_cast<unsigned>(delta.sample),
                                   delta.bitIdentical ? ", bit-identical" : "");
}

}
