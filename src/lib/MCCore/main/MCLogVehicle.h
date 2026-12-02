#pragma once

#include "gui/MCGuiOwned.h"
// Original source: mcx\logistics.cpp (LogVehicle).

#include "main/MCLogPart.h"

#include <array>

class MCMechBriefBlock;
class MCVehicleInventoryBlock;
class MCVehicleRepairBlock;

/// <summary>A vehicle in logistics.</summary>
/// <remarks>Original source: <c>logistics.cpp</c>, 0xd0 bytes.</remarks>
class MCLogVehicle : public MCLogPart
{
public:
    /// <summary>The vehicle body locations: front, left, right, rear, turret.</summary>
    static constexpr size_t NumLocations = 5;

    /// <summary>
    /// The chassis (a vehicle profile's <c>Chassis</c>, saved with every company vehicle) of the vehicle types that keep
    /// their built-in crew: they take no campaign pilot and have no deployment requirement. Identified by chassis, not
    /// by name (the player-facing names differ from the profile names) and not by weapon count. Profiles: Swiftwind
    /// 20000 (426); APC 20600 and 20650 (402); Pegasus 21800 (471); Mine Layer 22900 (609); Sweeper 22800 (505);
    /// Refit Truck 32200 (478) and 32300 (479); Light Transport 22700 and Armored Car 22701 (415, both shown as
    /// "Armored Car"); Savannah 31900 (446); Centipede 33300 (904); Ammo Truck 33800 (908).
    /// </summary>
    static constexpr std::array<uint32_t, 11> CrewExemptChassis = {426, 402, 471, 609, 505, 478, 479, 415, 446, 904, 908};

    /// <summary>Whether a vehicle of this chassis keeps its built-in crew.</summary>
    static constexpr bool IsCrewExemptChassis(uint32_t chassis)
    {
        for (const uint32_t exempt : CrewExemptChassis)
        {
            if (exempt == chassis)
            {
                return true;
            }
        }
        return false;
    }

    /// <summary>
    /// What kind of vehicle a type is, for the hover vehicles' terrain rules (the name line shows only the weight class
    /// and tonnage). By the type's number (the profile's <c>Chassis</c>, <c>MCObjectType::ObjTypeNum</c>), from the shop
    /// descriptions and the types' lore; a type not listed (the APC, the armored cars, the mine layer and the sweeper)
    /// is <c>Other</c>.
    /// </summary>
    enum class Kind : uint8_t
    {
        Other,
        ScoutCar,
        HoverScout,
        HoverRaider,
        HoverTank,
        Tank,
        Carrier,
        Truck
    };

    /// <summary>The kind of the vehicle type numbered <paramref name="chassis"/>.</summary>
    static constexpr Kind KindOf(uint32_t chassis)
    {
        switch (chassis)
        {
            case 426: // Swiftwind
            case 904: // Centipede
                return Kind::ScoutCar;
            case 471: // Pegasus
                return Kind::HoverScout;
            case 446: // Savannah Master
                return Kind::HoverRaider;
            case 472: // J. Edgar
            case 412: // Harasser
            case 503: // Saracen
            case 903: // Regulator
            case 474: // Condor
                return Kind::HoverTank;
            case 43:  // Striker
            case 424: // Rommel
            case 405: // Bulldog
            case 905: // Manticore
            case 907: // Pilum
            case 473: // Von Luckner
            case 906: // Alacorn
                return Kind::Tank;
            case 425: // SRM Carrier
            case 416: // LRM Carrier
            case 470: // Shrek
                return Kind::Carrier;
            case 908: // Ammo Truck
            case 479: // Refit Truck
            case 478: // Refit Truck
                return Kind::Truck;
            default:
                return Kind::Other;
        }
    }

    /// <summary>
    /// Whether a vehicle of this chassis is a refit truck (478, 479) or an ammo truck (908): a supply truck, which no truck
    /// or bay repairs or resupplies, because its refit points are its turret armor.
    /// </summary>
    static constexpr bool IsSupplyTruckChassis(uint32_t chassis) { return KindOf(chassis) == Kind::Truck; }

    /// <summary>Whether the kind hovers.</summary>
    static constexpr bool IsHover(Kind kind)
    {
        return kind == Kind::HoverScout || kind == Kind::HoverRaider || kind == Kind::HoverTank;
    }

