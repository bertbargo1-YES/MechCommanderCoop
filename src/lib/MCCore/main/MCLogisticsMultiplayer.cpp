#include "stdafx.h"
#include "main/MCLogistics.h"
#include "ai/MCMoveGeometry.h"
#include "gui/MCGuiSystem.h"
#include "lib/MCFatal.h"
#include "lib/MCFile.h"
#include "lib/MCFitIniFile.h"
#include "lib/MCPacketFile.h"
#include "linkup/MCFidpMessage.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCBriefingBox.h"
#include "logistics/MCBriefingScreen.h"
#include "logistics/MCMainMenu.h"
#include "logistics/MCLogChatWindow.h"
#include "logistics/MCLogInvScreen.h"
#include "logistics/MCPilotInventoryBlock.h"
#include "logistics/MCLogMenus.h"
#include "logistics/MCLogRows.h"
#include "logistics/MCMechBriefBlock.h"
#include "logistics/MCCompInventoryBlock.h"
#include "logistics/MCMechInventoryBlock.h"
#include "logistics/MCMechPurchaseBlock.h"
#include "logistics/MCMechRepairBlock.h"
#include "logistics/MCMissionLogisticsBridge.h"
#include "logistics/MCCompPurchaseBlock.h"
#include "logistics/MCPilotPurchaseBlock.h"
#include "logistics/MCPurchaseDlg.h"
#include "logistics/MCPurMechList.h"
#include "logistics/MCPurPilotList.h"
#include "logistics/MCPurVehicleList.h"
#include "logistics/MCPurchaseScreen.h"
#include "logistics/MCRepairScreen.h"
#include "logistics/MCReusableDialog.h"
#include "logistics/MCSessionScreen.h"
#include "logistics/MCTicker.h"
#include "logistics/MCUnitLimits.h"
#include "logistics/MCVehicleInventoryBlock.h"
#include "logistics/MCVehicleRepairBlock.h"
#include "logistics/MCVehiclePurchaseBlock.h"
#include "gui/MCGuiOwned.h"
#include "main/MCMPPlayerLights.h"
#include "main/MCForceMessages.h"
#include "main/MCGamePaths.h"
#include "main/MCCoopDiagnostics.h"
#include "main/MCInventoryList.h"
#include "main/MCLogisticsShared.h"
#include "main/MCSystemConfig.h"
#include "main/MCGameStrings.h"
#include "platform/MCFileSystem.h"
#include "mission/MCMission.h"
#include "mission/MCScenario.h"
#include "mission/MCScenarioPart.h"
#include "network/MCMPGameConfiguration.h"
#include "network/MCMultiPlayer.h"
#include "network/MCMultiPlayerHandlers.h"
#include "object/MCMasterComponent.h"
#include "sound/MCSoundSystem.h"

#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>

uint32_t CooperativeDiagnosticMission()
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    return multiplayer != nullptr && multiplayer->CooperativeCampaign ? multiplayer->ActiveCampaignMissionInstance : 0;
}

void LogCooperativeCampaignDiagnostic(std::string_view message)
{
    SDL_Log("%.*s", static_cast<int>(message.size()), message.data());

    // Port fix (code review): the file stays open between lines. It used to be opened, appended to
    // and closed for every line: about 180 microseconds a line on a fast PC, with up to 370 lines in one second of a
    // fight (session of 2026-11-30) and more on a slow disk or under a virus scanner that checks every close. Each line
    // is still handed to the system at once, so a crash loses none. The file is opened again when the user folder
    // changes. Never destroyed: a line may be written while the program's statics are going away.
    struct DiagnosticFile
    {
        std::mutex Lock;
        std::filesystem::path Root;
        std::ofstream File;
        bool Opened = false;
    };
    static DiagnosticFile* const diagnostic = new DiagnosticFile();
    const std::lock_guard guard(diagnostic->Lock);

    if (const std::filesystem::path& root = MCFileSystem::UserRoot(); !diagnostic->Opened || root != diagnostic->Root)
    {
        if (diagnostic->File.is_open())
        {
            diagnostic->File.close();
        }

        diagnostic->File.clear();
        diagnostic->File.open(root / "coop-deployment.log", std::ios::app);
        diagnostic->Root = root;
        diagnostic->Opened = true;
    }

    if (diagnostic->File)
    {
        diagnostic->File << message << '\n';
        diagnostic->File.flush();
    }
}

namespace
{
    /// <summary>Resolves a campaign mech's local pilot index to a stable callsign for cross-peer diagnostics.</summary>
    std::string CampaignPilotCallsign(const MCLogistics& logistics, int32_t pilotIndex)
    {
        if (pilotIndex < 0)
        {
            return "<none>";
        }

        std::shared_ptr<MCLogWarrior> warrior;
        if (logistics.AssignedWarriorList != nullptr &&
            logistics.AssignedWarriorList->GetWarriorInfo(pilotIndex, warrior) == 0 && warrior != nullptr)
        {
            return warrior->Callsign;
        }

        return std::format("<unresolved:{}>", pilotIndex);
    }

    /// <summary>Describes the local campaign unit resolved from the transmitted force-list index.</summary>
    std::string CampaignUnitIdentity(const MCLogistics& logistics, size_t unitIndex)
    {
        if (unitIndex < logistics.ForceMechList->Mechs.size())
        {
            const MCLogMech& mech = *logistics.ForceMechList->Mechs[unitIndex];
            return std::format(
                "stableId={} forceIndex={} type=mech profile={} chassis={} variant={} nameIndex={} ownerId={} "
                "ownerSlot={} commander={} pilotIndex={} pilot={}",
                mech.CooperativeMechID, unitIndex, mech.FileName, mech.Chassis, mech.NameVariant, mech.NameIndex,
                mech.CooperativeOwnerID,
                mech.CooperativeOwnerSlot, mech.CommanderID, mech.PilotIndex,
                CampaignPilotCallsign(logistics, mech.PilotIndex));
        }

        const size_t vehicleIndex = unitIndex - logistics.ForceMechList->Mechs.size();
        if (vehicleIndex < logistics.ForceVehicleList->Vehicles.size())
        {
            const MCLogVehicle& vehicle = *logistics.ForceVehicleList->Vehicles[vehicleIndex];
            return std::format(
                "stableId=none forceIndex={} type=vehicle profile={} chassis={} variant=0 nameIndex={} ownerId={} "
                "ownerSlot={} commander={} pilot=none",
                unitIndex, vehicle.FileName, vehicle.Chassis, vehicle.NameIndex, vehicle.CooperativeOwnerID,
                vehicle.CooperativeOwnerSlot, vehicle.CommanderID);
        }

        return std::format("stableId=none forceIndex={} resolution=out-of-range", unitIndex);
    }

    /// <summary>
    /// The profiles the host last confirmed for this guest's units (cleared with the session). The ready-up sync sends
    /// only the units whose profile differs, see <see cref="MCCoopProfileSync"/>.
    /// </summary>
    MCCoopProfileSync::ConfirmedProfiles& ConfirmedUnitProfiles()
    {
        static MCCoopProfileSync::ConfirmedProfiles profiles;
        return profiles;
    }

    /// <summary>This guest's refit requests the host has not answered yet (see MCCoopProfileSync::PendingRequests).</summary>
    MCCoopProfileSync::PendingRequests& PendingUnitRequests()
    {
        static MCCoopProfileSync::PendingRequests pending;
        return pending;
    }

    /// <summary>
    /// A company unit's permanent ID as the 16-bit unit reference of the profile, deploy and ownership messages, or 0
    /// when it has none (or one that does not fit). The messages used to carry the unit's position in the force list,
    /// which only meant the same unit on two peers while their lists were in the same order; the ID is the same
    /// whatever the order.
    /// </summary>
    uint16_t UnitWireID(const MCLogPart& part)
    {
        return part.CooperativeMechID != 0 && part.CooperativeMechID <= std::numeric_limits<uint16_t>::max()
                   ? static_cast<uint16_t>(part.CooperativeMechID)
                   : static_cast<uint16_t>(0);
    }

    /// <summary>
    /// The position the force holds the unit with permanent ID <paramref name="id"/> at (mechs first, then vehicles),
    /// or -1 when this peer has no such unit in its force.
    /// </summary>
    int32_t UnitPositionByID(const MCLogistics& logistics, uint32_t id)
    {
        if (id == 0)
        {
            return -1;
        }

        const std::vector<std::shared_ptr<MCLogMech>>& mechs = logistics.ForceMechList->Mechs;
        for (size_t index = 0; index < mechs.size(); ++index)
        {
            if (mechs[index] != nullptr && mechs[index]->CooperativeMechID == id)
            {
                return static_cast<int32_t>(index);
            }
        }

        const std::vector<std::shared_ptr<MCLogVehicle>>& vehicles = logistics.ForceVehicleList->Vehicles;
        for (size_t index = 0; index < vehicles.size(); ++index)
        {
            if (vehicles[index] != nullptr && vehicles[index]->CooperativeMechID == id)
            {
                return static_cast<int32_t>(mechs.size() + index);
            }
        }

        return -1;
    }

    /// <summary>Invalidates readiness only for the teammate whose campaign state changed.</summary>
    void InvalidateCooperativePlayerReadiness(MCMultiPlayer& multiplayer, uint32_t playerID)
    {
        const std::shared_ptr<MCFidpPlayer> player = multiplayer.SessionManager->GetPlayer(playerID);
        if (player == nullptr || !player->HasPlayerNumber || player->PlayerNumber < 0 ||
            static_cast<size_t>(player->PlayerNumber) >= multiplayer.PlayerCheckedIn.size())
        {
            // If a sender cannot be mapped safely, force a fresh ready cycle rather than keeping stale approvals.
            multiplayer.PlayerCheckedIn.fill(0);
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: reset all readiness because changed player {} has no valid player number", playerID));
            return;
        }

        multiplayer.PlayerCheckedIn[static_cast<size_t>(player->PlayerNumber)] = 0;
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: invalidated ready state for changed player {} in slot {}", playerID, player->PlayerNumber));
    }

    /// <summary>
    /// The host changed the shared deployment itself. Every guest clears all ready flags when it receives that change
    /// (HandleDeployForceMessage, HandleRemoveForceMessage), so the host clears its own, authoritative ones too;
    /// otherwise a guest who was ready looks unready to itself while the host still counts it ready.
    /// </summary>
    void ClearReadyAfterHostDeploymentChange()
    {
        const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        if (multiplayer != nullptr && multiplayer->CooperativeCampaign && multiplayer->IsHost)
        {
            multiplayer->PlayerCheckedIn.fill(0);
        }
    }

    /// <summary>Writes campaign deployment diagnostics to the player's writable profile for post-run inspection.</summary>
    void LogCampaignDeploy(const char* format, ...)
    {
        std::array<char, 1024> message{};
        va_list arguments;
        va_start(arguments, format);
        std::vsnprintf(message.data(), message.size(), format, arguments);
        va_end(arguments);

        LogCooperativeCampaignDiagnostic(message.data());
    }

    /// <summary>
    /// Reads a <c>net*.rsp</c> list from <c>ProfilePath</c>: one name per line (at most 0x28 characters), the line read
    /// when the end of the file is found left out.
    /// </summary>
    std::vector<std::string> ReadNameList(std::string_view name, std::string_view missingError)
    {
        MCFile file;
        const int32_t result = file.Open(GamePath(ProfilePath, name, ".rsp"));
        Assert(result == 0, static_cast<uint32_t>(result), missingError);
        std::vector<std::string> names;

        while (true)
        {
            std::array<char, 0x29> line{};
            file.ReadLine(line, 0x28);

            if (file.Eof())
            {
                break;
            }

            names.emplace_back(line.data());
        }

        file.Close();
        return names;
    }

    /// <summary>Item <paramref name="index"/> of a net name list (<c>netmechs.rsp</c>, ...), or empty past the end.</summary>
    std::string_view NetListItem(const std::vector<std::string>& list, size_t index)
    {
        return index < list.size() ? std::string_view(list[index]) : std::string_view();
    }

    /// <summary>The group of a deploy message's side.</summary>
    uint32_t SideGroupID(const MCDeployForce& force)
    {
        return force.ClanSide ? MultiPlayer()->ClanGroupID : MultiPlayer()->InnerSphereGroupID;
    }

    /// <summary>The master id of every component copy of <paramref name="inventory"/>, as a deploy message lists them.</summary>
    std::vector<uint8_t> DeployItems(const MCInventoryList& inventory)
    {
        std::vector<uint8_t> items;

        for (const std::shared_ptr<MCLogInventoryItem>& item : inventory.Items)
        {
            items.insert(items.end(), item->Stats.size(), item->MasterID);
        }

        return items;
    }

    /// <summary>Replaces the inventory of a part made from a deploy message with the message's components.</summary>
    void ReadDeployItems(MCLogPart& part, const MCDeployForce& force)
    {
        part.Inventory = std::make_unique<MCInventoryList>();

        for (size_t index = 0; index < force.Items.size(); index++)
        {
            // Issue #25: a component the master list doesn't have is left out (the message comes from another machine).
            if (force.Items[index] >= NumMasterComponents())
            {
                continue;
            }

            part.Inventory->AddItem(force.Items[index],
                                    part.Inventory->CreateStat(static_cast<uint8_t>(index), 0, 0, 1, 0xff), false);
        }
    }

    /// <summary>Sends a message's bytes to every player.</summary>
    void SendToAll(std::vector<uint8_t>& bytes)
    {
        MultiPlayer()->SessionManager->SendMessageToGroup(0, bytes);
    }

    /// <summary>
    /// The text an old-iostream <c>ofstream</c> would have written: strings as they are, integers in decimal,
    /// doubles as <c>%.6g</c> (the default precision), and every line end as CR LF (text mode). The original wrote
    /// the multiplayer start file and nomechlist.log this way; the port collects the text and writes it through
    /// <see cref="MCFile"/>.
    /// </summary>
    class MCTextStream
    {
    public:
        MCTextStream& operator<<(std::string_view text)
        {
            _Text += text;
            return *this;
        }

        MCTextStream& operator<<(char character)
        {
            _Text += character;
            return *this;
        }

        MCTextStream& operator<<(int value)
        {
            _Text += std::to_string(value);
            return *this;
        }

        MCTextStream& operator<<(unsigned long value)
        {
            _Text += std::to_string(value);
            return *this;
        }

        MCTextStream& operator<<(double value)
        {
            _Text += std::format("{:.6g}", value);
            return *this;
        }

