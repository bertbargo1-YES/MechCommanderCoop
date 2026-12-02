#include "stdafx.h"
#include "main/MCMissionGlobals.h"
#include "network/MCMultiPlayer.h"
#include "network/MCMultiPlayerHandlers.h"
#include "gui/MCGuiGlobals.h"
#include "gui/MCGuiSystem.h"
#include "gui/MCUpdateDisplay.h"
#include "lib/MCFatal.h"
#include "lib/MCFitIniFile.h"
#include "linkup/MCFidpGroup.h"
#include "linkup/MCFidpMessage.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCFidpSession.h"
#include "logistics/MCLogToolButton.h"
#include "logistics/MCPreferencesMenu.h"
#include "logistics/MCReusableDialog.h"
#include "logistics/MCSessionScreen.h"
#include "logistics/MCSplashScreen.h"
#include "main/MCGameContext.h"
#include "main/MCGameStrings.h"
#include "main/MCCoopDiagnostics.h"
#include "main/MCLogistics.h"
#include "main/MCSystemConfig.h"
#include "mission/MCMission.h"
#include "mission/MCMissionResultsScreen.h"
#include "mission/MCScenario.h"
#include "platform/MCDirectPlay.h"
#include "object/MCGameObject.h"
#include "object/MCMechWarrior.h"
#include "object/MCMover.h"
#include "object/MCObjectType.h"
#include "object/MCTurret.h"

// The multiplayer game's life, its rosters and chunk queues, its session, and the server hand-over. The sends are in
// MCMultiPlayerSend.cpp, the handlers of what arrives in MCMultiPlayerHandlers.cpp.

bool IsMPlayerGame = false;
int32_t BadSessionCounter = 0;
int32_t NumLanPlayers = 1;
MCNetProtocol LastConnectionType = MCNetProtocol::None;
float WarpFactor = 1.0f;
bool CooperativeTestCommandsOn = false;
bool CooperativeBaseDropZonesOn = false;
bool CooperativeEnemyPlayerStrikesOn = false;

namespace
{
    /// <summary>The names of the three groups the server makes.</summary>
    constexpr std::string_view AllPlayerGroupName = "AllPlayerGroup";
    constexpr std::string_view InnerSphereGroupName = "InnerSphereGroup";
    constexpr std::string_view ClanGroupName = "ClanGroup";

    /// <summary>
    /// Reads <paramref name="name"/> as the original's ReadId calls did: the value on success, 0 when the entry is
    /// missing, unchanged otherwise.
    /// </summary>
    /// <returns>Whether it was read.</returns>
    template <MCFitValue T> bool ReadEntry(MCFitIniFile& file, std::string_view name, T& value)
    {
        const MCFitResult<T> result = file.Read<T>(name);

        if (result.has_value())
        {
            value = *result;
            return true;
        }

        if (result.error() == MCFitError::VariableNotFound)
        {
            value = T{};
        }

        return false;
    }

    /// <summary>
    /// A machine that just became the server takes over the movers: each gets the server's control (SetControl 2) and
    /// its pilot's current order is cleared.
    /// </summary>
    /// <remarks>Inline in the original (SetServer and PlayerLeftGame).</remarks>
    void TakeOverMovers(MCMultiPlayer& multiPlayer)
    {
        for (int32_t i = 0; i < multiPlayer.NumMovers; i++)
        {
            const std::shared_ptr<MCMover> mover = LockObject(multiPlayer.MoverRoster[i]);

            if (mover == nullptr)
            {
                continue;
            }

            if (const int32_t result = mover->SetControl(2, 0xffffffff, -1); result != 0)
            {
                Fatal(result, " MPlayer.setServer: unable to set control ");
            }

            if (std::shared_ptr<MCMechWarrior> pilot = mover->GetPilot(); pilot != nullptr)
            {
                pilot->ClearCurTacOrder(0, 0);
                pilot->OrderState = MCOrderState::General;
            }
        }
    }
}

std::shared_ptr<MCMultiPlayer> MultiPlayer()
{
    return MCGameContext::Current().MultiPlayer();
}

// ---- lifetime ------------------------------------------------------------------------------------------------------

MCMultiPlayer::MCMultiPlayer()
{
    if (GlobalLog() != nullptr)
    {
        GlobalLog()->CurrentMission = -1;
    }

    BadSessionCounter = 0;
    ChatCallback = HandleAppChat;
    InitStartupParameters();
    IsMPlayerGame = false;
}

MCMultiPlayer::~MCMultiPlayer()
{
    // The end of the session: a co-op guest gets its own difficulty setting back.
    if (HostDifficulty >= 0)
    {
        GameDifficulty = OwnDifficulty;
    }
}

void MCMultiPlayer::ApplyHostDifficulty(int32_t difficulty)
{
    if (IsHost || difficulty < 0 || difficulty > 2)
    {
        return;
    }

    if (HostDifficulty < 0)
    {
        OwnDifficulty = GameDifficulty;
    }

    const int32_t previous = HostDifficulty;
    HostDifficulty = difficulty;
    GameDifficulty = difficulty;

    if (previous != difficulty)
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: adopted host difficulty={} own={} previousHost={}", difficulty,
                                                     OwnDifficulty, previous));
    }
}

uint8_t MCMultiPlayer::HostLaunchOptions()
{
    return static_cast<uint8_t>((CooperativeBaseDropZonesOn ? MCMPCampaignHostOptionBaseDropZones : 0) |
                                (CooperativeEnemyPlayerStrikesOn ? MCMPCampaignHostOptionEnemyPlayerStrikes : 0));
}

void MCMultiPlayer::ApplyHostOptions(uint8_t options)
{
    if (IsHost)
    {
        return;
    }

    const uint8_t known = MCMPCampaignHostOptionBaseDropZones | MCMPCampaignHostOptionEnemyPlayerStrikes;
    const uint8_t previous = HostOptions;
    HostOptions = static_cast<uint8_t>(options & known);

    if (!HostOptionsKnown || previous != HostOptions)
    {
        HostOptionsKnown = true;
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: adopted host options baseDropZones={} enemyPlayerStrikes={}",
            (HostOptions & MCMPCampaignHostOptionBaseDropZones) != 0,
            (HostOptions & MCMPCampaignHostOptionEnemyPlayerStrikes) != 0));
    }
}

int32_t MCMultiPlayer::Start()
{
    if (SessionManager == nullptr)
    {
        SessionManager = std::make_unique<MCSessionManager>(MultiPlayerAppGuid);
    }

    // The original also set the session manager's home directory (_getcwd) and installed empty file-sent and
    // file-received handlers; the port has no file transfers.
    SessionManager->ApplicationCallback = MultiPlayerApplicationCallback;
    SessionManager->SystemCallback = MultiPlayerSystemCallback;
    MsgBuffer.fill(0);
    return 0;
}

