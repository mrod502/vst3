/* The kit, painted and then read back off the pixels.

   Offscreen only, like `UiJuceTests`: an Image with the software rasteriser, no peer, no display (INDEX §4).
   A component is placed by its own bounds and rendered with `paintEntireComponent`, which is JUCE's public
   offscreen entry point and the reason this program needs no accessor into a protected `paint()`.

   The canvas starts at `ground` rather than transparent, because criterion 6 asks for the pixel *outside*
   every body edge to be `ground` — a stroke, a shadow or an antialiased ring would show up as a colour that
   is not the sheet's. Criterion 7's palette scan runs on canvases with no words in them, because glyph
   antialiasing produces intermediate values by design and a leg that fails on those is a leg that never
   gets to see the fills.

   Case names carry "ui: probe: " so `ctest -R "ui:"` selects the whole M10 UI suite and a target name stays
   unselectable, which is §10's rule. */

#include <Bar.hpp>
#include <ChoiceBar.hpp>
#include <EnvelopePanel.hpp>
#include <Grid.hpp>
#include <Panel.hpp>
#include <PanelGeometry.hpp>
#include <PieDial.hpp>
#include <ResponsePanel.hpp>
#include <Text.hpp>
#include <Theme.hpp>

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <set>
#include <vector>

namespace
{
/* The grid's window scale at the shipped 1190 px sheet, and the ramp's own scale at that window — the two
   k's `02` §1 distinguishes. Every figure below is predicted from the light half, never copied from a
   screenshot. */
constexpr double kWindowScale = 1190.0 / 315.0;
constexpr int kCanvasWidth = 560;
constexpr int kCanvasHeight = 420;
constexpr std::uint32_t kTransparent = 0x00000000U;

juce::Image sheet ()
{
    juce::Image image {juce::Image::ARGB, kCanvasWidth, kCanvasHeight, true};
    juce::Graphics g {image};
    g.fillAll (ui::toColour (ui::kGround));

    return image;
}

/** Render one component into the sheet at the position its own bounds name.

    `paintEntireComponent` draws in the component's local coordinates and does not apply its own offset —
    that is the parent's paint pass, which has no peer here — so the component's position goes on the context
    before the call. */
void render (const juce::Image& image, juce::Component& component)
{
    juce::Graphics g {image};
    g.setOrigin (component.getPosition());
    component.paintEntireComponent (g, true);
}

[[nodiscard]] std::uint32_t argbOf (const juce::Image& image, int x, int y)
{
    return static_cast<std::uint32_t> (image.getPixelAt (x, y).getARGB ());
}

[[nodiscard]] bool isToken (const juce::Image& image, int x, int y, std::uint32_t token)
{
    return argbOf (image, x, y) == token;
}

/** The exact-match bounding box of one token over the whole canvas — the instrument for "where did that
    colour actually land", which is the question criteria 1, 5 and 8 are all asked in pixels. */
[[nodiscard]] juce::Rectangle<int> boundsOf (const juce::Image& image, std::uint32_t token)
{
    juce::Rectangle<int> found;

    for (int y = 0; y < image.getHeight(); ++y)
        for (int x = 0; x < image.getWidth(); ++x)
            if (argbOf (image, x, y) == token)
                found = found.getUnion ({x, y, 1, 1});

    return found;
}

[[nodiscard]] int countOf (const juce::Image& image, std::uint32_t token, juce::Rectangle<int> area)
{
    int count{};

    for (int y = area.getY(); y < area.getBottom(); ++y)
        for (int x = area.getX(); x < area.getRight(); ++x)
            if (argbOf (image, x, y) == token)
                ++count;

    return count;
}

/** The mean y of one token inside an area: where a band of trace actually landed, which is what "in the
    spec's order" means once it is on pixels. NaN when the token is absent, so a missing tint fails the
    comparison instead of passing it as a zero at the top of the panel. */
[[nodiscard]] double centroidY (const juce::Image& image, std::uint32_t token, juce::Rectangle<int> area)
{
    double sum{};
    int count{};

    for (int y = area.getY(); y < area.getBottom(); ++y)
        for (int x = area.getX(); x < area.getRight(); ++x)
            if (argbOf (image, x, y) == token)
            {
                sum += y;
                ++count;
            }

    return count > 0 ? sum / static_cast<double> (count) : std::numeric_limits<double>::quiet_NaN();
}

/** Every row of the area that is one token from edge to edge — the instrument for "the single rule is the
    only line drawn", which is a claim about a run of pixels, not about a colour count. */
[[nodiscard]] std::vector<int> fullWidthRows (const juce::Image& image, std::uint32_t token,
                                              juce::Rectangle<int> area)
{
    std::vector<int> rows;

    for (int y = area.getY(); y < area.getBottom(); ++y)
        if (countOf (image, token, { area.getX(), y, area.getWidth(), 1 }) == area.getWidth())
            rows.push_back (y);

    return rows;
}

/** The rectangles a component's own words occupy, padded one pixel for the glyph edge, in the canvas's
    coordinates. A word's antialiasing is a designed blend of the word's tint with the field behind it, so a
    palette claim about a panel has to leave these out — the same reason criterion 7's canvas carries no words.
    Rectangles, not rows: a trace passes behind a label's row and is still the field's own business. */
[[nodiscard]] std::vector<juce::Rectangle<int>> wordRectsOf (const juce::Component& owner,
                                                             juce::Point<int> origin)
{
    std::vector<juce::Rectangle<int>> rects;

    for (const juce::Component* child : owner.getChildren())
        rects.push_back (child->getBounds().translated (origin.getX(), origin.getY()).expanded (1, 1));

    return rects;
}

/** Pixels inside an area that are none of the palette's five, with the word rects skipped, and the tokens that
    were found. This is criterion 10's "no stroke, gradient or alpha" and criterion 6's "no fourth colour" in
    one pass: both are claims that a value exists which the palette has no name for. */
[[nodiscard]] int countOffPalette (const juce::Image& image, juce::Rectangle<int> area,
                                   const std::vector<juce::Rectangle<int>>& wordRects,
                                   std::set<std::uint32_t>& tokensFound)
{
    static constexpr std::uint32_t kTokens[] = { ui::kGround, ui::kFill, ui::kInk, ui::kTrack, ui::kTrace };
    int offenders{};

    for (int y = area.getY(); y < area.getBottom(); ++y)
        for (int x = area.getX(); x < area.getRight(); ++x)
        {
            const bool underAWord
                = std::any_of (wordRects.begin(), wordRects.end(),
                               [x, y] (const juce::Rectangle<int>& word) { return word.contains (x, y); });
            if (underAWord)
                continue;

            const std::uint32_t value = argbOf (image, x, y);

            if (std::find (std::begin (kTokens), std::end (kTokens), value) == std::end (kTokens))
                ++offenders;
            else
                tokensFound.insert (value);
        }

    return offenders;
}

/** One deterministic window for both display panels: three envelopes at −80, −60 and −40 dBFS and a
    correction pair at −12/+6 dB, flat across the panel so a measured band sits exactly where the light half
    plots the value it names, at the real box size, with the gate clear of all three. */
struct InkFeed
{
    static constexpr std::size_t count = 200;
    static constexpr double secondsPerReading = 0.01;

    InkFeed()
    {
        mainA.fill (0.0001f);
        sideB.fill (0.001f);
        conv.fill (0.01f);
        minimum.fill (-12.0f);
        maximum.fill (6.0f);
    }

    std::array<float, count> mainA;
    std::array<float, count> sideB;
    std::array<float, count> conv;
    std::array<float, count> minimum;
    std::array<float, count> maximum;
};

/** Is the pixel a blend of the two tokens — the same question betweenTokens asks of the pair, in the general
    form the criterion-7 leg needs for antialiased words. */
[[nodiscard]] bool betweenTokens (const juce::Image& image, int x, int y, std::uint32_t one,
                                  std::uint32_t two)
{
    const juce::Colour colour {image.getPixelAt (x, y)};
    const juce::Colour first {one};
    const juce::Colour second {two};

    auto inside = [] (juce::uint8 value, juce::uint8 a, juce::uint8 b)
    {
        const int low = std::min (a, b);
        const int high = std::max (a, b);

        return value >= low - 1 && value <= high + 1;
    };

    return inside (colour.getRed(), first.getRed(), second.getRed())
           && inside (colour.getGreen(), first.getGreen(), second.getGreen())
           && inside (colour.getBlue(), first.getBlue(), second.getBlue());
}

/** Every distinct pixel value on the canvas — criterion 7's question, and the reason the canvases it runs on
    carry no words: antialiased glyph edges are blends of two tokens by construction. */
[[nodiscard]] std::set<std::uint32_t> distinctTokens (const juce::Image& image)
{
    std::set<std::uint32_t> seen;

    for (int y = 0; y < image.getHeight(); ++y)
        for (int x = 0; x < image.getWidth(); ++x)
            seen.insert (argbOf (image, x, y));

    return seen;
}

/** The kit with a window scale, installed as the default so every component built under it reads the same
    number through kitScaleFor. */
class Kit
{
public:
    explicit Kit (double pxPerMm = kWindowScale)
    {
        theme.setScale (pxPerMm);
        juce::LookAndFeel::setDefaultLookAndFeel (&theme);
    }

