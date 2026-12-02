#include "stdafx.h"
#include "main/MCLogistics.h"
#include "gui/MCGuiSystem.h"
#include "gui/MCScrollPane.h"
#include "lib/MCFatal.h"
#include "lib/MCFitIniFile.h"
#include "lib/MCPacketFile.h"
#include "linkup/MCFidpPlayer.h"
#include "logistics/MCBriefingScreen.h"
#include "logistics/MCLogTextObject.h"
#include "logistics/MCMechBriefBlock.h"
#include "logistics/MCMechRepairBlock.h"
#include "logistics/MCMissionLogisticsBridge.h"
#include "ai/MCMoveGeometry.h"
#include "logistics/MCLogChatInput.h"
#include "logistics/MCMechPurchaseBlock.h"
#include "logistics/MCPilotPurchaseBlock.h"
#include "logistics/MCPurMechList.h"
#include "logistics/MCVehiclePurchaseBlock.h"
#include "logistics/MCPurPilotList.h"
#include "logistics/MCPurVehicleList.h"
#include "logistics/MCPurchaseScreen.h"
#include "logistics/MCRepairScreen.h"
#include "logistics/MCSessionScreen.h"
#include "logistics/MCUnitLimits.h"
#include "logistics/MCVehicleRepairBlock.h"
#include "main/MCGamePaths.h"
#include "main/MCLogisticsShared.h"
#include "main/MCLogWarriorList.h"
#include "main/MCSystemConfig.h"
#include "main/MCGameStrings.h"
#include "main/MCCampaignOwnership.h"
#include "main/MCCoopDiagnostics.h"
#include "mission/MCMission.h"
#include "network/MCMultiPlayer.h"
#include "network/MCMPGameConfiguration.h"
#include "object/MCMechWarrior.h"
#include "object/MCObjectTypeManager.h"
#include "platform/MCDisplay.h"
#include "platform/MCInput.h"
#include "vfx/MCVfxFunctions.h"

#include <unordered_set>

auto MCLogistics::LoadQuickStart(MCFitIniFile& file) -> void
{
    const int32_t homeTeam = MultiPlayer()->HomeTeam;
    CurDeployTonnage = 0;

    if (file.SeekBlock("HammerDown1") == 0)
    {
        HammerDown = true;
    }

    const int32_t result = file.SeekBlock(std::format("Side{}Units", homeTeam != 1 ? 1 : 0));
    Assert(result == 0, static_cast<uint32_t>(result), "Could not find SideUnit block in quickstart");
    MCBriefingScreen& briefing = *BriefingScreen;

    for (size_t slotIndex = 0; slotIndex < NumDropSlots; ++slotIndex)
    {
        const int32_t lance = static_cast<int32_t>(slotIndex / LanceSlots);
        const int32_t slot = static_cast<int32_t>(slotIndex % LanceSlots);
        DeploySlot& deploy = DeploySlots[slotIndex / LanceSlots][slotIndex % LanceSlots];

        if (!LocalDropSlot[slotIndex])
        {
            continue;
        }

        if (ReadRequired<uint32_t>(file, std::format("Slot{}UnitData", slotIndex),
                                   "could not read unitData in quickstart") == 0)
        {
            continue;
        }

        const auto type =
            ReadRequired<uint32_t>(file, std::format("Slot{}Type", slotIndex), "could not read unitType in quickstart");
        const std::string profileKey = std::format("Slot{}UnitProfile", slotIndex);
        const RECT& rect = briefing.SlotRects[slotIndex];

        if (type < 3)
        {
            // A mech: it goes at the head of the force, so every other mech's pilot index moves up one.
            for (const std::shared_ptr<MCLogMech>& other : ForceMechList->Mechs)
            {
                ++other->PilotIndex;
            }

            const std::string profile =
                ReadRequiredText(file, profileKey, 0xfe, "could not read mech profile string in quickstart");
            std::shared_ptr<MCLogMech> mech = ForceMechList->AddMech(profile, false, false, true);
            mech->Assigned = true;

            for (auto& lanceSlots : DeploySlots)
            {
                for (DeploySlot& other : lanceSlots)
                {
                    if (other.Unit >= 0)
                    {
                        ++other.Unit;
                    }
                }
            }

            const std::string pilotProfile = ReadRequiredText(file, std::format("Slot{}PilotProfile", slotIndex), 0xfe,
                                                              "could not read pilot profile string in quickstart");
            AssignedWarriorList->AddWarrior(pilotProfile, false);
            MCLogWarrior& warrior = *AssignedWarriorList->Warriors.front();
            warrior.Assigned = true;
            SetPilot(0, 0);
            const double tonnage = static_cast<double>(CurDeployTonnage) + mech->CurTonnage;

            if (HammerDown || tonnage <= static_cast<double>(MaxDeployTonnage))
            {
                CurDeployTonnage = static_cast<int32_t>(tonnage);
                SendAddMechMessage(*mech, lance, slot);
                warrior.DropLance = lance;
                warrior.DropSlot = slot;
                deploy.Unit = 0;
                mech->Deployed = true;
                warrior.Deployed = true;
                MCMechBriefBlock::Create(mech, briefing, rect.left, rect.top);
            }
        }
        else
        {
            const std::string profile =
                ReadRequiredText(file, profileKey, 0xfe, "could not read vehicle profile string in quickstart");
            std::shared_ptr<MCLogVehicle> vehicle = ForceVehicleList->AddVehicle(profile, false, false, true);
            vehicle->Assigned = true;

            for (auto& lanceSlots : DeploySlots)
            {
                for (DeploySlot& other : lanceSlots)
                {
                    if (other.Vehicle >= 0)
                    {
                        ++other.Vehicle;
                    }
                }
            }

            const double tonnage = static_cast<double>(CurDeployTonnage) + vehicle->CurTonnage;

            if (HammerDown || tonnage <= static_cast<double>(MaxDeployTonnage))
            {
                CurDeployTonnage = static_cast<int32_t>(tonnage);
                SendAddVehicleMessage(*vehicle, lance, slot);
                vehicle->Deployed = true;
                deploy.Vehicle = 0;
                MCMechBriefBlock::Create(vehicle, briefing, rect.left, rect.top);
            }
        }
    }

    int32_t index = 0;

    for (const std::shared_ptr<MCLogMech>& mech : ForceMechList->Mechs)
    {
        mech->RepairBlock->SlotIndex = index++;
    }

    for (const std::shared_ptr<MCLogVehicle>& vehicle : ForceVehicleList->Vehicles)
    {
        vehicle->RepairBlock->SlotIndex = index++;
    }
}

auto MCLogistics::SaveCampaign(std::string_view fileName) -> int32_t
{
    return MCMissionLogisticsBridge::LogisticsSaveGame(fileName);
}

auto MCLogistics::EnsureCooperativeMechId(MCLogPart& mech) -> uint32_t
{
    if (mech.CooperativeMechID != 0)
    {
        if (NextCooperativeMechID != 0 && NextCooperativeMechID <= mech.CooperativeMechID)
        {
            NextCooperativeMechID = mech.CooperativeMechID == std::numeric_limits<uint32_t>::max()
                                        ? 0
                                        : mech.CooperativeMechID + 1;
        }
        return mech.CooperativeMechID;
    }

    if (NextCooperativeMechID == 0)
    {
        LogCooperativeCampaignDiagnostic("MCLogistics: exhausted campaign BattleMech ID space");
        return 0;
    }

    mech.CooperativeMechID = NextCooperativeMechID;
    NextCooperativeMechID = NextCooperativeMechID == std::numeric_limits<uint32_t>::max()
                                ? 0
                                : NextCooperativeMechID + 1;
    return mech.CooperativeMechID;
}

