#include "HarnessShell.hpp"

#include <cmath>

namespace harness
{

/* The twelve triples engine::gateLayout accepts, in one table shared by every consumer: a section may
   select a subset at its own shape and a matrix runs all twelve. A function-local static because
   juce::AudioChannelSet is not a literal type, so the BusSetups these point at are dynamically initialised
   and a namespace-scope array here would be a static-initialisation-order dependency across two binaries. */
const std::array<AcceptedLayout, 12> &acceptedLayouts()
{
    static const std::array<AcceptedLayout, 12> layouts{{
        AcceptedLayout{ "(1,0,1)", &kMonoNoB, 1, 0, 1, 1, "no sidechain",
                       { 0 }, { engine::kSilentSource } },
        AcceptedLayout{ "(1,1,1)", &kMonoWithMonoB, 1, 1, 1, 1, "broadcast",
                       { 0 }, { 0 } },
        AcceptedLayout{ "(1,2,1)", &kMonoWithB, 1, 2, 1, 1, "consolidated",
                       { 0 }, { engine::kConsolidatedSource } },
        AcceptedLayout{ "(1,3,1)", &kMonoWithThreeB, 1, 3, 1, 1, "consolidated, non-dyadic 1/3",
                       { 0 }, { engine::kConsolidatedSource } },
        AcceptedLayout{ "(1,4,1)", &kMonoWithFourB, 1, 4, 1, 1, "consolidated, 1/4",
                       { 0 }, { engine::kConsolidatedSource } },
        AcceptedLayout{ "(1,5,1)", &kMonoWithFiveB, 1, 5, 1, 1, "consolidated, non-dyadic 1/5",
                       { 0 }, { engine::kConsolidatedSource } },
        AcceptedLayout{ "(1,6,1)", &kMonoWithSixB, 1, 6, 1, 1, "consolidated, non-dyadic 1/6",
                       { 0 }, { engine::kConsolidatedSource } },
        AcceptedLayout{ "(1,7,1)", &kMonoWithSevenB, 1, 7, 1, 1, "consolidated, non-dyadic 1/7",
                       { 0 }, { engine::kConsolidatedSource } },
        AcceptedLayout{ "(1,8,1)", &kMonoWithEightB, 1, 8, 1, 1, "consolidated, the ceiling",
                       { 0 }, { engine::kConsolidatedSource } },
        AcceptedLayout{ "(2,0,2)", &kStereoNoB, 2, 0, 2, 2, "no sidechain",
                       { 0, 1 }, { engine::kSilentSource, engine::kSilentSource } },
        AcceptedLayout{ "(2,1,2)", &kStereoWithMonoB, 2, 1, 2, 2, "broadcast to both slots",
                       { 0, 1 }, { 0, 0 } },
        AcceptedLayout{ "(2,2,2)", &kStereoWithB, 2, 2, 2, 2, "diagonal",
                       { 0, 1 }, { 0, 1 } },
    }};
    return layouts;
}

const AcceptedLayout *acceptedLayout(int chA, int chB) noexcept
{
    for (const AcceptedLayout &layout : acceptedLayouts())
        if (layout.chA == chA && layout.chB == chB)
            return &layout;
    return nullptr;
}

MatrixCell matrixCellOf(const AcceptedLayout &layout, const Shape &shape,
                        const char *displayName, const char *family,
                        entangle::EngineMode mode, int irLength) noexcept
{
    return MatrixCell{ displayName != nullptr ? displayName : layout.name,
                       layout.bus,
                       shape,
                       layout.chA,
                       layout.chB,
                       layout.chOut,
                       layout.processed,
                       family != nullptr ? family : layout.family,
                       layout.a,
                       layout.b,
                       mode,
                       mode == entangle::EngineMode::LiveIr ? irLength : 0 };
}

Stream renderOf(const MatrixCell &cell, const Stream &a, const Stream *side,
                const std::vector<int> &blocks)
{
    auto processor = makeProcessor();
    if (!configure(*processor, *cell.bus, cell.shape, cell.mode, cell.irLength)
        || !parkLevelStage(*processor))
        return {};
    return render(*processor, a, side, blocks);
}

juce::String slotModelName(const MatrixCell &cell, std::size_t slot)
{
    const std::uint16_t source = cell.b[slot];
    if (source == engine::kSilentSource)
        return "A" + juce::String(static_cast<int>(cell.a[slot])) + " x silence";
    if (source == engine::kConsolidatedSource)
        return "A" + juce::String(static_cast<int>(cell.a[slot])) + " x mean(B0..B"
               + juce::String(cell.chB - 1) + ")";
    return "A" + juce::String(static_cast<int>(cell.a[slot])) + " x B"
           + juce::String(static_cast<int>(source));
}

Stream slotModel(const MatrixCell &cell, const Stream &a, std::size_t slot, const Stream &side,
                 const std::vector<int> &blocks)
{
    const Stream oneA{ a[cell.a[slot]] };
    const std::uint16_t source = cell.b[slot];
    if (source == engine::kConsolidatedSource)
        return renderReference(cell.shape, oneA, side, 1, cell.chB, blocks, kMatrixMix,
                               entangle::ChainVariant::Shipped, cell.mode, cell.irLength);
    const Stream oneB{ side[source] };
    return renderReference(cell.shape, oneA, oneB, 1, 1, blocks, kMatrixMix,
                           entangle::ChainVariant::Shipped, cell.mode, cell.irLength);
}

Stream monoPairModel(const MatrixCell &cell, const Stream &a, std::size_t slot, const Stream &side,
                     std::size_t sideChannel, float scale, const std::vector<int> &blocks)
{
    if (cell.mode == entangle::EngineMode::LiveIr && std::abs(scale - 1.0f) > 1e-6f)
    {
        std::cout << "  FAIL monoPairModel asked for scale " << scale
                  << " on a live-IR cell: mode 2's kernel is unit-L2, so folding is not a scale on the "
                     "output — foldedMeanModel is the consolidated reference\n";
        return {};
    }
    const Stream oneA{ a[cell.a[slot]] };
    const Stream oneB{ side[sideChannel] };
    return scaledCopy(renderReference(cell.shape, oneA, oneB, 1, 1, blocks, kMatrixMix,
                                      entangle::ChainVariant::Shipped, cell.mode, cell.irLength),
                      scale);
}

Stream foldedMeanModel(const MatrixCell &cell, const Stream &a, std::size_t slot, const Stream &side,
                       const std::vector<int> &blocks)
{
    const Stream oneA{ a[cell.a[slot]] };
    const Stream folded = meanWithOneReciprocal(
        side, 1.0f / static_cast<float>(cell.chB));
    /* One side channel, so the reference's own scheduler does no fold: the mean this harness computed is the
       stream the engine sees, which is the whole claim for a consolidated slot in mode 2. */
    return renderReference(cell.shape, oneA, folded, 1, 1, blocks, kMatrixMix,
                           entangle::ChainVariant::Shipped, cell.mode, cell.irLength);
}

}