    ~Kit() { juce::LookAndFeel::setDefaultLookAndFeel (nullptr); }

    ui::Theme theme;
};

/** A Bar whose active state can be held on without a pointer or a focus engine: a headless canvas can do
    neither, and criterion 5 asks for the active pixel set rather than for a comment about it. Production
    never subclasses this way and `isActive()`'s own expression stays the one under test for the other three
    states. */
class LiveBar final : public ui::Bar
{
public:
    using ui::Bar::Bar;

    void forceActive (bool nowActive)
    {
        heldActive = nowActive;
        repaint();
    }

    [[nodiscard]] bool isActive() const override { return heldActive; }

private:
    bool heldActive{};
};

/** The synthetic pointer. `Slider`'s drag path is `mouseDown` → `mouseDrag`, and the value it lands on is
    the whole of criteria 3 and 4; with no peer there is nobody to deliver the event, so the probe hands it
    to the handler directly. */
juce::MouseEvent makeEvent (juce::Component& target, juce::Point<int> where, bool dragged)
{
    auto& mouse = juce::Desktop::getInstance().getMouseSources().getReference (0);
    const juce::Time now = juce::Time::getCurrentTime();
    /* JUCE's own event object handed straight to the widget's handler. Pressure and the pen angles are the
       pen-and-touch extras this design has no use for, so they carry the zeros a mouse would. */
    return {mouse,
            where.toFloat(),
            juce::ModifierKeys{},
            0.0f,
            0.0f,
            0.0f,
            0.0f,
            0.0f,
            &target,
            &target,
            now,
            where.toFloat(),
            now,
            1,
            dragged};
}

/** A Bar that will accept a hand-delivered pointer. */
class ClickableBar final : public ui::Bar
{
public:
    using ui::Bar::Bar;
    using ui::Bar::mouseDown;
    using ui::Bar::mouseDrag;
};

class ClickableDial final : public ui::PieDial
{
public:
    using ui::PieDial::PieDial;
    using ui::PieDial::mouseDown;
    using ui::PieDial::mouseDrag;
};
} // namespace

TEST_CASE ("ui: probe: the bar paints the measured body, inset and fill")
{
    Kit kit;
    const int inset = ui::BarGeometry::insetAt (kWindowScale);
    const int labelColumn = ui::BarGeometry::labelColumnAt (kWindowScale);
    const int bodyHeight = ui::BarGeometry::bodyHeightAt (kWindowScale);

    /* Box 6's row: a labelled bar 264 px wide, so the body is the cell less the label column and the fill
       is half of that at value 0.5. */
    const auto cell = juce::Rectangle<int> {40, 60, 264, bodyHeight};

    LiveBar bar {"level"};
    bar.setRange (0.0, 1.0, 0.0);
    bar.setLabelWords ("LVL");
    bar.setBounds (cell);
    bar.setValue (0.5, juce::dontSendNotification);

    const auto body = bar.body().translated (cell.getX(), cell.getY());

    juce::Image image = sheet();
    render (image, bar);

    SECTION ("the body is the cell less the label column, and it is track")
    {
        CHECK (body.getX() == cell.getX() + labelColumn);
        CHECK (body.getHeight() == bodyHeight);
        CHECK (body.getWidth() == cell.getWidth() - labelColumn);
        CHECK (boundsOf (image, ui::kTrack).getWidth() >= body.getWidth() - 4);
    }

    SECTION ("the fill is flush left and inset top and bottom by the same rounding")
    {
        const auto fill = boundsOf (image, ui::kFill);
        const int predictedWidth = static_cast<int> (std::lround (body.getWidth() * 0.5));

        CHECK (fill.getX() == body.getX());
        CHECK (fill.getWidth() == predictedWidth);
        CHECK (fill.getY() == body.getY() + inset);
        CHECK (fill.getHeight() == body.getHeight() - 2 * inset);

        /* The two inset rows read as the sheet behind the value, which is the only visual difference
           between rest and active and therefore the thing criterion 5 turns on. */
        CHECK (isToken (image, fill.getX(), body.getY(), ui::kTrack));
        CHECK (isToken (image, fill.getX(), body.getBottom() - 1, ui::kTrack));
        CHECK (isToken (image, fill.getX(), fill.getY(), ui::kFill));
    }

    SECTION ("nothing was drawn outside the body's own rect but the label column's words")
    {
        const auto below = body.getY() + body.getHeight();
        const auto right = body.getRight();

        CHECK (isToken (image, body.getX() + 2, below, ui::kGround));
        CHECK (isToken (image, body.getX() + 2, body.getY() - 1, ui::kGround));
        CHECK (isToken (image, right, body.getY() + inset + 1, ui::kGround));
    }
}

/* The fit pass widens the label column past the rule's figure when the words ask (01 C6); the bar paints from
   the theme's number and the pointer maps from the layout cached on the last resize. Every other leg here runs
   with the rule's figure, where the two coincide — so only a widened column can show one following and not. */
TEST_CASE ("ui: probe: a column widened for the words moves the body, the fill and the click together")
{
    Kit kit;
    const int rule = ui::BarGeometry::labelColumnAt (kWindowScale);
    const int widened = rule + 7;
    const int bodyHeight = ui::BarGeometry::bodyHeightAt (kWindowScale);
    const auto cell = juce::Rectangle<int> {40, 60, 264, bodyHeight};

    kit.theme.setLabelColumnPx (widened);

    ClickableBar bar {"level"};
    bar.setRange (0.0, 1.0, 0.0);
    bar.setLabelWords ("Bypass");
    bar.setBounds (cell);
    bar.setValue (0.5, juce::dontSendNotification);

    juce::Image image = sheet();
    render (image, bar);

    SECTION ("the body the bar paints from is the widened column's answer")
    {
        CHECK (bar.body().getX() == widened);
        CHECK (bar.body().getWidth() == cell.getWidth() - widened);
        CHECK (boundsOf (image, ui::kFill).getX() == cell.getX() + widened);
    }

    SECTION ("the region the pointer maps is the rect the bar paints")
    {
        CHECK (kit.theme.getSliderLayout (bar).sliderBounds == bar.body());
    }

    SECTION ("the value the pointer lands on is that body's proportion")
    {
        const int centre = widened + (cell.getWidth() - widened) / 2;
        bar.mouseDown (makeEvent (bar, {centre, bodyHeight / 2}, false));

        const double across = static_cast<double> (centre - widened)
                              / static_cast<double> (cell.getWidth() - widened);
        const double ruleCarve = static_cast<double> (centre - rule) / static_cast<double> (cell.getWidth() - rule);

        INFO ("click at x=" << centre << " of a body from " << widened << " gave " << bar.getValue());
        CHECK (bar.getValue() == Catch::Approx (across).margin (1e-9));
        CHECK (ruleCarve - across > 0.005);
    }
}

/* A rotated line's room is `RotatedPlacement::extentPx`, the cell less its inset at both ends — not the height.
   With no deficit the two draw the same pixels, so the leg plants the case the fit rule forbids: a run between
   the extent and the height. The real room wraps it inside the extent; the height lays it over the bottom inset. */