        /// <summary>Writes the text to <paramref name="fileName"/>, silently doing nothing when it can't be created.</summary>
        void WriteFile(std::string_view fileName) const
        {
            std::string text;
            text.reserve(_Text.size() + _Text.size() / 16);

            for (const char character : _Text)
            {
                if (character == '\n')
                {
                    text += '\r';
                }

                text += character;
            }

            MCFile file;

            if (file.Create(fileName) != 0)
            {
                return;
            }

            file.Write(std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
            file.Close();
        }

    private:
        std::string _Text;
    };
}

auto MCLogistics::InitializeMultiplayer() -> void
{
    Assert(MultiPlayer() != nullptr, 0, "initializeMultiplayer failed: no MultiPlayer() object.");

    if (MultiplayerInitialized)
    {
        return;
    }

    std::ranges::fill(MultiPlayer()->PlayerSessionCheckIn, 0);
    ConfirmedUnitProfiles().Clear();
    PendingUnitRequests().Clear();
    MultiPlayer()->InLogistics = true;
    const uint32_t localId = MultiPlayer()->SessionManager->MyPlayer()->Id;
    const std::vector<uint32_t> teammates = MultiPlayer()->Match.TeamPlayerIds(true, localId);
    const auto numTeammates = static_cast<int32_t>(teammates.size());
    const std::vector<uint32_t> opponents = MultiPlayer()->Match.TeamPlayerIds(false, localId);
    const auto numOpponents = static_cast<int32_t>(opponents.size());

    // Port fix: a side of more than three players ran past the side's lists; the extra players get none.
    for (size_t side = 0; side < 2; ++side)
    {
        const std::vector<uint32_t>& ids = side == 0 ? teammates : opponents;
        const auto count = static_cast<size_t>(std::max(side == 0 ? numTeammates : numOpponents, 0));

        for (size_t player = 0; player < std::min(count, SidePlayers); ++player)
        {
            MpMechLists[side][player] = std::make_unique<MCLogMechList>();
            MpMechLists[side][player]->PlayerID = ids[player];
            MpVehicleLists[side][player] = std::make_unique<MCLogVehicleList>();
            MpVehicleLists[side][player]->PlayerID = ids[player];
        }
    }

    NetMechNames = ReadNameList("netmechs", "File <netmechs.rsp> not found");
    NetWarriorNames = ReadNameList("netwars", "File <netwars.rsp> not found");
    NetVehicleNames = ReadNameList("netvhcls", "File <netvehicles.rsp> not found");
    int32_t localIndex = -1;

    for (int32_t i = 0; i < numTeammates; ++i)
    {
        if (teammates[static_cast<size_t>(i)] == MultiPlayer()->SessionManager->MyPlayer()->Id)
        {
            localIndex = i;
            break;
        }
    }

    Assert(localIndex != -1, 0, "Local player not in teammate list.");

    if (MultiPlayer()->CooperativeCampaign)
    {
        localIndex = MCCoopDeployment::LanceForPlayer(teammates, MultiPlayer()->HostID, localId);
    }
    SetupSlotsForMultiplayer(localIndex, numTeammates);
    MpMissionName.clear();
    MpWarriorList = std::make_unique<MCLogWarriorList>();
    MultiPlayer()->ChatCallback = LogisticsChatCallback;

    for (size_t lance = 0; lance < NumLances; ++lance)
    {
        for (size_t slot = 0; slot < LanceSlots; ++slot)
        {
            DropSlots[lance][slot] = {static_cast<int32_t>(lance), static_cast<int32_t>(slot), {}};
            OpponentDropSlots[lance][slot] = {static_cast<int32_t>(lance), static_cast<int32_t>(slot), {}};
        }
    }

    const MPMatchState& match = MultiPlayer()->Match;
    const int8_t techBase = MultiPlayer()->HomeTeam == 0 ? match.Team1TechBase : match.Team2TechBase;
    PurchaseFile = techBase == 1 ? "ispur" : "clanpur";
    MultiplayerInitialized = true;
}

auto MCLogistics::SetUpPlayerLights(std::span<const uint32_t> sortedIds) -> void
{
    if (PlayerLights.get() == nullptr)
    {
        PlayerLights = MCMakeGui<MCMPPlayerLights>();
        PlayerLights->Init();
    }

    PlayerLights->SetNumPlayers(static_cast<int32_t>(sortedIds.size()));

    for (size_t index = 0; index < sortedIds.size(); ++index)
    {
        PlayerLights->SetPlayerID(static_cast<int32_t>(index), sortedIds[index]);
        // On a team (the session screen's lights read 1 once a name is dropped on one).
        PlayerLights->SetPlayerStatus(sortedIds[index], 1);
    }
}

auto MCLogistics::SetupSlotsForMultiplayer(int32_t playerIndex, int32_t numPlayers) -> void
{
    if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
    {
        // The host's "base game drop zones": the mission's single-player slots, open to every player (read with the
        // mission's zones by GetCurrentMission, which sets them again).
        if (MultiPlayer()->BaseDropZones())
        {
            LocalDropSlot = CooperativeBaseDropSlots;
            return;
        }

        LocalDropSlot.fill(false);
        for (size_t slot = 0; slot < NumDropSlots; ++slot)
        {
            LocalDropSlot[slot] =
                MCCoopDeployment::OwnsSlot(playerIndex, numPlayers, static_cast<int32_t>(slot / LanceSlots),
                                           static_cast<int32_t>(slot % LanceSlots));
        }
        return;
    }
    const int32_t slotsEach = static_cast<int32_t>(NumDropSlots) / numPlayers;
    const int32_t first = slotsEach * playerIndex;
    LocalDropSlot.fill(false);

    for (int32_t slot = first; slot < first + slotsEach; ++slot)
    {
        LocalDropSlot[static_cast<size_t>(slot)] = true;
    }
}

auto MCLogistics::DestroyMultiplayer() -> void
{
    if (!MultiplayerInitialized)
    {
        return;
    }

    MpMissionName.clear();
    ConfirmedUnitProfiles().Clear();
    PendingUnitRequests().Clear();

    if (MultiPlayer() != nullptr)
    {
        MultiPlayer()->ChatCallback = HandleAppChat;
    }

    NetMechNames.clear();
    NetWarriorNames.clear();
    NetVehicleNames.clear();

    // OB-095 (fixed): the original freed the third teammate's lists only when the next session's overwrote them.
    for (size_t player = 0; player < SidePlayers; ++player)
    {
        MpMechLists[0][player].reset();
        MpVehicleLists[0][player].reset();
        MpMechLists[1][player].reset();
        MpVehicleLists[1][player].reset();
    }

    MpWarriorList.reset();
    MultiplayerInitialized = false;
}

auto MCLogistics::HandleDeployForceMessage(uint32_t playerID, std::span<const uint8_t> message) -> void
{
    const std::optional<MCDeployForce> unpacked = UnpackDeployForce(message);
    const std::shared_ptr<MCFidpPlayer> sender = MultiPlayer()->SessionManager->GetPlayer(playerID);

    // Issue #25: the message comes from another machine, so everything it indexes is checked first (a lance past the
    // drop slots, a unit or pilot no list names, a sender already gone, or a list for it not made yet).
    const auto valid = [&]
    {
        if (!unpacked.has_value() || sender == nullptr || unpacked->Lance >= NumLances || unpacked->Slot >= LanceSlots)
        {
            return false;
        }

        const MCDeployForce& force = *unpacked;

        if (MultiPlayer()->CooperativeCampaign && !force.CampaignUnit)
        {
            return false;
        }

        if (force.CampaignUnit)
        {
            // The unit is named by its permanent ID (see UnitWireID); this peer must have it in its force.
            return MultiPlayer()->CooperativeCampaign && UnitPositionByID(*this, force.CampaignUnitIndex) >= 0;
        }

        if (force.IsMech)
        {
            return static_cast<size_t>(force.NameIndex) * 3 + force.NameVariant < NetMechNames.size() &&
                   force.PilotNameIndex < NetWarriorNames.size();
        }

        return force.NameIndex < NetVehicleNames.size();
    };

    if (!valid())
    {
        if (!unpacked.has_value())
        {
            LogCampaignDeploy("MCLogistics: dropped malformed deploy from player %u (%zu bytes)", playerID,
                              message.size());
        }
        else if (sender == nullptr)
        {
            LogCampaignDeploy("MCLogistics: dropped deploy from unknown player %u for slot %u:%u", playerID,
                              unpacked->Lance, unpacked->Slot);
        }
        else if (unpacked->Lance >= NumLances || unpacked->Slot >= LanceSlots)
        {
            LogCampaignDeploy("MCLogistics: dropped deploy from player %u with invalid slot %u:%u", playerID,
                              unpacked->Lance, unpacked->Slot);
        }
        else if (unpacked->CampaignUnit && !MultiPlayer()->CooperativeCampaign)
        {
            LogCampaignDeploy("MCLogistics: dropped campaign unit deploy %u from player %u outside co-op campaign",
                              unpacked->CampaignUnitIndex, playerID);
        }
        else if (unpacked->CampaignUnit)
        {
            LogCampaignDeploy("MCLogistics: dropped campaign deploy index %u from player %u (mechs=%zu vehicles=%zu)",
                              unpacked->CampaignUnitIndex, playerID, ForceMechList->Mechs.size(),
                              ForceVehicleList->Vehicles.size());
        }
        else if (MultiPlayer()->CooperativeCampaign)
        {
            LogCampaignDeploy("MCLogistics: rejected legacy catalog deployment from player %u during campaign co-op",
                              playerID);
        }
        else if (unpacked->IsMech)
        {
            LogCampaignDeploy("MCLogistics: dropped mech deploy from player %u (mech=%u variant=%u pilot=%u; lists=%zu/%zu)",
                              playerID, unpacked->NameIndex, unpacked->NameVariant, unpacked->PilotNameIndex,
                              NetMechNames.size(), NetWarriorNames.size());
        }
        else
        {
            LogCampaignDeploy("MCLogistics: dropped vehicle deploy from player %u (vehicle=%u; list=%zu)", playerID,
                              unpacked->NameIndex, NetVehicleNames.size());
        }
        return;
    }

    // A campaign unit arrives as its permanent ID; from here on the force position it resolves to on this peer stands
    // in its CampaignUnitIndex (the code below, and its log lines, index the force lists with it).
    MCDeployForce force = *unpacked;
    const uint16_t wireUnitId = force.CampaignUnitIndex;

    if (force.CampaignUnit)
    {
        force.CampaignUnitIndex = static_cast<uint16_t>(UnitPositionByID(*this, wireUnitId));
        LogCampaignDeploy("MCLogistics: received campaign deploy unitId=%u player=%u slot=%u:%u resolved=%s",
                          wireUnitId, playerID, force.Lance, force.Slot,
                          CampaignUnitIdentity(*this, force.CampaignUnitIndex).c_str());
    }

    if (!MultiplayerInitialized)
    {
        InitializeMultiplayer();
    }

    Assert(playerID != MultiPlayer()->SessionManager->MyPlayer()->Id, 0, "Got a deploy message from ourselves!");
    // The sender is a teammate when the message's side is ours.
    const uint32_t homeGroup = MultiPlayer()->HomeTeamGroupID;
    const bool teammate = homeGroup == SideGroupID(force);
    Assert(homeGroup == MultiPlayer()->InnerSphereGroupID || homeGroup == MultiPlayer()->ClanGroupID, 0,
           "Local player is not on a team!");
    const size_t slotIndex = static_cast<size_t>(force.Lance) * LanceSlots + force.Slot;
    MCBriefingScreen& briefing = *BriefingScreen;
    std::shared_ptr<MCLogPart> part;
    const int32_t commander = sender->PlayerNumber;
    MCOptionalRef<MCLogMechList> mechList = std::nullopt;
    MCOptionalRef<MCLogVehicleList> vehicleList = std::nullopt;

    if (!force.CampaignUnit)
    {
        mechList = FindMPMechList(playerID, teammate);
        vehicleList = FindMPVehicleList(playerID, teammate);
    }
    MCDropSlot& dropSlot = teammate ? DropSlots[force.Lance][force.Slot] : OpponentDropSlots[force.Lance][force.Slot];

    // Co-op with the host's "base game drop zones": every player may fill any of the mission's slots, so two can claim
    // one slot before either hears of the other. Every machine settles such a race the same way: the lower commander's
    // claim stands (MCCoopDeployment::BaseSlotClaimWins), here over another player's unit in the slot or this machine's
    // own (which then goes back to the reserve).
    const bool baseDropZones = MultiPlayer()->BaseDropZones() && teammate && force.CampaignUnit;

    if (baseDropZones)
    {
        const DeploySlot& mine = DeploySlots[force.Lance][force.Slot];

        if ((mine.Unit >= 0 || mine.Vehicle >= 0) &&
            !YieldLocalSlotToClaim(force.Lance, force.Slot, commander, sender->Name))
        {
            LogCampaignDeploy("MCLogistics: rejected campaign deploy transmittedRef=%u player=%u reason=slot-held-here "
                              "slot=%u:%u commander=%d ownCommander=%d", force.CampaignUnitIndex, playerID, force.Lance,
                              force.Slot, commander, MultiPlayer()->CheckInId);
            return;
        }
    }

    // Issue #25: a slot holding another player's unit is not taken over, and a player without lists has nowhere to put
    // the unit.
    if (const std::shared_ptr<MCLogPart> held = dropSlot.Part.lock();
        held != nullptr && held->CommanderID != commander &&
        !(baseDropZones && MCCoopDeployment::BaseSlotClaimWins(commander, held->CommanderID)))
    {
        if (force.CampaignUnit)
        {
            LogCampaignDeploy("MCLogistics: rejected campaign deploy transmittedRef=%u player=%u reason=slot-owned "
                              "slot=%u:%u heldCommander=%d resolved=%s",
                              force.CampaignUnitIndex, playerID, force.Lance, force.Slot, held->CommanderID,
                              CampaignUnitIdentity(*this, force.CampaignUnitIndex).c_str());
        }
        else
        {
            LogCampaignDeploy(
                "MCLogistics: rejected deploy from player %u (commander %d): slot %u:%u belongs to commander %d",
                playerID, commander, force.Lance, force.Slot, held->CommanderID);
        }
        return;
    }

    if (!force.CampaignUnit && !(force.IsMech ? mechList.has_value() : vehicleList.has_value()))
    {
        LogCampaignDeploy("MCLogistics: dropped deploy from player %u: no inventory list for requested unit type",
                          playerID);
        return;
    }

    if (force.CampaignUnit)
    {
        const std::vector<uint32_t> teammates = MultiPlayer()->Match.TeamPlayerIds(true, MultiPlayer()->HostID);
        const int32_t ownerIndex = MCCoopDeployment::LanceForPlayer(teammates, MultiPlayer()->HostID, playerID);
        if (!MCCoopDeployment::MayDeployInSlot(MultiPlayer()->BaseDropZones(), CooperativeBaseDropSlots, ownerIndex,
                                               static_cast<int32_t>(teammates.size()), force.Lance, force.Slot))
        {
            LogCampaignDeploy("MCLogistics: rejected campaign deploy player=%u reason=wrong-slot slot=%u:%u", playerID,
                              force.Lance, force.Slot);
            return;
        }
        const size_t mechCount = ForceMechList->Mechs.size();

        if (force.CampaignUnitIndex < mechCount)
        {
            const std::shared_ptr<MCLogMech>& mech = ForceMechList->Mechs[force.CampaignUnitIndex];

            if (mech->CooperativeOwnerID != playerID)
            {
                LogCampaignDeploy("MCLogistics: rejected campaign deploy transmittedRef=%u player=%u "
                                  "reason=owner-mismatch slot=%u:%u resolved=%s", force.CampaignUnitIndex,
                                  playerID, force.Lance, force.Slot,
                                  CampaignUnitIdentity(*this, force.CampaignUnitIndex).c_str());
                return;
            }

            if (mech->Deployed && mech != dropSlot.Part.lock())
            {
                LogCampaignDeploy("MCLogistics: rejected campaign deploy transmittedRef=%u player=%u "
                                  "reason=already-deployed slot=%u:%u resolved=%s", force.CampaignUnitIndex,
                                  playerID, force.Lance, force.Slot,
                                  CampaignUnitIdentity(*this, force.CampaignUnitIndex).c_str());
                return;
            }

            mech->Deployed = true;
            AssignedWarriorList->SetDeployed(mech->PilotIndex, true);
            part = mech;
            mech->CalcStatus();
            const RECT& rect = briefing.SlotRects[slotIndex];
            MCMechBriefBlock::Create(mech, briefing, rect.left, rect.top);
        }
        else
        {
            const size_t vehicleIndex = force.CampaignUnitIndex - mechCount;
            const std::shared_ptr<MCLogVehicle>& vehicle = ForceVehicleList->Vehicles[vehicleIndex];

            if (vehicle->CooperativeOwnerID != playerID)
            {
                LogCampaignDeploy("MCLogistics: rejected campaign deploy transmittedRef=%u player=%u "
                                  "reason=owner-mismatch slot=%u:%u resolved=%s", force.CampaignUnitIndex,
                                  playerID, force.Lance, force.Slot,
                                  CampaignUnitIdentity(*this, force.CampaignUnitIndex).c_str());
                return;
            }

            if (vehicle->Deployed && vehicle != dropSlot.Part.lock())
            {
                LogCampaignDeploy("MCLogistics: rejected campaign deploy transmittedRef=%u player=%u "
                                  "reason=already-deployed slot=%u:%u resolved=%s", force.CampaignUnitIndex,
                                  playerID, force.Lance, force.Slot,
                                  CampaignUnitIdentity(*this, force.CampaignUnitIndex).c_str());
                return;
            }

            if (!CanDeployVehicle(*vehicle))
            {
                LogCampaignDeploy("MCLogistics: rejected campaign deploy transmittedRef=%u player=%u "
                                  "reason=needs-pilot slot=%u:%u resolved=%s", force.CampaignUnitIndex,
                                  playerID, force.Lance, force.Slot,
                                  CampaignUnitIdentity(*this, force.CampaignUnitIndex).c_str());
                return;
            }

            vehicle->Deployed = true;
            if (vehicle->PilotIndex >= 0)
            {
                AssignedWarriorList->SetDeployed(vehicle->PilotIndex, true);
            }
            part = vehicle;
            const RECT& rect = briefing.SlotRects[slotIndex];
            MCMechBriefBlock::Create(vehicle, briefing, rect.left, rect.top);
        }
    }
    else if (!force.IsMech)
    {
        const std::shared_ptr<MCLogVehicle> vehicle = AddVehicleFromNetworkMessage(*vehicleList, force);
        vehicle->LocalPart = false;
        part = vehicle;

        if (teammate)
        {
            const RECT& rect = briefing.SlotRects[slotIndex];
            MCMechBriefBlock::Create(vehicle, briefing, rect.left, rect.top);
        }
    }
    else
    {
        const std::shared_ptr<MCLogMech> mech = AddMechFromNetworkMessage(*mechList, force);
        mech->LocalPart = false;
        part = mech;

        if (teammate)
        {
            mech->CalcStatus();
            const RECT& rect = briefing.SlotRects[slotIndex];
            MCMechBriefBlock::Create(mech, briefing, rect.left, rect.top);
        }
    }

    if (force.CampaignUnit)
    {
        if (const std::shared_ptr<MCLogPart> replaced = dropSlot.Part.lock(); replaced != nullptr && replaced != part)
        {
            if (baseDropZones && replaced->CommanderID != commander)
            {
                LogCampaignDeploy("MCLogistics: base drop slot %u:%u goes to commander %d over commander %d (both "
                                  "claimed it; the lower commander's claim stands) resolved=%s",
                                  force.Lance, force.Slot, commander, replaced->CommanderID,
                                  CampaignUnitIdentity(*this, force.CampaignUnitIndex).c_str());
            }

            if (replaced->PartType == 1)
            {
                auto& mech = static_cast<MCLogMech&>(*replaced);
                mech.Deployed = false;
                AssignedWarriorList->SetDeployed(mech.PilotIndex, false);
                MCMechBriefBlock::Discard(mech.BriefBlock);
            }
            else
            {
                auto& vehicle = static_cast<MCLogVehicle&>(*replaced);
                vehicle.Deployed = false;
                MCMechBriefBlock::Discard(vehicle.BriefBlock);
            }
        }
    }

    part->CommanderID = commander;
    Assert(commander != MultiPlayer()->CheckInId, 0, "Wrong commander!");
    part->DropLance = force.Lance;
    part->DropSlot = force.Slot;
    dropSlot.Part = part;

    if (teammate)
    {
        briefing.MpCalcTonnages();
        if (MultiPlayer()->CooperativeCampaign)
        {
            // A deployment accepted after any player readied up changes the force snapshot. Require a fresh
            // unanimous ready check before the host captures the pre-mission save or prepares the scenario.
            MultiPlayer()->PlayerCheckedIn.fill(0);
        }
        if (force.CampaignUnit)
        {
            briefing.SetUpDeploy();
            LogCampaignDeploy("MCLogistics: accepted campaign deploy transmittedRef=%u player=%u slot=%u:%u "
                              "resolved=%s", force.CampaignUnitIndex, playerID, force.Lance, force.Slot,
                              CampaignUnitIdentity(*this, force.CampaignUnitIndex).c_str());
        }
    }
}

auto MCLogistics::HandleRemoveForceMessage(uint32_t playerID, std::span<const uint8_t> message) -> void
{
    const bool teammate = MultiPlayer()->IsMyTeammate(playerID) != 0;
    const std::optional<int32_t> slotIndex = UnpackRemoveForce(message);
    const std::shared_ptr<MCFidpPlayer> sender = MultiPlayer()->SessionManager->GetPlayer(playerID);

    // Issue #25: only a drop slot that exists, and only the sender's own unit in it.
    if (!slotIndex.has_value() || *slotIndex < 0 || *slotIndex >= static_cast<int32_t>(NumLances * LanceSlots) ||
        sender == nullptr)
    {
        SDL_Log("MCLogistics: dropped a remove message from player %u", playerID);
        return;
    }

    const MCDropSlot& dropSlot =
        (teammate ? DropSlots : OpponentDropSlots)[static_cast<size_t>(*slotIndex) / LanceSlots]
                                                  [static_cast<size_t>(*slotIndex) % LanceSlots];

    // In a co-op campaign the host may free any teammate's drop slot, and a guest accepts that from the host (a departed
    // player's deployed units come out of their slots on every client).
    if (const std::shared_ptr<MCLogPart> held = dropSlot.Part.lock();
        held != nullptr && held->CommanderID != sender->PlayerNumber &&
        !(MultiPlayer()->CooperativeCampaign && (MultiPlayer()->IsHost || playerID == MultiPlayer()->HostID) &&
          teammate && held->CooperativeOwnerID != 0))
    {
        SDL_Log("MCLogistics: dropped a remove message from player %u", playerID);
        return;
    }

    RemoveForceAtDropSlot(*slotIndex, playerID, teammate);

    if (teammate && MultiPlayer()->CooperativeCampaign)
    {
        MultiPlayer()->PlayerCheckedIn.fill(0);
    }
}

auto MCLogistics::ValidateCooperativeCampaignDeployment() const -> bool
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || !multiplayer->IsHost || BriefingScreen == nullptr)
    {
        return true;
    }

    BriefingScreen->MpCalcTonnages();
    if (CurDeployTonnage > MaxDeployTonnage || RequiredAssigned() == 0)
    {
        if (Ticker != nullptr)
        {
            Ticker->SetString(CurDeployTonnage > MaxDeployTonnage
                                  ? "The shared lance exceeds this mission's tonnage limit. Adjust deployment before readying."
                                  : "Assign the required campaign units before readying for battle.");
        }
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: host rejected scenario preparation (tonnage {}/{}, required-assigned {})",
            CurDeployTonnage, MaxDeployTonnage, RequiredAssigned()));
        multiplayer->PlayerCheckedIn.fill(0);
        return false;
    }

    std::set<uint16_t> units;
    std::set<int32_t> pilots;
    const std::vector<uint32_t> teammates = multiplayer->Match.TeamPlayerIds(true, multiplayer->HostID);
    const int32_t hostIndex = MCCoopDeployment::LanceForPlayer(teammates, multiplayer->HostID, multiplayer->HostID);
    for (size_t lance = 0; lance < NumLances; ++lance)
    {
        for (size_t slotInLance = 0; slotInLance < LanceSlots; ++slotInLance)
        {
            const auto& deploy = DeploySlots[lance][slotInLance];
            std::shared_ptr<MCLogPart> localPart;
            if (deploy.Unit >= 0)
            {
                std::shared_ptr<MCLogMech> mech;
                ForceMechList->GetMechInfo(deploy.Unit, mech);
                localPart = mech;
            }
            else if (deploy.Vehicle >= 0)
            {
                std::shared_ptr<MCLogVehicle> vehicle;
                ForceVehicleList->GetVehicleInfo(deploy.Vehicle, vehicle);
                localPart = vehicle;
            }
            // Another player's unit in a slot the host also holds: only the "base game drop zones" race could leave
            // one, and the lower commander's claim settles it before READY (YieldLocalSlotToClaim).
            const std::shared_ptr<MCLogPart> remoteThere = DropSlots[lance][slotInLance].Part.lock();
            const bool remoteUnitThere = remoteThere != nullptr && remoteThere != localPart;
            if ((deploy.Unit >= 0 || deploy.Vehicle >= 0) &&
                (localPart == nullptr || localPart->CooperativeOwnerID != multiplayer->HostID ||
                 !MCCoopDeployment::MayDeployInSlot(multiplayer->BaseDropZones(), CooperativeBaseDropSlots, hostIndex,
                                                    static_cast<int32_t>(teammates.size()), static_cast<int32_t>(lance),
                                                    static_cast<int32_t>(slotInLance)) ||
                 remoteUnitThere))
            {
                if (Ticker != nullptr)
                {
                    Ticker->SetString("Each player must deploy in their own drop slots.");
                }
                // Every refusal below is logged: this one took both players' READY back seven times in one lobby
                // (session of 2026-11-16, MIS0305) and the log held nothing but the READY lines.
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: host rejected scenario preparation (the host's slot {}:{} holds index {} {}: {} "
                    "stableId={} owner={} host={} ownsSlot={} remoteUnitThere={})",
                    lance, slotInLance, deploy.Unit >= 0 ? deploy.Unit : deploy.Vehicle,
                    deploy.Unit >= 0 ? "mech" : "vehicle", localPart != nullptr ? localPart->FileName : "<nothing>",
                    localPart != nullptr ? localPart->CooperativeMechID : 0,
                    localPart != nullptr ? localPart->CooperativeOwnerID : 0, multiplayer->HostID,
                    MCCoopDeployment::MayDeployInSlot(multiplayer->BaseDropZones(), CooperativeBaseDropSlots,
                                                      hostIndex, static_cast<int32_t>(teammates.size()),
                                                      static_cast<int32_t>(lance), static_cast<int32_t>(slotInLance)),
                    remoteUnitThere));
                multiplayer->PlayerCheckedIn.fill(0);
                return false;
            }
        }
    }
    for (size_t lanceIndex = 0; lanceIndex < NumLances; ++lanceIndex)
    {
        for (const MCDropSlot& slot : DropSlots[lanceIndex])
        {
            const std::shared_ptr<MCLogPart> part = slot.Part.lock();
            if (part == nullptr)
            {
                continue;
            }

            const std::shared_ptr<MCFidpPlayer> owner = multiplayer->SessionManager->GetPlayer(part->CooperativeOwnerID);
            const int32_t ownerIndex =
                MCCoopDeployment::LanceForPlayer(teammates, multiplayer->HostID, part->CooperativeOwnerID);
            if (owner == nullptr || part->CommanderID != owner->PlayerNumber ||
                !MCCoopDeployment::MayDeployInSlot(multiplayer->BaseDropZones(), CooperativeBaseDropSlots, ownerIndex,
                                                   static_cast<int32_t>(teammates.size()),
                                                   static_cast<int32_t>(lanceIndex), slot.Slot))
            {
                if (Ticker != nullptr)
                {
                    Ticker->SetString("Each player must deploy their units in their own drop slots.");
                }
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: host rejected scenario preparation (drop slot {}:{} holds {} stableId={} owner={} "
                    "commander={} ownerNumber={} ownerLance={})",
                    lanceIndex, slot.Slot, part->FileName, part->CooperativeMechID, part->CooperativeOwnerID,
                    part->CommanderID, owner != nullptr ? owner->PlayerNumber : -1, ownerIndex));
                multiplayer->PlayerCheckedIn.fill(0);
                return false;
            }

            const int32_t unitIndex = part->PartType == 1
                                          ? ForceMechList->GetMechIndex(std::static_pointer_cast<MCLogMech>(part))
                                          : ForceMechList->GetMechCount() +
                                                ForceVehicleList->GetVehicleIndex(std::static_pointer_cast<MCLogVehicle>(part));
            if (unitIndex < 0 || unitIndex > std::numeric_limits<uint16_t>::max() ||
                !units.insert(static_cast<uint16_t>(unitIndex)).second)
            {
                if (Ticker != nullptr)
                {
                    Ticker->SetString("A unit appears more than once in deployment. Review the shared lance.");
                }
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: host rejected scenario preparation (drop slot {}:{} holds {} stableId={} at unit "
                    "index {}, which is missing or already in another slot)",
                    lanceIndex, slot.Slot, part->FileName, part->CooperativeMechID, unitIndex));
                return false;
            }

            if (part->PartType == 1)
            {
                const int32_t pilotIndex = std::static_pointer_cast<MCLogMech>(part)->PilotIndex;
                std::shared_ptr<MCLogWarrior> pilot;
                if (pilotIndex < 0 || AssignedWarriorList->GetWarriorInfo(pilotIndex, pilot) != 0 || pilot == nullptr ||
                    !pilots.insert(pilotIndex).second)
                {
                    if (Ticker != nullptr)
                    {
                        Ticker->SetString("A deployed mech has a missing or repeated pilot assignment.");
                    }
                    LogCooperativeCampaignDiagnostic(std::format(
                        "MCLogistics: host rejected scenario preparation (the mech in drop slot {}:{}, {} stableId={}, "
                        "has pilot index {}, which is missing or in another deployed unit)",
                        lanceIndex, slot.Slot, part->FileName, part->CooperativeMechID, pilotIndex));
                    return false;
                }
            }
            else if (const auto vehicle = std::static_pointer_cast<MCLogVehicle>(part);
                     vehicle->RequiresCampaignPilot())
            {
                // A pilot released from a vehicle after it was dropped must stop the launch just as for a mech;
                // otherwise scenario generation would quietly crew it with the stock fallback crew.
                std::shared_ptr<MCLogWarrior> pilot;
                if (vehicle->PilotIndex < 0 || AssignedWarriorList->GetWarriorInfo(vehicle->PilotIndex, pilot) != 0 ||
                    pilot == nullptr || !pilots.insert(vehicle->PilotIndex).second)
                {
                    if (Ticker != nullptr)
                    {
                        Ticker->SetString("A deployed vehicle has a missing or repeated pilot assignment.");
                    }
                    LogCooperativeCampaignDiagnostic(std::format(
                        "MCLogistics: host rejected scenario preparation (the vehicle in drop slot {}:{}, {} "
                        "stableId={}, has pilot index {}, which is missing or in another deployed unit)",
                        lanceIndex, slot.Slot, part->FileName, part->CooperativeMechID, vehicle->PilotIndex));
                    return false;
                }
            }
        }
    }

    return true;
}

namespace
{
    /// <summary>What the party needs to know about a saved campaign before loading it.</summary>
    struct SavedCampaignHeader
    {
        /// <summary>The index of the mission the save is at, in the campaign's scenario list.</summary>
        int32_t Mission = -1;
        /// <summary>The shared resource points.</summary>
        int32_t Points = 0;
        /// <summary>The save's planet: 0 is the Gold campaign (mechcmdr1), 1 the expansion (xmechcmdr1).</summary>
        int32_t Planet = 0;
    };

    /// <summary>
    /// Makes the campaign of <paramref name="planet"/> the current one (its master mission file and scenario list), as
    /// loading a save of that planet does. A scenario name is only found in the list of its own campaign.
    /// </summary>
    void SelectCampaignOfPlanet(int32_t planet)
    {
        CurPlanet = planet;
        MissionName = planet == 0 ? "mechcmdr1" : "xmechcmdr1";
        Mission()->ReloadCampaign(MissionName);
    }

    /// <summary>
    /// Makes the campaign of a planet current for the object's lifetime (a lookup in that campaign's scenario list), and
    /// puts back the campaign it left.
    /// </summary>
    class CampaignSwitch
    {
    public:
        explicit CampaignSwitch(int32_t planet) : _planet(CurPlanet), _name(MissionName)
        {
            if (planet != CurPlanet)
            {
                SelectCampaignOfPlanet(planet);
            }
        }

        CampaignSwitch(const CampaignSwitch&) = delete;
        CampaignSwitch& operator=(const CampaignSwitch&) = delete;

        ~CampaignSwitch()
        {
            if (_planet != CurPlanet)
            {
                CurPlanet = _planet;
                MissionName = _name;
                Mission()->ReloadCampaign(MissionName);
            }
        }

    private:
        int32_t _planet;
        std::string _name;
    };

    /// <summary>The mission and wallet of campaign save <paramref name="path"/>, or nothing for a file that is not one.</summary>
    std::optional<SavedCampaignHeader> ReadSavedCampaignHeader(const std::string& path)
    {
        MCPacketFile packetFile;
        MCFitIniFile file;

        if (packetFile.Open(path) != 0 || packetFile.SeekPacket(0) != 0 ||
            file.Open(packetFile, packetFile.GetPacketSize()) != 0 || file.SeekBlock("General") != 0)
        {
            return std::nullopt;
        }

        // A campaign's start file has no mission number (it is at the first mission).
        const int32_t mission = file.Read<int32_t>("MissionNumber").value_or(-1);

        // A save without a Planet block is the Gold campaign's (as LoadCampaign reads it).
        int32_t planet = 0;
        if (file.SeekBlock("Planet") == 0)
        {
            planet = file.Read<int32_t>("Setting").value_or(0);
        }

        if (file.SeekBlock("ResourcePoints") != 0)
        {
            return std::nullopt;
        }

        uint32_t points = 0;
        if (file.ReadIdULong("numPoints", points) != 0)
        {
            return std::nullopt;
        }

        return SavedCampaignHeader{mission, static_cast<int32_t>(points), planet};
    }

    /// <summary>The whole of file <paramref name="path"/>, or nothing.</summary>
    std::optional<std::vector<uint8_t>> ReadWholeFile(const std::string& path)
    {
        MCFile file;
        if (file.Open(path) != 0)
        {
            return std::nullopt;
        }

        std::vector<uint8_t> contents(file.GetLength());
        const bool complete = !contents.empty() && file.Read(contents) == static_cast<int32_t>(contents.size());
        file.Close();
        return complete ? std::optional<std::vector<uint8_t>>(std::move(contents)) : std::nullopt;
    }

    /// <summary>Replaces file <paramref name="path"/> with <paramref name="contents"/>.</summary>
    bool WriteWholeFile(const std::string& path, const std::vector<uint8_t>& contents)
    {
        MCFile file;
        if (file.Create(path) != 0)
        {
            return false;
        }

        const bool complete = file.Write(contents) == static_cast<int32_t>(contents.size());
        file.Close();
        return complete;
    }
}

auto MCLogistics::LoadCooperativeCampaignInSession(std::string_view saveName, std::string_view extension,
                                                   bool newCampaign, std::string& error) -> bool
{
    error.clear();
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (!HostsCooperativeSession() || multiplayer->InMission || BriefingScreen == nullptr || Mission() == nullptr)
    {
        error = "A saved campaign can only be loaded by the host while the party is in the logistics screens.";
        return false;
    }

    const std::string workingName = GameConfiguration.Mission;
    const std::string workingPath = GamePath(SavePath, workingName, ".sav");
    const std::string chosenPath = GamePath(SavePath, saveName, extension);
    std::optional<SavedCampaignHeader> header = ReadSavedCampaignHeader(chosenPath);

    if (!header.has_value())
    {
        error = "That file could not be read as a saved campaign.";
        return false;
    }

    if (newCampaign && header->Mission < 0)
    {
        header->Mission = 0;
    }

    // The save's scenario index is into its own campaign's list (the Gold campaign's or the expansion's), which is
    // not the one a party in the other campaign has loaded. The switch lasts only for this lookup: the party's current
    // company is still snapshotted below as its own campaign, and the load itself takes the planet from the save.
    std::string scenario;
    {
        const CampaignSwitch lookup(header->Planet);

        if (header->Mission < 0 || static_cast<size_t>(header->Mission) >= Mission()->Scenarios.size())
        {
            error = "That saved campaign has no mission left to play.";
            return false;
        }

        scenario = Mission()->Scenarios[static_cast<size_t>(header->Mission)];
    }

    if (scenario.empty() || scenario.size() >= MCMPCampaignSaveChunkMessage{}.Scenario.size())
    {
        error = "That saved campaign's mission cannot be shared with the party.";
        return false;
    }

    // The chosen save is read first: it may be the session's own working save, which the snapshot below overwrites.
    const std::optional<std::vector<uint8_t>> chosen = ReadWholeFile(chosenPath);

    // The party's company as it is now, to come back to if the chosen save will not load.
    const std::string previousScenario = GameConfiguration.CampaignScenario;
    const int32_t previousPoints = ResourcePoints;
    std::optional<std::vector<uint8_t>> previous;
    if (SaveCampaign(workingName) == 0)
    {
        previous = ReadWholeFile(workingPath);
    }

    if (!chosen.has_value() || !WriteWholeFile(workingPath, *chosen))
    {
        error = "The saved campaign could not be copied into the party's session.";
        if (previous.has_value())
        {
            WriteWholeFile(workingPath, *previous);
        }
        return false;
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: host loading saved campaign {} into session save {} (mission {} scenario {}, {} resource points)",
        saveName, workingName, header->Mission, scenario, header->Points));

    // Everything the old company's owners and the wallet said is replaced by what the loaded save says.
    const auto reload = [&](std::string_view reloadScenario, int32_t points)
    {
        (multiplayer->HomeTeam == 0 ? multiplayer->Match.Team1Points : multiplayer->Match.Team2Points) = points;
        GameConfiguration.CampaignUnitOwners.clear();
        GameConfiguration.CampaignScenario = std::string(reloadScenario);
        LastLogisticsMissionState = 0;
        BriefingScreen->BriefingBox.reset();
        return LoadCampaign(workingName, ".sav", false, true, reloadScenario);
    };

    if (reload(scenario, header->Points) != 0)
    {
        LogCooperativeCampaignDiagnostic(std::format("MCLogistics: host could not load saved campaign {}", saveName));
        error = "That saved campaign could not be loaded.";
        if (previous.has_value() && WriteWholeFile(workingPath, *previous))
        {
            reload(previousScenario, previousPoints);
            SetUpBriefingScreen(false);
        }
        return false;
    }

    // The migrated unit IDs and the owners the load settled are written back, as at the session's start, so the
    // guests load the same company.
    if (SaveCampaign(workingName) != 0)
    {
        error = "The loaded campaign could not be saved for the party.";
        return false;
    }

    multiplayer->PlayerCheckedIn.fill(0);
    SetUpBriefingScreen(false);

    if (multiplayer->SendCampaignLobbyReload(workingName, scenario, ResourcePoints) != 0)
    {
        error = "The loaded campaign could not be sent to the other players.";
        return false;
    }

    return true;
}

auto MCLogistics::ApplyCooperativeLobbyReload(std::string_view scenario, int32_t resourcePoints) -> void
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    // The scenario belongs to the campaign of the save the host sent, which may be the other one (Gold or expansion)
    // than the guest has loaded so far.
    const auto knownScenario = [&]
    {
        if (std::ranges::find(Mission()->Scenarios, scenario) != Mission()->Scenarios.end())
        {
            return true;
        }

        const std::optional<SavedCampaignHeader> sent =
            ReadSavedCampaignHeader(GamePath(SavePath, GameConfiguration.Mission, ".sav"));
        if (!sent.has_value() || sent->Planet == CurPlanet)
        {
            return false;
        }

        const CampaignSwitch lookup(sent->Planet);
        return std::ranges::find(Mission()->Scenarios, scenario) != Mission()->Scenarios.end();
    };

    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || multiplayer->IsHost || multiplayer->InMission ||
        BriefingScreen == nullptr || Mission() == nullptr || !knownScenario())
    {
        LogCooperativeCampaignDiagnostic(std::format("MCLogistics: ignored a reloaded campaign (scenario {})", scenario));
        return;
    }

    (multiplayer->HomeTeam == 0 ? multiplayer->Match.Team1Points : multiplayer->Match.Team2Points) = resourcePoints;
    GameConfiguration.CampaignUnitOwners.clear();
    GameConfiguration.CampaignScenario = std::string(scenario);
    LastLogisticsMissionState = 0;
    BriefingScreen->BriefingBox.reset();

    if (PurchaseDialog != nullptr)
    {
        PurchaseDialog->ShowGuiWindow(false);
    }

    const int32_t result = LoadCampaign(GameConfiguration.Mission, ".sav", false, true, scenario);
    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: guest loaded the host's reloaded campaign save {} scenario {} result={}", GameConfiguration.Mission,
        scenario, result));

    if (result != 0)
    {
        Fatal(static_cast<uint32_t>(result), " Unable to load the campaign the host loaded ");
        return;
    }

    multiplayer->PlayerCheckedIn.fill(0);
    SetUpBriefingScreen(false);
}

auto MCLogistics::HandleChatMessage(uint32_t playerID, std::span<const uint8_t> message) -> void
{
    // Blink the chat button of the screen being shown (unless the briefing is on its operation tab, where the chat
    // is open), and play the chat sound.
    const std::shared_ptr<MCLogObject> shown = CurrentScreen();
    MCBriefingScreen& briefing = *BriefingScreen;

    if (shown != BriefingScreen || briefing.CurrentTab != 1)
    {
        if (shown == BriefingScreen && briefing.ChatTimerOn == 0)
        {
            GuiSystem().AddTimer(briefing.weak_from_this(), 5, 0xfa, 0, 0, false);
            briefing.ChatTimerOn = true;
        }
        else if (shown == PurchaseScreen && PurchaseScreen->ChatBlinking == 0)
        {
            GuiSystem().AddTimer(PurchaseScreen, 7, 0xfa, 0, 0, false);
            PurchaseScreen->ChatBlinking = true;
        }
        else if (shown == RepairScreen && RepairScreen->ChatBlinking == 0)
        {
            GuiSystem().AddTimer(RepairScreen, 8, 0xfa, 0, 0, false);
            RepairScreen->ChatBlinking = true;
        }

        briefing.ChatBlinking = true;
        SoundSystem()->PlayInterfaceSample(0x14);
    }

    ChatWindow->HandleNetworkMessage(playerID, message);
}

auto MCLogistics::AnnounceCampaignDeploymentReady(int32_t playerNumber, std::string_view playerName,
                                                 bool isReady) -> void
{
    if (playerNumber < 0 || static_cast<size_t>(playerNumber) >= PlayerColors.size() || ChatWindow == nullptr)
    {
        return;
    }

    ChatWindow->AddLine(std::format("%fc{}{} is {}ready.", PlayerColors[static_cast<size_t>(playerNumber)], playerName,
                                    isReady ? "" : "not "));

    const std::shared_ptr<MCLogObject> shown = CurrentScreen();
    MCBriefingScreen& briefing = *BriefingScreen;
    if (shown != BriefingScreen || briefing.CurrentTab != MCBriefingScreen::OperationTab)
    {
        if (shown == BriefingScreen && briefing.ChatTimerOn == 0)
        {
            GuiSystem().AddTimer(briefing.weak_from_this(), 5, 0xfa, 0, 0, false);
            briefing.ChatTimerOn = true;
        }
        else if (shown == PurchaseScreen && PurchaseScreen->ChatBlinking == 0)
        {
            GuiSystem().AddTimer(PurchaseScreen, 7, 0xfa, 0, 0, false);
            PurchaseScreen->ChatBlinking = true;
        }
        else if (shown == RepairScreen && RepairScreen->ChatBlinking == 0)
        {
            GuiSystem().AddTimer(RepairScreen, 8, 0xfa, 0, 0, false);
            RepairScreen->ChatBlinking = true;
        }

        briefing.ChatBlinking = true;
    }

    // Existing deployment sounds: a placed unit for Ready, a picked-up unit for Not Ready.
    SoundSystem()->PlayInterfaceSample(isReady ? 0x34 : 0x35);
}