void MCMultiPlayer::InitUpdateFrequencies()
{
    MoverUpdateFrequency = -1.0f;
    TurretUpdateFrequency = -1.0f;
    WorldStateUpdateFrequency = -1.0f;
    MCFitIniFile prefsFile;
    Assert(prefsFile.Open("prefs.cfg") == 0, 0, "Could not open prefs.cfg");

    if (prefsFile.SeekBlock("Multiplayer") == 0)
    {
        for (const auto& [name, frequency] : {std::pair{"MoverUpdateFrequency", &MoverUpdateFrequency},
                                              std::pair{"TurretUpdateFrequency", &TurretUpdateFrequency},
                                              std::pair{"WorldStateUpdateFrequency", &WorldStateUpdateFrequency}})
        {
            if (!ReadEntry(prefsFile, name, *frequency))
            {
                *frequency = -1.0f;
            }
        }
    }

    prefsFile.Close();

    // A period outside 0-5 seconds (or missing) takes the default: shorter ones on a LAN (IPX or TCP/IP) outside a
    // lobby, and (port) in a cooperative campaign.
    const bool lan = SessionManager->CurrentConnection == MCNetProtocol::Ipx ||
                     SessionManager->CurrentConnection == MCNetProtocol::TcpIp;
    const std::array<float, 3> defaults =
        DefaultUpdateFrequencies(lan, LaunchedFromLobby, GameConfiguration.CooperativeCampaign);
    auto settle = [](float& frequency, float fallback)
    {
        if (frequency < 0.0f || frequency > 5.0f)
        {
            frequency = fallback;
        }
    };

    settle(MoverUpdateFrequency, defaults[0]);
    settle(TurretUpdateFrequency, defaults[1]);
    settle(WorldStateUpdateFrequency, defaults[2]);
    BroadcastFrequencies = {MoverUpdateFrequency, TurretUpdateFrequency, WorldStateUpdateFrequency};

    // Only the host's periods are used (it alone sends the updates), so only the host records them.
    if (IsServer && GameConfiguration.CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic(
            std::format("MCMP: host update periods mover={:.2f}s turret={:.2f}s worldState={:.2f}s lan={} lobbyLaunch={}",
                        MoverUpdateFrequency, TurretUpdateFrequency, WorldStateUpdateFrequency, lan,
                        LaunchedFromLobby));
    }
}

int32_t MCMultiPlayer::StartScriptedGame(MCFitIniFile& file)
{
    Assert(ReadEntry(file, "Server", IsServer), 0, " could not find Multiplayer:Server ");

    if (!LaunchedFromLobby)
    {
        Assert(ReadEntry(file, "NumPlayers", NumLanPlayers), 0, " could not find Multiplayer:NumPlayers ");
    }

    if (!StartupPakFile.empty() || !ReadEntry(file, "CheckInId", CheckInId))
    {
        CheckInId = IsServer ? 0 : -1;
    }

    Assert(ReadEntry(file, "HomeTeam", HomeTeam), 0, " could not find Multiplayer:HomeTeam ");
    const uint32_t connectResult = SessionManager->SetupLobbyConnection(nullptr, nullptr);
    auto readFrequencies = [&]
    {
        Assert(ReadEntry(file, "MoverUpdateFrequency", MoverUpdateFrequency), 0,
               " could not find Multiplayer:MoverUpdateFrequency ");
        Assert(ReadEntry(file, "WorldStateUpdateFrequency", WorldStateUpdateFrequency), 0,
               " could not find Multiplayer:WorldStateUpdateFrequency ");
    };

    if (connectResult == 0)
    {
        IsServer = SessionManager->IsHost;

        if (IsServer)
        {
            PlayerCheckedIn[CheckInId] = static_cast<int32_t>(SessionManager->MyPlayer()->Id);
            SessionManager->CreateGroup(AllPlayerGroupID, AllPlayerGroupName, {}, 0);
            SessionManager->CreateGroup(InnerSphereGroupID, InnerSphereGroupName, {}, 0);
            SessionManager->CreateGroup(ClanGroupID, ClanGroupName, {}, 0);
            readFrequencies();
        }
    }
    else if (connectResult == DPERR_NOTLOBBIED)
    {
        if (IsServer)
        {
            readFrequencies();
        }

        uint32_t protocol = 0;
        Assert(ReadEntry(file, "Protocol", protocol), 0, " could not find protocol in Multiplayer info file");
        Assert(ReadEntry(file, "SessionName", SessionName), 0, " could not find Multiplayer:SessionName ");
        Assert(ReadEntry(file, "PlayerName", PlayerName), 0, " could not find Multiplayer:PlayerName ");
        Assert((SessionManager->AvailableProtocols & protocol) != 0, 0,
               "Connection protocol specified is not available");
        const int32_t result = SessionManager->SetCurrentConnection(static_cast<MCNetProtocol>(protocol));
        Assert(result == 0, 0, "Could not connect.");
    }

    return static_cast<int32_t>(connectResult);
}

int32_t MCMultiPlayer::NumPlayers() const
{
    if (LaunchedFromLobby)
    {
        return static_cast<int32_t>(SessionManager->GetPlayers(nullptr).size());
    }

    return NumLanPlayers;
}

int32_t MCMultiPlayer::SetupLobbyGame()
{
    const uint32_t result = SessionManager->SetupLobbyConnection(ShowConnectStatus, DestroyConnectStatusWindow);

    if (result == 0)
    {
        IsMPlayerGame = true;
        IsServer = SessionManager->IsHost;
        IsHost = IsServer;

        if (SessionManager->MyPlayer() != nullptr)
        {
            if (IsServer)
            {
                ServerID = SessionManager->MyPlayer()->Id;
                HostID = ServerID;
            }
            else
            {
                ServerID = SessionManager->ServerID;
            }
        }

        if (SessionManager->CurrentConnection != MCNetProtocol::Lobby)
        {
            NumLanPlayers = static_cast<int32_t>(SessionManager->GetPlayers(nullptr).size());
        }

        if (IsServer)
        {
            SessionManager->CreateGroup(AllPlayerGroupID, AllPlayerGroupName, {}, 0);
            SessionManager->CreateGroup(InnerSphereGroupID, InnerSphereGroupName, {}, 0);
            SessionManager->CreateGroup(ClanGroupID, ClanGroupName, {}, 0);

            if (HomeTeam == 0)
            {
                SessionManager->AddPlayerToGroup(InnerSphereGroupID, 0);
                HomeTeamGroupID = InnerSphereGroupID;
                EnemyTeamGroupID = ClanGroupID;
            }
            else if (HomeTeam == 1)
            {
                SessionManager->AddPlayerToGroup(ClanGroupID, 0);
                HomeTeamGroupID = ClanGroupID;
                EnemyTeamGroupID = InnerSphereGroupID;
            }

            if (CheckInId == -1)
            {
                CheckInId = 0;
            }

            InitUpdateFrequencies();
            HandleOwnMessages = true;
            SendPlayerSetup(0, InnerSphereGroupID, ClanGroupID);
            HandleOwnMessages = false;
        }
    }

    return static_cast<int32_t>(result);
}

