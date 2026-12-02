#include "stdafx.h"
#include "network/MCMultiPlayer.h"
#include "network/MCMultiPlayerHandlers.h"
#include "network/MCMPWorldStatePackets.h"
#include "abl/MCAblRoutines.h"
#include "abl/MCAblRuntime.h"
#include "ai/MCTacticalOrder.h"
#include "lib/MCFile.h"
#include "lib/MCFatal.h"
#include "linkup/MCFidpMessage.h"
#include "linkup/MCFidpPlayer.h"
#include "logistics/MCPreferencesMenu.h"
#include "main/MCCoopDiagnostics.h"
#include "main/MCGamePaths.h"
#include "main/MCLogistics.h"
#include "main/MCMissionGlobals.h"
#include "mission/MCScenario.h"
#include "mission/MCMission.h"
#include "mission/MCMissionResults.h"
#include "mission/MCMissionResultsScreen.h"
#include "logistics/MCTicker.h"
#include "object/MCArtilleryChunk.h"
#include "object/MCMechWarrior.h"
#include "object/MCBattleMech.h"
#include "object/MCGameObject.h"
#include "object/MCGroundVehicle.h"
#include "object/MCMasterComponent.h"
#include "object/MCMover.h"
#include "object/MCMoverGroup.h"
#include "object/MCObjectSystem.h"
#include "object/MCTurret.h"
#include "sound/MCRadio.h"
#include "sound/MCSoundSystem.h"
#include "terrain/MCTacticalMap.h"

// The multiplayer game's sends: the session messages (chat, check-in, setup, the scenario's start and end), the
// players' orders, and the server's updates of movers, turrets, weapons and the world, each packed into the message
// buffer.

namespace
{
    /// <summary>scenarioTime of a client's next player update to the server.</summary>
    /// <remarks>Original behaviour: a file static, so it carries over from one game to the next.</remarks>
    float NextPlayerUpdateTime = 0.0f;

    /// <summary>The most mover weapon-fire chunks one update message holds.</summary>
    constexpr int32_t MoverFireChunksPerMessage = 0x77;
    /// <summary>The most weapon-hit chunks one update message holds.</summary>
    constexpr size_t HitChunksPerMessage = 0x7d;

    /// <summary>Writes <paramref name="value"/> at <paramref name="offset"/> of <paramref name="buffer"/>.</summary>
    template <class T> void Put(std::span<uint8_t> buffer, size_t offset, const T& value)
    {
        std::memcpy(buffer.data() + offset, &value, sizeof(T));
    }

    /// <summary>
    /// The pilot of <paramref name="scenario"/> called <paramref name="callsign"/> that takes the host's mission
    /// results, with its index, or null. A mission can hold the name twice (the company's pilot in its unit and an
    /// authored pilot in none): the first match took the results, and where that was the one in no unit, the pilot the
    /// results screen shows kept the guest's own figures (test session, MIS0104 to MIS0201: "applied authoritative
    /// result ... pilot=HUNTER ... part=-1").
    /// </summary>
    std::pair<std::shared_ptr<MCMechWarrior>, uint32_t> CampaignResultsWarrior(const MCScenario& scenario,
                                                                               std::string_view callsign)
    {
        std::vector<std::pair<std::shared_ptr<MCMechWarrior>, uint32_t>> named;

        for (uint32_t index = 1; index <= scenario.NumWarriors(); index++)
        {
            if (std::shared_ptr<MCMechWarrior> warrior = scenario.Warrior(index);
                warrior != nullptr && warrior->Callsign == callsign)
            {
                named.emplace_back(std::move(warrior), index);
            }
        }

        const std::unique_ptr<bool[]> inUnit = std::make_unique<bool[]>(named.size());

        // In a unit that is in the mission. A mission's own stand-ins for the player's force (its authored player parts,
        // kept as empty placeholders with no part id) have pilots of the campaign's callsigns too, and each sits in its
        // placeholder mech: a test session still sent FALCON's, HITMAN's, HUNTER's and LYNX's results to those
        // (part=-1 in the guest's log of MIS0203 and MIS0204).
        for (size_t i = 0; i < named.size(); i++)
        {
            const auto mover = std::dynamic_pointer_cast<MCMover>(named[i].first->Vehicle.lock());
            inUnit[i] = mover != nullptr && MCCampaignResultsUnitInMission(mover->PartId);
        }

        const int32_t pick = MCCampaignResultsPilot(std::span<const bool>(inUnit.get(), named.size()));
        return pick < 0 ? std::pair<std::shared_ptr<MCMechWarrior>, uint32_t>{} : named[static_cast<size_t>(pick)];
    }

    /// <summary>An artillery chunk as the original's locals start (every field -1).</summary>
    MCArtilleryChunk EmptyArtilleryChunk()
    {
        MCArtilleryChunk chunk;
        chunk.CommanderId = -1;
        chunk.StrikeType = -1;
        chunk.CellRow = -1;
        chunk.CellCol = -1;
        chunk.Seconds = -1;
        chunk.Data = 0;
        return chunk;
    }
}

int32_t MCMultiPlayer::SendChat(uint32_t toID, std::string_view text)
{
    if (SessionManager == nullptr)
    {
        return -1;
    }

    constexpr size_t textOffset = sizeof(MCMPChatMessage);
    text = text.substr(0, MsgBufferSize - textOffset - 1);
    StartGuaranteedMessage(MCMPMessageType::Chat);
    MsgBuffer[textOffset - 1] = toID == 0 ? 1 : 0;
    std::memcpy(MsgBuffer.data() + textOffset, text.data(), text.size());
    MsgBuffer[textOffset + text.size()] = 0;
    const auto size = static_cast<uint32_t>(textOffset + text.size() + 1);
    SessionManager->SendMessageToGroup(toID, Outgoing(size));

    if (HandleOwnMessages)
    {
        const uint32_t myID = SessionManager->MyPlayer()->Id;
        MCFidpMessage message(myID, 0x200);
        message.FromID = myID;
        message.SetMessageBuffer(Built(size));
        ChatCallback(message);
    }

    return 0;
}

int32_t MCMultiPlayer::SendCampaignPurchaseRequest(MCCampaignPurchaseKind kind, std::string_view itemKey,
                                                  int32_t quantity)
{
    if (SessionManager == nullptr || !CooperativeCampaign || IsHost || quantity <= 0 || quantity > 0xffff ||
        itemKey.empty() || itemKey.size() >= MCMPCampaignPurchaseMessage{}.ItemKey.size())
    {
        return -1;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignPurchaseMessage>(MCMPMessageType::CampaignPurchaseRequest);
    if (++CampaignPurchaseRequestID == 0)
    {
        ++CampaignPurchaseRequestID;
    }
    FillCampaignPurchaseMessage(message, CampaignPurchaseRequestID, static_cast<uint8_t>(kind),
                                static_cast<uint16_t>(quantity), itemKey);
    PutMessage(message);
    SessionManager->SendMessageToServerGuaranteed(Outgoing(sizeof(message)));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignPurchaseCommit(MCCampaignPurchaseKind kind, std::string_view itemKey,
                                                  int32_t quantity, uint32_t requestID, uint8_t originSlot,
                                                  uint32_t firstMechID, uint16_t mechIDCount)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || quantity <= 0 || quantity > 0xffff ||
        itemKey.empty() || itemKey.size() >= MCMPCampaignPurchaseMessage{}.ItemKey.size())
    {
        return -1;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignPurchaseMessage>(MCMPMessageType::CampaignPurchaseCommit);
    if (++CampaignPurchaseSequence == 0)
    {
        ++CampaignPurchaseSequence;
    }
    message.RequestID = requestID;
    message.Sequence = CampaignPurchaseSequence;
    message.Kind = static_cast<uint8_t>(kind);
    message.Quantity = static_cast<uint16_t>(quantity);
    message.OriginSlot = originSlot;
    message.FirstMechID = firstMechID;
    message.MechIDCount = mechIDCount;
    message.ItemKey.fill('\0');
    std::memcpy(message.ItemKey.data(), itemKey.data(), itemKey.size());
    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(message)));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignPurchaseRejected(uint32_t playerID, MCCampaignPurchaseKind kind,
                                                    uint32_t requestID)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || requestID == 0)
    {
        return -1;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignPurchaseMessage>(MCMPMessageType::CampaignPurchaseRejected);
    FillCampaignPurchaseMessage(message, requestID, static_cast<uint8_t>(kind), 0, {});
    PutMessage(message);
    SessionManager->SendMessageToPlayerGuaranteed(playerID, Outgoing(sizeof(message)), true);
    return 0;
}

int32_t MCMultiPlayer::SendCampaignUnitProfileRequest(uint16_t unitIndex, bool isMech,
                                                     int32_t sharedResourcePoints,
                                                     std::span<const uint8_t> profile, uint32_t revisionAhead)
{
    if (SessionManager == nullptr || !CooperativeCampaign || IsHost || profile.empty() ||
        profile.size() > std::numeric_limits<uint16_t>::max())
    {
        return -1;
    }

    constexpr size_t headerSize = sizeof(MCMPUnitProfileChunkMessage);
    constexpr size_t chunkCapacity = 0x200 - headerSize;
    uint32_t transferID = ++CampaignUnitProfileTransferID;
    if (transferID == 0)
    {
        transferID = ++CampaignUnitProfileTransferID;
    }

    // Paced by the other machine's verifies like the save transfers (a ready-up sends one profile of about ten chunks
    // per unit, back to back: a force of thirteen units or more was a burst of 128 messages, the layer's limit for one
    // player, and the sender then removes that player from the game).
    std::vector<uint32_t> unresponsive;
    for (size_t offset = 0; offset < profile.size();)
    {
        WaitForCampaignTransferRoom(unresponsive);
        const uint16_t chunkSize = static_cast<uint16_t>(std::min(chunkCapacity, profile.size() - offset));
        auto message = StartGuaranteedMessage<MCMPUnitProfileChunkMessage>(
            MCMPMessageType::CampaignUnitProfileRequestChunk);
        message.TransferID = transferID;
        message.UnitIndex = unitIndex;
        message.IsMech = isMech ? 1 : 0;
        message.Rejected = 0;
        message.SharedResourcePoints = sharedResourcePoints;
        message.CampaignRevision = MCCoopProfileSync::RequestRevision(CooperativeCampaignRevision, revisionAhead);
        message.ProfileSize = static_cast<uint16_t>(profile.size());
        message.Offset = static_cast<uint32_t>(offset);
        message.ChunkSize = chunkSize;
        PutMessage(message);
        std::memcpy(MsgBuffer.data() + headerSize, profile.data() + offset, chunkSize);
        SessionManager->SendMessageToServerGuaranteed(Outgoing(headerSize + chunkSize));
        offset += chunkSize;
    }

    return 0;
}

int32_t MCMultiPlayer::SendCampaignUnitProfileCommit(uint16_t unitIndex, bool isMech,
                                                     int32_t sharedResourcePoints,
                                                     std::span<const uint8_t> profile, bool rejected)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || profile.empty() ||
        profile.size() > std::numeric_limits<uint16_t>::max())
    {
        return -1;
    }

    if (!rejected)
    {
        ++CooperativeCampaignRevision;
        if (CooperativeCampaignRevision == 0)
        {
            ++CooperativeCampaignRevision;
        }
    }

    constexpr size_t headerSize = sizeof(MCMPUnitProfileChunkMessage);
    constexpr size_t chunkCapacity = 0x200 - headerSize;
    uint32_t transferID = ++CampaignUnitProfileTransferID;
    if (transferID == 0)
    {
        transferID = ++CampaignUnitProfileTransferID;
    }

    // Paced by the guests' verifies, as in the request above.
    std::vector<uint32_t> unresponsive;
    for (size_t offset = 0; offset < profile.size();)
    {
        WaitForCampaignTransferRoom(unresponsive);
        const uint16_t chunkSize = static_cast<uint16_t>(std::min(chunkCapacity, profile.size() - offset));
        auto message = StartGuaranteedMessage<MCMPUnitProfileChunkMessage>(
            MCMPMessageType::CampaignUnitProfileCommitChunk);
        message.TransferID = transferID;
        message.UnitIndex = unitIndex;
        message.IsMech = isMech ? 1 : 0;
        message.Rejected = rejected ? 1 : 0;
        message.SharedResourcePoints = sharedResourcePoints;
        message.CampaignRevision = CooperativeCampaignRevision;
        message.ProfileSize = static_cast<uint16_t>(profile.size());
        message.Offset = static_cast<uint32_t>(offset);
        message.ChunkSize = chunkSize;
        PutMessage(message);
        std::memcpy(MsgBuffer.data() + headerSize, profile.data() + offset, chunkSize);
        SessionManager->SendMessageToGroup(0, Outgoing(headerSize + chunkSize));
        offset += chunkSize;
    }

    return 0;
}

