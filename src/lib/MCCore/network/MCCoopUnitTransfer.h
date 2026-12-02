#pragma once

#include <array>
#include <cstdint>
#include <span>

/// <summary>
/// The rules for handing the command of a unit from one co-op player to another during a mission. The host decides
/// every transfer, so the choices that must agree on every machine (which slot and which lance the unit takes) are
/// made here, once, from the host's own tables, and sent out in the commit message.
/// </summary>
namespace MCCoopUnitTransfer
{
    /// <summary>Command slots a player has (the length of a player's mover roster).</summary>
    inline constexpr int32_t SlotCount = 24;

    /// <summary>Lances the tactical bar shows for a player.</summary>
    inline constexpr int32_t LanceCount = 4;

    /// <summary>Units one lance holds.</summary>
    inline constexpr int32_t LanceCapacity = 12;

    /// <summary>Units the tactical bar can show for a player in all.</summary>
    inline constexpr int32_t BarCapacity = 12;

    /// <summary>
    /// How long a slot a transfer freed stays out of use. An order its old commander sent just before the transfer can
    /// still be on its way to the host and names a unit by slot, so the slot is not given to another unit meanwhile.
    /// </summary>
    inline constexpr uint32_t SlotReuseDelayMs = 30000;

    /// <summary>What the host knows about one command slot of one player.</summary>
    struct SlotState
    {
        /// <summary>A unit holds the slot.</summary>
        bool Occupied = false;
        /// <summary>A transfer has freed the slot (see <see cref="FreedAtMs"/>).</summary>
        bool Freed = false;
        /// <summary>When the transfer freed it, in milliseconds.</summary>
        uint32_t FreedAtMs = 0;
    };

    /// <summary>
    /// The slot a unit arriving at a player takes: the highest free one, counting down from the top, so it stays clear
    /// of the low slots the player's own units and the scripted rescues were given when the mission loaded. A slot freed
    /// less than <see cref="SlotReuseDelayMs"/> ago is not free yet.
    /// </summary>
    /// <returns>The slot, or -1 when there is none.</returns>
    constexpr int32_t PickSlot(std::span<const SlotState> slots, uint32_t nowMs)
    {
        for (int32_t slot = static_cast<int32_t>(slots.size()) - 1; slot >= 0; --slot)
        {
            const SlotState& state = slots[static_cast<size_t>(slot)];

            if (state.Occupied)
            {
                continue;
            }

            if (state.Freed && static_cast<uint32_t>(nowMs - state.FreedAtMs) < SlotReuseDelayMs)
            {
                continue;
            }

            return slot;
        }

        return -1;
    }

    /// <summary>
    /// The lance a unit arriving at a player joins, given how many units each of the player's lances holds: the first
    /// lance that has units and room, else the first empty one. A player whose bar already shows
    /// <see cref="BarCapacity"/> units has no room.
    /// </summary>
    /// <returns>The lance (0-3), or -1 when there is none.</returns>
    constexpr int32_t PickLance(std::span<const int32_t> lanceCounts)
    {
        int32_t total = 0;

        for (const int32_t count : lanceCounts)
        {
            total += count;
        }

        if (total >= BarCapacity)
        {
            return -1;
        }

        const auto lances = static_cast<int32_t>(lanceCounts.size());

        for (int32_t lance = 0; lance < lances; ++lance)
        {
            if (lanceCounts[static_cast<size_t>(lance)] > 0 && lanceCounts[static_cast<size_t>(lance)] < LanceCapacity)
            {
                return lance;
            }
        }

        for (int32_t lance = 0; lance < lances; ++lance)
        {
            if (lanceCounts[static_cast<size_t>(lance)] == 0)
            {
                return lance;
            }
        }

        return -1;
    }

    /// <summary>
    /// Why a transfer is refused before anything about slots is looked at, or null when it is allowed: nobody gives a
    /// unit to themselves or to a player who is not there.
    /// </summary>
    constexpr const char* PlayersRefusal(int32_t fromPlayer, int32_t toPlayer, int32_t playerLimit, bool toPlayerPresent)
    {
        if (fromPlayer < 0 || fromPlayer >= playerLimit || toPlayer < 0 || toPlayer >= playerLimit)
        {
            return "the player number is out of range";
        }

        if (fromPlayer == toPlayer)
        {
            return "a unit cannot be given to the player who commands it";
        }

        if (!toPlayerPresent)
        {
            return "the receiving player is not in the game";
        }

        return nullptr;
    }
}
