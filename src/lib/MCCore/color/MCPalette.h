#pragma once

#include "main/MCGameContext.h"
#include "vfx/MCVfx.h"

/// <summary>
/// Port (co-op): paint schemes the port adds after the game's own 119, which have no green.
/// </summary>
namespace MCPortPaintSchemes
{
    /// <summary>The game's paint schemes (fade.tbl and gfade.tbl alike: 151 tables, 32 of them haze).</summary>
    inline constexpr int32_t GameSchemes = 119;

    /// <summary>
    /// Whether a paint scheme may use palette entry <paramref name="entry"/>: a plain colour that is the same in the
    /// Gold campaign's palette (hb.pal) and the expansion's (ghb.pal). Left out are the system's colours (0 to 9 and
    /// 246 to 255); the entries AlphaPal.ini makes see-through lights (the even ones from 96 to 128), which a mirrored
    /// sprite is blended through (<c>CopySprite</c>); the ones the two palettes hold different colours in (some of 88
    /// to 159, of which only the odd greens 97 to 111 are let through); and the water's animated ones (216 to 223).
    /// </summary>
    constexpr bool IsPaintEntry(uint8_t entry)
    {
        const bool system = entry < 10 || entry > 245;
        const bool sharedGreen = entry >= 97 && entry <= 111 && entry % 2 != 0;
        const bool lightOrTerrain = entry >= 88 && entry <= 159 && !sharedGreen;
        const bool water = entry >= 216 && entry <= 223;
        return !system && !lightOrTerrain && !water;
    }

    /// <summary>
    /// The host's gold as the main colour with dark forest green as the second: the game's scheme 31 (the host's, gold
    /// with navy) with its second colour's nine palette entries (48 to 56) turned to the palette's forest greens
    /// instead of navy.
    /// </summary>
    inline constexpr int32_t GoldWithForestGreen = GameSchemes;
    /// <summary>The scheme <see cref="GoldWithForestGreen"/> is made from.</summary>
    inline constexpr int32_t GoldWithForestGreenBase = 31;
    /// <summary>The first paint entry of a scheme's second colour.</summary>
    inline constexpr int32_t SecondFirstEntry = 48;
    /// <summary>
    /// The palette entries of the forest green for paint entries 48 to 56, darkest first, step for step with scheme
    /// 31's navy there: #041400, #041400, #0C2404, #103408, #18450C, #205914, #345D20, #49652C, #49652C (the terrain
    /// greens both palettes share, the odd entries 97 to 109). The even entries between them are light effects and
    /// differ in the expansion (<see cref="IsPaintEntry"/>): with them a mirrored sprite shows white, and the expansion
    /// shows blue.
    /// </summary>
    inline constexpr std::array<uint8_t, 9> ForestGreenSecond = {97, 97, 99, 101, 103, 105, 107, 109, 109};

    /// <summary>
    /// A deep crimson as the main colour with navy as the second: the game's scheme 67 (red with navy) with its main
    /// colour's eight palette entries (40 to 47) turned deeper, its bright end to the palette's pure reds.
    /// </summary>
    inline constexpr int32_t CrimsonWithNavy = GameSchemes + 1;
    /// <summary>The scheme <see cref="CrimsonWithNavy"/> is made from.</summary>
    inline constexpr int32_t CrimsonWithNavyBase = 67;
    /// <summary>The first paint entry of a scheme's main colour.</summary>
    inline constexpr int32_t MainFirstEntry = 40;
    /// <summary>
    /// The palette entries of the crimson for paint entries 40 to 47, darkest first: #241410, #351810, #411C14,
    /// #5D1C14, #690000 (twice), #AA0000 (twice). Entries 237 and 238 are static (the game animates only the water's,
    /// 216 to 223).
    /// </summary>
    inline constexpr std::array<uint8_t, 8> CrimsonMain = {41, 203, 57, 58, 237, 237, 238, 238};

    static_assert(std::ranges::all_of(ForestGreenSecond, IsPaintEntry) &&
                      std::ranges::all_of(CrimsonMain, IsPaintEntry),
                  "a paint scheme's colours must be plain ones that both campaigns' palettes share");