TEST_CASE ("ui: probe: a rotated line is laid inside the extent, not the component's height")
{
    Kit kit;
    const int inset = ui::rotatedCaptionInsetAt (kWindowScale);
    const float fontScale = ui::Theme::fontScaleFor (kWindowScale);
    const juce::String words {"Waveform Vibes"};
    const double advance = kit.theme.measureText (words, ui::TypeRole::rotatedCaption, fontScale).extent.advancePx;

    const int cellLength = static_cast<int> (advance) + 1 + inset;
    const auto cell = juce::Rectangle<int> {40, 20, 80, cellLength};
    const auto placed = ui::rotatedPlacementFor ({0, 0, cell.getWidth(), cell.getHeight()}, kWindowScale);

    REQUIRE (inset >= 2);
    REQUIRE (placed.extentPx < advance);
    REQUIRE (advance <= cellLength);
    REQUIRE (kit.theme.measureText ("Waveform", ui::TypeRole::rotatedCaption, fontScale).extent.advancePx
             < placed.extentPx);
    REQUIRE (kit.theme.measureText ("Vibes", ui::TypeRole::rotatedCaption, fontScale).extent.advancePx
             < placed.extentPx);

    ui::Text line {"waveformCaption", words, ui::TypeRole::rotatedCaption, ui::TextAlignment::left,
                   ui::TextSurface::tinted};
    line.setOrientation (ui::TextOrientation::rotated);
    line.setBounds (cell);

    juce::Image image = sheet();
    render (image, line);
    const auto ink = boundsOf (image, ui::wordToken (ui::TextSurface::tinted));

    INFO ("advance " << advance << " px in a cell " << cellLength << " px long with extent " << placed.extentPx
                     << "; ink y " << ink.getY() << " to " << ink.getBottom() << ", height " << ink.getHeight());
    REQUIRE (ink.getHeight() > 20);
    CHECK (ink.getHeight() <= placed.extentPx + 1);
    CHECK (ink.getY() >= cell.getY() + inset - 1);
    CHECK (ink.getBottom() <= cell.getBottom() - inset + 1);
}

TEST_CASE ("ui: probe: no thumb, no outline, anywhere in the body")
{
    Kit kit;
    const auto cell = juce::Rectangle<int> {40, 80, 264, ui::BarGeometry::bodyHeightAt (kWindowScale)};

    /* A bare bar — no label column, no value words — so every pixel in the body has exactly two jobs: it is
       either the track body or the value fill. A thumb, an outline or a gradient would be a third value
       inside that rect, which is what criterion 3 and criterion 6 ask for in one leg. */
    ui::Bar bar {"bare"};
    bar.setRange (0.0, 1.0, 0.0);
    bar.setBounds (cell);
    bar.setValue (0.5, juce::dontSendNotification);

    juce::Image image = sheet();
    render (image, bar);

    const auto body = bar.body().translated (cell.getX(), cell.getY());
    const std::set<std::uint32_t> allowed {ui::kTrack, ui::kFill};

    std::set<std::uint32_t> found = distinctTokens (image);
    found.erase (ui::kGround);

    INFO ("distinct tokens on a wordless bar canvas: " << found.size());
    CHECK (found == allowed);

    int outside{};

    for (int y = body.getY(); y < body.getBottom(); ++y)
        for (int x = body.getX(); x < body.getRight(); ++x)
            if (argbOf (image, x, y) != ui::kTrack && argbOf (image, x, y) != ui::kFill)
                ++outside;

    INFO ("pixels in the body that are neither track nor fill: " << outside);
    CHECK (outside == 0);
}

TEST_CASE ("ui: probe: a click is the body's proportion, at both ends and the middle")
{
    Kit kit;
    const auto cell = juce::Rectangle<int> {0, 0, 264, 24};

    ClickableBar bar {"blend"};
    bar.setRange (-1.0, 1.0, 1.0 / 128.0);
    bar.setBounds (cell);
    bar.setValue (0.0, juce::dontSendNotification);

    const auto body = bar.body().translated (cell.getX(), cell.getY());
    REQUIRE (body.getWidth() == 264);

    /* Five positions: both ends, the centre and the two quarter points. The blend's quantum is 1/128 and the
       body's width is a multiple of nothing, so the predicted value at each pixel is the light half's own
       snap of the position-proportional value — the F-010 identity, checked against the widget rather than
       against a second copy of the arithmetic. */
    const int positions[] = {body.getX(), body.getX() + body.getWidth() / 4, body.getX() + body.getWidth() / 2,
                             body.getX() + (3 * body.getWidth()) / 4, body.getRight() - 1};

    for (const int x : positions)
    {
        bar.setValue (-1.0, juce::dontSendNotification);

        bar.mouseDown (makeEvent (bar, {x, body.getY() + body.getHeight() / 2}, false));

        const double proportion = ui::BarGeometry::forBody ({}, 1.0, 0.0).valueForX (x - body.getX());
        const double across = static_cast<double> (x - body.getX()) / static_cast<double> (body.getWidth());
        const double predicted = ui::snapToQuantum (-1.0 + 2.0 * across, 1.0 / 128.0);

        INFO ("click at x=" << x << " of a body spanning " << body.getX() << "…" << body.getRight()
                            << " gave " << bar.getValue());
        CHECK (bar.getValue() == Catch::Approx (predicted).margin (1e-9));
        CHECK (bar.getValue() == ui::snapToQuantum (bar.getValue(), 1.0 / 128.0));
        CHECK (proportion >= 0.0);
        CHECK (proportion <= 1.0);
    }

    SECTION ("the centre is the range's midpoint, not the midpoint plus half a thumb")
    {
        const int centre = body.getX() + body.getWidth() / 2;
        bar.mouseDown (makeEvent (bar, {centre, body.getY() + 4}, false));

        /* 132/264 is exactly 0.5, and the midpoint of −1…+1 is exactly 0.0 — no quantum can move it. */
        CHECK (bar.getValue() == 0.0);
    }

    SECTION ("a drag that leaves the body clamps instead of wrapping")
    {
        bar.setValue (0.0, juce::dontSendNotification);
        bar.mouseDown (makeEvent (bar, {body.getX() + 66, body.getY() + 4}, false));
        const double onDown = bar.getValue();
        bar.mouseDrag (makeEvent (bar, {body.getRight() + 40, body.getY() + 4}, true));

        INFO ("value on the down-click: " << onDown);
        CHECK (onDown == Catch::Approx (-0.5).margin (1e-9));
        CHECK (bar.getValue() == 1.0);
    }
}

TEST_CASE ("ui: probe: the four states are four pixel sets")
{
    Kit kit;
    const auto cell = juce::Rectangle<int> {40, 90, 264, ui::BarGeometry::bodyHeightAt (kWindowScale)};
    const int inset = ui::BarGeometry::insetAt (kWindowScale);

    auto paint = [] (LiveBar& bar)
    {
        juce::Image image = sheet();
        render (image, bar);

        return image;
    };

    LiveBar bar {"level"};
    bar.setRange (0.0, 1.0, 0.0);
    bar.setLabelWords ("LVL");
    bar.setBounds (cell);
    bar.setValue (0.5, juce::dontSendNotification);

    const juce::Image rest = paint (bar);

    bar.forceActive (true);
    const juce::Image active = paint (bar);

    bar.forceActive (false);
    bar.setEnabled (false);
    const juce::Image inert = paint (bar);

    bar.setEnabled (true);
    bar.setReadOnly (true);
    const juce::Image meter = paint (bar);

    SECTION ("rest and active differ only at the inset rows")
    {
        const auto body = bar.body().translated (cell.getX(), cell.getY());
        int differingOutsideInset{};

        for (int y = body.getY(); y < body.getBottom(); ++y)
            for (int x = body.getX(); x < body.getRight(); ++x)
            {
                const bool anInsetRow = y < body.getY() + inset || y >= body.getBottom() - inset;

                if (argbOf (rest, x, y) != argbOf (active, x, y) && !anInsetRow)
                    ++differingOutsideInset;
            }

        INFO ("pixels differing outside the inset rows: " << differingOutsideInset);
        CHECK (differingOutsideInset == 0);

        /* And they do differ — a state pair that renders identically would satisfy the loop above too. */
        CHECK (argbOf (rest, body.getX(), body.getY()) != argbOf (active, body.getX(), body.getY()));
        CHECK (isToken (rest, body.getX(), body.getY(), ui::kTrack));
        CHECK (isToken (active, body.getX(), body.getY(), ui::kFill));

        /* The other half of "only at the inset rows": at rest the fill is off *both* edges, so the bottom
           inset rows read track and the first inset row reads fill. Containment alone would let a top-only
           inset through — its difference set stays inside the inset bands — which is what arm 2 measured on
           2026-11-14 before these three lines were here. */
        CHECK (isToken (rest, body.getX(), body.getBottom() - 1, ui::kTrack));
        CHECK (isToken (active, body.getX(), body.getBottom() - 1, ui::kFill));
        CHECK (isToken (rest, body.getX(), body.getY() + inset, ui::kFill));
    }

    SECTION ("inert trades the body for ground and keeps the words")
    {
        const auto body = bar.body().translated (cell.getX(), cell.getY());

        CHECK (isToken (inert, body.getX() + 200, body.getY() + inset + 1, ui::kGround));
        CHECK (countOf (inert, ui::kTrack, body) == 0);
        CHECK (countOf (inert, ui::kFill, body) == 0);
        CHECK (boundsOf (inert, ui::kInk) == boundsOf (rest, ui::kInk));
    }

    SECTION ("a meter keeps its body and has no active state at all")
    {
        const auto body = bar.body().translated (cell.getX(), cell.getY());

        CHECK (countOf (meter, ui::kTrack, body) > 0);
        CHECK (countOf (meter, ui::kFill, body) > 0);

        /* `hitTest` takes the component's own coordinates, so the refusal is tested against `body()`
           untranslated. Arm 7 found that the two lines here passed the translated rect on 2026-11-14: that
           point is outside the widget in local space whatever the meter flag says, so the check was true for
           the wrong reason and a read-only bar that answered to the pointer looked clean. */
        const auto local = bar.body();
        CHECK_FALSE (bar.hitTest (local.getX() + 4, local.getY() + 4));
        CHECK_FALSE (bar.hitTest (local.getX() + local.getWidth() / 2, local.getY() + local.getHeight() / 2));

        /* The positive control the two lines above need in order to be able to go red for the reason they
           claim: the same point, on the same widget, is a hit as soon as it stops being a meter. */
        bar.setReadOnly (false);
        CHECK (bar.hitTest (local.getX() + 4, local.getY() + 4));
        bar.setReadOnly (true);

        bar.forceActive (true);
        const juce::Image pressedMeter = paint (bar);
        CHECK (pressedMeter.getPixelAt (body.getX(), body.getY()).getARGB()
               == meter.getPixelAt (body.getX(), body.getY()).getARGB());
    }
}