auto MCLogistics::SendRemoveForceMessage(int lance, int slot) const -> void
{
    if (!MultiplayerInitialized || MultiPlayer() == nullptr)
    {
        return;
    }

    std::vector<uint8_t> message = PackRemoveForce(static_cast<uint8_t>(lance), static_cast<uint8_t>(slot));
    ClearReadyAfterHostDeploymentChange();
    SendToAll(message);
}

namespace
{
    /// <summary>A drop slot's lance or slot as a deploy message holds it (two bits; the original left them 0 from 4 on).</summary>
    uint8_t SlotBits(int value)
    {
        return value < 4 ? static_cast<uint8_t>(value & 3) : 0;
    }

    /// <summary>The unit's profile as the profile messages carry it (its profile file, written and read back).</summary>
    bool BuildCooperativeUnitProfile(MCLogPart& part, bool isMech, std::vector<uint8_t>& profile)
    {
        constexpr std::string_view profileName = "coopunit";
        const int32_t written = isMech
                                    ? MCMissionLogisticsBridge::LogisticsMechProfileWriter(
                                          profileName, static_cast<MCLogMech&>(part), false)
                                    : MCMissionLogisticsBridge::LogisticsVehicleProfileWriter(
                                          profileName, static_cast<MCLogVehicle&>(part), false);
        if (written != 0)
        {
            LogCooperativeCampaignDiagnostic("MCLogistics: could not write guest unit profile for synchronization");
            return false;
        }

        MCFile profileFile;
        if (profileFile.Open(GamePath(SaveTempPath, profileName, ".fit")) != 0)
        {
            LogCooperativeCampaignDiagnostic("MCLogistics: could not reopen guest unit profile for synchronization");
            return false;
        }

        const uint32_t profileSize = profileFile.GetLength();
        profile.assign(profileSize, 0);
        const int32_t read = profileFile.Read(profile);
        profileFile.Close();
        if (read != static_cast<int32_t>(profileSize))
        {
            LogCooperativeCampaignDiagnostic("MCLogistics: could not read guest unit profile for synchronization");
            return false;
        }

        return true;
    }

    /// <summary>
    /// Sends the host's (or, from a guest, the owner's) profile of <paramref name="part"/>. The message names the unit
    /// by its permanent ID (<see cref="UnitWireID"/>), not by its position in the force list. A guest's request is
    /// stamped <paramref name="revisionAhead"/> revisions ahead (the requests before it in the same batch), and with
    /// <paramref name="skipConfirmed"/> is not sent at all when the profile is what the host last confirmed
    /// (<paramref name="skipped"/> then says so).
    /// </summary>
    bool SendCooperativeUnitProfile(MCLogPart& part, bool isMech, bool rejected = false, uint32_t revisionAhead = 0,
                                    bool skipConfirmed = false, bool* skipped = nullptr)
    {
        const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        if (multiplayer == nullptr || !multiplayer->CooperativeCampaign)
        {
            return true;
        }

        const uint16_t unitIndex = UnitWireID(part);
        if (unitIndex == 0)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: cannot synchronize the profile of {} without a unit ID that fits the message",
                part.FileName));
            return false;
        }

        std::vector<uint8_t> profile;
        if (!BuildCooperativeUnitProfile(part, isMech, profile))
        {
            return false;
        }

        if (skipConfirmed && !multiplayer->IsHost && ConfirmedUnitProfiles().Matches(unitIndex, profile))
        {
            if (skipped != nullptr)
            {
                *skipped = true;
            }
            return true;
        }

        // A guest stamps its request ahead by its own requests still unanswered (which covers the ones before it in a
        // ready-up batch too): the host will have raised its revision for each of those by the time this one arrives.
        const uint32_t now = MCPort::Milliseconds();
        const uint32_t ahead = multiplayer->IsHost ? 0 : std::max(revisionAhead, PendingUnitRequests().Ahead(now));

        if (ahead != 0 && revisionAhead == 0)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: refit request for unit {} stamped {} ahead of revision {} (own requests not yet answered)",
                unitIndex, ahead, multiplayer->CooperativeCampaignRevision));
        }

        const int32_t sent = multiplayer->IsHost
                                 ? multiplayer->SendCampaignUnitProfileCommit(unitIndex, isMech, ResourcePoints,
                                                                              profile, rejected)
                                 : multiplayer->SendCampaignUnitProfileRequest(unitIndex, isMech, ResourcePoints,
                                                                               profile, ahead);

        if (sent == 0 && !multiplayer->IsHost)
        {
            PendingUnitRequests().Sent(now);
        }
        if (sent != 0)
        {
            LogCooperativeCampaignDiagnostic(
                "MCLogistics: unit profile exceeds multiplayer message capacity; deployment withheld");
            if (GlobalLog()->Ticker != nullptr)
            {
                GlobalLog()->Ticker->SetString("Unit refit is too large to synchronize. Remove some equipment and retry.");
            }
            return false;
        }

        const int32_t pilotIndex = isMech ? static_cast<MCLogMech&>(part).PilotIndex : -1;
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: sent {} refit profile unit={} profile={} owner={} ownerSlot={} pilotIndex={} pilot={} "
            "bytes={} rejected={}",
            multiplayer->IsHost ? "host" : "guest", unitIndex, part.FileName, part.CooperativeOwnerID,
            part.CooperativeOwnerSlot, pilotIndex, CampaignPilotCallsign(*GlobalLog(), pilotIndex), profile.size(),
            rejected));
        return true;
    }

    /// <summary>
    /// Notes that the host has confirmed the unit's profile as this guest now holds it (called once a host commit or
    /// rollback has been applied), so the next ready-up does not send it again. Only the guest's own units are kept.
    /// </summary>
    /// <summary>Whether unit <paramref name="unitId"/> of the force is the local player's.</summary>
    bool IsLocalPlayersUnit(MCLogistics& logistics, uint16_t unitId, bool isMech)
    {
        const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        const int32_t position = UnitPositionByID(logistics, unitId);
        if (multiplayer == nullptr || multiplayer->SessionManager == nullptr ||
            multiplayer->SessionManager->MyPlayer() == nullptr || position < 0)
        {
            return false;
        }

        const auto mechCount = static_cast<size_t>(logistics.ForceMechList->GetMechCount());
        const MCLogPart* part = nullptr;
        if (isMech && static_cast<size_t>(position) < mechCount)
        {
            part = logistics.ForceMechList->Mechs[static_cast<size_t>(position)].get();
        }
        else if (!isMech && static_cast<size_t>(position) >= mechCount &&
                 static_cast<size_t>(position) - mechCount < logistics.ForceVehicleList->Vehicles.size())
        {
            part = logistics.ForceVehicleList->Vehicles[static_cast<size_t>(position) - mechCount].get();
        }

        return part != nullptr && part->CooperativeOwnerID == multiplayer->SessionManager->MyPlayer()->Id;
    }

    void RecordConfirmedUnitProfile(MCLogistics& logistics, uint16_t unitId, bool isMech)
    {
        const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        const int32_t position = UnitPositionByID(logistics, unitId);
        if (multiplayer == nullptr || multiplayer->SessionManager == nullptr ||
            multiplayer->SessionManager->MyPlayer() == nullptr || position < 0)
        {
            return;
        }

        const auto mechCount = static_cast<size_t>(logistics.ForceMechList->GetMechCount());
        MCLogPart* part = nullptr;
        if (isMech && static_cast<size_t>(position) < mechCount)
        {
            part = logistics.ForceMechList->Mechs[static_cast<size_t>(position)].get();
        }
        else if (!isMech && static_cast<size_t>(position) >= mechCount)
        {
            part = logistics.ForceVehicleList->Vehicles[static_cast<size_t>(position) - mechCount].get();
        }

        std::vector<uint8_t> profile;
        if (part != nullptr && part->CooperativeOwnerID == multiplayer->SessionManager->MyPlayer()->Id &&
            BuildCooperativeUnitProfile(*part, isMech, profile))
        {
            ConfirmedUnitProfiles().Record(unitId, profile);
        }
    }
}