int32_t MCMultiPlayer::SendCampaignPilotRequest(uint16_t mechIndex, uint32_t cooperativeMechID,
                                                std::string_view callsign)
{
    if (SessionManager == nullptr || !CooperativeCampaign || IsHost || cooperativeMechID == 0 ||
        callsign.size() >= MCMPCampaignPilotMessage{}.Callsign.size())
    {
        return -1;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignPilotMessage>(MCMPMessageType::CampaignPilotRequest);
    message.MechIndex = mechIndex;
    message.CooperativeMechID = cooperativeMechID;
    message.Rejected = 0;
    message.Callsign.fill('\0');
    std::memcpy(message.Callsign.data(), callsign.data(), callsign.size());
    PutMessage(message);
    SessionManager->SendMessageToServerGuaranteed(Outgoing(sizeof(message)));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignPilotCommit(uint16_t mechIndex, uint32_t cooperativeMechID,
                                               std::string_view callsign, bool rejected)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || cooperativeMechID == 0 ||
        callsign.size() >= MCMPCampaignPilotMessage{}.Callsign.size())
    {
        return -1;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignPilotMessage>(MCMPMessageType::CampaignPilotCommit);
    message.MechIndex = mechIndex;
    message.CooperativeMechID = cooperativeMechID;
    message.Rejected = rejected ? 1 : 0;
    message.Callsign.fill('\0');
    std::memcpy(message.Callsign.data(), callsign.data(), callsign.size());
    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(message)));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignMechAssignmentRequest(uint16_t mechIndex, uint32_t cooperativeMechID,
                                                          bool assignedToForce)
{
    if (SessionManager == nullptr || !CooperativeCampaign || IsHost || cooperativeMechID == 0)
    {
        return -1;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignMechAssignmentMessage>(
        MCMPMessageType::CampaignMechAssignmentRequest);
    message.MechIndex = mechIndex;
    message.CooperativeMechID = cooperativeMechID;
    message.AssignedToForce = assignedToForce ? 1 : 0;
    // The message starts with the previous message's bytes; the host treats a non-zero Rejected as a rejection notice.
    message.Rejected = 0;
    PutMessage(message);
    SessionManager->SendMessageToServerGuaranteed(Outgoing(sizeof(message)));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignMechAssignmentCommit(uint16_t mechIndex, uint32_t cooperativeMechID,
                                                         bool assignedToForce, bool rejected)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || cooperativeMechID == 0)
    {
        return -1;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignMechAssignmentMessage>(
        MCMPMessageType::CampaignMechAssignmentCommit);
    message.MechIndex = mechIndex;
    message.CooperativeMechID = cooperativeMechID;
    message.AssignedToForce = assignedToForce ? 1 : 0;
    message.Rejected = rejected ? 1 : 0;
    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(message)));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignSaleCommit(MCCampaignPurchaseKind kind, uint32_t unitID, uint8_t masterID,
                                              uint16_t quantity, std::string_view callsign, int32_t walletAfter)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost ||
        callsign.size() >= MCMPCampaignSaleMessage{}.Callsign.size())
    {
        return -1;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignSaleMessage>(MCMPMessageType::CampaignSaleCommit);
    message.Kind = static_cast<uint8_t>(kind);
    message.MasterID = masterID;
    message.Quantity = quantity;
    message.UnitID = unitID;
    message.WalletAfter = walletAfter;
    message.Callsign.fill('\0');
    std::memcpy(message.Callsign.data(), callsign.data(), callsign.size());
    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(message)));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignPilotResults(const MCMechWarrior& warrior)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || warrior.Callsign.empty())
    {
        return -1;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignPilotResultsMessage>(MCMPMessageType::CampaignPilotResults);
    // StartGuaranteedMessage preserves unassigned bytes from the previous packet, so terminate short callsigns.
    message.Callsign.fill('\0');
    message.Reserved.fill(0);
    const size_t callsignSize = std::min(warrior.Callsign.size(), message.Callsign.size() - 1);
    std::memcpy(message.Callsign.data(), warrior.Callsign.data(), callsignSize);
    message.Rank = warrior.Rank;
    std::copy_n(warrior.SkillRank, message.SkillRanks.size(), message.SkillRanks.begin());
    std::copy_n(warrior.SkillPoints, message.SkillPoints.size(), message.SkillPoints.begin());
    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(message)));
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: sent authoritative result scenarioTime={:.2f} resultsScreen={} pilot={} rank={} "
        "skills=[{:.2f},{:.2f},{:.2f},{:.2f}] "
        "gunnery={:.2f} gunneryPoints={:.2f}",
        ActualTime, EventsToMissionResultsScreen,
        warrior.Callsign, warrior.Rank, warrior.SkillRank[0], warrior.SkillRank[1], warrior.SkillRank[2],
        warrior.SkillRank[3], warrior.SkillRank[SkillGunnery], warrior.SkillPoints[SkillGunnery]));
    return 0;
}

void MCMultiPlayer::ReceiveCampaignPilotResults(std::string callsign, const MCCampaignPilotResultsState& state)
{
    if (!CooperativeCampaign || IsHost || callsign.empty())
    {
        return;
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: received authoritative result scenarioTime={:.2f} resultsScreen={} gathered={} pilot={} rank={} "
        "skills=[{:.2f},{:.2f},{:.2f},{:.2f}] gunnery={:.2f} gunneryPoints={:.2f}",
        ActualTime, EventsToMissionResultsScreen, CampaignPilotResultsGathered, callsign, state.Rank,
        state.SkillRanks[0], state.SkillRanks[1], state.SkillRanks[2], state.SkillRanks[3],
        state.SkillRanks[SkillGunnery], state.SkillPoints[SkillGunnery]));

    const auto apply = [&](MCMechWarrior& warrior, uint32_t scenarioIndex, std::string_view source)
    {
        std::array<float, NumSkills> skillsBefore{};
        std::copy_n(warrior.SkillRank, NumSkills, skillsBefore.begin());
        const float gunneryPointsBefore = warrior.SkillPoints[SkillGunnery];
        std::copy(state.SkillRanks.begin(), state.SkillRanks.end(), warrior.SkillRank);
        std::copy(state.SkillPoints.begin(), state.SkillPoints.end(), warrior.SkillPoints);
        warrior.CalcRank();
        warrior.Rank = state.Rank;
        const auto mover = std::dynamic_pointer_cast<MCMover>(warrior.Vehicle.lock());
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: applied authoritative result source={} scenarioTime={:.2f} resultsScreen={} pilot={} scenarioIndex={} "
            "part={} commander={} netPlayer={} rank={} skillsBefore=[{:.2f},{:.2f},{:.2f},{:.2f}] "
            "skillsAfter=[{:.2f},{:.2f},{:.2f},{:.2f}] gunneryPointsBefore={:.2f} gunneryPointsAfter={:.2f}",
            source, ActualTime, EventsToMissionResultsScreen, callsign, scenarioIndex,
            mover != nullptr ? mover->PartId : -1, mover != nullptr ? mover->GetCommanderId() : -1,
            mover != nullptr ? mover->NetPlayerId : -1, warrior.Rank, skillsBefore[0], skillsBefore[1],
            skillsBefore[2], skillsBefore[3], warrior.SkillRank[0], warrior.SkillRank[1], warrior.SkillRank[2],
            warrior.SkillRank[3], gunneryPointsBefore, warrior.SkillPoints[SkillGunnery]));
    };

    if (CampaignPilotResultsGathered && Scenario() != nullptr)
    {
        if (const auto [warrior, index] = CampaignResultsWarrior(*Scenario(), callsign); warrior != nullptr)
        {
            apply(*warrior, index, "immediate");
            return;
        }
    }

    const std::string queuedCallsign = callsign;
    PendingCampaignPilotResults[std::move(callsign)] = state;
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: queued authoritative result scenarioTime={:.2f} resultsScreen={} pilot={}",
                                                 ActualTime, EventsToMissionResultsScreen, queuedCallsign));
}

void MCMultiPlayer::ApplyPendingCampaignPilotResults()
{
    if (!CooperativeCampaign || IsHost || Scenario() == nullptr || PendingCampaignPilotResults.empty())
    {
        return;
    }

    // Each waiting result goes to the pilot of its callsign that is in a unit; one with no such pilot here stays
    // waiting, as before.
    for (auto pending = PendingCampaignPilotResults.begin(); pending != PendingCampaignPilotResults.end();)
    {
        const auto [warrior, index] = CampaignResultsWarrior(*Scenario(), pending->first);
        if (warrior == nullptr)
        {
            ++pending;
            continue;
        }

        const MCCampaignPilotResultsState state = pending->second;
        std::array<float, NumSkills> skillsBefore{};
        std::copy_n(warrior->SkillRank, NumSkills, skillsBefore.begin());
        const float gunneryPointsBefore = warrior->SkillPoints[SkillGunnery];
        std::copy(state.SkillRanks.begin(), state.SkillRanks.end(), warrior->SkillRank);
        std::copy(state.SkillPoints.begin(), state.SkillPoints.end(), warrior->SkillPoints);
        warrior->CalcRank();
        warrior->Rank = state.Rank;
        const auto mover = std::dynamic_pointer_cast<MCMover>(warrior->Vehicle.lock());
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: applied authoritative result source=queued scenarioTime={:.2f} resultsScreen={} pilot={} scenarioIndex={} "
            "part={} commander={} netPlayer={} rank={} skillsBefore=[{:.2f},{:.2f},{:.2f},{:.2f}] "
            "skillsAfter=[{:.2f},{:.2f},{:.2f},{:.2f}] gunneryPointsBefore={:.2f} gunneryPointsAfter={:.2f}",
            ActualTime, EventsToMissionResultsScreen, warrior->Callsign, index,
            mover != nullptr ? mover->PartId : -1, mover != nullptr ? mover->GetCommanderId() : -1,
            mover != nullptr ? mover->NetPlayerId : -1, warrior->Rank, skillsBefore[0], skillsBefore[1],
            skillsBefore[2], skillsBefore[3], warrior->SkillRank[0], warrior->SkillRank[1], warrior->SkillRank[2],
            warrior->SkillRank[3], gunneryPointsBefore, warrior->SkillPoints[SkillGunnery]));
        pending = PendingCampaignPilotResults.erase(pending);
    }
}

bool MCMultiPlayer::BeginCampaignMissionInstance(uint32_t instance)
{
    if (!CooperativeCampaign || instance == 0)
    {
        return false;
    }

    if (instance == ActiveCampaignMissionInstance)
    {
        return true;
    }

    if ((IsHost && instance != CampaignMissionInstanceCounter) ||
        (!IsHost && instance <= CampaignMissionInstanceCounter))
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: rejected stale campaign mission instance={} active={} last={}", instance,
            ActiveCampaignMissionInstance, CampaignMissionInstanceCounter));
        return false;
    }

    CampaignMissionInstanceCounter = instance;
    ActiveCampaignMissionInstance = instance;
    CampaignObjectiveUpdateSequence = 0;
    LastCampaignObjectiveUpdateSequence = 0;
    CampaignObjectiveResultsReceived = false;
    _CampaignObjectiveResourcePointsEarned = 0;
    CampaignScriptSoundPlayedMs.clear();
    CampaignCapturedCrateParts.clear();
    LogCooperativeCampaignDiagnostic(std::format("MCMP: objective sync began missionInstance={} scenario={}",
                                                  instance, GameConfiguration.CampaignScenario));
    return true;
}

int32_t MCMultiPlayer::SendCampaignObjectiveStatus(uint8_t objective, uint8_t status)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || ActiveCampaignMissionInstance == 0 ||
        Scenario() == nullptr || objective >= Scenario()->Objectives.Count() || status > 2 ||
        GameConfiguration.CampaignScenario.empty() ||
        GameConfiguration.CampaignScenario.size() >= MCMPCampaignObjectiveStatusMessage{}.ScenarioName.size())
    {
        return -1;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignObjectiveStatusMessage>(MCMPMessageType::CampaignObjectiveStatus);
    message.MissionInstance = ActiveCampaignMissionInstance;
    message.Sequence = ++CampaignObjectiveUpdateSequence;
    if (message.Sequence == 0)
    {
        message.Sequence = ++CampaignObjectiveUpdateSequence;
    }
    message.Objective = objective;
    message.Status = status;
    message.ScenarioName.fill('\0');
    std::memcpy(message.ScenarioName.data(), GameConfiguration.CampaignScenario.data(),
                std::min(GameConfiguration.CampaignScenario.size(), message.ScenarioName.size() - 1));
    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(message)));
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: sent objective status missionInstance={} scenario={} sequence={} objective={} status={}",
        message.MissionInstance, message.ScenarioName.data(), message.Sequence, message.Objective, message.Status));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignObjectiveResults(int32_t resourcePointsEarned)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || ActiveCampaignMissionInstance == 0 ||
        Scenario() == nullptr || GameConfiguration.CampaignScenario.empty() || resourcePointsEarned < 0 ||
        GameConfiguration.CampaignScenario.size() >= MCMPCampaignObjectiveResultsMessage{}.ScenarioName.size())
    {
        return -1;
    }

    const MCObjectiveList& objectives = Scenario()->Objectives;
    const bool hasTonnageBonus = objectives.Count() < MCObjectiveList::MaxObjectives &&
                                 objectives[objectives.Count()].Type == MCScenarioObjective::TonnageBonus;
    const int32_t count = objectives.Count() + (hasTonnageBonus ? 1 : 0);
    if (count < 0 || count > static_cast<int32_t>(MCMPCampaignObjectiveResultsMessage::MaxObjectives))
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: refused final objective snapshot count={}", count));
        return -1;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignObjectiveResultsMessage>(
        MCMPMessageType::CampaignObjectiveResults);
    message.MissionInstance = ActiveCampaignMissionInstance;
    message.FinalSequence = CampaignObjectiveUpdateSequence;
    message.ResourcePointsEarned = resourcePointsEarned;
    message.ObjectiveCount = static_cast<uint8_t>(count);
    message.ScenarioName.fill('\0');
    message.Types.fill(0);
    message.Statuses.fill(0);
    message.Points.fill(0);
    message.TonnageBonusName.fill('\0');
    std::memcpy(message.ScenarioName.data(), GameConfiguration.CampaignScenario.data(),
                std::min(GameConfiguration.CampaignScenario.size(), message.ScenarioName.size() - 1));
    for (int32_t index = 0; index < count; index++)
    {
        const MCScenarioObjective& objective = objectives[index];
        message.Types[static_cast<size_t>(index)] = static_cast<uint8_t>(objective.Type);
        message.Statuses[static_cast<size_t>(index)] = static_cast<uint8_t>(objective.Status);
        message.Points[static_cast<size_t>(index)] = objective.Points;
    }
    if (hasTonnageBonus)
    {
        const std::string& bonusName = objectives[objectives.Count()].Name;
        if (bonusName.size() >= message.TonnageBonusName.size())
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: refused final objective snapshot; tonnage bonus name is too long ({} chars)",
                bonusName.size()));
            return -1;
        }
        std::memcpy(message.TonnageBonusName.data(), bonusName.data(), bonusName.size());
    }

    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(message)));
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: sent final objective snapshot missionInstance={} scenario={} sequence={} objectives={} earnedRP={} "
        "tonnageBonusName={}",
        message.MissionInstance, message.ScenarioName.data(), message.FinalSequence, message.ObjectiveCount,
        message.ResourcePointsEarned, hasTonnageBonus ? objectives[objectives.Count()].Name : "<none>"));
    return 0;
}