// ---- rosters -------------------------------------------------------------------------------------------------------

void MCMultiPlayer::AddToLocalMovers(std::shared_ptr<MCMover> mover)
{
    const int32_t localLimit = CooperativeCampaign ? MaxLocalMovers : 12;
    if (mover == nullptr || NumLocalMovers < 0 || NumLocalMovers >= localLimit)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: local mover capacity {} exceeded; attempted part={} commander={} localCount={}", localLimit,
            mover != nullptr ? mover->PartId : -1, mover != nullptr ? mover->CommanderId : -1, NumLocalMovers));
        Fatal(0, CooperativeCampaign
                     ? " Cooperative local mover capacity exceeded (maximum 24 including host-controlled scripted rescues) "
                     : " Too many local movers for network ");
    }

    LocalMovers[NumLocalMovers] = mover;
    mover->NetPlayerId = NumLocalMovers;
    NumLocalMovers++;
}

void MCMultiPlayer::AddToMoverRoster(std::shared_ptr<MCMover> mover)
{
    if (mover == nullptr)
    {
        Fatal(0, " Cannot register a null mover for multiplayer ");
    }

    for (int32_t i = 0; i < NumMovers; ++i)
    {
        const std::shared_ptr<MCMover> existing = RosterMover(i);
        if (existing == mover)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: duplicate mover registration ignored part={} existingIndex={} attemptedIndex={} class={}",
                mover->PartId, i, NumMovers, static_cast<int32_t>(mover->ObjectClass)));
            return;
        }
        if (existing != nullptr && mover->PartId >= MCMover::FirstPartId && mover->PartId < MCMover::EndPartId &&
            existing->PartId == mover->PartId)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: conflicting mover registration part={} existingIndex={} existingClass={} attemptedIndex={} attemptedClass={}",
                mover->PartId, i, static_cast<int32_t>(existing->ObjectClass), NumMovers,
                static_cast<int32_t>(mover->ObjectClass)));
            Fatal(0, " Multiplayer roster contains two different movers for one authored part ");
        }
    }

    const int32_t moverLimit = MoverCapacityForMode(CooperativeCampaign);
    if (NumMovers < 0 || NumMovers >= moverLimit)
    {
        int32_t exists = -1;
        int32_t active = -1;
        if (Scenario() != nullptr && mover->PartId > 0 &&
            static_cast<uint32_t>(mover->PartId) <= Scenario()->NumParts())
        {
            const auto& part = Scenario()->Parts[static_cast<size_t>(mover->PartId)];
            exists = part.Exists;
            active = part.Active;
        }
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: global mover capacity {} exceeded; attempted index={} part={} class={} commander={} exists={} active={} registered={}",
            moverLimit, NumMovers, mover->PartId, static_cast<int32_t>(mover->ObjectClass), mover->CommanderId,
            exists, active, NumMovers));
        for (int32_t i = 0; i < NumMovers; ++i)
        {
            if (const auto existing = RosterMover(i))
            {
                int32_t existingExists = -1;
                int32_t existingActive = -1;
                if (Scenario() != nullptr && existing->PartId > 0 &&
                    static_cast<uint32_t>(existing->PartId) <= Scenario()->NumParts())
                {
                    const auto& part = Scenario()->Parts[static_cast<size_t>(existing->PartId)];
                    existingExists = part.Exists;
                    existingActive = part.Active;
                }
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP: roster[{}] part={} class={} commander={} exists={} active={}", i, existing->PartId,
                    static_cast<int32_t>(existing->ObjectClass), existing->CommanderId, existingExists,
                    existingActive));
            }
        }
        Fatal(0, CooperativeCampaign ? " Too many movers for co-op (capacity 80; see cooperative diagnostics) "
                                     : " Too many movers for multiplay ");
    }

    MoverRoster[NumMovers] = mover;
    mover->NetRosterIndex = NumMovers;
    NumMovers++;
}

void MCMultiPlayer::AddToPlayerMoverRoster(int32_t playerNumber, std::shared_ptr<MCMover> mover)
{
    if (playerNumber < 0 || playerNumber >= MaxLinkupPlayers || mover == nullptr)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: invalid player mover roster insertion player={} part={} class={}", playerNumber,
            mover != nullptr ? mover->PartId : -1, mover != nullptr ? static_cast<int32_t>(mover->ObjectClass) : -1));
        Fatal(0, " Invalid player mover roster insertion ");
    }
    std::array<std::weak_ptr<MCMover>, MaxLocalMovers>& roster = PlayerMoverRoster[playerNumber];
    const auto free =
        std::ranges::find_if(roster, [](const std::weak_ptr<MCMover>& slot) { return LockObject(slot) == nullptr; });
    if (free == roster.end())
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: player mover roster capacity {} exceeded player={} attemptedPart={} class={}", MaxLocalMovers,
            playerNumber, mover->PartId, static_cast<int32_t>(mover->ObjectClass)));
        Fatal(0, " Player mover roster capacity exceeded ");
        return;
    }
    *free = mover;
}

bool MCMultiPlayer::AddPartObjectToRosters(const std::shared_ptr<MCGameObject>& object, bool playerPart,
                                           int32_t commanderId)
{
    if (object == nullptr || !IsMoverClass(object->ObjectClass))
    {
        if (CooperativeCampaign && object != nullptr)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: part object {} of class {} is no mover; it stays off the mover roster (registered={})",
                object->IdNumber, static_cast<int32_t>(object->ObjectClass), NumMovers));
        }
        return false;
    }

    const std::shared_ptr<MCMover> mover = std::static_pointer_cast<MCMover>(object);
    AddToMoverRoster(mover);
    if (playerPart)
    {
        AddToPlayerMoverRoster(commanderId, mover);

        if (commanderId == CheckInId)
        {
            AddToLocalMovers(mover);
        }
    }
    return true;
}

void MCMultiPlayer::AddToTurretRoster(std::shared_ptr<MCTurret> turret)
{
    if (NumTurrets >= TurretCapacityForMode(CooperativeCampaign))
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: turret roster capacity {} exceeded attemptedPart={}",
                                                      TurretCapacityForMode(CooperativeCampaign), turret->PartId));
        Fatal(0, CooperativeCampaign ? " Too many turrets for co-op (capacity 200; see cooperative diagnostics) "
                                     : " Too many turrets for multiplay ");
        return;
    }

    TurretRoster[NumTurrets] = turret;
    turret->NetRosterIndex = NumTurrets;
    NumTurrets++;
}

std::shared_ptr<MCMover> MCMultiPlayer::RosterMover(int32_t index) const
{
    return index >= 0 && index < MaxMovers && index < NumMovers
               ? LockObject(MoverRoster[static_cast<size_t>(index)])
               : nullptr;
}