auto MCLogistics::EnsureCooperativeMechIds() -> void
{
    uint32_t greatest = 0;
    const auto findGreatest = [&](const std::unique_ptr<MCLogMechList>& list)
    {
        if (list == nullptr)
        {
            return;
        }
        for (const std::shared_ptr<MCLogMech>& mech : list->Mechs)
        {
            greatest = std::max(greatest, mech->CooperativeMechID);
        }
    };
    findGreatest(ForceMechList);
    findGreatest(MechList);
    const auto findGreatestVehicle = [&](const std::unique_ptr<MCLogVehicleList>& list)
    {
        if (list == nullptr)
        {
            return;
        }
        for (const std::shared_ptr<MCLogVehicle>& vehicle : list->Vehicles)
        {
            greatest = std::max(greatest, vehicle->CooperativeMechID);
        }
    };
    findGreatestVehicle(ForceVehicleList);
    findGreatestVehicle(VehicleList);
    if (greatest != 0 && NextCooperativeMechID != 0 && NextCooperativeMechID <= greatest)
    {
        NextCooperativeMechID = greatest == std::numeric_limits<uint32_t>::max() ? 0 : greatest + 1;
    }

    std::unordered_set<uint32_t> seen;
    const auto assignMissingOrDuplicate = [&](const std::unique_ptr<MCLogMechList>& list, std::string_view name)
    {
        if (list == nullptr)
        {
            return;
        }
        for (size_t index = 0; index < list->Mechs.size(); ++index)
        {
            MCLogMech& mech = *list->Mechs[index];
            const uint32_t previous = mech.CooperativeMechID;
            if (previous == 0 || !seen.insert(previous).second)
            {
                mech.CooperativeMechID = 0;
                const uint32_t assigned = EnsureCooperativeMechId(mech);
                if (assigned != 0)
                {
                    seen.insert(assigned);
                }
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: company mech ID migration list={} index={} oldId={} newId={} chassis={} variant={} ownerSlot={} pilotIndex={}",
                    name, index, previous, assigned, mech.Chassis, mech.NameVariant, mech.CooperativeOwnerSlot,
                    mech.PilotIndex));
            }
        }
    };
    // Fixed traversal order makes legacy migration repeatable for peers loading the same save.
    assignMissingOrDuplicate(ForceMechList, "force");
    assignMissingOrDuplicate(MechList, "reserve");

    // Company vehicles share the ID space (after every mech, so existing mech IDs and their order are unchanged).
    const auto assignVehicles = [&](const std::unique_ptr<MCLogVehicleList>& list, std::string_view name)
    {
        if (list == nullptr)
        {
            return;
        }
        for (size_t index = 0; index < list->Vehicles.size(); ++index)
        {
            MCLogVehicle& vehicle = *list->Vehicles[index];
            const uint32_t previous = vehicle.CooperativeMechID;
            if (previous == 0 || !seen.insert(previous).second)
            {
                vehicle.CooperativeMechID = 0;
                const uint32_t assigned = EnsureCooperativeMechId(vehicle);
                if (assigned != 0)
                {
                    seen.insert(assigned);
                }
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: company vehicle ID migration list={} index={} oldId={} newId={} chassis={} nameIndex={} "
                    "ownerSlot={}",
                    name, index, previous, assigned, vehicle.Chassis, vehicle.NameIndex, vehicle.CooperativeOwnerSlot));
            }
        }
    };
    assignVehicles(ForceVehicleList, "force");
    assignVehicles(VehicleList, "reserve");
}

void MCLogistics::LogCooperativeCompanyMechIdentities(std::string_view phase) const
{
    const auto logList = [&](const std::unique_ptr<MCLogMechList>& list, std::string_view location)
    {
        if (list == nullptr)
        {
            return;
        }
        for (size_t index = 0; index < list->Mechs.size(); ++index)
        {
            const MCLogMech& mech = *list->Mechs[index];
            std::string callsign = "<none>";
            if (AssignedWarriorList != nullptr && mech.PilotIndex >= 0 &&
                static_cast<size_t>(mech.PilotIndex) < AssignedWarriorList->Warriors.size())
            {
                callsign = AssignedWarriorList->Warriors[static_cast<size_t>(mech.PilotIndex)]->Callsign;
            }
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: company-id phase={} location={} index={} stableId={} profile={} chassis={} variant={} ownerSlot={} ownerId={} pilotIndex={} callsign={}",
                phase, location, index, mech.CooperativeMechID, mech.FileName, mech.Chassis,
                mech.NameVariant, mech.CooperativeOwnerSlot, mech.CooperativeOwnerID, mech.PilotIndex, callsign));
        }
    };
    logList(ForceMechList, "force");
    logList(MechList, "reserve");
}

auto MCLogistics::ApplyCooperativePurchaseMechIds(std::string_view profile, uint32_t firstID,
                                                  uint16_t count) -> bool
{
    if (firstID == 0 || count == 0 || firstID > std::numeric_limits<uint32_t>::max() - (count - 1))
    {
        return false;
    }

    std::vector<std::shared_ptr<MCLogMech>> purchased;
    for (const std::shared_ptr<MCLogMech>& mech : MechList->Mechs)
    {
        // FileName is the localized display name, not the catalog profile key. At this ordered commit boundary all
        // previously accepted company mechs already have IDs, so the newly added ID-zero reserve entries are exact.
        if (mech->CooperativeMechID == 0)
        {
            purchased.push_back(mech);
        }
    }
    if (purchased.size() != count)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: purchase ID commit mismatch profile={} expectedCount={} newUnidentified={}", profile,
            count, purchased.size()));
        return false;
    }

    for (uint32_t offset = 0; offset < count; ++offset)
    {
        const uint32_t id = firstID + offset;
        const auto exists = [&](const std::unique_ptr<MCLogMechList>& list)
        {
            return std::ranges::any_of(list->Mechs, [id](const std::shared_ptr<MCLogMech>& mech)
                                       { return mech->CooperativeMechID == id; });
        };
        if (exists(ForceMechList) || exists(MechList))
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: purchase ID commit would duplicate company mech ID {}", id));
            return false;
        }
    }

    for (uint32_t offset = 0; offset < count; ++offset)
    {
        MCLogMech& mech = *purchased[offset];
        mech.CooperativeMechID = firstID + offset;
        EnsureCooperativeMechId(mech);
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: applied host purchase ID stableId={} profile={} chassis={} variant={} ownerSlot={} pilotIndex={}",
            mech.CooperativeMechID, mech.FileName, mech.Chassis, mech.NameVariant, mech.CooperativeOwnerSlot,
            mech.PilotIndex));
    }
    LogCooperativeCompanyMechIdentities("guest-purchase-commit");
    return true;
}

auto MCLogistics::ApplyCooperativePurchaseVehicleIds(std::string_view profile, uint32_t firstID, uint16_t count)
    -> bool
{
    if (firstID == 0 || count == 0 || firstID > std::numeric_limits<uint32_t>::max() - (count - 1))
    {
        return false;
    }

    // At this ordered commit boundary every earlier company unit already has an ID, so the ID-zero reserve vehicles
    // are exactly the newly purchased ones.
    std::vector<std::shared_ptr<MCLogVehicle>> purchased;
    for (const std::shared_ptr<MCLogVehicle>& vehicle : VehicleList->Vehicles)
    {
        if (vehicle->CooperativeMechID == 0)
        {
            purchased.push_back(vehicle);
        }
    }
    if (purchased.size() != count)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: vehicle purchase ID commit mismatch profile={} expectedCount={} newUnidentified={}", profile,
            count, purchased.size()));
        return false;
    }

    const auto idInUse = [&](uint32_t id)
    {
        const auto inVehicles = [id](const std::unique_ptr<MCLogVehicleList>& list)
        {
            return std::ranges::any_of(list->Vehicles, [id](const std::shared_ptr<MCLogVehicle>& vehicle)
                                       { return vehicle->CooperativeMechID == id; });
        };
        const auto inMechs = [id](const std::unique_ptr<MCLogMechList>& list)
        {
            return std::ranges::any_of(list->Mechs,
                                       [id](const std::shared_ptr<MCLogMech>& mech) { return mech->CooperativeMechID == id; });
        };
        return inVehicles(ForceVehicleList) || inVehicles(VehicleList) || inMechs(ForceMechList) || inMechs(MechList);
    };
    for (uint32_t offset = 0; offset < count; ++offset)
    {
        if (idInUse(firstID + offset))
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: vehicle purchase ID commit would duplicate company unit ID {}", firstID + offset));
            return false;
        }
    }

    for (uint32_t offset = 0; offset < count; ++offset)
    {
        MCLogVehicle& vehicle = *purchased[offset];
        vehicle.CooperativeMechID = firstID + offset;
        EnsureCooperativeMechId(vehicle);
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: applied host vehicle purchase ID stableId={} profile={} chassis={} nameIndex={} ownerSlot={}",
            vehicle.CooperativeMechID, vehicle.FileName, vehicle.Chassis, vehicle.NameIndex,
            vehicle.CooperativeOwnerSlot));
    }
    return true;
}

