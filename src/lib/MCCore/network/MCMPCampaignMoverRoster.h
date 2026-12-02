#pragma once

#include <cstdint>
#include <optional>

/// <summary>The campaign co-op wire format carries mover roster indexes in seven bits.</summary>
namespace MCMPCampaignMoverRoster
{
    inline constexpr int32_t Capacity = 80;
    inline constexpr uint8_t IndexMask = 0x7f;

    constexpr bool IsValidIndex(int32_t index) { return index >= 0 && index < Capacity; }

    constexpr std::optional<uint8_t> EncodeIndex(int32_t index)
    {
        return IsValidIndex(index) ? std::optional<uint8_t>(static_cast<uint8_t>(index)) : std::nullopt;
    }

    constexpr int32_t DecodeIndex(uint32_t encoded)
    {
        return encoded <= IndexMask && IsValidIndex(static_cast<int32_t>(encoded)) ? static_cast<int32_t>(encoded) : -1;
    }
}
