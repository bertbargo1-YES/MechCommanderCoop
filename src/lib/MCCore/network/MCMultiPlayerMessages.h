#pragma once

// Original source: mcx\network\multplyr.cpp: the game's message types and the fixed layouts its send functions build
// in MultiPlayer's message buffer. The struct names are the port's (the original wrote through raw pointers). The
// update messages (mover, turret, weapon fire, hits, world state) are arrays of packed chunks and are built in place.

#include "linkup/MCLinkupMessages.h"
#include "network/MCMPCampaignMoverRoster.h"

#include <chrono>
#include <span>
#include <vector>

/// <summary>
/// The game's message types (bits 0-9 of the linkup header), handled by MultiPlayerApplicationCallback. 6, 9 and 12
/// are the linkup layer's, passed on.
/// </summary>
/// <remarks>The names are the port's (after the handlers); the values are the original's (wire format).</remarks>
enum class MCMPMessageType : uint16_t
{
    NewServer = 6,
    PlayerRemoved = 9,
    Latency = 12,
    Chat = 13,
    PlayerCheckIn = 15,
    PlayerSetup = 16,
    PlayerCheckInReceipt = 17,
    StartPlanning = 19,
    StartScenario = 20,
    EndScenario = 21,
    PlayerOrder = 22,
    PlayerMoverGroup = 23,
    PlayerArtillery = 24,
    MoverUpdate = 25,
    TurretUpdate = 26,
    MoverWeaponFireUpdate = 27,
    TurretWeaponFireUpdate = 28,
    MoverCriticalHitUpdate = 29,
    WeaponHitUpdate = 30,
    WorldStateUpdate = 31,
    DeployForce = 32,
    RemoveForce = 33,
    PlayerUpdate = 34,
    PrepareScenario = 35,
    ReadyForBattle = 36,
    FileInquiry = 37,
    FileReport = 38,
    LoadMission = 39,
    Start = 40,
    JoinTeam = 41,
    SwitchScreen = 42,
    RPUpdate = 43,
    TechbaseChange = 44,
    SessionCheckIn = 45,
    /// <summary>Port: a configured match (<c>MPGameConfiguration</c>): teams, tech bases, points and the mission in one.</summary>
    StartMatch = 46,
    /// <summary>Host changes one cooperative campaign unit's owner during Logistics.</summary>
    CampaignUnitOwner = 47,
    /// <summary>A cooperative campaign guest requests a shared shop purchase from the host.</summary>
    CampaignPurchaseRequest = 48,
    /// <summary>The host commits one shared cooperative campaign shop purchase.</summary>
    CampaignPurchaseCommit = 49,
    /// <summary>The host rejects a guest's shared shop purchase request.</summary>
    CampaignPurchaseRejected = 50,
    /// <summary>A guest sends its refitted campaign unit profile to the host for validation.</summary>
    CampaignUnitProfileRequest = 51,
    /// <summary>The host commits an accepted campaign unit profile to every peer.</summary>
    CampaignUnitProfileCommit = 52,
    /// <summary>A guest requests a pilot change on one of its campaign mechs.</summary>
    CampaignPilotRequest = 53,
    /// <summary>The host commits a pilot assignment to every co-op campaign peer.</summary>
    CampaignPilotCommit = 54,
    /// <summary>The host adds a normally salvaged enemy mech to every co-op peer's salvage list.</summary>
    CampaignMechSalvage = 55,
    /// <summary>The host tells cooperative campaign guests to leave the results screen and advance together.</summary>
    CampaignAdvance = 56,
    /// <summary>A chunk of the host's authoritative post-mission campaign save.</summary>
    CampaignSaveChunk = 57,
    /// <summary>A cooperative campaign player is ready to leave the mission results screen.</summary>
    CampaignResultsReady = 58,
    /// <summary>A transport-sized chunk of a guest-owned campaign unit profile request.</summary>
    CampaignUnitProfileRequestChunk = 59,
    /// <summary>A transport-sized chunk of the host's authoritative campaign unit profile commit.</summary>
    CampaignUnitProfileCommitChunk = 60,
    /// <summary>A transport-sized chunk of the host's authoritative campaign mech salvage snapshot.</summary>
    CampaignMechSalvageChunk = 61,
    /// <summary>The host's post-mission pilot skills used by each co-op results card.</summary>
    CampaignPilotResults = 62,
    /// <summary>A guest confirms the host's complete campaign identity save was written and verified.</summary>
    CampaignIdentitySaveAck = 63,
    /// <summary>A guest requests that the host move one company mech between reserve and the force.</summary>
    CampaignMechAssignmentRequest = 64,
    /// <summary>The host commits a company mech's reserve/force assignment to all peers.</summary>
    CampaignMechAssignmentCommit = 65,
    /// <summary>The host publishes one authoritative campaign objective status during a co-op mission.</summary>
    CampaignObjectiveStatus = 66,
    /// <summary>The host publishes the final objective and earned-RP snapshot before co-op results ready-up.</summary>
    CampaignObjectiveResults = 67,
    /// <summary>The host confirms one captured salvage-bearing mission object to every campaign peer.</summary>
    CampaignCrateCapture = 68,
    CampaignNotReadyForBattle = 69,
    CampaignDeploymentReadyReset = 70,
    /// <summary>A player's co-op deployment ready/unready request to the host.</summary>
    CampaignDeploymentReadyRequest = 71,
    /// <summary>The host-confirmed co-op deployment readiness change, broadcast to the party.</summary>
    CampaignDeploymentReadyChanged = 72,
    /// <summary>The host's campaign mover-protocol version, sent before the authoritative campaign save.</summary>
    CampaignMoverProtocolVersion = 74,
    /// <summary>A campaign-co-op local unit-group commit with a 24-bit local mover mask.</summary>
    CampaignPlayerMoverGroup = 75,
    /// <summary>Campaign co-op scenario start with one ejection flag per global mover slot.</summary>
    CampaignStartScenario = 76,
    CampaignMoverUpdate = 77,
    CampaignMoverWeaponFireUpdate = 78,
    CampaignMoverCriticalHitUpdate = 79,
    CampaignPlayerOrder = 80,
    CampaignTurretWeaponFireUpdate = 81,
    /// <summary>The host's authored campaign map reveal, scoped to the active mission instance.</summary>
    CampaignMapReveal = 82,
    /// <summary>The host's committed sale of a company mech, vehicle, pilot or spare component.</summary>
    CampaignSaleCommit = 83,
    /// <summary>The host's decided fate of a destroyed company vehicle's campaign pilot (died, or ejected and lives).</summary>
    CampaignVehiclePilotOutcome = 84,
    /// <summary>The host pauses or resumes the running co-op mission for every player.</summary>
    CampaignPause = 85,
    /// <summary>A co-op guest tells the host its start-up countdown is over and its mission is running.</summary>
    CampaignStartupDone = 86,
    /// <summary>A co-op guest asks the host to hand one of the units it commands to another player.</summary>
    CampaignUnitTransferRequest = 87,
    /// <summary>The host hands the command of one unit to another player, on every peer.</summary>
    CampaignUnitTransferCommit = 88,
    /// <summary>The host's difficulty setting, which every player of the co-op campaign plays at.</summary>
    CampaignDifficulty = 89,
    /// <summary>One thing the host's mission scripts played or marked (a Betty line, music, an objective marker).</summary>
    CampaignScriptCue = 90,
    /// <summary>The host's pilot of a player's mech died: the guests' copy of that pilot dies too (and not ejected alive).</summary>
    CampaignMechPilotOutcome = 91,
    /// <summary>The host has taken a withdrawing mech or vehicle out of the mission: the guests' copy leaves too.</summary>
    CampaignMoverWithdrawn = 92,
    /// <summary>The host gave up starting the command-line (co-op) match: the guests' session screen says so.</summary>
    ConfiguredMatchGaveUp = 93,
    /// <summary>A co-op player pinged a point on the tactical map (Shift+right-click): every player's map shows it.</summary>
    CampaignMapPing = 94
};