std::shared_ptr<MCTurret> MCMultiPlayer::RosterTurret(int32_t index) const
{
    return index >= 0 && index < NumTurrets ? LockObject(TurretRoster[static_cast<size_t>(index)]) : nullptr;
}

// ---- chunk queues --------------------------------------------------------------------------------------------------

int32_t MCMultiPlayer::AddWorldStateChunk(MCWorldStateChunk& chunk)
{
    chunk.Pack();
    MCWorldStateChunk check;
    check.Data = chunk.Data;
    check.Unpack();

    if (!chunk.EqualTo(check))
    {
        Fatal(0, " MultiPlayer.addWorldStateChunk: WorldState Chunks don't match ");
    }

    WorldStateChunkTally[chunk.Type]++;
    WorldStateChunks.push_back(chunk.Data);
    return static_cast<int32_t>(WorldStateChunks.size());
}

int32_t MCMultiPlayer::AddMissionScriptMessageChunk(int32_t message, int32_t value)
{
    MCWorldStateChunk chunk;
    chunk.BuildMissionScriptMessage(message, value);
    return AddWorldStateChunk(chunk);
}

int32_t MCMultiPlayer::AddArtilleryChunk(int32_t commanderId, int32_t strikeType, const MCVector3D& location,
                                         int32_t seconds)
{
    MCWorldStateChunk chunk;
    chunk.BuildArtillery(commanderId, strikeType, location, seconds);
    return AddWorldStateChunk(chunk);
}

int32_t MCMultiPlayer::AddMineChunk(int32_t tileRow, int32_t tileCol, int32_t teamId, int32_t mineState,
                                    int32_t explosionType)
{
    // Diagnostic (co-op): every mine laid (state 2), spent (1) or set off (3), so that a session's log can show
    // whether a field the enemy walked around had been hit before. The mine's side: 0 the players', 1 the Clan's.
    if (CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic(
            std::format("MCMP_MINE;event={};t={:.1f};mineSide={};tile=({},{});cell=({},{});explosion={}",
                        mineState == 2 ? "laid" : mineState == 3 ? "set_off" : "spent", ScenarioTime, teamId,
                        tileRow / 3, tileCol / 3, tileRow % 3, tileCol % 3, explosionType));
    }

    MCWorldStateChunk chunk;
    chunk.BuildMine(tileRow, tileCol, teamId, mineState, explosionType);
    return AddWorldStateChunk(chunk);
}

int32_t MCMultiPlayer::AddLightOnFireChunk(MCGameObject& object, int32_t seconds)
{
    MCWorldStateChunk chunk;

    if (object.GetObjectType() != nullptr)
    {
        switch (object.ObjectClass)
        {
            case MCObjectClass::Building:
            case MCObjectClass::Tree:
            case MCObjectClass::MiscTerrainObject:
            case MCObjectClass::TreeBuilding:
            {
                chunk.BuildTerrainFire(object, seconds);
                break;
            }

            default:
            {
                Fatal(0, " MultiPlayer.addLightOnFireChunk: bad fire victim ");
            }
        }
    }

    if (CooperativeCampaign)
    {
        chunk.Pack();
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP terrain-fire-send part={} class={} objectType={} seconds={} packedData={:#010x}", object.PartId,
            static_cast<int32_t>(object.ObjectClass),
            object.GetObjectType() != nullptr ? object.GetObjectType()->ObjTypeNum : -1, seconds, chunk.Data));
    }

    // A victim without a type queues the empty chunk (a mine at cell -1, -1).
    return AddWorldStateChunk(chunk);
}

int32_t MCMultiPlayer::AddPilotKillStat(MCMover& mover, int32_t killType)
{
    MCWorldStateChunk chunk;
    chunk.BuildPilotKillStat(mover.NetRosterIndex, killType, NumMovers);
    return AddWorldStateChunk(chunk);
}

int32_t MCMultiPlayer::AddWeaponHitChunk(MCWeaponHitChunk& chunk)
{
    chunk.Pack();
    MCWeaponHitChunk check = EmptyWeaponHitChunk();
    check.Data = chunk.Data;
    check.Unpack();

    if (chunk.EqualTo(check) == 0)
    {
        Fatal(0, " MultiPlayer.addWeaponHitChunk: WeaponHit chunks don't match (save whchunk.dbg file) ");
    }

    WeaponHitChunks.push_back(chunk.Data);
    return static_cast<int32_t>(WeaponHitChunks.size());
}

int32_t MCMultiPlayer::AddWeaponHitChunk(MCGameObject& target, MCWeaponShotInfo& shotInfo, int hitFlag)
{
    MCWeaponHitChunk chunk = EmptyWeaponHitChunk();
    chunk.Build(target, shotInfo, hitFlag);

    // Pack here before writing the diagnostic so the host record contains the actual wire word, just like the guest
    // receive record. AddWeaponHitChunk packs again before queueing; packing the same decoded fields is idempotent.
    chunk.Pack();

    if (CooperativeCampaign && IsServer &&
        (chunk.TargetType != 0 || target.ObjectClass == MCObjectClass::TerrainObject))
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP hit-send targetAddress={:#x} part={} class={} targetType={} targetId={} packedData={:#010x} damage={:.2f} refit={}",
            reinterpret_cast<std::uintptr_t>(&target), target.PartId, static_cast<int32_t>(target.ObjectClass),
            chunk.TargetType, chunk.TargetId, chunk.Data, chunk.Damage, chunk.Refit));
    }
    else if (CooperativeCampaign && IsServer && IsMoverClass(target.ObjectClass))
    {
        auto& mover = static_cast<MCMover&>(target);
        const auto pilot = mover.GetPilot();
        const auto objectType = target.GetObjectType();
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP mover-hit-send index={} part={} class={} objectType={} name={} pilot={} status={} disabled={} "
            "destroyed={} packed={:#010x} damage={:.2f} cause={} location={} refit={} weapons={:.0f}/{:.0f} "
            "wounds={:.2f} effectiveness={:.3f} at=({:.0f},{:.0f})",
            mover.NetRosterIndex, mover.PartId, static_cast<int32_t>(target.ObjectClass),
            objectType != nullptr ? objectType->ObjTypeNum : -1, mover.DebugStatus,
            pilot != nullptr ? pilot->Name : std::string("<none>"), mover.Status,
            static_cast<bool>(mover.IsDisabled()), static_cast<bool>(mover.IsDestroyed()), chunk.Data, chunk.Damage,
            chunk.Cause, chunk.HitLocation, chunk.Refit, mover.WeaponEffectiveness, mover.MaxWeaponEffectiveness,
            pilot != nullptr ? pilot->Wounds : -1.0f, pilot != nullptr ? mover.GetTotalEffectiveness() : -1.0f,
            // Where the host has the unit as it is hit: with the guest's "at" on its mover-hit-receive line for the
            // same hit, the two machines' places for one unit at one moment (the logs held no positions at all).
            mover.GetPosition().X, mover.GetPosition().Y));
    }

    return AddWeaponHitChunk(chunk);
}

