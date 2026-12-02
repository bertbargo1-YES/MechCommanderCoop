#pragma once

// Helpers the logistics records, lists and screens share (main/MCLogistics*.cpp and the record files).

#include "lib/MCFatal.h"
#include "lib/MCFitIniFile.h"
#include "object/MCMasterComponent.h"

#include <array>

struct MCPane;

/// <summary>The object packet file under <c>ObjectPath</c> the chassis profiles are read from.</summary>
inline constexpr std::string_view ObjectPakName = "object2.pak";

/// <summary>The weight class of a tonnage: 0 light (below 40), 1 medium, 2 heavy (60), 3 assault (80).</summary>
int32_t LogWeightClass(float tonnage);

/// <summary>The palette entries used for the host, Player 2, and Player 3 ownership indicators.</summary>
std::array<uint8_t, 3> CooperativeOwnerPaletteColors();

/// <summary>Draws one co-op owner's thin row outline and numbered color badge.</summary>
void DrawCooperativeOwnerMarker(const MCPane& target, int32_t x, int32_t y, int32_t width, int32_t height,
                                uint32_t ownerSlot, int32_t badgeX, int32_t badgeY);

/// <summary>
/// Draws co-op lance <paramref name="lance"/>'s deployment point on the briefing map as its numbered colour box (see
/// <see cref="CooperativeLanceBadgeText"/>) with its top left corner at (<paramref name="badgeLeft"/>,
/// <paramref name="badgeTop"/>), the place MCCoopMapBadges::Place gave it. A box that is not on its point
/// (<paramref name="pointX"/>, <paramref name="pointY"/>), because another box had the place, is joined to the point by
/// a short line.
/// </summary>
void DrawCooperativeLanceBadge(const MCPane& target, int32_t badgeLeft, int32_t badgeTop, int32_t pointX, int32_t pointY,
                               int32_t lance);

/// <summary>
/// What co-op lance <paramref name="lance"/>'s box on the briefing map says: 1, 2 or 3, in the colour of player 1, 2 or
/// 3, the same in a two-player game as in a three-player one (user request, 2026-11-17; from 2026-11-16 a two-player
/// game showed 1, a red and blue "S2" box for the shared lance, and 2).
/// </summary>
inline std::string CooperativeLanceBadgeText(int32_t lance)
{
    return std::to_string(lance + 1);
}

/// <summary>
/// The form of component <paramref name="masterID"/>. An empty critical slot holds 0xff, one past the 255
/// components; the original read the form from past the end of the table there. The port gives Simple (0).
/// </summary>
MCComponentForm LogSlotForm(uint8_t masterID);

/// <summary>String <paramref name="id"/> of the string table (at most 0xfd characters).</summary>
std::string LoadLogString(uint32_t id);

/// <summary>
/// The file name part of <paramref name="path"/> without folder or extension (<c>_splitpath</c>'s fname), at most
/// <paramref name="maxLength"/> characters (the original's fname went straight into a 12-byte field).
/// </summary>
std::string LogFileBaseName(std::string_view path, size_t maxLength);

/// <summary>
/// Entry <paramref name="name"/> of the current block. One that can't be read is reported (<paramref name="message"/>,
/// the game goes on, as after the original's Assert) and reads as zero.
/// </summary>
template <MCFitValue T> T ReadRequired(MCFitIniFile& file, std::string_view name, std::string_view message)
{
    MCFitResult<T> value = file.Read<T>(name);
    Assert(value.has_value(), value.has_value() ? 0 : static_cast<uint32_t>(std::to_underlying(value.error())),
           message);
    return value.has_value() ? std::move(*value) : T{};
}

/// <summary>
/// Reads entry <paramref name="name"/> into <paramref name="value"/> as the original's unchecked reads did: a missing
/// entry stores zero, another error leaves the value alone.
/// </summary>
/// <returns>Whether the entry was read.</returns>
template <MCFitValue T> bool ReadEntry(MCFitIniFile& file, std::string_view name, T& value)
{
    MCFitResult<T> result = file.Read<T>(name);

    if (result.has_value())
    {
        value = std::move(*result);
        return true;
    }

    if (result.error() == MCFitError::VariableNotFound)
    {
        value = T{};
    }

    return false;
}

/// <summary>
/// The text of entry <paramref name="name"/>, as the original's <c>readIdString</c> into a buffer of
/// <paramref name="maxLength"/> bytes left it: a text of <paramref name="maxLength"/> characters or more is an error
/// (BufferTooSmall), cut to <paramref name="maxLength"/> characters in <paramref name="text"/>.
/// </summary>
/// <returns>Whether the text was read whole.</returns>
bool ReadText(MCFitIniFile& file, std::string_view name, size_t maxLength, std::string& text);

/// <summary>
/// <see cref="ReadText"/> of a text the profile must have: one that can't be read whole is reported
/// (<paramref name="message"/>) and what was read is returned.
/// </summary>
std::string ReadRequiredText(MCFitIniFile& file, std::string_view name, size_t maxLength, std::string_view message);