/// <summary>The four shop categories that can be bought during cooperative campaign Logistics.</summary>
enum class MCCampaignPurchaseKind : uint8_t
{
    Mech = 0,
    Vehicle = 1,
    Pilot = 2,
    Component = 3
};

/// <summary>
/// Whether a player may buy from the shared shop in a cooperative campaign: the host only, whatever the kind. Guests
/// see the markets and ask the host, who buys and assigns (Shift+right-click). Until 2026-12-01 guests bought pilots
/// and components themselves; the user stopped that ("There are too many desyncs with lag and eager clicking").
/// </summary>
constexpr bool CampaignPurchaseAllowed([[maybe_unused]] MCCampaignPurchaseKind kind, bool isHost)
{
    return isHost;
}

/// <summary>
/// Whether a purchase dialog of <paramref name="purchaseType"/> (OpenPurchaseDialog: even types buy, odd sell) is
/// refused before it opens on this machine: a co-op guest's buy (see <see cref="CampaignPurchaseAllowed"/>).
/// </summary>
constexpr bool CooperativeGuestBuyRefused(bool cooperativeCampaign, bool isHost, int32_t purchaseType)
{
    return cooperativeCampaign && !isHost && purchaseType % 2 == 0;
}

/// <summary>The header word of a guaranteed game message of <paramref name="type"/>.</summary>
constexpr uint16_t GuaranteedHeader(MCMPMessageType type)
{
    return static_cast<uint16_t>(FIMSG_GUARANTEED | static_cast<uint16_t>(type));
}

/// <summary>The header word of a plain game message of <paramref name="type"/>.</summary>
constexpr uint16_t PlainHeader(MCMPMessageType type)
{
    return static_cast<uint16_t>(type);
}

#pragma pack(push, 1)

/// <summary>Chat (guaranteed): a flag, then the zero-terminated text; sent as strlen(text) + 10 bytes.</summary>
/// <remarks>Fixed layout; the text follows it.</remarks>
struct MCMPChatMessage : public MCFIGuaranteedMessageHeader
{
    /// <summary>1 when sent to everyone (receiver 0).</summary>
    uint8_t ToAll = 0;
};

static_assert(sizeof(MCMPChatMessage) == 9);

/// <summary>Player check-in and ready-for-battle (guaranteed): the sender's check-in id and home team.</summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPPlayerCheckInMessage : public MCFIGuaranteedMessageHeader
{
    int8_t CheckInId = 0;
    int8_t HomeTeam = 0;
};

static_assert(sizeof(MCMPPlayerCheckInMessage) == 10);

/// <summary>A host-routed co-op deployment ready/unready request or confirmation.</summary>
struct MCMPCampaignDeploymentReadyMessage : public MCFIGuaranteedMessageHeader
{
    int8_t CheckInId = -1;
    uint8_t Ready = 0;
};

static_assert(sizeof(MCMPCampaignDeploymentReadyMessage) == sizeof(MCMPPlayerCheckInMessage));

/// <summary>A cooperative unit profile transfer followed by ProfileSize bytes of FIT data.</summary>
struct MCMPUnitProfileMessage : public MCFIGuaranteedMessageHeader
{
    uint16_t UnitIndex = 0;
    uint8_t IsMech = 0;
    uint16_t ProfileSize = 0;
    int32_t SharedResourcePoints = 0;
    uint8_t Rejected = 0;
    uint32_t CampaignRevision = 0;
};

static_assert(sizeof(MCMPUnitProfileMessage) == 22);

/// <summary>A transport-sized piece of an otherwise complete co-op unit profile message.</summary>
struct MCMPUnitProfileChunkMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t TransferID = 0;
    uint16_t UnitIndex = 0;
    uint8_t IsMech = 0;
    uint8_t Rejected = 0;
    int32_t SharedResourcePoints = 0;
    uint32_t CampaignRevision = 0;
    uint16_t ProfileSize = 0;
    uint32_t Offset = 0;
    uint16_t ChunkSize = 0;
};

static_assert(sizeof(MCMPUnitProfileChunkMessage) == 32);

/// <summary>A transport-sized piece of the complete host campaign salvage snapshot.</summary>
struct MCMPCampaignMechSalvageChunkMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t MissionInstance = 0;
    uint32_t TransferID = 0;
    uint32_t TotalSize = 0;
    uint32_t Offset = 0;
    uint16_t ChunkSize = 0;
};

static_assert(sizeof(MCMPCampaignMechSalvageChunkMessage) == 26);

/// <summary>
/// The host's salvage result and full salvage-relevant mech profile snapshot. The payload contains component identities,
/// counts, armor, body damage, critical slots, and inventory condition so guests do not derive salvage from a divergent
/// local copy.
/// </summary>
struct MCMPCampaignMechSalvageMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t MissionInstance = 0;
    int32_t PartId = -1;
    uint8_t NumBodyLocations = 0;
    uint8_t NumArmorLocations = 0;
    uint8_t NumInventoryItems = 0;
    uint16_t NumCriticalSpaces = 0;
    uint8_t NumOther = 0;
    uint8_t NumWeapons = 0;
    uint8_t NumAmmos = 0;
    uint8_t Sensor = 0xff;
    uint8_t Status = 0;
    uint8_t NotMineYet = 0;
};

static_assert(sizeof(MCMPCampaignMechSalvageMessage) == 27);

/// <summary>A cooperative campaign pilot assignment, correlated by the campaign mech ID.</summary>
struct MCMPCampaignPilotMessage : public MCFIGuaranteedMessageHeader
{
    uint16_t MechIndex = 0;
    uint32_t CooperativeMechID = 0;
    uint8_t Rejected = 0;
    std::array<char, 32> Callsign{};
};

