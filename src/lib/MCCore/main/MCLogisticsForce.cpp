#include "stdafx.h"
#include "main/MCLogistics.h"
#include "main/MCCoopDiagnostics.h"
#include "lib/MCFitIniFile.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCMechInventoryBlock.h"
#include "logistics/MCMechRepairBlock.h"
#include "logistics/MCPilotInventoryBlock.h"
#include "logistics/MCVehicleInventoryBlock.h"
#include "network/MCMultiPlayer.h"

#include <unordered_map>

auto MCLogistics::SetPilot(int32_t mechIndex, int32_t pilotIndex, bool synchronizeCoop,
                           bool authoritativeCoopUpdate) const -> void
{
    std::shared_ptr<MCLogMech> mech;

    if (ForceMechList->GetMechInfo(mechIndex, mech) != 0)
    {
        return;
    }

    if (mech == nullptr || (!authoritativeCoopUpdate && !CanEditCooperativeUnit(*mech)))
    {
        return;
    }

    const int32_t previousPilotIndex = mech->PilotIndex;
    std::shared_ptr<MCLogWarrior> warrior;
    std::string previousCallsign;
    if (previousPilotIndex >= 0 && AssignedWarriorList->GetWarriorInfo(previousPilotIndex, warrior) == 0 &&
        warrior != nullptr)
    {
        previousCallsign = warrior->Callsign;
    }

    if (pilotIndex >= 0)
    {
        // A pilot already crewing a vehicle cannot also take a mech (one pilot, one unit, across both).
        if (AssignedWarriorList->GetWarriorInfo(pilotIndex, warrior) != 0 || warrior == nullptr ||
            std::ranges::any_of(ForceVehicleList->Vehicles, [pilotIndex](const std::shared_ptr<MCLogVehicle>& vehicle)
                                { return vehicle->PilotIndex == pilotIndex; }))
        {
            return;
        }

        // Port (co-op): nor a second mech. Another player's change can give a pilot away while this player still
        // holds it (in play, 2026-11-20).
        if (PilotInOtherUnit(pilotIndex, mech.get()))
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: refused pilot {} for stableId={} profile={}: already in another unit", warrior->Callsign,
                mech->CooperativeMechID, mech->FileName));
            return;
        }

        warrior->InventoryBlock->SetMech(mech);
        mech->PilotIndex = pilotIndex;
        mech->RepairBlock->SetPilotStats(std::nullopt);
        mech->RepairBlock->SetPilotHealth(std::nullopt);
        mech->CalcPilotModifier();
    }
    else
    {
        // A negative index takes the pilot off.
        if (AssignedWarriorList->GetWarriorInfo(mech->PilotIndex, warrior) == 0 && warrior != nullptr &&
            warrior->InventoryBlock != nullptr)
        {
            warrior->InventoryBlock->SetMech({});
        }
        if (mech->RepairBlock != nullptr)
        {
            mech->RepairBlock->ClearPilot();
        }
        mech->PilotIndex = pilotIndex;
        mech->CalcPilotModifier();
    }

    if (!synchronizeCoop)
    {
        return;
    }

    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (!MultiplayerInitialized || multiplayer == nullptr || !multiplayer->CooperativeCampaign || mechIndex < 0 ||
        mechIndex > 0xffff)
    {
        return;
    }

    std::string callsign;
    if (mech->PilotIndex >= 0 && AssignedWarriorList->GetWarriorInfo(mech->PilotIndex, warrior) == 0 && warrior != nullptr)
    {
        callsign = warrior->Callsign;
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: pilot assignment local unit={} stableId={} profile={} owner={} ownerSlot={} pilotIndex={} "
        "pilot='{}' -> pilotIndex={} pilot='{}' source={}",
        mechIndex, mech->CooperativeMechID, mech->FileName, mech->CooperativeOwnerID, mech->CooperativeOwnerSlot, previousPilotIndex,
        previousCallsign.empty() ? "<none>" : previousCallsign, mech->PilotIndex,
        callsign.empty() ? "<none>" : callsign, multiplayer->IsHost ? "host" : "guest"));

    const int32_t sent = multiplayer->IsHost
                             ? multiplayer->SendCampaignPilotCommit(static_cast<uint16_t>(mechIndex),
                                                                    mech->CooperativeMechID, callsign)
                             : multiplayer->SendCampaignPilotRequest(static_cast<uint16_t>(mechIndex),
                                                                     mech->CooperativeMechID, callsign);
    if (sent != 0)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: could not send pilot assignment unit={} profile={} pilot='{}' result={}",
            mechIndex, mech->FileName, callsign.empty() ? "<none>" : callsign, sent));
    }
}