namespace
{
    bool ApplyCampaignUnitProfile(MCLogistics& logistics, const MCMPUnitProfileMessage& message,
                                  std::span<const uint8_t> profileBytes, bool validateGuestResources)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: refit-apply begin unit={} mech={} bytes={} wallet={} validateResources={}",
            message.UnitIndex, message.IsMech, profileBytes.size(), message.SharedResourcePoints,
            validateGuestResources));
        if (message.IsMech > 1 || profileBytes.empty() || message.SharedResourcePoints < 0 ||
            logistics.ComponentInventory == nullptr)
        {
            LogCooperativeCampaignDiagnostic("MCLogistics: refit-apply rejected invalid message or missing inventory");
            return false;
        }

        const bool isMech = message.IsMech != 0;
        const size_t mechCount = static_cast<size_t>(logistics.ForceMechList->GetMechCount());
        MCLogPart* target = nullptr;
        MCLogMechList parsedMechs;
        MCLogVehicleList parsedVehicles;
        std::shared_ptr<MCLogMech> incomingMech;
        std::shared_ptr<MCLogVehicle> incomingVehicle;
        int32_t targetIndex = 0;

        // The message names the unit by its permanent ID; find where this peer's force holds it (mechs first, then
        // vehicles), and refuse a unit of the other kind.
        const int32_t position = UnitPositionByID(logistics, message.UnitIndex);
        if (position < 0)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: refit-apply has no unit with ID {} in the force", message.UnitIndex));
            return false;
        }

        if (isMech)
        {
            if (static_cast<size_t>(position) >= mechCount)
            {
                return false;
            }
            targetIndex = position;
            target = logistics.ForceMechList->Mechs[targetIndex].get();
        }
        else
        {
            if (static_cast<size_t>(position) < mechCount)
            {
                return false;
            }
            targetIndex = position - static_cast<int32_t>(mechCount);
            target = logistics.ForceVehicleList->Vehicles[targetIndex].get();
        }

        if (target == nullptr)
        {
            LogCooperativeCampaignDiagnostic(std::format("MCLogistics: refit-apply has no target for unit {}",
                                                          message.UnitIndex));
            return false;
        }

        const int32_t oldPilotIndex = isMech ? static_cast<MCLogMech*>(target)->PilotIndex : -1;
        const std::string oldPilotCallsign = CampaignPilotCallsign(logistics, oldPilotIndex);
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: refit-apply found target unit={} type={} profile={} owner={} ownerSlot={} pilotIndex={} "
            "pilot={} inventory={}",
            message.UnitIndex, isMech ? "mech" : "vehicle", target->FileName, target->CooperativeOwnerID,
            target->CooperativeOwnerSlot, oldPilotIndex, oldPilotCallsign, target->Inventory != nullptr));

        const std::string profileName = std::format("coop_apply_{}_{}", isMech ? 1 : 0, message.UnitIndex);
        const std::string profilePath = GamePath(SaveTempPath, profileName, ".fit");
        MCFile profileFile;
        if (profileFile.Create(profilePath) != 0 || profileFile.Write(profileBytes) != static_cast<int32_t>(profileBytes.size()))
        {
            LogCooperativeCampaignDiagnostic(std::format("MCLogistics: refit-apply could not write profile {}",
                                                          profilePath));
            return false;
        }
        profileFile.Close();

        MCFitIniFile profile;
        if (profile.Open(profilePath) != 0)
        {
            LogCooperativeCampaignDiagnostic(std::format("MCLogistics: refit-apply could not parse profile {}",
                                                          profilePath));
            return false;
        }

        if (isMech)
        {
            incomingMech = parsedMechs.AddMech(profile, false, false, false);
            const auto& targetMech = *static_cast<MCLogMech*>(target);
            const bool identityMismatch = incomingMech != nullptr &&
                                          (incomingMech->Chassis != targetMech.Chassis ||
                                           incomingMech->NameIndex != targetMech.NameIndex ||
                                           incomingMech->NameVariant != targetMech.NameVariant ||
                                           incomingMech->CooperativeOwnerSlot != targetMech.CooperativeOwnerSlot);
            if (incomingMech == nullptr || (identityMismatch && validateGuestResources))
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: refit-apply parsed mech identity mismatch unit={} parsed={} authoritative={} "
                    "target=({}, {}, {}, {}) incoming=({}, {}, {}, {})",
                    message.UnitIndex, incomingMech != nullptr, !validateGuestResources, targetMech.Chassis,
                    targetMech.NameIndex, targetMech.NameVariant, targetMech.CooperativeOwnerSlot,
                    incomingMech != nullptr ? incomingMech->Chassis : 0,
                    incomingMech != nullptr ? incomingMech->NameIndex : 0,
                    incomingMech != nullptr ? incomingMech->NameVariant : 0,
                    incomingMech != nullptr ? incomingMech->CooperativeOwnerSlot : 0));
                return false;
            }
            if (identityMismatch)
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: applying host-authoritative mech identity at shared index {} ({} -> {})",
                    message.UnitIndex, targetMech.FileName, incomingMech->FileName));
            }
        }
        else
        {
            incomingVehicle = parsedVehicles.AddVehicle(profile, false, false, false);
            const auto& targetVehicle = *static_cast<MCLogVehicle*>(target);
            const bool identityMismatch = incomingVehicle != nullptr &&
                                          (incomingVehicle->Chassis != targetVehicle.Chassis ||
                                           incomingVehicle->NameIndex != targetVehicle.NameIndex ||
                                           incomingVehicle->CooperativeOwnerSlot != targetVehicle.CooperativeOwnerSlot);
            if (incomingVehicle == nullptr || (identityMismatch && validateGuestResources))
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: refit-apply parsed vehicle identity mismatch unit={} parsed={} authoritative={} "
                    "target=({}, {}, {}) incoming=({}, {}, {})",
                    message.UnitIndex, incomingVehicle != nullptr, !validateGuestResources, targetVehicle.Chassis,
                    targetVehicle.NameIndex, targetVehicle.CooperativeOwnerSlot,
                    incomingVehicle != nullptr ? incomingVehicle->Chassis : 0,
                    incomingVehicle != nullptr ? incomingVehicle->NameIndex : 0,
                    incomingVehicle != nullptr ? incomingVehicle->CooperativeOwnerSlot : 0));
                return false;
            }
            if (identityMismatch)
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: applying host-authoritative vehicle identity at shared index {} ({} -> {})",
                    message.UnitIndex, targetVehicle.FileName, incomingVehicle->FileName));
            }
        }

        const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        std::vector<uint32_t> teammates;
        if (!validateGuestResources)
        {
            if (multiplayer == nullptr || multiplayer->SessionManager == nullptr ||
                multiplayer->SessionManager->MyPlayer() == nullptr)
            {
                return false;
            }
            teammates = multiplayer->Match.TeamPlayerIds(true, multiplayer->SessionManager->MyPlayer()->Id);
            const uint32_t ownerSlot = isMech ? incomingMech->CooperativeOwnerSlot : incomingVehicle->CooperativeOwnerSlot;
            if (ownerSlot >= teammates.size())
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: host profile unit {} has invalid owner slot {}", message.UnitIndex, ownerSlot));
                return false;
            }
        }

        const MCInventoryList* incomingInventory = isMech ? incomingMech->Inventory.get() : incomingVehicle->Inventory.get();
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: refit-apply parsed profile unit={} inventoryPresent={} items={}", message.UnitIndex,
            incomingInventory != nullptr, incomingInventory != nullptr ? incomingInventory->NumItems() : 0));

        if (validateGuestResources && message.SharedResourcePoints > ResourcePoints)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: refit-apply rejected wallet increase unit={} requested={} host={}", message.UnitIndex,
                message.SharedResourcePoints, ResourcePoints));
            return false;
        }

        const auto stockCounts = [](const MCInventoryList& inventory)
        {
            std::array<int32_t, 256> counts{};
            std::array<int32_t, 256> bundledAmmo{};
            for (int32_t masterId = 0; masterId < NumMasterComponents(); masterId++)
            {
                const uint8_t id = static_cast<uint8_t>(masterId);
                counts[static_cast<size_t>(masterId)] = inventory.GetItemCount(id);
                if (UsesAmmo(id))
                {
                    const uint8_t ammoId = MasterComponentList[id].AmmoMasterId;
                    bundledAmmo[ammoId] += inventory.GetItemCount(id);
                }
            }

            for (int32_t masterId = 0; masterId < NumMasterComponents(); masterId++)
            {
                const size_t index = static_cast<size_t>(masterId);
                counts[index] = std::max(counts[index] - bundledAmmo[index], 0);
            }
            return counts;
        };

        // The damaged copies of each component (the ones the repair screen shows greyed).
        const auto damagedCounts = [](const MCInventoryList& inventory)
        {
            std::array<int32_t, 256> counts{};
            for (const std::shared_ptr<MCLogInventoryItem>& item : inventory.Items)
            {
                const size_t copies = std::min(item->Stats.size(), static_cast<size_t>(std::max(item->Count, 0)));
                for (size_t copy = 0; copy < copies; ++copy)
                {
                    if (item->Stats[copy]->Hits != 0)
                    {
                        counts[item->MasterID]++;
                    }
                }
            }
            return counts;
        };

        const MCInventoryList& oldInventory = *target->Inventory;
        const MCInventoryList& newInventory = *(isMech ? incomingMech->Inventory : incomingVehicle->Inventory);
        const std::array<int32_t, 256> oldStockCounts = stockCounts(oldInventory);
        const std::array<int32_t, 256> newStockCounts = stockCounts(newInventory);
        const std::array<int32_t, 256> oldDamagedCounts = damagedCounts(oldInventory);
        const std::array<int32_t, 256> newDamagedCounts = damagedCounts(newInventory);
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: refit-apply compared stock unit={} oldItems={} newItems={}", message.UnitIndex,
            oldInventory.NumItems(), newInventory.NumItems()));
        std::array<int32_t, 256> inventoryDeltas{};
        for (int32_t masterId = 0; masterId < NumMasterComponents(); masterId++)
        {
            const size_t index = static_cast<size_t>(masterId);
            // The shared stock holds undamaged copies only, as on the machine that made the change: a damaged copy
            // dragged off a unit is thrown away (or goes to another unit as it is), so it neither returns to the stock
            // nor comes out of it. Counting every copy gave the other machines a part the changing machine never had.
            // A weapon or equipment repaired in place took a spare from the stock on the machine that repaired it.
            const MCComponentForm form = ComponentForm(static_cast<uint8_t>(masterId));
            inventoryDeltas[index] =
                MCCoopStockDelta(oldStockCounts[index], newStockCounts[index], oldDamagedCounts[index],
                                 newDamagedCounts[index], IsWeapon(form) || IsEquipment(form));
            const int32_t delta = inventoryDeltas[static_cast<size_t>(masterId)];
            if (delta != 0 || oldStockCounts[index] != newStockCounts[index])
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: refit-apply stock change unit={} master={} copies={}->{} damaged={}->{} "
                    "takenFromStock={} stockBefore={}",
                    message.UnitIndex, masterId, oldStockCounts[index], newStockCounts[index], oldDamagedCounts[index],
                    newDamagedCounts[index], delta,
                    logistics.ComponentInventory->GetItemCount(static_cast<uint8_t>(masterId))));
            }
            if (validateGuestResources && delta > 0 &&
                logistics.ComponentInventory->GetItemCount(static_cast<uint8_t>(masterId)) < delta)
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: refit-apply rejected unavailable component unit={} master={} required={} available={}",
                    message.UnitIndex, masterId, delta,
                    logistics.ComponentInventory->GetItemCount(static_cast<uint8_t>(masterId))));
                return false;
            }
        }

        if (!isMech && validateGuestResources)
        {
            // A vehicle's loadout is fixed: a guest's request may only change its damage (repair). Anything else in
            // the profile (components, speed, engine, armor, structure maximums) must match the host's vehicle, and
            // repair can only restore points up to the maximum.
            const auto& fixed = *static_cast<MCLogVehicle*>(target);
            const MCLogVehicle& incoming = *incomingVehicle;
            bool changed = incoming.MaxMoveSpeed != fixed.MaxMoveSpeed ||
                           std::abs(incoming.EngineTonnage - fixed.EngineTonnage) > 0.01f ||
                           incoming.EngineRating != fixed.EngineRating || incoming.ArmorType != fixed.ArmorType ||
                           std::abs(incoming.ArmorTonnage - fixed.ArmorTonnage) > 0.01f ||
                           incoming.MaxInternalStructure != fixed.MaxInternalStructure ||
                           incoming.MaxArmorPoints != fixed.MaxArmorPoints;
            for (size_t location = 0; location < MCLogVehicle::NumLocations; ++location)
            {
                changed = changed || incoming.CurInternalStructure[location] > incoming.MaxInternalStructure[location] ||
                          incoming.CurArmorPoints[location] > incoming.MaxArmorPoints[location];
            }
            // Every copy counts here, damaged or not: the stock deltas leave damaged copies out.
            changed = changed || oldStockCounts != newStockCounts;

            if (changed)
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: refit-apply rejected a change to a vehicle's fixed loadout unit={}",
                    message.UnitIndex));
                return false;
            }

            // Price the restored points against the host's current condition and repair rates. The revision check
            // makes this the same starting state the guest must use; an absolute guest wallet alone proves no spend.
            // Use wide arithmetic before comparing with the wallet, and never let damage reductions finance repairs.
            int64_t repairCost = 0;

            for (size_t location = 0; location < MCLogVehicle::NumLocations; ++location)
            {
                const int32_t internal = static_cast<int32_t>(incoming.CurInternalStructure[location]) -
                                         static_cast<int32_t>(fixed.CurInternalStructure[location]);
                const int32_t armor = static_cast<int32_t>(incoming.CurArmorPoints[location]) -
                                      static_cast<int32_t>(fixed.CurArmorPoints[location]);

                if (internal < 0 || armor < 0 || logistics.InternalCost < 0 || logistics.ArmorCost < 0)
                {
                    LogCooperativeCampaignDiagnostic(std::format(
                        "MCLogistics: refit-apply rejected invalid vehicle repair unit={}", message.UnitIndex));
                    return false;
                }

                repairCost += static_cast<int64_t>(internal) * logistics.InternalCost +
                              static_cast<int64_t>(armor) * logistics.ArmorCost;
            }

            const int64_t walletAfter = static_cast<int64_t>(ResourcePoints) - repairCost;

            if (walletAfter < 0 || message.SharedResourcePoints != walletAfter)
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: refit-apply rejected vehicle repair bill unit={} cost={} hostWallet={} "
                    "requestedWallet={} expectedWallet={}",
                    message.UnitIndex, repairCost, ResourcePoints, message.SharedResourcePoints, walletAfter));
                return false;
            }
        }

        profile.SeekBlock("Header");
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: refit-apply applying profile to live unit={} targetIndex={}", message.UnitIndex,
            targetIndex));
        const bool applied =
            isMech ? logistics.ForceMechList->ApplyCooperativeProfile(targetIndex, profile, !validateGuestResources)
                   : logistics.ForceVehicleList->ApplyCooperativeProfile(targetIndex, profile, !validateGuestResources);
        if (!applied)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: refit-apply live unit update rejected unit={} targetIndex={}", message.UnitIndex,
                targetIndex));
            return false;
        }
        LogCooperativeCampaignDiagnostic(std::format("MCLogistics: refit-apply live unit update completed unit={}",
                                                      message.UnitIndex));

        if (isMech)
        {
            const std::shared_ptr<MCLogMech>& updated = logistics.ForceMechList->Mechs[targetIndex];
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: refit-apply unit state after update unit={} profile={} owner={} ownerSlot={} "
                "pilotIndex={} pilot={} previousPilot={}",
                message.UnitIndex, updated->FileName, updated->CooperativeOwnerID, updated->CooperativeOwnerSlot,
                updated->PilotIndex, CampaignPilotCallsign(logistics, updated->PilotIndex), oldPilotCallsign));
        }

        if (isMech)
        {
            auto& mech = *static_cast<MCLogMech*>(target);
            if (!validateGuestResources)
            {
                mech.CooperativeOwnerID = teammates[mech.CooperativeOwnerSlot];
                mech.LocalPart = multiplayer->IsHost ||
                                 mech.CooperativeOwnerID == multiplayer->SessionManager->MyPlayer()->Id;
            }
            if (mech.InventoryBlock != nullptr)
            {
                mech.InventoryBlock->DeleteDiagram();
            }
            if (mech.RepairBlock != nullptr)
            {
                // A received profile replaces the live inventory and damage state. Recalculate the cached slider
                // positions before redrawing so the armor/internal/engine controls match the authoritative profile.
                mech.RepairBlock->SetArmorSlider(-1);
                mech.RepairBlock->SetInternalSlider(-1);
                mech.RepairBlock->SetEngineSlider(-1);
                mech.RepairBlock->DrawBackground(mech.RepairBlock->SlotIndex, std::nullopt);
            }
        }
        else
        {
            auto& vehicle = *static_cast<MCLogVehicle*>(target);
            if (!validateGuestResources)
            {
                vehicle.CooperativeOwnerID = teammates[vehicle.CooperativeOwnerSlot];
                vehicle.LocalPart = multiplayer->IsHost ||
                                    vehicle.CooperativeOwnerID == multiplayer->SessionManager->MyPlayer()->Id;
            }
            if (vehicle.InventoryBlock != nullptr)
            {
                // The profile keeps the vehicle object stable but replaces its inventory; invalidate the cached row art.
                vehicle.InventoryBlock->PicturePort.reset();
            }
        }

        if (!validateGuestResources && logistics.BriefingScreen != nullptr &&
            logistics.CurrentScreen() == logistics.BriefingScreen)
        {
            logistics.BriefingScreen->SetUpDeploy();
        }

        bool stockChanged = false;
        for (int32_t masterId = 0; masterId < NumMasterComponents(); masterId++)
        {
            const int32_t delta = inventoryDeltas[static_cast<size_t>(masterId)];
            if (delta != 0)
            {
                // A component the stock list has no row for yet (one that only ever came on a salvaged unit) gets its
                // row first, as the repair screen does; AddCountToItem alone would drop the returned copy.
                if (delta < 0 &&
                    logistics.ComponentInventory->GetIndexFromMasterID(static_cast<uint8_t>(masterId)) < 0)
                {
                    MCCompInventoryBlock::AddSpare(static_cast<uint8_t>(masterId));
                }

                logistics.ComponentInventory->AddCountToItem(-delta, masterId);
                stockChanged = true;
            }
        }

        if (stockChanged)
        {
            // The stock rows are laid out from the counts (a component with none has no row). The machine that made the
            // change redraws its own; here the change came over the network, so lay them out again, or a row stays on
            // screen with nothing left and a part that just came in does not show.
            MCLogInvScreen::CreateCompInvBlock();
            const std::shared_ptr<MCLogInvScreen> screen =
                logistics.CurrentScreen() != nullptr ? MCLogInvScreen::Of(*logistics.CurrentScreen()) : nullptr;
            if (screen != nullptr && logistics.CurrentInvTab == 2)
            {
                screen->SetUpCompInv(false, false);

                // Each row raised its pane and the screen with it. With the buy/sell box open that used to put the
                // screen over the box (MCLogDialogBox::FrontDepth); the line says it happened and where the box is.
                if (MCPurchaseDlg* box = logistics.PurchaseDialog.get(); box != nullptr && box->IsShowing())
                {
                    const std::shared_ptr<MCGuiObject> front = ScreenWindow()->FindObject(
                        box->GlobalX() + box->Width() / 2, box->GlobalY() + box->Height() / 2);
                    LogCooperativeCampaignDiagnostic(std::format(
                        "MCLogistics: refit-apply laid the stock rows out under the open buy/sell box unit={} "
                        "boxInFront={} boxDepth={} screenDepth={}",
                        message.UnitIndex, front.get() == box, box->Depth(), screen->Depth()));
                }
            }
        }

        ResourcePoints = message.SharedResourcePoints;
        LogCooperativeCampaignDiagnostic(std::format("MCLogistics: refit-apply completed unit={} wallet={}",
                                                      message.UnitIndex, ResourcePoints));
        return true;
    }

    std::shared_ptr<MCLogWarrior> FindWarriorByCallsign(const MCLogWarriorList& list, std::string_view callsign)
    {
        const auto found = std::ranges::find_if(list.Warriors, [&](const auto& warrior)
                                                { return warrior->Callsign == callsign; });
        return found == list.Warriors.end() ? nullptr : *found;
    }

    std::shared_ptr<MCLogMech> FindCompanyMechByID(MCLogistics& logistics, uint32_t cooperativeMechID,
                                                   bool* inForce = nullptr)
    {
        if (cooperativeMechID == 0)
        {
            return nullptr;
        }
        for (const std::shared_ptr<MCLogMech>& mech : logistics.ForceMechList->Mechs)
        {
            if (mech->CooperativeMechID == cooperativeMechID)
            {
                if (inForce != nullptr)
                {
                    *inForce = true;
                }
                return mech;
            }
        }
        for (const std::shared_ptr<MCLogMech>& mech : logistics.MechList->Mechs)
        {
            if (mech->CooperativeMechID == cooperativeMechID)
            {
                if (inForce != nullptr)
                {
                    *inForce = false;
                }
                return mech;
            }
        }
        return nullptr;
    }

    auto CompanyMechForceIndex(const MCLogistics& logistics, const MCLogMech& mech) -> int32_t
    {
        return logistics.ForceMechList->GetMechIndex(std::static_pointer_cast<const MCLogMech>(mech.shared_from_this()));
    }

    /// <summary>
    /// Rebuilds the deployment pane's blocks when the Briefing/Deployment screen is showing. A remote change to the force
    /// or to a mech's pilot arrives while a peer is on that screen, and the blocks it draws each frame must not outlive
    /// the mech or its pilot (a block of a pilotless mech once tried to load a portrait that does not exist).
    /// </summary>
    void RefreshDeploymentPaneIfShowing(MCLogistics& logistics)
    {
        if (logistics.BriefingScreen != nullptr && logistics.CurrentScreen().get() == logistics.BriefingScreen.get())
        {
            logistics.BriefingScreen->SetUpDeploy();
        }
    }

    /// <summary>
    /// Shows inventory tab <paramref name="tab"/> (0 mechs, 1 pilots, 2 components, 3 vehicles) again after a change
    /// that came from another player: only when this player is on a screen with the inventory (the Mech Bay or the
    /// shop) and looking at that tab, and without moving the list. The plain SetUp calls switch to the tab (and some
    /// scroll it to the top), which pulled a player's view away whenever someone else changed something.
    /// </summary>
    void RefreshInventoryTabForRemoteChange(MCLogistics& logistics, int32_t tab)
    {
        const std::shared_ptr<MCLogInvScreen> screen =
            logistics.CurrentScreen() != nullptr ? MCLogInvScreen::Of(*logistics.CurrentScreen()) : nullptr;

        if (screen == nullptr || logistics.CurrentInvTab != tab)
        {
            return;
        }

        switch (tab)
        {
            case 0:
                screen->SetUpMechInv(false, true);
                break;
            case 1:
                screen->SetUpPilotInv(false, true);
                break;
            case 2:
                screen->SetUpCompInv(false, true);
                break;
            default:
                screen->SetUpVhclInv(false, true);
                break;
        }
    }

    void RefreshCompanyMechForcePane(MCLogistics& logistics)
    {
        if (logistics.RepairScreen == nullptr || logistics.RepairScreen->UnitPane == nullptr)
        {
            return;
        }

        // Network roster changes can arrive while the Mech Bay is hidden. Rebuild the whole pane so a stale view
        // cannot retain an old row count, stale child parents, or stale pilot art when the screen is shown again.
        // The rebuild starts the list at the top; put it back where the player had it, or every pilot or force change
        // by anyone threw the Mech Bay's unit list back to its first row.
        const std::shared_ptr<MCScrollPane> unitPane = logistics.RepairScreen->UnitPane;
        const int32_t scrollOffset = unitPane->GetScrollOffset();
        logistics.RepairScreen->CreateVehiclePane();
        if (const std::shared_ptr<MCLogPort> rows = unitPane->Lport();
            scrollOffset > 0 && rows != nullptr && rows->Height() > 0)
        {
            unitPane->SetScrollPos(static_cast<float>(scrollOffset) / static_cast<float>(rows->Height()) * 100.0f);
        }
        // Port: the pilot list too, which showed a pilot another player had just taken as still free (in play,
        // 2026-11-20: the host put LYNX in a second mech 0.8 s after the guest's request took it). Not while a pilot
        // row is in hand: that row holds the grab, and its drop checks and rebuilds.
        if (logistics.CurrentInvTab == 1 && !MCPilotInventoryBlock::DragActive())
        {
            if (const std::shared_ptr<MCLogInvScreen> screen =
                    logistics.CurrentScreen() != nullptr ? MCLogInvScreen::Of(*logistics.CurrentScreen()) : nullptr;
                screen != nullptr)
            {
                screen->CreatePilotInvBlock();
                screen->SetUpPilotInv(false, true);
            }
        }
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: rebuilt co-op force pane forceMechs={} reserveMechs={} currentScreenIsMechBay={}",
            logistics.ForceMechList->GetMechCount(), logistics.MechList->GetMechCount(),
            logistics.CurrentScreen().get() == logistics.RepairScreen.get()));
        for (size_t index = 0; index < logistics.ForceMechList->Mechs.size(); ++index)
        {
            const std::shared_ptr<MCLogMech>& row = logistics.ForceMechList->Mechs[index];
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: force pane row index={} slot={} stableId={} profile={} ownerSlot={} ownerId={} "
                "pilot={} repairBlockAttached={}",
                index, row->RepairBlock->SlotIndex, row->CooperativeMechID, row->FileName, row->CooperativeOwnerSlot,
                row->CooperativeOwnerID, CampaignPilotCallsign(logistics, row->PilotIndex),
                !row->RepairBlock->Parent.expired()));
        }
    }

    /// <summary>
    /// The units this client's drop slots hold, by identity. The slots store each unit's index in the force list, and a
    /// force-list change that arrives from another player (the host moving a unit between the reserve and the force)
    /// reorders the list under them; remembering the units lets the indices be derived again afterwards.
    /// </summary>
    struct DeploySlotUnits
    {
        std::array<std::array<std::shared_ptr<MCLogMech>, MCLogistics::LanceSlots>, MCLogistics::NumLances> Mechs;
        std::array<std::array<std::shared_ptr<MCLogVehicle>, MCLogistics::LanceSlots>, MCLogistics::NumLances>
            Vehicles;
    };

    DeploySlotUnits RememberDeploySlotUnits(MCLogistics& logistics)
    {
        DeploySlotUnits units;

        for (size_t lance = 0; lance < MCLogistics::NumLances; ++lance)
        {
            for (size_t slot = 0; slot < MCLogistics::LanceSlots; ++slot)
            {
                const MCLogistics::DeploySlot& deploy = logistics.DeploySlots[lance][slot];

                if (deploy.Unit >= 0)
                {
                    logistics.ForceMechList->GetMechInfo(deploy.Unit, units.Mechs[lance][slot]);
                }
                else if (deploy.Vehicle >= 0)
                {
                    logistics.ForceVehicleList->GetVehicleInfo(deploy.Vehicle, units.Vehicles[lance][slot]);
                }
            }
        }

        return units;
    }

    /// <summary>
    /// Points every drop slot at its unit's new force-list index (a unit that is no longer in the force empties its
    /// slot). Without this a slot left holding an index past the end of the list crashed the briefing's tonnage sum.
    /// </summary>
    void RestoreDeploySlotUnits(MCLogistics& logistics, const DeploySlotUnits& units)
    {
        for (size_t lance = 0; lance < MCLogistics::NumLances; ++lance)
        {
            for (size_t slot = 0; slot < MCLogistics::LanceSlots; ++slot)
            {
                MCLogistics::DeploySlot& deploy = logistics.DeploySlots[lance][slot];

                if (units.Mechs[lance][slot] != nullptr)
                {
                    deploy.Unit = logistics.ForceMechList->GetMechIndex(units.Mechs[lance][slot]);
                }
                else if (units.Vehicles[lance][slot] != nullptr)
                {
                    deploy.Vehicle = logistics.ForceVehicleList->GetVehicleIndex(units.Vehicles[lance][slot]);
                }
            }
        }
    }

    bool ApplyCompanyMechForceAssignment(MCLogistics& logistics, const std::shared_ptr<MCLogMech>& mech,
                                         bool assignedToForce)
    {
        if (mech == nullptr || mech->Deployed)
        {
            return false;
        }

        const bool wasAssigned = mech->Assigned;
        if (wasAssigned == assignedToForce)
        {
            return true;
        }

        mech->Assigned = assignedToForce;
        const DeploySlotUnits slotUnits = RememberDeploySlotUnits(logistics);
        logistics.ReorderMechs();
        RestoreDeploySlotUnits(logistics, slotUnits);

        if (!assignedToForce && mech->RepairBlock != nullptr && !mech->RepairBlock->Parent.expired())
        {
            mech->RepairBlock->ParentObject()->RemoveChild(*mech->RepairBlock);
        }
        RefreshCompanyMechForcePane(logistics);
        RefreshDeploymentPaneIfShowing(logistics);

        if (logistics.CurrentScreen().get() == logistics.RepairScreen.get())
        {
            if (assignedToForce)
            {
                logistics.RepairScreen->SelectMech(mech);
            }
            else
            {
                if (logistics.RepairScreen->SelectedMech() == mech)
                {
                    logistics.RepairScreen->SelectMech(nullptr);
                }
                if (mech->InventoryBlock != nullptr)
                {
                    mech->InventoryBlock->DeleteDiagram();
                }
            }

            // This runs for a change another player made (the one who made it has already set Assigned): number the
            // reserve rows again, and show them only to someone who is looking at them, where they are.
            MCLogInvScreen::CreateMechInvBlock();
            RefreshInventoryTabForRemoteChange(logistics, 0);
        }
        return true;
    }

    bool EnsureCompanyMechInForce(MCLogistics& logistics, const std::shared_ptr<MCLogMech>& mech)
    {
        if (mech == nullptr || mech->Deployed)
        {
            return false;
        }
        if (CompanyMechForceIndex(logistics, *mech) >= 0)
        {
            return true;
        }
        return ApplyCompanyMechForceAssignment(logistics, mech, true);
    }

    /// <summary>The company vehicle with this unit ID (mechs and vehicles share one ID space), force first.</summary>
    std::shared_ptr<MCLogVehicle> FindCompanyVehicleByID(MCLogistics& logistics, uint32_t cooperativeUnitID)
    {
        if (cooperativeUnitID == 0)
        {
            return nullptr;
        }
        for (const auto* list : {logistics.ForceVehicleList.get(), logistics.VehicleList.get()})
        {
            if (list == nullptr)
            {
                continue;
            }
            for (const std::shared_ptr<MCLogVehicle>& vehicle : list->Vehicles)
            {
                if (vehicle->CooperativeMechID == cooperativeUnitID)
                {
                    return vehicle;
                }
            }
        }
        return nullptr;
    }

    /// <summary>
    /// Moves a company vehicle between the reserve and the force the way <see cref="ApplyCompanyMechForceAssignment"/>
    /// moves a mech, and rebuilds the Mech Bay rows so a peer that did not click shows it too.
    /// </summary>
    bool ApplyCompanyVehicleForceAssignment(MCLogistics& logistics, const std::shared_ptr<MCLogVehicle>& vehicle,
                                            bool assignedToForce)
    {
        if (vehicle == nullptr || vehicle->Deployed)
        {
            return false;
        }

        if (vehicle->Assigned == assignedToForce)
        {
            return true;
        }

        // A vehicle leaving the force gives its campaign pilot back to the roster first.
        if (!assignedToForce && vehicle->PilotIndex >= 0)
        {
            logistics.ReleaseVehiclePilot(logistics.ForceVehicleList->GetVehicleIndex(vehicle));
        }

        vehicle->Assigned = assignedToForce;
        const DeploySlotUnits slotUnits = RememberDeploySlotUnits(logistics);
        logistics.ReorderVehicles();
        RestoreDeploySlotUnits(logistics, slotUnits);

        if (!assignedToForce && vehicle->RepairBlock != nullptr && !vehicle->RepairBlock->Parent.expired())
        {
            vehicle->RepairBlock->ParentObject()->RemoveChild(*vehicle->RepairBlock);
        }
        RefreshCompanyMechForcePane(logistics);
        RefreshDeploymentPaneIfShowing(logistics);

        if (logistics.CurrentScreen().get() == logistics.RepairScreen.get())
        {
            if (assignedToForce)
            {
                logistics.RepairScreen->SelectVehicle(vehicle);
            }
            else if (logistics.RepairScreen->SelectedVehicle() == vehicle)
            {
                logistics.RepairScreen->ClearSelectedVehicle();
            }
            MCLogInvScreen::CreateVhclInvBlock();
            RefreshInventoryTabForRemoteChange(logistics, 3);
        }
        return true;
    }

    /// <summary>Takes the campaign pilot off force vehicle <paramref name="vehicleIndex"/> and back to the roster.</summary>
    bool DetachCampaignVehiclePilot(MCLogistics& logistics, int32_t vehicleIndex)
    {
        return logistics.ReleaseVehiclePilot(vehicleIndex);
    }

    bool DetachCampaignPilot(MCLogistics& logistics, int32_t mechIndex)
    {
        std::shared_ptr<MCLogMech> mech;
        if (logistics.ForceMechList->GetMechInfo(mechIndex, mech) != 0 || mech == nullptr || mech->PilotIndex < 0)
        {
            return mech != nullptr;
        }

        std::shared_ptr<MCLogWarrior> pilot;
        if (logistics.AssignedWarriorList->GetWarriorInfo(mech->PilotIndex, pilot) != 0 || pilot == nullptr)
        {
            return false;
        }

        const int32_t pilotIndex = mech->PilotIndex;
        pilot->Assigned = false;
        logistics.SetPilot(mechIndex, -1, false, true);
        logistics.ShiftPilots(pilotIndex, -1);
        logistics.ReorderWarriors();
        return true;
    }

    bool ApplyCampaignPilotAssignment(MCLogistics& logistics, uint16_t mechIndex, std::string_view callsign)
    {
        std::shared_ptr<MCLogMech> target;
        if (logistics.ForceMechList->GetMechInfo(mechIndex, target) != 0 || target == nullptr)
        {
            return false;
        }

        if (callsign.size() >= MCMPCampaignPilotMessage{}.Callsign.size())
        {
            return false;
        }

        std::shared_ptr<MCLogWarrior> requested = callsign.empty()
                                                       ? nullptr
                                                       : FindWarriorByCallsign(*logistics.AssignedWarriorList, callsign);
        bool requestedInReserve = false;
        if (!callsign.empty() && requested == nullptr)
        {
            requested = FindWarriorByCallsign(*logistics.WarriorList, callsign);
            requestedInReserve = requested != nullptr;
        }
        if (!callsign.empty() && requested == nullptr)
        {
            return false;
        }

        std::shared_ptr<MCLogWarrior> current;
        if (target->PilotIndex >= 0)
        {
            logistics.AssignedWarriorList->GetWarriorInfo(target->PilotIndex, current);
        }
        if ((!callsign.empty() && current != nullptr && current->Callsign == callsign) ||
            (callsign.empty() && current == nullptr && target->PilotIndex < 0))
        {
            return true;
        }

        // A pilot already assigned elsewhere cannot be duplicated across two mechs.
        if (!requestedInReserve && requested != nullptr && requested != current)
        {
            for (int32_t index = 0; index < logistics.ForceMechList->GetMechCount(); ++index)
            {
                std::shared_ptr<MCLogMech> other;
                logistics.ForceMechList->GetMechInfo(index, other);
                if (other == nullptr || other == target || other->PilotIndex < 0)
                {
                    continue;
                }
                std::shared_ptr<MCLogWarrior> otherPilot;
                if (logistics.AssignedWarriorList->GetWarriorInfo(other->PilotIndex, otherPilot) == 0 &&
                    otherPilot == requested)
                {
                    if (!DetachCampaignPilot(logistics, index))
                    {
                        return false;
                    }
                    requestedInReserve = true;
                    break;
                }
            }

            // Nor can a pilot crew a vehicle and a mech at once.
            if (!requestedInReserve)
            {
                for (int32_t index = 0; index < logistics.ForceVehicleList->GetVehicleCount(); ++index)
                {
                    std::shared_ptr<MCLogVehicle> other;
                    logistics.ForceVehicleList->GetVehicleInfo(index, other);
                    std::shared_ptr<MCLogWarrior> otherPilot;
                    if (other != nullptr && other->PilotIndex >= 0 &&
                        logistics.AssignedWarriorList->GetWarriorInfo(other->PilotIndex, otherPilot) == 0 &&
                        otherPilot == requested)
                    {
                        if (!DetachCampaignVehiclePilot(logistics, index))
                        {
                            return false;
                        }
                        requestedInReserve = true;
                        break;
                    }
                }
            }
        }

        if (!DetachCampaignPilot(logistics, mechIndex))
        {
            return false;
        }
        if (callsign.empty())
        {
            RefreshCompanyMechForcePane(logistics);
            return true;
        }

        if (requestedInReserve)
        {
            requested->Assigned = true;
            logistics.ReorderWarriors();
            const int32_t newPilotIndex = logistics.AssignedWarriorList->GetWarriorIndex(requested);
            if (newPilotIndex < 0)
            {
                return false;
            }
            logistics.ShiftPilots(newPilotIndex, 1);
        }

        const int32_t pilotIndex = logistics.AssignedWarriorList->GetWarriorIndex(requested);
        if (pilotIndex < 0)
        {
            return false;
        }
        logistics.SetPilot(mechIndex, pilotIndex, false, true);
        RefreshCompanyMechForcePane(logistics);
        return true;
    }

    /// <summary>
    /// True when the pilot named <paramref name="callsign"/> is crewing a company mech or vehicle that
    /// <paramref name="playerID"/> does not own. A request may take a pilot from a unit its sender owns, or from the
    /// reserve; it must never strip another player's unit.
    /// </summary>
    bool PilotCrewsAnotherPlayersUnit(const MCLogistics& logistics, std::string_view callsign, uint32_t playerID)
    {
        if (callsign.empty())
        {
            return false;
        }

        const auto crews = [&](int32_t pilotIndex)
        {
            std::shared_ptr<MCLogWarrior> pilot;
            return pilotIndex >= 0 && logistics.AssignedWarriorList->GetWarriorInfo(pilotIndex, pilot) == 0 &&
                   pilot != nullptr && pilot->Callsign == callsign;
        };

        for (const std::shared_ptr<MCLogMech>& mech : logistics.ForceMechList->Mechs)
        {
            if (mech != nullptr && crews(mech->PilotIndex) && mech->CooperativeOwnerID != playerID)
            {
                return true;
            }
        }
        for (const std::shared_ptr<MCLogVehicle>& vehicle : logistics.ForceVehicleList->Vehicles)
        {
            if (vehicle != nullptr && crews(vehicle->PilotIndex) && vehicle->CooperativeOwnerID != playerID)
            {
                return true;
            }
        }

        return false;
    }

    /// <summary>
    /// As <see cref="ApplyCampaignPilotAssignment"/> for force vehicle <paramref name="vehicleIndex"/> (only a vehicle that
    /// requires a campaign pilot takes one). A pilot crewing another mech or vehicle is taken off it first.
    /// </summary>
    bool ApplyCampaignVehiclePilotAssignment(MCLogistics& logistics, int32_t vehicleIndex, std::string_view callsign)
    {
        std::shared_ptr<MCLogVehicle> target;
        if (logistics.ForceVehicleList->GetVehicleInfo(vehicleIndex, target) != 0 || target == nullptr ||
            !target->RequiresCampaignPilot() || callsign.size() >= MCMPCampaignPilotMessage{}.Callsign.size())
        {
            return false;
        }

        std::shared_ptr<MCLogWarrior> requested = callsign.empty()
                                                       ? nullptr
                                                       : FindWarriorByCallsign(*logistics.AssignedWarriorList, callsign);
        bool requestedInReserve = false;
        if (!callsign.empty() && requested == nullptr)
        {
            requested = FindWarriorByCallsign(*logistics.WarriorList, callsign);
            requestedInReserve = requested != nullptr;
        }
        if (!callsign.empty() && requested == nullptr)
        {
            return false;
        }

        std::shared_ptr<MCLogWarrior> current;
        if (target->PilotIndex >= 0)
        {
            logistics.AssignedWarriorList->GetWarriorInfo(target->PilotIndex, current);
        }
        if ((!callsign.empty() && current != nullptr && current->Callsign == callsign) ||
            (callsign.empty() && current == nullptr && target->PilotIndex < 0))
        {
            return true;
        }

        // A pilot already crewing another unit is taken off it (one pilot, one unit, across mechs and vehicles).
        if (!requestedInReserve && requested != nullptr && requested != current)
        {
            for (int32_t index = 0; index < logistics.ForceMechList->GetMechCount() && !requestedInReserve; ++index)
            {
                std::shared_ptr<MCLogMech> other;
                logistics.ForceMechList->GetMechInfo(index, other);
                std::shared_ptr<MCLogWarrior> otherPilot;
                if (other != nullptr && other->PilotIndex >= 0 &&
                    logistics.AssignedWarriorList->GetWarriorInfo(other->PilotIndex, otherPilot) == 0 &&
                    otherPilot == requested)
                {
                    if (!DetachCampaignPilot(logistics, index))
                    {
                        return false;
                    }
                    requestedInReserve = true;
                }
            }
            for (int32_t index = 0; index < logistics.ForceVehicleList->GetVehicleCount() && !requestedInReserve;
                 ++index)
            {
                std::shared_ptr<MCLogVehicle> other;
                logistics.ForceVehicleList->GetVehicleInfo(index, other);
                std::shared_ptr<MCLogWarrior> otherPilot;
                if (other != nullptr && other != target && other->PilotIndex >= 0 &&
                    logistics.AssignedWarriorList->GetWarriorInfo(other->PilotIndex, otherPilot) == 0 &&
                    otherPilot == requested)
                {
                    if (!DetachCampaignVehiclePilot(logistics, index))
                    {
                        return false;
                    }
                    requestedInReserve = true;
                }
            }
        }

        if (!DetachCampaignVehiclePilot(logistics, vehicleIndex))
        {
            return false;
        }
        if (callsign.empty())
        {
            RefreshCompanyMechForcePane(logistics);
            return true;
        }

        if (requestedInReserve)
        {
            requested->Assigned = true;
            logistics.ReorderWarriors();
            const int32_t newPilotIndex = logistics.AssignedWarriorList->GetWarriorIndex(requested);
            if (newPilotIndex < 0)
            {
                return false;
            }
            logistics.ShiftPilots(newPilotIndex, 1);
        }

        const int32_t pilotIndex = logistics.AssignedWarriorList->GetWarriorIndex(requested);
        if (pilotIndex < 0)
        {
            return false;
        }
        logistics.SetVehiclePilot(vehicleIndex, pilotIndex, false, true);
        RefreshCompanyMechForcePane(logistics);
        return true;
    }
}

auto MCLogistics::SendAddMechMessage(MCLogMech& mech, int lance, int slot) const -> void
{
    if (!MultiplayerInitialized || MultiPlayer() == nullptr)
    {
        return;
    }

    const uint32_t homeGroup = MultiPlayer()->HomeTeamGroupID;
    Assert(homeGroup == MultiPlayer()->InnerSphereGroupID || homeGroup == MultiPlayer()->ClanGroupID, 0,
           "Local player is not on a team!");
    std::shared_ptr<MCLogWarrior> pilot;
    AssignedWarriorList->GetWarriorInfo(mech.PilotIndex, pilot);
    MCDeployForce force;
    force.IsMech = true;
    force.ClanSide = homeGroup != MultiPlayer()->InnerSphereGroupID;
    force.NameVariant = mech.NameVariant < 4 ? static_cast<uint8_t>(mech.NameVariant & 3) : 0;
    force.Lance = SlotBits(lance);
    force.Slot = SlotBits(slot);
    if (MultiPlayer()->CooperativeCampaign)
    {
        // The mech goes by its permanent ID, not its place in the force list.
        const uint16_t unitId = UnitWireID(mech);
        const int32_t unitIndex = UnitPositionByID(*this, unitId);
        if (unitId == 0 || unitIndex < 0)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: campaign mech {} has no unit ID or is not in the shared force list; deploy not sent",
                mech.FileName));
            return;
        }
        LogCampaignDeploy("MCLogistics: sending campaign deploy unitId=%u player=%u slot=%d:%d resolved=%s", unitId,
                          MultiPlayer()->SessionManager->MyPlayer()->Id, lance, slot,
                          CampaignUnitIdentity(*this, static_cast<size_t>(unitIndex)).c_str());
        if (!SendCooperativeUnitProfile(mech, true))
        {
            return;
        }
        force.CampaignUnit = true;
        force.CampaignUnitIndex = unitId;
    }
    else
    {
        force.NameIndex = static_cast<uint8_t>(mech.NameIndex);
        force.PilotNameIndex = static_cast<uint8_t>(pilot->NameIndex);
        force.Items = DeployItems(*mech.Inventory);
    }
    std::vector<uint8_t> message = PackDeployForce(force);
    ClearReadyAfterHostDeploymentChange();
    SendToAll(message);
}

auto MCLogistics::SendAddVehicleMessage(MCLogVehicle& vehicle, int lance, int slot) const -> void
{
    if (!MultiplayerInitialized || MultiPlayer() == nullptr)
    {
        return;
    }

    MCDeployForce force;
    force.ClanSide = MultiPlayer()->HomeTeamGroupID != MultiPlayer()->InnerSphereGroupID;
    force.Lance = SlotBits(lance);
    force.Slot = SlotBits(slot);
    if (MultiPlayer()->CooperativeCampaign)
    {
        // The vehicle goes by its permanent ID, not its place in the force list.
        const uint16_t unitId = UnitWireID(vehicle);
        const int32_t unitIndex = UnitPositionByID(*this, unitId);
        if (unitId == 0 || unitIndex < ForceMechList->GetMechCount())
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: campaign vehicle {} has no unit ID or is not in the shared force list; deploy not sent",
                vehicle.FileName));
            return;
        }
        LogCampaignDeploy("MCLogistics: sending campaign deploy unitId=%u player=%u slot=%d:%d resolved=%s", unitId,
                          MultiPlayer()->SessionManager->MyPlayer()->Id, lance, slot,
                          CampaignUnitIdentity(*this, static_cast<size_t>(unitIndex)).c_str());
        if (!SendCooperativeUnitProfile(vehicle, false))
        {
            return;
        }
        force.CampaignUnit = true;
        force.CampaignUnitIndex = unitId;
    }
    else
    {
        force.NameIndex = static_cast<uint8_t>(vehicle.NameIndex);
        force.Items = DeployItems(*vehicle.Inventory);
    }
    std::vector<uint8_t> message = PackDeployForce(force);
    ClearReadyAfterHostDeploymentChange();
    SendToAll(message);
}

auto MCLogistics::ApplyCooperativeUnitOwner(uint16_t unitIndex, uint32_t ownerId) -> bool
{
    if (MultiPlayer() == nullptr || !MultiPlayer()->CooperativeCampaign ||
        unitIndex >= ForceMechList->Mechs.size() + ForceVehicleList->Vehicles.size())
    {
        return false;
    }

    const std::vector<uint32_t> teammates =
        MultiPlayer()->Match.TeamPlayerIds(true, MultiPlayer()->SessionManager->MyPlayer()->Id);
    if (std::ranges::find(teammates, ownerId) == teammates.end())
    {
        return false;
    }

    // The host keeps the whole shared force local so it can reassign units. A guest can only handle blocks for the
    // player who owns them; update this alongside the cooperative owner so a newly assigned guest can pick up a unit.
    const bool localPart = MultiPlayer()->IsHost || ownerId == MultiPlayer()->SessionManager->MyPlayer()->Id;
    uint32_t previousOwnerId = 0;
    int32_t pilotIndex = -1;
    std::string unitName;

    if (unitIndex < ForceMechList->Mechs.size())
    {
        const std::shared_ptr<MCLogMech>& mech = ForceMechList->Mechs[unitIndex];
        if (mech->Deployed)
        {
            return false;
        }
        previousOwnerId = mech->CooperativeOwnerID;
        pilotIndex = mech->PilotIndex;
        unitName = mech->FileName;
        mech->CooperativeOwnerID = ownerId;
        const auto owner = std::ranges::find(teammates, ownerId);
        mech->CooperativeOwnerSlot = static_cast<uint32_t>(owner - teammates.begin());
        mech->LocalPart = localPart;
    }
    else
    {
        const std::shared_ptr<MCLogVehicle>& vehicle =
            ForceVehicleList->Vehicles[unitIndex - ForceMechList->Mechs.size()];
        if (vehicle->Deployed)
        {
            return false;
        }
        previousOwnerId = vehicle->CooperativeOwnerID;
        unitName = vehicle->FileName;
        vehicle->CooperativeOwnerID = ownerId;
        const auto owner = std::ranges::find(teammates, ownerId);
        vehicle->CooperativeOwnerSlot = static_cast<uint32_t>(owner - teammates.begin());
        vehicle->LocalPart = localPart;
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: unit owner update unit={} profile={} owner={} -> {} ownerSlot={} pilotIndex={} pilot={}",
        unitIndex, unitName, previousOwnerId, ownerId,
        unitIndex < ForceMechList->Mechs.size()
            ? ForceMechList->Mechs[unitIndex]->CooperativeOwnerSlot
            : ForceVehicleList->Vehicles[unitIndex - ForceMechList->Mechs.size()]->CooperativeOwnerSlot,
        pilotIndex, CampaignPilotCallsign(*this, pilotIndex)));

    if (BriefingScreen != nullptr && CurrentScreen() == BriefingScreen)
    {
        BriefingScreen->SetUpDeploy();
    }

    // Ownership affects the force that will launch. Clear the ready vote on every peer when the
    // authoritative ownership commit is applied, not just in the host's local copy.
    MultiPlayer()->PlayerCheckedIn.fill(0);

    if (!CooperativeCampaignSaveName.empty())
    {
        if (const int32_t result = SaveCampaign(CooperativeCampaignSaveName); result != 0)
        {
            SDL_Log("MCLogistics: could not persist co-op unit ownership in %s (error %d)",
                    CooperativeCampaignSaveName.c_str(), result);
        }
    }

    return true;
}