bool MCMultiPlayer::ReceiveCampaignObjectiveStatus(const MCMPCampaignObjectiveStatusMessage& message)
{
    if (!CooperativeCampaign || IsHost || ActiveCampaignMissionInstance == 0 ||
        message.MissionInstance != ActiveCampaignMissionInstance || Scenario() == nullptr || Mission() == nullptr ||
        (Mission()->State != MCMissionState::Scenario && Mission()->State != MCMissionState::Results) ||
        CampaignObjectiveResultsReceived || message.Sequence == 0 ||
        message.Sequence <= LastCampaignObjectiveUpdateSequence || message.Status > 2 ||
        message.Objective >= Scenario()->Objectives.Count() ||
        std::string_view(message.ScenarioName.data()) != GameConfiguration.CampaignScenario)
    {
        return false;
    }

    const uint32_t previousStatus = Scenario()->Objectives.Status(message.Objective);
    if (Scenario()->Objectives.SetStatus(message.Objective, message.Status) != 0)
    {
        return false;
    }

    LastCampaignObjectiveUpdateSequence = message.Sequence;
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: applied host objective status missionInstance={} scenario={} sequence={} objective={} status={} previous={}",
        message.MissionInstance, message.ScenarioName.data(), message.Sequence, message.Objective, message.Status,
        previousStatus));
    return true;
}

bool MCMultiPlayer::ReceiveCampaignObjectiveResults(const MCMPCampaignObjectiveResultsMessage& message)
{
    if (!CooperativeCampaign || IsHost || ActiveCampaignMissionInstance == 0 ||
        message.MissionInstance != ActiveCampaignMissionInstance || Scenario() == nullptr || Mission() == nullptr ||
        (Mission()->State != MCMissionState::Scenario && Mission()->State != MCMissionState::Results) ||
        message.ResourcePointsEarned < 0 || message.FinalSequence < LastCampaignObjectiveUpdateSequence ||
        std::string_view(message.ScenarioName.data()) != GameConfiguration.CampaignScenario)
    {
        return false;
    }

    MCObjectiveList& objectives = Scenario()->Objectives;
    const int32_t expectedCount = objectives.Count() +
                                  (message.ObjectiveCount > objectives.Count() ? 1 : 0);
    if (message.ObjectiveCount != expectedCount ||
        message.ObjectiveCount > MCMPCampaignObjectiveResultsMessage::MaxObjectives)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: rejected final objective snapshot count={} localCount={} missionInstance={}",
            message.ObjectiveCount, objectives.Count(), message.MissionInstance));
        return false;
    }

    const bool includesTonnageBonus = message.ObjectiveCount > objectives.Count();
    if (includesTonnageBonus &&
        (message.Types[static_cast<size_t>(objectives.Count())] != MCScenarioObjective::TonnageBonus ||
         std::find(message.TonnageBonusName.begin(), message.TonnageBonusName.end(), '\0') ==
             message.TonnageBonusName.end()))
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: rejected malformed tonnage bonus result name missionInstance={} objectives={}",
            message.MissionInstance, message.ObjectiveCount));
        return false;
    }

    for (size_t index = 0; index < message.ObjectiveCount; index++)
    {
        const uint8_t type = message.Types[index];
        const uint8_t status = message.Statuses[index];
        if (type > MCScenarioObjective::TonnageBonus || status > MCScenarioObjective::Failed ||
            message.Points[index] < 0)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: rejected malformed final objective snapshot entry={} type={} status={} points={}", index,
                type, status, message.Points[index]));
            return false;
        }
    }

    for (size_t index = 0; index < message.ObjectiveCount; index++)
    {
        objectives[static_cast<int32_t>(index)].Type = message.Types[index];
        objectives[static_cast<int32_t>(index)].Status = message.Statuses[index];
        objectives[static_cast<int32_t>(index)].Points = message.Points[index];
    }
    if (includesTonnageBonus)
    {
        objectives[objectives.Count()].Name = message.TonnageBonusName.data();
    }

    LastCampaignObjectiveUpdateSequence = message.FinalSequence;
    CampaignObjectiveResultsReceived = true;
    _CampaignObjectiveResourcePointsEarned = message.ResourcePointsEarned;
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: applied final objective snapshot missionInstance={} scenario={} sequence={} objectives={} earnedRP={} "
        "tonnageBonusName={}",
        message.MissionInstance, message.ScenarioName.data(), message.FinalSequence, message.ObjectiveCount,
        message.ResourcePointsEarned, includesTonnageBonus ? objectives[objectives.Count()].Name : "<none>"));

    if (Mission()->State == MCMissionState::Results && Mission()->ResultsScreen != nullptr)
    {
        Mission()->ResultsScreen->ApplyCampaignResultsSnapshot(message.ResourcePointsEarned);
    }
    return true;
}

bool MCMultiPlayer::HasCampaignObjectiveResults() const
{
    return CooperativeCampaign && ActiveCampaignMissionInstance != 0 && CampaignObjectiveResultsReceived;
}

int32_t MCMultiPlayer::SendCampaignScriptCue(MCCampaignScriptCueKind kind, int32_t id, float x, float y, float z)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || ActiveCampaignMissionInstance == 0)
    {
        return -1;
    }

    if (kind != MCCampaignScriptCueKind::ObjectivePosition)
    {
        // A script may ask for the same line every tick while a condition holds; one cue covers the burst (a guest
        // drops a repeat within the same time anyway).
        const uint32_t now = MCPort::Milliseconds();
        const auto key = std::make_pair(static_cast<uint8_t>(kind), id);
        const auto sent = CampaignScriptSoundPlayedMs.find(key);

        if (sent != CampaignScriptSoundPlayedMs.end() && now - sent->second < CampaignScriptCueRepeatMs)
        {
            return 0;
        }

        CampaignScriptSoundPlayedMs[key] = now;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignScriptCueMessage>(MCMPMessageType::CampaignScriptCue);
    message.MissionInstance = ActiveCampaignMissionInstance;
    message.Id = id;
    message.X = x;
    message.Y = y;
    message.Z = z;
    message.Kind = static_cast<uint8_t>(kind);
    message.Reserved.fill(0);
    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(message)));
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: sent script cue missionInstance={} kind={} id={} at=({:.0f},{:.0f},{:.0f})", message.MissionInstance,
        message.Kind, message.Id, message.X, message.Y, message.Z));
    return 0;
}

void MCMultiPlayer::SendCampaignObjectivePosition(int32_t objective, float x, float y, float z)
{
    if (!CooperativeCampaign || !IsHost || Scenario() == nullptr || !Scenario()->Objectives.IsValid(objective))
    {
        return;
    }

    const std::array<float, 3> current = Scenario()->Objectives[objective].Position;

    if (current[0] != x || current[1] != y || current[2] != z)
    {
        SendCampaignScriptCue(MCCampaignScriptCueKind::ObjectivePosition, objective, x, y, z);
    }
}

bool MCMultiPlayer::AllowCampaignScriptSound(MCCampaignScriptCueKind kind, int32_t id)
{
    if (!CooperativeCampaign || IsHost)
    {
        return true;
    }

    const uint32_t now = MCPort::Milliseconds();
    const auto key = std::make_pair(static_cast<uint8_t>(kind), id);
    const auto played = CampaignScriptSoundPlayedMs.find(key);

    if (played != CampaignScriptSoundPlayedMs.end() && now - played->second < CampaignScriptCueRepeatMs)
    {
        return false;
    }

    CampaignScriptSoundPlayedMs[key] = now;
    return true;
}

bool MCMultiPlayer::ReceiveCampaignScriptCue(const MCMPCampaignScriptCueMessage& message)
{
    if (!CooperativeCampaign || IsHost || ActiveCampaignMissionInstance == 0 ||
        message.MissionInstance != ActiveCampaignMissionInstance || Scenario() == nullptr || Mission() == nullptr ||
        Mission()->State != MCMissionState::Scenario ||
        message.Kind > static_cast<uint8_t>(MCCampaignScriptCueKind::ObjectivePosition))
    {
        return false;
    }

    const auto kind = static_cast<MCCampaignScriptCueKind>(message.Kind);
    bool applied = true;

    switch (kind)
    {
        case MCCampaignScriptCueKind::Betty:
        {
            applied = message.Id >= 0 && SoundSystem() != nullptr && AllowCampaignScriptSound(kind, message.Id);
            if (applied)
            {
                SoundSystem()->PlayBettySample(static_cast<uint32_t>(message.Id));
            }
            break;
        }

        case MCCampaignScriptCueKind::Music:
        {
            applied = SoundSystem() != nullptr && AllowCampaignScriptSound(kind, message.Id);
            if (applied)
            {
                SoundSystem()->PlayAblDigitalMusic(message.Id);
            }
            break;
        }

        case MCCampaignScriptCueKind::ObjectivePosition:
        {
            if (!Scenario()->Objectives.IsValid(message.Id) || !std::isfinite(message.X) ||
                !std::isfinite(message.Y) || !std::isfinite(message.Z))
            {
                return false;
            }
            Scenario()->Objectives.SetPosition(message.Id, message.X, message.Y, message.Z);
            break;
        }
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: {} host script cue missionInstance={} kind={} id={} at=({:.0f},{:.0f},{:.0f})",
        applied ? "applied" : "skipped a repeated", message.MissionInstance, message.Kind, message.Id, message.X,
        message.Y, message.Z));
    return true;
}