static_assert(sizeof(MCMPCampaignPilotMessage) == 0x2f);

/// <summary>A host-authoritative change between reserve and force for one persistent company BattleMech.</summary>
struct MCMPCampaignMechAssignmentMessage : public MCFIGuaranteedMessageHeader
{
    uint16_t MechIndex = 0;
    uint32_t CooperativeMechID = 0;
    uint8_t AssignedToForce = 0;
    uint8_t Rejected = 0;
};

static_assert(sizeof(MCMPCampaignMechAssignmentMessage) == 16);

/// <summary>The host-authoritative pilot result used to make the co-op campaign cards identical.</summary>
struct MCMPCampaignPilotResultsMessage : public MCFIGuaranteedMessageHeader
{
    std::array<char, 32> Callsign{};
    uint8_t Rank = 0;
    std::array<uint8_t, 3> Reserved{};
    std::array<float, 4> SkillRanks{};
    std::array<float, 4> SkillPoints{};
};

static_assert(sizeof(MCMPCampaignPilotResultsMessage) == 76);

/// <summary>
/// The host's outcome for the campaign pilot of a destroyed company vehicle: died (skull) or ejected and lives
/// (parachute). Sent once, when the host rolls it, so every client shows the same fate during play.
/// </summary>
struct MCMPCampaignVehiclePilotOutcomeMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t MissionInstance = 0;
    int32_t PartId = 0;
    uint8_t Died = 0;
    std::array<uint8_t, 3> Reserved{};
};

static_assert(sizeof(MCMPCampaignVehiclePilotOutcomeMessage) == 0x14);

/// <summary>
/// The host's pilot of a player's mech has died (wounds 6): sent once, when it happens. A guest's copy of the pilot never
/// takes wounds (they are the host's roll), and an ejection order reaches it as one bit, so without this its pilot came
/// out of every ejection alive while the host's was dead (MIS0401, session of 2026-11-16: Hunter, dead on the host and
/// "ejected" on the guest until the results screen). <c>Ejected</c> says the host's pilot died ejecting (the guest's own
/// ejection follows or has followed from the status chunk) and not outright.
/// </summary>
struct MCMPCampaignMechPilotOutcomeMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t MissionInstance = 0;
    int32_t PartId = 0;
    uint8_t Died = 1;
    uint8_t Ejected = 0;
    std::array<uint8_t, 2> Reserved{};
};

static_assert(sizeof(MCMPCampaignMechPilotOutcomeMessage) == 0x14);

/// <summary>A pilot's wounds and status after <see cref="MCApplyPilotDeath"/>.</summary>
struct MCPilotDeathApplied
{
    float Wounds = 0.0f;
    int32_t Status = 0;
};

/// <summary>
/// What a guest's pilot (<paramref name="status"/>: 0 or 1 fit to fly, 3 ejected alive, 4 dead) becomes when the host
/// says its pilot died, <paramref name="ejected"/> being that it died ejecting. One that has not ejected here yet keeps its
/// status and is given the six wounds, so the ejection that is on its way (<c>MCMechWarrior::Eject</c>) ends in death and
/// still plays out (the seat, the missing head); one that has ejected alive is dead; one that is dead stays so.
/// </summary>
constexpr MCPilotDeathApplied MCApplyPilotDeath(int32_t status, float wounds, bool ejected)
{
    constexpr int32_t dead = 4;
    constexpr float deadWounds = 6.0f;

    if (status == dead)
    {
        return {wounds, status};
    }

    if ((status == 0 || status == 1) && ejected)
    {
        return {deadWounds, status};
    }

    return {deadWounds, dead};
}

/// <summary>
/// The host has withdrawn a mech or ground vehicle (it reached an exit zone, left the map or, in a mission without exit
/// zones, left the host's view with its Withdraw order): sent once for the unit. A guest's copy of the mission's own
/// units is driven by the host and runs no brain (protocol since package 439), so it is never given the Withdraw order
/// that sets <c>MCMover::Withdrawing</c>, and nothing else said the unit had gone: build 439, MIS0402, the host withdrew
/// truck 2116 at its exit at 212.8 s and the guest's log has no line for it. The guest's copy stayed on the map.
/// </summary>
struct MCMPCampaignMoverWithdrawnMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t MissionInstance = 0;
    int32_t PartId = 0;
};

static_assert(sizeof(MCMPCampaignMoverWithdrawnMessage) == 0x10);

/// <summary>
/// A co-op player's map ping (Shift+right-click on the tactical map's map page): the world point, for every other
/// player's map to show as a yellow dot for <see cref="MCMapPings::LifetimeMs"/>. Sent by whoever pinged to every peer,
/// like chat; the mission instance keeps a late ping out of the next mission.
/// </summary>
struct MCMPCampaignMapPingMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t MissionInstance = 0;
    float X = 0.0f;
    float Y = 0.0f;
};

static_assert(sizeof(MCMPCampaignMapPingMessage) == 0x14);

/// <summary>
/// Whether the host tells the guests of a withdrawal now: the co-op host only, for a mech or a ground vehicle (an
/// elemental keeps its own AI on a guest and withdraws there by itself), and once for each unit (the withdrawn branch of
/// HandleDestruction runs up to three times for one unit: the exit zone, the map's edge, and again before the pilot's
/// alarm is taken).
/// </summary>
constexpr bool MCHostReportsWithdrawal(bool cooperativeCampaign, bool isHost, bool mechOrVehicle, bool alreadyReported)
{
    return cooperativeCampaign && isHost && mechOrVehicle && !alreadyReported;
}

/// <summary>
/// Whether a guest's copy still has to take the host's withdrawal: not one that is withdrawn here already (its flag set
/// and its pilot's status 2, withdrawn), so a repeated message does nothing. A copy that this guest shows destroyed
/// takes it too: on the host a unit killed with its Withdraw order counts as withdrawn and leaves no wreck.
/// </summary>
constexpr bool MCGuestTakesHostWithdrawal(bool withdrawing, int32_t pilotStatus)
{
    constexpr int32_t withdrawnPilot = 2;
    return !(withdrawing && pilotStatus == withdrawnPilot);
}

/// <summary>
/// The host's pause state for the running co-op mission. The sequence orders the host's toggles, so a late or repeated
/// message never puts a guest in the wrong state.
/// </summary>
struct MCMPCampaignPauseMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t MissionInstance = 0;
    uint32_t Sequence = 0;
    uint8_t Paused = 0;
    std::array<uint8_t, 3> Reserved{};
};

static_assert(sizeof(MCMPCampaignPauseMessage) == 0x14);