size_t MCMultiPlayer::GrabWeaponHitChunks(std::span<uint32_t> chunks)
{
    const size_t count = std::min(chunks.size(), WeaponHitChunks.size());
    std::copy_n(WeaponHitChunks.begin(), count, chunks.begin());
    WeaponHitChunks.erase(WeaponHitChunks.begin(), WeaponHitChunks.begin() + static_cast<ptrdiff_t>(count));
    return count;
}

// ---- the session ---------------------------------------------------------------------------------------------------

int32_t MCMultiPlayer::ConnectIpx() const
{
    if (SessionManager == nullptr)
    {
        return -1;
    }

    SessionManager->SetCurrentConnection(MCNetProtocol::Ipx);
    return 0;
}

int32_t MCMultiPlayer::CreateSession(int32_t maxPlayers)
{
    return CreateSession(std::string(SessionName), std::string(PlayerName), maxPlayers);
}

int32_t MCMultiPlayer::CreateSession(std::string_view sessionName, std::string_view playerName, int32_t maxPlayers)
{
    if (SessionManager == nullptr)
    {
        return -1;
    }

    MCFidpSession session(MultiPlayerAppGuid);
    session.SetName(sessionName);
    session.SessionDesc.dwMaxPlayers = static_cast<uint32_t>(maxPlayers);

    if (SessionManager->HostSession(session, playerName) != 0)
    {
        return -1;
    }

    IsServer = true;
    IsHost = true;
    ServerID = SessionManager->MyPlayer()->Id;
    HostID = ServerID;
    SessionManager->CreateGroup(AllPlayerGroupID, AllPlayerGroupName, {}, 0);
    SessionManager->CreateGroup(InnerSphereGroupID, InnerSphereGroupName, {}, 0);
    SessionManager->CreateGroup(ClanGroupID, ClanGroupName, {}, 0);

    if (HomeTeam == 0)
    {
        SessionManager->AddPlayerToGroup(InnerSphereGroupID, 0);
        HomeTeamGroupID = InnerSphereGroupID;
        EnemyTeamGroupID = ClanGroupID;
    }
    else if (HomeTeam == 1)
    {
        SessionManager->AddPlayerToGroup(ClanGroupID, 0);
        HomeTeamGroupID = ClanGroupID;
        EnemyTeamGroupID = InnerSphereGroupID;
    }

    if (CheckInId == -1)
    {
        CheckInId = 0;
    }

    InitUpdateFrequencies();
    return 0;
}

int32_t MCMultiPlayer::JoinSession()
{
    return JoinSession(std::string(SessionName), std::string(PlayerName));
}

int32_t MCMultiPlayer::JoinSession(std::string_view sessionName, std::string_view playerName)
{
    if (SessionManager == nullptr)
    {
        return -1;
    }

    const std::optional<std::vector<std::shared_ptr<MCFidpSession>>> sessions = SessionManager->GetSessions();

    if (!sessions.has_value() || sessions->empty())
    {
        return -1;
    }

    for (const auto& session : *sessions)
    {
        if (session->Name == sessionName)
        {
            if (SessionManager->JoinSession(session->SessionDesc.guidInstance, playerName) != 0)
            {
                return -2;
            }

            ServerID = SessionManager->ServerID;
            return 0;
        }
    }

    return -1;
}

int32_t MCMultiPlayer::ProcessReceiveList() const
{
    Assert(SessionManager != nullptr, 0);
    SessionManager->ProcessMessages();
    return 0;
}

void MCMultiPlayer::PumpNetworkTransport() const
{
    if (SessionManager != nullptr && SessionManager->DirectPlay != nullptr)
    {
        SessionManager->DirectPlay->Pump();
    }
}

std::string MCMultiPlayer::PauseRefusal() const
{
    if (!CooperativeCampaign || !InMission || Scenario() == nullptr)
    {
        return "no co-op mission is running";
    }

    if (EventsToMissionResultsScreen != 0)
    {
        return "the mission is on its results screen";
    }

    if (Turn <= 0 || Scenario()->StartingUp)
    {
        return std::format("the mission is still starting up (turn {})", Turn);
    }

    // The member ScenarioResult is the guests' copy of the host's result; the global is this machine's.
    if (ScenarioResult != 0 || ::ScenarioResult != 0)
    {
        return std::format("the mission already has a result (shared {}, local {})", ScenarioResult, ::ScenarioResult);
    }

    if (Mission() != nullptr && Mission()->EndScenarioRequested != 0)
    {
        return "the end of the mission was requested";
    }

    return {};
}

std::string MCMultiPlayer::HostPauseRefusal() const
{
    if (std::string refusal = PauseRefusal(); !refusal.empty())
    {
        return refusal;
    }

    if (SessionManager == nullptr)
    {
        return "no session";
    }

    // A guest that is still loading, or stuck loading, cannot take the pause; wait until each has reported.
    const uint32_t myId = SessionManager->MyPlayer()->Id;

    for (const uint32_t playerId : Match.TeamPlayerIds(true, HostID))
    {
        if (playerId == myId || CampaignDepartedPlayers.contains(playerId) || CampaignStartupDone.contains(playerId))
        {
            continue;
        }

        const std::shared_ptr<MCFidpPlayer> player = SessionManager->GetPlayer(playerId);
        return std::format("waiting for {} to finish starting the mission",
                           player != nullptr ? player->Name : std::format("player {}", playerId));
    }

    return {};
}

bool MCMultiPlayer::ToggleCampaignPause()
{
    if (!CooperativeCampaign || !IsHost || SessionManager == nullptr)
    {
        return false;
    }

    // One toggle per half second: a double tap or a stuck key cannot flood the guests or flip it straight back.
    constexpr uint32_t cooldownMs = 500;
    const uint32_t now = MCPort::Milliseconds();

    if (CampaignPauseToggled && now - CampaignPauseToggledMs < cooldownMs)
    {
        return false;
    }

    const bool pause = !GamePaused;

    if (pause)
    {
        // Say why nothing happened: a press that does nothing otherwise looks like a broken key.
        if (const std::string refusal = HostPauseRefusal(); !refusal.empty())
        {
            LogCooperativeCampaignDiagnostic(std::format("MCMP: pause refused: {}", refusal));
            return false;
        }
    }

    return SendCampaignPause(pause) == 0;
}