namespace
{
    /// <summary>
    /// The save's force entries of one kind: <c>count</c> blocks <paramref name="prefix"/>n (from
    /// <paramref name="first"/>), each naming a profile or a packet of the save. The original read the names into its
    /// block name buffer, so a profile name of 0x4f characters or more is taken as a packet entry.
    /// </summary>
    template <typename ProfileEntry, typename PacketEntry>
    void ReadForceEntries(MCFitIniFile& file, std::string_view prefix, int32_t first, uint32_t count,
                          std::string_view blockError, std::string_view packetError, ProfileEntry profileEntry,
                          PacketEntry packetEntry)
    {
        for (int32_t index = first; index < first + static_cast<int32_t>(count); index++)
        {
            std::string name = std::format("{}{}", prefix, index);
            int32_t result = file.SeekBlock(name);
            Assert(result == 0, 0, blockError);

            if (ReadText(file, "Profile", 0x4f, name))
            {
                profileEntry(name);
                continue;
            }

            const auto packet = ReadRequired<uint32_t>(file, "PacketNum", packetError);
            packetEntry(static_cast<int32_t>(packet + 1));
        }
    }

    /// <summary>The count of a force section (0 when the save has no such block).</summary>
    uint32_t ReadForceCount(MCFitIniFile& file, std::string_view block, std::string_view name, std::string_view error)
    {
        if (file.SeekBlock(block) != 0)
        {
            return 0;
        }

        return ReadRequired<uint32_t>(file, name, error);
    }

    /// <summary>A force entry's NumAvailable (1 when missing).</summary>
    int32_t CopiesOf(MCFitIniFile& file)
    {
        return file.Read<int32_t>("NumAvailable").value_or(1);
    }

    /// <summary>
    /// The Assigned flag of the [General] block of the profile in packet <paramref name="packet"/> (required, failing
    /// with <paramref name="readError"/>, when there is one).
    /// </summary>
    bool PacketAssigned(MCPacketFile& packetFile, int32_t packet, std::string_view seekError,
                        std::string_view openError, std::string_view blockError,
                        std::optional<std::string_view> readError)
    {
        MCFitIniFile profile;
        int32_t result = packetFile.SeekPacket(packet);
        Assert(result == 0, static_cast<uint32_t>(result), seekError);
        result = profile.Open(packetFile, packetFile.GetPacketSize());
        Assert(result == 0, static_cast<uint32_t>(result), openError);
        result = profile.SeekBlock("General");
        Assert(result == 0, static_cast<uint32_t>(result), blockError);

        if (readError.has_value())
        {
            return ReadRequired<bool>(profile, "Assigned", *readError);
        }

        return profile.Read<bool>("Assigned").value_or(false);
    }
}