/// <summary>
/// A <see cref="MCMPCampaignDifficultyMessage::HostOptions"/> bit: the host chose the base game's drop zones.
/// </summary>
inline constexpr uint8_t MCMPCampaignHostOptionBaseDropZones = 0x01;
/// <summary>
/// A <see cref="MCMPCampaignDifficultyMessage::HostOptions"/> bit: the mission's Clan airstrikes come as the players'
/// artillery.
/// </summary>
inline constexpr uint8_t MCMPCampaignHostOptionEnemyPlayerStrikes = 0x02;

/// <summary>
/// The host's difficulty (0 easy, 1 regular, 2 hard) for the co-op session: sent when the session's campaign starts,
/// before each mission and when the host changes it. A guest adopts it until the session ends. Since protocol 24 it
/// also carries the host's launch options (MCMPCampaignHostOption... bits), which a guest keeps for the session.
/// </summary>
struct MCMPCampaignDifficultyMessage : public MCFIGuaranteedMessageHeader
{
    uint8_t Difficulty = 1;
    uint8_t HostOptions = 0;
    std::array<uint8_t, 2> Reserved{};
};

static_assert(sizeof(MCMPCampaignDifficultyMessage) == 0xc);

/// <summary>What a <see cref="MCMPCampaignScriptCueMessage"/> carries.</summary>
enum class MCCampaignScriptCueKind : uint8_t
{
    /// <summary>playBetty: <c>Id</c> is the Betty sample.</summary>
    Betty = 0,
    /// <summary>playDigitalMusic: <c>Id</c> is the tune.</summary>
    Music = 1,
    /// <summary>setObjectivePos: <c>Id</c> is the objective, <c>X</c>, <c>Y</c>, <c>Z</c> its marker.</summary>
    ObjectivePosition = 2
};

/// <summary>
/// One presentation effect of the host's mission scripts in a co-op campaign mission. A guest runs the same scripts, but
/// the lines that announce an objective sit behind "is the objective still open", and the host's objective status
/// reaches the guest first, so its own run never gets to them: without this a guest heard no "objective complete" and
/// never got a marker a script sets once an earlier objective is decided (MIS0104's extraction point).
/// </summary>
struct MCMPCampaignScriptCueMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t MissionInstance = 0;
    int32_t Id = 0;
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
    uint8_t Kind = 0;
    std::array<uint8_t, 3> Reserved{};
};

static_assert(sizeof(MCMPCampaignScriptCueMessage) == 0x20);

/// <summary>
/// A guest's request that the host hand one unit it commands to another player. The unit is named by the sender's own
/// local mover slot, which the host checks against the sender's slots; nothing else in the message is trusted.
/// </summary>
struct MCMPCampaignUnitTransferRequestMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t MissionInstance = 0;
    int8_t CheckInId = -1;
    int8_t FromSlot = -1;
    int8_t ToPlayer = -1;
    uint8_t Reserved = 0;
};

static_assert(sizeof(MCMPCampaignUnitTransferRequestMessage) == 0x10);

/// <summary>Why the host handed a unit over.</summary>
enum class MCCampaignUnitTransferReason : uint8_t
{
    /// <summary>The player commanding it gave it away.</summary>
    Given = 0,
    /// <summary>The player commanding it left the game, so the host took it.</summary>
    Departed = 1
};

/// <summary>
/// The host's decision that player <c>FromPlayer</c> no longer commands one unit and player <c>ToPlayer</c> does, in
/// the slots and lance the host chose. Every peer applies it; the sequence orders the host's transfers.
/// </summary>
struct MCMPCampaignUnitTransferCommitMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t MissionInstance = 0;
    uint32_t Sequence = 0;
    uint16_t RosterIndex = 0;
    int8_t FromPlayer = -1;
    int8_t FromSlot = -1;
    int8_t ToPlayer = -1;
    int8_t ToSlot = -1;
    int8_t ToGroup = -1;
    uint8_t Reason = 0;
};

static_assert(sizeof(MCMPCampaignUnitTransferCommitMessage) == 0x18);

/// <summary>
/// A guest's report to the host that its mission has finished starting up (sent once per mission instance). The host
/// does not let the pause start before every guest has reported.
/// </summary>
struct MCMPCampaignStartupDoneMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t MissionInstance = 0;
    int8_t CheckInId = 0;
    std::array<uint8_t, 3> Reserved{};
};

static_assert(sizeof(MCMPCampaignStartupDoneMessage) == 0x10);

/// <summary>A chunk of the completed campaign save. The bytes follow this header in the guaranteed message.</summary>
struct MCMPCampaignSaveChunkMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t TotalSize = 0;
    uint32_t Offset = 0;
    uint32_t Fingerprint = 0;
    uint16_t ChunkSize = 0;
    uint8_t Purpose = 0;
    std::array<char, 32> SaveName{};
    /// <summary>The party's shared resource points after a <c>LobbyReload</c> (0 for the other purposes).</summary>
    int32_t ResourcePoints = 0;
    /// <summary>The scenario the loaded campaign is at, for a <c>LobbyReload</c> (empty for the other purposes).</summary>
    std::array<char, 32> Scenario{};
};

static_assert(sizeof(MCMPCampaignSaveChunkMessage) == 0x5b);

namespace MCMPCampaignSavePurpose
{
    constexpr uint8_t MissionAdvance = 0;
    constexpr uint8_t StartupIdentity = 1;
    /// <summary>The host loaded another saved campaign in the logistics screens: every guest loads it too.</summary>
    constexpr uint8_t LobbyReload = 2;
}

/// <summary>A guest's application result for the host's startup company save.</summary>
struct MCMPCampaignIdentitySaveAckMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t Fingerprint = 0;
    uint8_t Accepted = 0;
    uint8_t ProtocolVersion = 0;
    std::array<uint8_t, 2> Reserved{};
};

static_assert(sizeof(MCMPCampaignIdentitySaveAckMessage) == 0x10);

/// <summary>The host advertises the campaign-only expanded mover protocol before transferring the campaign save.</summary>
struct MCMPCampaignMoverProtocolVersionMessage : public MCFIGuaranteedMessageHeader
{
    uint16_t Version = 0;
    std::array<uint8_t, 2> Reserved{};
};

static_assert(sizeof(MCMPCampaignMoverProtocolVersionMessage) == 0xc);