auto MCLogistics::ApplyCooperativeVehicleResults(MCFitIniFile& results) -> void
{
    struct Condition
    {
        std::array<uint8_t, MCLogVehicle::NumLocations> Structure{};
        std::array<uint8_t, MCLogVehicle::NumLocations> Armor{};
        /// <summary>Its command was handed to another player during the mission: it goes to the host.</summary>
        bool TradedToHost = false;
    };

    // The vehicles that came home, by company id (an older results file has no block: every deployed one is lost).
    std::unordered_map<uint32_t, Condition> survivors;

    if (results.SeekBlock("VehicleResults") == 0)
    {
        const auto count = static_cast<int32_t>(results.Read<uint32_t>("NumVehicleResults").value_or(0));

        for (int32_t index = 0; index < count; ++index)
        {
            if (results.SeekBlock(std::format("VehicleResult{}", index)) != 0)
            {
                continue;
            }

            const uint32_t id = results.Read<uint32_t>("CoopMechID").value_or(0);
            Condition condition;

            for (size_t location = 0; location < MCLogVehicle::NumLocations; ++location)
            {
                condition.Structure[location] =
                    results.Read<uint8_t>(std::format("Structure{}", location)).value_or(0);
                condition.Armor[location] = results.Read<uint8_t>(std::format("Armor{}", location)).value_or(0);
            }

            condition.TradedToHost = results.Read<uint32_t>("TradedToHost").value_or(0) != 0;

            if (id != 0)
            {
                survivors[id] = condition;
            }
        }
    }

    for (int32_t index = 0; index < ForceVehicleList->GetVehicleCount();)
    {
        const std::shared_ptr<MCLogVehicle> vehicle = ForceVehicleList->Vehicles[static_cast<size_t>(index)];

        if (!vehicle->Deployed)
        {
            ++index;
            continue;
        }

        const auto found = vehicle->CooperativeMechID != 0 ? survivors.find(vehicle->CooperativeMechID) : survivors.end();

        if (found != survivors.end())
        {
            // It came home: the same company vehicle, in the condition it ended in, with its pilot.
            vehicle->CurInternalStructure = found->second.Structure;
            vehicle->CurArmorPoints = found->second.Armor;
            vehicle->Deployed = false;

            // A vehicle whose command was handed to another player goes to the host, to be given out again.
            if (const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
                found->second.TradedToHost && multiplayer != nullptr && multiplayer->CooperativeCampaign &&
                multiplayer->SessionManager != nullptr)
            {
                const std::vector<uint32_t> teammates =
                    multiplayer->Match.TeamPlayerIds(true, multiplayer->SessionManager->MyPlayer()->Id);

                if (const auto host = std::ranges::find(teammates, multiplayer->HostID); host != teammates.end())
                {
                    vehicle->CooperativeOwnerSlot = static_cast<uint32_t>(host - teammates.begin());
                    vehicle->CooperativeOwnerID = multiplayer->HostID;
                    LogCooperativeCampaignDiagnostic(std::format(
                        "MCLogistics: vehicle result: stableId={} was handed to another player in the mission, now the host's",
                        vehicle->CooperativeMechID));
                }
            }
            if (vehicle->Inventory != nullptr)
            {
                vehicle->CalcVehicleCost();
            }
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: vehicle result: stableId={} profile={} survived pilotIndex={}", vehicle->CooperativeMechID,
                vehicle->FileName, vehicle->PilotIndex));
            survivors.erase(found);
            ++index;
            continue;
        }

        // It was destroyed. Its campaign pilot, alive or dead, leaves the assigned list for the roster.
        const int32_t pilotIndex = vehicle->PilotIndex;
        std::string pilotName = "<none>";

        if (pilotIndex >= 0)
        {
            if (std::shared_ptr<MCLogWarrior> pilot = AssignedWarriorList->ExtractWarrior(pilotIndex); pilot != nullptr)
            {
                pilotName = pilot->Callsign;
                pilot->Ejected = false;
                pilot->Assigned = false;
                pilot->Deployed = false;
                ShiftPilots(pilotIndex, -1);
                WarriorList->AddWarrior(std::move(pilot), true);
            }
        }

        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: vehicle result: stableId={} profile={} lost pilot={}", vehicle->CooperativeMechID,
            vehicle->FileName, pilotName));
        ForceVehicleList->RemoveVehicle(index);
    }
}

