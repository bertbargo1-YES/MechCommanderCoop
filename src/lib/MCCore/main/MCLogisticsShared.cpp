#include "stdafx.h"
#include "main/MCLogisticsShared.h"
#include "main/MCGameStrings.h"
#include "color/MCPalette.h"
#include "gui/MCGuiFont.h"
#include "gui/MCGuiGlobals.h"
#include "logistics/MCLogRows.h"
#include "network/MCMultiPlayer.h"
#include "vfx/MCVfxFunctions.h"

auto CooperativeOwnerPaletteColors() -> std::array<uint8_t, 3>
{
    static const std::array<uint8_t, 3> colors = []
    {
        constexpr std::array<MCVfxRgb, 3> targets = {
            MCVfxRgb{63, 0, 0}, MCVfxRgb{0, 0, 63}, MCVfxRgb{0, 63, 0}};
        const std::span<const MCVfxRgb, MCPalette::ColorCount> palette = GamePalette().Colors();
        std::array<uint8_t, 3> result{};

        for (size_t targetIndex = 0; targetIndex < targets.size(); targetIndex++)
        {
            uint32_t bestDistance = std::numeric_limits<uint32_t>::max();

            for (size_t paletteIndex = 0; paletteIndex < 0xff; paletteIndex++)
            {
                const int32_t red = static_cast<int32_t>(palette[paletteIndex].R) - targets[targetIndex].R;
                const int32_t green = static_cast<int32_t>(palette[paletteIndex].G) - targets[targetIndex].G;
                const int32_t blue = static_cast<int32_t>(palette[paletteIndex].B) - targets[targetIndex].B;
                const uint32_t distance = static_cast<uint32_t>(red * red + green * green + blue * blue);

                if (distance < bestDistance)
                {
                    bestDistance = distance;
                    result[targetIndex] = static_cast<uint8_t>(paletteIndex);
                }
            }
        }

        return result;
    }();
    return colors;
}

auto DrawCooperativeOwnerMarker(const MCPane& target, int32_t x, int32_t y, int32_t width, int32_t height,
                                uint32_t ownerSlot, int32_t badgeX, int32_t badgeY) -> void
{
    const std::array<uint8_t, 3> colors = CooperativeOwnerPaletteColors();
    if (ownerSlot >= colors.size() || width <= 0 || height <= 0)
    {
        return;
    }

    const uint8_t color = colors[ownerSlot];
    constexpr int32_t outlineThickness = 3;
    for (int32_t inset = 0; inset < outlineThickness; inset++)
    {
        VfxLineDraw(target, x + inset, y + inset, x + width - 1 - inset, y + inset, color);
        VfxLineDraw(target, x + inset, y + inset, x + inset, y + height - 1 - inset, color);
        VfxLineDraw(target, x + inset, y + height - 1 - inset, x + width - 1 - inset,
                    y + height - 1 - inset, color);
        VfxLineDraw(target, x + width - 1 - inset, y + inset, x + width - 1 - inset,
                    y + height - 1 - inset, color);
    }

    constexpr int32_t badgeSize = 0x0f;
    MCLogBlockPort badge(target, x + badgeX, y + badgeY, badgeSize, badgeSize, false);
    VfxPaneWipe(badge.Frame(), color);
    const std::string number = std::to_string(ownerSlot + 1);
    WhiteFont->WriteString(badge.Frame(), 4, 3, number.c_str(), -1);
}

auto DrawCooperativeLanceBadge(const MCPane& target, int32_t badgeLeft, int32_t badgeTop, int32_t pointX, int32_t pointY,
                               int32_t lance) -> void
{
    const std::array<uint8_t, 3> colors = CooperativeOwnerPaletteColors();
    if (lance < 0 || static_cast<size_t>(lance) >= colors.size())
    {
        return;
    }

    // Lance n is numbered n + 1 in player n + 1's colour, with two players as with three (user request, 2026-11-17:
    // "I want the briefing deployment map icons to be the same for 2 players as it is for 3 players").
    const uint8_t color = colors[static_cast<size_t>(lance)];
    // The zone is marked by the owner's numbered box alone (no cross, no separate point box).
    constexpr int32_t badgeSize = MCCoopMapBadges::BoxSize;

    // A box that had to move off its point (to keep it clear of another) is joined to the point by a short line in
    // its colour, drawn first so the box covers the end of it. Only the picture moves, not the point the lance drops at.
    if (pointX < badgeLeft || pointX >= badgeLeft + badgeSize || pointY < badgeTop || pointY >= badgeTop + badgeSize)
    {
        VfxLineDraw(target, pointX, pointY, badgeLeft + badgeSize / 2, badgeTop + badgeSize / 2, color);
    }

    const std::string text = CooperativeLanceBadgeText(lance);
    MCLogBlockPort badge(target, badgeLeft, badgeTop, badgeSize, badgeSize, false);
    VfxPaneWipe(badge.Frame(), color);
    WhiteFont->WriteString(badge.Frame(), 4, 3, text.c_str(), -1);
}

auto LogWeightClass(float tonnage) -> int32_t
{
    if (tonnage < 40.0f)
    {
        return 0;
    }

    if (tonnage < 60.0f)
    {
        return 1;
    }

    if (tonnage < 80.0f)
    {
        return 2;
    }

    return 3;
}

auto LogSlotForm(uint8_t masterID) -> MCComponentForm
{
    return masterID < NumMasterComponents() ? MasterComponentList[masterID].Form : MCComponentForm::Simple;
}

auto LoadLogString(uint32_t id) -> std::string
{
    return LoadGameString(id, 0xfe);
}

auto LogFileBaseName(std::string_view path, size_t maxLength) -> std::string
{
    const size_t separator = path.find_last_of("\\/:");
    std::string_view name = separator == std::string_view::npos ? path : path.substr(separator + 1);
    const size_t dot = name.rfind('.');

    if (dot != std::string_view::npos)
    {
        name = name.substr(0, dot);
    }

    return std::string(name.substr(0, maxLength));
}

auto ReadText(MCFitIniFile& file, std::string_view name, size_t maxLength, std::string& text) -> bool
{
    MCFitResult<std::string> value = file.Read<std::string>(name);

    if (!value.has_value())
    {
        return false;
    }

    if (value->size() >= maxLength)
    {
        text = value->substr(0, maxLength);
        return false;
    }

    text = std::move(*value);
    return true;
}

auto ReadRequiredText(MCFitIniFile& file, std::string_view name, size_t maxLength, std::string_view message)
    -> std::string
{
    std::string text;
    const bool read = ReadText(file, name, maxLength, text);
    Assert(read, 0, message);
    return text;
}
