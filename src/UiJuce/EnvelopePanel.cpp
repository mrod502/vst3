#include "EnvelopePanel.hpp"

#include "Theme.hpp"

#include <algorithm>
#include <cmath>

namespace ui
{
namespace
{
[[nodiscard]] Rect rectOf (const juce::Rectangle<int>& rect) noexcept
{
    return { rect.getX(), rect.getY(), rect.getWidth(), rect.getHeight() };
}

/** The pad width of one word: its measured advance, rounded up — never a slot, never an estimate; the
    measurement is 01's cached one and the pad must match the glyphs actually drawn. */
[[nodiscard]] int padWidth (Theme& theme, const juce::String& words, float rampScale)
{
    if (words.isEmpty())
        return 0;

    return static_cast<int> (std::ceil (theme.measureText (words, TypeRole::figure, rampScale).extent.advancePx));
}
/** One bus's linear history onto the panel's columns and then onto the dBFS axis.

    The hold happens in the linear domain, where the largest reading is the loudest moment in the column —
    the meter's rule, and the one an averaging decimator would quietly soften. The dB conversion is the
    axis's, applied to the held figure. */
[[nodiscard]] std::size_t plotEnvelope (const float* history, std::size_t historyCount,
                                        double secondsPerValue, double pixelsPerSecond, EnvelopeAxis axis,
                                        Rect area, float* columns, int* ys)
{
    const std::size_t first
        = decimateToColumns (history, historyCount, secondsPerValue, pixelsPerSecond, HoldPolicy::maximum,
                             columns, static_cast<std::size_t> (area.w));

    for (std::size_t column = first; column < static_cast<std::size_t> (area.w); ++column)
        ys[column] = envelopeYAt (amplitudeToDb (static_cast<double> (columns[column])), axis, area);

    return first;
}
}

EnvelopePanel::EnvelopePanel (juce::String componentName)
    : Panel (std::move (componentName), Mode::ink)
{
    addAndMakeVisible (ceilingLabel);
    addAndMakeVisible (floorLabel);
    addAndMakeVisible (readout);
}

void EnvelopePanel::setAxisDbRange (double floorDb, double ceilingDb)
{
    if (axis.floorDb == floorDb && axis.ceilingDb == ceilingDb)
        return;

    axis = EnvelopeAxis { floorDb, ceilingDb };

    const auto top = juce::String (ceilingDb, 0);
    const auto bottom = juce::String (floorDb, 0) + " dB";
    if (ceilingLabel.getText() != top)
        ceilingLabel.setText (top, juce::dontSendNotification);
    if (floorLabel.getText() != bottom)
        floorLabel.setText (bottom, juce::dontSendNotification);
    updatePads();

    /* The held history is re-plotted rather than left where it was: the scale moved, and a trace drawn
       against the old axis under labels naming the new one is two claims about the same signal. */
    refresh();
    repaint();
}

void EnvelopePanel::setGateDb (double gateDb)
{
    if (gate == gateDb)
        return;

    /* The rule alone moves: the dial changed, not the signal, so the three traces stay where the axis puts
       them. Repainting without a rebuild is the whole cost, and it is what criterion 5's leg measures. */
    gate = gateDb;
    repaint();
}

void EnvelopePanel::setChannelCount (int channels)
{
    processedChannels = channels;

    /* One channel leaves the readout to the transport's state; with a choice, the panel names the one it
       drew, because an unlabelled trace of channel 0 out of eight reads as a trace of everything. */
    if (readout.getText() != "idle" && channels <= 1)
        readout.setText ({}, juce::dontSendNotification);

    updatePads();
}

void EnvelopePanel::setEnvelopes (const float* mainA, const float* sideB, const float* convolved,
                                 std::size_t count, double secondsPerEnvelope, bool advancing)
{
    hopSeconds = secondsPerEnvelope;

    if (!advancing || count == 0)
    {
        if (readout.getText() != "idle")
            readout.setText ("idle", juce::dontSendNotification);
        updatePads();
        return;
    }

    const auto keep = std::min (count, kMaxTraceHistory);
    const auto skip = count - keep;
    for (std::size_t i = 0; i < keep; ++i)
    {
        historyA[i] = mainA[skip + i];
        historyB[i] = sideB[skip + i];
        historyConv[i] = convolved[skip + i];
    }
    historyCount = keep;

    refresh();

    if (processedChannels > 1)
    {
        const auto words = "ch 1 / " + juce::String (processedChannels);
        if (readout.getText() != words)
            readout.setText (words, juce::dontSendNotification);
    }
    updatePads();
    repaint();
}

void EnvelopePanel::refresh()
{
    const auto bounds = contentArea();
    const Rect area {bounds.getX(), bounds.getY(), bounds.getWidth(), bounds.getHeight()};
    columnCount = static_cast<std::size_t> (std::max (0, area.w));

    if (columnCount == 0 || historyCount == 0 || hopSeconds <= 0.0)
        return;

    const double pixelsPerSecond = tracePixelsPerSecond (area.w, kTraceWindowSeconds);
    const int thickness = traceThicknessAt (kitScaleFor (*this));

    firstA = plotEnvelope (historyA.data(), historyCount, hopSeconds, pixelsPerSecond, axis, area,
                           columnsA.data(), ysA.data());
    firstB = plotEnvelope (historyB.data(), historyCount, hopSeconds, pixelsPerSecond, axis, area,
                           columnsB.data(), ysB.data());
    firstConv = plotEnvelope (historyConv.data(), historyCount, hopSeconds, pixelsPerSecond, axis, area,
                              columnsConv.data(), ysConv.data());

    const auto span = [this] (std::size_t first)
                      {
                          return first < columnCount ? columnCount - first : std::size_t {};
                      };

    appendTraceRibbon (traceA, ysA.data(), firstA, span (firstA), thickness, bounds.getX());
    appendTraceRibbon (traceB, ysB.data(), firstB, span (firstB), thickness, bounds.getX());
    appendTraceRibbon (traceConv, ysConv.data(), firstConv, span (firstConv), thickness, bounds.getX());

    ++rebuilds;
}

void EnvelopePanel::updatePads()
{
    auto* theme = dynamic_cast<Theme*> (&getLookAndFeel());

    if (theme == nullptr)
    {
        pads = {};
        return;
    }

    const double k = kitScaleFor (*this);
    const float rampScale = Theme::fontScaleFor (k);
    const InkLabelSlots slots { rectOf (ceilingLabel.getBounds()), rectOf (floorLabel.getBounds()),
                                rectOf (readout.getBounds()) };
    const InkLabelWidths widths { padWidth (*theme, ceilingLabel.getText(), rampScale),
                                  padWidth (*theme, floorLabel.getText(), rampScale),
                                  padWidth (*theme, readout.getText(), rampScale) };

    pads = inkLabelBands (slots, widths, k, rectOf (contentArea()));
}

int EnvelopePanel::gateRuleY() const
{
    const auto bounds = contentArea();
    const Rect area {bounds.getX(), bounds.getY(), bounds.getWidth(), bounds.getHeight()};
    return envelopeYAt (gate, axis, area);
}

juce::String EnvelopePanel::readoutWords() const
{
    return readout.getText();
}

void EnvelopePanel::resized()
{
    const auto bounds = contentArea();
    const Rect area {bounds.getX(), bounds.getY(), bounds.getWidth(), bounds.getHeight()};
    const int line = lineHeightFor (*this, TypeRole::figure);
    const int labelColumn = std::max (0, area.w / 4);

    ceilingLabel.setBounds (area.x, area.y, labelColumn, line);
    floorLabel.setBounds (area.x, area.bottom() - line, labelColumn, line);
    readout.setBounds (area.x + area.w / 2, area.y, std::max (0, area.w - area.w / 2), line);

    updatePads();
    refresh();
}

void EnvelopePanel::paint (juce::Graphics& g)
{
    Panel::paint (g);
    ++paints;

    const auto bounds = contentArea();

    g.setColour (toColour (kInkFieldRuleToken));
    g.fillRect (bounds.getX(), gateRuleY(), std::max (0, bounds.getWidth()), 1);

    g.setColour (toColour (kTrack));
    g.fillPath (traceA);

    g.setColour (toColour (kFill));
    g.fillPath (traceB);

    g.setColour (toColour (kTrace));
    g.fillPath (traceConv);

    /* The pads sit between the traces and the words: the field's own ink, so a trace stops behind a word
       instead of crossing it. Children paint after this pass, so the word is always the pixel on top —
       M11 item 03 §0 A arm (c), sized by `inkLabelBands` from the measured strings. */
    g.setColour (toColour (kInk));

    for (const Rect& pad : pads)
        if (pad.w > 0)
            g.fillRect (pad.x, pad.y, pad.w, pad.h);
}
}