auto MCLogistics::ReleaseVehiclePilot(int32_t vehicleIndex, bool synchronizeCoop) const -> bool
{
    std::shared_ptr<MCLogVehicle> vehicle;
    if (ForceVehicleList->GetVehicleInfo(vehicleIndex, vehicle) != 0 || vehicle == nullptr || vehicle->PilotIndex < 0)
    {
        return vehicle != nullptr;
    }

    std::shared_ptr<MCLogWarrior> pilot;
    if (AssignedWarriorList->GetWarriorInfo(vehicle->PilotIndex, pilot) != 0 || pilot == nullptr)
    {
        return false;
    }

    const int32_t pilotIndex = vehicle->PilotIndex;
    pilot->Assigned = false;
    pilot->Deployed = false;
    SetVehiclePilot(vehicleIndex, -1, synchronizeCoop, true);
    ShiftPilots(pilotIndex, -1);
    ReorderWarriors();
    return true;
}

auto MCLogistics::CampaignVehiclesNeedPilots() const -> bool
{
    // A co-op campaign feature: the single-player campaign and player-versus-player matches are as the original.
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    return multiplayer != nullptr && multiplayer->CooperativeCampaign;
}

auto MCLogistics::CanDeployVehicle(const MCLogVehicle& vehicle) const -> bool
{
    return !CampaignVehiclesNeedPilots() || vehicle.CanDeploy();
}

auto MCLogistics::PilotInOtherUnit(int32_t pilotIndex, const MCLogPart* except) const -> bool
{
    if (pilotIndex < 0)
    {
        return false;
    }

    const bool inMech = std::ranges::any_of(ForceMechList->Mechs, [&](const std::shared_ptr<MCLogMech>& mech)
                                            { return mech.get() != except && mech->PilotIndex == pilotIndex; });
    return inMech || std::ranges::any_of(ForceVehicleList->Vehicles,
                                         [&](const std::shared_ptr<MCLogVehicle>& vehicle)
                                         { return vehicle.get() != except && vehicle->PilotIndex == pilotIndex; });
}

