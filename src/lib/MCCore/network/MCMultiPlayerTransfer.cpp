#include "stdafx.h"
#include "network/MCMultiPlayer.h"
#include "iface/MCTacticalInterface.h"
#include "linkup/MCFidpPlayer.h"
#include "main/MCCoopDiagnostics.h"
#include "object/MCCommander.h"
#include "object/MCForces.h"
#include "object/MCMover.h"
#include "object/MCMoverGroup.h"

// A co-op player handing the command of one unit to another during a mission. The host simulates everything and checks
// every order against the sender's own units, so a transfer changes who may command the unit (the host's tables, the
// lances, the owner's bar), not who simulates it. Whose unit it is for the results and the campaign (its commander id)
// does not change.

namespace
{
    /// <summary>
    /// Takes <paramref name="mover"/> out of its lance. A lance whose point leaves would disband, so the next member
    /// leads it instead.
    /// </summary>
    void LeaveLance(MCMover& mover)
    {
        const std::shared_ptr<MCMoverGroup> group = mover.Group.lock();

        if (group == nullptr)
        {
            return;
        }

        if (group->GetPoint().get() == &mover)
        {
            for (const std::shared_ptr<MCMover>& member : group->GetMovers())
            {
                if (member != nullptr && member.get() != &mover)
                {
                    group->SetPoint(member);
                    break;
                }
            }
        }

        group->Remove(mover);
    }
}

std::string MCMultiPlayer::GiveCampaignUnit(const MCMover& mover, int32_t toPlayer)
{
    if (!CooperativeCampaign || SessionManager == nullptr || !InMission || ActiveCampaignMissionInstance == 0)
    {
        return "units can only be handed over in a running co-op campaign mission";
    }

    if (mover.NetPlayerId < 0 || mover.NetPlayerId >= MaxLocalMovers)
    {
        return "that unit is not one you command";
    }

    if (IsServer)
    {
        return HostTransferCampaignUnit(CheckInId, mover.NetPlayerId, toPlayer, MCCampaignUnitTransferReason::Given);
    }

    if (toPlayer < 0 || toPlayer >= MaxLinkupPlayers || toPlayer == CheckInId)
    {
        return "a unit cannot be given to the player who commands it";
    }

    auto message = StartGuaranteedMessage<MCMPCampaignUnitTransferRequestMessage>(
        MCMPMessageType::CampaignUnitTransferRequest);
    message.MissionInstance = ActiveCampaignMissionInstance;
    message.CheckInId = static_cast<int8_t>(CheckInId);
    message.FromSlot = static_cast<int8_t>(mover.NetPlayerId);
    message.ToPlayer = static_cast<int8_t>(toPlayer);
    message.Reserved = 0;
    PutMessage(message);
    SessionManager->SendMessageToServerGuaranteed(Outgoing(sizeof(message)));
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: asked the host to hand part={} (slot {}) to player {}", mover.PartId, mover.NetPlayerId, toPlayer));
    return {};
}