TEST_CASE ("ui: probe: the fill says the engine's value and the words say the dial's")
{
    Kit kit;
    /* §2.2's two content slots on one widget, in the state the plan calls value≠request: the fill is the
       engine's, the words are the control's, and neither is allowed to move the other. */
    const auto cell = juce::Rectangle<int> {40, 90, 264, ui::BarGeometry::bodyHeightAt (kWindowScale)};

    ui::Bar bar {"applied"};
    bar.setRange (0.0, 1.0, 0.0);
    bar.setLabelWords ("COR");
    bar.setValueWords ("-3.5 dB");
    bar.setBounds (cell);
    bar.setValue (0.25, juce::dontSendNotification);

    juce::Image image = sheet();
    render (image, bar);

    const auto body = bar.body().translated (cell.getX(), cell.getY());
    const auto fill = boundsOf (image, ui::kFill);
    const auto ink = boundsOf (image, ui::kInk);

    CHECK (fill.getWidth() == static_cast<int> (std::lround (body.getWidth() * 0.25)));
    CHECK (ink.getWidth() > 0);

    /* The value words begin at the light half's inset inside the body, not at the body's edge and not in the
       label column. */
    CHECK (ink.getX() >= cell.getX());
    CHECK (ink.getX() < body.getX() + ui::BarGeometry::valueInsetAt (kWindowScale) + 4);
}

