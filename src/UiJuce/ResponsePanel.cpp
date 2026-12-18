#include "ResponsePanel.hpp"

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

/** The pad width of one word: its measured advance, rounded up — the same measurement `EnvelopePanel.cpp`
    makes, and the pad must match the glyphs actually drawn. */
[[nodiscard]] int padWidth (Theme& theme, const juce::String& words, float rampScale)
{
    if (words.isEmpty())
        return 0;

    return static_cast<int> (std::ceil (theme.measureText (words, TypeRole::figure, rampScale).extent.advancePx));
}

/** The current correction as one figure: one value when the channels agree, the pair when they do not,
    because a single number would hide the spread the panel exists to show. */
[[nodiscard]] juce::String describeCorrection (float minimum, float maximum)
{
    if (minimum == maximum)
        return juce::String (minimum, 1) + " dB";

    return juce::String (minimum, 1) + " / " + juce::String (maximum, 1) + " dB";
}
}

ResponsePanel::ResponsePanel (juce::String componentName)
    : Panel (std::move (componentName), Mode::ink)
{
    addAndMakeVisible (rangeTop);
    addAndMakeVisible (rangeBottom);
    addAndMakeVisible (readout);
}

void ResponsePanel::setCorrectionRange (double rangeDb)
{
    if (axis.rangeDb == rangeDb)
        return;

    axis = CorrectionAxis {rangeDb};

    const auto top = "+" + juce::String (rangeDb, 0);
    const auto bottom = "-" + juce::String (rangeDb, 0);

    if (rangeTop.getText() != top)
        rangeTop.setText (top, juce::dontSendNotification);
    if (rangeBottom.getText() != bottom)
        rangeBottom.setText (bottom, juce::dontSendNotification);
    updatePads();

    /* Re-plot the held history against the new axis, so the rule and the two traces always describe the
       same scale — see the same note on the envelope panel's floor. */
    refresh();
    repaint();
}

void ResponsePanel::setCorrections (const float* minimum, const float* maximum, std::size_t count,
                                   double secondsPerHop, bool advancing)
{
    hopSeconds = secondsPerHop;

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
        minimumHistory[i] = minimum[skip + i];
        maximumHistory[i] = maximum[skip + i];
    }
    historyCount = keep;

    refresh();

    const auto newest = historyCount - 1;
    readout.setText (describeCorrection (minimumHistory[newest], maximumHistory[newest]),
                     juce::dontSendNotification);
    updatePads();
    repaint();
}

void ResponsePanel::refresh()
{
    const auto bounds = contentArea();
    const Rect area {bounds.getX(), bounds.getY(), bounds.getWidth(), bounds.getHeight()};
    columnCount = static_cast<std::size_t> (std::max (0, area.w));

    if (columnCount == 0 || historyCount == 0 || hopSeconds <= 0.0)
        return;

    const double pixelsPerSecond = tracePixelsPerSecond (area.w, kTraceWindowSeconds);

    maximumFirst = decimateToColumns (maximumHistory.data(), historyCount, hopSeconds, pixelsPerSecond,
                                      HoldPolicy::maximum, maximumColumns.data(), columnCount);
    minimumFirst = decimateToColumns (minimumHistory.data(), historyCount, hopSeconds, pixelsPerSecond,
                                      HoldPolicy::minimum, minimumColumns.data(), columnCount);

    for (std::size_t column = minimumFirst; column < columnCount; ++column)
        minimumYs[column] = correctionYAt (static_cast<double> (minimumColumns[column]), axis, area);
    for (std::size_t column = maximumFirst; column < columnCount; ++column)
        maximumYs[column] = correctionYAt (static_cast<double> (maximumColumns[column]), axis, area);

    const int thickness = traceThicknessAt (kitScaleFor (*this));
    appendTraceRibbon (minimumTrace, minimumYs.data(), minimumFirst,
                       minimumFirst < columnCount ? columnCount - minimumFirst : 0, thickness,
                       bounds.getX());
    appendTraceRibbon (maximumTrace, maximumYs.data(), maximumFirst,
                       maximumFirst < columnCount ? columnCount - maximumFirst : 0, thickness,
                       bounds.getX());

    ++rebuilds;
}

void ResponsePanel::updatePads()
{
    auto* theme = dynamic_cast<Theme*> (&getLookAndFeel());

    if (theme == nullptr)
    {
        pads = {};
        return;
    }

    const double k = kitScaleFor (*this);
    const float rampScale = Theme::fontScaleFor (k);
    const InkLabelSlots slots { rectOf (rangeTop.getBounds()), rectOf (rangeBottom.getBounds()),
                                rectOf (readout.getBounds()) };
    const InkLabelWidths widths { padWidth (*theme, rangeTop.getText(), rampScale),
                                  padWidth (*theme, rangeBottom.getText(), rampScale),
                                  padWidth (*theme, readout.getText(), rampScale) };

    pads = inkLabelBands (slots, widths, k, rectOf (contentArea()));
}

int ResponsePanel::unityRuleY() const
{
    const auto bounds = contentArea();
    const Rect area {bounds.getX(), bounds.getY(), bounds.getWidth(), bounds.getHeight()};
    return correctionYAt (0.0, axis, area);
}

juce::String ResponsePanel::readoutWords() const
{
    return readout.getText();
}

void ResponsePanel::resized()
{
    const auto bounds = contentArea();
    const Rect area {bounds.getX(), bounds.getY(), bounds.getWidth(), bounds.getHeight()};
    const int line = lineHeightFor (*this, TypeRole::figure);
    const int labelColumn = std::max (0, area.w / 4);

    rangeTop.setBounds (area.x, area.y, labelColumn, line);
    rangeBottom.setBounds (area.x, area.bottom() - line, labelColumn, line);
    readout.setBounds (area.x + area.w / 2, area.y, std::max (0, area.w - area.w / 2), line);

    /* Decimation is a function of the column count, so a resize re-decimates from the history rather than
       stretching columns measured against the old width. The transport is not involved: this is the same
       data re-asked. */
    updatePads();
    refresh();
}

void ResponsePanel::paint (juce::Graphics& g)
{
    Panel::paint (g);
    ++paints;

    const auto bounds = contentArea();

    g.setColour (toColour (kInkFieldRuleToken));
    g.fillRect (bounds.getX(), unityRuleY(), std::max (0, bounds.getWidth()), 1);

    g.setColour (toColour (kTrack));
    g.fillPath (minimumTrace);

    g.setColour (toColour (kFill));
    g.fillPath (maximumTrace);

    /* The pads sit between the traces and the words: the field's own ink, so a trace stops behind a word
       instead of crossing it. Children paint after this pass, so the word is always the pixel on top —
       M11 item 03 §0 A arm (c), sized by `inkLabelBands` from the measured strings. */
    g.setColour (toColour (kInk));

    for (const Rect& pad : pads)
        if (pad.w > 0)
            g.fillRect (pad.x, pad.y, pad.w, pad.h);
}
}
