#include "stdafx.h"
#include "main/MCLogVehicle.h"
#include "logistics/MCBriefingBox.h"
#include "logistics/MCLogRows.h"
#include "logistics/MCMechBriefBlock.h"
#include "logistics/MCPurProfile.h"
#include "logistics/MCVehicleInventoryBlock.h"
#include "logistics/MCVehicleRepairBlock.h"
#include "main/MCLogWarrior.h"
#include "main/MCLogWarriorList.h"
#include "main/MCLogistics.h"
#include "object/MCMasterComponent.h"
#include "object/MCMechGameSystem.h"

MCLogVehicle::MCLogVehicle()
{
    PartType = 2;
}

MCLogVehicle::~MCLogVehicle()
{
    Inventory.reset();
    BriefingBox.reset();
    RepairBlock.reset();
    InventoryBlock.reset();
    BriefBlock.reset();
}

auto MCLogVehicle::CalcVehicleCost() -> void
{
    VehicleResourcePoints = BaseVehicleResourcePoints;

    for (const std::shared_ptr<MCLogInventoryItem>& item : Inventory->Items)
    {
        VehicleResourcePoints += MasterComponentList[item->MasterID].ResourcePoints * item->Count;
    }
}

auto MCLogVehicle::NeedsRepair() const -> bool
{
    // A refit or ammo truck is never repaired, here or in a mission: its refit points are its turret armor, so a repair
    // would fill them again and it could refit for ever. Its damage is what its work costs.
    if (IsSupplyTruckChassis(Chassis))
    {
        return false;
    }

    for (size_t location = 0; location < NumLocations; ++location)
    {
        if (CurInternalStructure[location] < MaxInternalStructure[location] ||
            CurArmorPoints[location] < MaxArmorPoints[location])
        {
            return true;
        }
    }

    return false;
}

auto MCLogVehicle::RepairWithin(int32_t& wallet, int32_t internalCost, int32_t armorCost) -> bool
{
    // Nothing repairs a refit or ammo truck (see NeedsRepair): nothing is spent.
    if (IsSupplyTruckChassis(Chassis))
    {
        return false;
    }

    const auto restore = [&wallet](auto& current, const auto& maximum, int32_t cost)
    {
        for (size_t location = 0; location < NumLocations; ++location)
        {
            while (current[location] < maximum[location])
            {
                if (wallet < cost)
                {
                    return false;
                }

                wallet -= cost;
                ++current[location];
            }
        }

        return true;
    };

    return !(restore(CurInternalStructure, MaxInternalStructure, internalCost) &&
             restore(CurArmorPoints, MaxArmorPoints, armorCost));
}

auto MCLogVehicle::CalcBR() -> int32_t
{
    double rating = 0.0;

    if (Inventory != nullptr)
    {
        for (const std::shared_ptr<MCLogInventoryItem>& item : Inventory->Items)
        {
            for (const std::shared_ptr<MCLogInventoryStat>& stat : item->Stats)
            {
                if (stat->Hits == 0)
                {
                    rating += MasterComponentList[item->MasterID].BattleRating;
                }
            }
        }
    }

    for (size_t location = 0; location < NumLocations; ++location)
    {
        rating += CurInternalStructure[location] + CurArmorPoints[location];
    }

    BattleRating = static_cast<int32_t>(rating);
    return BattleRating;
}

auto MCLogVehicle::CalcPilotModifier() -> int32_t
{
    PilotModifier = 0;
    std::shared_ptr<MCLogWarrior> warrior;

    if (!RequiresCampaignPilot() || PilotIndex < 0 || GlobalLog() == nullptr ||
        GlobalLog()->AssignedWarriorList->GetWarriorInfo(PilotIndex, warrior) != 0 || warrior == nullptr)
    {
        return 0;
    }

    PilotModifier = static_cast<int32_t>(PilotChassisModifier(warrior->Rank, WeightClassOfTonnage(CurTonnage), true) *
                                         static_cast<float>(BattleRatingPerHitPoint));
    return PilotModifier;
}

auto MCLogVehicle::LoadDescription(int32_t descIndex) -> void
{
    if (descIndex < 0 || !Description.empty())
    {
        return;
    }

    Description = LoadDescriptionText(DescIndex);
}