    /// <summary>
    /// <paramref name="fadeTables"/> with the port's schemes added after the game's, when they hold exactly the game's
    /// tables (the two haze sets of <paramref name="numBitmapHazeLevels"/> and <see cref="GameSchemes"/>); otherwise as
    /// they are, and the port's schemes draw unpainted (<see cref="MCPalette::GetFadeTable"/> has none past the end).
    /// </summary>
    inline std::vector<uint8_t> WithPortSchemes(std::vector<uint8_t> fadeTables, int32_t numBitmapHazeLevels)
    {
        constexpr size_t tableSize = 256;
        const size_t gameTables = static_cast<size_t>(numBitmapHazeLevels) * 2 + GameSchemes;
        if (numBitmapHazeLevels < 0 || fadeTables.size() != gameTables * tableSize)
        {
            return fadeTables;
        }

        // Each port scheme is a game scheme with one colour's palette entries replaced, in scheme number order.
        const auto add = [&](int32_t baseScheme, int32_t firstEntry, std::span<const uint8_t> entries)
        {
            const size_t base =
                (static_cast<size_t>(numBitmapHazeLevels) * 2 + static_cast<size_t>(baseScheme)) * tableSize;
            std::vector<uint8_t> scheme(fadeTables.begin() + static_cast<ptrdiff_t>(base),
                                        fadeTables.begin() + static_cast<ptrdiff_t>(base + tableSize));
            std::ranges::copy(entries, scheme.begin() + firstEntry);
            fadeTables.insert(fadeTables.end(), scheme.begin(), scheme.end());
        };
        add(GoldWithForestGreenBase, SecondFirstEntry, ForestGreenSecond);
        add(CrimsonWithNavyBase, MainFirstEntry, CrimsonMain);
        return fadeTables;
    }
}

/// <summary>
/// The game palette and its fade tables (256-byte index translations: the haze levels and the actors' fades), as a
/// palette FIT file describes them.
/// </summary>
/// <remarks>
/// <para>Original source: <c>color\color.cpp</c>. The FIT's "Palette" block names the <c>.pal</c> file
/// ("PaletteFileName": <c>uint16 firstColor, uint16 numColors</c>, then the colours as 6-bit RGB triples) and gives
/// "NumBitmapHazeLevels"; its "Tables" block names the fade table file ("FadeTableFile", a <c>.tbl</c> of 256-byte
/// tables).</para>
/// <para>The original class also loaded a black-and-white palette, "extract" palettes, colour ranges, depth-haze
/// tables and an all-fade table, and could fade the shown palette toward a colour or another palette, look up shades
/// by depth and edit and save its files. Nothing in MCX.EXE called any of that, so the port doesn't have it.</para>
/// </remarks>
class MCPalette
{
public:
    /// <summary>The number of colours.</summary>
    static constexpr int32_t ColorCount = 256;
    /// <summary>The size of a fade table.</summary>
    static constexpr int32_t FadeTableSize = 256;

    /// <summary>
    /// The colours of <paramref name="palFile"/> (a <c>.pal</c> image) and the fade tables of
    /// <paramref name="fadeTables"/> (a <c>.tbl</c> image), <paramref name="numBitmapHazeLevels"/> to a haze set.
    /// </summary>
    MCPalette(std::span<const uint8_t> palFile, std::vector<uint8_t> fadeTables, int32_t numBitmapHazeLevels);

    ~MCPalette();
    MCPalette(const MCPalette&) = delete;
    MCPalette& operator=(const MCPalette&) = delete;

    /// <summary>Loads the palette FIT <paramref name="paletteFileName"/> from the palette path.</summary>
    static std::expected<std::unique_ptr<MCPalette>, std::string> Create(std::string_view paletteFileName);

    /// <summary>
    /// The fade table of haze level <paramref name="hazeLevel"/>, clamped to <see cref="NumBitmapHazeLevels"/>
    /// (negative levels use the second set), none for 0.
    /// </summary>
    std::optional<MCColorTable> GetHazePalette(int32_t hazeLevel) const;

    /// <summary>
    /// The fade table <paramref name="index"/> of the actors' set (after the two haze sets); none for an index past the
    /// palette's tables.
    /// </summary>
    std::optional<MCColorTable> GetFadeTable(int32_t index) const;

    /// <summary>Shows the palette (<c>MCGuiSystem::ActivatePalette</c>, all 256 entries).</summary>
    void Activate();

    /// <summary>
    /// Copies <paramref name="colors"/> into the palette from index <paramref name="start"/> (wrapping at 256); the
    /// display isn't told.
    /// </summary>
    void TweakPalette(int32_t start, std::span<const MCVfxRgb> colors);

    /// <summary>The colours as VFX keeps them.</summary>
    std::span<MCVfxRgb, ColorCount> Colors()
    {
        return std::span<MCVfxRgb, ColorCount>(reinterpret_cast<MCVfxRgb*>(RgbData.data()), ColorCount);
    }

    /// <summary>The colours (6 bits per channel), 3 bytes each.</summary>
    std::vector<uint8_t> RgbData;
    /// <summary>The fade tables (256 bytes each); the haze tables are among them.</summary>
    std::vector<uint8_t> FadePalettes;
    /// <summary>FIT "NumBitmapHazeLevels": fade tables per haze set.</summary>
    int32_t NumBitmapHazeLevels = 0;
};

/// <summary>The palette the game shows (set from the interface's start to the end of the game).</summary>
MCPalette& GamePalette();

/// <summary>Where palette files are found (SYSTEM.CFG's "palettePath").</summary>
extern std::string PalettePath;