auto MCLogistics::SetVehiclePilot(int32_t vehicleIndex, int32_t pilotIndex, bool synchronizeCoop,
                                  bool authoritativeCoopUpdate) const -> void
{
    std::shared_ptr<MCLogVehicle> vehicle;

    if (ForceVehicleList->GetVehicleInfo(vehicleIndex, vehicle) != 0 || vehicle == nullptr)
    {
        return;
    }

    // Exempt and mission-provided vehicles keep their built-in crews.
    if (!CampaignVehiclesNeedPilots() || !vehicle->RequiresCampaignPilot() ||
        (!authoritativeCoopUpdate && !CanEditCooperativeUnit(*vehicle)))
    {
        return;
    }

    const int32_t previousPilotIndex = vehicle->PilotIndex;
    std::shared_ptr<MCLogWarrior> warrior;
    std::string previousCallsign;
    if (previousPilotIndex >= 0 && AssignedWarriorList->GetWarriorInfo(previousPilotIndex, warrior) == 0 &&
        warrior != nullptr)
    {
        previousCallsign = warrior->Callsign;
    }

    if (pilotIndex >= 0)
    {
        if (AssignedWarriorList->GetWarriorInfo(pilotIndex, warrior) != 0 || warrior == nullptr ||
            PilotInOtherUnit(pilotIndex, vehicle.get()))
        {
            return;
        }

        if (warrior->InventoryBlock != nullptr)
        {
            warrior->InventoryBlock->SetVehicle(vehicle);
        }
        vehicle->PilotIndex = pilotIndex;
    }
    else
    {
        // A negative index takes the pilot off.
        if (AssignedWarriorList->GetWarriorInfo(vehicle->PilotIndex, warrior) == 0 && warrior != nullptr &&
            warrior->InventoryBlock != nullptr)
        {
            warrior->InventoryBlock->SetVehicle({});
        }
        vehicle->PilotIndex = -1;
    }

    if (!synchronizeCoop)
    {
        return;
    }

    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    const int32_t unitIndex = ForceMechList->GetMechCount() + vehicleIndex;
    if (!MultiplayerInitialized || multiplayer == nullptr || !multiplayer->CooperativeCampaign || unitIndex < 0 ||
        unitIndex > 0xffff)
    {
        return;
    }

    std::string callsign;
    if (vehicle->PilotIndex >= 0 && AssignedWarriorList->GetWarriorInfo(vehicle->PilotIndex, warrior) == 0 &&
        warrior != nullptr)
    {
        callsign = warrior->Callsign;
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: vehicle pilot assignment local unit={} stableId={} profile={} owner={} ownerSlot={} "
        "pilotIndex={} pilot='{}' -> pilotIndex={} pilot='{}' source={}",
        unitIndex, vehicle->CooperativeMechID, vehicle->FileName, vehicle->CooperativeOwnerID,
        vehicle->CooperativeOwnerSlot, previousPilotIndex, previousCallsign.empty() ? "<none>" : previousCallsign,
        vehicle->PilotIndex, callsign.empty() ? "<none>" : callsign, multiplayer->IsHost ? "host" : "guest"));

    const int32_t sent = multiplayer->IsHost
                             ? multiplayer->SendCampaignPilotCommit(static_cast<uint16_t>(unitIndex),
                                                                    vehicle->CooperativeMechID, callsign)
                             : multiplayer->SendCampaignPilotRequest(static_cast<uint16_t>(unitIndex),
                                                                     vehicle->CooperativeMechID, callsign);
    if (sent != 0)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: could not send vehicle pilot assignment unit={} profile={} pilot='{}' result={}", unitIndex,
            vehicle->FileName, callsign.empty() ? "<none>" : callsign, sent));
    }
}

namespace
{
    /// <summary>
    /// Moves the elements of <paramref name="from"/> that <paramref name="moves"/> picks into <paramref name="to"/>,
    /// each at the place <paramref name="place"/> finds in <paramref name="to"/>, in <paramref name="from"/>'s order.
    /// </summary>
    /// <remarks>
    /// OB-097 (fixed): the original's walks kept the element just moved as the "previous" one, so a second element to
    /// move right after it was unlinked through the other list; and its search for the place went on from where the
    /// last one stopped. The port searches each from the start. With one element moving per call (as the callers
    /// do), the result is the original's.
    /// </remarks>
    template <typename T, typename Moves, typename Place>
    void MoveElements(std::vector<std::shared_ptr<T>>& from, std::vector<std::shared_ptr<T>>& to, Moves moves,
                      Place place)
    {
        for (auto element = from.begin(); element != from.end();)
        {
            if (!moves(**element))
            {
                ++element;
                continue;
            }

            to.insert(place(to, **element), std::move(*element));
            element = from.erase(element);
        }
    }