int32_t MCMultiPlayer::SendCampaignMechSalvage(const MCBattleMech& mech)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || ActiveCampaignMissionInstance == 0 ||
        mech.PartId < 0 ||
        mech.NumBodyLocations() > std::numeric_limits<uint8_t>::max() ||
        mech.NumArmorLocations() > std::numeric_limits<uint8_t>::max() ||
        mech.Inventory.size() > std::numeric_limits<uint8_t>::max())
    {
        return -1;
    }

    size_t numCriticalSpaces = 0;
    for (int32_t location = 0; location < mech.NumBodyLocations(); location++)
    {
        numCriticalSpaces += mech.BodyAt(location).CriticalSpaces.size();
    }

    if (numCriticalSpaces > std::numeric_limits<uint16_t>::max())
    {
        return -1;
    }

    const size_t payloadSize = mech.NumArmorLocations() + static_cast<size_t>(mech.NumBodyLocations()) * 2 +
                               numCriticalSpaces * 2 + mech.Inventory.size() * 7;
    if (payloadSize > MsgBufferSize - sizeof(MCMPCampaignMechSalvageMessage))
    {
        return -1;
    }

    // The hits and critical hits queued so far (they are sent in batches, once a world-state interval) happened on the
    // host before this state was taken, and the state already includes them. Sent after it, they would land on a mech
    // the guests already hold as salvage: a late hit on a disabled mech destroys it (the guests' Uller went from
    // disabled to destroyed and lost its weapons while the host's stayed salvageable). Send them first, so every
    // guest applies the damage and then the state, in the host's order.
    SendWeaponHitUpdate();
    SendMoverCriticalHitUpdate();

    auto message = StartGuaranteedMessage<MCMPCampaignMechSalvageMessage>(MCMPMessageType::CampaignMechSalvage);
    message.MissionInstance = ActiveCampaignMissionInstance;
    message.PartId = mech.PartId;
    message.NumBodyLocations = static_cast<uint8_t>(mech.NumBodyLocations());
    message.NumArmorLocations = static_cast<uint8_t>(mech.NumArmorLocations());
    message.NumInventoryItems = static_cast<uint8_t>(mech.Inventory.size());
    message.NumCriticalSpaces = static_cast<uint16_t>(numCriticalSpaces);
    message.NumOther = mech.NumOther;
    message.NumWeapons = mech.NumWeapons;
    message.NumAmmos = mech.NumAmmos;
    message.Sensor = mech.Sensor;
    message.Status = static_cast<uint8_t>(mech.Status);
    message.NotMineYet = mech.NotMineYet ? 1 : 0;
    PutMessage(message);
    size_t offset = sizeof(message);
    const auto append = [&](const auto& value)
    {
        std::memcpy(MsgBuffer.data() + offset, &value, sizeof(value));
        offset += sizeof(value);
    };

    for (const MCArmorLocation& armor : mech.Armor)
    {
        append(static_cast<uint8_t>(static_cast<int32_t>(armor.CurArmor)));
    }

    for (int32_t location = 0; location < mech.NumBodyLocations(); location++)
    {
        const MCBodyLocation& body = mech.BodyAt(location);
        append(static_cast<uint8_t>(static_cast<int32_t>(body.CurInternalStructure)));
        append(static_cast<uint8_t>(body.DamageState));
    }

    for (int32_t location = 0; location < mech.NumBodyLocations(); location++)
    {
        for (const MCCriticalSpace& space : mech.BodyAt(location).CriticalSpaces)
        {
            append(space.InventoryID);
            append(static_cast<uint8_t>(space.Hit != 0));
        }
    }

    for (const MCInventoryItem& item : mech.Inventory)
    {
        append(item.MasterID);
        append(item.Health);
        append(static_cast<uint8_t>(item.Disabled != 0));
        append(item.Amount);
        append(item.BodyLocation);
        append(item.FacesForward);
    }

    std::vector<uint8_t> snapshot(MsgBuffer.begin(), MsgBuffer.begin() + offset);
    constexpr size_t headerSize = sizeof(MCMPCampaignMechSalvageChunkMessage);
    constexpr size_t chunkCapacity = 0x200 - headerSize;
    size_t chunkCount = 1;
    if (snapshot.size() <= 0x200)
    {
        // Preserve the proven single-packet path for normal-size snapshots.
        SessionManager->SendMessageToGroup(0, Outgoing(snapshot.size()));
    }
    else
    {
        uint32_t transferID = ++CampaignMechSalvageTransferID;
        if (transferID == 0)
        {
            transferID = ++CampaignMechSalvageTransferID;
        }

        chunkCount = 0;
        for (size_t chunkOffset = 0; chunkOffset < snapshot.size();)
        {
            const uint16_t chunkSize = static_cast<uint16_t>(std::min(chunkCapacity, snapshot.size() - chunkOffset));
            auto chunk = StartGuaranteedMessage<MCMPCampaignMechSalvageChunkMessage>(
                MCMPMessageType::CampaignMechSalvageChunk);
            chunk.MissionInstance = ActiveCampaignMissionInstance;
            chunk.TransferID = transferID;
            chunk.TotalSize = static_cast<uint32_t>(snapshot.size());
            chunk.Offset = static_cast<uint32_t>(chunkOffset);
            chunk.ChunkSize = chunkSize;
            PutMessage(chunk);
            std::memcpy(MsgBuffer.data() + headerSize, snapshot.data() + chunkOffset, chunkSize);
            SessionManager->SendMessageToGroup(0, Outgoing(headerSize + chunkSize));
            chunkOffset += chunkSize;
            chunkCount++;
        }
    }

    const MCInventoryItem* sensorItem = mech.Sensor < mech.Inventory.size() ? &mech.Inventory[mech.Sensor] : nullptr;
    const int32_t sensorMasterID = sensorItem != nullptr ? sensorItem->MasterID : -1;
    const int32_t sensorHealth = sensorItem != nullptr ? sensorItem->Health : -1;
    const int32_t sensorExpectedHealth =
        sensorMasterID >= 0 ? static_cast<int8_t>(MasterComponentList[static_cast<size_t>(sensorMasterID)].Health) : -1;
    const bool sensorDisplayEligible = sensorItem != nullptr && sensorHealth == sensorExpectedHealth;
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: sent host salvage state missionInstance={} part={} bodyLocations={} armorLocations={} other={} weapons={} ammo={} "
        "sensor={} sensorMasterID={} sensorHealth={} sensorExpectedHealth={} sensorDisplayEligible={} inventory={} "
        "criticalSpaces={} bytes={} chunks={}",
        message.MissionInstance, mech.PartId, mech.NumBodyLocations(), mech.NumArmorLocations(), mech.NumOther,
        mech.NumWeapons, mech.NumAmmos,
        mech.Sensor, sensorMasterID, sensorHealth, sensorExpectedHealth, sensorDisplayEligible, mech.Inventory.size(),
        numCriticalSpaces, offset, chunkCount));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignCrateCapture(MCGameObject& object, int32_t captorPartId,
                                               uint8_t radioMessage)
{
    constexpr size_t MaxGameNetworkPacketSize = 0x200;
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || ActiveCampaignMissionInstance == 0 ||
        object.PartId < 0 || object.IsCaptured() == 0 ||
        (object.ObjectClass != MCObjectClass::GroundVehicle && object.IsBuilding() == 0) ||
        GameConfiguration.CampaignScenario.empty() ||
        GameConfiguration.CampaignScenario.size() >= MCMPCampaignCrateCaptureMessage{}.ScenarioName.size() ||
        (radioMessage != std::to_underlying(MCRadioMessageType::CapturedBuilding) &&
         radioMessage != std::to_underlying(MCRadioMessageType::CapturedVehicle)))
    {
        return -1;
    }

    const std::span<const MCSalvageItem> salvage = object.GetSalvage();
    const size_t maxSalvageItems =
        (MaxGameNetworkPacketSize - sizeof(MCMPCampaignCrateCaptureMessage)) / sizeof(MCSalvageItem);
    if (salvage.size() > maxSalvageItems || salvage.size() > std::numeric_limits<uint16_t>::max() ||
        std::ranges::any_of(salvage, [](const MCSalvageItem& item)
                            { return item.ItemId >= NumMasterComponents() || item.NumItems == 0; }))
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: refused malformed captured crate snapshot part={} items={} capacity={}", object.PartId,
            salvage.size(), maxSalvageItems));
        return -1;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignCrateCaptureMessage>(MCMPMessageType::CampaignCrateCapture);
    message.MissionInstance = ActiveCampaignMissionInstance;
    message.PartId = object.PartId;
    message.CaptorPartId = captorPartId;
    message.SalvageCount = static_cast<uint16_t>(salvage.size());
    message.ObjectClass = static_cast<uint8_t>(object.ObjectClass);
    message.Alignment = static_cast<int8_t>(object.GetAlignment());
    message.CommanderId = static_cast<int8_t>(object.GetCommanderId());
    message.RadioMessage = radioMessage;
    message.ScenarioName.fill('\0');
    std::memcpy(message.ScenarioName.data(), GameConfiguration.CampaignScenario.data(),
                std::min(GameConfiguration.CampaignScenario.size(), message.ScenarioName.size() - 1));
    PutMessage(message);
    const size_t messageSize = sizeof(message) + salvage.size_bytes();
    if (!salvage.empty())
    {
        std::memcpy(MsgBuffer.data() + sizeof(message), salvage.data(), salvage.size_bytes());
    }
    SessionManager->SendMessageToGroup(0, Outgoing(messageSize));
    CampaignCapturedCrateParts.insert(object.PartId);
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: sent captured crate missionInstance={} scenario={} part={} class={} captorPart={} alignment={} commander={} items={} replay=0",
        message.MissionInstance, message.ScenarioName.data(), message.PartId, message.ObjectClass,
        message.CaptorPartId, message.Alignment, message.CommanderId, message.SalvageCount));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignCrateSalvageSnapshot()
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || ActiveCampaignMissionInstance == 0)
    {
        return -1;
    }

    std::vector<int32_t> capturedParts(CampaignCapturedCrateParts.begin(), CampaignCapturedCrateParts.end());
    std::ranges::sort(capturedParts);
    int32_t sent = 0;
    for (const int32_t partId : capturedParts)
    {
        const std::shared_ptr<MCBaseObject> base = ObjectList()->FindObjectFromPart(partId);
        const std::shared_ptr<MCGameObject> object =
            base != nullptr ? std::static_pointer_cast<MCGameObject>(base) : nullptr;
        if (object == nullptr || object->IsCaptured() == 0)
        {
            continue;
        }

        const uint8_t notification = object->ObjectClass == MCObjectClass::GroundVehicle
                                         ? std::to_underlying(MCRadioMessageType::CapturedVehicle)
                                         : std::to_underlying(MCRadioMessageType::CapturedBuilding);
        if (SendCampaignCrateCapture(*object, -1, notification) == 0)
        {
            sent++;
            // This is a final-state replay; guests deduplicate by mission instance and authored part ID, including
            // the capture radio notification, while still reapplying any missing crate/UI state.
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: replayed captured crate in final salvage snapshot missionInstance={} part={}",
                ActiveCampaignMissionInstance, partId));
        }
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: sent final captured crate snapshot missionInstance={} crates={}", ActiveCampaignMissionInstance,
        sent));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignMapReveal(int8_t teamId, float radius, float x, float y)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || ActiveCampaignMissionInstance == 0 ||
        !IsCampaignMapRevealTeamValid(teamId) || !std::isfinite(radius) || radius < 0.0f || !std::isfinite(x) ||
        !std::isfinite(y) ||
        GameConfiguration.CampaignScenario.empty() ||
        GameConfiguration.CampaignScenario.size() >= MCMPCampaignMapRevealMessage{}.ScenarioName.size())
    {
        return -1;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignMapRevealMessage>(MCMPMessageType::CampaignMapReveal);
    message.MissionInstance = ActiveCampaignMissionInstance;
    message.TeamId = teamId;
    message.Radius = radius;
    message.X = x;
    message.Y = y;
    message.ScenarioName.fill('\0');
    message.Reserved.fill(0);
    std::memcpy(message.ScenarioName.data(), GameConfiguration.CampaignScenario.data(),
                GameConfiguration.CampaignScenario.size());
    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(message)));
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: sent authored campaign map reveal missionInstance={} scenario={} team={} radius={} center=({}, {})",
        message.MissionInstance, message.ScenarioName.data(), static_cast<int>(message.TeamId), message.Radius,
        message.X, message.Y));
    return 0;
}

bool MCMultiPlayer::ShouldSendCampaignMapReveal(int8_t teamId, float radius, float x, float y)
{
    return CampaignMapRevealSends.ShouldSend(
        CampaignMapRevealKey{ActiveCampaignMissionInstance, teamId, radius, x, y}, CampaignMapRevealClockSeconds());
}

int32_t MCMultiPlayer::SendCampaignVehiclePilotOutcome(int32_t partId, bool died)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || ActiveCampaignMissionInstance == 0)
    {
        return -1;
    }

    auto message =
        StartGuaranteedMessage<MCMPCampaignVehiclePilotOutcomeMessage>(MCMPMessageType::CampaignVehiclePilotOutcome);
    message.MissionInstance = ActiveCampaignMissionInstance;
    message.PartId = partId;
    message.Died = died ? 1 : 0;
    message.Reserved.fill(0);
    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(message)));
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: sent campaign vehicle pilot outcome missionInstance={} part={} died={}", message.MissionInstance,
        message.PartId, died));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignMechPilotOutcome(int32_t partId, bool ejected)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || ActiveCampaignMissionInstance == 0)
    {
        return -1;
    }

    auto message =
        StartGuaranteedMessage<MCMPCampaignMechPilotOutcomeMessage>(MCMPMessageType::CampaignMechPilotOutcome);
    message.MissionInstance = ActiveCampaignMissionInstance;
    message.PartId = partId;
    message.Died = 1;
    message.Ejected = ejected ? 1 : 0;
    message.Reserved.fill(0);
    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(message)));
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: sent campaign mech pilot outcome missionInstance={} part={} died=true ejected={}", message.MissionInstance,
        message.PartId, ejected));
    return 0;
}

int32_t MCMultiPlayer::SendConfiguredMatchGaveUp()
{
    if (SessionManager == nullptr || !IsHost)
    {
        return -1;
    }

    StartGuaranteedMessage(MCMPMessageType::ConfiguredMatchGaveUp);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(MCFIGuaranteedMessageHeader)));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignMoverWithdrawn(int32_t partId)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || ActiveCampaignMissionInstance == 0)
    {
        return -1;
    }

    auto message =
        StartGuaranteedMessage<MCMPCampaignMoverWithdrawnMessage>(MCMPMessageType::CampaignMoverWithdrawn);
    message.MissionInstance = ActiveCampaignMissionInstance;
    message.PartId = partId;
    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(message)));
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP_WITHDRAW;event=sent;t={:.1f};missionInstance={};part={}", ScenarioTime, message.MissionInstance,
        message.PartId));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignMapPing(float x, float y)
{
    if (SessionManager == nullptr || !CooperativeCampaign || ActiveCampaignMissionInstance == 0)
    {
        return -1;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignMapPingMessage>(MCMPMessageType::CampaignMapPing);
    message.MissionInstance = ActiveCampaignMissionInstance;
    message.X = x;
    message.Y = y;
    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(message)));
    LogCooperativeCampaignDiagnostic(std::format("MCMP_PING;event=sent;t={:.1f};missionInstance={};at=({:.0f},{:.0f})",
                                                 ScenarioTime, message.MissionInstance, x, y));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignPause(bool paused)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || ActiveCampaignMissionInstance == 0)
    {
        return -1;
    }

    // Resuming is always allowed; starting a pause is not while the mission is starting up on any client or once it
    // is ending.
    if (paused && !HostPauseRefusal().empty())
    {
        return -1;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignPauseMessage>(MCMPMessageType::CampaignPause);
    message.MissionInstance = ActiveCampaignMissionInstance;
    message.Sequence = ++CampaignPauseSequence;
    message.Paused = paused ? 1 : 0;
    message.Reserved.fill(0);
    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(message)));
    CampaignPauseToggled = true;
    CampaignPauseToggledMs = MCPort::Milliseconds();
    ApplyCampaignPause(paused);
    return 0;
}

int32_t MCMultiPlayer::SendCampaignDifficulty()
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost)
    {
        return -1;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignDifficultyMessage>(MCMPMessageType::CampaignDifficulty);
    message.Difficulty = CampaignDifficultyOnWire(GameDifficulty);
    message.HostOptions = HostLaunchOptions();
    message.Reserved.fill(0);
    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(message)));
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: sent host difficulty={} baseDropZones={} enemyPlayerStrikes={}", message.Difficulty,
        (message.HostOptions & MCMPCampaignHostOptionBaseDropZones) != 0,
        (message.HostOptions & MCMPCampaignHostOptionEnemyPlayerStrikes) != 0));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignStartupDone()
{
    if (SessionManager == nullptr || !CooperativeCampaign || IsHost || ActiveCampaignMissionInstance == 0 ||
        CampaignStartupReported)
    {
        return -1;
    }

    auto message = StartGuaranteedMessage<MCMPCampaignStartupDoneMessage>(MCMPMessageType::CampaignStartupDone);
    message.MissionInstance = ActiveCampaignMissionInstance;
    message.CheckInId = static_cast<int8_t>(CheckInId);
    message.Reserved.fill(0);
    PutMessage(message);
    SessionManager->SendMessageToPlayerGuaranteed(HostID, Outgoing(sizeof(message)), true);
    CampaignStartupReported = true;
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: {} finished starting mission instance={} turn={} time={:.1f}", SessionManager->MyPlayer()->Name,
        message.MissionInstance, Turn, ActualTime));
    return 0;
}

void MCMultiPlayer::WaitForCampaignTransferRoom(std::vector<uint32_t>& unresponsive)
{
    if (SessionManager == nullptr)
    {
        return;
    }

    const size_t alreadyUnresponsive = unresponsive.size();

    if (SessionManager->WaitForVerifyRoom(CampaignTransferMaxUnverified, CampaignTransferVerifyTimeout, unresponsive))
    {
        return;
    }

    for (size_t i = alreadyUnresponsive; i < unresponsive.size(); i++)
    {
        const std::shared_ptr<MCFidpPlayer> player = SessionManager->GetPlayer(unresponsive[i]);
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: campaign save transfer stopped waiting for {} (player {}): no verify in {} ms with more than {} "
            "messages unverified",
            player != nullptr ? player->Name : std::string("?"), unresponsive[i], CampaignTransferVerifyTimeout.count(),
            CampaignTransferMaxUnverified));
    }
}