auto MCLogistics::CycleCooperativeUnitOwner(MCLogPart& part, std::optional<uint32_t> newOwnerId) -> bool
{
    if (MultiPlayer() == nullptr || !MultiPlayer()->CooperativeCampaign || !MultiPlayer()->IsHost || part.Deployed)
    {
        return false;
    }

    const std::vector<uint32_t> teammates =
        MultiPlayer()->Match.TeamPlayerIds(true, MultiPlayer()->SessionManager->MyPlayer()->Id);
    if (teammates.empty())
    {
        return false;
    }

    size_t unitIndex = 0;
    bool inForce = true;
    if (part.PartType == 1)
    {
        const auto& mech = static_cast<const MCLogMech&>(part);
        const int32_t index = ForceMechList->GetMechIndex(std::static_pointer_cast<const MCLogMech>(mech.shared_from_this()));
        if (index < 0)
        {
            inForce = false;
        }
        else
        {
            unitIndex = static_cast<size_t>(index);
        }
    }
    else
    {
        const auto& vehicle = static_cast<const MCLogVehicle&>(part);
        const int32_t index = ForceVehicleList->GetVehicleIndex(
            std::static_pointer_cast<const MCLogVehicle>(vehicle.shared_from_this()));
        if (index < 0)
        {
            inForce = false;
        }
        else
        {
            unitIndex = ForceMechList->Mechs.size() + static_cast<size_t>(index);
        }
    }

    const auto owner = std::ranges::find(teammates, part.CooperativeOwnerID);
    const size_t nextOwner = owner == teammates.end() ? 0 : (static_cast<size_t>(owner - teammates.begin()) + 1) % teammates.size();
    // The next teammate, unless the caller names the new owner (a departed player's units going to the host).
    const uint32_t ownerId = newOwnerId.value_or(teammates[nextOwner]);

    if (!inForce)
    {
        // A reserve unit: it has no force index, so the host changes its owner and names it by its permanent ID.
        if (part.CooperativeMechID == 0)
        {
            return false;
        }

        const uint32_t previousOwnerId = part.CooperativeOwnerID;
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: host reserve ownership commit begin stableId={} profile={} previousOwner={} newOwner={}",
            part.CooperativeMechID, part.FileName, previousOwnerId, ownerId));

        if (!ApplyCooperativeReserveUnitOwner(part.CooperativeMechID, ownerId))
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: host reserve ownership commit rejected stableId={} newOwner={} (unit invalid or deployed)",
                part.CooperativeMechID, ownerId));
            return false;
        }

        MCMPCampaignUnitOwnerMessage reserveMessage =
            MultiPlayer()->StartGuaranteedMessage<MCMPCampaignUnitOwnerMessage>(MCMPMessageType::CampaignUnitOwner);
        reserveMessage.UnitIndex = CampaignUnitOwnerReserveIndex;
        reserveMessage.CooperativeMechID = part.CooperativeMechID;
        reserveMessage.OwnerID = ownerId;
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: host reserve ownership commit sent stableId={} newOwner={}", part.CooperativeMechID, ownerId));
        MultiPlayer()->PutMessage(reserveMessage);
        MultiPlayer()->SessionManager->SendMessageToGroup(0, MultiPlayer()->Outgoing(sizeof(reserveMessage)));
        if (const std::shared_ptr<MCFidpPlayer> reservePlayer = MultiPlayer()->SessionManager->GetPlayer(ownerId);
            reservePlayer != nullptr)
        {
            Ticker->SetString(std::format("{} assigned to {}", part.FileName, reservePlayer->Name));
        }
        return true;
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: host ownership commit begin transmittedRef={} previousOwner={} newOwner={} resolvedBefore={}",
        unitIndex, part.CooperativeOwnerID, ownerId, CampaignUnitIdentity(*this, unitIndex)));

    if (!ApplyCooperativeUnitOwner(static_cast<uint16_t>(unitIndex), ownerId))
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: host ownership commit rejected transmittedRef={} newOwner={} (unit invalid or deployed)",
            unitIndex, ownerId));
        return false;
    }

    MCMPCampaignUnitOwnerMessage message = MultiPlayer()->StartGuaranteedMessage<MCMPCampaignUnitOwnerMessage>(
        MCMPMessageType::CampaignUnitOwner);
    // The unit is named by its permanent ID, mech or vehicle alike (the position stays for the logs); the guests find it
    // by the ID, whatever order their lists are in.
    message.UnitIndex = static_cast<uint16_t>(unitIndex);
    message.CooperativeMechID = part.CooperativeMechID;
    message.OwnerID = ownerId;
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: host ownership commit sent transmittedRef={} stableId={} newOwner={} resolvedAfter={}", unitIndex,
        message.CooperativeMechID, ownerId,
        CampaignUnitIdentity(*this, unitIndex)));
    MultiPlayer()->PutMessage(message);
    MultiPlayer()->SessionManager->SendMessageToGroup(0, MultiPlayer()->Outgoing(sizeof(message)));
    const std::shared_ptr<MCFidpPlayer> player = MultiPlayer()->SessionManager->GetPlayer(ownerId);
    if (player != nullptr)
    {
        Ticker->SetString(std::format("{} assigned to {}", part.FileName, player->Name));
    }
    return true;
}

auto MCLogistics::ApplyCooperativeReserveUnitOwner(uint32_t unitId, uint32_t ownerId) -> bool
{
    if (MultiPlayer() == nullptr || !MultiPlayer()->CooperativeCampaign || unitId == 0)
    {
        return false;
    }

    const std::vector<uint32_t> teammates =
        MultiPlayer()->Match.TeamPlayerIds(true, MultiPlayer()->SessionManager->MyPlayer()->Id);
    const auto owner = std::ranges::find(teammates, ownerId);
    if (owner == teammates.end())
    {
        return false;
    }

    std::shared_ptr<MCLogPart> part = FindCompanyMechByID(*this, unitId);
    const bool isMech = part != nullptr;
    if (!isMech)
    {
        part = FindCompanyVehicleByID(*this, unitId);
    }

    if (part == nullptr || part->Deployed)
    {
        return false;
    }

    // As for the force: the host keeps every unit local so it can reassign it, a guest handles only its own.
    const uint32_t previousOwnerId = part->CooperativeOwnerID;
    part->CooperativeOwnerID = ownerId;
    part->CooperativeOwnerSlot = static_cast<uint32_t>(owner - teammates.begin());
    part->LocalPart = MultiPlayer()->IsHost || ownerId == MultiPlayer()->SessionManager->MyPlayer()->Id;

    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: reserve unit owner update stableId={} profile={} owner={} -> {} ownerSlot={}", unitId,
        part->FileName, previousOwnerId, ownerId, part->CooperativeOwnerSlot));

    // Rebuild the reserve rows so the owner marker and the read-only state follow on a peer that did not click.
    if (RepairScreen != nullptr && CurrentScreen().get() == RepairScreen.get())
    {
        if (isMech)
        {
            MCLogInvScreen::CreateMechInvBlock();
            RefreshInventoryTabForRemoteChange(*this, 0);
        }
        else
        {
            MCLogInvScreen::CreateVhclInvBlock();
            RefreshInventoryTabForRemoteChange(*this, 3);
        }
    }

    if (!CooperativeCampaignSaveName.empty())
    {
        if (const int32_t result = SaveCampaign(CooperativeCampaignSaveName); result != 0)
        {
            SDL_Log("MCLogistics: could not persist co-op reserve unit ownership in %s (error %d)",
                    CooperativeCampaignSaveName.c_str(), result);
        }
    }

    return true;
}

auto MCLogistics::HandleCampaignUnitOwnerMessage(uint32_t playerID, std::span<const uint8_t> message) -> void
{
    if (MultiPlayer() == nullptr || !MultiPlayer()->CooperativeCampaign || playerID != MultiPlayer()->HostID ||
        message.size() < sizeof(MCMPCampaignUnitOwnerMessage))
    {
        return;
    }

    // A reserve unit's ownership does not change the force that will launch, so it leaves the ready votes alone.
    {
        MCMPCampaignUnitOwnerMessage reserve{};
        std::memcpy(&reserve, message.data(), sizeof(reserve));
        if (reserve.UnitIndex == CampaignUnitOwnerReserveIndex)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: guest reserve ownership commit received from={} stableId={} newOwner={}", playerID,
                reserve.CooperativeMechID, reserve.OwnerID));
            if (!ApplyCooperativeReserveUnitOwner(reserve.CooperativeMechID, reserve.OwnerID))
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP: guest reserve ownership commit rejected from={} stableId={} newOwner={} (unit missing, "
                    "deployed, or owner invalid)",
                    playerID, reserve.CooperativeMechID, reserve.OwnerID));
                return;
            }
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: guest reserve ownership commit applied stableId={} newOwner={}", reserve.CooperativeMechID,
                reserve.OwnerID));
            return;
        }
    }

    // The host's ownership commit invalidates the deployment vote even if this peer cannot resolve
    // the referenced unit. A stale ready vote must never let the host launch a roster this peer lacks.
    MultiPlayer()->PlayerCheckedIn.fill(0);

    MCMPCampaignUnitOwnerMessage owner{};
    std::memcpy(&owner, message.data(), sizeof(owner));
    uint16_t resolvedIndex = owner.UnitIndex;
    if (owner.CooperativeMechID != 0)
    {
        // Mechs and vehicles share one ID space, and the force holds mechs first, then vehicles.
        const int32_t forceIndex = UnitPositionByID(*this, owner.CooperativeMechID);
        if (forceIndex < 0 || forceIndex > std::numeric_limits<uint16_t>::max())
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: guest ownership commit rejected stableId={} transmittedRef={} newOwner={} (unit missing from force)",
                owner.CooperativeMechID, owner.UnitIndex, owner.OwnerID));
            return;
        }
        resolvedIndex = static_cast<uint16_t>(forceIndex);
    }
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: guest ownership commit received from={} transmittedRef={} stableId={} resolvedIndex={} newOwner={} "
        "resolvedBefore={}",
        playerID, owner.UnitIndex, owner.CooperativeMechID, resolvedIndex, owner.OwnerID,
        CampaignUnitIdentity(*this, resolvedIndex)));
    if (!ApplyCooperativeUnitOwner(resolvedIndex, owner.OwnerID))
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: guest ownership commit rejected from={} transmittedRef={} stableId={} resolvedIndex={} newOwner={} "
            "(unit missing, deployed, or owner invalid)",
            playerID, owner.UnitIndex, owner.CooperativeMechID, resolvedIndex, owner.OwnerID));
        return;
    }
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: guest ownership commit applied transmittedRef={} stableId={} resolvedIndex={} resolvedAfter={}",
        owner.UnitIndex, owner.CooperativeMechID, resolvedIndex, CampaignUnitIdentity(*this, resolvedIndex)));
}

auto MCLogistics::CanEditCooperativeUnit(const MCLogPart& part) const -> bool
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign)
    {
        return true;
    }

    // Every player, the host included, edits only the units assigned to them (the host can still reassign ownership
    // and apply authoritative updates through their own paths).
    return multiplayer->SessionManager != nullptr && multiplayer->SessionManager->MyPlayer() != nullptr &&
           MCMultiPlayer::CanEditCampaignUnit(multiplayer->SessionManager->MyPlayer()->Id, part.CooperativeOwnerID,
                                              multiplayer->IsHost);
}

auto MCLogistics::SyncCooperativeUnitProfile(MCLogPart& part) const -> bool
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign)
    {
        return true;
    }

    // The unit must be in the force (a reserve unit has no shared profile to send); the message names it by ID.
    const int32_t position = UnitPositionByID(*this, part.CooperativeMechID);
    if (position < 0)
    {
        return false;
    }
    return SendCooperativeUnitProfile(part, part.PartType == 1);
}

namespace
{
    /// <summary>
    /// Whether a host commit is the outcome of this client's own purchase request. Only guests send requests, so a
    /// commit with request ID 0 (the host's own purchase) is never this client's, whatever its origin slot says.
    /// </summary>
    bool CommitIsOwnPurchase(const MCMultiPlayer& multiplayer, const MCMPCampaignPurchaseMessage& commit)
    {
        if (commit.RequestID == 0 || multiplayer.SessionManager == nullptr)
        {
            return false;
        }

        const std::shared_ptr<MCFidpPlayer> localPlayer = multiplayer.SessionManager->MyPlayer();
        if (localPlayer == nullptr)
        {
            return false;
        }

        // Origin slots index the host's view of the guests (see HandleCampaignPurchaseRequest).
        const std::vector<uint32_t> teammates = multiplayer.Match.TeamPlayerIds(true, multiplayer.HostID);
        const auto self = std::ranges::find(teammates, localPlayer->Id);
        return self != teammates.end() && static_cast<uint8_t>(self - teammates.begin()) == commit.OriginSlot;
    }

    /// <summary>
    /// Applies a purchase to the local shop. <paramref name="announce"/> is whether this client is the purchaser, so it
    /// plays the purchase's confirmation line; every other client applies the same purchase silently.
    /// </summary>
    bool ApplyCampaignPurchase(MCLogistics& logistics, MCCampaignPurchaseKind kind, std::string_view itemKey,
                              int32_t quantity, bool requireFunds, bool announce)
    {
        if (quantity <= 0 || logistics.PurchaseDialog == nullptr)
        {
            return false;
        }

        const auto applyAtCost = [&](int32_t cost, const auto& apply) -> bool
        {
            const int64_t totalCost = static_cast<int64_t>(cost) * quantity;
            if (cost < 0 || totalCost > INT32_MAX || (requireFunds && totalCost > ResourcePoints))
            {
                return false;
            }

            const int32_t oldCost = logistics.PurchaseDialog->UnitCost;
            logistics.PurchaseDialog->UnitCost = cost;
            apply();
            logistics.PurchaseDialog->UnitCost = oldCost;
            return true;
        };

        switch (kind)
        {
            case MCCampaignPurchaseKind::Mech:
            {
                if (logistics.PurMechList == nullptr)
                {
                    return false;
                }

                for (const std::shared_ptr<MCPurMech>& mech : logistics.PurMechList->Mechs)
                {
                    for (size_t variant = 0; variant < mech->Variants.size(); ++variant)
                    {
                        MCPurMechData& data = *mech->Variants[variant];
                        if (data.FileName == itemKey && data.NumAvailable >= quantity && mech->Block != nullptr)
                        {
                            if (requireFunds && NumUnits() + quantity > MaxUnits)
                            {
                                return false;
                            }

                            mech->Block->CurVariant = static_cast<int32_t>(variant);
                            return applyAtCost(data.Cost, [&] { mech->Block->OnBuyConfirmed(-1, quantity); });
                        }
                    }
                }

                return false;
            }

            case MCCampaignPurchaseKind::Vehicle:
            {
                if (logistics.PurVehicleList == nullptr)
                {
                    return false;
                }

                for (const std::shared_ptr<MCPurVehicle>& vehicle : logistics.PurVehicleList->Vehicles)
                {
                    MCPurVehicleData& data = *vehicle->Data;
                    if (data.FileName == itemKey && StockAllows(data.NumAvailable, quantity) && vehicle->Block != nullptr)
                    {
                        if (requireFunds && NumUnits() + quantity > MaxUnits)
                        {
                            return false;
                        }

                        return applyAtCost(data.Cost, [&] { vehicle->Block->OnBuyConfirmed(-1, quantity); });
                    }
                }

                return false;
            }

            case MCCampaignPurchaseKind::Pilot:
            {
                if (quantity != 1 || logistics.PurPilotList == nullptr)
                {
                    return false;
                }

                for (const std::shared_ptr<MCPurPilotData>& pilot : logistics.PurPilotList->Pilots)
                {
                    if (pilot->FileName == itemKey && pilot->Status == MCPurPilotData::ForHire && pilot->Block != nullptr)
                    {
                        return applyAtCost(pilot->Cost, [&] { pilot->Block->OnHireConfirmed(-1, announce); });
                    }
                }

                return false;
            }

            case MCCampaignPurchaseKind::Component:
            {
                if (logistics.PurchaseComponents == nullptr)
                {
                    return false;
                }

                for (const std::shared_ptr<MCLogInventoryItem>& item : logistics.PurchaseComponents->Items)
                {
                    if (std::to_string(item->MasterID) == itemKey && item->Count >= quantity &&
                        item->PurchaseBlock != nullptr)
                    {
                        const int32_t cost = MasterComponentList[item->MasterID].ResourcePoints;
                        return applyAtCost(cost, [&] { item->PurchaseBlock->OnBuyConfirmed(-1, quantity); });
                    }
                }

                return false;
            }
        }

        return false;
    }
}

namespace
{
    /// <summary>
    /// Why the host's purchase handling would refuse (or has refused) a request: which of the shop objects it needs
    /// exist on this machine. The host applies a guest's purchase through the same row widgets a local click uses, so a
    /// missing dialog, list or row blocks it silently.
    /// </summary>
    std::string DescribePurchaseState(MCLogistics& logistics, MCCampaignPurchaseKind kind, std::string_view itemKey,
                                      int32_t quantity)
    {
        std::string state = std::format("dialogBuilt={} wallet={} units={}/{}", logistics.PurchaseDialog != nullptr,
                                        ResourcePoints, NumUnits(), MaxUnits);

        switch (kind)
        {
            case MCCampaignPurchaseKind::Mech:
            {
                state += std::format(" mechList={}", logistics.PurMechList != nullptr);
                if (logistics.PurMechList != nullptr)
                {
                    for (const std::shared_ptr<MCPurMech>& mech : logistics.PurMechList->Mechs)
                    {
                        for (const auto& data : mech->Variants)
                        {
                            if (data->FileName == itemKey)
                            {
                                state += std::format(" found=true available={} rowBlock={}", data->NumAvailable,
                                                     mech->Block != nullptr);
                                return state;
                            }
                        }
                    }
                }
                return state + " found=false";
            }

            case MCCampaignPurchaseKind::Vehicle:
            {
                state += std::format(" vehicleList={}", logistics.PurVehicleList != nullptr);
                if (logistics.PurVehicleList != nullptr)
                {
                    for (const std::shared_ptr<MCPurVehicle>& vehicle : logistics.PurVehicleList->Vehicles)
                    {
                        if (vehicle->Data->FileName == itemKey)
                        {
                            return state + std::format(" found=true available={} rowBlock={}",
                                                       vehicle->Data->NumAvailable, vehicle->Block != nullptr);
                        }
                    }
                }
                return state + " found=false";
            }

            case MCCampaignPurchaseKind::Pilot:
            {
                state += std::format(" pilotList={} quantity={}", logistics.PurPilotList != nullptr, quantity);
                if (logistics.PurPilotList != nullptr)
                {
                    for (const std::shared_ptr<MCPurPilotData>& pilot : logistics.PurPilotList->Pilots)
                    {
                        if (pilot->FileName == itemKey)
                        {
                            return state + std::format(" found=true forHire={} rowBlock={}",
                                                       pilot->Status == MCPurPilotData::ForHire, pilot->Block != nullptr);
                        }
                    }
                }
                return state + " found=false";
            }

            case MCCampaignPurchaseKind::Component:
            {
                state += std::format(" componentList={}", logistics.PurchaseComponents != nullptr);
                if (logistics.PurchaseComponents != nullptr)
                {
                    for (const std::shared_ptr<MCLogInventoryItem>& item : logistics.PurchaseComponents->Items)
                    {
                        if (std::to_string(item->MasterID) == itemKey)
                        {
                            return state + std::format(" found=true count={} rowBlock={}", item->Count,
                                                       item->PurchaseBlock != nullptr);
                        }
                    }
                }
                return state + " found=false";
            }
        }

        return state;
    }
}

auto MCLogistics::RequestCampaignPurchase(MCCampaignPurchaseKind kind, std::string_view itemKey,
                                          int32_t quantity) const -> bool
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || multiplayer->IsHost ||
        multiplayer->ApplyingCampaignPurchaseCommit)
    {
        return false;
    }

    if (!CampaignPurchaseAllowed(kind, false))
    {
        // Guests buy nothing (user decision 2026-12-01): the host buys, then assigns. OpenPurchaseDialog already
        // refuses a guest's buy; a confirmation that still gets here is consumed with no request.
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: guest purchase refused locally kind={} item={} quantity={} (only the host buys)",
            static_cast<int>(kind), itemKey, quantity));
        if (Ticker != nullptr)
        {
            Ticker->SetString("Only the host can buy. Ask the host to buy it for you.");
        }
        return true;
    }

    // A failed send still consumes the confirmation locally: never let a guest apply a purchase optimistically.
    const int32_t sent = multiplayer->SendCampaignPurchaseRequest(kind, itemKey, quantity);
    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: guest purchase request sent kind={} item={} quantity={} sendResult={}",
        static_cast<int>(kind), itemKey, quantity, sent));
    return true;
}

auto MCLogistics::BroadcastCampaignPurchase(MCCampaignPurchaseKind kind, std::string_view itemKey,
                                            int32_t quantity, uint32_t firstMechID,
                                            uint16_t mechIDCount) const -> void
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer != nullptr && multiplayer->CooperativeCampaign && multiplayer->IsHost)
    {
        multiplayer->SendCampaignPurchaseCommit(kind, itemKey, quantity, _ActiveCampaignPurchaseRequestID,
                                                _ActiveCampaignPurchaseOriginSlot, firstMechID, mechIDCount);
    }
}

auto MCLogistics::HandleCampaignPurchaseRequest(uint32_t playerID, std::span<const uint8_t> message) -> void
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || !multiplayer->IsHost ||
        playerID == multiplayer->HostID || message.size() < sizeof(MCMPCampaignPurchaseMessage))
    {
        return;
    }

    MCMPCampaignPurchaseMessage request{};
    std::memcpy(&request, message.data(), sizeof(request));
    const auto kind = static_cast<MCCampaignPurchaseKind>(request.Kind);
    const auto kindValue = static_cast<uint8_t>(kind);
    const auto terminator = std::ranges::find(request.ItemKey, '\0');
    if (request.RequestID == 0 || request.Quantity == 0 || kindValue > static_cast<uint8_t>(MCCampaignPurchaseKind::Component) ||
        terminator == request.ItemKey.begin() || terminator == request.ItemKey.end() || request.FirstMechID != 0 ||
        request.MechIDCount != 0)
    {
        return;
    }

    const auto lastRequest = _LastCampaignPurchaseRequestIds.find(playerID);
    if (lastRequest != _LastCampaignPurchaseRequestIds.end() && request.RequestID <= lastRequest->second)
    {
        return;
    }

    const std::string_view itemKey(request.ItemKey.data(), static_cast<size_t>(terminator - request.ItemKey.begin()));
    const std::vector<uint32_t> teammates = multiplayer->Match.TeamPlayerIds(true, multiplayer->HostID);
    const auto sender = std::ranges::find(teammates, playerID);
    if (sender == teammates.end())
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: host ignored purchase request from unknown player {} kind={} item={}", playerID,
            static_cast<int>(kind), itemKey));
        return;
    }

    if (!CampaignPurchaseAllowed(kind, false))
    {
        // The host buys everything; a guest's request is refused whatever its screen allowed (an older build's).
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: host refused guest purchase of kind={} from player {} item={} quantity={}",
            static_cast<int>(kind), playerID, itemKey, request.Quantity));
        multiplayer->SendCampaignPurchaseRejected(playerID, kind, request.RequestID);
        return;
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: host received guest purchase request from player {} slot={} kind={} item={} quantity={} {}",
        playerID, static_cast<size_t>(sender - teammates.begin()), static_cast<int>(kind), itemKey, request.Quantity,
        DescribePurchaseState(*this, kind, itemKey, static_cast<int32_t>(request.Quantity))));

    const uint32_t oldRequestID = _ActiveCampaignPurchaseRequestID;
    const uint8_t oldOriginSlot = _ActiveCampaignPurchaseOriginSlot;
    _ActiveCampaignPurchaseRequestID = request.RequestID;
    _ActiveCampaignPurchaseOriginSlot = static_cast<uint8_t>(sender - teammates.begin());
    // The guest is the purchaser and hears its own confirmation; the host applies the hire silently.
    const bool accepted = ApplyCampaignPurchase(*this, kind, itemKey, request.Quantity, true, false);
    _ActiveCampaignPurchaseRequestID = oldRequestID;
    _ActiveCampaignPurchaseOriginSlot = oldOriginSlot;
    _LastCampaignPurchaseRequestIds[playerID] = request.RequestID;
    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: host guest purchase request {} kind={} item={} quantity={}", accepted ? "accepted" : "rejected",
        static_cast<int>(kind), itemKey, request.Quantity));
    if (!accepted)
    {
        multiplayer->SendCampaignPurchaseRejected(playerID, kind, request.RequestID);
    }
}

auto MCLogistics::HandleCampaignPurchaseCommit(uint32_t playerID, std::span<const uint8_t> message) -> void
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || playerID != multiplayer->HostID ||
        multiplayer->IsHost || message.size() < sizeof(MCMPCampaignPurchaseMessage))
    {
        return;
    }

    MCMPCampaignPurchaseMessage commit{};
    std::memcpy(&commit, message.data(), sizeof(commit));
    const auto kind = static_cast<MCCampaignPurchaseKind>(commit.Kind);
    const auto terminator = std::ranges::find(commit.ItemKey, '\0');
    if (commit.Sequence == 0 || commit.Quantity == 0 ||
        static_cast<uint8_t>(kind) > static_cast<uint8_t>(MCCampaignPurchaseKind::Component) ||
        terminator == commit.ItemKey.begin() || terminator == commit.ItemKey.end() ||
        ((kind == MCCampaignPurchaseKind::Mech || kind == MCCampaignPurchaseKind::Vehicle) &&
         (commit.FirstMechID == 0 || commit.MechIDCount != commit.Quantity ||
          commit.FirstMechID > UINT32_MAX - commit.MechIDCount)) ||
        (kind != MCCampaignPurchaseKind::Mech && kind != MCCampaignPurchaseKind::Vehicle &&
         (commit.FirstMechID != 0 || commit.MechIDCount != 0)))
    {
        return;
    }

    uint32_t expectedSequence = multiplayer->LastCampaignPurchaseSequence + 1;
    if (expectedSequence == 0)
    {
        ++expectedSequence;
    }
    if (commit.Sequence != expectedSequence || commit.OriginSlot >= MCLogistics::SidePlayers)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: guest dropped purchase commit sequence={} expected={} originSlot={} kind={}",
            commit.Sequence, expectedSequence, commit.OriginSlot, static_cast<int>(kind)));
        return;
    }

    const std::string_view itemKey(commit.ItemKey.data(), static_cast<size_t>(terminator - commit.ItemKey.begin()));
    multiplayer->ApplyingCampaignPurchaseCommit = true;
    const bool announce = CommitIsOwnPurchase(*multiplayer, commit);
    bool applied = ApplyCampaignPurchase(*this, kind, itemKey, commit.Quantity, false, announce);
    if (applied && kind == MCCampaignPurchaseKind::Mech)
    {
        applied = ApplyCooperativePurchaseMechIds(itemKey, commit.FirstMechID, commit.MechIDCount);
    }
    else if (applied && kind == MCCampaignPurchaseKind::Vehicle)
    {
        applied = ApplyCooperativePurchaseVehicleIds(itemKey, commit.FirstMechID, commit.MechIDCount);
    }
    multiplayer->ApplyingCampaignPurchaseCommit = false;
    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: guest purchase commit {} sequence={} originSlot={} kind={} item={} quantity={} wallet={} "
        "announce={}",
        applied ? "applied" : "failed", commit.Sequence, commit.OriginSlot, static_cast<int>(kind), itemKey,
        commit.Quantity, ResourcePoints, announce ? 1 : 0));
    if (applied)
    {
        multiplayer->LastCampaignPurchaseSequence = commit.Sequence;
    }
}

auto MCLogistics::HandleCampaignPurchaseRejected(uint32_t playerID, std::span<const uint8_t> message) const -> void
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || multiplayer->IsHost ||
        playerID != multiplayer->HostID || message.size() < sizeof(MCMPCampaignPurchaseMessage))
    {
        return;
    }

    MCMPCampaignPurchaseMessage rejection{};
    std::memcpy(&rejection, message.data(), sizeof(rejection));
    if (rejection.RequestID == 0 || rejection.RequestID > multiplayer->CampaignPurchaseRequestID ||
        rejection.Kind > static_cast<uint8_t>(MCCampaignPurchaseKind::Component) || Ticker == nullptr)
    {
        return;
    }

    LogCooperativeCampaignDiagnostic(std::format("MCLogistics: guest purchase request {} rejected by the host kind={}",
                                                 rejection.RequestID, static_cast<int>(rejection.Kind)));
    if (!CampaignPurchaseAllowed(static_cast<MCCampaignPurchaseKind>(rejection.Kind), false))
    {
        Ticker->SetString("Only the host can buy. Ask the host to buy it for you.");
        return;
    }

    Ticker->SetString("The host could not complete that purchase because the shared funds, stock, or unit limit changed.");
}