    /// <summary>Gives each element's inventory row its place in <paramref name="list"/> (one read without widgets has none).</summary>
    template <typename T> void RenumberRows(const std::vector<std::shared_ptr<T>>& list)
    {
        int32_t index = 0;

        for (const std::shared_ptr<T>& element : list)
        {
            if (element->InventoryBlock != nullptr)
            {
                element->InventoryBlock->ListIndex = index;
            }

            index++;
        }
    }

    /// <summary>The front of <paramref name="list"/> (where each assigned unit goes, in front of the one before it).</summary>
    template <typename T> auto Front(std::vector<std::shared_ptr<T>>& list, const T&)
    {
        return list.begin();
    }

    /// <summary>
    /// Sorts a force or reserve list of mechs or vehicles by company identity. Force-list position is used by legacy
    /// deployment, refit and repair messages (a unit is named by its position), so every co-op peer must derive the same
    /// order from the host-synchronized company identity before those positions are used. ID zero is kept last as a
    /// defensive fallback for any transient profile that has not received its company identity yet.
    /// </summary>
    template <typename T> void SortCooperativeByID(std::vector<std::shared_ptr<T>>& units)
    {
        std::ranges::stable_sort(units,
                                 [](const std::shared_ptr<T>& left, const std::shared_ptr<T>& right)
                                 {
                                     const uint32_t leftID = left != nullptr ? left->CooperativeMechID : 0;
                                     const uint32_t rightID = right != nullptr ? right->CooperativeMechID : 0;
                                     if (leftID == 0 || rightID == 0)
                                     {
                                         return leftID != 0 && rightID == 0;
                                     }
                                     return leftID < rightID;
                                 });
    }
}

namespace
{
    /// <summary>The units a client's drop slots hold, by identity (the slots keep force-list indices).</summary>
    struct DeploySlotUnitRefs
    {
        std::array<std::array<std::shared_ptr<MCLogMech>, MCLogistics::LanceSlots>, MCLogistics::NumLances> Mechs;
        std::array<std::array<std::shared_ptr<MCLogVehicle>, MCLogistics::LanceSlots>, MCLogistics::NumLances>
            Vehicles;
    };

    DeploySlotUnitRefs RememberDeploySlotUnitRefs(const MCLogistics& logistics)
    {
        DeploySlotUnitRefs refs;

        for (size_t lance = 0; lance < MCLogistics::NumLances; ++lance)
        {
            for (size_t slot = 0; slot < MCLogistics::LanceSlots; ++slot)
            {
                const MCLogistics::DeploySlot& deploy = logistics.DeploySlots[lance][slot];

                if (deploy.Unit >= 0)
                {
                    logistics.ForceMechList->GetMechInfo(deploy.Unit, refs.Mechs[lance][slot]);
                }
                else if (deploy.Vehicle >= 0)
                {
                    logistics.ForceVehicleList->GetVehicleInfo(deploy.Vehicle, refs.Vehicles[lance][slot]);
                }
            }
        }

        return refs;
    }

    /// <summary>Points every drop slot at its unit's index in the (reordered) force list again.</summary>
    void RestoreDeploySlotUnitRefs(const MCLogistics& logistics, const DeploySlotUnitRefs& refs)
    {
        for (size_t lance = 0; lance < MCLogistics::NumLances; ++lance)
        {
            for (size_t slot = 0; slot < MCLogistics::LanceSlots; ++slot)
            {
                MCLogistics::DeploySlot& deploy = logistics.DeploySlots[lance][slot];

                if (refs.Mechs[lance][slot] != nullptr)
                {
                    deploy.Unit = logistics.ForceMechList->GetMechIndex(refs.Mechs[lance][slot]);
                }
                else if (refs.Vehicles[lance][slot] != nullptr)
                {
                    deploy.Vehicle = logistics.ForceVehicleList->GetVehicleIndex(refs.Vehicles[lance][slot]);
                }
            }
        }
    }

    bool IsCooperativeCampaign()
    {
        const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        return multiplayer != nullptr && multiplayer->CooperativeCampaign;
    }
}