int32_t MCMultiPlayer::SendCampaignAdvance()
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost)
    {
        return -1;
    }

    MCFile save;
    const std::string savePath = GamePath(SavePath, GameConfiguration.Mission, ".sav");
    if (const int32_t result = save.Open(savePath); result != 0)
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: couldn't open host campaign save {} (error {})",
                                                      savePath, result));
        return result;
    }

    const uint32_t totalSize = save.GetLength();
    constexpr uint32_t MaxCampaignSaveTransferSize = 1024 * 1024;
    if (totalSize == 0 || totalSize > MaxCampaignSaveTransferSize)
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: refused host campaign save transfer size {}", totalSize));
        return -1;
    }

    std::vector<uint8_t> contents(totalSize);
    if (save.Read(contents) != static_cast<int32_t>(totalSize))
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: couldn't read complete host campaign save {}", savePath));
        return -1;
    }

    uint32_t fingerprint = 2166136261u;
    for (const uint8_t byte : contents)
    {
        fingerprint = (fingerprint ^ byte) * 16777619u;
    }
    fingerprint = fingerprint == 0 ? 1 : fingerprint;

    // MCSessionManager sends at most 0x200 bytes per DirectPlay message. Keep the
    // app-level chunks within that transport limit; larger payloads are silently
    // truncated before they reach the receiver.
    constexpr size_t chunkCapacity = 0x200 - sizeof(MCMPCampaignSaveChunkMessage);
    // The chunks are paced by the guests' verifies: sent in one burst, a save of 128 chunks got every guest removed.
    std::vector<uint32_t> unresponsive;
    for (uint32_t offset = 0; offset < totalSize;)
    {
        WaitForCampaignTransferRoom(unresponsive);
        const uint16_t chunkSize = static_cast<uint16_t>(std::min<size_t>(chunkCapacity, totalSize - offset));
        auto chunk = StartGuaranteedMessage<MCMPCampaignSaveChunkMessage>(MCMPMessageType::CampaignSaveChunk);
        chunk.TotalSize = totalSize;
        chunk.Offset = offset;
        chunk.Fingerprint = fingerprint;
        chunk.ChunkSize = chunkSize;
        chunk.Purpose = MCMPCampaignSavePurpose::MissionAdvance;
        chunk.SaveName.fill('\0');
        std::memcpy(chunk.SaveName.data(), GameConfiguration.Mission.data(),
                    std::min(GameConfiguration.Mission.size(), chunk.SaveName.size() - 1));
        PutMessage(chunk);
        std::memcpy(MsgBuffer.data() + sizeof(chunk), contents.data() + offset, chunkSize);
        SessionManager->SendMessageToGroup(0, Outgoing(sizeof(chunk) + chunkSize));
        offset += chunkSize;
    }

    WaitForCampaignTransferRoom(unresponsive);
    StartGuaranteedMessage(MCMPMessageType::CampaignAdvance);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(MCFIGuaranteedMessageHeader)));
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: sent authoritative campaign save {} bytes in {} chunks and requested party advance",
        totalSize, (totalSize + static_cast<uint32_t>(chunkCapacity) - 1) / static_cast<uint32_t>(chunkCapacity)));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignLobbyReload(std::string_view saveName, std::string_view scenario,
                                               int32_t resourcePoints)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || saveName.empty() || saveName.size() >= 32 ||
        saveName.find_first_of("\\/:") != std::string_view::npos || scenario.empty() ||
        scenario.size() >= MCMPCampaignSaveChunkMessage{}.Scenario.size())
    {
        return -1;
    }

    MCFile save;
    const std::string savePath = GamePath(SavePath, saveName, ".sav");
    if (const int32_t result = save.Open(savePath); result != 0)
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: couldn't open reloaded campaign save {} (error {})",
                                                      savePath, result));
        return result;
    }

    constexpr uint32_t MaxCampaignSaveTransferSize = 1024 * 1024;
    const uint32_t totalSize = save.GetLength();
    if (totalSize == 0 || totalSize > MaxCampaignSaveTransferSize)
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: refused reloaded campaign save size {}", totalSize));
        return -1;
    }

    std::vector<uint8_t> contents(totalSize);
    if (save.Read(contents) != static_cast<int32_t>(totalSize))
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: couldn't read complete reloaded campaign save {}", savePath));
        return -1;
    }

    uint32_t fingerprint = 2166136261u;
    for (const uint8_t byte : contents)
    {
        fingerprint = (fingerprint ^ byte) * 16777619u;
    }
    fingerprint = fingerprint == 0 ? 1 : fingerprint;

    // MCSessionManager sends at most 0x200 bytes per message: keep each chunk within it.
    constexpr size_t chunkCapacity = 0x200 - sizeof(MCMPCampaignSaveChunkMessage);
    // Paced by the guests' verifies, as in SendCampaignAdvance.
    std::vector<uint32_t> unresponsive;
    for (uint32_t offset = 0; offset < totalSize;)
    {
        WaitForCampaignTransferRoom(unresponsive);
        const uint16_t chunkSize = static_cast<uint16_t>(std::min<size_t>(chunkCapacity, totalSize - offset));
        auto chunk = StartGuaranteedMessage<MCMPCampaignSaveChunkMessage>(MCMPMessageType::CampaignSaveChunk);
        chunk.TotalSize = totalSize;
        chunk.Offset = offset;
        chunk.Fingerprint = fingerprint;
        chunk.ChunkSize = chunkSize;
        chunk.Purpose = MCMPCampaignSavePurpose::LobbyReload;
        chunk.SaveName.fill('\0');
        std::memcpy(chunk.SaveName.data(), saveName.data(), saveName.size());
        chunk.ResourcePoints = resourcePoints;
        chunk.Scenario.fill('\0');
        std::memcpy(chunk.Scenario.data(), scenario.data(), scenario.size());
        PutMessage(chunk);
        std::memcpy(MsgBuffer.data() + sizeof(chunk), contents.data() + offset, chunkSize);
        SessionManager->SendMessageToGroup(0, Outgoing(sizeof(chunk) + chunkSize));
        offset += chunkSize;
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: sent reloaded campaign save {} ({} bytes, scenario {}, {} resource points) to the guests", saveName,
        totalSize, scenario, resourcePoints));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignIdentitySave(std::string_view saveName)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || saveName.empty() || saveName.size() >= 32 ||
        saveName.find_first_of("\\/:") != std::string_view::npos)
    {
        return -1;
    }

    const std::string savePath = GamePath(SavePath, saveName, ".sav");
    MCFile save;
    if (const int32_t result = save.Open(savePath); result != 0)
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: couldn't open startup company save {} (error {})",
                                                      savePath, result));
        return result;
    }

    const uint32_t totalSize = save.GetLength();
    constexpr uint32_t MaxCampaignSaveTransferSize = 1024 * 1024;
    if (totalSize == 0 || totalSize > MaxCampaignSaveTransferSize)
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: refused startup company save size {}", totalSize));
        return -1;
    }

    if (SendCampaignMoverProtocolVersion() != 0)
    {
        return -1;
    }

    // The party plays at the host's difficulty from the start (also sent before each mission and on a change).
    SendCampaignDifficulty();

    std::vector<uint8_t> contents(totalSize);
    if (save.Read(contents) != static_cast<int32_t>(totalSize))
    {
        return -1;
    }

    uint32_t fingerprint = 2166136261u;
    for (const uint8_t byte : contents)
    {
        fingerprint = (fingerprint ^ byte) * 16777619u;
    }
    fingerprint = fingerprint == 0 ? 1 : fingerprint;
    constexpr size_t chunkCapacity = 0x200 - sizeof(MCMPCampaignSaveChunkMessage);
    // Paced by the guests' verifies, as in SendCampaignAdvance.
    std::vector<uint32_t> unresponsive;
    for (uint32_t offset = 0; offset < totalSize;)
    {
        WaitForCampaignTransferRoom(unresponsive);
        const uint16_t chunkSize = static_cast<uint16_t>(std::min<size_t>(chunkCapacity, totalSize - offset));
        auto chunk = StartGuaranteedMessage<MCMPCampaignSaveChunkMessage>(MCMPMessageType::CampaignSaveChunk);
        chunk.TotalSize = totalSize;
        chunk.Offset = offset;
        chunk.Fingerprint = fingerprint;
        chunk.ChunkSize = chunkSize;
        chunk.Purpose = MCMPCampaignSavePurpose::StartupIdentity;
        chunk.SaveName.fill('\0');
        std::memcpy(chunk.SaveName.data(), saveName.data(), saveName.size());
        PutMessage(chunk);
        std::memcpy(MsgBuffer.data() + sizeof(chunk), contents.data() + offset, chunkSize);
        SessionManager->SendMessageToGroup(0, Outgoing(sizeof(chunk) + chunkSize));
        offset += chunkSize;
    }

    LogCooperativeCampaignDiagnostic(std::format("MCMP: sent startup company save {} bytes fingerprint={:08x}",
                                                  totalSize, fingerprint));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignMoverProtocolVersion()
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost)
    {
        return -1;
    }
    auto message = StartGuaranteedMessage<MCMPCampaignMoverProtocolVersionMessage>(
        MCMPMessageType::CampaignMoverProtocolVersion);
    message.Version = MCMPCampaignMoverProtocolVersion;
    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(message)));
    CooperativeCampaignProtocolCompatible = true;
    LogCooperativeCampaignDiagnostic(std::format("MCMP: advertised campaign mover protocol version {}",
                                                  MCMPCampaignMoverProtocolVersion));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignIdentitySaveAck(uint32_t fingerprint, bool accepted)
{
    if (SessionManager == nullptr || IsHost || fingerprint == 0)
    {
        return -1;
    }
    auto message = StartGuaranteedMessage<MCMPCampaignIdentitySaveAckMessage>(
        MCMPMessageType::CampaignIdentitySaveAck);
    message.Fingerprint = fingerprint;
    message.Accepted = accepted ? 1 : 0;
    message.ProtocolVersion = CooperativeCampaignProtocolCompatible ? MCMPCampaignMoverProtocolVersion : 0;
    PutMessage(message);
    SessionManager->SendMessageToServerGuaranteed(Outgoing(sizeof(message)));
    return 0;
}

int32_t MCMultiPlayer::CaptureCooperativeCampaignMissionStartSave()
{
    if (!CooperativeCampaign || !IsHost || GlobalLog() == nullptr ||
        GlobalLog()->CooperativeCampaignSaveName.empty())
    {
        return -1;
    }

    const std::string saveName = GlobalLog()->CooperativeCampaignSaveName;
    if (const int32_t result = MCLogistics::SaveCampaign(saveName); result != 0)
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: couldn't save pre-mission campaign state {} (error {})",
                                                      saveName, result));
        return result;
    }

    MCFile save;
    const std::string savePath = GamePath(SavePath, saveName, ".sav");
    if (const int32_t result = save.Open(savePath); result != 0)
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: couldn't open pre-mission campaign save {} (error {})",
                                                      savePath, result));
        return result;
    }

    constexpr uint32_t MaxCampaignSaveTransferSize = 1024 * 1024;
    const uint32_t totalSize = save.GetLength();
    if (totalSize == 0 || totalSize > MaxCampaignSaveTransferSize)
    {
        save.Close();
        LogCooperativeCampaignDiagnostic(std::format("MCMP: refused pre-mission campaign save size {}", totalSize));
        return -1;
    }

    std::vector<uint8_t> snapshot(totalSize);
    if (save.Read(snapshot) != static_cast<int32_t>(totalSize))
    {
        save.Close();
        LogCooperativeCampaignDiagnostic("MCMP: couldn't read complete pre-mission campaign save");
        return -1;
    }
    save.Close();

    CooperativeCampaignMissionStartSave = std::move(snapshot);
    CooperativeCampaignMissionStartSaveName = saveName;
    LogCooperativeCampaignDiagnostic(std::format("MCMP: captured pre-mission campaign save {} ({} bytes)", saveName,
                                                  totalSize));
    return 0;
}

int32_t MCMultiPlayer::RestoreCooperativeCampaignMissionStartSave()
{
    if (!CooperativeCampaign || !IsHost || CooperativeCampaignMissionStartSave.empty() ||
        CooperativeCampaignMissionStartSaveName.empty())
    {
        LogCooperativeCampaignDiagnostic("MCMP: no authoritative pre-mission campaign save is available to restore");
        return -1;
    }

    const std::string savePath = GamePath(SavePath, CooperativeCampaignMissionStartSaveName, ".sav");
    MCFile save;
    if (const int32_t result = save.Create(savePath); result != 0)
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: couldn't create restored campaign save {} (error {})",
                                                      savePath, result));
        return result;
    }

    const int32_t written = save.Write(CooperativeCampaignMissionStartSave);
    save.Close();
    if (written != static_cast<int32_t>(CooperativeCampaignMissionStartSave.size()))
    {
        LogCooperativeCampaignDiagnostic("MCMP: couldn't write complete pre-mission campaign save");
        return -1;
    }

    LogCooperativeCampaignDiagnostic(std::format("MCMP: restored pre-mission campaign save {} ({} bytes)",
                                                  CooperativeCampaignMissionStartSaveName,
                                                  CooperativeCampaignMissionStartSave.size()));
    return 0;
}

int32_t MCMultiPlayer::SendCampaignResultsReady()
{
    if (SessionManager == nullptr || !CooperativeCampaign || CheckInId < 0 ||
        static_cast<size_t>(CheckInId) >= CampaignResultsReady.size())
    {
        return -1;
    }

    CampaignResultsReady[static_cast<size_t>(CheckInId)] = true;
    auto ready = StartGuaranteedMessage<MCMPCampaignResultsReadyMessage>(MCMPMessageType::CampaignResultsReady);
    ready.CheckInId = static_cast<int8_t>(CheckInId);
    ready.Ready = 1;
    PutMessage(ready);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(ready)));
    return 0;
}

int32_t MCMultiPlayer::SendPlayerCheckIn()
{
    auto checkIn = StartGuaranteedMessage<MCMPPlayerCheckInMessage>(MCMPMessageType::PlayerCheckIn);
    checkIn.CheckInId = static_cast<int8_t>(CheckInId);
    checkIn.HomeTeam = static_cast<int8_t>(HomeTeam);
    PutMessage(checkIn);

    if (CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: sending scenario check-in role={} player={} checkInId={} homeTeam={} prepareReceived={}",
            IsServer ? "host" : "guest", SessionManager->MyPlayer()->Name, CheckInId, HomeTeam,
            PrepareScenarioReceived));
    }

    if (!IsServer)
    {
        SessionManager->SendMessageToServerGuaranteed(Outgoing(sizeof(MCMPPlayerCheckInMessage)));
    }
    else
    {
        HandleAppPlayerCheckIn(SessionManager->MyPlayer()->Id, Built(sizeof(MCMPPlayerCheckInMessage)));
    }

    return 0;
}