std::string MCMultiPlayer::HostTransferCampaignUnit(int32_t fromPlayer, int32_t fromSlot, int32_t toPlayer,
                                                    MCCampaignUnitTransferReason reason)
{
    if (!CooperativeCampaign || !IsServer || SessionManager == nullptr || ActiveCampaignMissionInstance == 0)
    {
        return "only the co-op host can hand a unit over, and only in a mission";
    }

    // A unit a player gives away needs a running mission; the units of a player who left are taken at any time.
    if (reason == MCCampaignUnitTransferReason::Given)
    {
        if (const std::string refusal = PauseRefusal(); !refusal.empty())
        {
            return "the mission is not running (" + refusal + ")";
        }
    }

    const std::shared_ptr<MCFidpPlayer> receiver = SessionManager->GetPlayerNumber(toPlayer);
    const bool receiverPresent = receiver != nullptr && !CampaignDepartedPlayers.contains(receiver->Id);

    if (const char* refusal = MCCoopUnitTransfer::PlayersRefusal(fromPlayer, toPlayer, MaxLinkupPlayers, receiverPresent);
        refusal != nullptr)
    {
        return refusal;
    }

    if (fromSlot < 0 || fromSlot >= MaxLocalMovers)
    {
        return "no such command slot";
    }

    const std::shared_ptr<MCMover> mover = LockObject(PlayerMoverRoster[static_cast<size_t>(fromPlayer)]
                                                                       [static_cast<size_t>(fromSlot)]);

    if (mover == nullptr || mover->NetRosterIndex < 0 || mover->GetExists() == 0)
    {
        return "that slot holds no unit";
    }

    // The slot and lance the unit takes are chosen here, from the host's own tables, and sent to every peer.
    std::array<MCCoopUnitTransfer::SlotState, MCCoopUnitTransfer::SlotCount> slots{};

    for (size_t slot = 0; slot < slots.size(); ++slot)
    {
        slots[slot] = CampaignTransferSlots[static_cast<size_t>(toPlayer)][slot];
        slots[slot].Occupied = LockObject(PlayerMoverRoster[static_cast<size_t>(toPlayer)][slot]) != nullptr;
    }

    const int32_t toSlot = MCCoopUnitTransfer::PickSlot(slots, MCPort::Milliseconds());

    if (toSlot < 0)
    {
        return "the receiving player has no free command slot";
    }

    const std::shared_ptr<MCCommander> commander = CommanderById(toPlayer);

    if (commander == nullptr)
    {
        return "the receiving player has no commander";
    }

    std::array<int32_t, MCCoopUnitTransfer::LanceCount> lanceCounts{};

    for (int32_t lance = 0; lance < MCCoopUnitTransfer::LanceCount; ++lance)
    {
        lanceCounts[static_cast<size_t>(lance)] = commander->GetGroup(lance)->NumMovers();
    }

    const int32_t toLance = MCCoopUnitTransfer::PickLance(lanceCounts);

    if (toLance < 0)
    {
        return "the receiving player's lances are full";
    }

    auto commit = StartGuaranteedMessage<MCMPCampaignUnitTransferCommitMessage>(
        MCMPMessageType::CampaignUnitTransferCommit);
    commit.MissionInstance = ActiveCampaignMissionInstance;
    commit.Sequence = ++CampaignUnitTransferSequence;
    commit.RosterIndex = static_cast<uint16_t>(mover->NetRosterIndex);
    commit.FromPlayer = static_cast<int8_t>(fromPlayer);
    commit.FromSlot = static_cast<int8_t>(fromSlot);
    commit.ToPlayer = static_cast<int8_t>(toPlayer);
    commit.ToSlot = static_cast<int8_t>(toSlot);
    commit.ToGroup = static_cast<int8_t>(toLance);
    commit.Reason = static_cast<uint8_t>(reason);
    PutMessage(commit);
    SessionManager->SendMessageToGroup(0, Outgoing(sizeof(commit)));
    ApplyCampaignUnitTransfer(commit);
    return {};
}

void MCMultiPlayer::ApplyCampaignUnitTransfer(const MCMPCampaignUnitTransferCommitMessage& commit)
{
    const auto playerLimit = static_cast<int32_t>(MaxLinkupPlayers);

    if (commit.FromPlayer < 0 || commit.FromPlayer >= playerLimit || commit.ToPlayer < 0 ||
        commit.ToPlayer >= playerLimit || commit.FromSlot < 0 || commit.FromSlot >= MaxLocalMovers ||
        commit.ToSlot < 0 || commit.ToSlot >= MaxLocalMovers || commit.ToGroup < 0 ||
        commit.ToGroup >= MCCoopUnitTransfer::LanceCount)
    {
        LogCooperativeCampaignDiagnostic("MCMP: ignored a unit transfer with an out-of-range player, slot or lance");
        return;
    }

    const std::shared_ptr<MCMover> mover = RosterMover(commit.RosterIndex);
    auto& fromRoster = PlayerMoverRoster[static_cast<size_t>(commit.FromPlayer)];
    auto& toRoster = PlayerMoverRoster[static_cast<size_t>(commit.ToPlayer)];

    if (mover == nullptr || LockObject(fromRoster[static_cast<size_t>(commit.FromSlot)]) != mover ||
        LockObject(toRoster[static_cast<size_t>(commit.ToSlot)]) != nullptr)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: ignored a unit transfer that does not match this machine's tables rosterIndex={} from={}/{} to={}/{}",
            commit.RosterIndex, commit.FromPlayer, commit.FromSlot, commit.ToPlayer, commit.ToSlot));
        return;
    }

    const bool iGave = commit.FromPlayer == CheckInId;
    const bool iTook = commit.ToPlayer == CheckInId;
    const int32_t partId = mover->PartId;

    // The giver's bar and selection first, while the unit is still its own to deselect.
    if (iGave && TacticalInterface() != nullptr)
    {
        TacticalInterface()->RemoveHandedOverMech(partId);
    }

    LeaveLance(*mover);

    fromRoster[static_cast<size_t>(commit.FromSlot)].reset();
    toRoster[static_cast<size_t>(commit.ToSlot)] = mover;
    CampaignTransferSlots[static_cast<size_t>(commit.FromPlayer)][static_cast<size_t>(commit.FromSlot)] = {
        false, true, MCPort::Milliseconds()};

    if (const std::shared_ptr<MCFidpPlayer> player = SessionManager->GetPlayerNumber(commit.ToPlayer);
        player != nullptr)
    {
        mover->NetOwnerID = player->Id;
        mover->NetName = player->Name.substr(0, 0xff);
    }

    if (iGave)
    {
        LocalMovers[static_cast<size_t>(commit.FromSlot)].reset();
        mover->NetPlayerId = -1;
    }

    const std::shared_ptr<MCCommander> commander = CommanderById(commit.ToPlayer);
    const std::shared_ptr<MCMoverGroup> lance = commander != nullptr ? commander->GetGroup(commit.ToGroup) : nullptr;

    if (iTook)
    {
        LocalMovers[static_cast<size_t>(commit.ToSlot)] = mover;
        mover->NetPlayerId = commit.ToSlot;
        NumLocalMovers = std::max(NumLocalMovers, static_cast<int32_t>(commit.ToSlot) + 1);

        if (TacticalInterface() != nullptr &&
            !TacticalInterface()->AddHandedOverMech(partId, commit.ToGroup, mover->GetAwake() != 0))
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: the tactical bar has no room for transferred part={}; it can still be selected in the field",
                partId));
        }
    }

    if (lance != nullptr && lance->NumMovers() < MCMoverGroup::MaxMovers)
    {
        const bool leads = lance->NumMovers() == 0;
        lance->Add(mover);

        if (leads)
        {
            lance->SetPoint(mover);
        }
    }

    // A unit that ends up with someone other than its owner goes to the host after the mission; one handed back to its
    // owner stays theirs.
    if (commit.ToPlayer == mover->GetCommanderId())
    {
        CampaignTradedParts.erase(partId);
    }
    else
    {
        CampaignTradedParts.insert(partId);
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: unit transfer {} sequence={} part={} commander={} from player {} slot {} to player {} slot {} lance {} "
        "iGave={} iTook={}",
        commit.Reason == static_cast<uint8_t>(MCCampaignUnitTransferReason::Departed) ? "(owner left)" : "(given)",
        commit.Sequence, partId, mover->GetCommanderId(), commit.FromPlayer, commit.FromSlot, commit.ToPlayer,
        commit.ToSlot, commit.ToGroup, iGave, iTook));
}