auto MCLogistics::CanSellCooperatively() const -> bool
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    return multiplayer == nullptr || !multiplayer->CooperativeCampaign || CampaignSaleAllowed(multiplayer->IsHost);
}

auto MCLogistics::BroadcastCampaignSale(MCCampaignPurchaseKind kind, uint32_t unitID, uint8_t masterID,
                                        uint16_t quantity, std::string_view callsign) const -> void
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || !multiplayer->IsHost)
    {
        return;
    }

    const int32_t sent = multiplayer->SendCampaignSaleCommit(kind, unitID, masterID, quantity, callsign, ResourcePoints);
    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: host sale committed kind={} unitId={} masterId={} quantity={} pilot={} wallet={} sendResult={}",
        static_cast<int>(kind), unitID, masterID, quantity, callsign, ResourcePoints, sent));
}

auto MCLogistics::HandleCampaignSaleCommit(uint32_t playerID, std::span<const uint8_t> message) -> void
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || multiplayer->IsHost ||
        playerID != multiplayer->HostID || message.size() != sizeof(MCMPCampaignSaleMessage))
    {
        return;
    }

    MCMPCampaignSaleMessage sale{};
    std::memcpy(&sale, message.data(), sizeof(sale));
    const auto kind = static_cast<MCCampaignPurchaseKind>(sale.Kind);
    const auto terminator = std::ranges::find(sale.Callsign, '\0');
    if (sale.Kind > static_cast<uint8_t>(MCCampaignPurchaseKind::Component) || sale.Quantity == 0 ||
        terminator == sale.Callsign.end())
    {
        return;
    }

    bool applied = false;
    switch (kind)
    {
        case MCCampaignPurchaseKind::Mech:
        {
            bool inForce = false;
            const std::shared_ptr<MCLogMech> mech = FindCompanyMechByID(*this, sale.UnitID, &inForce);
            if (mech == nullptr || mech->Deployed)
            {
                break;
            }

            MCMechInventoryBlock::ReturnComponentsToSpares(*mech);
            if (mech->RepairBlock != nullptr && !mech->RepairBlock->Parent.expired())
            {
                mech->RepairBlock->ParentObject()->RemoveChild(*mech->RepairBlock);
            }
            if (RepairScreen != nullptr && RepairScreen->SelectedMech() == mech)
            {
                RepairScreen->SelectMech(nullptr);
            }
            applied = (inForce ? ForceMechList : MechList)->RemoveMech(*mech) == 0;
            ReorderMechs();
            // The host sold it: the rows are numbered again, and shown again only to a guest who is looking at them
            // (the SetUp calls used here before switched a guest's inventory tab to the kind that was sold).
            MCLogInvScreen::CreateCompInvBlock();
            MCLogInvScreen::CreateMechInvBlock();
            RefreshInventoryTabForRemoteChange(*this, 0);
            RefreshInventoryTabForRemoteChange(*this, 2);
            if (inForce)
            {
                RefreshCompanyMechForcePane(*this);
            }
            break;
        }

        case MCCampaignPurchaseKind::Vehicle:
        {
            const std::shared_ptr<MCLogVehicle> vehicle = FindCompanyVehicleByID(*this, sale.UnitID);
            if (vehicle == nullptr || vehicle->Deployed)
            {
                break;
            }

            const bool inForce = ForceVehicleList->GetVehicleIndex(vehicle) >= 0;
            if (vehicle->RepairBlock != nullptr && !vehicle->RepairBlock->Parent.expired())
            {
                vehicle->RepairBlock->ParentObject()->RemoveChild(*vehicle->RepairBlock);
            }
            if (RepairScreen != nullptr && RepairScreen->SelectedVehicle() == vehicle)
            {
                RepairScreen->ClearSelectedVehicle();
            }
            applied = (inForce ? ForceVehicleList : VehicleList)->RemoveVehicle(*vehicle) == 0;
            ReorderVehicles();
            MCLogInvScreen::CreateVhclInvBlock();
            RefreshInventoryTabForRemoteChange(*this, 3);
            if (inForce)
            {
                RefreshCompanyMechForcePane(*this);
            }
            break;
        }

        case MCCampaignPurchaseKind::Pilot:
        {
            const std::string callsign(sale.Callsign.data(), static_cast<size_t>(terminator - sale.Callsign.begin()));
            const std::shared_ptr<MCLogWarrior> warrior = FindWarriorByCallsign(*WarriorList, callsign);
            if (warrior == nullptr)
            {
                // Only a reserve pilot can be sold (one on a mech is in the assigned list).
                break;
            }

            warrior->Sold = true;
            PurPilotList->SetPilotStatus(warrior->DescIndex, MCPurPilotData::SoldBack);
            applied = WarriorList->RemoveWarrior(static_cast<uint8_t>(warrior->Id)) == 0;
            ReorderWarriors();
            PurchaseScreen->CreatePilotInvBlock();
            RefreshInventoryTabForRemoteChange(*this, 1);
            break;
        }

        case MCCampaignPurchaseKind::Component:
        {
            MCInventoryList& spares = *ComponentInventory;
            const std::shared_ptr<MCLogInventoryItem> item = spares.GetItemInfo(spares.GetIndexFromMasterID(sale.MasterID));
            if (item == nullptr || item->Count < sale.Quantity)
            {
                break;
            }

            item->Count -= sale.Quantity;
            if (item->Count == 0)
            {
                MCLogInvScreen::CreateCompInvBlock();
                RefreshInventoryTabForRemoteChange(*this, 2);
            }
            else if (item->InventoryBlock != nullptr)
            {
                item->InventoryBlock->DrawBackground();
            }
            applied = true;
            break;
        }
    }

    if (applied)
    {
        ResourcePoints = sale.WalletAfter;
        multiplayer->PlayerCheckedIn.fill(0);
    }
    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: host sale {} kind={} unitId={} masterId={} quantity={} wallet={}", applied ? "applied" : "failed",
        static_cast<int>(kind), sale.UnitID, sale.MasterID, sale.Quantity, ResourcePoints));
}

auto MCLogistics::HandleCampaignUnitProfileRequest(uint32_t playerID, std::span<const uint8_t> message) -> void
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || !multiplayer->IsHost ||
        playerID == multiplayer->HostID || message.size() < sizeof(MCMPUnitProfileMessage))
    {
        return;
    }

    MCMPUnitProfileMessage request{};
    std::memcpy(&request, message.data(), sizeof(request));
    const size_t headerSize = sizeof(request);
    if (request.ProfileSize == 0 || message.size() != headerSize + request.ProfileSize || request.IsMech > 1 ||
        request.Rejected != 0)
    {
        return;
    }

    const size_t mechCount = ForceMechList->Mechs.size();
    MCLogPart* part = nullptr;
    // The request names the unit by its permanent ID (see UnitWireID).
    const int32_t position = UnitPositionByID(*this, request.UnitIndex);
    if (position < 0)
    {
        return;
    }
    if (request.IsMech != 0)
    {
        if (static_cast<size_t>(position) >= mechCount)
        {
            return;
        }
        part = ForceMechList->Mechs[static_cast<size_t>(position)].get();
    }
    else
    {
        if (static_cast<size_t>(position) < mechCount)
        {
            return;
        }
        part = ForceVehicleList->Vehicles[static_cast<size_t>(position) - mechCount].get();
    }

    if (part == nullptr || part->CooperativeOwnerID != playerID)
    {
        return;
    }

    const int32_t pilotIndex = request.IsMech != 0 ? static_cast<MCLogMech*>(part)->PilotIndex : -1;
    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: refit request received unit={} profile={} owner={} ownerSlot={} pilotIndex={} pilot={} "
        "revision={} hostRevision={} wallet={}",
        request.UnitIndex, part->FileName, part->CooperativeOwnerID, part->CooperativeOwnerSlot, pilotIndex,
        CampaignPilotCallsign(*this, pilotIndex), request.CampaignRevision,
        multiplayer->CooperativeCampaignRevision, request.SharedResourcePoints));

    if (request.CampaignRevision != multiplayer->CooperativeCampaignRevision)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: rejected stale refit request unit={} owner={} revision={} host-revision={}",
            request.UnitIndex, playerID, request.CampaignRevision, multiplayer->CooperativeCampaignRevision));
        SendCooperativeUnitProfile(*part, request.IsMech != 0, true);
        return;
    }

    const std::span<const uint8_t> profileBytes = message.subspan(headerSize, request.ProfileSize);
    if (!ApplyCampaignUnitProfile(*this, request, profileBytes, true))
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: rejected refit profile for unit {} from owner {} (wallet {}, host wallet {})",
            request.UnitIndex, playerID, request.SharedResourcePoints, ResourcePoints));
        if (part != nullptr)
        {
            SendCooperativeUnitProfile(*part, request.IsMech != 0, true);
        }
        return;
    }

    InvalidateCooperativePlayerReadiness(*multiplayer, playerID);

    if (multiplayer->SendCampaignUnitProfileCommit(request.UnitIndex, request.IsMech != 0, ResourcePoints,
                                                   profileBytes) != 0)
    {
        LogCooperativeCampaignDiagnostic("MCLogistics: failed to broadcast validated refit profile");
    }
    else
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: accepted refit profile for unit {} from owner {} (shared wallet {})", request.UnitIndex,
            playerID, ResourcePoints));
    }
}

auto MCLogistics::HandleCampaignUnitProfileCommit(uint32_t playerID, std::span<const uint8_t> message) -> void
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || multiplayer->IsHost ||
        playerID != multiplayer->HostID || message.size() < sizeof(MCMPUnitProfileMessage))
    {
        return;
    }

    MCMPUnitProfileMessage commit{};
    std::memcpy(&commit, message.data(), sizeof(commit));
    const size_t headerSize = sizeof(commit);
    if (commit.ProfileSize == 0 || message.size() != headerSize + commit.ProfileSize || commit.IsMech > 1 ||
        commit.Rejected > 1)
    {
        return;
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: received complete host refit commit player={} unit={} mech={} bytes={} wallet={}", playerID,
        commit.UnitIndex, commit.IsMech, commit.ProfileSize, commit.SharedResourcePoints));

    // The host's word on one of this player's own units, accepted or refused, answers one of its requests.
    if (IsLocalPlayersUnit(*this, commit.UnitIndex, commit.IsMech != 0))
    {
        PendingUnitRequests().Answered();
    }
    if (commit.Rejected != 0)
    {
        if (commit.CampaignRevision < multiplayer->CooperativeCampaignRevision)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: ignored rollback profile with stale campaign revision {} (current {})",
                commit.CampaignRevision, multiplayer->CooperativeCampaignRevision));
            return;
        }
    }
    else if (commit.CampaignRevision != multiplayer->CooperativeCampaignRevision + 1)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: ignored profile commit with unexpected campaign revision {} (current {})",
            commit.CampaignRevision, multiplayer->CooperativeCampaignRevision));
        return;
    }

    const std::span<const uint8_t> profileBytes = message.subspan(headerSize, commit.ProfileSize);
    if (!ApplyCampaignUnitProfile(*this, commit, profileBytes, false))
    {
        LogCooperativeCampaignDiagnostic(
            std::format("MCLogistics: could not apply host refit profile for unit {}", commit.UnitIndex));
        return;
    }

    if (commit.Rejected != 0 && Ticker != nullptr)
    {
        Ticker->SetString("The host rejected that refit because the shared stock or funds changed. The unit was reset.");
    }
    multiplayer->CooperativeCampaignRevision = commit.CampaignRevision;
    RecordConfirmedUnitProfile(*this, commit.UnitIndex, commit.IsMech != 0);
    LogCooperativeCampaignDiagnostic(std::format("MCLogistics: applied {}refit profile for unit {} (shared wallet {})",
                                                  commit.Rejected != 0 ? "rollback " : "", commit.UnitIndex,
                                                  ResourcePoints));
}

auto MCLogistics::SyncCooperativeCampaignUnitProfiles() const -> bool
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign)
    {
        return true;
    }

    if (multiplayer->SessionManager == nullptr || multiplayer->SessionManager->MyPlayer() == nullptr)
    {
        return false;
    }

    // A guest sends only the units the host has not already confirmed as they are now, each request stamped one
    // revision after the one before it (the host raises its revision for every profile it accepts); the host's own
    // units are all sent, as before.
    const uint32_t localPlayerID = multiplayer->SessionManager->MyPlayer()->Id;
    uint32_t sentCount = 0;
    uint32_t unchangedCount = 0;
    for (int32_t index = 0; index < ForceMechList->GetMechCount(); index++)
    {
        MCLogMech& mech = *ForceMechList->Mechs[index];
        bool skipped = false;
        if (mech.CooperativeOwnerID == localPlayerID)
        {
            if (!SendCooperativeUnitProfile(mech, true, false, sentCount, true, &skipped))
            {
                return false;
            }
            (skipped ? unchangedCount : sentCount)++;
        }
    }

    for (int32_t index = 0; index < ForceVehicleList->GetVehicleCount(); index++)
    {
        MCLogVehicle& vehicle = *ForceVehicleList->Vehicles[index];
        bool skipped = false;
        if (vehicle.CooperativeOwnerID == localPlayerID)
        {
            if (!SendCooperativeUnitProfile(vehicle, false, false, sentCount, true, &skipped))
            {
                return false;
            }
            (skipped ? unchangedCount : sentCount)++;
        }
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: synchronized locally owned force profiles before ready-up (sent {}, unchanged {})", sentCount,
        unchangedCount));
    return true;
}

auto MCLogistics::SyncCooperativeMechForceAssignment(MCLogMech& mech, bool assignedToForce) const -> bool
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign)
    {
        return true;
    }
    if (mech.CooperativeMechID == 0 || multiplayer->SessionManager == nullptr ||
        multiplayer->SessionManager->MyPlayer() == nullptr)
    {
        LogCooperativeCampaignDiagnostic(
            "MCLogistics: cannot synchronize company mech assignment without a stable mech ID");
        return false;
    }

    const std::shared_ptr<MCLogMech> shared = mech.SharedAs<MCLogMech>();
    int32_t index = ForceMechList->GetMechIndex(std::static_pointer_cast<const MCLogMech>(shared));
    if (index < 0)
    {
        index = MechList->GetMechIndex(std::static_pointer_cast<const MCLogMech>(shared));
    }
    if (index < 0 || index > std::numeric_limits<uint16_t>::max())
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: cannot synchronize company mech assignment stableId={} profile={} (not in force or reserve)",
            mech.CooperativeMechID, mech.FileName));
        return false;
    }

    const int32_t sent = multiplayer->IsHost
                             ? multiplayer->SendCampaignMechAssignmentCommit(static_cast<uint16_t>(index),
                                                                             mech.CooperativeMechID,
                                                                             assignedToForce)
                             : multiplayer->SendCampaignMechAssignmentRequest(static_cast<uint16_t>(index),
                                                                              mech.CooperativeMechID,
                                                                              assignedToForce);
    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: {} company mech force assignment stableId={} transmittedIndex={} profile={} ownerSlot={} "
        "assignedToForce={} sendResult={}",
        multiplayer->IsHost ? "sent host commit for" : "requested", mech.CooperativeMechID, index, mech.FileName,
        mech.CooperativeOwnerSlot, assignedToForce, sent));
    return sent == 0;
}

auto MCLogistics::SyncCooperativeVehicleForceAssignment(MCLogVehicle& vehicle, bool assignedToForce) const -> bool
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign)
    {
        return true;
    }
    if (vehicle.CooperativeMechID == 0 || multiplayer->SessionManager == nullptr ||
        multiplayer->SessionManager->MyPlayer() == nullptr)
    {
        LogCooperativeCampaignDiagnostic(
            "MCLogistics: cannot synchronize company vehicle assignment without a stable unit ID");
        return false;
    }

    const std::shared_ptr<MCLogVehicle> shared = vehicle.SharedAs<MCLogVehicle>();
    int32_t index = ForceVehicleList->GetVehicleIndex(std::static_pointer_cast<const MCLogVehicle>(shared));
    if (index < 0)
    {
        index = VehicleList->GetVehicleIndex(std::static_pointer_cast<const MCLogVehicle>(shared));
    }
    if (index < 0 || index > std::numeric_limits<uint16_t>::max())
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: cannot synchronize company vehicle assignment stableId={} profile={} (not in force or reserve)",
            vehicle.CooperativeMechID, vehicle.FileName));
        return false;
    }

    const int32_t sent = multiplayer->IsHost
                             ? multiplayer->SendCampaignMechAssignmentCommit(static_cast<uint16_t>(index),
                                                                             vehicle.CooperativeMechID, assignedToForce)
                             : multiplayer->SendCampaignMechAssignmentRequest(static_cast<uint16_t>(index),
                                                                              vehicle.CooperativeMechID,
                                                                              assignedToForce);
    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: {} company vehicle force assignment stableId={} transmittedIndex={} profile={} ownerSlot={} "
        "assignedToForce={} sendResult={}",
        multiplayer->IsHost ? "sent host commit for" : "requested", vehicle.CooperativeMechID, index, vehicle.FileName,
        vehicle.CooperativeOwnerSlot, assignedToForce, sent));
    return sent == 0;
}

auto MCLogistics::HandleCampaignMechAssignmentRequest(uint32_t playerID, std::span<const uint8_t> message) -> void
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || !multiplayer->IsHost ||
        playerID == multiplayer->HostID || message.size() != sizeof(MCMPCampaignMechAssignmentMessage))
    {
        return;
    }

    MCMPCampaignMechAssignmentMessage request{};
    std::memcpy(&request, message.data(), sizeof(request));
    std::shared_ptr<MCLogMech> mech = FindCompanyMechByID(*this, request.CooperativeMechID);
    if (mech == nullptr)
    {
        // Company vehicles share the unit ID space and the reserve/force message.
        if (const std::shared_ptr<MCLogVehicle> vehicle = FindCompanyVehicleByID(*this, request.CooperativeMechID))
        {
            const bool valid = request.AssignedToForce <= 1 && request.Rejected == 0 &&
                               vehicle->CooperativeOwnerID == playerID;
            const bool applied =
                valid && ApplyCompanyVehicleForceAssignment(*this, vehicle, request.AssignedToForce != 0);
            const int32_t forceIndex = ForceVehicleList->GetVehicleIndex(std::static_pointer_cast<const MCLogVehicle>(vehicle));
            const int32_t reserveIndex = VehicleList->GetVehicleIndex(std::static_pointer_cast<const MCLogVehicle>(vehicle));
            const int32_t index = forceIndex >= 0 ? forceIndex : reserveIndex;
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: {} vehicle reserve/force request stableId={} resolvedForceIndex={} "
                "resolvedReserveIndex={} profile={} sender={} ownerSlot={} assignedToForce={}",
                applied ? "accepted" : "rejected", request.CooperativeMechID, forceIndex, reserveIndex,
                vehicle->FileName, playerID, vehicle->CooperativeOwnerSlot, request.AssignedToForce));
            if (index >= 0 && index <= std::numeric_limits<uint16_t>::max())
            {
                multiplayer->SendCampaignMechAssignmentCommit(static_cast<uint16_t>(index), request.CooperativeMechID,
                                                               vehicle->Assigned, !applied);
            }
            if (applied)
            {
                InvalidateCooperativePlayerReadiness(*multiplayer, playerID);
            }
            return;
        }
    }
    const bool requestedStateValid = request.AssignedToForce <= 1 && request.Rejected == 0;
    const bool ownerValid = mech != nullptr && mech->CooperativeOwnerID == playerID;
    const bool applied = requestedStateValid && ownerValid &&
                         ApplyCompanyMechForceAssignment(*this, mech, request.AssignedToForce != 0);
    const bool authoritativeState = mech != nullptr && mech->Assigned;
    const int32_t forceIndex = mech != nullptr ? CompanyMechForceIndex(*this, *mech) : -1;
    const int32_t reserveIndex = mech != nullptr
                                     ? MechList->GetMechIndex(std::static_pointer_cast<const MCLogMech>(mech))
                                     : -1;
    const int32_t index = forceIndex >= 0 ? forceIndex : reserveIndex;

    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: {} reserve/force request stableId={} transmittedIndex={} resolvedForceIndex={} "
        "resolvedReserveIndex={} profile={} sender={} ownerSlot={} assignedToForce={}",
        applied ? "accepted" : "rejected", request.CooperativeMechID, request.MechIndex, forceIndex, reserveIndex,
        mech != nullptr ? mech->FileName : "<missing>", playerID, mech != nullptr ? mech->CooperativeOwnerSlot : 0,
        request.AssignedToForce));

    if (mech != nullptr && index >= 0 && index <= std::numeric_limits<uint16_t>::max())
    {
        multiplayer->SendCampaignMechAssignmentCommit(static_cast<uint16_t>(index), request.CooperativeMechID,
                                                       authoritativeState, !applied);
    }

    if (applied)
    {
        InvalidateCooperativePlayerReadiness(*multiplayer, playerID);
    }
}

auto MCLogistics::HandleCampaignMechAssignmentCommit(uint32_t playerID, std::span<const uint8_t> message) -> void
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || multiplayer->IsHost ||
        playerID != multiplayer->HostID || message.size() != sizeof(MCMPCampaignMechAssignmentMessage))
    {
        return;
    }

    MCMPCampaignMechAssignmentMessage commit{};
    std::memcpy(&commit, message.data(), sizeof(commit));
    if (commit.AssignedToForce > 1 || commit.Rejected > 1)
    {
        return;
    }

    std::shared_ptr<MCLogMech> mech = FindCompanyMechByID(*this, commit.CooperativeMechID);
    if (mech == nullptr)
    {
        if (const std::shared_ptr<MCLogVehicle> vehicle = FindCompanyVehicleByID(*this, commit.CooperativeMechID))
        {
            const bool applied = ApplyCompanyVehicleForceAssignment(*this, vehicle, commit.AssignedToForce != 0);
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: applied host vehicle reserve/force commit stableId={} transmittedIndex={} forceIndex={} "
                "reserveIndex={} profile={} ownerSlot={} assignedToForce={} rejected={} result={}",
                commit.CooperativeMechID, commit.MechIndex,
                ForceVehicleList->GetVehicleIndex(std::static_pointer_cast<const MCLogVehicle>(vehicle)),
                VehicleList->GetVehicleIndex(std::static_pointer_cast<const MCLogVehicle>(vehicle)), vehicle->FileName,
                vehicle->CooperativeOwnerSlot, commit.AssignedToForce, commit.Rejected, applied));
            if (applied && multiplayer->SessionManager != nullptr && multiplayer->SessionManager->MyPlayer() != nullptr)
            {
                InvalidateCooperativePlayerReadiness(*multiplayer, multiplayer->SessionManager->MyPlayer()->Id);
            }
            if (commit.Rejected != 0 && Ticker != nullptr)
            {
                Ticker->SetString("The host rejected that vehicle assignment. The authoritative force was restored.");
            }
            return;
        }
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: host force-assignment commit references missing stableId={} transmittedIndex={}",
            commit.CooperativeMechID, commit.MechIndex));
        if (Ticker != nullptr)
        {
            Ticker->SetString("The host assigned a mech that is missing from this campaign roster.");
        }
        return;
    }

    const bool applied = ApplyCompanyMechForceAssignment(*this, mech, commit.AssignedToForce != 0);
    const int32_t forceIndex = CompanyMechForceIndex(*this, *mech);
    const int32_t reserveIndex = MechList->GetMechIndex(std::static_pointer_cast<const MCLogMech>(mech));
    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: applied host reserve/force commit stableId={} transmittedIndex={} forceIndex={} "
        "reserveIndex={} profile={} ownerSlot={} assignedToForce={} rejected={} result={}",
        commit.CooperativeMechID, commit.MechIndex, forceIndex, reserveIndex, mech->FileName,
        mech->CooperativeOwnerSlot, commit.AssignedToForce, commit.Rejected, applied));
    if (applied && multiplayer->SessionManager != nullptr && multiplayer->SessionManager->MyPlayer() != nullptr)
    {
        InvalidateCooperativePlayerReadiness(*multiplayer, multiplayer->SessionManager->MyPlayer()->Id);
    }
    if (commit.Rejected != 0 && Ticker != nullptr)
    {
        Ticker->SetString("The host rejected that mech assignment. The authoritative force was restored.");
    }
}

auto MCLogistics::HandleCampaignPilotRequest(uint32_t playerID, std::span<const uint8_t> message) -> void
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || !multiplayer->IsHost ||
        playerID == multiplayer->HostID || message.size() != sizeof(MCMPCampaignPilotMessage))
    {
        return;
    }

    MCMPCampaignPilotMessage request{};
    std::memcpy(&request, message.data(), sizeof(request));
    const auto terminator = std::ranges::find(request.Callsign, '\0');
    if (request.CooperativeMechID == 0 || request.Rejected != 0 || terminator == request.Callsign.end())
    {
        return;
    }

    std::shared_ptr<MCLogMech> mech = FindCompanyMechByID(*this, request.CooperativeMechID);
    if (mech == nullptr)
    {
        // The shared id space: the unit may be a company vehicle.
        if (const std::shared_ptr<MCLogVehicle> vehicle = FindCompanyVehicleByID(*this, request.CooperativeMechID);
            vehicle != nullptr)
        {
            const std::string_view vehicleCallsign(request.Callsign.data(),
                                                   static_cast<size_t>(terminator - request.Callsign.begin()));
            const int32_t vehicleIndex = ForceVehicleList->GetVehicleIndex(vehicle);
            const int32_t unitIndex = ForceMechList->GetMechCount() + vehicleIndex;
            if (vehicle->CooperativeOwnerID != playerID || vehicleIndex < 0 || unitIndex > 0xffff)
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: rejected vehicle pilot request stableId={} sender={} wrongOwnerOrNotInForce=true",
                    request.CooperativeMechID, playerID));
                return;
            }

            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: vehicle pilot request received unit={} stableId={} profile={} sender={} "
                "requestedPilot={} currentIndex={} currentPilot={}",
                unitIndex, request.CooperativeMechID, vehicle->FileName, playerID, vehicleCallsign,
                vehicle->PilotIndex, CampaignPilotCallsign(*this, vehicle->PilotIndex)));
            if (PilotCrewsAnotherPlayersUnit(*this, vehicleCallsign, playerID) ||
                !ApplyCampaignVehiclePilotAssignment(*this, vehicleIndex, vehicleCallsign))
            {
                const std::string authoritative = CampaignPilotCallsign(*this, vehicle->PilotIndex);
                multiplayer->SendCampaignPilotCommit(static_cast<uint16_t>(unitIndex), request.CooperativeMechID,
                                                     authoritative, true);
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: rejected vehicle pilot assignment stableId={} from {}", request.CooperativeMechID,
                    playerID));
                return;
            }

            InvalidateCooperativePlayerReadiness(*multiplayer, playerID);
            if (multiplayer->SendCampaignPilotCommit(static_cast<uint16_t>(unitIndex), request.CooperativeMechID,
                                                     vehicleCallsign) != 0)
            {
                LogCooperativeCampaignDiagnostic("MCLogistics: failed to broadcast validated vehicle pilot assignment");
            }
            return;
        }
    }
    if (mech == nullptr || mech->CooperativeOwnerID != playerID || !EnsureCompanyMechInForce(*this, mech))
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: rejected pilot request stableId={} transmittedIndex={} sender={} missingOrWrongOwner={}",
            request.CooperativeMechID, request.MechIndex, playerID, mech == nullptr || mech->CooperativeOwnerID != playerID));
        return;
    }
    const int32_t forceIndex = CompanyMechForceIndex(*this, *mech);
    if (forceIndex < 0 || forceIndex > std::numeric_limits<uint16_t>::max())
    {
        return;
    }

    const std::string_view callsign(request.Callsign.data(), static_cast<size_t>(terminator - request.Callsign.begin()));
    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: pilot request received unit={} stableId={} transmittedIndex={} profile={} sender={} "
        "requestedPilot={} currentIndex={} currentPilot={}",
        forceIndex, request.CooperativeMechID, request.MechIndex, mech->FileName, playerID, callsign, mech->PilotIndex,
        CampaignPilotCallsign(*this, mech->PilotIndex)));
    if (PilotCrewsAnotherPlayersUnit(*this, callsign, playerID) ||
        !ApplyCampaignPilotAssignment(*this, static_cast<uint16_t>(forceIndex), callsign))
    {
        std::shared_ptr<MCLogWarrior> current;
        if (mech->PilotIndex >= 0)
        {
            AssignedWarriorList->GetWarriorInfo(mech->PilotIndex, current);
        }
        const std::string_view authoritative = current != nullptr ? std::string_view(current->Callsign) : std::string_view{};
        multiplayer->SendCampaignPilotCommit(static_cast<uint16_t>(forceIndex), request.CooperativeMechID,
                                             authoritative, true);
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: rejected pilot assignment for campaign mech stableId={} from {}",
            request.CooperativeMechID, playerID));
        return;
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: pilot request applied unit={} stableId={} profile={} sender={} pilotIndex={} pilot={}",
        forceIndex, request.CooperativeMechID, mech->FileName, playerID, mech->PilotIndex,
        CampaignPilotCallsign(*this, mech->PilotIndex)));

    InvalidateCooperativePlayerReadiness(*multiplayer, playerID);

    if (multiplayer->SendCampaignPilotCommit(static_cast<uint16_t>(forceIndex), request.CooperativeMechID, callsign) != 0)
    {
        LogCooperativeCampaignDiagnostic("MCLogistics: failed to broadcast validated pilot assignment");
    }
}