void MCMultiPlayer::ApplyCampaignPause(bool paused)
{
    if (paused == GamePaused)
    {
        return;
    }

    const uint32_t now = MCPort::Milliseconds();

    if (paused)
    {
        CampaignPauseStartedMs = now;
        GamePaused = true;
        LogCooperativeCampaignDiagnostic(
            std::format("MCMP: mission paused on {} sequence={} time={:.1f}",
                        SessionManager != nullptr ? SessionManager->MyPlayer()->Name : std::string("?"),
                        CampaignPauseSequence, ActualTime));
        return;
    }

    GamePaused = false;

    // The mission clock follows the wall clock, and so do the scripts' timers, so both are moved on by the time spent
    // paused: weapons, objectives and timed spawns resume with what they had left.
    const uint32_t pausedMs = now - CampaignPauseStartedMs;

    if (Scenario() != nullptr)
    {
        Scenario()->ShiftMissionClock(pausedMs);
    }

    if (HasGuiSystem() && GuiSystem().TimerManager != nullptr)
    {
        GuiSystem().TimerManager->ShiftRealTimeTimers(CampaignPauseStartedMs, pausedMs);
    }

    LogCooperativeCampaignDiagnostic(
        std::format("MCMP: mission resumed on {} sequence={} pausedMs={} time={:.1f}",
                    SessionManager != nullptr ? SessionManager->MyPlayer()->Name : std::string("?"),
                    CampaignPauseSequence, pausedMs, ActualTime));
}

void MCMultiPlayer::ClearCampaignPause()
{
    ApplyCampaignPause(false);
}

int MCMultiPlayer::PlayersInSession() const
{
    return static_cast<int>(SessionManager->GetPlayers(nullptr).size());
}

std::optional<std::vector<uint32_t>> MCMultiPlayer::PlayersOnHomeTeam() const
{
    const auto group = SessionManager->GetGroup(HomeTeamGroupID);
    return group != nullptr ? std::optional(group->Players) : std::nullopt;
}

std::optional<std::vector<uint32_t>> MCMultiPlayer::PlayersOnEnemyTeam() const
{
    const auto group = SessionManager->GetGroup(EnemyTeamGroupID);
    return group != nullptr ? std::optional(group->Players) : std::nullopt;
}

bool MCMultiPlayer::IsMyTeammate(uint32_t playerID) const
{
    const std::optional<std::vector<uint32_t>> players = PlayersOnHomeTeam();
    return players.has_value() && std::ranges::contains(*players, playerID);
}

bool MCMultiPlayer::IsCampaignParticipant(uint32_t playerID) const
{
    if (!CooperativeCampaign || SessionManager == nullptr || HostID == 0)
    {
        return false;
    }

    const std::shared_ptr<MCFidpPlayer> player = SessionManager->GetPlayer(playerID);
    if (player == nullptr || !player->HasPlayerNumber || player->PlayerNumber < 0 ||
        static_cast<size_t>(player->PlayerNumber) >= PlayerCheckedIn.size())
    {
        return false;
    }

    // Use the synchronized match roster anchored to the host. HomeTeamGroupID can differ between peers; that
    // session-level PvP group must not decide who participates in a shared campaign.
    const std::vector<uint32_t> participants = Match.TeamPlayerIds(true, HostID);
    return std::ranges::contains(participants, playerID);
}

bool MCMultiPlayer::AllPlayersCheckedIn()
{
    const auto& players = SessionManager->GetPlayers(nullptr);
    const std::optional<std::vector<uint32_t>> cooperativePlayers =
        CooperativeCampaign ? std::optional(Match.TeamPlayerIds(true, HostID)) : std::nullopt;
    if (CooperativeCampaign)
    {
        for (const auto& player : players)
        {
            const bool validNumber = player->HasPlayerNumber && player->PlayerNumber >= 0 &&
                                     static_cast<size_t>(player->PlayerNumber) < PlayerCheckedIn.size();
            const int32_t checkedInPlayer = validNumber ? PlayerCheckedIn[static_cast<size_t>(player->PlayerNumber)] : 0;
            const bool onCooperativeTeam = cooperativePlayers.has_value() &&
                                           std::ranges::contains(*cooperativePlayers, player->Id);
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: ready roster player name={} id={} hasNumber={} playerNumber={} checkedInPlayer={} "
                "cooperativeTeammate={}",
                player->Name, player->Id, player->HasPlayerNumber, player->PlayerNumber, checkedInPlayer,
                onCooperativeTeam));
        }

        // Campaign co-op waits for the shared home force. A session may also enumerate players outside that force;
        // they do not participate in this mission and must not hold the campaign at Logistics.
        if (!cooperativePlayers.has_value() || cooperativePlayers->empty() ||
            !std::ranges::contains(*cooperativePlayers, HostID))
        {
            LogCooperativeCampaignDiagnostic("MCMP: no host-anchored cooperative roster for ready check");
            return false;
        }

        return std::ranges::all_of(*cooperativePlayers,
                                   [this](uint32_t playerId)
                                   {
                                       // A player who joined and then left no longer holds the others at Logistics.
                                       if (CampaignDepartedPlayers.contains(playerId))
                                       {
                                           return true;
                                       }

                                       const std::shared_ptr<MCFidpPlayer> player = SessionManager->GetPlayer(playerId);
                                       if (player == nullptr || !player->HasPlayerNumber || player->PlayerNumber < 0 ||
                                           static_cast<size_t>(player->PlayerNumber) >= PlayerCheckedIn.size())
                                       {
                                           return false;
                                       }

                                       return PlayerCheckedIn[static_cast<size_t>(player->PlayerNumber)] ==
                                              static_cast<int32_t>(playerId);
                                   });
    }

    return std::ranges::all_of(players,
                               [this](const auto& player)
                               {
                                   if (!player->HasPlayerNumber)
                                   {
                                       return true;
                                   }

                                   Assert(player->PlayerNumber >= 0 && player->PlayerNumber <= 5, 0,
                                          "Invalid player number");
                                   return PlayerCheckedIn[player->PlayerNumber] != 0;
                               });
}

std::pair<int32_t, int32_t> MCMultiPlayer::CampaignResultsReadiness() const
{
    if (!CooperativeCampaign || SessionManager == nullptr)
    {
        return {0, 0};
    }

    const std::optional<std::vector<uint32_t>> teammates = PlayersOnHomeTeam();
    if (!teammates.has_value())
    {
        return {0, 0};
    }

    int32_t readyCount = 0;
    int32_t playerCount = 0;
    for (const std::shared_ptr<MCFidpPlayer>& player : SessionManager->GetPlayers(nullptr))
    {
        if (!player->HasPlayerNumber || !std::ranges::contains(*teammates, player->Id) || player->PlayerNumber < 0 ||
            static_cast<size_t>(player->PlayerNumber) >= CampaignResultsReady.size())
        {
            continue;
        }

        playerCount++;
        readyCount += CampaignResultsReady[static_cast<size_t>(player->PlayerNumber)] ? 1 : 0;
    }

    return {readyCount, playerCount};
}

bool MCMultiPlayer::AllCampaignResultsReady() const
{
    const auto [readyCount, playerCount] = CampaignResultsReadiness();
    return playerCount > 0 && readyCount == playerCount;
}