void MCMultiPlayer::TakeOverDepartedCampaignUnits(int32_t departedPlayer, int32_t hostPlayerOverride)
{
    if (!CooperativeCampaign || !IsServer || SessionManager == nullptr || ActiveCampaignMissionInstance == 0)
    {
        return;
    }

    const int32_t hostPlayer = hostPlayerOverride >= 0 ? hostPlayerOverride : HostPlayerNumber();

    if (departedPlayer < 0 || departedPlayer >= MaxLinkupPlayers || hostPlayer < 0 || hostPlayer == departedPlayer)
    {
        return;
    }

    int32_t taken = 0;

    for (int32_t slot = 0; slot < MaxLocalMovers; ++slot)
    {
        const std::shared_ptr<MCMover> mover = LockObject(PlayerMoverRoster[static_cast<size_t>(departedPlayer)]
                                                                           [static_cast<size_t>(slot)]);

        if (mover == nullptr)
        {
            continue;
        }

        const std::string refusal =
            HostTransferCampaignUnit(departedPlayer, slot, hostPlayer, MCCampaignUnitTransferReason::Departed);

        if (refusal.empty())
        {
            ++taken;
        }
        else
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: could not take part={} of departed player {} for the host: {}", mover->PartId, departedPlayer,
                refusal));
        }
    }

    LogCooperativeCampaignDiagnostic(std::format("MCMP: the host took {} unit(s) from departed player {}", taken,
                                                 departedPlayer));
}

void MCMultiPlayer::TakeOverAbsentCampaignPlayersUnits(int32_t hostPlayerOverride)
{
    if (!CooperativeCampaign || !IsServer || SessionManager == nullptr || ActiveCampaignMissionInstance == 0)
    {
        return;
    }

    const int32_t hostPlayer = hostPlayerOverride >= 0 ? hostPlayerOverride : HostPlayerNumber();

    for (int32_t number = 0; number < static_cast<int32_t>(MaxLinkupPlayers); ++number)
    {
        if (number == hostPlayer)
        {
            continue;
        }

        const bool commandsUnits =
            std::ranges::any_of(PlayerMoverRoster[static_cast<size_t>(number)],
                                [](const std::weak_ptr<MCMover>& slot) { return LockObject(slot) != nullptr; });

        if (!commandsUnits)
        {
            continue;
        }

        // There: in the session, still numbered (the session layer takes the number of a player it removes), and not
        // one who left.
        const std::shared_ptr<MCFidpPlayer> player = SessionManager->GetPlayerNumber(number);

        if (player != nullptr && player->HasPlayerNumber && !CampaignDepartedPlayers.contains(player->Id))
        {
            continue;
        }

        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: player {} has units in mission instance={} but is not in the session; the host takes them", number,
            ActiveCampaignMissionInstance));
        TakeOverDepartedCampaignUnits(number, hostPlayerOverride);
    }
}