/// <remarks>
/// Version 7: the profile, deploy and ownership messages name a force unit by its permanent unit ID (the 16-bit
/// <c>UnitIndex</c> fields and the deploy message's campaign unit reference), no longer by its position in the force
/// list; a version 6 peer would read an ID as a position.
/// Version 8: the campaign save chunk carries the scenario and the shared resource points, and a new purpose
/// (<c>LobbyReload</c>) lets the host load another saved campaign while the party waits in the logistics screens; a
/// version 7 peer would read a longer chunk header as save bytes.
/// Version 9: campaign vehicle stock is finite and saved per mission; older peers would restore unlimited stock.
/// Version 10: campaign deployment reserves one force group per connected player.
/// Version 11: selected missile carriers have a one-vehicle stock limit.
/// </remarks>
/// Version 12: campaign vehicle availability follows the mission schedule.
/// Version 13: locked campaign vehicles remain visible with zero stock.
/// Version 14: the host can hand a unit's command to another player during a mission (two new messages).
/// Version 15: refit and ammo trucks are sold only in the first mission of each operation, one of each; an older peer's
/// shop would show them in every mission.
/// Version 16: the host announces its difficulty and the guests adopt it (one new message).
/// Version 17: the host sends its mission scripts' Betty lines, music and objective markers to the guests (one new
/// message), and a damaged component taken off a unit no longer counts as returned to the shared stock; an older peer
/// would count the stock differently.
/// Version 18: a mech's status chunk says "getting up" (body state 5) for one on the ground that has started to rise,
/// and a guest takes a fall or a stand-up from the host wherever its copy is on its path; an older guest would ignore
/// the new state and leave such a mech on the ground until the host's stood.
/// Version 19: the host tells the guests when a player's mech pilot dies (one new message); an older guest's pilot would
/// show "ejected" for one that died.
/// Version 20: each campaign mover update entry carries the unit's body facing and a ground vehicle's turret angle (two
/// bytes, 11 per entry instead of 9); a guest's copy of a standing vehicle turns to the host's facing. An older peer
/// would reject the longer entries as truncated.
/// Version 21: the host tells the guests when it withdraws a mech or a ground vehicle (one new message); an older guest
/// would keep the unit standing on its map.
/// Version 22: the host tells the guests when it gives up starting the match (one new message, header only), for the
/// notice on the session screen; an older guest would go on saying "waiting".
/// Version 23: a player's Shift+right-click on the tactical map pings that point on every player's map (one new message);
/// an older peer would drop it unread.
/// Version 24: the host's difficulty message carries its launch options (base game drop zones, the enemy using the
/// players' strikes) in a byte that was reserved; an older guest would ignore them and lay out other drop slots.
inline constexpr uint16_t MCMPCampaignMoverProtocolVersion = 24;

/// <summary>Bytes per mover in a campaign mover update: move chunk 4, status chunk 4, order id 1, facing 1, turret 1.</summary>
inline constexpr size_t MCMPCampaignMoverUpdateEntrySize = 11;

/// <summary>
/// The status word of a campaign mover update entry the host could not fill (an empty or pilotless roster entry): all
/// ones, which no real status chunk packs to (its target type and body state would both be 7, neither of which exists).
/// The guest passes such an entry over and applies the rest (code review).
/// </summary>
inline constexpr uint32_t MCMPCampaignMoverSkippedStatus = 0xffffffffU;

/// <summary>Whether an entry's status word is <see cref="MCMPCampaignMoverSkippedStatus"/>.</summary>
constexpr bool MCIsSkippedCampaignMoverStatus(uint32_t status)
{
    return status == MCMPCampaignMoverSkippedStatus;
}

/// <summary>
/// An angle in degrees as one byte for the campaign mover update: 256 steps a turn (about 1.4 degrees each), 0 for 0.
/// </summary>
constexpr uint8_t MCEncodeNetAngle(float degrees)
{
    float turns = degrees / 360.0f;
    turns -= static_cast<float>(static_cast<int32_t>(turns));
    if (turns < 0.0f)
    {
        turns += 1.0f;
    }
    return static_cast<uint8_t>(static_cast<int32_t>(turns * 256.0f + 0.5f) & 0xff);
}

/// <summary>The angle a byte from <see cref="MCEncodeNetAngle"/> stands for, in degrees from -180 to under 180.</summary>
constexpr float MCDecodeNetAngle(uint8_t value)
{
    const float degrees = static_cast<float>(value) * (360.0f / 256.0f);
    return degrees >= 180.0f ? degrees - 360.0f : degrees;
}

/// <summary>An angle difference brought into -180 to 180 degrees.</summary>
constexpr float MCWrapDegrees(float degrees)
{
    while (degrees > 180.0f)
    {
        degrees -= 360.0f;
    }
    while (degrees < -180.0f)
    {
        degrees += 360.0f;
    }
    return degrees;
}

/// <summary>
/// The body turn, in degrees in the sense of a positive Rotate control, that brings a guest's copy from
/// <paramref name="ownAngle"/> to the host's <paramref name="hostAngle"/> (both from MCMover::NetBodyAngle), or 0 within
/// <paramref name="deadBand"/>. A positive Rotate turns the frame's i axis toward its j axis, which raises the angle when j
/// lies anticlockwise of i: <paramref name="crossZ"/> is i.x * j.y - i.y * j.x, positive then.
/// </summary>
constexpr float MCHostFacingTurn(float hostAngle, float ownAngle, float crossZ, float deadBand)
{
    const float difference = MCWrapDegrees(hostAngle - ownAngle);
    if (difference <= deadBand && difference >= -deadBand)
    {
        return 0.0f;
    }
    return crossZ >= 0.0f ? difference : -difference;
}

/// <summary>A turn of <paramref name="turn"/> degrees as a 1/64-step control for a rate of <paramref name="maxTurn"/> a frame.</summary>
constexpr int8_t MCTurnControl(float turn, float maxTurn)
{
    if (maxTurn <= 0.0f)
    {
        return 0;
    }
    float steps = turn / maxTurn * 64.0f;
    steps = steps > 64.0f ? 64.0f : (steps < -64.0f ? -64.0f : steps);
    return static_cast<int8_t>(static_cast<int32_t>(steps));
}

/// <summary>A player's ready state on the cooperative campaign results screen.</summary>
struct MCMPCampaignResultsReadyMessage : public MCFIGuaranteedMessageHeader
{
    int8_t CheckInId = -1;
    uint8_t Ready = 0;
};

static_assert(sizeof(MCMPCampaignResultsReadyMessage) == 0xa);

/// <summary>A host-authoritative objective status update, scoped to one scenario instance.</summary>
struct MCMPCampaignObjectiveStatusMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t MissionInstance = 0;
    uint32_t Sequence = 0;
    uint8_t Objective = 0;
    uint8_t Status = 0;
    std::array<char, 32> ScenarioName{};
};

static_assert(sizeof(MCMPCampaignObjectiveStatusMessage) == 0x32);

/// <summary>The host's final co-op objective state and reward breakdown, sent before results ready-up.</summary>
struct MCMPCampaignObjectiveResultsMessage : public MCFIGuaranteedMessageHeader
{
    static constexpr size_t MaxObjectives = 9;