void MCMultiPlayer::SwitchServers()
{
    // The campaign host owns both simulation and company state. The legacy latency-based migration can split those
    // roles across machines, so cooperative sessions retain their configured host for the session lifetime.
    if (Cooperative || CooperativeCampaign || GameConfiguration.Cooperative || GameConfiguration.CooperativeCampaign)
    {
        return;
    }

    if (IsServer)
    {
        SessionManager->SwitchServers();
        ServerID = SessionManager->ServerID;
        IsServer = SessionManager->IsHost;
    }
}

void MCMultiPlayer::SetServer(uint32_t newServerID)
{
    ServerID = newServerID;
    const bool wasServer = IsServer;
    IsServer = SessionManager->IsHost;

    if (IsServer && !wasServer)
    {
        const std::shared_ptr<MCFidpPlayer> me = SessionManager->MyPlayer();
        HandleOwnMessages = true;
        SendChat(0, MCFormatPrintf(LoadGameString(0x378, 0xfe).c_str(), me->Name.c_str()));
        HandleOwnMessages = false;
        PlayerCheckedIn.fill(0);
    }

    if (InMission && IsServer && !wasServer)
    {
        TakeOverMovers(*this);
    }
}

void MCMultiPlayer::PlayerLeftGame(uint32_t playerID)
{
    if (SessionManager->CurrentConnection != MCNetProtocol::Lobby)
    {
        NumLanPlayers--;
    }

    if (CooperativeCampaign)
    {
        // The ready check must not wait for a player who has gone.
        CampaignDepartedPlayers.insert(playerID);
    }

    if (EventsToMissionResultsScreen != 0)
    {
        return;
    }

    const bool wasServer = IsServer;

    if (playerID == HostID)
    {
        HostID = SessionManager->ServerID;
        HostLeft = true;
        IsHost = SessionManager->IsHost;
        // Nobody is left to resume a pause the old host started.
        ClearCampaignPause();
    }

    if (SessionManager->IsHost)
    {
        IsServer = true;

        if (const auto player = SessionManager->GetPlayer(playerID); player != nullptr)
        {
            std::string text = MCFormatPrintf(LoadGameString(0x382, 0xfe).c_str(), player->Name.c_str());

            if (!wasServer)
            {
                text += LoadGameString(899, 0xfe);
            }

            HandleOwnMessages = true;
            SendChat(0, text);
            HandleOwnMessages = false;
        }
    }

    if (playerID == ServerID && InLogistics && PrepareScenarioReceived)
    {
        SendPlayerCheckIn();
    }

    ServerID = SessionManager->ServerID;

    const int32_t minimumPlayers = CooperativeCampaign ? 1 : 2;
    const bool belowMinimum = CooperativeCampaign
                                  ? NumPlayers() < minimumPlayers
                                  : (!LaunchedFromLobby ? NumPlayers() < minimumPlayers
                                                        : NumPlayers() == minimumPlayers);
    if (belowMinimum)
    {
        Mission()->EndScenarioRequested = 1;
    }

    if (InMission)
    {
        if (IsServer && !wasServer)
        {
            TakeOverMovers(*this);
        }

        // A co-op player who leaves mid-mission: the host takes over the units that player commanded, so nobody's
        // units are left with no one able to order them.
        if (CooperativeCampaign && wasServer)
        {
            if (const auto leaver = SessionManager->GetPlayer(playerID); leaver != nullptr)
            {
                TakeOverDepartedCampaignUnits(leaver->PlayerNumber);
            }
        }

        return;
    }

    if (!InLogistics)
    {
        if (GlobalLog()->CurrentScreen() == GlobalLog()->SessionScreen ||
            GlobalLog()->CurrentScreen() == GlobalLog()->LoadScreen)
        {
            const std::string reason = LoadGameString(!LaunchedFromLobby ? 0x35f : 0x365, 0xfe);
            const auto player = SessionManager->GetPlayer(playerID);
            // Port fix: the player is already gone when DirectPlay reports it; the original printed its freed name.
            MCReusableDialog& dialog = *GlobalLog()->MessageDialog;
            dialog.SetText(std::format("{} {}", player != nullptr ? player->Name : std::string(), reason));
            dialog.SetTwoButton(false);
            dialog.Callback = CancelBool;
            dialog.OkButton->Callback().SetExec(nullptr);
            char upArt[] = "bh_okay.tga";
            char downArt[] = "bg_okay.tga";
            dialog.OkButton->SetUpPicture(upArt);
            dialog.OkButton->SetDownPicture(downArt);
            dialog.OkButton->Disabled = false;
            dialog.OkButton->Draw();
            dialog.Timeout = 15000;
            dialog.Activate();
        }

        return;
    }

    if (GlobalLog() != nullptr)
    {
        bool onHomeTeam = false;

        if (const auto team = std::ranges::find(PlayerTeams, playerID, &MCMPPlayerTeam::PlayerID);
            team != PlayerTeams.end())
        {
            onHomeTeam = static_cast<uint32_t>(team->Team) == HomeTeamGroupID;
        }

        GlobalLog()->HandleLostPlayer(playerID, onHomeTeam ? 1 : 0);
    }

    if (IsServer && AllPlayersCheckedIn() && PrepareScenarioReceived)
    {
        HandleOwnMessages = true;
        SendStartScenario(PlayerCheckedIn, "");
        HandleOwnMessages = false;
    }
}

void MCMultiPlayer::LeaveSession()
{
    SessionManager->LeaveSession();
    InitStartupParameters();
}

void MCMultiPlayer::ResetScenarioRosters()
{
    NumLocalMovers = 0;
    NumMovers = 0;
    NumTurrets = 0;
    PlayerMoverRoster = {};
    MoverRoster.fill({});
    TurretRoster.fill({});
    NextMoverUpdateTime = 0.0f;
    MoverUpdateSequence = 0;
    NextTurretUpdateTime = 0.0f;
    TurretUpdateSequence = 0;
    NextWorldStateUpdateTime = 0.0f;
    WeaponHitChunks.clear();
    WorldStateChunks.clear();
    PendingCampaignPilotResults.clear();
    CampaignPilotResultsGathered = false;
    ActiveCampaignMissionInstance = 0;
    CampaignObjectiveUpdateSequence = 0;
    LastCampaignObjectiveUpdateSequence = 0;
    CampaignObjectiveResultsReceived = false;
    _CampaignObjectiveResourcePointsEarned = 0;
    CampaignCapturedCrateParts.clear();
    // A new mission never starts paused.
    GamePaused = false;
    CampaignPauseSequence = 0;
    CampaignPauseToggled = false;
    CampaignStartupDone.clear();
    CampaignStartupReported = false;
    CampaignUnitTransferSequence = 0;
    CampaignTransferSlots = {};
    CampaignTradedParts.clear();
    CampaignAbsentTakeoverPending = false;
}