auto MCLogistics::LoadCampaign(std::string_view saveName, std::string_view extension, bool newCampaign, bool loadForce,
                               std::string_view cooperativeScenario) -> int32_t
{
    MCPacketFile packetFile;
    MCFitIniFile file;
    bool quickStart = false;
    bool appliedMissionResults = false;
    const bool cooperativeCampaign = MultiPlayer() != nullptr && !cooperativeScenario.empty();
    const auto loadFailure = [&](std::string_view stage, int32_t error)
    {
        if (cooperativeCampaign)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: co-op campaign load failed stage={} save={} scenario={} error={}", stage, saveName,
                cooperativeScenario, error));
        }
        return error;
    };

    CooperativeCampaignSaveName = cooperativeCampaign ? std::string(saveName) : std::string();
    BriefingScreen->ButtonsLocked = false;
    GuiSystem().ActivatePaletteFromTga(ArtPath + "logart\\lsrupm05.tga");

    // Start from empty lists and inventories.
    MechList->Clear();
    ForceMechList->Clear();
    WarriorList->Clear();
    AssignedWarriorList->Clear();
    VehicleList->Clear();
    ForceVehicleList->Clear();
    ComponentInventory = std::make_unique<MCInventoryList>();
    PurchaseComponents = std::make_unique<MCInventoryList>();

    if (PurMechList != nullptr)
    {
        PurMechList->Clear();
    }

    if (PurVehicleList != nullptr)
    {
        PurVehicleList->Clear();
    }

    if (PurPilotList != nullptr)
    {
        PurPilotList->Clear();
    }

    for (auto& lance : DeploySlots)
    {
        lance.fill({-1, -1});
    }

    // A save that can't be opened is refused (issue #25: the original went on reading it); the caller stays where it
    // is, and the next load fills the lists again.
    int32_t result = packetFile.Open(GamePath(SavePath, saveName, extension));
    Assert(result == 0, 0, " campaign file NOT Valid! ");

    if (result == 0)
    {
        result = packetFile.SeekPacket(0);
        Assert(result == 0, 0, " could not find initial campaign file ");
    }

    if (result == 0)
    {
        result = file.Open(packetFile, packetFile.GetPacketSize());
        Assert(result == 0, 0, " could not open initial campaign file ");
    }

    if (result != 0)
    {
        return loadFailure("open-save", result);
    }

    NextCooperativeMechID = 1;
    if (cooperativeCampaign && file.SeekBlock("CoopUnitIds") == 0)
    {
        NextCooperativeMechID = file.Read<uint32_t>("NextMechID").value_or(1);
        if (NextCooperativeMechID == 0)
        {
            SDL_Log("MCLogistics: co-op campaign exhausted its persistent BattleMech ID space");
        }
    }

    if (!newCampaign)
    {
        // The planet picks the master mission file (Solo play names it after the save).
        if (file.SeekBlock("Planet") == 0)
        {
            CurPlanet = ReadRequired<int32_t>(file, "Setting", " could not find Setting in Planet Block ");
        }
        else
        {
            CurPlanet = 0;
        }

        const std::string missionName =
            !Solo ? std::string(CurPlanet == 0 ? "mechcmdr1" : "xmechcmdr1") : std::format("campaign{}", saveName);
        MissionName = missionName;
        Mission()->ReloadCampaign(MissionName);
    }

    result = file.SeekBlock("General");
    Assert(result == 0, 0, " could not find General Block in campaign file ");

    if (MultiPlayer() == nullptr || cooperativeCampaign)
    {
        PurchaseFile = ReadRequiredText(file, "purchaseFile", 0x7f, " cound not read purchasing file in campain file ");

        if (MultiPlayer() == nullptr)
        {
            PlayerLights.reset();
        }
    }
    else
    {
        // Original behaviour (OB-100): MainPurchaseFile is read only when the PurchaseInfo block is missing (from the
        // block the file was on); with the block there, "purchase" is used.
        std::string purchaseName = "purchase";

        if (file.SeekBlock("PurchaseInfo") != 0)
        {
            ReadText(file, "MainPurchaseFile", 9, purchaseName);
        }

        MCFitIniFile purchasing;
        result = purchasing.Open(GamePath(MissionPath, purchaseName, ".fit"));
        Assert(result == 0, 0, " could not open purchasing file ");
        result = purchasing.SeekBlock("PilotCosts");
        Assert(result == 0, static_cast<uint32_t>(result), "Could not find PilotCosts block in purchasing file");
        PilotCosts[0] = ReadRequired<int32_t>(purchasing, "Green", "Could not read Green pilot in purchasing file");
        PilotCosts[1] = ReadRequired<int32_t>(purchasing, "Regular", "Could not read Regular pilot in purchasing file");
        PilotCosts[2] = ReadRequired<int32_t>(purchasing, "Veteran", "Could not read Veteran pilot in purchasing file");
        PilotCosts[3] = ReadRequired<int32_t>(purchasing, "Elite", "Could not read Elite pilot in purchasing file.");
    }

    RepairScreen->ClearSelection();
    int32_t savedMission = 0;

    if (MultiPlayer() == nullptr || cooperativeCampaign)
    {
        if (const MCFitResult<int32_t> number = file.Read<int32_t>("MissionNumber"); number.has_value())
        {
            // Issue #25: the number picks the campaign's scenario (or, one past the last, its end); one the campaign
            // doesn't have refuses the save.
            if (*number < 0 || static_cast<size_t>(*number) > Mission()->Scenarios.size())
            {
                SDL_Log("MCLogistics: %.*s names mission %d of %zu", static_cast<int>(saveName.size()), saveName.data(),
                        *number, Mission()->Scenarios.size());
                return loadFailure("saved-mission-index", READ_ERR);
            }

            savedMission = *number;
            CurrentMission = savedMission;
        }
        else
        {
            savedMission = -1;
        }

        result = file.SeekBlock("ResourcePoints");
        Assert(result == 0, 0, " could not find Resource Points ");
        ResourcePoints = static_cast<int32_t>(
            ReadRequired<uint32_t>(file, "numPoints", " Could not find resource points in campaign file "));

        if (cooperativeCampaign)
        {
            if (loadForce)
            {
                // The configured-match start packet carries the host's balance so every peer starts from one wallet.
                ResourcePoints = MultiPlayer()->HomeTeam == 0 ? MultiPlayer()->Match.Team1Points
                                                              : MultiPlayer()->Match.Team2Points;
            }

            // The campaign's scenario names are lower case (mis0101); a launch argument typed in another case (MIS0505)
            // used to fail this lookup and leave the host in the ordinary multiplayer screens. The authored spelling
            // is the one every peer and every later message uses.
            // The scenario "auto" (a launcher's way of saying "wherever this save is") is the mission the save names;
            // a campaign start file names none and is at the first mission, and a finished campaign has none left.
            // (Copied first: the view may be the very string assigned below.)
            std::string requestedScenario(cooperativeScenario);
            if (MCIEquals(requestedScenario, "auto"))
            {
                const int32_t index = savedMission < 0 ? 0 : savedMission;
                if (static_cast<size_t>(index) >= Mission()->Scenarios.size())
                {
                    return loadFailure("campaign-complete-no-mission-left", READ_ERR);
                }

                requestedScenario = Mission()->Scenarios[static_cast<size_t>(index)];
            }

            const auto found = std::ranges::find_if(Mission()->Scenarios, [&](const std::string& name)
                                                    { return MCIEquals(name, requestedScenario); });
            if (found == Mission()->Scenarios.end())
            {
                SDL_Log("MCLogistics: %s is not a scenario in campaign %.*s", requestedScenario.c_str(),
                        static_cast<int>(MissionName.size()), MissionName.data());
                return loadFailure("campaign-scenario-lookup", READ_ERR);
            }
            CurrentMission = static_cast<int32_t>(std::distance(Mission()->Scenarios.begin(), found));
            // A configured match reloads the selected scenario without applying an old results packet. During a
            // campaign transition, keep the save's mission index so the preceding mission's packet is consumed.
            if (loadForce)
            {
                savedMission = CurrentMission;
            }
            MpMissionName = *found;
            // The host's start message names the scenario from here, so the guests get the authored spelling too.
            GameConfiguration.CampaignScenario = *found;
        }
    }
    else
    {
        result = file.SeekBlock("Multiplayer");
        Assert(result == 0, 0, "This is not a multiplayer file!");
        MpMissionName = ReadRequiredText(file, "MissionName", 0x7f, "No mission file in save game file!");
        PlanningTime = file.Read<uint32_t>("PlanningTime").value_or(DefaultPlanningTime);

        // The team's resource points (typed on the session screen, or configured) are shared among its players.
        const int32_t teamPlayers = static_cast<int32_t>(MultiPlayer()->PlayersOnHomeTeam()->size());
        const MPMatchState& match = MultiPlayer()->Match;
        ResourcePoints = (MultiPlayer()->HomeTeam == 0 ? match.Team1Points : match.Team2Points) / teamPlayers;

        if (file.SeekBlock("MPQuickStart") == 0)
        {
            Mission()->CurrentScenario = -1;
            Mission()->CurrentMovie = 0;
            GetCurrentMission();
            LoadQuickStart(file);
            quickStart = true;
        }
    }

    if ((MultiPlayer() == nullptr || cooperativeCampaign) && !quickStart)
    {
        // The force: unassigned then assigned entries of each kind, numbered on from the unassigned ones. An entry
        // names a profile or a packet of this save.
        // Port fix: an assigned list whose unassigned block is missing starts at 0; the original started at a
        // leftover value (the extension pointer, the uninitialised count, or the mech loop's counter).
        const uint32_t numWarriors = ReadForceCount(file, "Warriors", "NumWarriors", " could not read warrior count ");
        ReadForceEntries(
            file, "Warrior", 0, numWarriors, " could not find warrior block ", " could not find warrior Data ",
            [&](const std::string& profile) { WarriorList->AddWarrior(profile, true); },
            [&](int32_t packet) { WarriorList->AddWarrior(packetFile, packet, true); });
        const uint32_t numAssignedWarriors =
            ReadForceCount(file, "AssWarriors", "NumAssWarriors", " could not read Assigned warrior count ");
        // Original behaviour: an assigned pilot given by profile joins the unassigned list.
        ReadForceEntries(
            file, "Warrior", static_cast<int32_t>(numWarriors), numAssignedWarriors, " could not find warrior block ",
            " could not find warrior Data ",
            [&](const std::string& profile) { WarriorList->AddWarrior(profile, true); },
            [&](int32_t packet) { AssignedWarriorList->AddWarrior(packetFile, packet, false); });

        const uint32_t numMechs = ReadForceCount(file, "Mechs", "NumMechs", " could not read mech count ");
        ReadForceEntries(
            file, "Mech", 0, numMechs, " could not find mech block ", " could not find Mech Data ",
            [&](const std::string& profile)
            {
                for (int32_t copy = CopiesOf(file); copy > 0; copy--)
                {
                    MechList->AddMech(profile, false, true, true);
                }
            },
            [&](int32_t packet)
            {
                for (int32_t copy = CopiesOf(file); copy > 0; copy--)
                {
                    MechList->AddMech(packetFile, packet);
                }
            });
        const uint32_t numAssignedMechs =
            ReadForceCount(file, "AssMechs", "NumAssMechs", " could not read assigned mech count ");
        // Original behaviour: an assigned mech given by profile joins the unassigned list.
        ReadForceEntries(
            file, "Mech", static_cast<int32_t>(numMechs), numAssignedMechs, " could not find mech block ",
            " could not find Mech Data ",
            [&](const std::string& profile) { MechList->AddMech(profile, false, true, true); },
            [&](int32_t packet) { ForceMechList->AddMech(packetFile, packet); });

        const uint32_t numVehicles = ReadForceCount(file, "Vehicles", "NumVehicles", " could not read vehicle count ");
        ReadForceEntries(
            file, "Vehicle", 0, numVehicles, " could not find Vehicle block ", " could not find vehicle Data ",
            [&](const std::string& profile)
            {
                for (int32_t copy = CopiesOf(file); copy > 0; copy--)
                {
                    VehicleList->AddVehicle(profile, false, false, true);
                }
            },
            [&](int32_t packet)
            {
                const int32_t copies = CopiesOf(file);
                // The packet's [General] Assigned says which list the vehicle goes to.
                const bool assigned =
                    PacketAssigned(packetFile, packet, " Vehicle Packet Not Found ", " Vehicle file could not open ",
                                   "Failed General Block in Vehicle", std::nullopt);
                MCLogVehicleList& list = assigned ? *ForceVehicleList : *VehicleList;

                for (int32_t copy = 0; copy < copies; copy++)
                {
                    result = packetFile.SeekPacket(packet);
                    Assert(result == 0, 0, " Vehicle Packet Not Found ");
                    list.AddVehicle(packetFile, packet);
                }
            });
        const uint32_t numAssignedVehicles =
            ReadForceCount(file, "AssVehicles", "NumAssVehicles", " could not read vehicle count ");
        ReadForceEntries(
            file, "Vehicle", static_cast<int32_t>(numVehicles), numAssignedVehicles, " could not find Vehicle block ",
            " could not find vehicle Data ",
            [&](const std::string& profile) { VehicleList->AddVehicle(profile, false, false, true); },
            [&](int32_t packet)
            {
                std::shared_ptr<MCLogVehicle> vehicle = ForceVehicleList->AddVehicle(packetFile, packet);

                if (loadForce || newCampaign)
                {
                    vehicle->Deployed = false;
                }
            });
    }

    // Every component the game knows (allcomp.fit), with no copies.
    {
        MCFitIniFile allComponents;
        result = allComponents.Open(GamePath(ObjectPath, "allcomp", ".fit"));
        Assert(result == 0, static_cast<uint32_t>(result), " Couldn't find allcomp.fit ");
        result = allComponents.SeekBlock("Components");
        Assert(result == 0, 0, " could not read component block ");
        const auto count = ReadRequired<uint32_t>(allComponents, "NumComponents", " could not read component count ");

        for (int32_t index = 0; index < static_cast<int32_t>(count); index++)
        {
            result = allComponents.SeekBlock(std::format("Componant{}", index));
            Assert(result == 0, 0, " could not read component entry in allcomp ");
            const auto masterID =
                ReadRequired<uint8_t>(allComponents, "ComponantID", " could not read component entry in allcomp ");
            ComponentInventory->AddItem(
                masterID, ComponentInventory->CreateStat(static_cast<uint8_t>(index), 0, 0, 0, 0xff), true);
            ComponentInventory->LoadDescription(ComponentInventory->GetIndexFromMasterID(masterID), std::nullopt);
        }
    }

    // The save's components: the counts of the known ones, and any new ones.
    if (file.SeekBlock("Components") == 0)
    {
        const auto count = ReadRequired<uint32_t>(file, "NumComponents", " could not read component count ");

        for (int32_t index = 0; index < static_cast<int32_t>(count); index++)
        {
            // Original behaviour: a bad component entry ends the load here, returning the error.
            result = file.SeekBlock(std::format("Componant{}", index));

            if (result != 0)
            {
                return loadFailure("campaign-component-block", result);
            }

            const MCFitResult<uint8_t> masterID = file.Read<uint8_t>("ComponantID");

            if (!masterID.has_value())
            {
                return loadFailure("campaign-component-id", std::to_underlying(masterID.error()));
            }

            const MCFitResult<int32_t> available = file.Read<int32_t>("NumAvailable");

            if (!available.has_value())
            {
                return loadFailure("campaign-component-count", std::to_underlying(available.error()));
            }

            MCInventoryList& inventory = *ComponentInventory;

            if (inventory.GetIndexFromMasterID(*masterID) == -1)
            {
                inventory.AddItem(
                    *masterID,
                    inventory.CreateStat(static_cast<uint8_t>(index), 0, 0, static_cast<int16_t>(*available), 0xff),
                    true);
                inventory.LoadDescription(inventory.GetIndexFromMasterID(*masterID), std::nullopt);
            }
            else
            {
                inventory.AddCountToItem(*available, *masterID);
            }
        }
    }

    // Time passes between missions: the pilots heal.
    if (!newCampaign && !loadForce)
    {
        AssignedWarriorList->Heal(1);
        WarriorList->Heal(2);
    }

    // A co-op campaign can advance to a different scenario while staying in multiplayer. In that case, consume the
    // previous scenario's local results packet just like single-player campaign progression does.
    if (CurrentMission == savedMission || newCampaign || (MultiPlayer() != nullptr && !cooperativeCampaign))
    {
        // The current scenario names a scenario of the campaign, which the briefing and the mission start read.
        if ((MultiPlayer() == nullptr || cooperativeCampaign) &&
            (CurrentMission < 0 || static_cast<size_t>(CurrentMission) >= Mission()->Scenarios.size()))
        {
            SDL_Log("MCLogistics: mission %d is past the campaign's %zu", CurrentMission, Mission()->Scenarios.size());
            return loadFailure("next-mission-index", READ_ERR);
        }

        Mission()->CurrentScenario = CurrentMission;
        Mission()->CurrentMovie = CurrentMission + 1;
        GetCurrentMission();
    }
    else
    {
        appliedMissionResults = true;
        // Coming back from a mission: apply its results (the "<mission>.pkk" save the mission wrote).
        const std::string& resultName = CurrentMission - 1 == -1 ? Mission()->Scenarios[Mission()->CurrentScenario]
                                                                 : Mission()->Scenarios[CurrentMission - 1];
        if (cooperativeCampaign)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: applying co-op results player={} savedMission={} nextMission={} result={} save={}",
                MultiPlayer()->IsHost ? "host" : "guest", savedMission, CurrentMission, resultName, saveName));
        }
        MCPacketFile resultFile;
        result = resultFile.Open(GamePath(SavePath, resultName, ".pkk"));

        if (result != 0)
        {
            return loadFailure("open-results-packet", result);
        }

        result = resultFile.SeekPacket(0);
        Assert(result == 0, 0, " could not find mission result file ");
        // Port fix: the original reopened the campaign FitIniFile without closing it first.
        file.Close();
        result = file.Open(resultFile, resultFile.GetPacketSize());
        Assert(result == 0, 0, " could not open mission result file ");
        result = file.SeekBlock("General");
        Assert(result == 0, 0, " could not find General Block in mission file ");
        PurchaseFile = ReadRequiredText(file, "purchaseFile", 0x7f, " cound not read purchasing file in campain file ");
        result = file.SeekBlock("ResourcePoints");
        Assert(result == 0, 0, " could not find Resource Points ");
        const auto points =
            ReadRequired<uint32_t>(file, "numPoints", " Could not find resource points in mission file ");
        ResourcePoints = static_cast<int32_t>(points + static_cast<uint32_t>(ResourcePoints));

        const uint32_t numWarriors = ReadForceCount(file, "Warriors", "NumWarriors", " could not read warrior count ");
        ReadForceEntries(
            file, "Warrior", 0, numWarriors, " could not find warrior block ", " could not find warrior Data ",
            [](const std::string&) { Assert(false, 0, " Somehow game write out a profile instead of a packet ! "); },
            [&](int32_t packet)
            {
                // A pilot not in the list (5) joins it.
                if (AssignedWarriorList->ReplaceWarrior(resultFile, packet) == 5)
                {
                    AssignedWarriorList->AddWarrior(resultFile, packet, false);
                }
            });

        const uint32_t numMechs = ReadForceCount(file, "Mechs", "NumMechs", " could not read mech count ");
        static constexpr std::string_view assignedError =
            "could not find Assigned variable in [General] block in mech packet in save file";
        ReadForceEntries(
            file, "Mech", 0, numMechs, " could not find mech block ", " could not find Mech Data ",
            [&](const std::string& profile) { ForceMechList->AddMech(profile, false, true, true); },
            [&](int32_t packet)
            {
                const bool assigned =
                    PacketAssigned(resultFile, packet, "could not find mech packet in save file",
                                   "could not open mech packet in save file",
                                   "could not find [General] block in mech packet in save file", assignedError);

                // An assigned mech replaces its copy in the force; one not there (5), or an unassigned one, is added.
                if (assigned && ForceMechList->ReplaceMech(resultFile, packet) != 5)
                {
                    return;
                }

                (assigned ? ForceMechList : MechList)->AddMech(resultFile, packet);
            });

        // Force vehicles that were deployed are gone in the original rules (the head of the list only).
        if (!cooperativeCampaign)
        {
            while (!ForceVehicleList->Vehicles.empty() && ForceVehicleList->Vehicles.front()->Deployed)
            {
                ForceVehicleList->RemoveVehicle(0);
            }
        }

        // Salvaged mechs (not yet the player's) take the first pilot indexes; the others' move up past them.
        const auto salvaged = static_cast<int32_t>(std::ranges::count_if(
            ForceMechList->Mechs, [](const std::shared_ptr<MCLogMech>& mech) { return mech->NotMineYet; }));
        ShiftPilots(0, salvaged);
        int32_t nextPilot = 0;

        for (const std::shared_ptr<MCLogMech>& mech : ForceMechList->Mechs)
        {
            if (mech->NotMineYet)
            {
                mech->NotMineYet = false;
                mech->PilotIndex = nextPilot++;
            }
        }

        // In a co-op campaign the company vehicles that survived come home with their condition and pilot; only
        // destroyed ones are lost, and the pilot of a lost one goes back to the roster. This runs after the shift
        // above: pilots that joined the assigned list went in at its head, so until then every vehicle's PilotIndex
        // is stale and would release the wrong pilot.
        if (cooperativeCampaign)
        {
            ApplyCooperativeVehicleResults(file);
        }

        // Mechs whose pilot ejected (and lives), then those whose pilot died, leave the force with their pilot; the
        // scan restarts after each.
        auto releaseMechs = [&](auto leaves, bool modifierFirst)
        {
            for (int32_t index = 0; index < ForceMechList->GetMechCount();)
            {
                std::shared_ptr<MCLogMech> mech;
                ForceMechList->GetMechInfo(index, mech);
                std::shared_ptr<MCLogWarrior> pilot;

                // Port fix (co-op, code review): a force mech with no pilot is passed over (see
                // MCResultsReleaseSkipsMech); the list reads its negative index as the first pilot.
                if (!MCResultsReleaseSkipsMech(cooperativeCampaign, mech->PilotIndex))
                {
                    AssignedWarriorList->GetWarriorInfo(mech->PilotIndex, pilot);
                    Assert(pilot != nullptr, 0, " Warrior in an assigned mech is NULL ");
                }

                if (pilot == nullptr || !leaves(*pilot))
                {
                    index++;
                    continue;
                }

                std::shared_ptr<MCLogMech> released = ForceMechList->ExtractMech(index);
                std::shared_ptr<MCLogWarrior> releasedPilot = AssignedWarriorList->ExtractWarrior(released->PilotIndex);
                ShiftPilots(released->PilotIndex, -1);
                released->PilotIndex = -1;
                released->Deployed = false;
                released->Assigned = false;
                releasedPilot->Ejected = false;
                releasedPilot->Assigned = false;
                MCLogMech& moved = *released;
                MechList->AddMech(std::move(released), true);

                if (modifierFirst)
                {
                    moved.CalcPilotModifier();
                }

                WarriorList->AddWarrior(std::move(releasedPilot), true);

                if (!modifierFirst)
                {
                    moved.CalcPilotModifier();
                }

                index = 0;
            }
        };

        releaseMechs([](const MCLogWarrior& pilot) { return pilot.Ejected && pilot.Health > 0.0f; }, true);
        releaseMechs([](const MCLogWarrior& pilot) { return pilot.Health == 0.0f; }, false);

        if (file.SeekBlock("Components") == 0)
        {
            const auto count = ReadRequired<uint32_t>(file, "NumComponents", " could not read component count ");

            for (int32_t index = 0; index < static_cast<int32_t>(count); index++)
            {
                result = file.SeekBlock(std::format("Componant{}", index));
                Assert(result == 0, static_cast<uint32_t>(result), "Could not find Component Block");
                const auto masterID = ReadRequired<uint8_t>(file, "ComponantID", "Could not find Component Master ID");
                const auto available =
                    ReadRequired<int32_t>(file, "NumAvailable", "Could not find Component numAvailable");
                ComponentInventory->AddCountToItem(available, masterID);
            }
        }

        if (!loadForce)
        {
            AssignedWarriorList->Heal(1);
        }

        resultFile.Close();
    }

    if (cooperativeCampaign && appliedMissionResults)
    {
        // A post-mission load takes the results branch above; load the newly selected mission's briefing, map and
        // deployment data here, as the single-player caller does before applying its results.
        Mission()->CurrentScenario = CurrentMission;
        Mission()->CurrentMovie = CurrentMission + 1;
        GetCurrentMission();

        // The result packet is open in `file` now. Reopen the campaign save so its compatibility owner-slot block is
        // still available while the returned force is assigned back to the players.
        file.Close();
        result = packetFile.SeekPacket(0);
        Assert(result == 0, 0, " could not reopen campaign save after mission results ");
        result = file.Open(packetFile, packetFile.GetPacketSize());
        Assert(result == 0, 0, " could not reopen campaign save packet after mission results ");
    }

    if (cooperativeCampaign)
    {
        const uint32_t localId = MultiPlayer()->SessionManager->MyPlayer()->Id;
        const std::vector<uint32_t> owners = MultiPlayer()->Match.TeamPlayerIds(true, localId);
        size_t forceIndex = 0;

        if (owners.empty())
        {
            return loadFailure("friendly-player-roster", READ_ERR);
        }

        const auto host = std::ranges::find(owners, MultiPlayer()->HostID);
        const uint32_t hostSlot = host != owners.end() ? static_cast<uint32_t>(host - owners.begin()) : 0;
        const auto savedOwnerSlots = [&](std::string_view countName, std::string_view blockPrefix, size_t listSize)
        {
            std::vector<uint32_t> saved(listSize, static_cast<uint32_t>(owners.size()));

            if (file.SeekBlock("CoopUnitOwners") != 0)
            {
                return saved;
            }

            const uint32_t count = file.Read<uint32_t>(countName).value_or(0);

            for (size_t index = 0; index < std::min(static_cast<size_t>(count), listSize); index++)
            {
                if (file.SeekBlock(std::format("{}{}", blockPrefix, index)) == 0)
                {
                    const uint32_t owner = file.Read<uint32_t>("PlayerSlot").value_or(hostSlot);
                    saved[index] = owner < owners.size() ? owner : hostSlot;
                }
            }

            return saved;
        };

        const std::vector<uint32_t> savedReserveMechOwners =
            savedOwnerSlots("NumReserveMechs", "ReserveMechOwner", MechList->Mechs.size());
        const std::vector<uint32_t> savedForceMechOwners =
            savedOwnerSlots("NumForceMechs", "ForceMechOwner", ForceMechList->Mechs.size());
        const std::vector<uint32_t> savedReserveVehicleOwners =
            savedOwnerSlots("NumReserveVehicles", "ReserveVehicleOwner", VehicleList->Vehicles.size());
        const std::vector<uint32_t> savedForceVehicleOwners =
            savedOwnerSlots("NumForceVehicles", "ForceVehicleOwner", ForceVehicleList->Vehicles.size());

        for (size_t index = 0; index < MechList->Mechs.size(); index++)
        {
            MCLogMech& mech = *MechList->Mechs[index];
            const uint32_t owner = MCCampaignOwnership::ResolveOwnerSlot(
                mech.CooperativeOwnerSlot, savedReserveMechOwners[index], std::nullopt, hostSlot, owners.size());
            mech.CooperativeOwnerSlot = owner;
            mech.CooperativeOwnerID = owners[owner];
        }

        for (size_t index = 0; index < VehicleList->Vehicles.size(); index++)
        {
            MCLogVehicle& vehicle = *VehicleList->Vehicles[index];
            const uint32_t owner = MCCampaignOwnership::ResolveOwnerSlot(
                vehicle.CooperativeOwnerSlot, savedReserveVehicleOwners[index], std::nullopt, hostSlot, owners.size());
            vehicle.CooperativeOwnerSlot = owner;
            vehicle.CooperativeOwnerID = owners[owner];
        }

        const auto localSlot = std::ranges::find(owners, localId);
        if (localSlot != owners.end())
        {
            AppName = MultiPlayer()->IsHost
                          ? "MechCommander Redux - Host"
                          : std::format("MechCommander Redux - Player {}", localSlot - owners.begin() + 1);
            WindowTitle = AppName + " -- Logistics";
            if (const std::shared_ptr<MCDisplay> display = MCInput::Display())
            {
                display->SetTitle(WindowTitle.c_str());
            }
        }

        const auto ownerForForceIndex = [&](size_t index)
        {
            uint32_t profileOwnerSlot = MCCampaignOwnership::UnassignedOwnerSlot;
            uint32_t compatibilityOwnerSlot = static_cast<uint32_t>(owners.size());

            if (index < ForceMechList->Mechs.size())
            {
                const MCLogMech& mech = *ForceMechList->Mechs[index];
                profileOwnerSlot = mech.CooperativeOwnerSlot;
                compatibilityOwnerSlot = savedForceMechOwners[index];
            }
            else if (index - ForceMechList->Mechs.size() < savedForceVehicleOwners.size())
            {
                const MCLogVehicle& vehicle = *ForceVehicleList->Vehicles[index - ForceMechList->Mechs.size()];
                profileOwnerSlot = vehicle.CooperativeOwnerSlot;
                compatibilityOwnerSlot = savedForceVehicleOwners[index - ForceMechList->Mechs.size()];
            }

            std::optional<uint32_t> explicitOwnerSlot;
            const auto assignment = std::ranges::find(GameConfiguration.CampaignUnitOwners, index,
                                                       &MPCampaignUnitOwner::UnitIndex);
            if (assignment != GameConfiguration.CampaignUnitOwners.end())
            {
                explicitOwnerSlot = assignment->OwnerIndex;
            }

            const uint32_t ownerIndex = MCCampaignOwnership::ResolveOwnerSlot(
                profileOwnerSlot, compatibilityOwnerSlot, explicitOwnerSlot, hostSlot, owners.size());

            const uint32_t ownerId = owners[ownerIndex];
            SDL_Log("MCLogistics: cooperative force entry %zu assigned to player %u", index, ownerId);
            return ownerId;
        };

        for (const std::shared_ptr<MCLogMech>& mech : ForceMechList->Mechs)
        {
            mech->CooperativeOwnerID = ownerForForceIndex(forceIndex++);
            const auto owner = std::ranges::find(owners, mech->CooperativeOwnerID);
            mech->CooperativeOwnerSlot = owner != owners.end() ? static_cast<uint32_t>(owner - owners.begin()) : hostSlot;
            mech->Deployed = false;
        }

        for (const std::shared_ptr<MCLogVehicle>& vehicle : ForceVehicleList->Vehicles)
        {
            vehicle->CooperativeOwnerID = ownerForForceIndex(forceIndex++);
            const auto owner = std::ranges::find(owners, vehicle->CooperativeOwnerID);
            vehicle->CooperativeOwnerSlot =
                owner != owners.end() ? static_cast<uint32_t>(owner - owners.begin()) : hostSlot;
            vehicle->Deployed = false;
        }

        // Host assigns legacy identities once; peers run the same deterministic migration locally. Existing
        // profile-sync commits and the campaign save transfer replace deployed identities with the host's values.
        EnsureCooperativeMechIds();
    }

    if (MultiPlayer() == nullptr || cooperativeCampaign)
    {
        // The purchase options of this point in the campaign, and an automatic save when a new mission starts.
        MCFitIniFile masterFile;
        result = masterFile.Open(GamePath(MissionPath, MissionName, ".fit"));
        Assert(result == 0, 0, " could not open master mission file ");
        result = masterFile.SeekBlock("OpInfo");
        Assert(result == 0, 0, " could not find operation information in master mission file");
        const auto operationNumber =
            ReadRequired<int32_t>(masterFile, std::format("Scenario{}Operation", LastLogisticsMissionState),
                                  " could not find operation number in master mission file ");
        const auto missionNumber =
            ReadRequired<int32_t>(masterFile, std::format("Scenario{}Mission", LastLogisticsMissionState),
                                  " could not find mission number in master mission file ");
        const std::string oldPurchaseFile = SetUpCampaignPurchasing(PurchaseFile, packetFile);

        if (LastLogisticsMissionState < CurrentMission && !loadForce)
        {
            SetUpOldPurchasing(oldPurchaseFile);
            // "Operation %d Mission %d" (a printf format from the string table).
            const std::string format = LoadGameString(CurPlanet == 0 ? 0x37a : 0x386, 199);
            if (!cooperativeCampaign)
            {
                SaveCampaign(MCFormatPrintf(format.c_str(), operationNumber, missionNumber));
            }
        }

        // Restore saved stock only for the same mission. A new mission restocks; legacy saves have no marker.
        if (cooperativeCampaign)
        {
            bool preserveVehicleStock = false;
            int32_t vehicleStockVersion = 1;
            MCFitIniFile savedShop;
            if (packetFile.SeekPacket(packetFile.GetNumPackets() - 1) == 0 &&
                savedShop.Open(packetFile, static_cast<uint32_t>(packetFile.GetPacketSize())) == 0 &&
                savedShop.SeekBlock("Header") == 0)
            {
                preserveVehicleStock = savedShop.Read<int32_t>("CoopVehicleStockMission").value_or(-1) == CurrentMission;
                vehicleStockVersion = savedShop.Read<int32_t>("CoopVehicleStockVersion").value_or(1);
                savedShop.Close();
            }
            ApplyCampaignVehicleShop(CampaignVehicleShopFile, preserveVehicleStock, vehicleStockVersion);
        }

        // Killed pilots leave the roster and can't be hired again.
        for (int32_t index = 0; index < WarriorList->GetWarriorCount();)
        {
            std::shared_ptr<MCLogWarrior> pilot;
            WarriorList->GetWarriorInfo(index, pilot);

            if (pilot == nullptr || pilot->WarriorStatus != MCLogWarrior::StatusKilled)
            {
                index++;
                continue;
            }

            const int32_t descIndex = pilot->DescIndex;

            // Original behaviour (OB-098): the pilot is removed by its id compared as a byte. Port fix: an id
            // the byte doesn't hold (256 or more) found no pilot, and the scan began again for ever; it moves on.
            if (WarriorList->RemoveWarrior(static_cast<uint8_t>(pilot->Id)) != 0)
            {
                index++;
                continue;
            }

            PurPilotList->SetPilotStatus(descIndex, 2);
            index = 0;
        }

        MCPurchaseScreen::CreatePurVehiclePane(false);
    }
    else
    {
        SetUpMPPurchasing(PurchaseFile);
        MCPurchaseScreen::CreatePurVehiclePane(false);
    }

    packetFile.Close();
    if (cooperativeCampaign)
    {
        // IDs are now host-authoritative because the campaign snapshot handshake completed before Logistics.
        // Normalize both the force and reserve ordering before rows are built or legacy force indexes are used. The
        // vehicles too: the host's lists come straight from the save (each vehicle added at the front, so the file's
        // order reversed), while a guest's are sorted as it applies the host's commits, and the two orders disagreed
        // after every mission (run T: the host's force list read Von Luckner first, the guests' Saracen first).
        ReorderMechs();
        ReorderVehicles();
    }
    MCLogInvScreen& screen = *RepairScreen;
    MCLogInvScreen::CreateMechInvBlock();
    screen.CreatePilotInvBlock();
    MCLogInvScreen::CreateCompInvBlock();
    MCLogInvScreen::CreateVhclInvBlock();
    screen.SetUpMechInv(true, true);
    screen.CreateVehiclePane();

    if (cooperativeCampaign && appliedMissionResults)
    {
        file.Close();
        packetFile.Close();

        if (const int32_t saveResult = SaveCampaign(saveName); saveResult != 0)
        {
            SDL_Log("MCLogistics: failed to save co-op campaign results to %.*s (error %d)",
                    static_cast<int>(saveName.size()), saveName.data(), saveResult);
            return loadFailure("save-campaign-results", saveResult);
        }

        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: co-op campaign results saved player={} save={} nextMission={} resourcePoints={} mechs={} vehicles={}",
            MultiPlayer()->IsHost ? "host" : "guest", saveName, CurrentMission, ResourcePoints,
            ForceMechList->Mechs.size(), ForceVehicleList->Vehicles.size()));
    }

    if (cooperativeCampaign)
    {
        const std::string_view role = MultiPlayer()->IsHost ? "host" : "guest";
        const auto logPilotRoster = [&](std::string_view rosterName, const MCLogWarriorList& pilots)
        {
            for (size_t index = 0; index < pilots.Warriors.size(); index++)
            {
                const std::shared_ptr<MCLogWarrior>& pilot = pilots.Warriors[index];
                if (pilot == nullptr)
                {
                    continue;
                }

                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: co-op pilot save-state player={} save={} mission={} roster={} index={} id={} "
                    "callsign={} gunnery={} gunneryPoints={:.2f} assigned={} deployed={}",
                    role, saveName, CurrentMission, rosterName, index, pilot->Id, pilot->Callsign,
                    static_cast<int32_t>(pilot->Skills[SkillGunnery]), pilot->SkillPoints[SkillGunnery],
                    pilot->Assigned, pilot->Deployed));
            }
        };
        logPilotRoster("assigned", *AssignedWarriorList);
        logPilotRoster("reserve", *WarriorList);

        for (size_t index = 0; index < ForceMechList->Mechs.size(); index++)
        {
            const MCLogMech& mech = *ForceMechList->Mechs[index];
            std::shared_ptr<MCLogWarrior> pilot;
            if (mech.PilotIndex >= 0 && mech.PilotIndex < AssignedWarriorList->GetWarriorCount())
            {
                AssignedWarriorList->GetWarriorInfo(mech.PilotIndex, pilot);
            }
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: co-op pilot-mech save-state player={} save={} mission={} list=force forceIndex={} "
                "mechId={} chassis={} variant={} ownerSlot={} pilotIndex={} callsign={} gunnery={} gunneryPoints={:.2f}",
                role, saveName, CurrentMission, index, mech.CooperativeMechID, mech.MechName, mech.NameVariant,
                mech.CooperativeOwnerSlot, mech.PilotIndex, pilot != nullptr ? pilot->Callsign : "<none>",
                pilot != nullptr ? static_cast<int32_t>(pilot->Skills[SkillGunnery]) : -1,
                pilot != nullptr ? pilot->SkillPoints[SkillGunnery] : 0.0f));
        }
    }

    return 0;
}