    MCLogVehicle();
    /// <summary>Frees the inventory and the widgets in the original's order.</summary>
    ~MCLogVehicle() override;

    /// <summary>
    /// Whether this company vehicle needs a campaign pilot to deploy: it is not of an exempt type and is not a unit the
    /// mission handed over (<see cref="MCLogPart::NotMineYet"/>, which keeps its normal crew).
    /// </summary>
    bool RequiresCampaignPilot() const { return !NotMineYet && !IsCrewExemptChassis(Chassis); }

    /// <summary>Whether the vehicle may be placed in a drop slot: exempt vehicles always, the others once they have a pilot.</summary>
    bool CanDeploy() const { return !RequiresCampaignPilot() || PilotIndex >= 0; }

    /// <summary>
    /// The campaign pilot's index in the assigned warrior list (-1 = none: an exempt or mission-provided vehicle, or one
    /// still waiting for a pilot). The same list and index a mech's <see cref="MCLogMech::PilotIndex"/> use, so one
    /// pilot can sit in only one unit.
    /// </summary>
    int32_t PilotIndex = -1;

    /// <summary>The cost: the base value plus the components'.</summary>
    void CalcVehicleCost();

    /// <summary>Loads the description of <see cref="MCLogPart::DescIndex"/> (once; none for a negative <paramref name="descIndex"/>).</summary>
    void LoadDescription(int32_t descIndex);

    /// <summary>The crew's pilot profile (the vehicle file's Crew, at most 8 characters).</summary>
    std::string Crew;
    uint8_t MaxMoveSpeed = 0;
    /// <summary>The current internal structure of the five locations.</summary>
    std::array<uint8_t, NumLocations> CurInternalStructure{};
    /// <summary>
    /// The undamaged internal structure of the five locations (saved with the vehicle as <c>MaxInternalStructure</c>;
    /// an older save has none and takes the current value, so such a vehicle has nothing to repair there).
    /// </summary>
    std::array<uint8_t, NumLocations> MaxInternalStructure{};
    std::array<uint8_t, NumLocations> MaxArmorPoints{};
    std::array<uint8_t, NumLocations> CurArmorPoints{};

    /// <summary>Whether any location is short of its internal structure or its armor.</summary>
    bool NeedsRepair() const;

    /// <summary>
    /// Sets <see cref="MCLogPart::BattleRating"/> for the Mech Bay's gauge: the undamaged components' ratings, as a
    /// mech's, plus the structure and armor points the vehicle has (a vehicle profile has no chassis rating).
    /// </summary>
    int32_t CalcBR();

    /// <summary>
    /// The gauge's pilot modifier, in battle rating points: the campaign table's attack modifier of the assigned pilot's
    /// rank against this vehicle's weight class (a penalty for an untrained pilot in a heavy, a bonus for a veteran in a
    /// light), times <c>BattleRatingPerHitPoint</c>; 0 without a pilot or for a vehicle that needs none.
    /// </summary>
    int32_t CalcPilotModifier();

    /// <summary>The value <see cref="CalcPilotModifier"/> last set.</summary>
    int32_t PilotModifier = 0;

    /// <summary>
    /// Restores internal structure, then armor, one point at a time, each costing <paramref name="internalCost"/> or
    /// <paramref name="armorCost"/> of <paramref name="wallet"/> (the way a mech's Repair All goes: structure first, as
    /// far as the resource points go).
    /// </summary>
    /// <returns>True when the wallet ran out before everything was restored.</returns>
    bool RepairWithin(int32_t& wallet, int32_t internalCost, int32_t armorCost);
    /// <summary>The current value.</summary>
    int32_t VehicleResourcePoints = 0;
    /// <summary>The value of the bare vehicle.</summary>
    int32_t BaseVehicleResourcePoints = 0;
    /// <summary>The row on the repair screen (null when read without widgets).</summary>
    MCGuiOwned<MCVehicleRepairBlock> RepairBlock;
    /// <summary>The row on the inventory screens (null when read without widgets).</summary>
    MCGuiOwned<MCVehicleInventoryBlock> InventoryBlock;
    /// <summary>The block in the briefing screen's deploy pane or a drop slot (<see cref="MCMechBriefBlock::Create"/>).</summary>
    MCGuiOwned<MCMechBriefBlock> BriefBlock;
};