    uint32_t MissionInstance = 0;
    uint32_t FinalSequence = 0;
    int32_t ResourcePointsEarned = 0;
    uint8_t ObjectiveCount = 0;
    std::array<char, 32> ScenarioName{};
    std::array<uint8_t, MaxObjectives> Types{};
    std::array<uint8_t, MaxObjectives> Statuses{};
    std::array<int32_t, MaxObjectives> Points{};
    /// <summary>The host-formatted dynamic name for the tonnage bonus, if present.</summary>
    std::array<char, 128> TonnageBonusName{};
};

static_assert(sizeof(MCMPCampaignObjectiveResultsMessage) == 0xeb);
static_assert(sizeof(MCMPCampaignObjectiveResultsMessage) <= 0x200);

/// <summary>A confirmed capture and its authored salvage, scoped to one cooperative campaign mission instance.</summary>
struct MCMPCampaignCrateCaptureMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t MissionInstance = 0;
    int32_t PartId = -1;
    int32_t CaptorPartId = -1;
    uint16_t SalvageCount = 0;
    uint8_t ObjectClass = 0;
    int8_t Alignment = 0;
    int8_t CommanderId = -1;
    uint8_t RadioMessage = 0;
    std::array<char, 32> ScenarioName{};
};

static_assert(sizeof(MCMPCampaignCrateCaptureMessage) == 0x3a);

/// <summary>A host-confirmed authored fog reveal to apply to every participant's tactical map.</summary>
struct MCMPCampaignMapRevealMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t MissionInstance = 0;
    /// <summary>Authored ABL team ID; -1 is the Clan-side visibility layer.</summary>
    int8_t TeamId = 1;
    std::array<uint8_t, 3> Reserved{};
    float Radius = 0.0f;
    float X = 0.0f;
    float Y = 0.0f;
    std::array<char, 32> ScenarioName{};
};

static_assert(sizeof(MCMPCampaignMapRevealMessage) == 0x3c);

/// <summary>ABL SetRevealed accepts the authored team IDs -1 through 2.</summary>
constexpr bool IsCampaignMapRevealTeamValid(int32_t teamId) { return teamId >= -1 && teamId <= 2; }

/// <summary>Seconds between the host's sends of one identical, repeating authored map reveal.</summary>
inline constexpr double CampaignMapRevealRefreshSeconds = 0.25;
/// <summary>Seconds a guest keeps applying a reveal the host has repeated, after the last send reached it.</summary>
inline constexpr double CampaignMapRevealStandingSeconds = 1.0;

/// <summary>Seconds on a monotonic clock, for the reveal throttle and the guests' standing reveals.</summary>
inline double CampaignMapRevealClockSeconds()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

/// <summary>One authored reveal: the mission instance, the team and the circle.</summary>
struct CampaignMapRevealKey
{
    uint32_t MissionInstance = 0;
    int8_t TeamId = 1;
    float Radius = 0.0f;
    float X = 0.0f;
    float Y = 0.0f;

    friend bool operator==(const CampaignMapRevealKey&, const CampaignMapRevealKey&) = default;
};

/// <summary>
/// Host side: lets a reveal the mission script re-issues every tick go out once per
/// <see cref="CampaignMapRevealRefreshSeconds"/> instead of once per tick (each send is a guaranteed message to the
/// whole party). A reveal is always sent the first time, and again when the interval has passed.
/// </summary>
class CampaignMapRevealSendThrottle
{
public:
    /// <summary>Whether the reveal should be sent now; records the send when it is.</summary>
    bool ShouldSend(const CampaignMapRevealKey& key, double now)
    {
        for (Entry& entry : _Entries)
        {
            if (entry.Key == key)
            {
                if (now >= entry.LastSent && now - entry.LastSent < CampaignMapRevealRefreshSeconds)
                {
                    return false;
                }
                entry.LastSent = now;
                return true;
            }
        }
        if (_Entries.size() >= MaxEntries)
        {
            _Entries.clear();
        }
        _Entries.push_back({key, now});
        return true;
    }

    /// <summary>Forgets every reveal.</summary>
    void Reset() { _Entries.clear(); }

    /// <summary>The number of distinct reveals remembered.</summary>
    size_t Size() const { return _Entries.size(); }

private:
    struct Entry
    {
        CampaignMapRevealKey Key;
        double LastSent = 0.0;
    };

    /// <summary>A script that reveals around hundreds of points (MCX0301) still fits; a runaway clears instead of growing.</summary>
    static constexpr size_t MaxEntries = 512;
    std::vector<Entry> _Entries;
};

/// <summary>How a guest should treat a reveal the host just sent.</summary>
enum class CampaignMapRevealReceipt
{
    /// <summary>Not seen recently: applied once, as before the throttle.</summary>
    First,
    /// <summary>Seen once recently: the host is repeating it, so it now stands until it stops arriving.</summary>
    Repeated,
    /// <summary>Already standing: the host is still repeating it.</summary>
    Refreshed,
};

/// <summary>
/// Guest side: a reveal the host keeps repeating is held and applied again every frame (the visible bits are cleared
/// each frame), until <see cref="CampaignMapRevealStandingSeconds"/> pass without a send. A reveal the host sends only
/// once is applied once, so the guest sees no more of it than before.
/// </summary>
class CampaignMapRevealStanding
{
public:
    /// <summary>Records a received reveal and says how new it is.</summary>
    CampaignMapRevealReceipt Received(const CampaignMapRevealKey& key, double now)
    {
        Prune(now);
        for (Entry& entry : _Entries)
        {
            if (entry.Key == key)
            {
                entry.LastReceived = now;
                if (entry.Standing)
                {
                    return CampaignMapRevealReceipt::Refreshed;
                }
                entry.Standing = true;
                return CampaignMapRevealReceipt::Repeated;
            }
        }
        if (_Entries.size() >= MaxEntries)
        {
            _Entries.clear();
        }
        _Entries.push_back({key, now, false});
        return CampaignMapRevealReceipt::First;
    }

    /// <summary>Whether the reveal is standing now (repeated by the host and not yet expired).</summary>
    bool IsStanding(const CampaignMapRevealKey& key, double now) const
    {
        for (const Entry& entry : _Entries)
        {
            if (entry.Key == key)
            {
                return entry.Standing && now >= entry.LastReceived &&
                       now - entry.LastReceived <= CampaignMapRevealStandingSeconds;
            }
        }
        return false;
    }

    /// <summary>Calls <paramref name="apply"/> for each standing reveal of <paramref name="missionInstance"/>.</summary>
    template <typename Apply> void ApplyStanding(uint32_t missionInstance, double now, Apply&& apply)
    {
        Prune(now);
        for (const Entry& entry : _Entries)
        {
            if (entry.Standing && entry.Key.MissionInstance == missionInstance)
            {
                apply(entry.Key);
            }
        }
    }

    /// <summary>Forgets every reveal.</summary>
    void Reset() { _Entries.clear(); }