auto MCLogistics::GetCurrentMission() -> void
{
    // Port: the original allocated the FitIniFile and leaked it when the mission file would not open.
    MCFitIniFile file;
    const std::string& fileName =
        MultiPlayer() == nullptr ? Mission()->Scenarios[Mission()->CurrentScenario] : MpMissionName;

    if (file.Open(GamePath(MissionPath, fileName, ".fit")) != 0)
    {
        return;
    }

    int32_t result = file.SeekBlock("Campaign");
    Assert(result == 0, 0, " Could not find Campaign block in mission file ");
    MaxDeployTonnage =
        ReadRequired<int32_t>(file, "MaxTonnage", " Could not find MaxTonnage variable in mission file ");
    std::string briefingFile;

    if (MultiPlayer() == nullptr)
    {
        briefingFile =
            ReadRequiredText(file, "BriefingFile", 0x7f, " Could not find BriefingFile variable in mission file ");
    }
    else
    {
        // Normal multiplayer gives each player an equal share. A co-op campaign keeps the mission's authored squad
        // limit shared across the whole team; MpCalcTonnages counts every teammate's drop slots, so dividing this
        // limit would prevent heavier campaign units from being assigned to any player.
        if (!MultiPlayer()->CooperativeCampaign)
        {
            MaxDeployTonnage /= static_cast<int32_t>(MultiPlayer()->PlayersOnHomeTeam()->size());
        }
        else
        {
            const int32_t authoredTonnage = MaxDeployTonnage;
            MaxDeployTonnage = CooperativeCampaignDropWeight(fileName, authoredTonnage);

            if (MaxDeployTonnage != authoredTonnage)
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: co-op drop weight mission={} authored={} applied={}", fileName, authoredTonnage,
                    MaxDeployTonnage));
            }

            if (GameConfiguration.CampaignMaxTonnage >= 0)
            {
                // Test launch option -maxtonnage: a larger shared drop weight than the mission's authored one.
                MaxDeployTonnage = GameConfiguration.CampaignMaxTonnage;
            }
        }

        const std::string_view sideBriefing = MultiPlayer()->HomeTeam == 0 ? "ISBriefingFile" : "ClanBriefingFile";
        if (!ReadText(file, sideBriefing, 0x7f, briefingFile))
        {
            briefingFile = ReadRequiredText(file, "BriefingFile", 0x7f,
                                            " Could not find BriefingFile variable in mission file ");
        }
    }

    // Format the briefing text into a port the width of the mission pane (at least 0xbf high), then copy it into
    // the briefing screen's mission port with a 2-pixel margin.
    MCBriefingScreen& briefing = *BriefingScreen;
    const int32_t paneWidth = briefing.MissionPane->Width();
    // The texts below are read into the briefing path's buffer, as the original did: a missing one leaves the path.
    std::string text = GamePath(MissionPath, briefingFile);
    const int32_t height = std::max(GuiSystem().TextFormatter.ProcessFile(text, std::nullopt, paneWidth - 0x11), 0xbf);
    {
        MCLogPort textPort;
        textPort.Init(paneWidth - 0x11, height);
        VfxPaneWipe(textPort.Frame(), 0xff);
        GuiSystem().TextFormatter.ProcessFile(text, textPort, 0);
        briefing.MissionPort = std::make_shared<MCLogPort>();
        briefing.MissionPort->Init(0xb3, height + 10);
        VfxPaneWipe(briefing.MissionPort->Frame(), 0x10);
        VfxPaneCopy(textPort.Frame(), 0, 0, briefing.MissionPort->Frame(), 2, 2, -1);
    }

    Assert(ReadText(file, "MapFile", 0xff, text), 0, " Could not find MapFile variable in mission file ");
    MissionFileName = text;
    const auto numDropZones =
        ReadRequired<int32_t>(file, "NumDropZones", " Could not read NumDropZones variable in mission file ");
    const bool cooperativeCampaign = MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign;
    CooperativeCampaignSpawnPointCount = 0;

    if (MultiPlayer() == nullptr)
    {
        LocalDropSlot.fill(false);
    }

    Assert(numDropZones < 7, 0, "Too many drop zones");
    // Co-op: each of the first three zones' slot count, for the single-player slots (base game drop zones option).
    std::array<int32_t, NumLances> zoneSlotCounts{};

    // Port fix: a seventh or later zone wrote past the drop zone tables; it is left out.
    for (size_t zone = 0; zone < std::min(static_cast<size_t>(std::max(numDropZones, 0)), MaxDropZones); zone++)
    {
        file.SeekBlock(std::format("DropZone{}", zone));
        const auto numSlots =
            ReadRequired<int32_t>(file, "NumSlots", " Could not read NumSlots variable in mission file ");

        if (zone < NumLances)
        {
            zoneSlotCounts[zone] = numSlots;
        }

        // Single player: the zone's slots are the ones the player may fill (a zone is a lance of four; more than four
        // slots run on into the next lance's).
        // Port fix: the original wrote the marks of a fourth or later zone past localDropSlot, over the drop zone
        // positions already read; the port only marks the three lances.
        if (MultiPlayer() == nullptr && zone < NumLances)
        {
            for (size_t slot = zone * LanceSlots;
                 slot < zone * LanceSlots + static_cast<size_t>(std::max(numSlots, 0)) && slot < NumDropSlots; slot++)
            {
                LocalDropSlot[slot] = true;
            }
        }

        DropZonePositions[zone].X =
            ReadRequired<float>(file, "PositionX", " Could not read PositionX variable in mission file ");
        DropZonePositions[zone].Y =
            ReadRequired<float>(file, "PositionY", " Could not read PositionY variable in mission file ");

        for (size_t slot = 0; slot < LanceSlots; slot++)
        {
            if (MultiPlayer() == nullptr && (zone >= NumLances || !LocalDropSlot[zone * LanceSlots + slot]))
            {
                break;
            }

            DeploySlotInfo& info = DeploySlotPlacements[zone][slot];
            info.OffsetX = ReadRequired<float>(file, std::format("OffsetX{}", slot),
                                               " Could not read OffsetX block in mission file ");
            info.OffsetY = ReadRequired<float>(file, std::format("OffsetY{}", slot),
                                               " Could not read OffsetY block in mission file ");
            info.Rotation = ReadRequired<float>(file, std::format("Rotation{}", slot),
                                                " Could not read Rotation block in mission file ");

            if (cooperativeCampaign && zone < NumLances && slot < static_cast<size_t>(std::max(numSlots, 0)) &&
                CooperativeCampaignSpawnPointCount < CooperativeCampaignSpawnPoints.size())
            {
                const CooperativeCampaignSpawnPoint spawn{DropZonePositions[zone].X + info.OffsetX,
                                                          DropZonePositions[zone].Y + info.OffsetY, info.Rotation};
                CooperativeCampaignSpawnPoints[CooperativeCampaignSpawnPointCount] = spawn;
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: source spawn {} zone {} slot {} = ({:.1f},{:.1f}) facing {:.1f}", fileName,
                    zone, slot, spawn.X, spawn.Y, spawn.Rotation));
                CooperativeCampaignSpawnPointCount++;
            }
        }
    }

    if (cooperativeCampaign)
    {
        // One zone per lance: the mission's own where it has one, the missing ones beside the host (the same data on
        // every client, so the briefing markers and the tactical placement agree).
        std::array<MCCoopDeployment::Zone, NumLances> authored{};
        const size_t authoredCount = std::min(static_cast<size_t>(std::max(numDropZones, 0)), NumLances);
        for (size_t zone = 0; zone < authoredCount; ++zone)
        {
            authored[zone].X = DropZonePositions[zone].X;
            authored[zone].Y = DropZonePositions[zone].Y;
            for (size_t slot = 0; slot < LanceSlots; ++slot)
            {
                authored[zone].Slots[slot] = {DeploySlotPlacements[zone][slot].OffsetX,
                                              DeploySlotPlacements[zone][slot].OffsetY,
                                              DeploySlotPlacements[zone][slot].Rotation};
            }
        }

        // With the host's "base game drop zones" option: the mission's zones only, and only its single-player slots,
        // which any player may fill.
        CooperativeBaseDropSlots =
            MCCoopDeployment::BaseGameDropSlots(std::span<const int32_t>(zoneSlotCounts.data(), authoredCount));
        const bool baseDropZones = MultiPlayer()->BaseDropZones();
        const std::span<const MCCoopDeployment::Zone> authoredZones(authored.data(), authoredCount);
        const MCCoopDeployment::ResolvedZones resolved =
            baseDropZones ? MCCoopDeployment::ResolveBaseLanceZones(authoredZones, fileName)
                          : MCCoopDeployment::ResolveLanceZones(authoredZones, fileName);
        for (size_t lance = 0; lance < NumLances; ++lance)
        {
            const MCCoopDeployment::Zone& zone = resolved.Zones[lance];
            DropZonePositions[lance] = {zone.X, zone.Y};
            for (size_t slot = 0; slot < LanceSlots; ++slot)
            {
                DeploySlotPlacements[lance][slot] = {zone.Slots[slot].X, zone.Slots[slot].Y, zone.Slots[slot].Rotation};
            }
            CooperativeLanceFallback[lance] = resolved.Sources[lance] == MCCoopDeployment::ZoneSource::Fallback;
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: co-op deployment lance {} zone ({:.1f},{:.1f}) source={} mission={} authoredZones={}", lance,
                static_cast<double>(zone.X), static_cast<double>(zone.Y),
                !CooperativeLanceFallback[lance] ? "mission" : baseDropZones ? "none" : "fallback", fileName,
                authoredCount));
        }

        if (baseDropZones)
        {
            LocalDropSlot = CooperativeBaseDropSlots;
            std::string slots;
            for (size_t slot = 0; slot < NumDropSlots; ++slot)
            {
                slots += CooperativeBaseDropSlots[slot] ? '1' : '.';
                slots += slot % LanceSlots == LanceSlots - 1 && slot + 1 < NumDropSlots ? " " : "";
            }
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: co-op base game drop zones mission={} zones={} slots={} (any player, first come)",
                fileName, authoredCount, slots));
        }
    }

    file.Close();
    BriefingScreen->DrawBackground();
}
