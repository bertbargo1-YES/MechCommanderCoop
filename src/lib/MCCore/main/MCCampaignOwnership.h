#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

/// <summary>Pure co-op campaign owner-slot selection shared by save loading and its regression tests.</summary>
namespace MCCampaignOwnership
{
    inline constexpr uint32_t UnassignedOwnerSlot = 0xffffffffU;

    /// <summary>
    /// Resolves a unit's owner in priority order: profile metadata, compatibility save metadata, explicit host setup,
    /// then the host. All returned values are valid slots in the current team's roster.
    /// </summary>
    inline auto ResolveOwnerSlot(uint32_t profileSlot, uint32_t compatibilitySlot,
                                 std::optional<uint32_t> explicitSlot, uint32_t hostSlot, size_t teamSize) -> uint32_t
    {
        if (profileSlot < teamSize)
        {
            return profileSlot;
        }

        if (compatibilitySlot < teamSize)
        {
            return compatibilitySlot;
        }

        if (explicitSlot.has_value() && *explicitSlot < teamSize)
        {
            return *explicitSlot;
        }

        return hostSlot < teamSize ? hostSlot : 0;
    }
}