    /// <summary>The number of reveals held (standing or not).</summary>
    size_t Size() const { return _Entries.size(); }

private:
    struct Entry
    {
        CampaignMapRevealKey Key;
        double LastReceived = 0.0;
        bool Standing = false;
    };

    void Prune(double now)
    {
        std::erase_if(_Entries, [now](const Entry& entry)
                      { return now < entry.LastReceived || now - entry.LastReceived > CampaignMapRevealStandingSeconds; });
    }

    static constexpr size_t MaxEntries = 512;
    std::vector<Entry> _Entries;
};

/// <summary>Player setup (guaranteed): the server's group ids.</summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPPlayerSetupMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t AllPlayerGroupID = 0;
    uint32_t ClanGroupID = 0;
    uint32_t InnerSphereGroupID = 0;
};

static_assert(sizeof(MCMPPlayerSetupMessage) == 0x14);

/// <summary>Check-in receipt (guaranteed, to the server): the check-in id; also end scenario: the result.</summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPLongMessage : public MCFIGuaranteedMessageHeader
{
    int32_t Value = 0;
};

static_assert(sizeof(MCMPLongMessage) == 0xc);

/// <summary>Player order (guaranteed, to the server): a tactical order packed into two words.</summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPPlayerOrderMessage : public MCFIGuaranteedMessageHeader
{
    int8_t CheckInId = 0;
    /// <summary>Bit 0: sort selected movers; bit 5: queue player order; bits 1-4: 1 &lt;&lt; (group id + 1) per group.</summary>
    uint8_t Flags = 0;
    /// <summary>The order's first way point, for move and jump orders (its x and y as float bits).</summary>
    uint32_t OrderParam1 = 0;
    uint32_t OrderParam2 = 0;
    /// <summary>TacticalOrder::Pack's two words.</summary>
    std::array<uint32_t, 2> PackedOrder{};
};

static_assert(sizeof(MCMPPlayerOrderMessage) == 0x1a);

/// <summary>Campaign order with extended selection bits and a 5-bit local point-mover index.</summary>
struct MCMPCampaignPlayerOrderMessage : public MCMPPlayerOrderMessage
{
    uint16_t GroupFlagsHigh = 0;
    uint8_t PointLocalMoverId = 0;
};

static_assert(sizeof(MCMPCampaignPlayerOrderMessage) == 0x1d);

/// <summary>Player mover group (guaranteed): which movers form a group and its point man.</summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPPlayerMoverGroupMessage : public MCFIGuaranteedMessageHeader
{
    int8_t CheckInId = 0;
    int8_t GroupId = 0;
    /// <summary>(1 &lt;&lt; local index per mover) &lt;&lt; 4 | the point man's local index.</summary>
    uint16_t Members = 0;
};

static_assert(sizeof(MCMPPlayerMoverGroupMessage) == 0xc);

/// <summary>Campaign co-op group assignment for up to 24 local movers.</summary>
struct MCMPCampaignPlayerMoverGroupMessage : public MCFIGuaranteedMessageHeader
{
    int8_t CheckInId = 0;
    int8_t GroupId = 0;
    uint8_t PointIndex = 0;
    uint32_t Members = 0;
};

static_assert(sizeof(MCMPCampaignPlayerMoverGroupMessage) == 0xf);

/// <summary>Fills the campaign group packet using local roster slots, not positions within the group.</summary>
inline bool BuildCampaignPlayerMoverGroupMessage(MCMPCampaignPlayerMoverGroupMessage& message,
                                                 std::span<const int32_t> localMoverIds, int32_t pointIndex)
{
    constexpr int32_t MaxLocalMovers = 24;
    if (localMoverIds.empty() || localMoverIds.size() > MaxLocalMovers || pointIndex < 0 ||
        pointIndex >= static_cast<int32_t>(localMoverIds.size()))
    {
        return false;
    }

    uint32_t members = 0;
    for (const int32_t localMoverId : localMoverIds)
    {
        if (localMoverId < 0 || localMoverId >= MaxLocalMovers || (members & (uint32_t{1} << localMoverId)) != 0)
        {
            return false;
        }
        members |= uint32_t{1} << localMoverId;
    }

    message.PointIndex = static_cast<uint8_t>(localMoverIds[static_cast<size_t>(pointIndex)]);
    message.Members = members;
    return true;
}

/// <summary>Player artillery (guaranteed): the target's x and y and the packed ArtilleryChunk.</summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPPlayerArtilleryMessage : public MCFIGuaranteedMessageHeader
{
    float TargetX = 0;
    float TargetY = 0;
    uint32_t ArtilleryData = 0;
};

static_assert(sizeof(MCMPPlayerArtilleryMessage) == 0x14);

/// <summary>
/// Start scenario (guaranteed, to everyone): per player a value (the caller's array), per mover a flag byte (bit 0:
/// the pilot escapes by ejecting), a co-op campaign mission instance, then the mission name; sent as strlen(name) +
/// 0x3d bytes.
/// </summary>
/// <remarks>Fixed layout; the name follows it.</remarks>
struct MCMPStartScenarioMessage : public MCFIGuaranteedMessageHeader
{
    std::array<int32_t, MaxLinkupPlayers> PlayerValues{};
    std::array<uint8_t, 24> MoverFlags{};
    /// <summary>Nonzero host-generated instance id for a cooperative campaign scenario.</summary>
    uint32_t CampaignMissionInstance = 0;
};

static_assert(sizeof(MCMPStartScenarioMessage) == 0x3c);

/// <summary>Campaign co-op start: fixed PvP start layout with flags for all 80 global mover indexes.</summary>
struct MCMPCampaignStartScenarioMessage : public MCFIGuaranteedMessageHeader
{
    std::array<int32_t, MaxLinkupPlayers> PlayerValues{};
    std::array<uint8_t, MCMPCampaignMoverRoster::Capacity> MoverFlags{};
    uint32_t CampaignMissionInstance = 0;
};

static_assert(sizeof(MCMPCampaignStartScenarioMessage) == 0x74);

/// <summary>
/// Load mission, start and file report (guaranteed): a word, then a file name; sent as strlen(name) + 0xd bytes.
/// The word is a file report's checksum and is not written by the others.
/// </summary>
/// <remarks>Fixed layout; the name follows it.</remarks>
struct MCMPFileNameMessage : public MCFIGuaranteedMessageHeader
{
    int32_t Value = 0;
};

static_assert(sizeof(MCMPFileNameMessage) == 0xc);

/// <summary>Join team (guaranteed, from the host): the player, the team (0 = none) and the slot on it.</summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPJoinTeamMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t PlayerID = 0;
    int8_t Team = 0;
    int8_t Slot = 0;
};

static_assert(sizeof(MCMPJoinTeamMessage) == 0xe);