int32_t MCMultiPlayer::SendPlayerSetup(uint32_t toID, uint32_t setupInnerSphereGroupID, uint32_t setupClanGroupID)
{
    auto setup = StartGuaranteedMessage<MCMPPlayerSetupMessage>(MCMPMessageType::PlayerSetup);
    setup.AllPlayerGroupID = AllPlayerGroupID;
    setup.ClanGroupID = setupClanGroupID;
    setup.InnerSphereGroupID = setupInnerSphereGroupID;
    PutMessage(setup);

    if (NumPlayers() > 1)
    {
        if (toID == 0)
        {
            SessionManager->SendMessageToGroup(0, Outgoing(sizeof(MCMPPlayerSetupMessage)));
        }
        else
        {
            SessionManager->SendMessageToPlayerGuaranteed(toID, Outgoing(sizeof(MCMPPlayerSetupMessage)), true);
        }
    }

    if (HandleOwnMessages)
    {
        HandleAppPlayerSetup(SessionManager->MyPlayer()->Id, MsgBuffer);
    }

    return 0;
}

int32_t MCMultiPlayer::SendStartPlanning()
{
    StartGuaranteedMessage(MCMPMessageType::StartPlanning);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(MCFIGuaranteedMessageHeader)));

    if (HandleOwnMessages)
    {
        HandleAppStartPlanning(SessionManager->MyPlayer()->Id, Built(sizeof(MCFIGuaranteedMessageHeader)));
        PlayerCheckedIn.fill(0);
        ResetCampaignDeploymentReadyCooldowns();
    }

    return 0;
}

bool MCMultiPlayer::IsReadyForBattle(int32_t playerNumber) const
{
    return playerNumber >= 0 && static_cast<size_t>(playerNumber) < PlayerCheckedIn.size() &&
           PlayerCheckedIn[static_cast<size_t>(playerNumber)] != 0;
}

bool MCMultiPlayer::CampaignUnreadyCooldownActive(int32_t playerNumber) const
{
    if (playerNumber < 0 || static_cast<size_t>(playerNumber) >= CampaignUnreadyAvailableAt.size())
    {
        return false;
    }

    const std::chrono::steady_clock::time_point unreadyAvailableAt =
        CampaignUnreadyAvailableAt[static_cast<size_t>(playerNumber)];
    return unreadyAvailableAt != std::chrono::steady_clock::time_point{} &&
           std::chrono::steady_clock::now() < unreadyAvailableAt;
}

void MCMultiPlayer::RecordCampaignDeploymentReadyChange(int32_t playerNumber, bool isReady)
{
    if (playerNumber < 0 || static_cast<size_t>(playerNumber) >= CampaignUnreadyAvailableAt.size())
    {
        return;
    }

    CampaignUnreadyAvailableAt[static_cast<size_t>(playerNumber)] =
        isReady ? std::chrono::steady_clock::now() + CampaignReadyCooldown : std::chrono::steady_clock::time_point{};
}

void MCMultiPlayer::ResetCampaignDeploymentReadyCooldowns()
{
    CampaignUnreadyAvailableAt.fill({});
}

int32_t MCMultiPlayer::SendReadyForBattle(bool isReady)
{
    if ((!isReady && !CooperativeCampaign) ||
        (CooperativeCampaign && (!InLogistics || InMission || PrepareScenarioReceived)))
    {
        return -1;
    }

    if (isReady && CooperativeCampaign && GlobalLog() != nullptr && !GlobalLog()->SyncCooperativeCampaignUnitProfiles())
    {
        LogCooperativeCampaignDiagnostic("MCMP: withheld ready-for-battle because a force profile did not synchronize");
        return -1;
    }

    if (CooperativeCampaign)
    {
        auto request = StartGuaranteedMessage<MCMPCampaignDeploymentReadyMessage>(
            MCMPMessageType::CampaignDeploymentReadyRequest);
        request.CheckInId = static_cast<int8_t>(CheckInId);
        request.Ready = isReady ? 1 : 0;
        PutMessage(request);

        if (IsHost)
        {
            HandleAppCampaignDeploymentReadyRequest(SessionManager->MyPlayer()->Id, Built(sizeof(request)));
        }
        else
        {
            SessionManager->SendMessageToPlayerGuaranteed(HostID, Outgoing(sizeof(request)), true);
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: sent co-op deployment readiness request host={} player={} slot={} ready={}", HostID,
                SessionManager->MyPlayer()->Name, CheckInId, isReady));
        }

        return 0;
    }

    const auto type = isReady ? MCMPMessageType::ReadyForBattle : MCMPMessageType::CampaignNotReadyForBattle;
    auto ready = StartGuaranteedMessage<MCMPPlayerCheckInMessage>(type);
    ready.CheckInId = static_cast<int8_t>(CheckInId);
    ready.HomeTeam = static_cast<int8_t>(HomeTeam);
    PutMessage(ready);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(MCMPPlayerCheckInMessage)));
    HandleAppReadyForBattle(SessionManager->MyPlayer()->Id, Built(sizeof(MCMPPlayerCheckInMessage)), isReady);
    return 0;
}

int32_t MCMultiPlayer::SendCampaignDeploymentReadyChanged(int32_t checkInId, bool isReady)
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost || checkInId < 0 ||
        static_cast<size_t>(checkInId) >= PlayerCheckedIn.size())
    {
        return -1;
    }

    auto changed = StartGuaranteedMessage<MCMPCampaignDeploymentReadyMessage>(
        MCMPMessageType::CampaignDeploymentReadyChanged);
    changed.CheckInId = static_cast<int8_t>(checkInId);
    changed.Ready = isReady ? 1 : 0;
    PutMessage(changed);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(changed)));
    HandleAppCampaignDeploymentReadyChanged(HostID, Built(sizeof(changed)));
    return 0;
}

void MCMultiPlayer::SendResetCampaignDeploymentReady()
{
    StartGuaranteedMessage(MCMPMessageType::CampaignDeploymentReadyReset);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(MCFIGuaranteedMessageHeader)));
}

int32_t MCMultiPlayer::HostPlayerNumber() const
{
    if (IsServer)
    {
        return CheckInId;
    }

    if (SessionManager == nullptr)
    {
        return -1;
    }

    for (const std::shared_ptr<MCFidpPlayer>& player : SessionManager->GetPlayers(nullptr))
    {
        if (player != nullptr && SessionManager->SpeaksForSession(player->Id))
        {
            return player->PlayerNumber;
        }
    }

    return -1;
}

int32_t MCMultiPlayer::SendPrepareScenario()
{
    if (CooperativeCampaign && IsHost && GlobalLog() != nullptr &&
        !GlobalLog()->ValidateCooperativeCampaignDeployment())
    {
        return -1;
    }

    if (CooperativeCampaign && IsHost && CaptureCooperativeCampaignMissionStartSave() != 0)
    {
        PlayerCheckedIn.fill(0);
        ResetCampaignDeploymentReadyCooldowns();
        if (GlobalLog() != nullptr && GlobalLog()->Ticker != nullptr)
        {
            GlobalLog()->Ticker->SetString("Unable to save campaign state. The mission was not started.");
        }
        return -1;
    }

    if (CooperativeCampaign && IsHost)
    {
        // Before each mission, so a guest that missed an earlier announcement still loads it at the host's difficulty.
        SendCampaignDifficulty();
    }

    StartGuaranteedMessage(MCMPMessageType::PrepareScenario);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(MCFIGuaranteedMessageHeader)));

    if (IsHost)
    {
        PlayerCheckedIn.fill(0);
        ResetCampaignDeploymentReadyCooldowns();
        PrepareScenarioReceived = true;

        if (GlobalLog() != nullptr)
        {
            GlobalLog()->HandlePrepareScenarioMessage();
        }
    }

    return 0;
}

int32_t MCMultiPlayer::SendStartScenario(std::span<const int32_t> playerValues, std::string_view missionName)
{
    uint32_t missionInstance = 0;
    if (CooperativeCampaign && IsHost)
    {
        CampaignMissionInstanceCounter++;
        if (CampaignMissionInstanceCounter == 0)
        {
            CampaignMissionInstanceCounter = 1;
        }
        missionInstance = CampaignMissionInstanceCounter;
        BeginCampaignMissionInstance(missionInstance);
    }

    if (CooperativeCampaign)
    {
        constexpr size_t nameOffset = sizeof(MCMPCampaignStartScenarioMessage);
        auto start = StartGuaranteedMessage<MCMPCampaignStartScenarioMessage>(MCMPMessageType::CampaignStartScenario);
        start.CampaignMissionInstance = missionInstance;
        const size_t numValues = std::min({static_cast<size_t>(std::max(NumPlayers(), 0)), playerValues.size(),
                                           start.PlayerValues.size()});
        for (size_t i = 0; i < numValues; ++i)
        {
            start.PlayerValues[i] = playerValues[i];
        }
        for (int32_t i = 0; i < NumMovers; ++i)
        {
            // A roster slot with no mover or no pilot starts with no flag. Refusing the start here left every player
            // on the loading screen for good, with nothing said (MIS0205, in a test session); the guests' side of
            // this message skips such a slot too (HandleAppStartScenario).
            const auto mover = RosterMover(i);
            const std::shared_ptr<MCMechWarrior> pilot = mover != nullptr ? mover->GetPilot() : nullptr;
            if (pilot == nullptr)
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP: campaign start: roster index {} has {}; started without its eject flag", i,
                    mover == nullptr ? "no mover" : "no pilot"));
            }
            start.MoverFlags[static_cast<size_t>(i)] = pilot != nullptr && pilot->EscapesThruEjection != 0 ? 1 : 0;
        }
        PutMessage(start);
        missionName = missionName.substr(0, MsgBufferSize - nameOffset - 1);
        std::memcpy(MsgBuffer.data() + nameOffset, missionName.data(), missionName.size());
        MsgBuffer[nameOffset + missionName.size()] = 0;
        const uint32_t size = static_cast<uint32_t>(nameOffset + missionName.size() + 1);
        if (size > 0x1ff)
        {
            Fatal(0, " Campaign start-scenario message exceeded transport packet limit ");
        }
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: sending campaign start-scenario missionInstance={} bytes={} participants={}", missionInstance,
            size, numValues));
        SessionManager->SendMessageToGroup(0, Outgoing(size));
        if (HandleOwnMessages)
        {
            HandleAppStartScenario(SessionManager->MyPlayer()->Id,
                                   std::span<const uint8_t>(MsgBuffer.data(), static_cast<size_t>(size)));
        }
        PlayerCheckedIn.fill(0);
        ResetCampaignDeploymentReadyCooldowns();
        // A player who dropped while the mission loaded still has its units in it, with nobody to command them: the
        // first network update of the running mission hands them to the host (UpdateClients).
        CampaignAbsentTakeoverPending = IsHost;
        return 0;
    }

    constexpr size_t nameOffset = sizeof(MCMPStartScenarioMessage);
    auto start = StartGuaranteedMessage<MCMPStartScenarioMessage>(MCMPMessageType::StartScenario);
    start.CampaignMissionInstance = 0;
    const size_t numValues =
        std::min({static_cast<size_t>(std::max(NumPlayers(), 0)), playerValues.size(), start.PlayerValues.size()});

    for (size_t i = 0; i < numValues; i++)
    {
        start.PlayerValues[i] = playerValues[i];
    }

    for (int32_t i = 0; i < NumMovers; i++)
    {
        std::shared_ptr<const MCMechWarrior> pilot = LockObject(MoverRoster[i])->GetPilot();
        Assert(pilot != nullptr, 0, " sendStartScenario: no pilot ");
        start.MoverFlags[i] = pilot != nullptr && pilot->EscapesThruEjection != 0 ? 1 : 0;
    }

    PutMessage(start);

    missionName = missionName.substr(0, MsgBufferSize - nameOffset - 1);
    std::memcpy(MsgBuffer.data() + nameOffset, missionName.data(), missionName.size());
    MsgBuffer[nameOffset + missionName.size()] = 0;
    const uint32_t size = static_cast<uint32_t>(nameOffset + missionName.size() + 1);
    SessionManager->SendMessageToGroup(0, Outgoing(size));

    if (HandleOwnMessages)
    {
        HandleAppStartScenario(SessionManager->MyPlayer()->Id,
                               std::span<const uint8_t>(MsgBuffer.data(), static_cast<size_t>(size)));
    }

    PlayerCheckedIn.fill(0);
    ResetCampaignDeploymentReadyCooldowns();
    return 0;
}

int32_t MCMultiPlayer::SendEndScenario(int32_t result)
{
    auto end = StartGuaranteedMessage<MCMPLongMessage>(MCMPMessageType::EndScenario);
    end.Value = result;
    PutMessage(end);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(MCMPLongMessage)));

    if (HandleOwnMessages)
    {
        HandleAppEndScenario(SessionManager->MyPlayer()->Id, MsgBuffer);
    }

    return 0;
}

int32_t MCMultiPlayer::SendQuitPromptEndScenario()
{
    if (SessionManager == nullptr || !CooperativeCampaign || !IsHost)
    {
        return -1;
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: the host ended mission instance={} from the quit prompt; telling the guests (result {})",
        ActiveCampaignMissionInstance, QuitPromptScenarioResult));
    return SendEndScenario(QuitPromptScenarioResult);
}