auto MCLogistics::ReorderMechs() const -> void
{
    // In a co-op campaign the force list is sorted by identity, so a unit that joins it can land anywhere in it, not
    // only at the front as the original's drop-slot bookkeeping assumed: the drop slots follow their units instead.
    const bool cooperative = IsCooperativeCampaign();
    DeploySlotUnitRefs slotUnits;
    if (cooperative)
    {
        slotUnits = RememberDeploySlotUnitRefs(*this);
    }

    // Assigned mechs move from the mech list to the head of the force list; unassigned force mechs go back into the
    // mech list before the first with an equal or higher sort key.
    MoveElements(
        MechList->Mechs, ForceMechList->Mechs, [](const MCLogMech& mech) { return mech.Assigned; }, Front<MCLogMech>);
    MoveElements(
        ForceMechList->Mechs, MechList->Mechs, [](const MCLogMech& mech) { return !mech.Assigned; },
        [](std::vector<std::shared_ptr<MCLogMech>>& list, const MCLogMech& mech)
        {
            return std::ranges::find_if(list, [&](const std::shared_ptr<MCLogMech>& other)
                                        { return other->SortKey >= mech.SortKey; });
        });
    if (cooperative)
    {
        SortCooperativeByID(ForceMechList->Mechs);
        SortCooperativeByID(MechList->Mechs);
    }
    RenumberRows(MechList->Mechs);
    RenumberRows(ForceMechList->Mechs);
    if (cooperative)
    {
        RestoreDeploySlotUnitRefs(*this, slotUnits);
    }
}

auto MCLogistics::ReorderVehicles() const -> void
{
    // As ReorderMechs (the drop slots follow their units in a co-op campaign), with the vehicle list sorted by tonnage.
    const bool cooperative = IsCooperativeCampaign();
    DeploySlotUnitRefs slotUnits;
    if (cooperative)
    {
        slotUnits = RememberDeploySlotUnitRefs(*this);
    }

    MoveElements(
        VehicleList->Vehicles, ForceVehicleList->Vehicles, [](const MCLogVehicle& vehicle) { return vehicle.Assigned; },
        Front<MCLogVehicle>);
    MoveElements(
        ForceVehicleList->Vehicles, VehicleList->Vehicles,
        [](const MCLogVehicle& vehicle) { return !vehicle.Assigned; },
        [](std::vector<std::shared_ptr<MCLogVehicle>>& list, const MCLogVehicle& vehicle)
        {
            return std::ranges::find_if(list, [&](const std::shared_ptr<MCLogVehicle>& other)
                                        { return other->CurTonnage >= vehicle.CurTonnage; });
        });
    // Co-op: the same order on every peer, as for the mechs. An assigned vehicle goes to the front of the force list, so
    // each peer's order followed the order it happened to assign them in (run S: the host's three vehicles and the
    // guests' were reversed, and a refit or repair named by position could reach another vehicle).
    if (cooperative)
    {
        SortCooperativeByID(ForceVehicleList->Vehicles);
        SortCooperativeByID(VehicleList->Vehicles);
    }
    RenumberRows(VehicleList->Vehicles);
    RenumberRows(ForceVehicleList->Vehicles);
    if (cooperative)
    {
        RestoreDeploySlotUnitRefs(*this, slotUnits);
    }
}

auto MCLogistics::RemoveSoldMech(const std::shared_ptr<MCLogMech>& sold) const -> void
{
    if (IsCooperativeCampaign())
    {
        // Back to the reserve while the drop slots' indices are right, then out of the reserve (which no slot names).
        sold->Assigned = false;
        ReorderMechs();
        MechList->RemoveMech(*sold);
        ReorderMechs();
        return;
    }

    const int32_t index = ForceMechList->GetMechIndex(sold);
    ForceMechList->RemoveMech(static_cast<uint8_t>(index));
    ReorderMechs();
}