TEST_CASE ("ui: probe: the pie's datum and its two mirror wedges")
{
    Kit kit;
    const int faceWidth = ui::faceWidthAt (kWindowScale);
    const int faceHeight = ui::faceHeightAt (kWindowScale);
    const auto face = juce::Rectangle<int> {40, 40, faceWidth, faceHeight};

    SECTION ("proportional has no wedge at zero and its datum at 6 o'clock")
    {
        ui::PieDial dial {ui::PieMode::proportional, "grain"};
        dial.setRange (0.0, 1.0, 0.0);
        dial.setBounds (face);
        dial.setValue (0.0, juce::dontSendNotification);

        juce::Image image = sheet();
        render (image, dial);

        CHECK (countOf (image, ui::kFill, face) == 0);

        dial.setValue (1.0, juce::dontSendNotification);
        juce::Image full = sheet();
        render (full, dial);

        const auto swept = boundsOf (full, ui::kFill);
        const double radius = ui::radiusFor ({face.getX(), face.getY(), face.getWidth(), face.getHeight()});

        INFO ("swept bounding box " << swept.toString() << " against a face radius of " << radius);
        CHECK (swept.getWidth() >= static_cast<int> (2 * radius) - 2);
        CHECK (swept.getHeight() >= static_cast<int> (2 * radius) - 2);

        /* A quarter of the range from a 6 o'clock datum, growing clockwise, lands in the lower-left
           quadrant: filled pixels below the centre and left of it, and none below-right. */
        dial.setValue (0.25, juce::dontSendNotification);
        juce::Image quarter = sheet();
        render (quarter, dial);

        const ui::PointF centre = ui::centreOf ({face.getX(), face.getY(), face.getWidth(), face.getHeight()});
        const int probe = static_cast<int> (radius * 0.7);

        CHECK (isToken (quarter, static_cast<int> (centre.x) - probe / 2, static_cast<int> (centre.y) + probe,
                        ui::kFill));
        CHECK (isToken (quarter, static_cast<int> (centre.x) + probe / 2, static_cast<int> (centre.y) + probe,
                        ui::kTrack));
    }

    SECTION ("datumAtZero: no wedge at p = 0, and the ink radial instead")
    {
        ui::PieDial dial {ui::PieMode::datumAtZero, "blend"};
        dial.setRange (-1.0, 1.0, 1.0 / 128.0);
        dial.setBounds (face);
        dial.setValue (0.0, juce::dontSendNotification);

        juce::Image image = sheet();
        render (image, dial);

        CHECK (countOf (image, ui::kFill, face) == 0);

        const auto radial = boundsOf (image, ui::kInk);
        const ui::PointF centre = ui::centreOf ({face.getX(), face.getY(), face.getWidth(), face.getHeight()});

        /* The datum is a 12 o'clock mark: a vertical strip from the rim of the inscribed circle down to the
           centre, one measured stroke wide. The rim — not the face rect's top edge — because the face is
           209 × 218 and the circle is inscribed by the width, leaving the face's own top rows outside it. */
        const double radius = ui::radiusFor ({face.getX(), face.getY(), face.getWidth(), face.getHeight()});
        const int rimRow = static_cast<int> (std::lround (centre.y - radius));

        INFO ("radial bounds " << radial.toString() << ", rim row " << rimRow);
        CHECK (radial.getWidth() == ui::datumRadialWidthAt (kWindowScale));
        CHECK (std::abs (radial.getY() - rimRow) <= 1);
        CHECK (radial.getBottom() >= static_cast<int> (std::lround (centre.y)) - 2);
        CHECK (std::abs (radial.getX() + radial.getWidth() / 2 - static_cast<int> (std::lround (centre.x))) <= 1);
    }

    SECTION ("p = +0.5 and p = −0.5 are mirror images across the vertical")
    {
        auto wedgeFor = [&] (double value)
        {
            ui::PieDial dial {ui::PieMode::datumAtZero, "blend"};
            dial.setRange (-1.0, 1.0, 1.0 / 128.0);
            dial.setBounds (face);
            dial.setValue (value, juce::dontSendNotification);

            juce::Image image = sheet();
            render (image, dial);

            return image;
        };

        const juce::Image positive = wedgeFor (0.5);
        const juce::Image negative = wedgeFor (-0.5);

        const double centreLine = static_cast<double> (face.getX()) + face.getWidth() * 0.5;
        const ui::PointF centre = ui::centreOf ({face.getX(), face.getY(), face.getWidth(), face.getHeight()});
        const double radius = ui::radiusFor ({face.getX(), face.getY(), face.getWidth(), face.getHeight()});

        /* A wedge that grew the wrong way for the law has nothing to hide behind any of the three
           measurements below, and none of them is sensitive to the one thing that is not a shape: the two
           extreme radius lines land exactly on pixel boundaries (the rim at centre ± radius) and the
           rasteriser resolves that pair one pixel apart, so the pixel comparison runs only where the arc is
           well inside the rim and the count comparison carries a fraction of a percent. */
        const int positiveFill = countOf (positive, ui::kFill, face);
        const int negativeFill = countOf (negative, ui::kFill, face);

        INFO ("+ fill " << positiveFill << ", − fill " << negativeFill);
        CHECK (positiveFill > 0);
        CHECK (std::abs (positiveFill - negativeFill) * 1000 <= positiveFill);

        auto centroidX = [&] (const juce::Image& image)
        {
            double sum{};
            int count{};

            for (int y = face.getY(); y < face.getBottom(); ++y)
                for (int x = face.getX(); x < face.getRight(); ++x)
                    if (isToken (image, x, y, ui::kFill))
                    {
                        sum += x;
                        ++count;
                    }

            return count > 0 ? sum / static_cast<double> (count) : centre.x;
        };

        const double positiveCentroid = centroidX (positive);
        const double negativeCentroid = centroidX (negative);

        INFO ("centroid offset from the datum: +" << (positiveCentroid - centreLine) << " vs −"
              << (negativeCentroid - centreLine));
        /* Measured on this host: +44.422 px against −45.430 px, a 1.007 px residue. That is the two extreme
           radius lines — each of which lands exactly on a pixel boundary at centre ± radius — resolved one way
           on one side and the other way on its mirror, and it is recorded in §11 rather than tuned away. */
        CHECK (std::abs ((positiveCentroid - centreLine) + (negativeCentroid - centreLine)) <= 2.0);

        int unmatched{};
        juce::Rectangle<int> firstMiss;
        juce::Rectangle<int> lastMiss;

        /* Two pixels of window, which is the rasteriser's edge resolution on a boundary that lands on a
           pixel line, measured as the centroid residue above. The window is what makes the leg about the
           wedge rather than about that; the direction legs below are strict. */
        auto filledAt = [] (const juce::Image& image, int x, int y)
        {
            for (int dx = -2; dx <= 2; ++dx)
                if (isToken (image, x + dx, y, ui::kFill))
                    return true;

            return false;
        };

        for (int y = face.getY(); y < face.getBottom(); ++y)
            for (int x = face.getX(); x < face.getRight(); ++x)
            {
                const double dx = x - centre.x;
                const double dy = y - centre.y;

                /* Two places are not the wedge's to prove: the rim, where the fill's outermost boundary is
                   the face's own bounds, and the datum column, where the ink radial is painted over the top
                   of it and its own one-pixel edge is what a mirrored comparison would otherwise trip on —
                   measured: the last mismatches this leg ever reported were all in that column. Both are
                   measured strictly, and separately, by the two legs above and the radial leg below. */
                if (std::sqrt (dx * dx + dy * dy) > radius - 3.0)
                    continue;

                if (std::abs (x - centreLine) <= 4.0)
                    continue;

                const bool here = filledAt (positive, x, y);
                const bool there = filledAt (negative, static_cast<int> (std::lround (2 * centreLine)) - x, y);

                if (here != there)
                {
                    if (unmatched == 0)
                        firstMiss = {x, y, 1, 1};

                    lastMiss = {x, y, 1, 1};
                    ++unmatched;
                }
            }

        INFO ("unmatched mirrored pixels, inside the rim and clear of the datum: " << unmatched
              << " first at " << firstMiss.toString() << " last at " << lastMiss.toString());
        CHECK (unmatched == 0);

        /* And the positive one is on the right: clockwise from 12 o'clock is the design's "more wet". */
        const auto right = boundsOf (positive, ui::kFill);
        CHECK (right.getX() + right.getWidth() / 2 >= static_cast<int> (std::lround (centreLine)));
    }

    SECTION ("the corners of the face are not the dial, in the pointer or on the sheet")
    {
        ui::PieDial dial {ui::PieMode::proportional, "grain"};
        dial.setRange (0.0, 1.0, 0.0);
        dial.setBounds (face);

        CHECK (dial.hitTest (face.getWidth() / 2, face.getHeight() / 2));
        CHECK_FALSE (dial.hitTest (1, 1));
        CHECK_FALSE (dial.hitTest (face.getWidth() - 2, face.getHeight() - 2));

        /* The same shape, painted. The hit test has refused the corners since `02` wrote it; the paint filled
           them with `track` until 2026-11-15, so the sheet showed a square and the pointer took a circle and
           the two halves of one widget disagreed about its shape — a corner that lights up and does not drag.
           Now everything the pointer refuses is the sheet's own ground, the disc inside it is tinted, and the
           tint's area is the disc's area rather than the widget's. The rim's own antialiased line is excluded
           on both sides, because a curved edge crossing a pixel grid is the one place the rasteriser is
           allowed to mix. */
        dial.setValue (0.0, juce::dontSendNotification);
        juce::Image image = sheet();
        render (image, dial);

        const ui::Rect faceRect {face.getX(), face.getY(), face.getWidth(), face.getHeight()};
        const ui::PointF centre = ui::centreOf (faceRect);
        const double radius = ui::radiusFor (faceRect);

        int tintedInside{};
        int tintedOutside{};

        for (int y = face.getY(); y < face.getBottom(); ++y)
        {
            for (int x = face.getX(); x < face.getRight(); ++x)
            {
                const double dx = x + 0.5 - centre.x;
                const double dy = y + 0.5 - centre.y;
                const double distance = std::sqrt (dx * dx + dy * dy);

                if (isToken (image, x, y, ui::kGround))
                    continue;

                if (distance <= radius - 1.0)
                    ++tintedInside;
                else if (distance > radius + 1.0)
                    ++tintedOutside;
            }
        }

        const double discArea = std::numbers::pi * radius * radius;
        INFO ("tinted pixels — inside the rim " << tintedInside << " against a disc area of " << discArea
              << ", outside it " << tintedOutside);
        CHECK (tintedOutside == 0);
        CHECK (tintedInside >= static_cast<int> (discArea * 0.97));
        CHECK (tintedInside <= static_cast<int> (discArea * 1.03));
    }
}

TEST_CASE ("ui: probe: the choice bar's body, press and words")
{
    Kit kit;
    const auto box = juce::Rectangle<int> {40, 90, 264, ui::BarGeometry::bodyHeightAt (kWindowScale)};

    ui::ChoiceBar choice {"mode"};
    choice.setBounds (box);
    choice.addChoice ("grain", 1);
    choice.addChoice ("spectral", 2);
    choice.setColour (juce::ComboBox::textColourId, ui::toColour (ui::kInk));
    choice.setSelectedId (2, juce::dontSendNotification);

    juce::Image image = sheet();
    render (image, choice);

    SECTION ("the body is track and the box carries no arrow")
    {
        const auto track = boundsOf (image, ui::kTrack);

        CHECK (track.getX() <= box.getX() + 1);
        CHECK (track.getBottom() >= box.getBottom() - 1);
        CHECK (track.getY() >= box.getY());
    }

    SECTION ("the current choice's words sit at the value inset, cap-aligned to the body")
    {
        /* JUCE's ComboBox draws its current value through a child Label it owns and positions through
           LookAndFeel::positionComboBoxText; there is no accessor for it, so the probe finds it among the
           children. */
        juce::Label* label = nullptr;

        for (auto* child : choice.getChildren())
            if (auto* asLabel = dynamic_cast<juce::Label*> (child); asLabel != nullptr)
                label = asLabel;

        REQUIRE (label != nullptr);

        const int inset = ui::BarGeometry::valueInsetAt (kWindowScale);
        const auto ink = boundsOf (image, ui::kInk);
        const float cap = kit.theme.capHeightOf (ui::TypeRole::barValue,
                                                 ui::Theme::fontScaleFor (kWindowScale));

        CHECK (label->getText() == "spectral");
        CHECK (label->getX() == inset);
        INFO ("inked cap top at " << ink.getY() << " against the box top " << box.getY()
                                  << " and a cap height of " << cap);
        CHECK (ink.getWidth() > 0);
        CHECK (std::abs (ink.getY() - box.getY()) <= 2);
    }

    SECTION ("pressed is fill behind the ink, with no gradient and no outline")
    {
        juce::Image pressed = sheet();
        juce::Graphics g {pressed};
        g.setOrigin (box.getPosition());
        kit.theme.drawComboBox (g, box.getWidth(), box.getHeight(), true, box.getWidth() - 20, 0, 20,
                                box.getHeight(), choice);

        CHECK (isToken (pressed, box.getX() + 4, box.getY() + box.getHeight() / 2, ui::kFill));
        CHECK (countOf (pressed, ui::kTrack, box) == 0);
        CHECK (distinctTokens (pressed).size() == 2);
    }
}