int32_t MCMultiPlayer::SendPlayerOrder(MCTacticalOrder& order, bool sortMovers, std::span<const int32_t> moverParts,
                                       std::span<const std::weak_ptr<MCMoverGroup>> groups, bool queuePlayerOrder)
{
    auto message = StartGuaranteedMessage<MCMPPlayerOrderMessage>(
        CooperativeCampaign ? MCMPMessageType::CampaignPlayerOrder : MCMPMessageType::PlayerOrder);
    message.CheckInId = static_cast<int8_t>(CheckInId);

    // The client clears its own movers' order queues for a stop order; the server sends the orders themselves. The
    // cleared orders made on the way are the original's (each takes an order id of the pilot).
    for (const int32_t part : moverParts)
    {
        auto mover = std::static_pointer_cast<MCMover>(ObjectList()->FindObjectFromPart(part));

        if (mover == nullptr || mover == LockObject(order.Target))
        {
            continue;
        }

        order.SetGroupFlag(mover->NetPlayerId, true);

        if (!queuePlayerOrder)
        {
            MCTacticalOrder clearOrder;
            clearOrder.Reset();
            clearOrder.SetId(*mover->GetPilot());

            if (order.Code == MCTacticalOrderCode::Stop)
            {
                mover->GetPilot()->ClearTacOrderQueue();
            }
        }
    }

    if (order.Code == MCTacticalOrderCode::MoveToPoint || order.Code == MCTacticalOrderCode::JumpToPoint)
    {
        message.OrderParam1 = std::bit_cast<uint32_t>(order.MoveParams.WayPath.Points[0]);
        message.OrderParam2 = std::bit_cast<uint32_t>(order.MoveParams.WayPath.Points[1]);
    }

    order.Pack();
    message.PackedOrder = {order.Data[0], order.Data[1]};
    uint8_t flags = sortMovers ? MCMPPlayerOrderFlags::SortMovers : 0;

    if (queuePlayerOrder)
    {
        flags |= MCMPPlayerOrderFlags::QueuePlayerOrder;
    }

    for (const std::weak_ptr<MCMoverGroup>& subject : groups)
    {
        const std::shared_ptr<MCMoverGroup> group = subject.lock();

        if (group == nullptr)
        {
            continue;
        }

        flags |= MCMPPlayerOrderFlags::Group(group->GetId());
        const std::vector<std::shared_ptr<MCMover>> groupMovers = group->GetMovers();
        const auto numGroupMovers = static_cast<int32_t>(groupMovers.size());

        for (int32_t j = 0; j < numGroupMovers && !queuePlayerOrder; j++)
        {
            MCTacticalOrder clearOrder;
            clearOrder.Reset();
            clearOrder.SetId(*groupMovers[j]->GetPilot());

            if (order.Code == MCTacticalOrderCode::Stop)
            {
                groupMovers[j]->GetPilot()->ClearTacOrderQueue();
            }
        }
    }

    message.Flags = flags;
    if (MultiPlayer() != nullptr && MultiPlayer()->InMission)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: sending multiplayer tactical order player={} code={} selectedParts={} groups={} waypoint=({}, {})",
            CheckInId, static_cast<int32_t>(order.Code), moverParts.size(), groups.size(),
            std::bit_cast<float>(message.OrderParam1), std::bit_cast<float>(message.OrderParam2)));
    }
    PutMessage(message);
    if (CooperativeCampaign)
    {
        Put(MsgBuffer, sizeof(MCMPPlayerOrderMessage), static_cast<uint16_t>(order.GroupFlags >> 12));
        MsgBuffer[sizeof(MCMPPlayerOrderMessage) + sizeof(uint16_t)] =
            static_cast<uint8_t>(order.PointLocalMoverId);
        SessionManager->SendMessageToServerGuaranteed(Outgoing(sizeof(MCMPCampaignPlayerOrderMessage)));
    }
    else
    {
        SessionManager->SendMessageToServerGuaranteed(Outgoing(sizeof(MCMPPlayerOrderMessage)));
    }
    return 0;
}

int32_t MCMultiPlayer::SendPlayerMoverGroup(int32_t groupId, std::span<const std::shared_ptr<MCMover>> movers,
                                            int32_t pointIndex)
{
    if (pointIndex >= static_cast<int32_t>(movers.size()) || pointIndex < 0 ||
        movers.size() > static_cast<size_t>(MaxLocalMovers))
    {
        return 0;
    }

    if (CooperativeCampaign)
    {
        auto message = StartGuaranteedMessage<MCMPCampaignPlayerMoverGroupMessage>(
            MCMPMessageType::CampaignPlayerMoverGroup);
        message.CheckInId = static_cast<int8_t>(CheckInId);
        message.GroupId = static_cast<int8_t>(groupId);
        std::vector<int32_t> localMoverIds;
        localMoverIds.reserve(movers.size());
        for (const std::shared_ptr<MCMover>& mover : movers)
        {
            if (mover == nullptr || mover->NetPlayerId < 0 || mover->NetPlayerId >= MaxLocalMovers)
            {
                return -1;
            }
            localMoverIds.push_back(mover->NetPlayerId);
        }
        // Campaign receivers resolve PointIndex in the sender's local mover roster, not in this group vector.
        if (!BuildCampaignPlayerMoverGroupMessage(message, localMoverIds, pointIndex))
        {
            return -1;
        }
        PutMessage(message);
        SessionManager->SendMessageToGroup(0, Outgoing(sizeof(message)));
        return 0;
    }

    auto message = StartGuaranteedMessage<MCMPPlayerMoverGroupMessage>(MCMPMessageType::PlayerMoverGroup);
    message.CheckInId = static_cast<int8_t>(CheckInId);
    message.GroupId = static_cast<int8_t>(groupId);
    uint16_t members = 0;
    for (const std::shared_ptr<MCMover>& mover : movers)
    {
        if (mover == nullptr || mover->NetPlayerId < 0 || mover->NetPlayerId >= 12)
        {
            return -1;
        }
        members |= static_cast<uint16_t>(1u << mover->NetPlayerId);
    }
    message.Members = static_cast<uint16_t>(members << 4 | movers[pointIndex]->NetPlayerId);
    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(MCMPPlayerMoverGroupMessage)));
    return 0;
}

int32_t MCMultiPlayer::SendPlayerArtillery(int32_t strikeType, const MCVector3D& location, int32_t seconds)
{
    auto message = StartGuaranteedMessage<MCMPPlayerArtilleryMessage>(MCMPMessageType::PlayerArtillery);
    MCArtilleryChunk chunk = EmptyArtilleryChunk();
    chunk.Build(CheckInId, strikeType, location, seconds);
    chunk.Pack();
    MCArtilleryChunk check = EmptyArtilleryChunk();
    check.Data = chunk.Data;
    check.Unpack();

    if (chunk.EqualTo(check) == 0)
    {
        Fatal(0, " MultiPlayer.sendPlayerArtillery: Artillery chunks don't match ");
    }

    message.TargetX = location.X;
    message.TargetY = location.Y;
    message.ArtilleryData = chunk.Data;
    PutMessage(message);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(MCMPPlayerArtilleryMessage)));
    return 0;
}

int32_t MCMultiPlayer::SendMoverUpdate()
{
    if (CooperativeCampaign)
    {
        constexpr size_t headerSize = sizeof(MCFIGuaranteedMessageHeader) + 4;
        constexpr size_t entriesPerPacket = (0x1ff - headerSize) / MCMPCampaignMoverUpdateEntrySize;
        const uint16_t sequence = MoverUpdateSequence++;
        for (int32_t first = 0; first < NumMovers; first += static_cast<int32_t>(entriesPerPacket))
        {
            const uint8_t count = static_cast<uint8_t>(
                std::min(static_cast<int32_t>(entriesPerPacket), NumMovers - first));
            StartGuaranteedMessage(MCMPMessageType::CampaignMoverUpdate);
            Put(MsgBuffer, 8, sequence);
            MsgBuffer[10] = static_cast<uint8_t>(first);
            MsgBuffer[11] = count;
            const size_t moveOffset = headerSize;
            const size_t statusOffset = moveOffset + static_cast<size_t>(count) * 4;
            const size_t orderOffset = statusOffset + static_cast<size_t>(count) * 4;
            // Then each unit's body facing and turret angle (version 20): the guests' copies are driven by this host,
            // and a vehicle turning on the spot to face a target changes neither its move chunk nor its status chunk.
            const size_t facingOffset = orderOffset + count;
            const size_t turretOffset = facingOffset + count;
            for (int32_t i = 0; i < count; ++i)
            {
                const auto mover = RosterMover(first + i);
                if (mover == nullptr || mover->GetPilot() == nullptr)
                {
                    // One empty or pilotless roster entry used to stop the whole update, freezing every unit on the
                    // guests (code review). The entry is marked skipped and the rest go out.
                    static MCOncePerMission<int32_t> loggedSkips;
                    if (loggedSkips.First(first + i))
                    {
                        LogCooperativeCampaignDiagnostic(std::format(
                            "MCMP: skipping incomplete roster entry in the campaign mover update sequence={} index={} "
                            "part={} populated={}",
                            sequence, first + i, mover != nullptr ? mover->PartId : -1, mover != nullptr));
                    }
                    Put(MsgBuffer, moveOffset + static_cast<size_t>(i) * 4, uint32_t{0});
                    Put(MsgBuffer, statusOffset + static_cast<size_t>(i) * 4, MCMPCampaignMoverSkippedStatus);
                    MsgBuffer[orderOffset + static_cast<size_t>(i)] = 0;
                    MsgBuffer[facingOffset + static_cast<size_t>(i)] = 0;
                    MsgBuffer[turretOffset + static_cast<size_t>(i)] = 0;
                    continue;
                }
                mover->BuildMoveChunk();
                mover->BuildStatusChunk();
                Put(MsgBuffer, moveOffset + static_cast<size_t>(i) * 4, mover->GetMoveChunk().Data);
                Put(MsgBuffer, statusOffset + static_cast<size_t>(i) * 4, mover->GetStatusChunk().Data);
                MsgBuffer[orderOffset + static_cast<size_t>(i)] =
                    static_cast<uint8_t>(mover->GetPilot()->CurTacOrder.Id);
                MsgBuffer[facingOffset + static_cast<size_t>(i)] = MCEncodeNetAngle(mover->NetBodyAngle());
                MsgBuffer[turretOffset + static_cast<size_t>(i)] =
                    mover->ObjectClass == MCObjectClass::GroundVehicle
                        ? MCEncodeNetAngle(static_cast<MCGroundVehicle&>(*mover).TurretRotation)
                        : 0;
            }
            const uint32_t size = static_cast<uint32_t>(turretOffset + count);
            if (size > 0x1ff)
            {
                Fatal(0, " Campaign mover update exceeded transport packet limit ");
            }
            SessionManager->SendMessageToGroup(0, Outgoing(size));
        }
        return 0;
    }

    // The header word, the update's number, each mover's move chunk, each one's status chunk, each pilot's order id.
    StartPlainMessage(MCMPMessageType::MoverUpdate);
    Put(MsgBuffer, 2, MoverUpdateSequence);
    MoverUpdateSequence++;
    const size_t statusOffset = 4 + static_cast<size_t>(NumMovers) * 4;
    const size_t orderOffset = statusOffset + static_cast<size_t>(NumMovers) * 4;

    for (int32_t i = 0; i < NumMovers; i++)
    {
        const std::shared_ptr<MCMover> mover = LockObject(MoverRoster[i]);
        Assert(mover != nullptr, 0, " SendMoverUpdate: No Mover ");
        mover->BuildMoveChunk();
        Put(MsgBuffer, 4 + static_cast<size_t>(i) * 4, mover->GetMoveChunk().Data);
    }

    for (int32_t i = 0; i < NumMovers; i++)
    {
        const std::shared_ptr<MCMover> mover = LockObject(MoverRoster[i]);
        mover->BuildStatusChunk();
        Put(MsgBuffer, statusOffset + static_cast<size_t>(i) * 4, mover->GetStatusChunk().Data);
    }

    for (int32_t i = 0; i < NumMovers; i++)
    {
        MsgBuffer[orderOffset + i] = static_cast<uint8_t>(LockObject(MoverRoster[i])->GetPilot()->CurTacOrder.Id);
    }

    const auto size = static_cast<uint32_t>(orderOffset + NumMovers);
    Assert(size < MsgBufferSize, size, " sendMoverUpdate: msgSz too large! ");
    SessionManager->BroadcastMessage(Outgoing(size));
    return 0;
}

int32_t MCMultiPlayer::SendTurretUpdate()
{
    if (NumTurrets == 0)
    {
        return 0;
    }

    StartPlainMessage(MCMPMessageType::TurretUpdate);
    Put(MsgBuffer, 2, TurretUpdateSequence);
    TurretUpdateSequence++;

    for (int32_t i = 0; i < NumTurrets; i++)
    {
        const std::shared_ptr<MCTurret> turret = LockObject(TurretRoster[i]);
        Assert(turret != nullptr, 0, " SendTurretUpdate: No Turret ");
        uint8_t& target = MsgBuffer[4 + static_cast<size_t>(i)];

        if (turret->GetAwake() == 0 || LockObject(turret->Target) == nullptr)
        {
            target = 0xff;
        }
        else if (IsMoverClass(LockObject(turret->Target)->ObjectClass))
        {
            target =
                static_cast<uint8_t>(std::static_pointer_cast<MCMover>(LockObject(turret->Target))->NetRosterIndex);
        }
        else
        {
            // Original behaviour (OB-106): a building's part id less 0x48, which the receivers read as a mover's
            // roster index or as no target.
            target = static_cast<uint8_t>(LockObject(turret->Target)->PartId - 0x48);
        }
    }

    const auto size = static_cast<uint32_t>(NumTurrets + 4);
    Assert(size < MsgBufferSize, size, " sendTurretUpdate: msgSz too large! ");
    SessionManager->BroadcastMessage(Outgoing(size));
    return 0;
}

int32_t MCMultiPlayer::SendMoverWeaponFireUpdate()
{
    if (CooperativeCampaign)
    {
        const size_t chunkOffset = 10 + static_cast<size_t>(NumMovers);
        const int32_t chunksPerPacket = static_cast<int32_t>((0x1ff - chunkOffset) / sizeof(uint64_t));
        while (true)
        {
            StartGuaranteedMessage(MCMPMessageType::CampaignMoverWeaponFireUpdate);
            MsgBuffer[8] = static_cast<uint8_t>(NumMovers);
            std::fill_n(MsgBuffer.begin() + 9, NumMovers, uint8_t{0});
            int32_t numChunks = 0;
            for (int32_t i = 0; i < NumMovers && numChunks < chunksPerPacket; ++i)
            {
                const auto mover = RosterMover(i);
                if (mover == nullptr)
                {
                    Fatal(0, " Campaign weapon-fire update has an unpopulated mover roster slot ");
                }
                std::vector<uint64_t> chunks(static_cast<size_t>(chunksPerPacket - numChunks));
                const int32_t grabbed = mover->GrabCampaignWeaponFireChunks(0, chunks);
                std::memcpy(MsgBuffer.data() + chunkOffset + static_cast<size_t>(numChunks) * sizeof(uint64_t),
                            chunks.data(), static_cast<size_t>(grabbed) * sizeof(uint64_t));
                MsgBuffer[9 + static_cast<size_t>(i)] = static_cast<uint8_t>(grabbed);
                numChunks += grabbed;
            }
            if (numChunks == 0)
            {
                return 0;
            }
            const uint32_t size = static_cast<uint32_t>(chunkOffset + static_cast<size_t>(numChunks) * sizeof(uint64_t));
            if (size > 0x1ff)
            {
                Fatal(0, " Campaign weapon-fire update exceeded transport packet limit ");
            }
            SessionManager->SendMessageToGroup(0, Outgoing(size));
        }
    }

    // The header, the first mover (0), the number of movers, each mover's chunk count, then the chunks: as many
    // messages as it takes, each holding at most 0x77 chunks.
    constexpr size_t chunkOffset = 0x22;

    while (true)
    {
        StartGuaranteedMessage(MCMPMessageType::MoverWeaponFireUpdate);
        MsgBuffer[8] = 0;
        MsgBuffer[9] = static_cast<uint8_t>(NumMovers);
        std::fill_n(MsgBuffer.begin() + 10, NumMovers, uint8_t{0});
        int32_t numChunks = 0;

        for (int32_t i = 0; i < NumMovers; i++)
        {
            std::vector<uint32_t> chunks(static_cast<size_t>(MoverFireChunksPerMessage - numChunks));
            const int32_t grabbed = LockObject(MoverRoster[i])->GrabWeaponFireChunks(0, chunks);
            std::memcpy(MsgBuffer.data() + chunkOffset + static_cast<size_t>(numChunks) * 4, chunks.data(),
                        static_cast<size_t>(grabbed) * 4);
            MsgBuffer[10 + static_cast<size_t>(i)] = static_cast<uint8_t>(grabbed);
            numChunks += grabbed;

            if (numChunks == MoverFireChunksPerMessage)
            {
                break;
            }
        }

        if (numChunks < 1)
        {
            return 0;
        }

        const auto size = static_cast<uint32_t>(numChunks * 4 + chunkOffset);
        Assert(size < 0x200, size, " sendMoverWeaponFireUpdate: msgSz too large! ");
        SessionManager->SendMessageToGroup(0, Outgoing(size));
    }
}