auto MCLogistics::HandleCampaignPilotCommit(uint32_t playerID, std::span<const uint8_t> message) -> void
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || multiplayer->IsHost ||
        playerID != multiplayer->HostID || message.size() != sizeof(MCMPCampaignPilotMessage))
    {
        return;
    }

    MCMPCampaignPilotMessage commit{};
    std::memcpy(&commit, message.data(), sizeof(commit));
    const auto terminator = std::ranges::find(commit.Callsign, '\0');
    if (commit.CooperativeMechID == 0 || commit.Rejected > 1 || terminator == commit.Callsign.end())
    {
        return;
    }

    const std::string_view callsign(commit.Callsign.data(), static_cast<size_t>(terminator - commit.Callsign.begin()));
    std::shared_ptr<MCLogMech> mech = FindCompanyMechByID(*this, commit.CooperativeMechID);
    if (mech == nullptr)
    {
        // The shared id space: the unit may be a company vehicle.
        if (const std::shared_ptr<MCLogVehicle> vehicle = FindCompanyVehicleByID(*this, commit.CooperativeMechID);
            vehicle != nullptr)
        {
            const int32_t vehicleIndex = ForceVehicleList->GetVehicleIndex(vehicle);
            if (vehicleIndex < 0 || !ApplyCampaignVehiclePilotAssignment(*this, vehicleIndex, callsign))
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCLogistics: could not apply host vehicle pilot assignment stableId={} profile={} requestedPilot={}",
                    commit.CooperativeMechID, vehicle->FileName, callsign));
                return;
            }

            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: host vehicle pilot commit applied stableId={} profile={} rejected={} pilotIndex={} pilot={}",
                commit.CooperativeMechID, vehicle->FileName, commit.Rejected, vehicle->PilotIndex,
                CampaignPilotCallsign(*this, vehicle->PilotIndex)));
            RefreshDeploymentPaneIfShowing(*this);
            if (commit.Rejected != 0 && Ticker != nullptr)
            {
                Ticker->SetString("The host rejected that pilot assignment. The vehicle's pilot was reset to the shared roster.");
            }
            return;
        }
    }
    if (mech == nullptr || !EnsureCompanyMechInForce(*this, mech))
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: host pilot commit references missing mech stableId={} transmittedIndex={} callsign={}",
            commit.CooperativeMechID, commit.MechIndex, callsign));
        return;
    }
    const int32_t forceIndex = CompanyMechForceIndex(*this, *mech);
    if (forceIndex < 0 || forceIndex > std::numeric_limits<uint16_t>::max())
    {
        return;
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: host pilot commit received unit={} stableId={} transmittedIndex={} profile={} rejected={} "
        "requestedPilot={} currentIndex={} currentPilot={}",
        forceIndex, commit.CooperativeMechID, commit.MechIndex, mech->FileName, commit.Rejected, callsign, mech->PilotIndex,
        CampaignPilotCallsign(*this, mech->PilotIndex)));
    if (!ApplyCampaignPilotAssignment(*this, static_cast<uint16_t>(forceIndex), callsign))
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: could not apply host pilot assignment unit={} stableId={} profile={} requestedPilot={}",
            forceIndex, commit.CooperativeMechID, mech->FileName, callsign));
        return;
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: host pilot commit applied unit={} stableId={} profile={} rejected={} pilotIndex={} pilot={}",
        forceIndex, commit.CooperativeMechID, mech->FileName, commit.Rejected, mech->PilotIndex,
        CampaignPilotCallsign(*this, mech->PilotIndex)));
    RefreshDeploymentPaneIfShowing(*this);

    if (commit.Rejected != 0 && Ticker != nullptr)
    {
        Ticker->SetString("The host rejected that pilot assignment. The mech's pilot was reset to the shared roster.");
    }
}

auto MCLogistics::ReturnDepartedPlayerUnitsToHost(uint32_t departedPlayerId) -> void
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || !multiplayer->IsHost ||
        BriefingScreen == nullptr || multiplayer->SessionManager == nullptr ||
        multiplayer->SessionManager->MyPlayer() == nullptr)
    {
        return;
    }

    const uint32_t hostId = multiplayer->SessionManager->MyPlayer()->Id;
    if (departedPlayerId == hostId)
    {
        return;
    }

    // The departed player's deployed units leave their drop slots, here and on the other guests.
    int32_t undeployed = 0;
    for (size_t lance = 0; lance < NumLances; ++lance)
    {
        for (size_t slot = 0; slot < LanceSlots; ++slot)
        {
            const std::shared_ptr<MCLogPart> part = DropSlots[lance][slot].Part.lock();
            if (part == nullptr || part->CooperativeOwnerID != departedPlayerId)
            {
                continue;
            }

            if (RemoveForceAtDropSlot(static_cast<int32_t>(lance * LanceSlots + slot), departedPlayerId, true))
            {
                SendRemoveForceMessage(static_cast<int>(lance), static_cast<int>(slot));
                ++undeployed;
            }
        }
    }

    // Everything they owned, in the force and in the reserve, now belongs to the host.
    int32_t reassigned = 0;
    const auto toHost = [&](MCLogPart& part)
    {
        if (part.CooperativeOwnerID == departedPlayerId && CycleCooperativeUnitOwner(part, hostId))
        {
            ++reassigned;
        }
    };

    for (const std::shared_ptr<MCLogMech>& mech : ForceMechList->Mechs)
    {
        toHost(*mech);
    }
    for (const std::shared_ptr<MCLogMech>& mech : MechList->Mechs)
    {
        toHost(*mech);
    }
    for (const std::shared_ptr<MCLogVehicle>& vehicle : ForceVehicleList->Vehicles)
    {
        toHost(*vehicle);
    }
    for (const std::shared_ptr<MCLogVehicle>& vehicle : VehicleList->Vehicles)
    {
        toHost(*vehicle);
    }

    multiplayer->PlayerCheckedIn.fill(0);
    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: departed player {} left; {} deployed units returned to the deployment pane, {} units now owned by "
        "the host {}",
        departedPlayerId, undeployed, reassigned, hostId));

    if (Ticker != nullptr)
    {
        Ticker->SetString(std::format("A player left: {} units were returned to the host.", reassigned));
    }
}

auto MCLogistics::HandleLostPlayer(uint32_t playerID, int) -> void
{
    if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
    {
        const std::shared_ptr<MCFidpPlayer> player = MultiPlayer()->SessionManager->GetPlayer(playerID);
        if (Ticker != nullptr)
        {
            Ticker->SetString(std::format("{} has left the campaign.",
                                          player != nullptr ? player->Name : std::string("A guest")));
        }

        // The host takes the departed player's units so nothing stays deployed under a player who is gone.
        ReturnDepartedPlayerUnitsToHost(playerID);
        return;
    }

    // "<player> has left the game" (or, in a lobby game, the variant that ends it).
    const std::string text = LoadGameString(LaunchedFromLobby == 0 || MultiPlayer() == nullptr ? 0x35f : 0x365, 0xfe);
    HoldString = std::format("{} {}", MultiPlayer()->SessionManager->GetPlayer(playerID)->Name, text).substr(0, 0xff);
    MCReusableDialog& dialog = *MessageDialog;

    // A dialog already up whose button exits keeps showing; the message follows once it is answered.
    if (dialog.IsShowing() != 0 && dialog.OkButton->Callback().Runs(DoExit))
    {
        dialog.Callback = LostPlayerHandler;
        return;
    }

    LostPlayerHandler(0);
}

auto MCLogistics::HandlePrepareScenarioMessage() const -> void
{
    if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: logistics handling prepare-scenario role={} mission={} inLogistics={} prepareReceived={}",
            MultiPlayer()->IsHost ? "host" : "guest", MpMissionName, MultiPlayer()->InLogistics,
            MultiPlayer()->PrepareScenarioReceived));
    }
    SoundSystem()->PlayInterfaceSample(0x3a);
    if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic("MCMP: logistics requesting mission scenario");
    }
    Mission()->RequestScenario(MpMissionName);
    if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic("MCMP: logistics mission scenario request returned");
    }
}

auto MCLogistics::PrepareMultiplayerScenario(std::string_view scenarioName, std::string_view startFile) -> int32_t
{
    // The original wrote the start file through an ofstream; the port builds the same text (see MCTextStream).
    using DropSlotTable = std::array<std::array<MCDropSlot, LanceSlots>, NumLances>;
    MCTextStream out;
    const int32_t homePlayers = static_cast<int32_t>(MultiPlayer()->PlayersOnHomeTeam()->size());
    const bool clanHome = MultiPlayer()->HomeTeamGroupID == MultiPlayer()->ClanGroupID;
    // The Inner Sphere side's drop slots come first; team 0 is the Inner Sphere, 1 the Clans.
    DropSlotTable& isSlots = clanHome ? OpponentDropSlots : DropSlots;
    DropSlotTable& clanSlots = clanHome ? DropSlots : OpponentDropSlots;
    const int32_t ownTeam = clanHome ? 1 : 0;
    const int32_t otherTeam = clanHome ? 0 : 1;
    const std::string_view side = clanHome ? "Clan" : "IS";
    const int32_t clanPlayers = clanHome ? homePlayers : MultiPlayer()->NumPlayers() - homePlayers;
    const int32_t isPlayers = clanHome ? MultiPlayer()->NumPlayers() - homePlayers : homePlayers;
    const std::string outName = GamePath(SaveTempPath, startFile, ".fit");
    const std::string inName = GamePath(MissionPath, scenarioName, ".fit");
    const bool cooperativeCampaign = MultiPlayer()->CooperativeCampaign;
    int32_t campaignPartCount = 0;
    int32_t campaignWarriorCount = 0;

    // The mission file up to its [Campaign] block goes over as it is.
    std::array<char, 0x200> line{};
    {
        MCFile missionFile;
        const int32_t result = missionFile.Open(inName);
        Assert(result == 0, static_cast<uint32_t>(result), "Could not open input mission file");

        while (missionFile.Eof() == 0)
        {
            missionFile.ReadLine(line, 0x1ff);
            const std::string_view text(line.data());

            if (text.contains("[Campaign]") || text.contains("FITend"))
            {
                break;
            }

            out << text << '\n';
        }
    }

    // Port: the original allocated the FitIniFile.
    MCFitIniFile file;
    int32_t result = file.Open(inName);
    Assert(result == 0, static_cast<uint32_t>(result), "Could not open input mission file");

    std::vector<MCPart> campaignParts;

    if (cooperativeCampaign)
    {
        Assert(file.SeekBlock("Parts") == 0, 0, "Could not find campaign scenario Parts block");
        uint32_t partCount = 0;
        Assert(ReadEntry(file, "NumParts", partCount), 0, "Could not read campaign scenario part count");
        campaignPartCount = static_cast<int32_t>(partCount);
        campaignParts.reserve(static_cast<size_t>(std::max(campaignPartCount, 0)));

        for (int32_t partNumber = 1; partNumber <= campaignPartCount; partNumber++)
        {
            campaignParts.push_back(ReadScenarioPart(file, partNumber));
        }

        Assert(file.SeekBlock("Warriors") == 0, 0, "Could not find campaign scenario Warriors block");
        uint32_t warriorCount = 0;
        Assert(ReadEntry(file, "NumWarriors", warriorCount), 0,
               "Could not read campaign scenario warrior count");
        campaignWarriorCount = static_cast<int32_t>(warriorCount);
    }

    result = file.SeekBlock("Campaign");
    Assert(result == 0, static_cast<uint32_t>(result), "Could not find campaign block");
    out << "[Campaign]" << '\n';
    // A text the file lacks leaves the one read before it (the last line copied), as the original's buffer did.
    std::string text(line.data());
    Assert(ReadText(file, "MapFile", 0x1ff, text), 0, "Could not find map file");
    out << "st MapFile = \"" << text << "\"" << '\n';
    int32_t value = 0;
    Assert(ReadEntry(file, "MaxTonnage", value), 0, "Could not find max tonnage");
    // Normal multiplayer gives every player an equal share. A cooperative campaign shares the authored squad cap.
    if (!cooperativeCampaign)
    {
        value /= homePlayers;
    }
    out << "l MaxTonnage = " << value << '\n';
    Assert(ReadEntry(file, "NumDropZones", value), 0, "Could not find numdropzones");
    out << "l NumDropZones = " << value << '\n';
    if (!ReadText(file, std::format("{}BriefingFile", side), 0x1ff, text))
    {
        Assert(ReadText(file, "BriefingFile", 0x1ff, text), 0, "Could not find briefing file");
    }
    out << "st BriefingFile = \"" << text << "\"" << '\n' << '\n';

    out << "[Teams]" << '\n';
    bool alliedTeam = false;
    if (cooperativeCampaign)
    {
        Assert(file.SeekBlock("Teams") == 0, 0, "Could not find campaign scenario Teams block");
        const MCFitResult<bool> authoredAlliedTeam = file.Read<bool>("AlliedTeam");
        Assert(authoredAlliedTeam.has_value(), 0, "Could not read campaign scenario AlliedTeam flag");
        alliedTeam = *authoredAlliedTeam;
    }
    out << "b AlliedTeam = " << (alliedTeam ? "True" : "False") << '\n' << '\n';
    if (cooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: generated campaign scenario teams mission={} authoredAlliedTeam={} emittedAlliedTeam={}",
            scenarioName, alliedTeam, alliedTeam));
    }

    // In a campaign, support is authored in one [Artillery] block and belongs to the host. Ordinary PvP instead
    // keeps the multiplayer scenario's separate [ISArtillery] and [ClanArtillery] pools.
    std::array<int32_t, 2> largeStrikes{};
    std::array<int32_t, 2> smallStrikes{};
    std::array<int32_t, 2> sensorStrikes{};
    std::array<int32_t, 2> cameraStrikes{};
    auto share = [cooperativeCampaign](int32_t strikes, int32_t players)
    { return cooperativeCampaign ? strikes : (players != 0 ? strikes / players : 0); };
    if (cooperativeCampaign)
    {
        result = file.SeekBlock("Artillery");
        Assert(result == 0, 0, "No [Artillery] section in campaign scenario file");
        const size_t supportSide = MultiPlayer()->HomeTeam == 0 ? 0 : 1;
        largeStrikes[supportSide] = file.Read<int32_t>("NumLargeStrikes").value_or(0);
        smallStrikes[supportSide] = file.Read<int32_t>("NumSmallStrikes").value_or(0);
        sensorStrikes[supportSide] = file.Read<int32_t>("NumSensorStrikes").value_or(0);
        cameraStrikes[supportSide] = file.Read<int32_t>("NumCameraStrikes").value_or(0);
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: campaign authored support mission={} side={} small={} large={} sensor={} cameraDrones={}",
            scenarioName, supportSide, smallStrikes[supportSide], largeStrikes[supportSide],
            sensorStrikes[supportSide], cameraStrikes[supportSide]));
    }
    else
    {
        result = file.SeekBlock("ISArtillery");
        Assert(result == 0, 0, "No [ISArtillery] section in mission file");
        ReadEntry(file, "NumLargeStrikes", value);
        largeStrikes[0] = share(value, isPlayers);
        ReadEntry(file, "NumSmallStrikes", value);
        smallStrikes[0] = share(value, isPlayers);
        ReadEntry(file, "NumSensorStrikes", value);
        sensorStrikes[0] = share(value, isPlayers);
        ReadEntry(file, "NumCameraStrikes", value);
        cameraStrikes[0] = share(value, isPlayers);
        result = file.SeekBlock("ClanArtillery");
        Assert(result == 0, 0, "No [Clan Artillery] section in mission file");

        auto readClanStrike = [&](std::string_view name, std::string_view error)
        {
            value = 0;
            const bool read = ReadEntry(file, name, value);
            Assert(read, 0, error);
            return share(value, clanPlayers);
        };
        largeStrikes[1] = readClanStrike("NumLargeStrikes", "No Clan NumLargeStrikes section in mission file");
        smallStrikes[1] = readClanStrike("NumSmallStrikes", "No Clan NumSmallStrikes section in mission file");
        sensorStrikes[1] = readClanStrike("NumSensorStrikes", "No Clan NumSensorStrikes section in mission file");
        cameraStrikes[1] = readClanStrike("NumCameraStrikes", "No Clan NumCameraStrikes section in mission file");
    }

    // Preserve authored AI support under commander IDs separate from the three human commanders.
    if (cooperativeCampaign)
    {
        std::vector<int32_t> authoredMates;
        for (int32_t originalCommander = 0; originalCommander < 3; originalCommander++)
        {
            if (file.SeekBlock(std::format("Commander:{}", originalCommander)) == 0)
            {
                out << "[Commander:" << originalCommander + 3 << "]" << '\n';

                for (const std::string_view name : {"NumSmallStrikes", "NumLargeStrikes", "NumSensorStrikes",
                                                     "NumCameraDrones"})
                {
                    out << "l " << name << " = " << file.Read<int32_t>(name).value_or(0) << '\n';
                }

                out << '\n';
            }
        }

        for (int32_t originalCommander = 0; originalCommander < 3; originalCommander++)
        {
            for (int32_t group = 0;; group++)
            {
                if (file.SeekBlock(std::format("Commander{}Group:{}", originalCommander, group)) != 0)
                {
                    break;
                }

                std::array<int32_t, 12> mates{};
                if (!file.ReadArray<int32_t>("Mates", mates).has_value())
                {
                    break;
                }

                authoredMates.clear();
                for (const int32_t mate : mates)
                {
                    if (mate <= 0)
                    {
                        continue;
                    }

                    if (static_cast<size_t>(mate) <= campaignParts.size() &&
                        campaignParts[static_cast<size_t>(mate - 1)].PlayerPart)
                    {
                        // Authored player parts are either replaced by the saved roster or kept as host-owned
                        // scripted units. They must not also become members of an AI support commander.
                        continue;
                    }

                    authoredMates.push_back(mate);
                }

                if (authoredMates.empty())
                {
                    continue;
                }

                out << "[Commander" << originalCommander + 3 << "Group:" << group << "]\n";
                out << "l[12] Mates = ";
                for (size_t mate = 0; mate < mates.size(); mate++)
                {
                    out << (mate < authoredMates.size() ? authoredMates[mate] : 0)
                        << (mate + 1 == mates.size() ? '\n' : ',');
                }
                out << '\n';
            }
        }
    }

    // A commander block per player with its side's share.
    for (const auto& player : MultiPlayer()->SessionManager->GetPlayers(nullptr))
    {
        const size_t sideIndex = player->IsInGroup(MultiPlayer()->InnerSphereGroupID) ? 0 : 1;
        const int32_t playerNumber = static_cast<int32_t>(player->PlayerNumber);
        // CheckInId is this client's own number, which on a guest is not the host's: the shared pool must belong to
        // the host's commander on every client so guests can mirror the host's spends against it.
        const int32_t hostPlayerNumber = cooperativeCampaign ? MultiPlayer()->HostPlayerNumber()
                                                             : MultiPlayer()->CheckInId;
        if (cooperativeCampaign)
        {
            MultiPlayer()->TacticalSupportCommanderId = hostPlayerNumber;
        }
        const int32_t playerSmallStrikes = MCMultiPlayer::TacticalSupportForPlayer(
            cooperativeCampaign, playerNumber, hostPlayerNumber, smallStrikes[sideIndex]);
        const int32_t playerLargeStrikes = MCMultiPlayer::TacticalSupportForPlayer(
            cooperativeCampaign, playerNumber, hostPlayerNumber, largeStrikes[sideIndex]);
        const int32_t playerSensorStrikes = MCMultiPlayer::TacticalSupportForPlayer(
            cooperativeCampaign, playerNumber, hostPlayerNumber, sensorStrikes[sideIndex]);
        const int32_t playerCameraStrikes = MCMultiPlayer::TacticalSupportForPlayer(
            cooperativeCampaign, playerNumber, hostPlayerNumber, cameraStrikes[sideIndex]);
        out << "[Commander:" << static_cast<int>(player->PlayerNumber) << "]" << '\n';
        out << "l NumSmallStrikes\t\t= " << playerSmallStrikes << '\n';
        out << "l NumLargeStrikes\t\t= " << playerLargeStrikes << '\n';
        out << "l NumSensorStrikes\t\t= " << playerSensorStrikes << '\n';
        out << "l NumCameraDrones\t\t= " << playerCameraStrikes << '\n' << '\n';
        if (cooperativeCampaign)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: campaign tactical support mission={} player={} host={} side={} small={} large={} "
                "sensor={} cameraDrones={}",
                scenarioName, playerNumber, hostPlayerNumber, sideIndex, playerSmallStrikes, playerLargeStrikes,
                playerSensorStrikes, playerCameraStrikes));
        }
    }

    // The pilots: the local player's, then the other players' (numbered on).
    MCLogWarriorList& networkPilots = *MpWarriorList;
    const int32_t numAssigned = AssignedWarriorList->GetWarriorCount();
    int32_t numWarriors = campaignWarriorCount + networkPilots.GetWarriorCount() + numAssigned;
    int32_t warriorNumber = campaignWarriorCount + 1;

    if (cooperativeCampaign)
    {
        for (int32_t index = 1; index <= campaignWarriorCount; index++)
        {
            Assert(file.SeekBlock(std::format("Warrior{}", index)) == 0, index,
                   "Could not find authored campaign warrior block");
            const std::string profile = file.Read<std::string>("Profile").value_or("PCREWB");
            const std::string brain = file.Read<std::string>("Brain").value_or("pbrain");
            out << "[Warrior" << index << "]\n";
            out << "st Profile = \"" << profile << "\"\n";
            out << "st Brain = \"" << brain << "\"\n\n";
        }
    }

    for (int32_t index = 0; index < AssignedWarriorList->GetWarriorCount(); index++)
    {
        std::shared_ptr<MCLogWarrior> warrior;
        Assert(AssignedWarriorList->GetWarriorInfo(index, warrior) == 0, index,
               "Could not get an assigned campaign warrior");
        std::string profileName = warrior != nullptr ? warrior->FileName : std::string();

        if (cooperativeCampaign)
        {
            profileName = std::format("warr{:04}", index);
            const int32_t saved = AssignedWarriorList->SaveWarriorText(profileName, index);
            Assert(saved == 0, static_cast<uint32_t>(saved), "Could not save assigned campaign warrior profile");
        }

        out << "[Warrior" << warriorNumber << "]" << '\n';
        out << "st Profile = \"" << profileName << "\"" << '\n';
        out << "st Brain = \"pbrain\"\n\n";
        warriorNumber++;
    }

    for (const std::shared_ptr<MCLogWarrior>& warrior : networkPilots.Warriors)
    {
        out << "[Warrior" << warriorNumber << "]" << '\n';
        out << "st Profile = \"" << warrior->FileName << "\"\n";
        out << "st Brain = \"pbrain\"\n\n";
        warriorNumber++;
    }

    // Preserve authored part numbers. Active, existing PlayerParts are replaced by the campaign roster. Any other
    // authored PlayerPart (dormant or script-created) is a mission-script actor; it stays host-owned so discovery,
    // activation and reinforcement scripts continue to work for the shared company.
    std::vector<int32_t> cooperativeScriptedPlayerParts;
    int32_t hostDrivenAuthoredParts = 0;
    // These actors belong to the host's commander, whichever slot the host holds (authored FITs say commander 0).
    const int32_t scriptedOwnerCommander =
        cooperativeCampaign ? MCMultiPlayer::ScriptedPlayerPartCommander(MultiPlayer()->HostPlayerNumber()) : 0;
    if (cooperativeCampaign)
    {
        for (size_t index = 0; index < campaignParts.size(); index++)
        {
            MCPart part = campaignParts[index];
            const int32_t partNumber = static_cast<int32_t>(index) + 1;

            if (part.PlayerPart)
            {
                if (part.Exists == 0)
                {
                    // Port fix: an authored PlayerPart that does not exist and is not a dormant rescue unit
                    // (Active 1, Exists 0: MCX0301's three Clan Elites parked off-map, which no script ever creates;
                    // no other mission has one). Kept as an empty placeholder so the part numbers stay addressable,
                    // but not given to the host, whose mech bar would otherwise show a lance that never appears.
                    part.PlayerPart = false;
                    part.CommanderId = -1;
                    part.Active = 0;
                    part.Exists = 0;
                    LogCampaignDeploy(
                        "MCLogistics: dropping never-created authored player part %d (%s) instead of giving it to the "
                        "host",
                        partNumber, part.ProfileName.c_str());
                }
                else if (part.Active == 0)
                {
                    // Mission-script units enter the friendly force under the host's control. Keep the original part
                    // number, PlayerPart flag and profile intact for ABL references.
                    part.TeamId = static_cast<uint8_t>(ownTeam);
                    part.Alignment = ownTeam == 1 ? -1 : 1;
                    part.CommanderId = scriptedOwnerCommander;
                    cooperativeScriptedPlayerParts.push_back(partNumber);
                    LogCampaignDeploy(
                        "MCLogistics: preserving scripted player part %d (%s, active=%d exists=%d) under host control "
                        "(commander %d)",
                        partNumber, part.ProfileName.c_str(), part.Active, part.Exists, scriptedOwnerCommander);
                }
                else
                {
                    // Active authored PlayerParts are replaced by the saved campaign roster. Keep their part numbers
                    // as empty placeholders so mission scripts that refer to them continue to address the same parts.
                    part.PlayerPart = false;
                    part.CommanderId = -1;
                    part.Active = 0;
                    part.Exists = 0;
                }
            }
            else if (part.CommanderId >= 0 && part.CommanderId < 3)
            {
                part.CommanderId += 3;
            }

            out << "[Part" << partNumber << "]\n";
            out << "ul ObjectNumber = " << static_cast<unsigned long>(part.ObjNumber) << '\n';
            // A guest's copies of the mission's own mechs and vehicles are driven by the host, not by a second AI.
            const uint32_t partControlType = MCCoopAuthoredPartControlType(
                part.ControlType, part.ControlDataType, MultiPlayer()->IsServer != 0);
            hostDrivenAuthoredParts += partControlType != part.ControlType ? 1 : 0;
            out << "ul ControlType = " << static_cast<unsigned long>(partControlType) << '\n';
            out << "b PlayerPart = " << (part.PlayerPart ? "True" : "False") << '\n';
            out << "ul ControlDataType = " << static_cast<unsigned long>(part.ControlDataType) << '\n';
            out << "c MyIcon = " << static_cast<int>(part.MyIcon) << '\n';
            out << "c TeamId = " << static_cast<int>(part.TeamId) << '\n';
            out << "l CommanderId = " << part.CommanderId << '\n';
            out << "st ObjectProfile = \"" << part.ProfileName << "\"\n";
            out << "ul Gesture = " << static_cast<unsigned long>(part.GestureId) << '\n';

            if (part.PaintScheme >= 0)
            {
                out << "l PaintScheme = " << part.PaintScheme << '\n';
            }

            out << "ul Pilot = " << static_cast<unsigned long>(part.Pilot) << '\n';
            out << "f PositionX = " << part.Position[0] << '\n';
            out << "f PositionY = " << part.Position[1] << '\n';
            out << "f PositionZ = " << part.Position[2] << '\n';
            out << "f Rotation = " << part.Rotation << '\n';
            out << "f Velocity = " << part.Velocity << '\n';
            out << "l Active = " << part.Active << '\n';
            out << "l Exists = " << part.Exists << '\n';

            if (part.Captureable)
            {
                out << "b Captureable = True\n";
            }

            out << '\n';
        }

        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: scenario {} authored parts={} driven by the host on this machine={} (role={})", scenarioName,
            campaignParts.size(), hostDrivenAuthoredParts, MultiPlayer()->IsServer != 0 ? "host" : "guest"));
    }

    // The local player's deployed units go into their drop slots.
    for (size_t index = 0; index < NumDropSlots; index++)
    {
        const DeploySlot& deploy = DeploySlots[index / LanceSlots][index % LanceSlots];
        MCDropSlot& slot = DropSlots[index / LanceSlots][index % LanceSlots];
        std::shared_ptr<MCLogPart> part;

        // "Base game drop zones": another player's unit in this machine's slot means a race this machine lost and has
        // not yielded yet (YieldLocalSlotToClaim normally takes its unit out first). The other unit keeps the slot
        // here, as on every machine, instead of ending the game.
        if (const std::shared_ptr<MCLogPart> held = slot.Part.lock();
            held != nullptr && (deploy.Unit >= 0 || deploy.Vehicle >= 0) && MultiPlayer()->BaseDropZones())
        {
            LogCampaignDeploy("MCLogistics: base drop slot %zu:%zu keeps commander %d's unit; this machine's %s index "
                              "%d stays out of the drop", index / LanceSlots, index % LanceSlots, held->CommanderID,
                              deploy.Unit >= 0 ? "mech" : "vehicle", deploy.Unit >= 0 ? deploy.Unit : deploy.Vehicle);
            continue;
        }

        if (deploy.Unit >= 0)
        {
            std::shared_ptr<MCLogMech> mech;
            ForceMechList->GetMechInfo(deploy.Unit, mech);
            Assert(slot.Part.lock() == nullptr, 0, "local/remote mech conflict");
            part = mech;
        }
        else if (deploy.Vehicle >= 0)
        {
            std::shared_ptr<MCLogVehicle> vehicle;
            ForceVehicleList->GetVehicleInfo(deploy.Vehicle, vehicle);
            Assert(slot.Part.lock() == nullptr, 0, "local/remote vehicle conflict");
            part = vehicle;
        }
        else
        {
            continue;
        }

        slot.Part = part;
        part->CommanderID = MultiPlayer()->CheckInId;
    }

    // Every drop slot's unit as a part: a profile of its own ("part<n>") and its place in the side's drop zones.
    const int32_t controlType = MultiPlayer()->IsServer != 0 ? 2 : 3;
    const uint32_t numHome = static_cast<uint32_t>(MultiPlayer()->PlayersOnHomeTeam()->size());
    const uint32_t numEnemy = static_cast<uint32_t>(MultiPlayer()->PlayersOnEnemyTeam()->size());
    Assert(numEnemy != 0 || GameConfiguration.Cooperative, numEnemy, " No Enemy Team ");
    Assert(numHome != 0, numHome, " No Home Team ");
    const int32_t homeSlotsPerPlayer = static_cast<int32_t>(NumDropSlots) / static_cast<int32_t>(numHome);
    const int32_t enemySlotsPerPlayer =
        numEnemy == 0 ? 0 : static_cast<int32_t>(NumDropSlots) / static_cast<int32_t>(numEnemy);
    // Each part's commander, by part number (ended by 0xff); both sides' slots, part numbers from 1.
    std::vector<int32_t> partCommanders(NumDropSlots * 2 + static_cast<size_t>(campaignPartCount) + 2, 0);
    std::array<uint32_t, 3> cooperativeCommanderParts{};
    const int32_t firstForcePart = campaignPartCount + 1;
    int32_t partNumber = firstForcePart;

    for (size_t zoneBase = 0; zoneBase < MaxDropZones; zoneBase += NumLances)
    {
        DropSlotTable& table = zoneBase == 0 ? isSlots : clanSlots;
        const bool ownTable = &table == &DropSlots;

        // In co-op there is no human force on the opposing side; that side remains the mission's AI force.
        if (!ownTable && numEnemy == 0)
        {
            continue;
        }

        const int32_t slotsPerPlayer = ownTable ? homeSlotsPerPlayer : enemySlotsPerPlayer;
        const int32_t commanderBase = ownTable ? 0 : 3;

        for (size_t index = 0; index < NumDropSlots; index++)
        {
            const MCDropSlot& slot = table[index / LanceSlots][index % LanceSlots];
            const std::shared_ptr<MCLogPart> part = slot.Part.lock();

            if (part == nullptr)
            {
                continue;
            }

            const int32_t commander = cooperativeCampaign ? part->CommanderID
                                                           : static_cast<int32_t>(index) / slotsPerPlayer + commanderBase;

            const std::string profileName = std::format("part{}", partNumber);
            const int32_t partType = part->PartType;

            if (partType == 1)
            {
                MCMissionLogisticsBridge::LogisticsMechProfileWriter(profileName, static_cast<MCLogMech&>(*part),
                                                                     false);
            }
            else
            {
                MCMissionLogisticsBridge::LogisticsVehicleProfileWriter(profileName, static_cast<MCLogVehicle&>(*part),
                                                                        false);
            }

            out << "[Part" << partNumber << "]" << '\n';
            out << "ul ObjectNumber         = " << static_cast<unsigned long>(part->Chassis) << '\n';
            out << "ul ControlType          = " << controlType << '\n';
            out << "b PlayerPart            = " << ((cooperativeCampaign || part->LocalPart) ? "True" : "False")
                << '\n';
            out << "ul ControlDataType      = " << partType << '\n';
            out << "c MyIcon                = 0" << '\n';
            out << "c TeamId\t\t\t\t= " << (ownTable ? ownTeam : otherTeam) << '\n';
            const int32_t commanderID = part->CommanderID;
            if (cooperativeCampaign)
            {
                if (commanderID >= 0 && commanderID < static_cast<int32_t>(cooperativeCommanderParts.size()))
                {
                    cooperativeCommanderParts[static_cast<size_t>(commanderID)]++;
                }
                std::string campaignIdentity = "stableId=none forceIndex=unresolved";
                if (partType == 1)
                {
                    const auto& mech = static_cast<const MCLogMech&>(*part);
                    const int32_t forceIndex = ForceMechList->GetMechIndex(
                        std::static_pointer_cast<const MCLogMech>(mech.shared_from_this()));
                    if (forceIndex >= 0)
                    {
                        campaignIdentity = CampaignUnitIdentity(*this, static_cast<size_t>(forceIndex));
                    }
                }
                else
                {
                    const auto& vehicle = static_cast<const MCLogVehicle&>(*part);
                    const int32_t vehicleIndex = ForceVehicleList->GetVehicleIndex(
                        std::static_pointer_cast<const MCLogVehicle>(vehicle.shared_from_this()));
                    if (vehicleIndex >= 0)
                    {
                        campaignIdentity = CampaignUnitIdentity(
                            *this, ForceMechList->Mechs.size() + static_cast<size_t>(vehicleIndex));
                    }
                }
                LogCampaignDeploy(
                    "MCLogistics: scenario roster scenarioPart=%d generatedProfile=part%d dropSlot=%s:%zu:%u:%u "
                    "commander=%d type=%d chassis=%u variant=%d identity=%s",
                    partNumber, partNumber, ownTable ? "home" : "opposing", index / LanceSlots, slot.Lance,
                    slot.Slot, commanderID, partType, part->Chassis,
                    partType == 1 ? static_cast<MCLogMech&>(*part).NameVariant : 0, campaignIdentity.c_str());
            }
            out << "l CommanderId\t\t    = " << commanderID << '\n';
            out << "st ObjectProfile        = \"" << profileName << "\"" << '\n';
            out << "ul Gesture              = 2" << '\n';
            out << "l PaintScheme           = "
                << MCPlayerPaintScheme(cooperativeCampaign, commander,
                                       MultiPlayerColors[static_cast<size_t>(commander)])
                << '\n';
            out << "f Velocity              = 0.0" << '\n';
            out << "l Active                = 1" << '\n';
            out << "l Exists                = 1" << '\n';
            {
                // A unit sits at its lance's zone plus its slot's offset. In a co-op campaign the zones were resolved
                // when the mission was read (the mission's own, or beside the host for a lance the mission lacks), so
                // this is the same point the briefing marks, whoever owns the unit.
                const size_t zone = zoneBase + static_cast<size_t>(slot.Lance);
                const DeploySlotInfo& info = DeploySlotPlacements[zone][static_cast<size_t>(slot.Slot)];
                // The sums were made on the x87 and printed as doubles.
                const double positionX = static_cast<double>(info.OffsetX) + static_cast<double>(DropZonePositions[zone].X);
                const double positionY = static_cast<double>(DropZonePositions[zone].Y) + static_cast<double>(info.OffsetY);
                out << "f PositionX             = " << positionX << '\n';
                out << "f PositionY             = " << positionY << '\n';
                out << "f PositionZ             = -1.0" << '\n';
                out << "f Rotation              = " << static_cast<double>(info.Rotation) << '\n';
                if (cooperativeCampaign)
                {
                    LogCampaignDeploy(
                        "MCLogistics: scenario part %d lance %d slot %d at (%.1f,%.1f) facing %.1f zone=(%.1f,%.1f) "
                        "source=%s commander=%d",
                        partNumber, slot.Lance, slot.Slot, positionX, positionY, static_cast<double>(info.Rotation),
                        static_cast<double>(DropZonePositions[zone].X), static_cast<double>(DropZonePositions[zone].Y),
                        zone < NumLances && CooperativeLanceFallback[zone] ? "fallback" : "mission", commanderID);
                }
            }

            if (partType == 1)
            {
                // A mech's pilot: the local player's by pilot index, another player's after the local ones.
                const auto& mech = static_cast<const MCLogMech&>(*part);
                const int32_t pilot = campaignWarriorCount +
                                      (cooperativeCampaign
                                           ? mech.PilotIndex + 1
                                           : (mech.LocalPart ? mech.PilotIndex + 1
                                                             : networkPilots.GetWarriorIndex(mech.NetworkPilot.lock()) +
                                                                   numAssigned + 1));
                if (cooperativeCampaign)
                {
                    std::shared_ptr<MCLogWarrior> assignedWarrior;
                    const bool pilotResolved =
                        AssignedWarriorList->GetWarriorInfo(mech.PilotIndex, assignedWarrior) == 0 &&
                        assignedWarrior != nullptr;
                    LogCooperativeCampaignDiagnostic(std::format(
                        "MCMP: scenario pilot mapping part={} mech={} rosterIndex={} callsign={} scenarioIndex={} "
                        "ownerSlot={} localPart={}",
                        partNumber, mech.FileName, mech.PilotIndex,
                        pilotResolved ? assignedWarrior->Callsign : std::string("<unresolved>"), pilot,
                        mech.CooperativeOwnerSlot, mech.LocalPart));
                }
                out << "ul Pilot                = " << pilot << '\n' << '\n';
            }
            else if (const auto& campaignVehicle = static_cast<const MCLogVehicle&>(*part);
                     cooperativeCampaign && campaignVehicle.PilotIndex >= 0 && campaignVehicle.RequiresCampaignPilot())
            {
                // A company vehicle with a campaign pilot is crewed by that pilot, as a mech is (the assigned
                // campaign pilots were written above).
                out << "ul Pilot                = " << (campaignWarriorCount + campaignVehicle.PilotIndex + 1) << '\n'
                    << '\n';
            }
            else
            {
                // A vehicle gets a crew of its own.
                numWarriors++;
                out << "ul Pilot                = " << numWarriors << '\n' << '\n';
                out << "[Warrior" << numWarriors << "]" << '\n';
                out << "st Profile=\"PCREWB\"" << '\n';
                out << "st Brain=\"pbrain\"" << '\n' << '\n';
            }

            partCommanders[static_cast<size_t>(partNumber)] = commanderID;
            partNumber++;
        }
    }

    if (cooperativeCampaign)
    {
        LogCampaignDeploy("MCLogistics: generated co-op scenario parts by commander: host=%u player2=%u player3=%u",
                          cooperativeCommanderParts[0], cooperativeCommanderParts[1], cooperativeCommanderParts[2]);
    }

    out << "[Parts]" << '\n';
    out << "ul NumParts = " << static_cast<int>(partNumber - 1) << '\n';
    out << "[Warriors]\n";
    out << "ul NumWarriors = " << numWarriors << '\n';
    out << "uc CaptureChance = 0\n\n";

    // A group per commander and lance: the numbers of the parts that follow each other with the same commander,
    // split at every four slots (the next group of the same commander counts up).
    partCommanders[static_cast<size_t>(partNumber)] = 0xff;
    int32_t currentCommander = partCommanders[static_cast<size_t>(firstForcePart)];
    int32_t partsSeen = 0;
    std::array<int32_t, 6> nextCooperativeGroup{};

    for (int32_t pass = 0; pass < 2; pass++)
    {
        const DropSlotTable& table = pass == 0 ? isSlots : clanSlots;
        int32_t groupNumber = 0;
        int32_t inGroup = 0;

        for (size_t index = 0; index < NumDropSlots;)
        {
            if (table[index / LanceSlots][index % LanceSlots].Part.lock() != nullptr)
            {
                partsSeen++;
                inGroup++;
            }

            index++;
            const int32_t nextCommander = partCommanders[static_cast<size_t>(firstForcePart + partsSeen)];

            if (index % LanceSlots != 0 && nextCommander == currentCommander)
            {
                continue;
            }

            if (inGroup > 0)
            {
                out << "[Commander" << currentCommander << "Group:" << groupNumber << "]" << '\n';
                out << "l[12] Mates             = ";

                for (int32_t mate = firstForcePart + partsSeen - inGroup; mate < firstForcePart + partsSeen; mate++)
                {
                    out << static_cast<int>(mate) << ", ";
                }

                for (int32_t count = 11 - inGroup; count > 0; count--)
                {
                    out << 0 << ", ";
                }

                out << 0 << '\n';

                if (cooperativeCampaign && currentCommander >= 0 &&
                    currentCommander < static_cast<int32_t>(nextCooperativeGroup.size()))
                {
                    nextCooperativeGroup[static_cast<size_t>(currentCommander)] =
                        std::max(nextCooperativeGroup[static_cast<size_t>(currentCommander)], groupNumber + 1);
                }

                if (nextCommander == currentCommander)
                {
                    groupNumber++;
                }
            }

            if (nextCommander != currentCommander)
            {
                groupNumber = 0;
            }

            currentCommander = nextCommander;
            inGroup = 0;
        }
    }

    if (cooperativeCampaign && !cooperativeScriptedPlayerParts.empty())
    {
        int32_t groupNumber = nextCooperativeGroup[static_cast<size_t>(scriptedOwnerCommander)];
        for (size_t offset = 0; offset < cooperativeScriptedPlayerParts.size(); offset += 12, groupNumber++)
        {
            const size_t count = std::min<size_t>(12, cooperativeScriptedPlayerParts.size() - offset);
            out << "[Commander" << scriptedOwnerCommander << "Group:" << groupNumber << "]\n";
            out << "l[12] Mates = ";
            for (size_t mate = 0; mate < 12; mate++)
            {
                out << (mate < count ? cooperativeScriptedPlayerParts[offset + mate] : 0)
                    << (mate + 1 == 12 ? '\n' : ',');
            }
            out << '\n';
        }
    }

    // The multiplayer scenario loader always expects an Objectives block, while the authored campaign FIT places
    // that block after [Campaign] (outside the preamble copied above). Preserve the campaign objectives and assign
    // them to the human side in co-op so the original mission script and win conditions still apply.
    if (cooperativeCampaign)
    {
        Assert(file.SeekBlock("Objectives") == 0, 0, "Could not find campaign scenario Objectives block");
        const int32_t timeLeft = file.Read<int32_t>("TimeLeft").value_or(-1);
        const MCFitResult<uint32_t> objectiveCountEntry = file.Read<uint32_t>("NumObjectives");
        Assert(objectiveCountEntry.has_value(), 0, "Could not read campaign objective count");
        const uint32_t objectiveCount = objectiveCountEntry.value_or(0);
        Assert(objectiveCount <= 9, objectiveCount, "Too many campaign objectives");
        out << "[Objectives]\n";
        out << "l TimeLeft = " << timeLeft << '\n';
        out << "ul NumObjectives = " << static_cast<unsigned long>(objectiveCount) << '\n';
        out << "ul NumInnerSphereObjectives = " << static_cast<unsigned long>(clanHome ? 0 : objectiveCount) << '\n';
        out << "ul NumClanObjectives = " << static_cast<unsigned long>(clanHome ? objectiveCount : 0) << "\n\n";

        for (uint32_t index = 0; index < objectiveCount; index++)
        {
            Assert(file.SeekBlock(std::format("Objective{}", index)) == 0, index,
                   "Could not find campaign objective block");
            const MCFitResult<std::string> nameEntry = file.Read<std::string>("Name");
            const MCFitResult<uint32_t> typeEntry = file.Read<uint32_t>("Type");
            const MCFitResult<float> objectiveTimeLeftEntry = file.Read<float>("TimeLeft");
            const MCFitResult<uint32_t> statusEntry = file.Read<uint32_t>("Status");
            Assert(nameEntry.has_value(), index, "Could not read campaign objective name");
            Assert(typeEntry.has_value(), index, "Could not read campaign objective type");
            Assert(objectiveTimeLeftEntry.has_value(), index, "Could not read campaign objective time limit");
            Assert(statusEntry.has_value(), index, "Could not read campaign objective status");
            const std::string name = nameEntry.value_or("");
            const uint32_t type = typeEntry.value_or(0);
            const float objectiveTimeLeft = objectiveTimeLeftEntry.value_or(0.0f);
            const uint32_t status = statusEntry.value_or(0);
            const int32_t points = file.Read<int32_t>("Points").value_or(0);
            const float radius = file.Read<float>("Radius").value_or(0.0f);
            out << "[Objective" << static_cast<unsigned long>(index) << "]\n";
            out << "st Name = \"" << name << "\"\n";
            out << "ul Type = " << static_cast<unsigned long>(type) << '\n';
            out << "f TimeLeft = " << static_cast<double>(objectiveTimeLeft) << '\n';
            out << "ul Status = " << static_cast<unsigned long>(status) << '\n';
            out << "l Points = " << points << '\n';
            out << "f Radius = " << static_cast<double>(radius) << "\n\n";
        }
    }

    if (cooperativeCampaign)
    {
        // The mission's trains, elemental carriers and buses: the blocks that say which parts they are made of.
        std::string missionText;
        MCFile missionFile;
        const int32_t opened = missionFile.Open(inName);
        Assert(opened == 0, static_cast<uint32_t>(opened), "Could not open input mission file");

        while (missionFile.Eof() == 0)
        {
            missionFile.ReadLine(line, 0x1ff);
            missionText += line.data();
            missionText += '\n';
        }

        const std::string carriers = CooperativeScenarioCarrierBlocks(missionText);
        LogCampaignDeploy("MCLogistics: co-op scenario %s carries %zu bytes of train, carrier and bus blocks",
                          std::string(scenarioName).c_str(), carriers.size());
        out << carriers;
    }

    out << '\n';
    out << "FITend" << '\n' << '\n';
    out.WriteFile(outName);
    return 0;
}