auto MCLogistics::RemoveSoldVehicle(const std::shared_ptr<MCLogVehicle>& sold) const -> void
{
    if (IsCooperativeCampaign())
    {
        sold->Assigned = false;
        ReorderVehicles();
        VehicleList->RemoveVehicle(*sold);
        ReorderVehicles();
        return;
    }

    const int32_t index = ForceVehicleList->GetVehicleIndex(sold);
    ForceVehicleList->RemoveVehicle(static_cast<uint8_t>(index));
    ReorderVehicles();
}

auto MCLogistics::ReorderWarriors() const -> void
{
    // Assigned pilots move into the assigned list before the first of an equal or higher rank; unassigned ones go
    // back into the pilot list by rank, then callsign.
    MoveElements(
        WarriorList->Warriors, AssignedWarriorList->Warriors,
        [](const MCLogWarrior& warrior) { return warrior.Assigned; },
        [](std::vector<std::shared_ptr<MCLogWarrior>>& list, const MCLogWarrior& warrior)
        {
            return std::ranges::find_if(list, [&](const std::shared_ptr<MCLogWarrior>& other)
                                        { return other->Rank >= warrior.Rank; });
        });
    MoveElements(
        AssignedWarriorList->Warriors, WarriorList->Warriors,
        [](const MCLogWarrior& warrior) { return !warrior.Assigned; },
        [](std::vector<std::shared_ptr<MCLogWarrior>>& list, const MCLogWarrior& warrior)
        {
            auto place = std::ranges::find_if(list, [&](const std::shared_ptr<MCLogWarrior>& other)
                                              { return other->Rank >= warrior.Rank; });

            while (place != list.end() && (*place)->Callsign < warrior.Callsign && (*place)->Rank == warrior.Rank)
            {
                ++place;
            }

            return place;
        });
    RenumberRows(WarriorList->Warriors);
    RenumberRows(AssignedWarriorList->Warriors);
}

auto MCLogistics::ShiftPilots(int32_t from, int32_t amount) const -> void
{
    for (const std::shared_ptr<MCLogMech>& mech : ForceMechList->Mechs)
    {
        if (from <= mech->PilotIndex)
        {
            mech->PilotIndex += amount;
        }
    }

    // Vehicles take pilots from the same list, so their indexes move too.
    for (const std::shared_ptr<MCLogVehicle>& vehicle : ForceVehicleList->Vehicles)
    {
        if (from <= vehicle->PilotIndex)
        {
            vehicle->PilotIndex += amount;
        }
    }
}

auto MCLogistics::RequiredAssigned() const -> bool
{
    if (MultiplayerInitialized)
    {
        return true;
    }

    const auto& mechs = MechList->Mechs;
    const auto& forceMechs = ForceMechList->Mechs;
    const auto& vehicles = VehicleList->Vehicles;
    const auto& forceVehicles = ForceVehicleList->Vehicles;

    // Every required mech needs a deployed mech of its chassis in the force, and every required force mech has to
    // be deployed.
    const bool mechsThere =
        std::ranges::all_of(mechs,
                            [&](const std::shared_ptr<MCLogMech>& mech)
                            {
                                return !mech->Required ||
                                       std::ranges::any_of(
                                           forceMechs, [&](const std::shared_ptr<MCLogMech>& found)
                                           { return mech->Chassis == found->Chassis && found->Deployed; });
                            }) &&
        std::ranges::none_of(forceMechs,
                             [](const std::shared_ptr<MCLogMech>& mech) { return mech->Required && !mech->Deployed; });

    if (!mechsThere)
    {
        return false;
    }

    // The same for vehicles, except that a force vehicle of the chassis counts whether it is deployed or not.
    return std::ranges::all_of(vehicles,
                               [&](const std::shared_ptr<MCLogVehicle>& vehicle)
                               {
                                   return !vehicle->Required ||
                                          std::ranges::any_of(forceVehicles,
                                                              [&](const std::shared_ptr<MCLogVehicle>& found)
                                                              { return vehicle->Chassis == found->Chassis; });
                               }) &&
           std::ranges::none_of(forceVehicles, [](const std::shared_ptr<MCLogVehicle>& vehicle)
                                { return vehicle->Required && !vehicle->Deployed; });
}