TEST_CASE ("ui: probe: the two panel modes and the word that survives them")
{
    Kit kit;
    const auto sheetBounds = juce::Rectangle<int> {12, 12, 420, 300};

    SECTION ("sheet is ground, ink is ink")
    {
        ui::Panel panel {"sheet"};
        panel.setBounds (sheetBounds);

        juce::Image image = sheet();
        render (image, panel);

        CHECK (countOf (image, ui::kGround, sheetBounds) == sheetBounds.getWidth() * sheetBounds.getHeight());
    }

    SECTION ("ink fills ink and the ink-field words are ground")
    {
        ui::Panel panel {"ink", ui::Panel::Mode::ink};
        panel.setBounds (sheetBounds);

        ui::Text title {"wordmark", "ENTANGLE", ui::TypeRole::wordmark, ui::TextAlignment::left,
                        ui::TextSurface::inkField};
        title.setBounds (panel.contentArea().withHeight (ui::resolve (ui::TypeRole::wordmark, 1.0) * 2));

        /* addAndMakeVisible, not addChildComponent: JUCE's paint pass skips a child whose visibility flag is
           down, and a component built without a peer has it down until something raises it. This is also what
           `03`'s sheet does, so the probe is not inventing a state production will not create. */
        panel.addAndMakeVisible (title);

        juce::Image image = sheet();
        render (image, panel);

        const auto titleOnSheet = title.getBounds().translated (sheetBounds.getX(), sheetBounds.getY());
        const int groundWords = countOf (image, ui::kGround, titleOnSheet);

        INFO ("title box on the sheet: " << titleOnSheet.toString() << ", ground pixels in it: " << groundWords);
        CHECK (isToken (image, sheetBounds.getX() + 2, sheetBounds.getY() + 2, ui::kInk));
        CHECK (title.getWidth() > 0);
        CHECK (groundWords > 0);
    }
}

/* `04` criterion 6: which tint carries which signal. A colour *count* cannot answer this — three tints in the
   wrong order pass a palette scan — so the leg asks where each band actually sits, fed a flat window whose
   three values are 20 dB apart and whose gate sits clear of all three.

   The panels are at the box size the grid gives them, because the column count, the trace thickness and the
   axis all come from the rect; their position is a margin rather than the sheet's, because the probe canvas
   is smaller than the sheet and no position changes which tint carries which bus. */
TEST_CASE ("ui: probe: the display panels carry their traces in the spec's tint order")
{
    Kit kit;
    const InkFeed feed;
    const ui::Rect cell = ui::Grid::reference().span (2, 2, 2);
    const auto bounds = juce::Rectangle<int> { 8, 8, cell.w, cell.h };

    SECTION ("boxes 11-12: A is track, B is fill, the convolved stream is trace")
    {
        ui::EnvelopePanel envelope;
        envelope.setBounds (bounds);
        envelope.setAxisDbRange (-90.0, 0.0);
        envelope.setGateDb (-30.0);
        envelope.setChannelCount (2);
        envelope.setEnvelopes (feed.mainA.data(), feed.sideB.data(), feed.conv.data(), InkFeed::count,
                               InkFeed::secondsPerReading, true);

        juce::Image image = sheet();
        render (image, envelope);

        const auto field = envelope.contentArea().translated (bounds.getX(), bounds.getY());
        const double mainA = centroidY (image, ui::kTrack, field);
        const double sideB = centroidY (image, ui::kFill, field);
        const double convolved = centroidY (image, ui::kTrace, field);
        const int thickness = ui::traceThicknessAt (kWindowScale);

        /* Lower on the panel is quieter, and the feed is −80, −60 and −40 dBFS in the spec's order. Swapping
           two tints, or publishing one envelope into another's field, moves these two comparisons. */
        INFO ("band centroids — A " << mainA << ", B " << sideB << ", conv " << convolved);
        CHECK (mainA > sideB + thickness);
        CHECK (sideB > convolved + thickness);

        /* One ribbon each, of the light half's thickness. Ink-on-ink traces (arm 10) leave no pixels here at
           all, and a stroke would leave two rows of them. */
        CHECK (boundsOf (image, ui::kTrack).getHeight() == thickness);
        CHECK (boundsOf (image, ui::kFill).getHeight() == thickness);
        CHECK (boundsOf (image, ui::kTrace).getHeight() == thickness);
    }

    SECTION ("boxes 7-8: min on track and max on fill, straddling the unity rule — and no third tint")
    {
        ui::ResponsePanel response;
        response.setBounds (bounds);
        response.setCorrectionRange (36.0);
        response.setCorrections (feed.minimum.data(), feed.maximum.data(), InkFeed::count,
                                 InkFeed::secondsPerReading, true);

        juce::Image image = sheet();
        render (image, response);

        const auto field = response.contentArea().translated (bounds.getX(), bounds.getY());
        const double low = centroidY (image, ui::kTrack, field);
        const double high = centroidY (image, ui::kFill, field);
        const double rule = static_cast<double> (response.unityRuleY() + bounds.getY());

        INFO ("min band " << low << ", max band " << high << ", unity rule row " << rule);
        CHECK (low > rule);
        CHECK (high < rule);
        /* Two traces, two tints: the third tint belongs to the envelope panel and has no business here. */
        CHECK (countOf (image, ui::kTrace, field) == 0);
    }
}

/* `04` criterion 10: inside an ink field the tints are the ink, nothing is stroked, graduated or laid on with
   alpha, and the panel's one rule is the only line drawn. Word rows are excluded from the palette pass —
   glyph antialiasing is a designed blend, and the file's own rule is that a palette leg runs where it will
   not fail on one. */
TEST_CASE ("ui: probe: the ink field carries one rule and nothing the palette has no name for")
{
    Kit kit;
    const InkFeed feed;
    const ui::Rect cell = ui::Grid::reference().span (2, 2, 2);
    const auto bounds = juce::Rectangle<int> { 8, 8, cell.w, cell.h };

    ui::EnvelopePanel envelope;
    envelope.setBounds (bounds);
    envelope.setAxisDbRange (-90.0, 0.0);
    envelope.setGateDb (-30.0);
    envelope.setChannelCount (2);
    envelope.setEnvelopes (feed.mainA.data(), feed.sideB.data(), feed.conv.data(), InkFeed::count,
                           InkFeed::secondsPerReading, true);

    juce::Image image = sheet();
    render (image, envelope);

    const auto field = envelope.contentArea().translated (bounds.getX(), bounds.getY());
    std::set<std::uint32_t> tokens;
    const int offPalette
        = countOffPalette (image, field, wordRectsOf (envelope, bounds.getPosition()), tokens);

    SECTION ("every pixel between the words is a flat token")
    {
        INFO ("pixels inside the field that are none of the five: " << offPalette);
        CHECK (offPalette == 0);
    }

    SECTION ("and the tokens it does hold are ink, the three trace tints and the rule")
    {
        const std::set<std::uint32_t> expected { ui::kGround, ui::kFill, ui::kInk, ui::kTrack, ui::kTrace };
        CHECK (tokens == expected);
    }

    SECTION ("the gate rule is the only line, at the row the light half gives for −30 dB")
    {
        const std::vector<int> rows = fullWidthRows (image, ui::kGround, field);
        const int measured = rows.empty() ? -1 : rows.front();

        INFO ("full-width rule rows: " << rows.size() << ", first at " << measured << ", predicted "
                                       << envelope.gateRuleY() + bounds.getY());
        REQUIRE (rows.size() == 1);
        CHECK (rows.front() == envelope.gateRuleY() + bounds.getY());
    }

    SECTION ("the field is not outlined: a pixel outside each edge is the sheet")
    {
        CHECK (isToken (image, bounds.getX() - 1, bounds.getY() - 1, ui::kGround));
        CHECK (isToken (image, bounds.getRight(), bounds.getY() - 1, ui::kGround));
        CHECK (isToken (image, bounds.getX() - 1, bounds.getBottom(), ui::kGround));
        CHECK (isToken (image, bounds.getRight(), bounds.getBottom(), ui::kGround));
    }

    SECTION ("the response panel holds its one unity rule and no fourth tint either")
    {
        ui::ResponsePanel response;
        response.setBounds (bounds);
        response.setCorrectionRange (36.0);
        response.setCorrections (feed.minimum.data(), feed.maximum.data(), InkFeed::count,
                                 InkFeed::secondsPerReading, true);

        juce::Image pair = sheet();
        render (pair, response);

        const auto area = response.contentArea().translated (bounds.getX(), bounds.getY());
        std::set<std::uint32_t> found;
        const int offenders
            = countOffPalette (pair, area, wordRectsOf (response, bounds.getPosition()), found);
        const std::vector<int> rows = fullWidthRows (pair, ui::kGround, area);
        const int measured = rows.empty() ? -1 : rows.front();

        INFO ("off-palette: " << offenders << ", rule rows: " << rows.size() << " first at " << measured
                              << ", predicted " << (response.unityRuleY() + bounds.getY()));
        CHECK (offenders == 0);
        REQUIRE (rows.size() == 1);
        CHECK (rows.front() == response.unityRuleY() + bounds.getY());
        CHECK (found.count (ui::kTrace) == 0);
    }
}