std::string CooperativeScenarioCarrierBlocks(std::string_view missionFileText)
{
    // A block's name, lower case, when the line opens one ("[Train0]"); empty otherwise.
    const auto blockName = [](std::string_view text) -> std::string
    {
        const size_t open = text.find_first_not_of(" \t");

        if (open == std::string_view::npos || text[open] != '[')
        {
            return {};
        }

        const size_t close = text.find(']', open);

        if (close == std::string_view::npos)
        {
            return {};
        }

        std::string name(text.substr(open + 1, close - open - 1));
        std::ranges::transform(name, name.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return name;
    };
    // Whether the block is one of the three lists or one of their numbered entries.
    const auto wanted = [](std::string_view name)
    {
        if (name == "trains" || name == "elemental carriers" || name == "busblock")
        {
            return true;
        }

        for (const std::string_view prefix : {std::string_view("train"), std::string_view("ecarrier"),
                                              std::string_view("bus")})
        {
            if (name.size() > prefix.size() && name.starts_with(prefix) &&
                std::ranges::all_of(name.substr(prefix.size()),
                                    [](unsigned char c) { return std::isdigit(c) != 0; }))
            {
                return true;
            }
        }

        return false;
    };

    std::string blocks;
    bool copying = false;
    size_t at = 0;

    while (at < missionFileText.size())
    {
        const size_t end = missionFileText.find('\n', at);
        std::string_view text =
            missionFileText.substr(at, end == std::string_view::npos ? std::string_view::npos : end - at);
        at = end == std::string_view::npos ? missionFileText.size() : end + 1;

        if (!text.empty() && text.back() == '\r')
        {
            text.remove_suffix(1);
        }

        if (text.contains("FITend"))
        {
            break;
        }

        if (const std::string name = blockName(text); !name.empty())
        {
            copying = wanted(name);
        }

        if (copying)
        {
            blocks += text;
            blocks += '\n';
        }
    }

    return blocks;
}

auto MCLogistics::FindMPMechList(uint32_t playerID, bool teammate) -> MCOptionalRef<MCLogMechList>
{
    const auto& lists = MpMechLists[teammate ? 0 : 1];
    const auto found = std::ranges::find_if(lists, [&](const std::unique_ptr<MCLogMechList>& list)
                                            { return list != nullptr && list->PlayerID == playerID; });

    if (found == lists.end())
    {
        // Write what is known about the lists to nomechlist.log for the bug report the assert asks for.
        MCTextStream log;
        log << "Deploying mech - isTeammate = " << (teammate ? 1 : 0) << '\n';
        log << "Player is " << MultiPlayer()->SessionManager->GetPlayer(playerID)->Name
            << "with id: " << static_cast<unsigned long>(playerID) << '\n';

        for (size_t i = 0; i < SidePlayers; i++)
        {
            log << "Sanity Check!!!" << '\n';
            log << "Friendly List DPID " << static_cast<int>(i) << " = ";

            if (MpMechLists[0][i] == nullptr)
            {
                log << "NULL List!";
            }
            else
            {
                log << static_cast<int>(MpMechLists[0][i]->PlayerID);
            }

            log << '\n';
            log << "Enemy List DPID " << static_cast<int>(i) << " = ";

            if (MpMechLists[1][i] == nullptr)
            {
                log << "NULL List!";
            }
            else
            {
                log << static_cast<int>(MpMechLists[1][i]->PlayerID);
            }

            log << '\n';
        }

        log.WriteFile("nomechlist.log");
    }

    Assert(found != lists.end(), 0, " Could not find a List to add mech to.  Save nomechlist.log file!!!!!!!!! ");

    // No list is none (the original went on with the end of the table; issue #25).
    if (found == lists.end())
    {
        return std::nullopt;
    }

    return **found;
}

auto MCLogistics::FindMPVehicleList(uint32_t playerID, bool teammate) -> MCOptionalRef<MCLogVehicleList>
{
    const auto& lists = MpVehicleLists[teammate ? 0 : 1];
    const auto found = std::ranges::find_if(lists, [&](const std::unique_ptr<MCLogVehicleList>& list)
                                            { return list != nullptr && list->PlayerID == playerID; });
    Assert(found != lists.end(), 0, " Could not find a List to add vehicle to ");

    if (found == lists.end())
    {
        return std::nullopt;
    }

    return **found;
}

auto MCLogistics::AddMechFromNetworkMessage(MCLogMechList& list, const MCDeployForce& force) const
    -> std::shared_ptr<MCLogMech>
{
    // netmechs.rsp lists three variants per mech name.
    const size_t nameIndex = static_cast<size_t>(force.NameIndex) * 3 + force.NameVariant;
    const std::shared_ptr<MCLogMech> mech = list.AddMech(NetListItem(NetMechNames, nameIndex), false, true,
                                                         MultiPlayer()->HomeTeamGroupID == SideGroupID(force));
    // The pilot goes into the network pilot list (unsorted, so at its head).
    MpWarriorList->AddWarrior(NetListItem(NetWarriorNames, force.PilotNameIndex), false);
    std::shared_ptr<MCLogWarrior> pilot;
    MpWarriorList->GetWarriorInfo(0, pilot);
    mech->NetworkPilot = pilot;
    ReadDeployItems(*mech, force);
    return mech;
}

auto MCLogistics::AddVehicleFromNetworkMessage(MCLogVehicleList& list, const MCDeployForce& force) const
    -> std::shared_ptr<MCLogVehicle>
{
    const std::shared_ptr<MCLogVehicle> vehicle =
        list.AddVehicle(NetListItem(NetVehicleNames, force.NameIndex), false, false,
                        MultiPlayer()->HomeTeamGroupID == SideGroupID(force));
    ReadDeployItems(*vehicle, force);
    return vehicle;
}

auto MCLogistics::YieldLocalSlotToClaim(size_t lance, size_t slot, int32_t incoming, std::string_view claimant) -> bool
{
    DeploySlot& deploy = DeploySlots[lance][slot];

    if ((deploy.Unit < 0 && deploy.Vehicle < 0) || MultiPlayer() == nullptr ||
        !MCCoopDeployment::BaseSlotClaimWins(incoming, MultiPlayer()->CheckInId))
    {
        return false;
    }

    // As the player taking the unit out of the slot by hand: out of the drop, its pilot free, its block gone.
    std::string unitName = "<nothing>";

    if (deploy.Unit >= 0)
    {
        std::shared_ptr<MCLogMech> mech;
        ForceMechList->GetMechInfo(deploy.Unit, mech);

        if (mech != nullptr)
        {
            mech->Deployed = false;
            AssignedWarriorList->SetDeployed(mech->PilotIndex, false);
            MCMechBriefBlock::Discard(mech->BriefBlock);
            unitName = mech->FileName;
        }
    }
    else
    {
        std::shared_ptr<MCLogVehicle> vehicle;
        ForceVehicleList->GetVehicleInfo(deploy.Vehicle, vehicle);

        if (vehicle != nullptr)
        {
            vehicle->Deployed = false;

            if (vehicle->PilotIndex >= 0)
            {
                AssignedWarriorList->SetDeployed(vehicle->PilotIndex, false);
            }

            MCMechBriefBlock::Discard(vehicle->BriefBlock);
            unitName = vehicle->FileName;
        }
    }

    deploy = {-1, -1};
    BriefingScreen->MpCalcTonnages();
    BriefingScreen->SetUpDeploy();

    if (Ticker != nullptr)
    {
        Ticker->SetString(std::format("{} claimed that drop slot at the same moment and has it now. Your unit is back "
                                      "in the reserve.",
                                      claimant));
    }

    LogCampaignDeploy("MCLogistics: base drop slot %zu:%zu given to commander %d (%s), who claimed it at the same "
                      "time; this machine's %s (commander %d) is back in the reserve",
                      lance, slot, incoming, std::string(claimant).c_str(), unitName.c_str(),
                      MultiPlayer()->CheckInId);
    return true;
}

auto MCLogistics::RemoveForceAtDropSlot(int32_t slotIndex, uint32_t playerID, bool teamTable) -> bool
{
    const auto lance = static_cast<size_t>(slotIndex) / LanceSlots;
    const auto slot = static_cast<size_t>(slotIndex) % LanceSlots;
    MCDropSlot& dropSlot = teamTable ? DropSlots[lance][slot] : OpponentDropSlots[lance][slot];
    const std::shared_ptr<MCLogPart> part = dropSlot.Part.lock();

    if (part == nullptr)
    {
        return false;
    }

    dropSlot.Part.reset();

    if (teamTable)
    {
        MCBriefingScreen& briefing = *BriefingScreen;
        briefing.MpCalcTonnages();

        if (const std::shared_ptr<MCBriefingBox> shown = briefing.BriefingBox.lock())
        {
            briefing.RemoveChild(*shown);
            briefing.BriefingBox.reset();
        }
    }

    if (MultiPlayer()->CooperativeCampaign && part->CooperativeOwnerID != 0)
    {
        if (part->PartType == 1)
        {
            auto& mech = static_cast<MCLogMech&>(*part);
            mech.Deployed = false;
            AssignedWarriorList->SetDeployed(mech.PilotIndex, false);
            MCMechBriefBlock::Discard(mech.BriefBlock);
        }
        else
        {
            auto& vehicle = static_cast<MCLogVehicle&>(*part);
            vehicle.Deployed = false;
            MCMechBriefBlock::Discard(vehicle.BriefBlock);
        }

        if (teamTable)
        {
            BriefingScreen->SetUpDeploy();
        }
        return true;
    }

    if (part->PartType != 1)
    {
        if (const MCOptionalRef<MCLogVehicleList> list = FindMPVehicleList(playerID, teamTable))
        {
            list->get().RemoveVehicle(static_cast<const MCLogVehicle&>(*part));
        }
    }
    else
    {
        const auto& mech = static_cast<const MCLogMech&>(*part);

        // Original behaviour (OB-098): the pilot is removed by its id compared as a byte.
        if (const std::shared_ptr<MCLogWarrior> pilot = mech.NetworkPilot.lock())
        {
            MpWarriorList->RemoveWarrior(static_cast<uint8_t>(pilot->Id));
        }

        if (const MCOptionalRef<MCLogMechList> list = FindMPMechList(playerID, teamTable))
        {
            list->get().RemoveMech(mech);
        }
    }

    // (The original painted the covered slot over a teammate's unit here; the screen draws its slots each frame.)
    return true;
}

auto LostPlayerHandler(int32_t answer) -> void
{
    if (answer == 1)
    {
        DoExit();
        return;
    }

    // Show HoldString (from HandleLostPlayer) with an OK button; it closes itself after five seconds.
    MCReusableDialog& dialog = *GlobalLog()->MessageDialog;
    dialog.SetText(HoldString);
    dialog.SetTwoButton(false);
    dialog.Callback = CancelBool;
    dialog.OkButton->Callback().SetExec(nullptr);
    dialog.OkButton->SetUpPicture("bh_okay.tga");
    dialog.OkButton->SetDownPicture("bg_okay.tga");
    dialog.OkButton->Disabled = false;
    dialog.Timeout = 5000;
    dialog.TimeoutResult = 1;
    dialog.Activate();
    dialog.KeepCallbacks = true;
}

auto LogisticsChatCallback(MCFidpMessage& message) -> void
{
    GlobalLog()->HandleChatMessage(message.FromID, message.Bytes());
}