void MCMultiPlayer::ResetForNewGame()
{
    if (HomeTeamGroupID != 0)
    {
        SessionManager->RemovePlayerFromGroup(HomeTeamGroupID, 0);
    }

    HomeTeamGroupID = 0;
    EnemyTeamGroupID = 0;
    ResetScenarioRosters();
    HandleOwnMessages = false;
    HostLeft = false;
    HomeTeam = -1;
    CampaignPurchaseRequestID = 0;
    CampaignPurchaseSequence = 0;
    LastCampaignPurchaseSequence = 0;
    CampaignUnitProfileTransferID = 0;
    CampaignUnitProfileTransfers.clear();
    CampaignMechSalvageTransferID = 0;
    CampaignMechSalvageTransfers.clear();
    PendingCampaignPilotResults.clear();
    CampaignPilotResultsGathered = false;
    CampaignMissionInstanceCounter = 0;
    ActiveCampaignMissionInstance = 0;
    CampaignObjectiveUpdateSequence = 0;
    LastCampaignObjectiveUpdateSequence = 0;
    CampaignObjectiveResultsReceived = false;
    _CampaignObjectiveResourcePointsEarned = 0;
    CooperativeCampaignSaveTransfer.clear();
    CooperativeCampaignSaveTransferName.clear();
    CooperativeCampaignSaveTransferFingerprint = 0;
    CooperativeCampaignSaveTransferPurpose = 0;
    CooperativeCampaignSaveExpectedSize = 0;
    CooperativeCampaignSaveReceivedSize = 0;
    CooperativeCampaignSaveReceived = false;
    CooperativeCampaignIdentitySaveReceived = false;
    CooperativeCampaignProtocolCompatible = false;
    CooperativeCampaignIdentitySaveFingerprint = 0;
    CooperativeCampaignIdentitySaveName.clear();
    CooperativeCampaignAdvancePending = false;
    CampaignResultsReady.fill(false);
    ApplyingCampaignPurchaseCommit = false;
    PlayerCheckedIn.fill(0);
    InLogistics = false;
    InMission = false;
    PrepareScenarioReceived = false;
    ScenarioResult = 0;
    PlayerTeams = {};
}

void MCMultiPlayer::InitStartupParameters()
{
    AllPlayerGroupID = 0;
    InnerSphereGroupID = 0;
    ClanGroupID = 0;
    ServerID = 0;
    HomeTeamGroupID = 0;
    EnemyTeamGroupID = 0;
    HostID = 0;
    NumLocalMovers = 0;
    NumMovers = 0;
    NumTurrets = 0;
    HandleOwnMessages = false;
    HostLeft = false;
    IsHost = false;
    IsServer = false;
    CampaignPurchaseRequestID = 0;
    CampaignPurchaseSequence = 0;
    LastCampaignPurchaseSequence = 0;
    CampaignUnitProfileTransferID = 0;
    CampaignUnitProfileTransfers.clear();
    CampaignMechSalvageTransferID = 0;
    CampaignMechSalvageTransfers.clear();
    PendingCampaignPilotResults.clear();
    CampaignPilotResultsGathered = false;
    CampaignMissionInstanceCounter = 0;
    ActiveCampaignMissionInstance = 0;
    CampaignObjectiveUpdateSequence = 0;
    LastCampaignObjectiveUpdateSequence = 0;
    CampaignObjectiveResultsReceived = false;
    _CampaignObjectiveResourcePointsEarned = 0;
    CooperativeCampaignSaveTransfer.clear();
    CooperativeCampaignSaveTransferName.clear();
    CooperativeCampaignSaveTransferFingerprint = 0;
    CooperativeCampaignSaveTransferPurpose = 0;
    CooperativeCampaignSaveExpectedSize = 0;
    CooperativeCampaignSaveReceivedSize = 0;
    CooperativeCampaignSaveReceived = false;
    CooperativeCampaignIdentitySaveReceived = false;
    CooperativeCampaignProtocolCompatible = false;
    CooperativeCampaignIdentitySaveFingerprint = 0;
    CooperativeCampaignIdentitySaveName.clear();
    CooperativeCampaignAdvancePending = false;
    CampaignResultsReady.fill(false);
    ApplyingCampaignPurchaseCommit = false;
    CheckInId = -1;
    NumLanPlayers = 1;
    HomeTeam = -1;
    SessionName.clear();
    PlayerName.clear();
    PlayerCheckedIn.fill(0);
    PlayerMoverRoster = {};
    InLogistics = false;
    InMission = false;
    PrepareScenarioReceived = false;
    ScenarioResult = 0;
    MoverRoster.fill({});
    PlayerTeams = {};
    NextMoverUpdateTime = 0.0f;
    MoverUpdateSequence = 0;
    NextTurretUpdateTime = 0.0f;
    TurretUpdateSequence = 0;
    NextWorldStateUpdateTime = 0.0f;
    WeaponHitChunks.clear();
    WorldStateChunks.clear();
}

void MCMultiPlayer::StartGuaranteedMessage(MCMPMessageType type)
{
    MCFIGuaranteedMessageHeader header;
    header.Header = GuaranteedHeader(type);
    PutMessage(header);
}

void MCMultiPlayer::StartPlainMessage(MCMPMessageType type)
{
    PutMessage(PlainHeader(type));
}

// ---- the lobby's status dialog -------------------------------------------------------------------------------------

void ShowConnectStatus()
{
    const std::string text = LoadGameString(0x354, 0xfe);

    if (GlobalLog() == nullptr)
    {
        return;
    }

    MCReusableDialog& dialog = *GlobalLog()->MessageDialog;
    dialog.SetText(text);

    if (dialog.OkButton != nullptr)
    {
        dialog.OkButton->ShowGuiWindow(false);
    }

    if (dialog.CancelButton != nullptr)
    {
        dialog.CancelButton->ShowGuiWindow(false);
    }

    dialog.Callback = nullptr;
    dialog.Activate();
    UpdateDisplay(false, false, 0, false, 0);
}

void DestroyConnectStatusWindow()
{
    if (GlobalLog() == nullptr)
    {
        return;
    }

    MCReusableDialog& dialog = *GlobalLog()->MessageDialog;
    dialog.Deactivate(0);

    if (dialog.OkButton != nullptr)
    {
        dialog.OkButton->ShowGuiWindow(true);
    }

    if (dialog.CancelButton != nullptr)
    {
        dialog.CancelButton->ShowGuiWindow(true);
    }

    dialog.SetTwoButton(true);
}

int32_t LoadMultiplayerGameSystem(MCFitIniFile& file)
{
    if (const int32_t result = file.SeekBlock("Multiplayer"); result != 0)
    {
        return result;
    }

    const MCFitResult<float> warp = file.Read<float>("WarpFactor");

    if (warp.has_value())
    {
        WarpFactor = *warp;
        return 0;
    }

    if (warp.error() == MCFitError::VariableNotFound)
    {
        WarpFactor = 0.0f;
    }

    return std::to_underlying(warp.error());
}