/// <summary>
/// Two longs (guaranteed, from the session screen): switch screen (the screen; the second unused), RP update (the
/// points, then the team) and tech base change (the team, then the tech base).
/// </summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPTwoLongMessage : public MCFIGuaranteedMessageHeader
{
    int32_t Value1 = 0;
    int32_t Value2 = 0;
};

static_assert(sizeof(MCMPTwoLongMessage) == 0x10);

/// <summary>One player of a configured match: the id, the team (1 or 2) and the slot on it.</summary>
struct MCMPMatchPlayer
{
    uint32_t PlayerID = 0;
    int8_t Team = 0;
    int8_t Slot = 0;
};

static_assert(sizeof(MCMPMatchPlayer) == 6);

/// <summary>
/// Start match (guaranteed, from the host): the whole of a configured match. A guest that gets it puts the players on
/// their teams, sets the tech bases and points and goes to the mech bay, without the session screen.
/// </summary>
/// <remarks>Fixed layout; the mission's bare name (zero-terminated) follows it.</remarks>
struct MCMPStartMatchMessage : public MCFIGuaranteedMessageHeader
{
    static constexpr size_t MaxMatchPlayers = 6;

    /// <summary>Each team's resource point pool.</summary>
    int32_t Team1Points = 0;
    int32_t Team2Points = 0;
    int8_t Team1TechBase = 1;
    int8_t Team2TechBase = -1;
    uint8_t NumPlayers = 0;
    /// <summary>1 for an authored multiplayer co-op match; distinct from a campaign co-op launch.</summary>
    uint8_t Cooperative = 0;
    /// <summary>1 when the trailing strings name a campaign save and scenario instead of an MPK mission.</summary>
    uint8_t CooperativeCampaign = 0;
    /// <summary>The number of 3-byte campaign unit-owner overrides after the trailing mission/scenario names.</summary>
    uint8_t NumCampaignUnitOwners = 0;
    std::array<MCMPMatchPlayer, MaxMatchPlayers> Players{};
};

static_assert(sizeof(MCMPStartMatchMessage) == 0x3a);

/// <summary>
/// <see cref="MCMPCampaignUnitOwnerMessage::UnitIndex"/> of an ownership change to a unit in the reserve: such a unit
/// has no force index, so the message names it by its permanent unit ID in <c>CooperativeMechID</c> (mechs and vehicles
/// share one ID space) instead.
/// </summary>
inline constexpr uint16_t CampaignUnitOwnerReserveIndex = 0xffff;

/// <summary>
/// Host-selected campaign force ownership. The unit is named by its permanent company unit ID in
/// <c>CooperativeMechID</c> (mechs and vehicles alike); <c>UnitIndex</c>, its position in the host's force list, is
/// kept for the logs and as the fallback for a unit with no ID.
/// </summary>
struct MCMPCampaignUnitOwnerMessage : public MCFIGuaranteedMessageHeader
{
    uint16_t UnitIndex = 0;
    uint32_t CooperativeMechID = 0;
    uint32_t OwnerID = 0;
};

static_assert(sizeof(MCMPCampaignUnitOwnerMessage) == 0x12);

/// <summary>
/// A cooperative campaign purchase request or host commit: request and commit sequence ids, kind, quantity, and a
/// zero-terminated stable catalog identity (profile file name, pilot profile/ID, or component master ID text).
/// </summary>
struct MCMPCampaignPurchaseMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t RequestID = 0;
    uint32_t Sequence = 0;
    uint8_t Kind = 0;
    uint16_t Quantity = 0;
    uint8_t OriginSlot = 0;
    uint32_t FirstMechID = 0;
    uint16_t MechIDCount = 0;
    std::array<char, 128> ItemKey{};
};

static_assert(sizeof(MCMPCampaignPurchaseMessage) == 0x9a);

/// <summary>
/// Whether a player may sell to the shared shop in a cooperative campaign. Selling mirrors the host's authority over the
/// shared company: only the host sells (mechs, vehicles, pilots and components), and the sale is then applied to every
/// guest.
/// </summary>
constexpr bool CampaignSaleAllowed(bool isHost)
{
    return isHost;
}

/// <summary>The host's committed sale, applied by every guest (<see cref="MCCampaignPurchaseKind"/> names the item).</summary>
struct MCMPCampaignSaleMessage : public MCFIGuaranteedMessageHeader
{
    uint8_t Kind = 0;
    /// <summary>The component sold (Kind Component).</summary>
    uint8_t MasterID = 0;
    /// <summary>How many components were sold.</summary>
    uint16_t Quantity = 0;
    /// <summary>The company unit ID of the mech or vehicle sold.</summary>
    uint32_t UnitID = 0;
    /// <summary>The shared wallet after the sale, so every peer ends on the host's balance.</summary>
    int32_t WalletAfter = 0;
    /// <summary>The pilot sold (Kind Pilot), zero-terminated.</summary>
    std::array<char, 32> Callsign{};
};

static_assert(sizeof(MCMPCampaignSaleMessage) == 52);

/// <summary>
/// Sets every purchase-message field a guest's request or a host's rejection carries, and clears the rest. A message
/// started in the shared message buffer holds the bytes of the last message built there, and the host discards a
/// request whose mech-ID fields are not zero, so a field left unset made a guest's purchase vanish without a trace.
/// </summary>
inline void FillCampaignPurchaseMessage(MCMPCampaignPurchaseMessage& message, uint32_t requestID,
                                        uint8_t kind, uint16_t quantity, std::string_view itemKey)
{
    message.RequestID = requestID;
    message.Sequence = 0;
    message.Kind = kind;
    message.Quantity = quantity;
    message.OriginSlot = 0;
    message.FirstMechID = 0;
    message.MechIDCount = 0;
    message.ItemKey.fill('\0');
    std::memcpy(message.ItemKey.data(), itemKey.data(), std::min(itemKey.size(), message.ItemKey.size() - 1));
}

#pragma pack(pop)

/// <summary>Meaning of the flags byte in a player-order message.</summary>
namespace MCMPPlayerOrderFlags
{
    inline constexpr uint8_t SortMovers = 0x01;
    inline constexpr uint8_t QueuePlayerOrder = 0x20;

    constexpr auto Group(int32_t groupId) -> uint8_t
    {
        return groupId >= 0 && groupId < 4 ? static_cast<uint8_t>(1u << (groupId + 1)) : 0;
    }

    constexpr auto Has(uint8_t flags, uint8_t flag) -> bool { return (flags & flag) != 0; }
}

/// <summary>A zero-terminated text at <paramref name="offset"/> of a message, read no further than its end.</summary>
inline std::string_view MessageText(std::span<const uint8_t> bytes, size_t offset)
{
    if (bytes.size() <= offset)
    {
        return {};
    }

    const std::string_view rest(reinterpret_cast<const char*>(bytes.data()) + offset, bytes.size() - offset);
    return rest.substr(0, rest.find('\0'));
}