/* `03` c1/c2: the traces stop at the words, and the rects that guarantee it are the light half's answer for
   the words actually painted. The feed crosses every word row: on a −90…0 dBFS axis the loud/quiet/middle
   triple lays the A ribbon (−3.1 dBFS) through the top row — the ceiling label and the readout — and the B
   ribbon (−85 dBFS) through the floor label; ±35 on the ±36 axis puts the response's maximum through its top
   row and its minimum through the bottom one. Strip the pads and every leg below has trace pixels to find. */
TEST_CASE ("ui: probe: no trace pixel lies inside an ink panel's word pad")
{
    Kit kit;

    /* The full two-cell span, and a canvas grown to fit it: the file's 420 rows would clip the floor row
       of a 472-row panel off-sheet, and the floor label is half of what this case is about. */
    const ui::Rect cell = ui::Grid::reference().span (2, 2, 2);
    const auto bounds = juce::Rectangle<int> { 8, 8, cell.w, cell.h };

    auto canvas = [cell]
    {
        juce::Image image {juce::Image::ARGB, cell.w + 16, cell.h + 16, true};
        juce::Graphics g {image};
        g.fillAll (ui::toColour (ui::kGround));
        return image;
    };

    constexpr std::size_t count = 200;
    std::array<float, count> loud;
    std::array<float, count> quiet;
    std::array<float, count> middle;
    /* −3.1 dBFS, −85 dBFS and −25 dBFS: the top row, the bottom row and the clear middle of the field. */
    loud.fill (0.7f);
    quiet.fill (0.0000562f);
    middle.fill (0.056f);

    auto local = [] (const juce::Rectangle<int>& r)
    { return ui::Rect { r.getX(), r.getY(), r.getWidth(), r.getHeight() }; };

    /* The expected pads, re-derived from the panel's own children (constructor order = slot order) and the
       same measurements — so the drawn set and the light half's answer are two computations that must land
       on the same rects, not one reading itself. */
    auto expectedPads = [&] (const juce::Component& panel, const std::vector<const ui::Text*>& words)
    {
        const float ramp = ui::Theme::fontScaleFor (kWindowScale);
        auto advance = [&] (const ui::Text* word)
        { return static_cast<int> (std::ceil (kit.theme.measureText (word->getText(), ui::TypeRole::figure,
                                                                     ramp).extent.advancePx)); };

        return ui::inkLabelBands (ui::InkLabelSlots { local (words[0]->getBounds()),
                                                      local (words[1]->getBounds()),
                                                      local (words[2]->getBounds()) },
                                  ui::InkLabelWidths { advance (words[0]), advance (words[1]),
                                                       advance (words[2]) },
                                  kWindowScale, local (dynamic_cast<const ui::Panel&> (panel).contentArea()));
    };

    auto wordsOf = [] (const juce::Component& panel)
    {
        std::vector<const ui::Text*> words;
        for (auto* child : panel.getChildren())
            if (const auto* asText = dynamic_cast<const ui::Text*> (child); asText != nullptr)
                words.push_back (asText);
        return words;
    };

    /* Every pixel of one pad is the ink, the word's own ground, or a blend of exactly those two; no trace
       tint survives inside the ring at all. */
    auto padIsClean = [&] (const juce::Image& image, const juce::Rectangle<int>& pad)
    {
        int tracePixels = 0;
        int aliens = 0;

        for (int y = pad.getY(); y < pad.getBottom(); ++y)
            for (int x = pad.getX(); x < pad.getRight(); ++x)
            {
                tracePixels += argbOf (image, x, y) == ui::kTrack;
                tracePixels += argbOf (image, x, y) == ui::kFill;
                tracePixels += argbOf (image, x, y) == ui::kTrace;
                aliens += betweenTokens (image, x, y, ui::kInk, ui::kGround) ? 0 : 1;
            }

        return std::pair { tracePixels, aliens };
    };

    SECTION ("boxes 11-12: A crosses the ceiling and readout rows, B the floor row, and none reaches a word")
    {
        ui::EnvelopePanel envelope;
        envelope.setBounds (bounds);
        envelope.setAxisDbRange (-90.0, 0.0);
        envelope.setGateDb (-30.0);
        envelope.setChannelCount (2);
        envelope.setEnvelopes (loud.data(), quiet.data(), middle.data(), count, 0.01, true);

        juce::Image image = canvas();
        render (image, envelope);

        const auto field = envelope.contentArea().translated (bounds.getX(), bounds.getY());
        const std::array<ui::Rect, 3>& pads = envelope.labelPads();

        CHECK (pads == expectedPads (envelope, wordsOf (envelope)));

        /* The premise, read off the image rather than re-derived: on the pad's own rows the band exists
           immediately left of the ring — so the zeros below count a shielded crossing, not an absent
           trace. A is `track` and crosses the top row (both top pads); B is `fill` and the bottom one. */
        CHECK (countOf (image, ui::kTrack, field) > 0);
        CHECK (countOf (image, ui::kFill, field) > 0);

        for (int i = 0; i < 3; ++i)
        {
            const auto& here = pads[static_cast<std::size_t> (i)];
            const juce::Rectangle<int> pad { here.x + bounds.getX(), here.y + bounds.getY(), here.w, here.h };
            const auto crossing = i == 1 ? ui::kFill : ui::kTrack;

            INFO ("pad " << i << " " << pad.toString());
            CHECK (pad.getWidth() > 0);
            CHECK (field.contains (pad));
            /* The band on the pad's own rows, right up to the ring on whichever side the slot leaves —
               the floor word fills its quarter, so its margin is on the right. */
            CHECK (countOf (image, crossing, { field.getX(), pad.getY(), pad.getX() - field.getX(),
                                               pad.getHeight() })
                       + countOf (image, crossing,
                                  { pad.getRight(), pad.getY(), field.getRight() - pad.getRight(),
                                    pad.getHeight() })
                   > 0);

            const auto [tracePixels, aliens] = padIsClean (image, pad);
            CHECK (tracePixels == 0);
            CHECK (aliens == 0);
        }
    }

    SECTION ("boxes 7-8: the maximum crosses the top row, the minimum the bottom, neither a word")
    {
        std::array<float, count> minimum;
        std::array<float, count> maximum;
        minimum.fill (-35.0f);
        maximum.fill (35.0f);

        ui::ResponsePanel response;
        response.setBounds (bounds);
        response.setCorrectionRange (36.0);
        response.setCorrections (minimum.data(), maximum.data(), count, 0.01, true);

        juce::Image image = canvas();
        render (image, response);

        const auto field = response.contentArea().translated (bounds.getX(), bounds.getY());
        const std::array<ui::Rect, 3>& pads = response.labelPads();

        CHECK (pads == expectedPads (response, wordsOf (response)));

        /* The same premise read off the image: the maximum (fill) crosses the top row and the minimum
           (track) the bottom one, on the pad's own rows, right up to the ring. */
        CHECK (countOf (image, ui::kFill, field) > 0);
        CHECK (countOf (image, ui::kTrack, field) > 0);

        for (int i = 0; i < 3; ++i)
        {
            const auto& here = pads[static_cast<std::size_t> (i)];
            const juce::Rectangle<int> pad { here.x + bounds.getX(), here.y + bounds.getY(), here.w, here.h };
            const auto crossing = i == 1 ? ui::kTrack : ui::kFill;

            INFO ("pad " << i << " " << pad.toString());
            CHECK (pad.getWidth() > 0);
            CHECK (field.contains (pad));
            CHECK (countOf (image, crossing, { field.getX(), pad.getY(), pad.getX() - field.getX(),
                                               pad.getHeight() })
                       + countOf (image, crossing,
                                  { pad.getRight(), pad.getY(), field.getRight() - pad.getRight(),
                                    pad.getHeight() })
                   > 0);

            const auto [tracePixels, aliens] = padIsClean (image, pad);
            CHECK (tracePixels == 0);
            CHECK (aliens == 0);
        }
    }
}