int32_t MCMultiPlayer::SendTurretWeaponFireUpdate()
{
    if (CooperativeCampaign)
    {
        while (true)
        {
            std::vector<std::pair<uint8_t, std::shared_ptr<MCTurret>>> firing;
            for (int32_t i = 0; i < NumTurrets; ++i)
            {
                const auto turret = RosterTurret(i);
                if (turret == nullptr)
                {
                    Fatal(0, " Campaign turret weapon-fire update has an unpopulated turret roster slot ");
                }
                if (!turret->WeaponFireChunks[0].empty())
                {
                    firing.emplace_back(static_cast<uint8_t>(i), turret);
                }
            }
            if (firing.empty())
            {
                return 0;
            }
            const size_t entryCount = std::min<size_t>(firing.size(), 50);
            const size_t chunkOffset = 9 + entryCount * 2;
            const int32_t chunksPerPacket = static_cast<int32_t>((0x1ff - chunkOffset) / sizeof(uint64_t));
            StartGuaranteedMessage(MCMPMessageType::CampaignTurretWeaponFireUpdate);
            MsgBuffer[8] = static_cast<uint8_t>(entryCount);
            size_t numChunks = 0;
            for (size_t i = 0; i < entryCount; ++i)
            {
                std::vector<uint64_t> chunks(static_cast<size_t>(chunksPerPacket) - numChunks);
                const int32_t grabbed = firing[i].second->GrabCampaignWeaponFireChunks(0, chunks);
                const size_t entryOffset = 9 + i * 2;
                MsgBuffer[entryOffset] = firing[i].first;
                MsgBuffer[entryOffset + 1] = static_cast<uint8_t>(grabbed);
                std::memcpy(MsgBuffer.data() + chunkOffset + numChunks * sizeof(uint64_t), chunks.data(),
                            static_cast<size_t>(grabbed) * sizeof(uint64_t));
                numChunks += static_cast<size_t>(grabbed);
            }
            if (numChunks == 0)
            {
                return 0;
            }
            const uint32_t size = static_cast<uint32_t>(chunkOffset + numChunks * sizeof(uint64_t));
            if (size > 0x1ff)
            {
                Fatal(0, " Campaign turret weapon-fire update exceeded transport packet limit ");
            }
            SessionManager->SendMessageToGroup(0, Outgoing(size));
        }
    }

    // The header, the number of firing turrets, a byte per turret (its roster index * 4 + its chunk count), the chunks.
    StartGuaranteedMessage(MCMPMessageType::TurretWeaponFireUpdate);
    const auto firing = std::span(TurretRoster).first(static_cast<size_t>(NumTurrets));
    const auto numFiring =
        static_cast<int32_t>(std::ranges::count_if(firing, [](const std::weak_ptr<MCTurret>& turret)
                                                   { return !LockObject(turret)->WeaponFireChunks[0].empty(); }));

    if (numFiring == 0)
    {
        return 0;
    }

    MsgBuffer[8] = static_cast<uint8_t>(numFiring);
    int32_t entry = 0;
    int32_t numChunks = 0;

    for (const std::weak_ptr<MCTurret>& slot : firing)
    {
        const std::shared_ptr<MCTurret> turret = LockObject(slot);

        if (turret->WeaponFireChunks[0].empty())
        {
            continue;
        }

        const size_t offset = static_cast<size_t>(numChunks * 4 + numFiring + 9);
        std::vector<uint32_t> chunks((MsgBufferSize - offset) / 4);
        const int32_t turretChunks = turret->GrabWeaponFireChunks(0, chunks);
        std::memcpy(MsgBuffer.data() + offset, chunks.data(), static_cast<size_t>(turretChunks) * 4);
        numChunks += turretChunks;
        MsgBuffer[9 + static_cast<size_t>(entry)] = static_cast<uint8_t>(turretChunks + turret->NetRosterIndex * 4);
        entry++;
        turret->ClearWeaponFireChunks(0);
    }

    if (numChunks > 0)
    {
        const auto size = static_cast<uint32_t>(entry + 9 + numChunks * 4);
        Assert(size < MsgBufferSize, size, " sendTurretWeaponFireUpdate: msgSz too large! ");
        SessionManager->SendMessageToGroup(0, Outgoing(size));
    }

    return 0;
}

int32_t MCMultiPlayer::SendMoverCriticalHitUpdate()
{
    if (CooperativeCampaign)
    {
        struct Entry
        {
            uint8_t Mover;
            uint8_t Kind;
            uint8_t Value;
        };
        std::vector<Entry> entries;
        std::array<uint8_t, MCMover::MaxWeaponFireChunks> critical{};
        std::array<uint8_t, MCMover::MaxRadioChunks> radio{};
        for (int32_t i = 0; i < NumMovers; ++i)
        {
            const auto mover = RosterMover(i);
            if (mover == nullptr)
            {
                Fatal(0, " Campaign critical-hit update has an unpopulated mover roster slot ");
            }
            const int32_t numCritical = mover->GrabCriticalHitChunks(0, critical);
            for (int32_t j = 0; j < numCritical; ++j)
            {
                entries.push_back({static_cast<uint8_t>(i), 0, critical[static_cast<size_t>(j)]});
            }
            const int32_t numRadio = mover->GrabRadioChunks(0, radio);
            for (int32_t j = 0; j < numRadio; ++j)
            {
                entries.push_back({static_cast<uint8_t>(i), 1, radio[static_cast<size_t>(j)]});
            }
        }
        if (entries.empty())
        {
            return 0;
        }
        for (const Entry& entry : entries)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP critical-send mover={} part={} kind={} location={} space={}", entry.Mover,
                RosterMover(entry.Mover)->PartId, entry.Kind == 0 ? "critical" : "radio", entry.Value >> 4,
                entry.Value & 0xf));
        }

        constexpr size_t entrySize = 3;
        constexpr size_t entriesPerPacket = (0x1ff - 9) / entrySize;
        for (size_t first = 0; first < entries.size(); first += entriesPerPacket)
        {
            const size_t count = std::min(entriesPerPacket, entries.size() - first);
            StartGuaranteedMessage(MCMPMessageType::CampaignMoverCriticalHitUpdate);
            MsgBuffer[8] = static_cast<uint8_t>(count);
            for (size_t i = 0; i < count; ++i)
            {
                const Entry& entry = entries[first + i];
                const size_t offset = 9 + i * entrySize;
                MsgBuffer[offset] = entry.Mover;
                MsgBuffer[offset + 1] = entry.Kind;
                MsgBuffer[offset + 2] = entry.Value;
            }
            SessionManager->SendMessageToGroup(0, Outgoing(static_cast<uint32_t>(9 + count * entrySize)));
        }
        for (int32_t i = 0; i < NumMovers; ++i)
        {
            const auto mover = RosterMover(i);
            mover->ClearCriticalHitChunks(0);
            mover->ClearRadioChunks(0);
        }
        return 0;
    }

    // The header, the first mover (0), the number of movers, a critical-hit count and a radio count per mover (24
    // each), then the bytes.
    constexpr size_t radioCounts = 0x22;
    constexpr size_t chunkOffset = 0x3a;
    StartGuaranteedMessage(MCMPMessageType::MoverCriticalHitUpdate);
    MsgBuffer[8] = 0;
    MsgBuffer[9] = static_cast<uint8_t>(NumMovers);
    int32_t numBytes = 0;

    for (int32_t i = 0; i < static_cast<int8_t>(MsgBuffer[9]); i++)
    {
        const std::shared_ptr<MCMover> mover = LockObject(MoverRoster[static_cast<int8_t>(MsgBuffer[8]) + i]);
        const auto numCriticalHits = static_cast<uint32_t>(
            mover->GrabCriticalHitChunks(0, std::span(MsgBuffer).subspan(numBytes + chunkOffset)));
        MsgBuffer[10 + static_cast<size_t>(i)] = static_cast<uint8_t>(numCriticalHits);
        Assert(numCriticalHits < 0x81, numCriticalHits, " sendMoverCritHits: bad numCH ");
        const auto numRadio = static_cast<uint32_t>(
            mover->GrabRadioChunks(0, std::span(MsgBuffer).subspan(numBytes + numCriticalHits + chunkOffset)));
        MsgBuffer[radioCounts + static_cast<size_t>(i)] = static_cast<uint8_t>(numRadio);
        Assert(numRadio < 8, numRadio, " sendMoverCritHits: bad numRDO ");
        numBytes += static_cast<int32_t>(numCriticalHits + numRadio);
        mover->ClearCriticalHitChunks(0);
        mover->ClearRadioChunks(0);
    }

    if (numBytes > 0)
    {
        const auto size = static_cast<uint32_t>(numBytes + chunkOffset);
        Assert(size < MsgBufferSize, size, " sendMoverCriticalHitUpdate: msgSz too large! ");
        SessionManager->SendMessageToGroup(0, Outgoing(size));
    }

    return 0;
}

int32_t MCMultiPlayer::SendWeaponHitUpdate()
{
    // The header, the number of chunks, the chunks: at most 0x7d to a message.
    while (!WeaponHitChunks.empty())
    {
        StartGuaranteedMessage(MCMPMessageType::WeaponHitUpdate);
        std::vector<uint32_t> chunks(std::min(WeaponHitChunks.size(), HitChunksPerMessage));
        const size_t numChunks = GrabWeaponHitChunks(chunks);
        MsgBuffer[8] = static_cast<uint8_t>(numChunks);
        std::memcpy(MsgBuffer.data() + 9, chunks.data(), numChunks * 4);
        const auto size = static_cast<uint32_t>(MsgBuffer[8] * 4 + 9);
        Assert(size < 0x200, size, " sendWeaponHitUpdate: msgSz too large! ");
        SessionManager->SendMessageToGroup(0, Outgoing(size));
    }

    return 0;
}

int32_t MCMultiPlayer::SendWorldStateUpdate()
{
    if (WorldStateChunks.empty())
    {
        return 0;
    }

    MCMPWorldStatePackets::ForEachBatch(WorldStateChunks, [this](std::span<const uint32_t> chunks)
    {
        StartGuaranteedMessage(MCMPMessageType::WorldStateUpdate);
        MsgBuffer[8] = static_cast<uint8_t>(chunks.size());
        std::memcpy(MsgBuffer.data() + MCMPWorldStatePackets::ChunkOffset, chunks.data(), chunks.size_bytes());
        const auto size = static_cast<uint32_t>(MCMPWorldStatePackets::ChunkOffset + chunks.size_bytes());
        Assert(size <= MCMPWorldStatePackets::MaxMessageSize, size,
               " sendWorldStateUpdate: bounded packet exceeded transport size ");
        SessionManager->SendMessageToGroup(0, Outgoing(size));
    });

    WorldStateChunks.clear();
    WorldStateChunkTally.fill(0);

    if (const std::shared_ptr<MCAblRuntime> abl = AblRuntime())
    {
        abl->MissionScriptMessages.clear();
    }

    return 0;
}

int32_t MCMultiPlayer::SendFileInquiry(std::string_view fileName)
{
    StartGuaranteedMessage(MCMPMessageType::FileInquiry);
    fileName = fileName.substr(0, MsgBufferSize - sizeof(MCFIGuaranteedMessageHeader) - 1);
    std::memcpy(MsgBuffer.data() + sizeof(MCFIGuaranteedMessageHeader), fileName.data(), fileName.size());
    MsgBuffer[sizeof(MCFIGuaranteedMessageHeader) + fileName.size()] = 0;
    SessionManager->SendMessageToGroup(
        AllPlayerGroupID, Outgoing(static_cast<uint32_t>(fileName.size() + sizeof(MCFIGuaranteedMessageHeader) + 1)));
    return 0;
}

int32_t MCMultiPlayer::UpdateClients()
{
    if (!InMission)
    {
        return 0;
    }

    if (CampaignAbsentTakeoverPending)
    {
        // Once, from the running mission's frame: the scenario and the tactical bar are set up and every guest has the
        // start message ahead of the transfers in its queue.
        CampaignAbsentTakeoverPending = false;
        TakeOverAbsentCampaignPlayersUnits();
    }

    if (NextWorldStateUpdateTime < ScenarioTime)
    {
        SendWorldStateUpdate();
        SendMoverWeaponFireUpdate();
        SendTurretWeaponFireUpdate();
        SendWeaponHitUpdate();
        SendMoverCriticalHitUpdate();
        NextWorldStateUpdateTime += WorldStateUpdateFrequency;
    }

    if (NextMoverUpdateTime < ScenarioTime)
    {
        SendMoverUpdate();
        NextMoverUpdateTime += MoverUpdateFrequency;
    }

    if (NextTurretUpdateTime < ScenarioTime)
    {
        SendTurretUpdate();
        NextTurretUpdateTime += TurretUpdateFrequency;
    }

    return 0;
}