TEST_CASE ("ui: probe: the button is flat and two-token")
{
    Kit kit;
    const auto bounds = juce::Rectangle<int> {40, 90, 120, 40};

    /* The word inside a bypass button is JUCE's own drawButtonText pass, in the theme's ink and — until
       `03` overrides getTextButtonFont — JUCE's default face, so the exact-token legs run on a button with no
       word and the labelled one is measured as a two-token canvas. */
    juce::TextButton button {"bypass"};
    button.setButtonText ({});
    button.setBounds (bounds);

    juce::Image atRest = sheet();
    render (atRest, button);

    CHECK (countOf (atRest, ui::kTrack, bounds) == bounds.getWidth() * bounds.getHeight());

    button.setToggleState (true, juce::dontSendNotification);
    juce::Image engaged = sheet();
    render (engaged, button);

    CHECK (countOf (engaged, ui::kFill, bounds) == bounds.getWidth() * bounds.getHeight());

    button.setToggleState (false, juce::dontSendNotification);
    button.setEnabled (false);
    juce::Image inert = sheet();
    render (inert, button);

    CHECK (countOf (inert, ui::kGround, bounds) == bounds.getWidth() * bounds.getHeight());

    SECTION ("a labelled button adds ink and nothing else")
    {
        juce::TextButton labelled {"bypass"};
        labelled.setButtonText ("bypass");
        labelled.setBounds (bounds);

        juce::Image image = sheet();
        render (image, labelled);

        /* The word is antialiased against the body, so the honest form of criterion 7 here is not
           "every pixel is a token" but "every pixel is a blend of the two tokens it lies between": a colour
           whose red, green and blue each sit inside the range the pair spans is a rasteriser artefact of
           ink-on-track, and anything outside it is a new colour the design does not have. */
        int offPalette{};

        for (int y = bounds.getY(); y < bounds.getBottom(); ++y)
            for (int x = bounds.getX(); x < bounds.getRight(); ++x)
                if (! betweenTokens (image, x, y, ui::kTrack, ui::kInk))
                    ++offPalette;

        INFO ("pixels outside the track–ink span: " << offPalette);
        CHECK (offPalette == 0);
    }
}

TEST_CASE ("ui: probe: the colour ids the kit relies on are the theme's own")
{
    Kit kit;
    /* Criterion 11: nothing here invents an id. Every id the kit reads is printed with the value this theme
       gives it, so §10 records what the painting depends on rather than a claim about it. The ids that come
       out not-one-of-the-five are the ones the kit must therefore override rather than colour, which is the
       list `Theme::drawButtonBackground` and friends exist for. */
    const std::vector<std::pair<juce::String, int>> reliedOn {
        {"ResizableWindow::backgroundColourId", juce::ResizableWindow::backgroundColourId},
        {"Slider::trackColourId", juce::Slider::trackColourId},
        {"Slider::thumbColourId", juce::Slider::thumbColourId},
        {"Slider::textBoxHighlightColourId", juce::Slider::textBoxHighlightColourId},
        {"ComboBox::textColourId", juce::ComboBox::textColourId},
        {"ComboBox::backgroundColourId", juce::ComboBox::backgroundColourId},
        {"ComboBox::arrowColourId", juce::ComboBox::arrowColourId},
        {"ComboBox::buttonColourId", juce::ComboBox::buttonColourId},
        {"Label::textColourId", juce::Label::textColourId},
        {"TextButton::buttonColourId", juce::TextButton::buttonColourId},
        {"TextButton::buttonOnColourId", juce::TextButton::buttonOnColourId},
        {"TextButton::textColourOffId", juce::TextButton::textColourOffId},
        {"ToggleButton::tickDisabledColourId", juce::ToggleButton::tickDisabledColourId},
        {"TooltipWindow::backgroundColourId", juce::TooltipWindow::backgroundColourId},
        {"TooltipWindow::textColourId", juce::TooltipWindow::textColourId},
        {"TooltipWindow::outlineColourId", juce::TooltipWindow::outlineColourId},
    };

    const std::set<std::uint32_t> five {ui::kGround, ui::kFill, ui::kTrack, ui::kTrace, ui::kInk};
    std::vector<juce::String> notFive;

    for (const auto& [name, id] : reliedOn)
    {
        const std::uint32_t value = static_cast<std::uint32_t> (kit.theme.findColour (id).getARGB());
        WARN (name << " → 0x" << std::hex << value << std::dec);

        if (five.count (value) == 0)
            notFive.push_back (name);
    }

    /* The kit never paints with an id it has not either set or overridden: the four it overrides by drawing
       (the slider body/thumb/outline, the combo box, the button background) are allowed to answer with
       something else, because the answer is never used. This leg's teeth are the ids it *reads* — the two
       text ids — and those must be tokens. */
    INFO ("ids outside the five: " << [&notFive]
                                   {
                                       juce::String list;
                                       for (const auto& name : notFive)
                                           list += name + " ";
                                       return list;
                                   }().toRawUTF8());

    const std::uint32_t labelInk = static_cast<std::uint32_t> (kit.theme.findColour (juce::Label::textColourId).getARGB());
    const std::uint32_t comboInk = static_cast<std::uint32_t> (kit.theme.findColour (juce::ComboBox::textColourId).getARGB());

    CHECK (labelInk == ui::kInk);
    CHECK (comboInk == ui::kInk);
}

TEST_CASE ("ui: probe: the kit's geometry follows the window scale, not the window's guesses")
{
    /* Criterion 12's other half in pixels: at k = 1 and k = 3.778 the same component draws at the ratio of
       those two numbers, because both the geometry and the ramp go through the single scale the Theme
       holds. */
    const int bodyAtRef = ui::BarGeometry::bodyHeightAt (kWindowScale);
    const int bodyAtOne = ui::BarGeometry::bodyHeightAt (1.0);

    SECTION ("a bar at k = 1")
    {
        Kit kit {1.0};
        ui::Bar bar {"level"};
        bar.setRange (0.0, 1.0, 0.0);
        bar.setBounds ({10, 10, 70, bodyAtOne});
        bar.setValue (0.5, juce::dontSendNotification);

        juce::Image image = sheet();
        render (image, bar);

        const auto fill = boundsOf (image, ui::kFill);

        CHECK (ui::BarGeometry::insetAt (1.0) == 1);
        CHECK (bodyAtRef == 67);
        CHECK (bodyAtOne == 18);
        CHECK (fill.getY() == 10 + 1);
        CHECK (fill.getHeight() == bodyAtOne - 2);
        CHECK (fill.getWidth() == 35);
    }

    SECTION ("a bar at k = 2")
    {
        Kit kit {2.0};
        ui::Bar bar {"level"};
        bar.setRange (0.0, 1.0, 0.0);
        bar.setBounds ({10, 10, 140, ui::BarGeometry::bodyHeightAt (2.0)});
        bar.setValue (0.5, juce::dontSendNotification);

        juce::Image image = sheet();
        render (image, bar);

        CHECK (ui::BarGeometry::bodyHeightAt (2.0) == 35);
        CHECK (ui::BarGeometry::insetAt (2.0) == 2);
        CHECK (boundsOf (image, ui::kFill).getY() == 12);
        CHECK (boundsOf (image, ui::kFill).getWidth() == 70);
    }
}

int main (int argc, char** argv)
{
    /* Own main, for UiJuceTests' stated reasons: an Image, a Typeface and the glyph cache all need JUCE's
       GUI side up, and shutdownJuce_GUI is what releases them. Nothing here creates a peer, so the software
       rasteriser is happy with no display (INDEX §4). CATCH_AMALGAMATED_CUSTOM_MAIN keeps this the only main
       and the binary to one Catch2. */
    juce::ScopedJuceInitialiser_GUI gui;

    Catch::Session session;
    return session.run (argc, argv);
}
