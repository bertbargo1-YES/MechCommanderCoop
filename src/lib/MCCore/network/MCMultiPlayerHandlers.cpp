#include "stdafx.h"
#include "network/MCMultiPlayerHandlers.h"
#include "network/MCMultiPlayer.h"
#include "abl/MCAblDebugger.h"
#include "ai/MCMoveSystem.h"
#include "ai/MCRefit.h"
#include "ai/MCScenarioMap.h"
#include "ai/MCTacticalOrder.h"
#include "gui/MCGuiSystem.h"
#include "iface/MCCommandParser.h"
#include "iface/MCTacticalInterface.h"
#include "lib/MCFile.h"
#include "lib/MCFatal.h"
#include "lib/MCFile.h"
#include "linkup/MCFidpMessage.h"
#include "linkup/MCFidpPlayer.h"
#include "logistics/MCConnectMenu.h"
#include "logistics/MCLogToolButton.h"
#include "logistics/MCReusableDialog.h"
#include "logistics/MCSessionScreen.h"
#include "network/MCMPGameConfiguration.h"
#include "logistics/MCSplashScreen.h"
#include "main/MCGameSession.h"
#include "main/MCCoopDiagnostics.h"
#include "main/MCGameStrings.h"
#include "main/MCGamePaths.h"
#include "main/MCLogistics.h"
#include "main/MCMissionGlobals.h"
#include "mission/MCMission.h"
#include "mission/MCMissionResultsScreen.h"
#include "mission/MCScenario.h"
#include "object/MCArtillery.h"
#include "object/MCBattleMech.h"
#include "object/MCGroundVehicle.h"
#include "object/MCArtilleryChunk.h"
#include "object/MCBuilding.h"
#include "object/MCExplosion.h"
#include "object/MCExplosionType.h"
#include "object/MCForces.h"
#include "object/MCGameObject.h"
#include "object/MCMechGameSystem.h"
#include "object/MCMechWarrior.h"
#include "object/MCMasterComponent.h"
#include "object/MCMiscTerrainObject.h"
#include "object/MCMover.h"
#include "object/MCMoverGroup.h"
#include "object/MCObjectSystem.h"
#include "object/MCTerrainObject.h"
#include "object/MCTree.h"
#include "object/MCTreeBuilding.h"
#include "object/MCTurret.h"
#include "object/MCWeaponShotInfo.h"
#include "platform/MCFileSystem.h"
#include "sound/MCSoundSystem.h"
#include "sound/MCRadio.h"
#include "terrain/MCTerrain.h"
#include "terrain/MCTacticalMap.h"

// The handlers of the game's messages: what the server tells the clients (scenario start and end, the movers',
// turrets' and weapons' updates, the world's events), what the clients tell the server (check-ins, orders, artillery)
// and the session screen's own messages, and the SessionManager callbacks that dispatch to them.

auto MCCoopWithdrawal::ActiveZones() -> std::span<const Zone>
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    const std::shared_ptr<MCScenario> scenario = Scenario();

    if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || scenario == nullptr)
    {
        return {};
    }

    return ZonesFor(scenario->ScenarioScript);
}

namespace
{
    /// <summary>The entry angle of a weapon hit (WeaponHitChunk::EntryAngle) in degrees.</summary>
    constexpr std::array<float, 4> HitEntryAngles = {0.0f, 180.0f, -90.0f, 90.0f};

    /// <summary>The radio message a pilot sends for a kill, by kill kind.</summary>
    /// <remarks>
    /// The original's table has six entries; kinds 6 and 7 (allowed by BuildPilotKillStat) read on into the next
    /// data, 0 and the bytes of a string.
    /// </remarks>
    constexpr std::array<int32_t, 8> KillRadioMessages = {19, 19, 19, 19, 18, 17, 0, 0};

    /// <summary>The multiplayer game (the handlers only run with one).</summary>
    MCMultiPlayer& Game()
    {
        return *MultiPlayer();
    }

    /// <summary>Whether a mission is running a multiplayer game with company (every in-mission handler's check).</summary>
    bool InMultiplayerMission()
    {
        return Scenario() != nullptr && EventsToMissionResultsScreen == 0 &&
               (Game().CooperativeCampaign || Game().NumPlayers() > 1);
    }

    /// <summary>The value at <paramref name="offset"/> of <paramref name="bytes"/> (zero past their end).</summary>
    template <class T> T Get(std::span<const uint8_t> bytes, size_t offset)
    {
        return bytes.size() > offset ? ReadLinkupMessage<T>(bytes.subspan(offset)) : T{};
    }

    /// <summary>The byte at <paramref name="offset"/> of <paramref name="bytes"/> (0 past their end).</summary>
    uint8_t ByteAt(std::span<const uint8_t> bytes, size_t offset)
    {
        return offset < bytes.size() ? bytes[offset] : 0;
    }

    /// <summary><paramref name="count"/> packed words from <paramref name="offset"/> of <paramref name="bytes"/>.</summary>
    std::vector<uint32_t> Words(std::span<const uint8_t> bytes, size_t offset, size_t count)
    {
        std::vector<uint32_t> words(count);

        for (size_t i = 0; i < count; i++)
        {
            words[i] = Get<uint32_t>(bytes, offset + i * 4);
        }

        return words;
    }

    /// <summary>
    /// <paramref name="count"/> bytes from <paramref name="offset"/> of <paramref name="bytes"/>, as many as there are.
    /// </summary>
    std::span<const uint8_t> BytesAt(std::span<const uint8_t> bytes, size_t offset, size_t count)
    {
        return offset < bytes.size() ? bytes.subspan(offset, std::min(count, bytes.size() - offset))
                                     : std::span<const uint8_t>();
    }

    // Issue #25: every message comes from another machine, which can send anything. The checks below keep its indexes,
    // ids and names to what the game can take; a message that fails one is dropped and logged.

    /// <summary>Logs a message dropped because of what it held.</summary>
    void Dropped(std::string_view what, uint32_t fromID)
    {
        SDL_Log("MCMultiPlayer: dropped %.*s from player %u", static_cast<int>(what.size()), what.data(), fromID);
    }

    /// <summary>The player number of <paramref name="fromID"/> (-1 when it has none).</summary>
    int32_t PlayerNumberOf(uint32_t fromID)
    {
        const auto player = Game().SessionManager != nullptr ? Game().SessionManager->GetPlayer(fromID) : nullptr;
        return player != nullptr && player->PlayerNumber >= 0 && player->PlayerNumber < MaxLinkupPlayers
                   ? player->PlayerNumber
                   : -1;
    }

    /// <summary>
    /// Whether <paramref name="checkInId"/>, a check-in id or commander id in a message, is its sender's own: a player
    /// checks in, orders and calls artillery only for itself (the game numbers check-ins as the session numbers its
    /// players).
    /// </summary>
    bool IsSendersOwn(uint32_t fromID, int32_t checkInId)
    {
        return checkInId >= 0 && checkInId == PlayerNumberOf(fromID);
    }

    /// <summary>Whether world point <paramref name="point"/> (x and y) is on the game map.</summary>
    bool OnMap(const MCVector3D& point)
    {
        if (!std::isfinite(point.X) || !std::isfinite(point.Y))
        {
            return false;
        }

        int32_t tileR = 0;
        int32_t tileC = 0;
        MCScenarioMap::WorldToMapTilePos(point, tileR, tileC);
        return GameMap().OnMap(tileR, tileC);
    }

    /// <summary>Whether map cell (<paramref name="cellR"/>, <paramref name="cellC"/>) is on the game map.</summary>
    bool CellOnMap(int32_t cellR, int32_t cellC)
    {
        return cellR >= 0 && cellC >= 0 && GameMap().OnMap(cellR / MapCellDim, cellC / MapCellDim);
    }

    /// <summary>
    /// Whether <paramref name="name"/>, a file name from another machine, stays in the game's folders: relative, with
    /// no "..", drive or stream, and (with <paramref name="bare"/>) no folder at all. With
    /// <paramref name="extension"/>, it must end in it (case ignored).
    /// </summary>
    bool IsGameFileName(std::string_view name, bool bare, std::string_view extension = {})
    {
        if (!MCFileSystem::IsContainedPath(name) || (bare && name.find_first_of("\\/") != std::string_view::npos))
        {
            return false;
        }

        return extension.empty() || (name.size() >= extension.size() &&
                                     MCPort::StrICmp(name.substr(name.size() - extension.size()), extension) == 0);
    }

    /// <summary>Sets up the dialog's single OK button with the given exit.</summary>
    void ShowOkDialog(MCReusableDialog& dialog, std::string_view text, std::function<void()> exit)
    {
        dialog.SetText(text);
        dialog.SetTwoButton(false);
        dialog.Callback = nullptr;
        dialog.OkButton->Callback().SetExec(std::move(exit));
        char upArt[] = "bh_okay.tga";
        char downArt[] = "bg_okay.tga";
        dialog.OkButton->SetUpPicture(upArt);
        dialog.OkButton->SetDownPicture(downArt);
        dialog.OkButton->Disabled = false;
        dialog.OkButton->Draw();
        dialog.Activate();
    }
}

MCWeaponHitChunk EmptyWeaponHitChunk()
{
    MCWeaponHitChunk chunk;
    chunk.HitLocation = -1;
    return chunk;
}

void HandleSysCreatePlayer(const DPMSG_CREATEPLAYERORGROUP& msg)
{
    MCMultiPlayer& game = Game();

    if (game.SessionManager->CurrentConnection != MCNetProtocol::Lobby)
    {
        NumLanPlayers++;
    }

    if (game.IsServer)
    {
        game.SendPlayerSetup(msg.dpId, game.InnerSphereGroupID, game.ClanGroupID);
    }
}

void HandleSysAddPlayerToGroup(const DPMSG_ADDPLAYERTOGROUP& msg)
{
    MCMultiPlayer& game = Game();
    const auto player = game.SessionManager->GetPlayer(msg.dpIdPlayer);

    if (player != nullptr && player->PlayerNumber >= 0 && player->PlayerNumber < MaxLinkupPlayers)
    {
        game.PlayerTeams[player->PlayerNumber] = {msg.dpIdPlayer, static_cast<int32_t>(msg.dpIdGroup)};
    }
}

void HandleAppChat(MCFidpMessage& msg)
{
    const auto player = Game().SessionManager->GetPlayer(msg.FromID);
    // Port fix: a sender already gone from the session has no name; the original read through the null player.
    const std::string line = std::format("{}: {}", player != nullptr ? player->Name : std::string(),
                                         MessageText(msg.Bytes(), sizeof(MCMPChatMessage)));

    if (AblGetDebugger() != nullptr)
    {
        // The original formatted it into 256 bytes.
        AblGetDebugger()->Print(std::string_view(line).substr(0, 0xff));
    }
}

void HandleAppNewServer(uint32_t, std::span<const uint8_t> msg)
{
    Game().SetServer(static_cast<uint32_t>(ReadLinkupMessage<MCMPLongMessage>(msg).Value));
}

void HandleAppPlayerCheckIn(uint32_t fromID, std::span<const uint8_t> msg)
{
    const auto checkIn = ReadLinkupMessage<MCMPPlayerCheckInMessage>(msg);
    MCMultiPlayer& game = Game();

    if (game.CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: received scenario check-in sender={} checkInId={} homeTeam={} server={} prepareReceived={}",
            fromID, checkIn.CheckInId, checkIn.HomeTeam, game.IsServer, game.PrepareScenarioReceived));
    }

    if (!IsSendersOwn(fromID, checkIn.CheckInId))
    {
        Dropped("a check-in for another player", fromID);
        return;
    }

    if (GlobalLog() != nullptr && GlobalLog()->PlayerLights != nullptr)
    {
        GlobalLog()->PlayerLights->SetPlayerStatus(fromID, 2);
    }

    if (game.IsServer)
    {
        game.PlayerCheckedIn[static_cast<size_t>(checkIn.CheckInId)] = static_cast<int32_t>(fromID);

        if (game.AllPlayersCheckedIn())
        {
            game.HandleOwnMessages = true;
            game.SendStartScenario(game.PlayerCheckedIn, "");
            game.HandleOwnMessages = false;
        }
    }
}

void HandleAppPlayerSetup(uint32_t, std::span<const uint8_t> msg)
{
    const auto setup = ReadLinkupMessage<MCMPPlayerSetupMessage>(msg);
    MCMultiPlayer& game = Game();
    MCSessionManager& sessionManager = *game.SessionManager;

    if (game.CheckInId == -1)
    {
        game.CheckInId = sessionManager.MyPlayer()->PlayerNumber;
    }

    game.InitUpdateFrequencies();
    game.HostID = sessionManager.ServerID;
    game.ServerID = game.HostID;
    game.AllPlayerGroupID = setup.AllPlayerGroupID;
    game.ClanGroupID = setup.ClanGroupID;
    game.InnerSphereGroupID = setup.InnerSphereGroupID;

    if (game.HomeTeam == 0)
    {
        sessionManager.AddPlayerToGroup(game.InnerSphereGroupID, 0);
        game.HomeTeamGroupID = game.InnerSphereGroupID;
        game.EnemyTeamGroupID = game.ClanGroupID;
    }
    else if (game.HomeTeam == 1)
    {
        sessionManager.AddPlayerToGroup(game.ClanGroupID, 0);
        game.HomeTeamGroupID = game.ClanGroupID;
        game.EnemyTeamGroupID = game.InnerSphereGroupID;
    }

    sessionManager.AddPlayerToGroup(game.AllPlayerGroupID, 0);
}

void HandleAppPlayerCheckInReceipt(uint32_t fromID, std::span<const uint8_t> msg)
{
    const int32_t checkInId = ReadLinkupMessage<MCMPLongMessage>(msg).Value;
    MCMultiPlayer& game = Game();

    if (!IsSendersOwn(fromID, checkInId))
    {
        Dropped("a check-in receipt for another player", fromID);
        return;
    }

    game.PlayerCheckedIn[static_cast<size_t>(checkInId)] = static_cast<int32_t>(fromID);

    if (game.AllPlayersCheckedIn())
    {
        game.HandleOwnMessages = true;
        game.SendStartPlanning();
        game.HandleOwnMessages = false;
    }
}

void HandleAppStartPlanning(uint32_t, std::span<const uint8_t>)
{
    Game().InLogistics = true;
}

void HandleAppReadyForBattle(uint32_t fromID, std::span<const uint8_t> msg, bool isReady)
{
    MCMultiPlayer& game = Game();
    if (game.CooperativeCampaign || msg.size() != sizeof(MCMPPlayerCheckInMessage) || !isReady)
    {
        return;
    }

    const auto ready = ReadLinkupMessage<MCMPPlayerCheckInMessage>(msg);

    if (game.CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: deployment ready={} from {} with check-in {} (host {}, local check-in {})", isReady, fromID,
            ready.CheckInId, game.IsHost, game.CheckInId));
    }

    if (GlobalLog() == nullptr)
    {
        return;
    }

    if (!IsSendersOwn(fromID, ready.CheckInId) ||
        static_cast<size_t>(ready.CheckInId) >= game.PlayerCheckedIn.size())
    {
        if (game.CooperativeCampaign)
        {
            LogCooperativeCampaignDiagnostic("MCMP: rejected ready-for-battle sender identity");
        }

        Dropped("a ready-for-battle for another player", fromID);
        return;
    }

    if (GlobalLog()->PlayerLights != nullptr)
    {
        GlobalLog()->PlayerLights->SetPlayerStatus(fromID, isReady ? 2 : 1);
    }

    if (game.IsHost)
    {
        game.PlayerCheckedIn[static_cast<size_t>(ready.CheckInId)] = isReady ? static_cast<int32_t>(fromID) : 0;
    }

    if (game.IsHost && isReady)
    {
        if (game.AllPlayersCheckedIn())
        {
            if (game.CooperativeCampaign)
            {
                LogCooperativeCampaignDiagnostic("MCMP: all players ready; sending prepare-scenario");
            }

            if (game.SendPrepareScenario() != 0 && game.CooperativeCampaign)
            {
                game.PlayerCheckedIn.fill(0);
                game.SendResetCampaignDeploymentReady();
            }
        }
        else if (game.CooperativeCampaign)
        {
            LogCooperativeCampaignDiagnostic("MCMP: waiting for remaining ready-for-battle players");
        }
    }
}

void HandleAppCampaignDeploymentReadyRequest(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();
    if (!game.CooperativeCampaign || !game.IsHost || !game.InLogistics || game.InMission ||
        game.PrepareScenarioReceived || msg.size() != sizeof(MCMPCampaignDeploymentReadyMessage))
    {
        LogCooperativeCampaignDiagnostic("MCMP: rejected co-op deployment readiness request outside Logistics");
        return;
    }

    const MCMPCampaignDeploymentReadyMessage request = ReadLinkupMessage<MCMPCampaignDeploymentReadyMessage>(msg);
    const std::shared_ptr<MCFidpPlayer> sender = game.SessionManager->GetPlayer(fromID);
    const bool validSender = sender != nullptr && sender->HasPlayerNumber &&
                             sender->PlayerNumber == request.CheckInId && IsSendersOwn(fromID, request.CheckInId) &&
                             static_cast<size_t>(request.CheckInId) < game.PlayerCheckedIn.size() &&
                             game.IsCampaignParticipant(fromID);
    if (request.Ready > 1 || !validSender)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: rejected invalid co-op deployment readiness request from={} name={} slot={} playerNumber={} "
            "hasNumber={} participant={}",
            fromID, sender != nullptr ? sender->Name : std::string("<missing>"), request.CheckInId,
            sender != nullptr ? sender->PlayerNumber : -1, sender != nullptr && sender->HasPlayerNumber,
            game.IsCampaignParticipant(fromID)));
        Dropped("a cooperative deployment readiness request for another player", fromID);
        return;
    }

    const bool wasReady = game.IsReadyForBattle(request.CheckInId);
    const bool isReady = request.Ready != 0;
    if (wasReady == isReady)
    {
        // The requester's view differs from the host's (a guest clears every ready flag when a teammate deploys, which
        // the host used to do only for deploys it received), or it simply asked twice. Either way, say what the host
        // holds, so that the requester's screen agrees with it instead of waiting for a reply that never came.
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: ignored duplicate co-op deployment readiness request slot={} ready={}; sent the host's state back",
            request.CheckInId, isReady));
        game.SendCampaignDeploymentReadyChanged(request.CheckInId, wasReady);
        return;
    }

    if (!isReady && game.CampaignUnreadyCooldownActive(request.CheckInId))
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: ignored early co-op unready request during {}ms cooldown slot={}",
            MCMultiPlayer::CampaignReadyCooldown.count(), request.CheckInId));
        return;
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: host accepted co-op deployment readiness request from={} slot={} ready={}", fromID,
        request.CheckInId, isReady));
    game.SendCampaignDeploymentReadyChanged(request.CheckInId, isReady);

    if (isReady)
    {
        if (game.AllPlayersCheckedIn())
        {
            LogCooperativeCampaignDiagnostic("MCMP: all players ready; sending prepare-scenario");
            if (game.SendPrepareScenario() != 0)
            {
                game.PlayerCheckedIn.fill(0);
                game.SendResetCampaignDeploymentReady();
            }
        }
        else
        {
            LogCooperativeCampaignDiagnostic("MCMP: waiting for remaining ready-for-battle players");
        }
    }
}

void HandleAppCampaignDeploymentReadyChanged(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();
    if (!game.CooperativeCampaign || fromID != game.HostID || !game.InLogistics || game.InMission ||
        game.PrepareScenarioReceived || msg.size() != sizeof(MCMPCampaignDeploymentReadyMessage))
    {
        LogCooperativeCampaignDiagnostic("MCMP: rejected co-op deployment readiness change outside Logistics");
        return;
    }

    const MCMPCampaignDeploymentReadyMessage change = ReadLinkupMessage<MCMPCampaignDeploymentReadyMessage>(msg);
    if (change.Ready > 1 || change.CheckInId < 0 ||
        static_cast<size_t>(change.CheckInId) >= game.PlayerCheckedIn.size())
    {
        LogCooperativeCampaignDiagnostic("MCMP: rejected malformed co-op deployment readiness change");
        return;
    }

    const std::shared_ptr<MCFidpPlayer> player = game.SessionManager->GetPlayerNumber(change.CheckInId);
    if (player == nullptr || !player->HasPlayerNumber || player->PlayerNumber != change.CheckInId ||
        !game.IsCampaignParticipant(player->Id))
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: rejected readiness change from host for non-participant slot={} resolvedId={} name={} "
            "playerNumber={} hasNumber={} participant={}",
            change.CheckInId, player != nullptr ? player->Id : 0,
            player != nullptr ? player->Name : std::string("<missing>"), player != nullptr ? player->PlayerNumber : -1,
            player != nullptr && player->HasPlayerNumber,
            player != nullptr && game.IsCampaignParticipant(player->Id)));
        return;
    }

    const bool wasReady = game.IsReadyForBattle(change.CheckInId);
    const bool isReady = change.Ready != 0;
    if (wasReady == isReady)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: ignored duplicate co-op deployment readiness change slot={} ready={}", change.CheckInId,
            isReady));
        return;
    }

    game.PlayerCheckedIn[static_cast<size_t>(change.CheckInId)] = isReady ? static_cast<int32_t>(player->Id) : 0;
    game.RecordCampaignDeploymentReadyChange(change.CheckInId, isReady);
    if (GlobalLog() != nullptr)
    {
        if (GlobalLog()->PlayerLights != nullptr)
        {
            GlobalLog()->PlayerLights->SetPlayerStatus(player->Id, isReady ? 2 : 1);
        }
        GlobalLog()->AnnounceCampaignDeploymentReady(change.CheckInId, player->Name, isReady);
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: applied host-confirmed co-op deployment readiness slot={} player={} ready={}", change.CheckInId,
        player->Name, isReady));
}

void HandleAppJoinTeam(uint32_t, std::span<const uint8_t> msg)
{
    const auto join = ReadLinkupMessage<MCMPJoinTeamMessage>(msg);

    if (GlobalLog() != nullptr && GlobalLog()->SessionScreen != nullptr)
    {
        GlobalLog()->SessionScreen->AssignPlayer(join.PlayerID, join.Team, join.Slot, false);
    }
}

void HandleAppRPUpdate(uint32_t, std::span<const uint8_t> msg)
{
    const auto update = ReadLinkupMessage<MCMPTwoLongMessage>(msg);

    if (GlobalLog() == nullptr || GlobalLog()->SessionScreen == nullptr)
    {
        return;
    }

    const std::shared_ptr<MCSessionScreen> sessionScreen = GlobalLog()->SessionScreen;

    if (update.Value2 == 1)
    {
        sessionScreen->SetTeam1RP(update.Value1);
    }

    if (update.Value2 == 2)
    {
        sessionScreen->SetTeam2RP(update.Value1);
    }

    sessionScreen->Draw();
}

void HandleAppTechbaseChange(uint32_t, std::span<const uint8_t> msg)
{
    const auto change = ReadLinkupMessage<MCMPTwoLongMessage>(msg);

    if (GlobalLog() != nullptr && GlobalLog()->SessionScreen != nullptr)
    {
        GlobalLog()->SessionScreen->SetTeamTechBase(static_cast<int8_t>(change.Value1),
                                                    static_cast<int8_t>(change.Value2));
    }
}

void HandleAppSwitchScreen(uint32_t, std::span<const uint8_t> msg)
{
    if (ReadLinkupMessage<MCMPTwoLongMessage>(msg).Value1 == 1 && GlobalLog() != nullptr)
    {
        GlobalLog()->SetUpSessionScreen();
    }
}

void HandleAppStartScenario(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();
    const bool campaignStart = !msg.empty() && msg[0] == static_cast<uint8_t>(MCMPMessageType::CampaignStartScenario);
    const size_t startSize = campaignStart ? sizeof(MCMPCampaignStartScenarioMessage) : sizeof(MCMPStartScenarioMessage);
    if (game.CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: received campaign start-scenario sender={} hostSender={} bytes={} scenarioLoaded={} compatible={}",
            fromID, fromID == game.HostID, msg.size(), Scenario() != nullptr,
            game.CooperativeCampaignProtocolCompatible));
    }
    if (msg.size() < startSize + 1 || msg.size() > 0x1ff || campaignStart != game.CooperativeCampaign ||
        (game.CooperativeCampaign && !game.CooperativeCampaignProtocolCompatible))
    {
        Dropped("a malformed or protocol-incompatible scenario start", fromID);
        return;
    }
    uint32_t missionInstance = 0;
    std::array<uint8_t, MCMPCampaignMoverRoster::Capacity> moverFlags{};
    if (campaignStart)
    {
        const auto start = ReadLinkupMessage<MCMPCampaignStartScenarioMessage>(msg);
        missionInstance = start.CampaignMissionInstance;
        moverFlags = start.MoverFlags;
    }
    else
    {
        const auto start = ReadLinkupMessage<MCMPStartScenarioMessage>(msg);
        std::copy(start.MoverFlags.begin(), start.MoverFlags.end(), moverFlags.begin());
    }

    // A start with no scenario loaded is ignored (the original went on through a null scenario).
    if (Scenario() == nullptr)
    {
        Dropped("a scenario start outside a scenario", fromID);
        return;
    }

    if (game.CooperativeCampaign)
    {
        if (missionInstance == 0 || (!game.IsHost && fromID != game.HostID) ||
            !game.BeginCampaignMissionInstance(missionInstance))
        {
            Dropped("a cooperative campaign scenario start without a valid host mission instance", fromID);
            return;
        }
    }

    if (game.CooperativeCampaign)
    {
        for (int32_t commanderId = 0; commanderId < 3; commanderId++)
        {
            const std::shared_ptr<MCFidpPlayer> player = game.SessionManager->GetPlayerNumber(commanderId);
            if (player == nullptr)
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP: scenario roster has no player for commander {} on {}", commanderId,
                    game.SessionManager->MyPlayer()->Name));
            }
            else
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP: scenario roster commander {} is {} (player id {})", commanderId,
                    player->Name, player->Id));
            }
        }
    }

    for (uint32_t i = 1; i <= Scenario()->NumParts(); i++)
    {
        const auto player = Scenario()->Parts[i].PlayerPart
                                ? game.SessionManager->GetPlayerNumber(Scenario()->Parts[i].CommanderId)
                                : nullptr;

        if (game.CooperativeCampaign && Scenario()->Parts[i].PlayerPart)
        {
            if (player == nullptr)
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP: scenario start part {} has unrecognized commander {} on player {}",
                    i, Scenario()->Parts[i].CommanderId, game.SessionManager->MyPlayer()->Name));
            }
            else
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP: scenario start part {} commander {} maps to {} (player id {})",
                    i, Scenario()->Parts[i].CommanderId, player->Name, player->Id));
            }
        }

        if (player != nullptr)
        {
            if (const auto mover = std::dynamic_pointer_cast<MCMover>(LockObject(Scenario()->Parts[i].Object)))
            {
                mover->NetOwnerID = player->Id;
                // The original copied at most 255 characters into the name's buffer.
                mover->NetName = player->Name.substr(0, 0xff);

                if (game.CooperativeCampaign && Scenario()->Parts[i].PlayerPart)
                {
                    LogCooperativeCampaignDiagnostic(std::format(
                        "MCMP: scenario start part {} assigned network owner {} ({})", i,
                        mover->NetOwnerID, mover->NetName));
                }
            }
            else if (game.CooperativeCampaign && Scenario()->Parts[i].PlayerPart)
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP: scenario start part {} has commander {} but no mover object", i,
                    Scenario()->Parts[i].CommanderId));
            }
        }
    }

    if (game.CooperativeCampaign)
    {
        // Spawn check (diagnostic only; nothing is moved): is each player unit's start cell passable, and does any
        // friendly player unit start on top of another? A blocked cell or an overlap is logged as "spawn check WARN".
        struct SpawnPoint
        {
            uint32_t Part = 0;
            int32_t Commander = 0;
            MCVector3D Position;
        };
        constexpr float overlapDistance = 40.0f;
        std::vector<SpawnPoint> spawns;
        for (uint32_t i = 1; i <= Scenario()->NumParts(); i++)
        {
            if (!Scenario()->Parts[i].PlayerPart)
            {
                continue;
            }
            if (const auto mover = std::dynamic_pointer_cast<MCMover>(LockObject(Scenario()->Parts[i].Object)))
            {
                spawns.push_back({i, Scenario()->Parts[i].CommanderId, mover->GetPosition()});
            }
        }

        int32_t blocked = 0;
        int32_t overlapping = 0;
        for (const SpawnPoint& spawn : spawns)
        {
            const bool passable = GameMap().CellPassable(spawn.Position);
            uint32_t nearestPart = 0;
            float nearest = std::numeric_limits<float>::max();
            for (const SpawnPoint& other : spawns)
            {
                if (other.Part == spawn.Part)
                {
                    continue;
                }
                const float distance = std::hypot(spawn.Position.X - other.Position.X, spawn.Position.Y - other.Position.Y);
                if (distance < nearest)
                {
                    nearest = distance;
                    nearestPart = other.Part;
                }
            }
            const bool overlaps = nearestPart != 0 && nearest < overlapDistance;
            blocked += passable ? 0 : 1;
            overlapping += overlaps ? 1 : 0;
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: spawn check{} mission={} part={} commander={} at=({:.1f},{:.1f}) cellPassable={} "
                "nearestFriendlyPart={} distance={:.1f} overlap={}",
                passable && !overlaps ? "" : " WARN", GameConfiguration.CampaignScenario, spawn.Part, spawn.Commander,
                static_cast<double>(spawn.Position.X), static_cast<double>(spawn.Position.Y), passable, nearestPart,
                nearestPart != 0 ? static_cast<double>(nearest) : 0.0, overlaps));
        }
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: spawn check summary mission={} playerParts={} blockedCells={} overlappingParts={}",
            GameConfiguration.CampaignScenario, spawns.size(), blocked, overlapping));
    }

    for (int32_t i = 0; i < std::min(game.NumMovers, static_cast<int32_t>(moverFlags.size())); i++)
    {
        if (const std::shared_ptr<MCMover> mover = game.RosterMover(i);
            mover != nullptr && mover->GetPilot() != nullptr)
        {
            mover->GetPilot()->EscapesThruEjection = (moverFlags[static_cast<size_t>(i)] & 1) != 0 ? 1 : 0;
        }
    }

    game.InMission = true;
    game.PrepareScenarioReceived = false;

    if (game.CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: scenario start message applied on {}; localMovers={} networkMovers={} inMission={}",
            game.SessionManager->MyPlayer()->Name, game.NumLocalMovers, game.NumMovers, game.InMission));
    }

    if (AblGetDebugger() != nullptr)
    {
        AblGetDebugger()->Print(MessageText(msg, startSize));
    }
}

void HandleAppEndScenario(uint32_t, std::span<const uint8_t> msg)
{
    Game().ScenarioResult = ReadLinkupMessage<MCMPLongMessage>(msg).Value;
    // The mission is over: a pause must not carry on into the results screen.
    Game().ClearCampaignPause();
}

void HandleAppCampaignDifficulty(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    // Only the host sets the difficulty. The first announcement comes with the protocol version, before StartMatch has
    // set CooperativeCampaign on a guest, so that flag is not required here (as for the protocol announcement).
    if (game.IsHost || (fromID != game.HostID && fromID != game.ServerID) ||
        msg.size() != sizeof(MCMPCampaignDifficultyMessage))
    {
        Dropped("a campaign difficulty from a non-host or with an invalid size", fromID);
        return;
    }

    const MCMPCampaignDifficultyMessage message = ReadLinkupMessage<MCMPCampaignDifficultyMessage>(msg);

    if (message.Difficulty > 2)
    {
        Dropped("a campaign difficulty out of range", fromID);
        return;
    }

    game.ApplyHostDifficulty(message.Difficulty);
    game.ApplyHostOptions(message.HostOptions);
}

void HandleAppCampaignPause(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    // Only the host pauses: a guest never sends this, and one that arrives from anyone else is dropped.
    if (!game.CooperativeCampaign || game.IsHost || fromID != game.HostID ||
        msg.size() != sizeof(MCMPCampaignPauseMessage))
    {
        Dropped("a campaign pause from a non-host or with an invalid size", fromID);
        return;
    }

    const MCMPCampaignPauseMessage message = ReadLinkupMessage<MCMPCampaignPauseMessage>(msg);

    if (!InMultiplayerMission() || game.ActiveCampaignMissionInstance == 0 ||
        message.MissionInstance != game.ActiveCampaignMissionInstance)
    {
        Dropped("a stale campaign pause", fromID);
        return;
    }

    // Toggles are numbered; an older or repeated one never undoes a newer one.
    if (message.Sequence <= game.CampaignPauseSequence)
    {
        Dropped("an out-of-order campaign pause", fromID);
        return;
    }

    game.CampaignPauseSequence = message.Sequence;
    const bool pause = message.Paused != 0;

    if (pause)
    {
        if (const std::string refusal = game.PauseRefusal(); !refusal.empty())
        {
            LogCooperativeCampaignDiagnostic(std::format("MCMP: ignored a campaign pause (sequence={}) because {}",
                                                         message.Sequence, refusal));
            return;
        }
    }

    game.ApplyCampaignPause(pause);
}

void HandleAppCampaignUnitTransferRequest(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    if (!game.CooperativeCampaign || !game.IsServer || msg.size() != sizeof(MCMPCampaignUnitTransferRequestMessage))
    {
        Dropped("a unit transfer request that is not for this co-op host or has an invalid size", fromID);
        return;
    }

    const auto message = ReadLinkupMessage<MCMPCampaignUnitTransferRequestMessage>(msg);

    if (!InMultiplayerMission() || game.ActiveCampaignMissionInstance == 0 ||
        message.MissionInstance != game.ActiveCampaignMissionInstance)
    {
        Dropped("a stale unit transfer request", fromID);
        return;
    }

    // A player gives away only units it commands: the sender is who it says, and the slot is one of its own.
    if (!IsSendersOwn(fromID, message.CheckInId))
    {
        Dropped("a unit transfer request for another player's unit", fromID);
        return;
    }

    if (const std::string refusal = game.HostTransferCampaignUnit(
            message.CheckInId, message.FromSlot, message.ToPlayer, MCCampaignUnitTransferReason::Given);
        !refusal.empty())
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: refused player {}'s request to hand slot {} to player {}: {}", message.CheckInId, message.FromSlot,
            message.ToPlayer, refusal));
    }
}

void HandleAppCampaignUnitTransferCommit(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    // Only the host decides a transfer: a guest never sends this, and one from anyone else is dropped. The host applied
    // its own when it sent it.
    if (!game.CooperativeCampaign || game.IsServer || fromID != game.HostID ||
        msg.size() != sizeof(MCMPCampaignUnitTransferCommitMessage))
    {
        Dropped("a unit transfer from a non-host or with an invalid size", fromID);
        return;
    }

    const auto message = ReadLinkupMessage<MCMPCampaignUnitTransferCommitMessage>(msg);

    if (!InMultiplayerMission() || game.ActiveCampaignMissionInstance == 0 ||
        message.MissionInstance != game.ActiveCampaignMissionInstance)
    {
        Dropped("a stale unit transfer", fromID);
        return;
    }

    // Transfers are numbered; an older or repeated one is never applied twice.
    if (message.Sequence <= game.CampaignUnitTransferSequence)
    {
        Dropped("an out-of-order unit transfer", fromID);
        return;
    }

    game.CampaignUnitTransferSequence = message.Sequence;
    game.ApplyCampaignUnitTransfer(message);
}

void HandleAppCampaignStartupDone(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    // Only the host keeps this, and only a participant can report for its own slot.
    if (!game.CooperativeCampaign || !game.IsHost || msg.size() != sizeof(MCMPCampaignStartupDoneMessage) ||
        !game.IsCampaignParticipant(fromID))
    {
        Dropped("a campaign start-up report to a non-host, from a non-participant or with an invalid size", fromID);
        return;
    }

    const MCMPCampaignStartupDoneMessage message = ReadLinkupMessage<MCMPCampaignStartupDoneMessage>(msg);

    if (!IsSendersOwn(fromID, message.CheckInId))
    {
        Dropped("a campaign start-up report for another player", fromID);
        return;
    }

    if (game.ActiveCampaignMissionInstance == 0 || message.MissionInstance != game.ActiveCampaignMissionInstance)
    {
        Dropped("a stale campaign start-up report", fromID);
        return;
    }

    if (game.CampaignStartupDone.insert(fromID).second)
    {
        const std::shared_ptr<MCFidpPlayer> player = game.SessionManager->GetPlayer(fromID);
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: {} finished starting mission instance={}", player != nullptr ? player->Name : std::string("?"),
            message.MissionInstance));
    }
}

void HandleAppCampaignAdvance(uint32_t fromID)
{
    MCMultiPlayer& game = Game();
    if (!game.CooperativeCampaign || game.IsHost ||
        (fromID != game.ServerID && fromID != game.HostID) || Mission() == nullptr ||
        Mission()->State != MCMissionState::Results)
    {
        Dropped("a campaign advance from a non-host or outside mission results", fromID);
        return;
    }

    if (!game.CooperativeCampaignSaveReceived)
    {
        game.CooperativeCampaignAdvancePending = true;
        LogCooperativeCampaignDiagnostic("MCMP: queued campaign advance until the complete host save arrives");
        return;
    }

    game.CooperativeCampaignSaveReceived = false;
    game.CooperativeCampaignSaveTransfer.clear();
    game.CooperativeCampaignSaveExpectedSize = 0;
    game.CooperativeCampaignSaveReceivedSize = 0;
    game.CooperativeCampaignAdvancePending = false;
    Mission()->CooperativeCampaignAdvanceReceived = true;
}

void HandleAppCampaignResultsReady(uint32_t fromID, std::span<const uint8_t> bytes)
{
    MCMultiPlayer& game = Game();
    if (!game.CooperativeCampaign || Mission() == nullptr || Mission()->State != MCMissionState::Results ||
        bytes.size() != sizeof(MCMPCampaignResultsReadyMessage))
    {
        Dropped("a campaign results ready-up outside co-op results", fromID);
        return;
    }

    const MCMPCampaignResultsReadyMessage ready = ReadLinkupMessage<MCMPCampaignResultsReadyMessage>(bytes);
    if (ready.Ready > 1 || ready.CheckInId < 0 ||
        static_cast<size_t>(ready.CheckInId) >= game.CampaignResultsReady.size() ||
        !game.IsMyTeammate(fromID) || !IsSendersOwn(fromID, ready.CheckInId))
    {
        Dropped("a campaign results ready-up for another player", fromID);
        return;
    }

    game.CampaignResultsReady[static_cast<size_t>(ready.CheckInId)] = ready.Ready != 0;
    const auto [readyCount, playerCount] = game.CampaignResultsReadiness();
    LogCooperativeCampaignDiagnostic(std::format("MCMP: campaign results ready-up player={} ready={}/{}", fromID,
                                                  readyCount, playerCount));
}

void HandleAppCampaignIdentitySaveAck(uint32_t fromID, std::span<const uint8_t> bytes)
{
    MCMultiPlayer& game = Game();
    if (!game.IsHost || !GameConfiguration.CooperativeCampaign ||
        bytes.size() != sizeof(MCMPCampaignIdentitySaveAckMessage) || !game.IsMyTeammate(fromID))
    {
        Dropped("a startup company save acknowledgement from an invalid peer", fromID);
        return;
    }

    const MCMPCampaignIdentitySaveAckMessage ack = ReadLinkupMessage<MCMPCampaignIdentitySaveAckMessage>(bytes);
    if (ack.Accepted > 1 || ack.Fingerprint == 0)
    {
        Dropped("a malformed startup company save acknowledgement", fromID);
        return;
    }
    const bool compatible = ack.ProtocolVersion == MCMPCampaignMoverProtocolVersion;
    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP: startup company save ack peer={} fingerprint={:08x} accepted={} protocol={} compatible={}", fromID,
        ack.Fingerprint, ack.Accepted, ack.ProtocolVersion, compatible));
    MPConfiguredMatchIdentitySaveReport(fromID, ack.Fingerprint, ack.Accepted != 0 && compatible);
}

void HandleAppCampaignMoverProtocolVersion(uint32_t fromID, std::span<const uint8_t> bytes)
{
    MCMultiPlayer& game = Game();
    // The host negotiates the campaign-only mover protocol before StartMatch is sent: guests need this
    // announcement to accept the authoritative save, and the host sends StartMatch only after those save acks.
    // Therefore CooperativeCampaign is not set on a guest yet when this message arrives.
    if (game.IsHost || (fromID != game.HostID && fromID != game.ServerID) ||
        bytes.size() != sizeof(MCMPCampaignMoverProtocolVersionMessage))
    {
        Dropped("a campaign mover protocol announcement from an invalid peer", fromID);
        return;
    }
    const auto message = ReadLinkupMessage<MCMPCampaignMoverProtocolVersionMessage>(bytes);
    game.CooperativeCampaignProtocolCompatible = message.Version == MCMPCampaignMoverProtocolVersion;
    LogCooperativeCampaignDiagnostic(std::format("MCMP: campaign mover protocol peer={} version={} required={} compatible={}",
                                                  fromID, message.Version, MCMPCampaignMoverProtocolVersion,
                                                  game.CooperativeCampaignProtocolCompatible));
    if (!game.CooperativeCampaignProtocolCompatible)
    {
        Dropped("a campaign mover protocol version incompatible with this build", fromID);
    }
}

void HandleAppCampaignSaveChunk(uint32_t fromID, std::span<const uint8_t> bytes)
{
    MCMultiPlayer& game = Game();
    constexpr uint32_t MaxCampaignSaveTransferSize = 1024 * 1024;
    if (game.IsHost || (fromID != game.HostID && fromID != game.ServerID) ||
        bytes.size() < sizeof(MCMPCampaignSaveChunkMessage))
    {
        Dropped("a campaign save chunk from a non-host", fromID);
        return;
    }

    const MCMPCampaignSaveChunkMessage chunk = ReadLinkupMessage<MCMPCampaignSaveChunkMessage>(bytes);
    const auto saveNameEnd = std::ranges::find(chunk.SaveName, '\0');
    if (saveNameEnd == chunk.SaveName.end() || saveNameEnd == chunk.SaveName.begin())
    {
        Dropped("a campaign save chunk with an invalid save name", fromID);
        return;
    }
    const std::string saveName(chunk.SaveName.begin(), saveNameEnd);
    if (!MCFileSystem::IsContainedPath(saveName) || saveName.find_first_of("\\/") != std::string::npos ||
        ((chunk.Purpose == MCMPCampaignSavePurpose::MissionAdvance ||
          chunk.Purpose == MCMPCampaignSavePurpose::LobbyReload) &&
         saveName != GameConfiguration.Mission))
    {
        Dropped("a campaign save chunk naming a different or unsafe campaign save", fromID);
        return;
    }
    const bool startupIdentity = chunk.Purpose == MCMPCampaignSavePurpose::StartupIdentity;
    const bool missionAdvance = chunk.Purpose == MCMPCampaignSavePurpose::MissionAdvance;
    const bool lobbyReload = chunk.Purpose == MCMPCampaignSavePurpose::LobbyReload;
    if ((!startupIdentity && !missionAdvance && !lobbyReload) ||
        (startupIdentity && (game.InLogistics || game.InMission)) ||
        (missionAdvance && (!game.CooperativeCampaign || Mission() == nullptr ||
                            Mission()->State != MCMissionState::Results)) ||
        (lobbyReload && (!game.CooperativeCampaign || !game.InLogistics || game.InMission || Mission() == nullptr ||
                         Mission()->State != MCMissionState::Logistics || GlobalLog() == nullptr)))
    {
        Dropped("a campaign save chunk outside its transfer phase", fromID);
        return;
    }
    if (startupIdentity && !game.CooperativeCampaignProtocolCompatible)
    {
        LogCooperativeCampaignDiagnostic(
            "MCMP: rejecting startup campaign save because the host did not negotiate mover protocol v2");
        game.SendCampaignIdentitySaveAck(chunk.Fingerprint, false);
        return;
    }
    const size_t payloadSize = bytes.size() - sizeof(chunk);
    if (chunk.TotalSize == 0 || chunk.TotalSize > MaxCampaignSaveTransferSize || chunk.ChunkSize == 0 ||
        chunk.Fingerprint == 0 || chunk.ChunkSize != payloadSize || chunk.Offset > chunk.TotalSize ||
        chunk.ChunkSize > chunk.TotalSize - chunk.Offset)
    {
        Dropped("a malformed cooperative campaign save chunk", fromID);
        return;
    }

    if (chunk.Offset == 0)
    {
        game.CooperativeCampaignSaveTransfer.assign(chunk.TotalSize, 0);
        game.CooperativeCampaignSaveTransferName = saveName;
        game.CooperativeCampaignSaveTransferFingerprint = chunk.Fingerprint;
        game.CooperativeCampaignSaveTransferPurpose = chunk.Purpose;
        game.CooperativeCampaignSaveExpectedSize = chunk.TotalSize;
        game.CooperativeCampaignSaveReceivedSize = 0;
        game.CooperativeCampaignSaveReceived = false;
    }

    if (game.CooperativeCampaignSaveExpectedSize != chunk.TotalSize ||
        game.CooperativeCampaignSaveReceivedSize != chunk.Offset ||
        game.CooperativeCampaignSaveTransferName != saveName ||
        game.CooperativeCampaignSaveTransferFingerprint != chunk.Fingerprint ||
        game.CooperativeCampaignSaveTransferPurpose != chunk.Purpose)
    {
        const uint32_t receivedSize = game.CooperativeCampaignSaveReceivedSize;
        game.CooperativeCampaignSaveTransfer.clear();
        game.CooperativeCampaignSaveExpectedSize = 0;
        game.CooperativeCampaignSaveReceivedSize = 0;
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: rejected out-of-order campaign save chunk offset={} received={} total={}", chunk.Offset,
            receivedSize, chunk.TotalSize));
        return;
    }

    std::memcpy(game.CooperativeCampaignSaveTransfer.data() + chunk.Offset,
                bytes.data() + sizeof(chunk), payloadSize);
    game.CooperativeCampaignSaveReceivedSize += chunk.ChunkSize;
    if (game.CooperativeCampaignSaveReceivedSize != game.CooperativeCampaignSaveExpectedSize)
    {
        return;
    }

    uint32_t fingerprint = 2166136261u;
    for (const uint8_t byte : game.CooperativeCampaignSaveTransfer)
    {
        fingerprint = (fingerprint ^ byte) * 16777619u;
    }
    fingerprint = fingerprint == 0 ? 1 : fingerprint;
    if (fingerprint != chunk.Fingerprint)
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: campaign save fingerprint mismatch expected={:08x} got={:08x}",
                                                      chunk.Fingerprint, fingerprint));
        if (startupIdentity)
        {
            game.SendCampaignIdentitySaveAck(chunk.Fingerprint, false);
        }
        game.CooperativeCampaignSaveTransfer.clear();
        game.CooperativeCampaignSaveExpectedSize = 0;
        game.CooperativeCampaignSaveReceivedSize = 0;
        return;
    }

    const std::string savePath = GamePath(SavePath, saveName, ".sav");
    MCFile campaignSave;
    if (const int32_t result = campaignSave.Create(savePath); result != 0)
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: couldn't create received campaign save {} (error {})",
                                                      savePath, result));
        if (startupIdentity)
        {
            game.SendCampaignIdentitySaveAck(chunk.Fingerprint, false);
        }
        return;
    }

    if (campaignSave.Write(game.CooperativeCampaignSaveTransfer) !=
        static_cast<int32_t>(game.CooperativeCampaignSaveTransfer.size()))
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: couldn't write complete received campaign save {}",
                                                      savePath));
        if (startupIdentity)
        {
            game.SendCampaignIdentitySaveAck(chunk.Fingerprint, false);
        }
        return;
    }

    campaignSave.Close();
    if (MPGameFileFingerprint(savePath) != chunk.Fingerprint)
    {
        LogCooperativeCampaignDiagnostic(std::format("MCMP: received campaign save failed read-back verification {}",
                                                      savePath));
        if (startupIdentity)
        {
            game.SendCampaignIdentitySaveAck(chunk.Fingerprint, false);
        }
        return;
    }

    game.CooperativeCampaignSaveReceived = true;
    LogCooperativeCampaignDiagnostic(std::format("MCMP: received host campaign save {} bytes into {} fingerprint={:08x}",
                                                  game.CooperativeCampaignSaveTransfer.size(), savePath,
                                                  chunk.Fingerprint));

    if (startupIdentity)
    {
        game.CooperativeCampaignIdentitySaveReceived = true;
        game.CooperativeCampaignIdentitySaveFingerprint = chunk.Fingerprint;
        game.CooperativeCampaignIdentitySaveName = saveName;
        game.SendCampaignIdentitySaveAck(chunk.Fingerprint, true);
        LogCooperativeCampaignDiagnostic("MCMP: startup company save verified and acknowledged to host");
        return;
    }

    if (lobbyReload)
    {
        // Nothing of this transfer may be mistaken for the save of a later mission advance.
        game.CooperativeCampaignSaveReceived = false;
        game.CooperativeCampaignSaveTransfer.clear();
        game.CooperativeCampaignSaveExpectedSize = 0;
        game.CooperativeCampaignSaveReceivedSize = 0;
        const auto scenarioEnd = std::ranges::find(chunk.Scenario, '\0');
        GlobalLog()->ApplyCooperativeLobbyReload(std::string_view(chunk.Scenario.begin(), scenarioEnd),
                                                  chunk.ResourcePoints);
        return;
    }

    if (game.CooperativeCampaignAdvancePending && Mission() != nullptr)
    {
        game.CooperativeCampaignAdvancePending = false;
        game.CooperativeCampaignSaveReceived = false;
        game.CooperativeCampaignSaveTransfer.clear();
        game.CooperativeCampaignSaveExpectedSize = 0;
        game.CooperativeCampaignSaveReceivedSize = 0;
        Mission()->CooperativeCampaignAdvanceReceived = true;
        LogCooperativeCampaignDiagnostic("MCMP: applying queued campaign advance after complete host save arrived");
    }
}

void HandleAppPlayerOrder(uint32_t fromID, std::span<const uint8_t> msg)
{
    const bool campaignOrder = !msg.empty() && msg[0] == static_cast<uint8_t>(MCMPMessageType::CampaignPlayerOrder);
    const size_t expectedSize = campaignOrder ? sizeof(MCMPCampaignPlayerOrderMessage) : sizeof(MCMPPlayerOrderMessage);
    if (msg.size() != expectedSize)
    {
        Dropped("a malformed multiplayer tactical order", fromID);
        return;
    }
    const auto message = ReadLinkupMessage<MCMPPlayerOrderMessage>(msg);

    if (!InMultiplayerMission())
    {
        return;
    }

    std::shared_ptr<MCCommander> commander = CommanderById(message.CheckInId);

    if (!Game().IsServer)
    {
        return;
    }

    if (!IsSendersOwn(fromID, message.CheckInId) || commander == nullptr)
    {
        Dropped("an order for another player's units", fromID);
        return;
    }

    MCTacticalOrder order;
    order.Reset();
    order.Data[0] = message.PackedOrder[0];
    order.Data[1] = message.PackedOrder[1];
    order.Unpack();
    if (campaignOrder)
    {
        const uint16_t groupFlagsHigh = Get<uint16_t>(msg, sizeof(MCMPPlayerOrderMessage));
        const uint8_t pointIndex = ByteAt(msg, sizeof(MCMPPlayerOrderMessage) + sizeof(uint16_t));
        if (pointIndex >= MCMultiPlayer::MaxLocalMovers || (groupFlagsHigh & 0xf000) != 0)
        {
            Dropped("a tactical order with an invalid local point-mover index", fromID);
            return;
        }
        order.GroupFlags |= static_cast<uint32_t>(groupFlagsHigh) << 12;
        order.PointLocalMoverId = static_cast<int8_t>(pointIndex);
    }
    MCVector3D wayPoint;
    wayPoint.X = std::bit_cast<float>(message.OrderParam1);
    wayPoint.Y = std::bit_cast<float>(message.OrderParam2);

    // The way point (sent for move and jump orders, zero otherwise), the order and its aim must be ones the game has:
    // an aim goes straight to the target's armor tables.
    const auto aimTarget = std::dynamic_pointer_cast<MCMover>(LockObject(order.Target));
    const bool aimValid =
        order.AttackParams.AimLocation == -1 || (order.AttackParams.AimLocation >= 0 && aimTarget != nullptr &&
                                                 aimTarget->IsHitLocation(order.AttackParams.AimLocation));
    const bool wayPointValid = (message.OrderParam1 == 0 && message.OrderParam2 == 0) || OnMap(wayPoint);
    const bool targetPointValid =
        order.Code != MCTacticalOrderCode::AttackPoint || OnMap(order.AttackParams.TargetPoint);

    if (order.Code >= MCTacticalOrderCode::Count || !aimValid || !wayPointValid || !targetPointValid)
    {
        Dropped("an order the game can't carry out", fromID);
        return;
    }

    wayPoint.Z = MCTerrain::GetTerrainElevation(wayPoint);
    order.SetWayPoint(0, wayPoint);

    // A jump-attack (method 1) becomes a jump to the target's position, as Parser::SendTacOrder does locally.
    if (order.Code == MCTacticalOrderCode::AttackObject && order.AttackParams.Method == 1)
    {
        order.Code = MCTacticalOrderCode::JumpToObject;
        order.MoveParams.Wait = 0;
        order.MoveParams.WayPath.Mode[0] = 0;

        if (LockObject(order.Target) != nullptr)
        {
            order.SetWayPoint(0, LockObject(order.Target)->GetPosition());
        }
    }

    if (order.Code == MCTacticalOrderCode::JumpToObject)
    {
        order.Code = MCTacticalOrderCode::JumpToPoint;
        Assert(LockObject(order.Target) != nullptr, 0, " JumpToObject is NULL ");

        // A jump to a target that isn't there is dropped (the original went on through the null target).
        if (LockObject(order.Target) == nullptr)
        {
            Dropped("a jump to no target", fromID);
            return;
        }

        order.SetWayPoint(0, LockObject(order.Target)->GetPosition());
    }

    std::array<std::shared_ptr<MCMover>, MCMultiPlayer::MaxLocalMovers> movers{};
    std::shared_ptr<MCMover> point;
    const int32_t numMovers = order.GetGroup(message.CheckInId, movers, point);
    if (Game().CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: received tactical order from={} checkIn={} code={} selectedMovers={} groupFlags=0x{:02x} waypoint=({}, {})",
            fromID, message.CheckInId, static_cast<int32_t>(order.Code), numMovers, message.Flags,
            wayPoint.X, wayPoint.Y));
        for (int32_t i = 0; i < numMovers; i++)
        {
            if (movers[i] != nullptr)
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP: applying tactical order to part={} owner={}", movers[i]->PartId,
                    movers[i]->NetPlayerId));
            }
        }

        // An attack the pilots answer with "negative" is one whose target is gone or can't be attacked; say which, so
        // a refusal in play can be told from a target that was never resolved.
        if (order.Code == MCTacticalOrderCode::AttackObject)
        {
            if (const std::shared_ptr<MCGameObject> target = LockObject(order.Target); target != nullptr)
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP: tactical order target part={} class={} commander={} exists={} destroyed={} disabled={} "
                    "inTransport={} obliterate={} packed=0x{:08x}",
                    target->PartId, static_cast<int32_t>(target->ObjectClass), target->GetCommanderId(),
                    target->GetExists(), target->IsDestroyed(), target->IsDisabled(), target->InTransport(),
                    order.AttackParams.Obliterate, order.Data[1]));
            }
            else
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP: tactical order target none (the order's target did not resolve) code={} packed=0x{:08x}",
                    static_cast<int32_t>(order.Code), order.Data[1]));
            }
        }
    }
    std::array<MCVector3D, 72> jumpGoals{};
    // Bits 1-4: the order goes to group (bit - 1) of the commander too.
    auto groupFlagged = [&](int32_t groupId)
    {
        return MCMPPlayerOrderFlags::Has(message.Flags, MCMPPlayerOrderFlags::Group(groupId));
    };

    if (order.Code == MCTacticalOrderCode::JumpToPoint)
    {
        int32_t numGoals = numMovers;

        for (int32_t groupId = 0; groupId < 4; groupId++)
        {
            if (groupFlagged(groupId))
            {
                numGoals += commander->GetGroup(groupId)->NumMovers();
            }
        }

        CalcJumpGoals(order.GetWayPoint(0), std::min(numGoals, static_cast<int32_t>(jumpGoals.size())), jumpGoals,
                      order.GetJumpTarget());
    }

    const int queuePlayerOrder = MCMPPlayerOrderFlags::Has(message.Flags, MCMPPlayerOrderFlags::QueuePlayerOrder) ? 1 : 0;

    if (numMovers > 0)
    {
        const bool sortMovers = MCMPPlayerOrderFlags::Has(message.Flags, MCMPPlayerOrderFlags::SortMovers);

        if (sortMovers)
        {
            SortMoverList(std::span<const std::shared_ptr<MCMover>>(movers).first(static_cast<size_t>(numMovers)),
                          order.GetWayPoint(0));
        }

        for (int32_t i = 0; i < numMovers; i++)
        {
            const std::shared_ptr<MCMover>& mover = movers[i];

            if (mover == nullptr || mover == LockObject(order.Target))
            {
                continue;
            }

            if (sortMovers)
            {
                order.SelectionIndex = mover->SelectionIndex;
            }

            if (order.Code == MCTacticalOrderCode::JumpToPoint)
            {
                order.SetWayPoint(0, jumpGoals[i]);
            }

            mover->HandleTacticalOrder(order, 1, queuePlayerOrder);
        }
    }

    int32_t goalIndex = numMovers;

    for (int32_t groupId = 0; groupId < 4; groupId++)
    {
        if (!groupFlagged(groupId))
        {
            continue;
        }

        std::span<const MCVector3D> destinations;

        if (order.Code == MCTacticalOrderCode::JumpToPoint)
        {
            destinations = std::span<const MCVector3D>(jumpGoals).subspan(
                std::min(static_cast<size_t>(goalIndex), jumpGoals.size()));
            goalIndex += commander->GetGroup(groupId)->NumMovers();
        }

        commander->GetGroup(groupId)->HandleTacticalOrder(order, 1, destinations, queuePlayerOrder);
    }
}

void HandleAppPlayerMoverGroup(uint32_t fromID, std::span<const uint8_t> msg)
{
    const auto message = ReadLinkupMessage<MCMPPlayerMoverGroupMessage>(msg);

    if (!InMultiplayerMission())
    {
        return;
    }

    const std::shared_ptr<MCCommander> commander = CommanderById(message.CheckInId);

    if (!IsSendersOwn(fromID, message.CheckInId) || commander == nullptr || message.GroupId < 0 ||
        message.GroupId >= MCCommander::MaxGroups)
    {
        Dropped("a group for another player's units", fromID);
        return;
    }

    const std::array<std::weak_ptr<MCMover>, MCMultiPlayer::MaxLocalMovers>& playerMovers =
        Game().PlayerMoverRoster[static_cast<size_t>(message.CheckInId)];
    uint32_t memberBits = message.Members >> 4;
    std::vector<std::shared_ptr<MCMover>> movers;

    for (const std::weak_ptr<MCMover>& mover : playerMovers)
    {
        // A slot whose mover is gone isn't added (the original added the null).
        if ((memberBits & 1) != 0 && LockObject(mover) != nullptr)
        {
            movers.push_back(LockObject(mover));
        }

        memberBits >>= 1;
    }

    const auto numMovers = static_cast<int32_t>(movers.size());

    int32_t pointIndex = message.Members & 0xf;
    int32_t i = 0;

    // A point past the 12 slots (from the message) is no mover (the original read past them).
    const std::shared_ptr<MCMover> pointMover = pointIndex < MCMultiPlayer::MaxLocalMovers
                                                    ? LockObject(playerMovers[static_cast<size_t>(pointIndex)])
                                                    : nullptr;

    for (; i < numMovers; i++)
    {
        if (pointMover == movers[i])
        {
            pointIndex = i;
            break;
        }
    }

    Assert(i < numMovers, 0, " handleAppPlayerMoverGroup: bad pointMover ");
    commander->SetGroup(message.GroupId, movers, pointIndex);
}

void HandleAppCampaignPlayerMoverGroup(uint32_t fromID, std::span<const uint8_t> msg)
{
    if (msg.size() != sizeof(MCMPCampaignPlayerMoverGroupMessage) || !Game().CooperativeCampaign ||
        !InMultiplayerMission())
    {
        Dropped("a malformed or non-campaign extended player-mover group", fromID);
        return;
    }

    const auto message = ReadLinkupMessage<MCMPCampaignPlayerMoverGroupMessage>(msg);
    const std::shared_ptr<MCCommander> commander = CommanderById(message.CheckInId);
    constexpr uint32_t LocalMask = (uint32_t{1} << MCMultiPlayer::MaxLocalMovers) - 1;
    if (!IsSendersOwn(fromID, message.CheckInId) || commander == nullptr || message.GroupId < 0 ||
        message.GroupId >= MCCommander::MaxGroups || message.PointIndex >= MCMultiPlayer::MaxLocalMovers ||
        (message.Members & ~LocalMask) != 0 || std::popcount(message.Members) > MCMoverGroup::MaxMovers ||
        (message.Members & (uint32_t{1} << message.PointIndex)) == 0)
    {
        Dropped("a player-mover group with invalid ownership, membership, or point index", fromID);
        return;
    }

    const auto& roster = Game().PlayerMoverRoster[static_cast<size_t>(message.CheckInId)];
    std::vector<std::shared_ptr<MCMover>> movers;
    for (int32_t index = 0; index < MCMultiPlayer::MaxLocalMovers; ++index)
    {
        if ((message.Members & (uint32_t{1} << index)) == 0)
        {
            continue;
        }
        const std::shared_ptr<MCMover> mover = LockObject(roster[static_cast<size_t>(index)]);
        if (mover == nullptr || mover->NetOwnerID != fromID)
        {
            Dropped("a player-mover group containing an absent or foreign-owned mover", fromID);
            return;
        }
        movers.push_back(mover);
    }

    const std::shared_ptr<MCMover> pointMover = LockObject(roster[message.PointIndex]);
    const auto point = std::ranges::find(movers, pointMover);
    if (pointMover == nullptr || point == movers.end())
    {
        Dropped("a player-mover group with no valid point mover", fromID);
        return;
    }
    commander->SetGroup(message.GroupId, movers, static_cast<int32_t>(point - movers.begin()));
}

void HandleAppPlayerArtillery(uint32_t fromID, std::span<const uint8_t> msg)
{
    const auto message = ReadLinkupMessage<MCMPPlayerArtilleryMessage>(msg);
    MCMultiPlayer& game = Game();

    if (!InMultiplayerMission() || !game.IsServer)
    {
        return;
    }

    if (!game.CanAcceptPlayerArtilleryRequest())
    {
        Dropped("a guest tactical-support request in campaign co-op", fromID);
        return;
    }

    MCArtilleryChunk chunk;
    chunk.CommanderId = -1;
    chunk.StrikeType = -1;
    chunk.CellRow = -1;
    chunk.CellCol = -1;
    chunk.Seconds = -1;
    chunk.Data = message.ArtilleryData;
    chunk.Unpack();
    MCVector3D location;
    location.X = message.TargetX;
    location.Y = message.TargetY;

    // The strike is the sender's own, on the map (its type is three bits, all of them kinds of strike).
    if (!IsSendersOwn(fromID, chunk.CommanderId) || CommanderById(chunk.CommanderId) == nullptr || !OnMap(location))
    {
        Dropped("an artillery call for another player or off the map", fromID);
        return;
    }

    location.Z = MCTerrain::GetTerrainElevation(location);
    CallArtillery(chunk.CommanderId, chunk.StrikeType, location, chunk.Seconds, 0);
}

void HandleAppMoverUpdate(uint32_t, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();
    const auto sequence = Get<uint16_t>(msg, 2);

    if (!InMultiplayerMission() || sequence < game.MoverUpdateSequence)
    {
        return;
    }

    if (!game.IsServer)
    {
        const size_t statusOffset = 4 + static_cast<size_t>(game.NumMovers) * 4;
        const size_t orderOffset = statusOffset + static_cast<size_t>(game.NumMovers) * 4;

        // A roster slot whose mover is gone is skipped (the original went on through the null).
        for (int32_t i = 0; i < game.NumMovers; i++)
        {
            const std::shared_ptr<MCMover> mover = game.RosterMover(i);
            Assert(mover != nullptr, 0, " handleAppMoveUpdate: No Mover ");

            if (mover != nullptr)
            {
                mover->HandleMoveChunk(Get<uint32_t>(msg, 4 + static_cast<size_t>(i) * 4));
            }
        }

        for (int32_t i = 0; i < game.NumMovers; i++)
        {
            if (const std::shared_ptr<MCMover> mover = game.RosterMover(i))
            {
                mover->HandleStatusChunk(sequence - game.MoverUpdateSequence,
                                         Get<uint32_t>(msg, statusOffset + static_cast<size_t>(i) * 4));
            }
        }

        for (int32_t i = 0; i < game.NumMovers; i++)
        {
            if (const std::shared_ptr<MCMover> mover = game.RosterMover(i);
                mover != nullptr && mover->GetPilot() != nullptr)
            {
                mover->GetPilot()->UpdateClientOrderQueue(ByteAt(msg, orderOffset + static_cast<size_t>(i)));
            }
        }
    }

    game.MoverUpdateSequence = static_cast<uint16_t>(sequence + 1);
}

void HandleAppCampaignMoverUpdate(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();
    constexpr size_t headerSize = sizeof(MCFIGuaranteedMessageHeader) + 4;
    if (!game.CooperativeCampaign || !InMultiplayerMission() || game.IsServer ||
        (fromID != game.HostID && fromID != game.ServerID) || msg.size() < headerSize)
    {
        Dropped("a campaign mover update outside a compatible client mission", fromID);
        return;
    }
    const uint16_t sequence = Get<uint16_t>(msg, 8);
    const uint32_t first = ByteAt(msg, 10);
    const uint32_t count = ByteAt(msg, 11);
    if (count == 0 || first + count > static_cast<uint32_t>(game.NumMovers) ||
        msg.size() != headerSize + static_cast<size_t>(count) * MCMPCampaignMoverUpdateEntrySize ||
        (sequence < game.MoverUpdateSequence && static_cast<uint16_t>(sequence + 1) != game.MoverUpdateSequence))
    {
        Dropped("a stale, truncated, or out-of-range campaign mover update", fromID);
        return;
    }
    const size_t moveOffset = headerSize;
    const size_t statusOffset = moveOffset + static_cast<size_t>(count) * 4;
    const size_t orderOffset = statusOffset + static_cast<size_t>(count) * 4;
    const size_t facingOffset = orderOffset + count;
    const size_t turretOffset = facingOffset + count;
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto mover = game.RosterMover(static_cast<int32_t>(first + i));
        const uint32_t status = Get<uint32_t>(msg, statusOffset + static_cast<size_t>(i) * 4);

        // One entry the host marked skipped, or a slot not filled on this machine, is passed over; the rest of the
        // packet still applies (it used to be dropped whole: code review).
        if (MCIsSkippedCampaignMoverStatus(status) || mover == nullptr || mover->GetPilot() == nullptr)
        {
            static MCOncePerMission<int32_t> loggedSkips;
            if (loggedSkips.First(static_cast<int32_t>(first + i)))
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP: skipped campaign mover update entry index={} hostMarked={} populated={}", first + i,
                    MCIsSkippedCampaignMoverStatus(status), mover != nullptr && mover->GetPilot() != nullptr));
            }
            continue;
        }

        mover->HandleMoveChunk(Get<uint32_t>(msg, moveOffset + static_cast<size_t>(i) * 4));
        mover->HandleStatusChunk(sequence - game.MoverUpdateSequence, status);
        mover->GetPilot()->UpdateClientOrderQueue(ByteAt(msg, orderOffset + static_cast<size_t>(i)));
        mover->HostBodyAngle = MCDecodeNetAngle(ByteAt(msg, facingOffset + static_cast<size_t>(i)));
        mover->HostTurretAngle = MCDecodeNetAngle(ByteAt(msg, turretOffset + static_cast<size_t>(i)));
        mover->HasHostFacing = true;
    }
    if (sequence >= game.MoverUpdateSequence)
    {
        game.MoverUpdateSequence = static_cast<uint16_t>(sequence + 1);
    }
}

void HandleAppTurretUpdate(uint32_t, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();
    const auto sequence = Get<uint16_t>(msg, 2);

    if (!InMultiplayerMission() || sequence < game.TurretUpdateSequence)
    {
        return;
    }

    if (!game.IsServer)
    {
        for (int32_t i = 0; i < game.NumTurrets; i++)
        {
            const std::shared_ptr<MCTurret> turret = game.RosterTurret(i);
            Assert(turret != nullptr, 0, " handleAppTurretUpdate: No Turret ");
            const auto targetIndex = static_cast<int8_t>(ByteAt(msg, 4 + static_cast<size_t>(i)));

            if (turret == nullptr)
            {
                continue;
            }

            // Original behaviour (OB-106): -1 is no target, 0-127 a mover of the roster. The original's third case (a
            // part id from 0x80248 down) can't be reached with a signed byte, so building targets are misread. An index
            // past the roster (the original read past it) is no target.
            turret->Target = game.RosterMover(targetIndex);
        }
    }

    game.TurretUpdateSequence = static_cast<uint16_t>(sequence + 1);
}

void HandleAppMoverWeaponFireUpdate(uint32_t, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    if (!InMultiplayerMission() || game.IsServer)
    {
        return;
    }

    const auto firstMover = static_cast<int8_t>(ByteAt(msg, 8));
    const auto numMovers = static_cast<int8_t>(ByteAt(msg, 9));
    size_t chunkIndex = 0;

    for (int32_t i = 0; i < numMovers; i++)
    {
        const uint8_t numChunks = ByteAt(msg, 10 + static_cast<size_t>(i));

        // A mover past the roster, or gone, gets nothing (the original wrote through the slot).
        if (const std::shared_ptr<MCMover> mover = game.RosterMover(firstMover + i))
        {
            mover->AddWeaponFireChunks(1, Words(msg, 0x22 + chunkIndex * 4, numChunks));
        }

        chunkIndex += numChunks;
    }
}

void HandleAppCampaignMoverWeaponFireUpdate(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();
    if (!game.CooperativeCampaign || !InMultiplayerMission() || game.IsServer ||
        (fromID != game.HostID && fromID != game.ServerID) || msg.size() < 10)
    {
        Dropped("a campaign mover weapon-fire update outside a compatible client mission", fromID);
        return;
    }
    const size_t moverCount = ByteAt(msg, 8);
    const size_t chunkOffset = 10 + moverCount;
    if (moverCount != static_cast<size_t>(game.NumMovers) || chunkOffset > msg.size())
    {
        Dropped("a campaign weapon-fire update with a mismatched mover roster", fromID);
        return;
    }
    size_t chunkCount = 0;
    for (size_t i = 0; i < moverCount; ++i)
    {
        chunkCount += ByteAt(msg, 9 + i);
    }
    if (msg.size() != chunkOffset + chunkCount * sizeof(uint64_t))
    {
        Dropped("a truncated or oversized campaign mover weapon-fire update", fromID);
        return;
    }
    for (size_t i = 0; i < moverCount; ++i)
    {
        const auto mover = game.RosterMover(static_cast<int32_t>(i));
        if (mover == nullptr)
        {
            Dropped("a campaign weapon-fire update for an unpopulated roster slot", fromID);
            return;
        }
    }
    size_t chunkIndex = 0;
    for (size_t i = 0; i < moverCount; ++i)
    {
        const size_t numChunks = ByteAt(msg, 9 + i);
        std::vector<uint64_t> chunks(numChunks);
        for (size_t j = 0; j < numChunks; ++j)
        {
            chunks[j] = Get<uint64_t>(msg, chunkOffset + (chunkIndex + j) * sizeof(uint64_t));
        }
        if (!chunks.empty())
        {
            game.RosterMover(static_cast<int32_t>(i))->AddCampaignWeaponFireChunks(1, chunks);
        }
        chunkIndex += numChunks;
    }
}

void HandleAppTurretWeaponFireUpdate(uint32_t, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    if (!InMultiplayerMission() || game.IsServer)
    {
        return;
    }

    const auto numTurrets = static_cast<int8_t>(ByteAt(msg, 8));
    size_t chunkIndex = 0;

    for (int32_t i = 0; i < numTurrets; i++)
    {
        // Each turret's byte: its roster index (bits 2-7) and its number of chunks (bits 0-1).
        const uint8_t entry = ByteAt(msg, 9 + static_cast<size_t>(i));
        const size_t numChunks = entry & 3;

        // A turret past the roster, or gone, gets nothing (the original wrote through the slot).
        if (const std::shared_ptr<MCTurret> turret = game.RosterTurret(entry >> 2))
        {
            turret->AddWeaponFireChunks(1, Words(msg, 9 + static_cast<size_t>(numTurrets) + chunkIndex * 4, numChunks));
        }

        chunkIndex += numChunks;
    }
}

void HandleAppCampaignTurretWeaponFireUpdate(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();
    if (!game.CooperativeCampaign || !InMultiplayerMission() || game.IsServer ||
        (fromID != game.HostID && fromID != game.ServerID) || msg.size() < 9)
    {
        Dropped("a campaign turret weapon-fire update outside a compatible client mission", fromID);
        return;
    }
    const size_t count = ByteAt(msg, 8);
    const size_t chunkOffset = 9 + count * 2;
    if (count == 0 || count > 50 || chunkOffset > msg.size())
    {
        Dropped("a campaign turret weapon-fire update with an invalid turret count", fromID);
        return;
    }
    size_t totalChunks = 0;
    for (size_t i = 0; i < count; ++i)
    {
        const size_t entryOffset = 9 + i * 2;
        const uint8_t turretIndex = ByteAt(msg, entryOffset);
        const uint8_t chunkCount = ByteAt(msg, entryOffset + 1);
        if (turretIndex >= game.NumTurrets || game.RosterTurret(turretIndex) == nullptr)
        {
            Dropped("a campaign turret weapon-fire update for an invalid turret index", fromID);
            return;
        }
        totalChunks += chunkCount;
    }
    if (msg.size() != chunkOffset + totalChunks * sizeof(uint64_t))
    {
        Dropped("a truncated or oversized campaign turret weapon-fire update", fromID);
        return;
    }
    size_t chunkIndex = 0;
    for (size_t i = 0; i < count; ++i)
    {
        const size_t entryOffset = 9 + i * 2;
        const uint8_t turretIndex = ByteAt(msg, entryOffset);
        const size_t chunkCount = ByteAt(msg, entryOffset + 1);
        std::vector<uint64_t> chunks(chunkCount);
        for (size_t j = 0; j < chunkCount; ++j)
        {
            chunks[j] = Get<uint64_t>(msg, chunkOffset + (chunkIndex + j) * sizeof(uint64_t));
        }
        if (!chunks.empty())
        {
            game.RosterTurret(turretIndex)->AddCampaignWeaponFireChunks(1, chunks);
        }
        chunkIndex += chunkCount;
    }
}

void HandleAppMoverCriticalHitUpdate(uint32_t, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    if (!InMultiplayerMission() || game.IsServer)
    {
        return;
    }

    const auto firstMover = static_cast<int8_t>(ByteAt(msg, 8));
    const auto numMovers = static_cast<int8_t>(ByteAt(msg, 9));
    size_t chunkIndex = 0;

    for (int32_t i = 0; i < numMovers; i++)
    {
        // A mover past the roster, or gone, gets nothing (the original wrote through the slot); its bytes are still
        // stepped over.
        const std::shared_ptr<MCMover> mover = game.RosterMover(firstMover + i);
        const uint32_t numCriticalHits = ByteAt(msg, 10 + static_cast<size_t>(i));
        Assert(numCriticalHits < 0x81, numCriticalHits, " handleAppMoverCritHits: bad numCH ");

        if (numCriticalHits != 0)
        {
            if (mover != nullptr)
            {
                mover->AddCriticalHitChunks(1, BytesAt(msg, 0x3a + chunkIndex, numCriticalHits));
            }

            chunkIndex += numCriticalHits;
        }

        const uint32_t numRadio = ByteAt(msg, 0x22 + static_cast<size_t>(i));
        Assert(numRadio < 8, numRadio, " handleAppMoverCritHits: bad numRDO ");

        if (numRadio != 0)
        {
            if (mover != nullptr)
            {
                mover->AddRadioChunks(1, BytesAt(msg, 0x3a + chunkIndex, numRadio));
            }

            chunkIndex += numRadio;
        }
    }
}

void HandleAppCampaignMoverCriticalHitUpdate(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();
    if (!game.CooperativeCampaign || !InMultiplayerMission() || game.IsServer ||
        (fromID != game.HostID && fromID != game.ServerID) || msg.size() < 9 || (msg.size() - 9) % 3 != 0 ||
        msg.size() > 0x1ff || ByteAt(msg, 8) != (msg.size() - 9) / 3)
    {
        Dropped("a malformed campaign critical-hit/radio update or update from a non-host", fromID);
        return;
    }
    const size_t count = ByteAt(msg, 8);
    for (size_t i = 0; i < count; ++i)
    {
        const size_t offset = 9 + i * 3;
        const uint8_t moverIndex = ByteAt(msg, offset);
        const uint8_t kind = ByteAt(msg, offset + 1);
        const uint8_t value = ByteAt(msg, offset + 2);
        const auto mover = game.RosterMover(moverIndex);
        // A radio entry's value is the message id (below RadioMessageTypeCount, the sender's own limit). The check
        // used to be "value < 8", the limit of a radio *count* in the original's message; every packet holding an
        // enemy's radio message (ids from 8 up) was dropped whole, critical hits included.
        if (mover == nullptr || kind > 1 || (kind == 0 && value >= 0x81) ||
            (kind == 1 && value >= RadioMessageTypeCount))
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP critical-drop mover={} kind={} value={} (invalid roster index or value; the whole update is "
                "dropped)",
                moverIndex, kind, value));
            Dropped("a campaign critical-hit/radio event with an invalid roster index or value", fromID);
            return;
        }
    }
    for (size_t i = 0; i < count; ++i)
    {
        const size_t offset = 9 + i * 3;
        const uint8_t moverIndex = ByteAt(msg, offset);
        const uint8_t kind = ByteAt(msg, offset + 1);
        const uint8_t value = ByteAt(msg, offset + 2);
        const auto mover = game.RosterMover(moverIndex);
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP critical-receive mover={} part={} kind={} location={} space={} weaponsBefore={:.0f}/{:.0f}",
            moverIndex, mover->PartId, kind == 0 ? "critical" : "radio", value >> 4, value & 0xf,
            mover->WeaponEffectiveness, mover->MaxWeaponEffectiveness));
        if (kind == 0)
        {
            mover->AddCriticalHitChunks(1, std::span(&value, 1));
        }
        else
        {
            mover->AddRadioChunks(1, std::span(&value, 1));
        }
    }
}

void HandleAppWeaponHitUpdate(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    if (!InMultiplayerMission() || game.IsServer)
    {
        return;
    }

    const uint8_t numChunks = ByteAt(msg, 8);

    for (size_t i = 0; i < numChunks; i++)
    {
        MCWeaponHitChunk chunk = EmptyWeaponHitChunk();
        chunk.Data = Get<uint32_t>(msg, 9 + i * 4);
        chunk.Unpack();

        // The target is a mover of the roster (type 0) or the object a part id names (1 and 2); one that isn't there,
        // or isn't the kind the chunk needs, or an armor location the target doesn't have, is skipped. The original
        // read past the roster, cast whatever it found, and was fatal on type 3.
        std::shared_ptr<MCGameObject> target;

        if (chunk.TargetType == 0)
        {
            target = game.RosterMover(chunk.TargetId);
        }
        else if (chunk.TargetType == 1 || chunk.TargetType == 2)
        {
            target = std::dynamic_pointer_cast<MCGameObject>(ObjectList()->FindObjectFromPart(chunk.TargetId));
        }

        const auto mover = std::dynamic_pointer_cast<MCMover>(target);

        if (target == nullptr || (chunk.Refit != 0 && mover == nullptr) ||
            (chunk.Refit == 0 && mover != nullptr && !mover->IsHitLocation(chunk.HitLocation)))
        {
            Dropped("a weapon hit on no target", fromID);
            continue;
        }

        if (chunk.Refit == 0)
        {
            const auto hitMover = chunk.TargetType == 0 ? std::dynamic_pointer_cast<MCMover>(target) : nullptr;
            const auto pilotBefore = hitMover != nullptr ? hitMover->GetPilot() : nullptr;
            const int32_t statusBefore = hitMover != nullptr ? hitMover->Status : -1;
            if (game.CooperativeCampaign && hitMover != nullptr)
            {
                const auto objectType = target->GetObjectType();
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP mover-hit-receive from={} index={} part={} class={} objectType={} name={} pilot={} "
                    "statusBefore={} disabledBefore={} destroyedBefore={} packed={:#010x} damage={:.2f} cause={} "
                    "location={} weapons={:.0f}/{:.0f} wounds={:.2f} effectiveness={:.3f} at=({:.0f},{:.0f}) "
                    "contact={} revealed={}",
                    fromID, hitMover->NetRosterIndex, hitMover->PartId, static_cast<int32_t>(target->ObjectClass),
                    objectType != nullptr ? objectType->ObjTypeNum : -1, hitMover->DebugStatus,
                    pilotBefore != nullptr ? pilotBefore->Name : std::string("<none>"), statusBefore,
                    static_cast<bool>(hitMover->IsDisabled()), static_cast<bool>(hitMover->IsDestroyed()), chunk.Data,
                    chunk.Damage, chunk.Cause, chunk.HitLocation, hitMover->WeaponEffectiveness,
                    hitMover->MaxWeaponEffectiveness, pilotBefore != nullptr ? pilotBefore->Wounds : -1.0f,
                    pilotBefore != nullptr ? hitMover->GetTotalEffectiveness() : -1.0f,
                    // Where this machine has the unit as the host's hit arrives (the host's line has its own "at"),
                    // and whether this machine shows it: contact 1 is in sight, 2 a sensor blip, 0 nothing; revealed
                    // is whether its ground has been seen. The host fought two Centurions the guest's screen did not
                    // show (session of 2026-11-16, MIS0305) and the log could not say where the guest had them.
                    hitMover->GetPosition().X, hitMover->GetPosition().Y,
                    HomeTeam() != nullptr ? hitMover->GetContactType(HomeTeam()->Id) : -1,
                    hitMover->IsRevealed()));
            }
            if (game.CooperativeCampaign &&
                (chunk.TargetType != 0 || std::dynamic_pointer_cast<MCTerrainObject>(target) != nullptr))
            {
                const auto objectType = target->GetObjectType();
                const auto terrainObject = std::dynamic_pointer_cast<MCTerrainObject>(target);
                const auto miscTerrainObject = std::dynamic_pointer_cast<MCMiscTerrainObject>(target);
                const MCFireLink* fireLink = nullptr;
                int32_t fireOwnerClass = 0;
                if (terrainObject != nullptr)
                {
                    fireLink = &terrainObject->FireObject;
                    fireOwnerClass = static_cast<int32_t>(MCObjectClass::TerrainObject);
                }
                else if (miscTerrainObject != nullptr)
                {
                    fireLink = &miscTerrainObject->FireObject;
                    fireOwnerClass = static_cast<int32_t>(MCObjectClass::MiscTerrainObject);
                }
                const auto fireReference = fireLink != nullptr ? fireLink->RawReferenceForDiagnostics()
                                                               : std::array<std::uintptr_t, 2>{};
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP hit-receive from={} data={:#010x} targetType={} targetId={} resolvedAddress={:#x} "
                    "resolvedPart={} resolvedClass={} objectType={} damage={:.2f} fireOwnerClass={} fireLink={:#x} "
                    "firePtr={:#x} fireRep={:#x}",
                    fromID, chunk.Data, chunk.TargetType, chunk.TargetId, reinterpret_cast<std::uintptr_t>(target.get()),
                    target->PartId, static_cast<int32_t>(target->ObjectClass),
                    objectType != nullptr ? objectType->ObjTypeNum : -1, chunk.Damage, fireOwnerClass,
                    reinterpret_cast<std::uintptr_t>(fireLink), fireReference[0], fireReference[1]));
            }

            MCWeaponShotInfo shotInfo;
            shotInfo.Attacker.reset();
            shotInfo.MasterId = chunk.Cause;
            shotInfo.Damage = chunk.Damage;
            shotInfo.HitLocation = chunk.HitLocation;
            shotInfo.EntryAngle = HitEntryAngles[chunk.EntryAngle];
            target->HandleWeaponHit(shotInfo, 0);
            if (game.CooperativeCampaign && hitMover != nullptr)
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP mover-hit-applied from={} index={} part={} name={} statusBefore={} statusAfter={} "
                    "disabledAfter={} destroyedAfter={}",
                    fromID, hitMover->NetRosterIndex, hitMover->PartId, hitMover->DebugStatus, statusBefore,
                    hitMover->Status, static_cast<bool>(hitMover->IsDisabled()),
                    static_cast<bool>(hitMover->IsDestroyed())));
            }
            continue;
        }

        // A truck's round of repairs, or its finish. (The ammunition-only flag was once read from the damage, which is
        // never negative, so an ammo truck's rounds repaired armor on a guest instead of restocking ammunition.)
        ApplyRefitChunk(*mover, chunk.Cause, chunk.Damage);
    }
}

namespace
{
    /// <summary>A mine chunk: the tile's mine layout (the Clan's or the Inner Sphere's), and an explosion when set off.</summary>
    void ApplyMine(const MCWorldStateChunk& chunk)
    {
        const int32_t tileR = chunk.TileRow / 3;
        const int32_t tileC = chunk.TileCol / 3;
        const int32_t layout = std::min(chunk.Param2, 3);

        // A mine off the map (from the server's message) is ignored; the original wrote past it.
        if (!GameMap().OnMap(tileR, tileC))
        {
            return;
        }

        MCMapTile& tile = GameMap().TileAt(tileR, tileC);

        if (chunk.Param1 == 1)
        {
            tile.Overlay = (tile.Overlay & 0xffff9fff) | (layout << 13);
        }
        else
        {
            tile.Overlay = (tile.Overlay & 0xffffe7ff) | (layout << 11);
        }

        if (chunk.Param2 <= 3)
        {
            return;
        }

        MCVector3D position = MapCellToWorldPos(chunk.TileRow, chunk.TileCol);
        position.Z = MCTerrain::GetTerrainElevation(position);

        if (chunk.Param2 == 4)
        {
            CreateExplosion(MineExplosion, position, 0.0f, 0.0f);
        }
        else if (chunk.Param2 == 5)
        {
            CreateExplosion(MineExplosion, position, MineSplashDamage, MineSplashRange * WorldUnitsPerMeter);
        }
    }

    /// <summary>A terrain fire chunk: the object it names is set on fire.</summary>
    void ApplyTerrainFire(uint32_t fromID, const MCWorldStateChunk& chunk)
    {
        auto object = std::static_pointer_cast<MCGameObject>(ObjectList()->FindObjectFromPart(chunk.ObjectWid));

        if (object == nullptr || object->GetObjectType() == nullptr)
        {
            return;
        }

        const auto seconds = static_cast<float>(chunk.Param1);
        if (Game().CooperativeCampaign)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP terrain-fire-receive from={} data={:#010x} part={} resolvedAddress={:#x} class={} "
                "objectType={} seconds={}",
                fromID, chunk.Data, object->PartId, reinterpret_cast<std::uintptr_t>(object.get()),
                static_cast<int32_t>(object->ObjectClass), object->GetObjectType()->ObjTypeNum, chunk.Param1));
        }

        switch (object->ObjectClass)
        {
            case MCObjectClass::Building:
            {
                static_cast<MCBuilding&>(*object).LightOnFire(seconds);
                break;
            }

            case MCObjectClass::Tree:
            {
                static_cast<MCTree&>(*object).LightOnFire(seconds);
                break;
            }

            case MCObjectClass::MiscTerrainObject:
            {
                // MiscTerrainObject is MCMiscTerrainObject, which derives directly from MCGameObject. Casting it to
                // MCTerrainObject uses the wrong object layout and corrupts the FireObject weak_ptr read.
                static_cast<MCMiscTerrainObject&>(*object).LightOnFire(seconds);
                break;
            }

            case MCObjectClass::TreeBuilding:
            {
                static_cast<MCTreeBuilding&>(*object).LightOnFire(seconds);
                break;
            }

            default:
            {
                // The part id came from the server's message; an object that can't burn is left alone (the original was
                // fatal).
                break;
            }
        }

        if (Game().CooperativeCampaign)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP terrain-fire-applied from={} part={} class={} seconds={}", fromID, object->PartId,
                static_cast<int32_t>(object->ObjectClass), chunk.Param1));
        }
    }
}

void HandleAppWorldStateUpdate(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    if (!InMultiplayerMission() || game.IsServer)
    {
        return;
    }

    constexpr size_t chunkOffset = 10;
    constexpr size_t maxMessageSize = 0x1ff;
    if (msg.size() < chunkOffset || msg.size() > maxMessageSize ||
        msg.size() != chunkOffset + static_cast<size_t>(ByteAt(msg, 8)) * sizeof(uint32_t))
    {
        Dropped("a malformed or oversized world-state update", fromID);
        return;
    }

    const uint8_t numChunks = ByteAt(msg, 8);

    for (size_t i = 0; i < numChunks; i++)
    {
        MCWorldStateChunk chunk;
        chunk.Data = Get<uint32_t>(msg, 10 + i * 4);

        // A type the game doesn't have is dropped (the original was fatal).
        if (!chunk.Unpack())
        {
            Dropped("a world event of no known type", fromID);
            continue;
        }

        switch (chunk.Type)
        {
            case MCWorldStateChunk::Mine:
            {
                ApplyMine(chunk);
                break;
            }

            case MCWorldStateChunk::TerrainFire:
            {
                ApplyTerrainFire(fromID, chunk);
                break;
            }

            case MCWorldStateChunk::MissionScriptMessage:
            {
                Scenario()->HandleMultiplayMessage(chunk.Param1, chunk.Param2);
                break;
            }

            case MCWorldStateChunk::PilotKillStat:
            {
                // A mover past the roster, or a kill kind past the pilot's seven counts, is dropped (the original read
                // past the roster and counted past the table).
                const std::shared_ptr<MCMover> mover = game.RosterMover(chunk.Param1);
                const std::shared_ptr<MCMechWarrior> pilot = mover != nullptr ? mover->GetPilot() : nullptr;

                if (pilot != nullptr && chunk.Param2 >= 0 &&
                    chunk.Param2 < static_cast<int32_t>(std::size(pilot->NumKilled)))
                {
                    pilot->NumKilled[chunk.Param2][1]++;

                    if (pilot->OnHomeTeam() != 0)
                    {
                        pilot->RadioMessage(KillRadioMessages[static_cast<size_t>(chunk.Param2)], 0);
                    }
                }

                break;
            }

            default:
            {
                // A strike off the map, or by a commander not in the game, is dropped.
                if (!CellOnMap(chunk.TileRow, chunk.TileCol) ||
                    CommanderById(chunk.Type - MCWorldStateChunk::Artillery) == nullptr)
                {
                    Dropped("an artillery strike off the map", fromID);
                    break;
                }

                MCVector3D location = MapCellToWorldPos(chunk.TileRow, chunk.TileCol);
                location.Z = MCTerrain::GetTerrainElevation(location);
                ApplyReplicatedArtillery(chunk.Type - MCWorldStateChunk::Artillery, chunk.Param1, location,
                                         chunk.Param2);
                break;
            }
        }
    }
}

void HandleAppPlayerUpdate(uint32_t, std::span<const uint8_t>)
{
    Assert(Game().IsServer, 0, " Sending player update to non-server ");
}

void HandleAppFileInquiry(uint32_t fromID, std::span<const uint8_t> msg)
{
    // The inquiry's name starts at +0x8 (SendFileInquiry writes it there), not at a file-name message's +0xc.
    const std::string fileName(MessageText(msg, sizeof(MCFIGuaranteedMessageHeader)));
    MCMultiPlayer& game = Game();
    // Port diagnostic: the host's question that starts a configured (co-op) match, as it reaches this machine.
    LogCooperativeCampaignDiagnostic(std::format("MCMP_START;event=inquiry-received;role=guest;from={};file={}", fromID,
                                                  fileName.find(';') == std::string::npos ? fileName : "<name>"));

    // A campaign save is what a co-op start asks about: the session screen's notice goes from "waiting" to "starting".
    if (IsGameFileName(fileName, false, ".sav"))
    {
        MPGuestSawCampaignInquiry();
    }
    constexpr size_t nameOffset = sizeof(MCMPFileNameMessage);
    auto report = game.StartGuaranteedMessage<MCMPFileNameMessage>(MCMPMessageType::FileReport);

    // Issue #25: only a mission file in the game's folders is looked at; anything else is reported missing (the
    // original opened any path and sent back its first four bytes).
    const bool missionFile = IsGameFileName(fileName, false, ".mpk") || IsGameFileName(fileName, false, ".sav");

    if (!missionFile)
    {
        Dropped("an inquiry about a file outside the game", fromID);
    }

    report.Value = missionFile ? static_cast<int32_t>(MPGameFileFingerprint(fileName)) : 0;
    game.PutMessage(report);
    const size_t length = std::min(fileName.size(), MCMultiPlayer::MsgBufferSize - nameOffset - 1);
    std::memcpy(game.MsgBuffer.data() + nameOffset, fileName.data(), length);
    game.MsgBuffer[nameOffset + length] = 0;
    game.SessionManager->SendMessageToPlayerGuaranteed(
        fromID, game.Outgoing(static_cast<uint32_t>(length + nameOffset + 1)), true);
}

void HandleAppFileReport(uint32_t fromID, std::span<const uint8_t> msg)
{
    const int32_t reportValue = ReadLinkupMessage<MCMPLongMessage>(msg).Value;
    const uint32_t fingerprint = static_cast<uint32_t>(reportValue);

    // Port: a configured match asked (it has no session screen to count the answers).
    if (MPConfiguredMatchFileReport(fromID, fingerprint))
    {
        return;
    }

    if (GlobalLog() != nullptr && GlobalLog()->SessionScreen != nullptr)
    {
        GlobalLog()->SessionScreen->FileReport(fromID, fingerprint != 0);
    }
}

void HandleAppLoadMission(uint32_t fromID, std::span<const uint8_t> msg)
{
    const std::string_view fileName = MessageText(msg, sizeof(MCMPFileNameMessage));

    // Issue #25: only a mission file in the game's folders is opened (the original opened any path the host sent).
    if (!IsGameFileName(fileName, false, ".mpk"))
    {
        Dropped("a mission outside the game's folders", fromID);
        return;
    }

    if (GlobalLog() != nullptr && GlobalLog()->SessionScreen != nullptr)
    {
        GlobalLog()->SessionScreen->LoadMission(fileName);
    }
}

void HandleAppStart(uint32_t fromID, std::span<const uint8_t> msg)
{
    const std::string_view missionName = MessageText(msg, sizeof(MCMPFileNameMessage));

    // Issue #25: the host sends the mission's bare name (LoadCampaign adds the folder and extension); anything else is
    // dropped, as is a start with no session screen to leave.
    if (!IsGameFileName(missionName, true) || GlobalLog() == nullptr || GlobalLog()->SessionScreen == nullptr)
    {
        Dropped("a start of a mission outside the game's folders", fromID);
        return;
    }

    GuiSystem().RemoveTimer(*GlobalLog()->SessionScreen, 0);
    Game().SessionManager->SendLatencyInfo();
    SoundSystem()->PlayBettySample(0x19);
    GlobalLog()->SessionScreen->PublishMatchState();
    GlobalLog()->InitializeMultiplayer();
    GlobalLog()->LoadCampaign(missionName, ".MPK", false, false);
    GlobalLog()->SetUpBriefingScreen(false);
}

void LostConnectionDialogExit()
{
    if (!LaunchedFromLobby)
    {
        MCGameContext::Current().SetMultiPlayer(nullptr);
    }
    else
    {
        KillTheGame(1);
    }
}

void HandleLocalPlayerRemoved()
{
    MCMultiPlayer& game = Game();
    LastConnectionType = game.SessionManager->CurrentConnection;

    // Port fix: neither flag says "in a mission" on a co-op results screen (the start-scenario message cleared the
    // first, MCMissionResultsScreen::Activate the second), yet the logistics screens do not exist there: they are
    // freed when the scenario starts and made again when it ends. A guest that lost its host on the results screen
    // took the logistics branch below and went through the null GlobalLog(). That branch now needs the screens.
    if (!game.PrepareScenarioReceived && !game.InMission && GlobalLog() != nullptr)
    {
        game.InLogistics = false;
        GlobalLog()->DestroyMultiplayer();

        if (GlobalLog()->CurrentScreen() != GlobalLog()->MainScreen)
        {
            WhackTimer = true;
        }

        GlobalLog()->CurrentScreen()->ShowGuiWindow(false);
        GlobalLog()->SetCurrentScreen(GlobalLog()->MainScreen);
        GlobalLog()->LogisticsState = 1;
        GlobalLog()->ShowLogScreen(true, true);
        game.LeaveSession();
    }
    else
    {
        game.InMission = false;
        game.LeaveSession();
        const std::shared_ptr<MCMission> mission = Mission();

        if (mission->State == MCMissionState::Results && mission->ResultsScreen != nullptr)
        {
            // The results screen is up: closing it ends the scenario (as its move-on button does) and takes it off the
            // screen. With the session left, EndScenario goes back to the main screen, as it does for a guest that
            // lost its host in the middle of the mission.
            LogCooperativeCampaignDiagnostic(
                "MCMP: the session was lost on the mission results screen; closing it and ending the scenario");
            mission->CloseResultsScreen();
        }
        else if (Scenario() != nullptr)
        {
            mission->EndScenario();
        }
    }

    // The dialog belongs to the logistics screens, which EndScenario has made again unless the campaign is over (the
    // last mission was won: the victory movie follows and there is nothing to show the message on).
    if (GlobalLog() == nullptr)
    {
        LogCooperativeCampaignDiagnostic("MCMP: the session was lost with no logistics screens to say so on");
        return;
    }

    ShowOkDialog(*GlobalLog()->MessageDialog, LoadGameString(0x369, 0xfe), LostConnectionDialogExit);
}

void MultiPlayerSystemCallback(MCFidpMessage& msg)
{
    const std::span<const uint8_t> buffer = std::as_const(msg).Buffer();

    switch (ReadLinkupMessage<DPMSG_GENERIC>(buffer).dwType)
    {
        case DPSYS_CREATEPLAYERORGROUP:
        {
            const auto create = ReadLinkupMessage<DPMSG_CREATEPLAYERORGROUP>(buffer);

            if (create.dwPlayerType == DPPLAYERTYPE_PLAYER)
            {
                HandleSysCreatePlayer(create);
            }

            break;
        }

        case DPSYS_DESTROYPLAYERORGROUP:
        {
            const auto destroy = ReadLinkupMessage<DPMSG_DESTROYPLAYERORGROUP>(buffer);

            if (destroy.dwPlayerType == DPPLAYERTYPE_PLAYER)
            {
                Game().PlayerLeftGame(destroy.dpId);
                // After the game's own handling, so that the reason a configured match's start was given up is the
                // message left showing.
                MPConfiguredMatchPlayerLeft(destroy.dpId);
            }

            break;
        }

        case DPSYS_ADDPLAYERTOGROUP:
        {
            HandleSysAddPlayerToGroup(ReadLinkupMessage<DPMSG_ADDPLAYERTOGROUP>(buffer));
            break;
        }

        case DPSYS_SESSIONLOST:
        {
            // Port fix: the original, while a scenario was starting up, only counted this message and ended the game
            // at the eleventh. DirectPlay kept reporting a lost session; the port's transport reports it once (the
            // host's connection is gone for good), so the count stopped at one. A guest that had loaded the mission
            // and was waiting for the others, or was in its countdown, then sat on the start-up screen for ever with
            // no word that the host had gone. The loss is handled at once, whatever the scenario is doing.
            if (Scenario() != nullptr && Scenario()->StartingUp != 0)
            {
                BadSessionCounter++;
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP: the session was lost while the mission was starting up (turn {}, inMission={}); ending it",
                    Turn, Game().InMission));
            }

            HandleLocalPlayerRemoved();
            break;
        }

        default:
        {
            break;
        }
    }
}

namespace
{
    /// <summary>
    /// Whether <paramref name="fromID"/> may send a message of <paramref name="type"/>: what runs the game (the
    /// session's set-up, the scenario's start and end, every in-mission update, the session screen's choices) comes
    /// only from the server or the session's host; the players' own messages from anyone, checked by their handlers.
    /// </summary>
    /// <remarks>
    /// Issue #25: the original took every message from anyone, so any player could start, end or rewrite the game on
    /// the others' machines. The host relays every message and vouches for its sender.
    /// </remarks>
    bool MaySend(MCMPMessageType type, uint32_t fromID)
    {
        switch (type)
        {
            case MCMPMessageType::PlayerSetup:
            case MCMPMessageType::StartPlanning:
            case MCMPMessageType::StartScenario:
            case MCMPMessageType::CampaignStartScenario:
            case MCMPMessageType::EndScenario:
            case MCMPMessageType::MoverUpdate:
            case MCMPMessageType::CampaignMoverUpdate:
            case MCMPMessageType::TurretUpdate:
            case MCMPMessageType::MoverWeaponFireUpdate:
            case MCMPMessageType::CampaignMoverWeaponFireUpdate:
            case MCMPMessageType::TurretWeaponFireUpdate:
            case MCMPMessageType::CampaignTurretWeaponFireUpdate:
            case MCMPMessageType::MoverCriticalHitUpdate:
            case MCMPMessageType::CampaignMoverCriticalHitUpdate:
            case MCMPMessageType::WeaponHitUpdate:
            case MCMPMessageType::WorldStateUpdate:
            case MCMPMessageType::PrepareScenario:
            case MCMPMessageType::FileInquiry:
            case MCMPMessageType::LoadMission:
            case MCMPMessageType::Start:
            case MCMPMessageType::JoinTeam:
            case MCMPMessageType::SwitchScreen:
            case MCMPMessageType::RPUpdate:
            case MCMPMessageType::TechbaseChange:
            case MCMPMessageType::StartMatch:
            case MCMPMessageType::CampaignPurchaseCommit:
            case MCMPMessageType::CampaignPurchaseRejected:
            case MCMPMessageType::CampaignUnitProfileCommitChunk:
            case MCMPMessageType::CampaignMechSalvageChunk:
            case MCMPMessageType::CampaignPilotResults:
            case MCMPMessageType::CampaignObjectiveStatus:
            case MCMPMessageType::CampaignObjectiveResults:
            case MCMPMessageType::CampaignScriptCue:
            case MCMPMessageType::CampaignCrateCapture:
            case MCMPMessageType::CampaignMapReveal:
            case MCMPMessageType::CampaignVehiclePilotOutcome:
            case MCMPMessageType::CampaignMechPilotOutcome:
            case MCMPMessageType::CampaignMoverWithdrawn:
            case MCMPMessageType::ConfiguredMatchGaveUp:
            case MCMPMessageType::CampaignPause:
            case MCMPMessageType::CampaignDifficulty:
            case MCMPMessageType::CampaignUnitTransferCommit:
            case MCMPMessageType::CampaignAdvance:
            case MCMPMessageType::CampaignSaveChunk:
            case MCMPMessageType::CampaignDeploymentReadyChanged:
            case MCMPMessageType::CampaignMoverProtocolVersion:
            {
                const MCMultiPlayer& game = Game();
                return fromID == game.ServerID || fromID == game.HostID ||
                       (game.SessionManager != nullptr && game.SessionManager->SpeaksForSession(fromID));
            }

            default:
            {
                return true;
            }
        }
    }

    /// <summary>Reassembles one transport-sized campaign unit profile chunk and dispatches the complete profile.</summary>
    void HandleCampaignUnitProfileChunk(uint32_t fromID, std::span<const uint8_t> bytes, bool commit)
    {
        MCMultiPlayer& game = Game();
        if (!game.CooperativeCampaign || bytes.size() < sizeof(MCMPUnitProfileChunkMessage) ||
            (commit && (game.IsHost || fromID != game.HostID)) ||
            (!commit && (!game.IsHost || fromID == game.HostID)))
        {
            Dropped("a cooperative campaign unit profile chunk from an invalid peer", fromID);
            return;
        }

        const MCMPUnitProfileChunkMessage chunk = ReadLinkupMessage<MCMPUnitProfileChunkMessage>(bytes);
        const size_t payloadSize = bytes.size() - sizeof(chunk);
        if (chunk.TransferID == 0 || chunk.ProfileSize == 0 || chunk.SharedResourcePoints < 0 || chunk.IsMech > 1 ||
            chunk.Rejected > 1 || (!commit && chunk.Rejected != 0) || chunk.ChunkSize == 0 ||
            chunk.ChunkSize != payloadSize || chunk.Offset > chunk.ProfileSize ||
            chunk.ChunkSize > chunk.ProfileSize - chunk.Offset)
        {
            Dropped("a malformed cooperative campaign unit profile chunk", fromID);
            return;
        }

        const uint64_t key = (static_cast<uint64_t>(fromID) << 32) | chunk.TransferID;
        auto transferIt = game.CampaignUnitProfileTransfers.find(key);
        if (transferIt == game.CampaignUnitProfileTransfers.end())
        {
            constexpr size_t MaxPendingCampaignUnitProfileTransfers = 16;
            if (game.CampaignUnitProfileTransfers.size() >= MaxPendingCampaignUnitProfileTransfers)
            {
                Dropped("a cooperative campaign unit profile while the receive queue is full", fromID);
                return;
            }

            MCCampaignUnitProfileTransfer transfer;
            transfer.UnitIndex = chunk.UnitIndex;
            transfer.IsMech = chunk.IsMech;
            transfer.Rejected = chunk.Rejected;
            transfer.SharedResourcePoints = chunk.SharedResourcePoints;
            transfer.CampaignRevision = chunk.CampaignRevision;
            transfer.ProfileSize = chunk.ProfileSize;
            transfer.Profile.resize(chunk.ProfileSize);
            transfer.ReceivedBytes.resize(chunk.ProfileSize);
            transferIt = game.CampaignUnitProfileTransfers.emplace(key, std::move(transfer)).first;
        }

        MCCampaignUnitProfileTransfer& transfer = transferIt->second;
        if (transfer.UnitIndex != chunk.UnitIndex || transfer.IsMech != chunk.IsMech ||
            transfer.Rejected != chunk.Rejected || transfer.SharedResourcePoints != chunk.SharedResourcePoints ||
            transfer.CampaignRevision != chunk.CampaignRevision ||
            transfer.ProfileSize != chunk.ProfileSize)
        {
            game.CampaignUnitProfileTransfers.erase(transferIt);
            Dropped("inconsistent metadata in a cooperative campaign unit profile transfer", fromID);
            return;
        }

        const auto* payload = bytes.data() + sizeof(chunk);
        for (size_t index = 0; index < payloadSize; index++)
        {
            const size_t destination = static_cast<size_t>(chunk.Offset) + index;
            if (transfer.ReceivedBytes[destination] == 0)
            {
                transfer.Profile[destination] = payload[index];
                transfer.ReceivedBytes[destination] = 1;
                transfer.ReceivedSize++;
            }
            else if (transfer.Profile[destination] != payload[index])
            {
                game.CampaignUnitProfileTransfers.erase(transferIt);
                Dropped("conflicting duplicate bytes in a cooperative campaign unit profile transfer", fromID);
                return;
            }
        }

        if (transfer.ReceivedSize != transfer.ProfileSize)
        {
            return;
        }

        MCMPUnitProfileMessage complete{};
        complete.Header = GuaranteedHeader(commit ? MCMPMessageType::CampaignUnitProfileCommit
                                                   : MCMPMessageType::CampaignUnitProfileRequest);
        complete.UnitIndex = transfer.UnitIndex;
        complete.IsMech = transfer.IsMech;
        complete.ProfileSize = transfer.ProfileSize;
        complete.SharedResourcePoints = transfer.SharedResourcePoints;
        complete.CampaignRevision = transfer.CampaignRevision;
        complete.Rejected = transfer.Rejected;
        std::vector<uint8_t> assembled(sizeof(complete) + transfer.Profile.size());
        std::memcpy(assembled.data(), &complete, sizeof(complete));
        std::memcpy(assembled.data() + sizeof(complete), transfer.Profile.data(), transfer.Profile.size());
        game.CampaignUnitProfileTransfers.erase(transferIt);

        LogCooperativeCampaignDiagnostic(std::format("MCMP: reassembled {} refit profile unit {} ({} bytes)",
                                                      commit ? "host" : "guest", complete.UnitIndex,
                                                      complete.ProfileSize));
        if (GlobalLog() != nullptr)
        {
            if (commit)
            {
                GlobalLog()->HandleCampaignUnitProfileCommit(fromID, assembled);
            }
            else
            {
                GlobalLog()->HandleCampaignUnitProfileRequest(fromID, assembled);
            }
        }
    }

    /// <summary>Applies the host's live objective state to a co-op guest.</summary>
    void HandleCampaignObjectiveStatus(uint32_t fromID, std::span<const uint8_t> bytes)
    {
        MCMultiPlayer& game = Game();
        if (!game.CooperativeCampaign || game.IsHost || fromID != game.HostID ||
            bytes.size() != sizeof(MCMPCampaignObjectiveStatusMessage))
        {
            Dropped("a cooperative campaign objective status from a non-host or with an invalid size", fromID);
            return;
        }

        const MCMPCampaignObjectiveStatusMessage message =
            ReadLinkupMessage<MCMPCampaignObjectiveStatusMessage>(bytes);
        if (std::ranges::find(message.ScenarioName, '\0') == message.ScenarioName.end() ||
            !game.ReceiveCampaignObjectiveStatus(message))
        {
            Dropped("a stale, mismatched, or malformed cooperative campaign objective status", fromID);
        }
    }

    /// <summary>Plays or applies one of the host's mission script cues on a co-op guest.</summary>
    void HandleCampaignScriptCue(uint32_t fromID, std::span<const uint8_t> bytes)
    {
        MCMultiPlayer& game = Game();
        if (!game.CooperativeCampaign || game.IsHost || fromID != game.HostID ||
            bytes.size() != sizeof(MCMPCampaignScriptCueMessage))
        {
            Dropped("a cooperative campaign script cue from a non-host or with an invalid size", fromID);
            return;
        }

        if (!game.ReceiveCampaignScriptCue(ReadLinkupMessage<MCMPCampaignScriptCueMessage>(bytes)))
        {
            Dropped("a stale, mismatched, or malformed cooperative campaign script cue", fromID);
        }
    }

    /// <summary>Applies the host's final objective and reward state to a co-op guest.</summary>
    void HandleCampaignObjectiveResults(uint32_t fromID, std::span<const uint8_t> bytes)
    {
        MCMultiPlayer& game = Game();
        if (!game.CooperativeCampaign || game.IsHost || fromID != game.HostID ||
            bytes.size() != sizeof(MCMPCampaignObjectiveResultsMessage))
        {
            Dropped("cooperative campaign objective results from a non-host or with an invalid size", fromID);
            return;
        }

        const MCMPCampaignObjectiveResultsMessage message =
            ReadLinkupMessage<MCMPCampaignObjectiveResultsMessage>(bytes);
        if (std::ranges::find(message.ScenarioName, '\0') == message.ScenarioName.end() ||
            !game.ReceiveCampaignObjectiveResults(message))
        {
            Dropped("a stale, mismatched, or malformed cooperative campaign objective results snapshot", fromID);
        }
    }

    /// <summary>Applies the host's confirmed capture state and crate salvage without crediting the company stockpile.</summary>
    void HandleCampaignCrateCapture(uint32_t fromID, std::span<const uint8_t> bytes)
    {
        MCMultiPlayer& game = Game();
        if (!game.CooperativeCampaign || game.IsHost || fromID != game.HostID ||
            bytes.size() < sizeof(MCMPCampaignCrateCaptureMessage))
        {
            Dropped("a cooperative campaign crate capture from an invalid peer or with an invalid size", fromID);
            return;
        }

        const MCMPCampaignCrateCaptureMessage message = ReadLinkupMessage<MCMPCampaignCrateCaptureMessage>(bytes);
        const size_t expectedSize = sizeof(message) + static_cast<size_t>(message.SalvageCount) * sizeof(MCSalvageItem);
        const bool validClass = message.ObjectClass == static_cast<uint8_t>(MCObjectClass::GroundVehicle) ||
                                message.ObjectClass == static_cast<uint8_t>(MCObjectClass::Building) ||
                                message.ObjectClass == static_cast<uint8_t>(MCObjectClass::TreeBuilding);
        const bool validRadio =
            (message.ObjectClass == static_cast<uint8_t>(MCObjectClass::GroundVehicle) &&
             message.RadioMessage == std::to_underlying(MCRadioMessageType::CapturedVehicle)) ||
            (message.ObjectClass != static_cast<uint8_t>(MCObjectClass::GroundVehicle) &&
             message.RadioMessage == std::to_underlying(MCRadioMessageType::CapturedBuilding));
        const bool validMission = game.ActiveCampaignMissionInstance != 0 &&
                                  message.MissionInstance == game.ActiveCampaignMissionInstance &&
                                  Scenario() != nullptr && Mission() != nullptr &&
                                  (Mission()->State == MCMissionState::Scenario ||
                                   Mission()->State == MCMissionState::Results) &&
                                  std::ranges::find(message.ScenarioName, '\0') != message.ScenarioName.end() &&
                                  std::string_view(message.ScenarioName.data()) == GameConfiguration.CampaignScenario;
        if (!validMission || !validClass || !validRadio || message.PartId < 0 || message.CaptorPartId < -1 ||
            message.SalvageCount > (0x200 - sizeof(message)) / sizeof(MCSalvageItem) ||
            bytes.size() != expectedSize)
        {
            Dropped("a stale, mismatched, or malformed cooperative campaign crate capture", fromID);
            return;
        }

        const std::shared_ptr<MCBaseObject> base = ObjectList()->FindObjectFromPart(message.PartId);
        const std::shared_ptr<MCGameObject> object =
            base != nullptr ? std::static_pointer_cast<MCGameObject>(base) : nullptr;
        if (object == nullptr || static_cast<uint8_t>(object->ObjectClass) != message.ObjectClass ||
            (object->ObjectClass != MCObjectClass::GroundVehicle && object->IsBuilding() == 0))
        {
            Dropped("a cooperative campaign crate capture for an unknown or mismatched mission object", fromID);
            return;
        }

        std::vector<MCSalvageItem> salvage(message.SalvageCount);
        if (!salvage.empty())
        {
            std::memcpy(salvage.data(), bytes.data() + sizeof(message), salvage.size() * sizeof(MCSalvageItem));
        }
        if (std::ranges::any_of(salvage, [](const MCSalvageItem& item)
                                { return item.ItemId >= NumMasterComponents() || item.NumItems == 0; }))
        {
            Dropped("invalid component identities or quantities in a cooperative crate capture", fromID);
            return;
        }

        const bool firstConfirmation = game.CampaignCapturedCrateParts.insert(message.PartId).second;
        object->SetCaptured();
        object->SetAlignment(message.Alignment);
        object->SetCommanderId(message.CommanderId);
        object->ClearSalvage();
        for (const MCSalvageItem& item : salvage)
        {
            object->AddSalvage(item.ItemId, item.NumItems);
        }

        int salvageAddResult = 0;
        if (!salvage.empty())
        {
            salvageAddResult = TacticalMap()->AddSalvage(object);
        }
        TacticalMap()->RefreshSalvageList();

        if (firstConfirmation && message.CaptorPartId >= 0)
        {
            const std::shared_ptr<MCBaseObject> captor = ObjectList()->FindObjectFromPart(message.CaptorPartId);
            const std::shared_ptr<MCMechWarrior> pilot = captor != nullptr
                                                               ? std::static_pointer_cast<MCGameObject>(captor)->GetPilot()
                                                               : nullptr;
            const std::shared_ptr<MCRadio> radio = pilot != nullptr ? pilot->Radio.lock() : nullptr;
            if (radio != nullptr)
            {
                radio->PlayMessage(static_cast<MCRadioMessageType>(message.RadioMessage));
            }
        }

        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: applied captured crate missionInstance={} scenario={} part={} class={} captorPart={} alignment={} commander={} items={} salvageAddResult={} firstConfirmation={} notificationPlayed={}",
            message.MissionInstance, message.ScenarioName.data(), message.PartId, message.ObjectClass,
            message.CaptorPartId, message.Alignment, message.CommanderId, message.SalvageCount, salvageAddResult,
            firstConfirmation, firstConfirmation && message.CaptorPartId >= 0));
    }

    /// <summary>Applies one host-authored permanent reveal to a guest's campaign map.</summary>
    void HandleCampaignMapReveal(uint32_t fromID, std::span<const uint8_t> bytes)
    {
        MCMultiPlayer& game = Game();
        // The host repeats a held reveal a few times a second; only a reveal's first arrival and the moment it starts
        // standing are logged, so a captured HQ does not fill the log.
        bool logArrival = true;
        if (bytes.size() == sizeof(MCMPCampaignMapRevealMessage) && game.CooperativeCampaign && !game.IsHost &&
            fromID == game.HostID)
        {
            const MCMPCampaignMapRevealMessage peek = ReadLinkupMessage<MCMPCampaignMapRevealMessage>(bytes);
            logArrival = !game.CampaignMapRevealsStanding.IsStanding(
                CampaignMapRevealKey{peek.MissionInstance, peek.TeamId, peek.Radius, peek.X, peek.Y},
                CampaignMapRevealClockSeconds());
        }
        if (logArrival)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: authored map reveal reached guest handler from={} bytes={} isHost={} cooperative={} hostID={}",
                fromID, bytes.size(), game.IsHost, game.CooperativeCampaign, game.HostID));
        }
        if (!game.CooperativeCampaign || game.IsHost || fromID != game.HostID ||
            bytes.size() != sizeof(MCMPCampaignMapRevealMessage))
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: rejected authored map reveal envelope from={} bytes={} expected={} isHost={} cooperative={} hostID={}",
                fromID, bytes.size(), sizeof(MCMPCampaignMapRevealMessage), game.IsHost,
                game.CooperativeCampaign, game.HostID));
            Dropped("an authored campaign map reveal from an invalid peer or with an invalid size", fromID);
            return;
        }

        const MCMPCampaignMapRevealMessage message = ReadLinkupMessage<MCMPCampaignMapRevealMessage>(bytes);
        const bool validMission = game.ActiveCampaignMissionInstance != 0 &&
                                  message.MissionInstance == game.ActiveCampaignMissionInstance &&
                                  Scenario() != nullptr && Mission() != nullptr &&
                                  (Mission()->State == MCMissionState::Scenario ||
                                   Mission()->State == MCMissionState::Results) &&
                                  std::ranges::find(message.ScenarioName, '\0') != message.ScenarioName.end() &&
                                  std::string_view(message.ScenarioName.data()) == GameConfiguration.CampaignScenario;
        if (!validMission || !IsCampaignMapRevealTeamValid(message.TeamId) ||
            !std::ranges::all_of(message.Reserved, [](uint8_t value) { return value == 0; }) ||
            !std::isfinite(message.Radius) || message.Radius < 0.0f || !std::isfinite(message.X) ||
            !std::isfinite(message.Y))
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: rejected authored map reveal fields missionInstance={} localMissionInstance={} scenario={} localScenario={} missionState={} validMission={} team={} reserved={},{},{} radius={} center=({}, {})",
                message.MissionInstance, game.ActiveCampaignMissionInstance, message.ScenarioName.data(),
                GameConfiguration.CampaignScenario,
                Mission() != nullptr ? std::to_string(static_cast<uint32_t>(Mission()->State)) : "none",
                validMission, static_cast<int>(message.TeamId), message.Reserved[0], message.Reserved[1],
                message.Reserved[2],
                message.Radius, message.X, message.Y));
            Dropped("a stale, mismatched, or malformed authored campaign map reveal", fromID);
            return;
        }

        // A reveal that arrives again is one the script is holding: keep applying it every frame until it stops.
        const CampaignMapRevealReceipt receipt = game.CampaignMapRevealsStanding.Received(
            CampaignMapRevealKey{message.MissionInstance, message.TeamId, message.Radius, message.X, message.Y},
            CampaignMapRevealClockSeconds());

        MCVector3D center(message.X, message.Y, 0.0f);
        MCVector3D lookVector(0.0f, 0.0f, 0.0f);
        Terrain()->MarkRadiusSeen(center, lookVector, 360.0f, message.Radius,
                                  static_cast<uint8_t>(message.TeamId));
        if (message.TeamId == 1)
        {
            InnerSphereTeam()->ScanBattlefield();
        }
        else
        {
            ClanTeam()->ScanBattlefield();
        }
        if (AlliedTeam() != nullptr)
        {
            AlliedTeam()->ScanBattlefield();
        }

        if (receipt != CampaignMapRevealReceipt::Refreshed)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: applied authored campaign map reveal missionInstance={} scenario={} team={} radius={} center=({}, {}) receipt={}",
                message.MissionInstance, message.ScenarioName.data(), static_cast<int>(message.TeamId),
                message.Radius, message.X, message.Y,
                receipt == CampaignMapRevealReceipt::First ? "first" : "standing"));
        }
    }

    /// <summary>Applies the host's decided fate of a destroyed company vehicle's campaign pilot on a guest.</summary>
    void HandleCampaignVehiclePilotOutcome(uint32_t fromID, std::span<const uint8_t> bytes)
    {
        MCMultiPlayer& game = Game();
        if (!game.CooperativeCampaign || game.IsHost || fromID != game.HostID ||
            bytes.size() != sizeof(MCMPCampaignVehiclePilotOutcomeMessage))
        {
            Dropped("a campaign vehicle pilot outcome from an invalid peer or with an invalid size", fromID);
            return;
        }

        const MCMPCampaignVehiclePilotOutcomeMessage message =
            ReadLinkupMessage<MCMPCampaignVehiclePilotOutcomeMessage>(bytes);
        if (game.ActiveCampaignMissionInstance == 0 || message.MissionInstance != game.ActiveCampaignMissionInstance ||
            ObjectList() == nullptr)
        {
            Dropped("a stale campaign vehicle pilot outcome", fromID);
            return;
        }

        const std::shared_ptr<MCBaseObject> object = ObjectList()->FindObjectFromPart(message.PartId);
        const auto vehicle = object != nullptr && object->ObjectClass == MCObjectClass::GroundVehicle
                                 ? std::static_pointer_cast<MCGroundVehicle>(object)
                                 : nullptr;
        if (vehicle == nullptr || !vehicle->HasCampaignPilot)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: campaign vehicle pilot outcome for part={} found no campaign-piloted vehicle", message.PartId));
            return;
        }

        vehicle->CampaignPilotCasualtyResolved = true;
        vehicle->ApplyCampaignPilotOutcome(message.Died != 0);
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: applied campaign vehicle pilot outcome missionInstance={} part={} died={}", message.MissionInstance,
            message.PartId, message.Died != 0));
    }

    /// <summary>Applies the host's word that a player's mech pilot died, so a guest does not show it ejected alive.</summary>
    void HandleCampaignMechPilotOutcome(uint32_t fromID, std::span<const uint8_t> bytes)
    {
        MCMultiPlayer& game = Game();
        if (!game.CooperativeCampaign || game.IsHost || fromID != game.HostID ||
            bytes.size() != sizeof(MCMPCampaignMechPilotOutcomeMessage))
        {
            Dropped("a campaign mech pilot outcome from an invalid peer or with an invalid size", fromID);
            return;
        }

        const MCMPCampaignMechPilotOutcomeMessage message =
            ReadLinkupMessage<MCMPCampaignMechPilotOutcomeMessage>(bytes);
        if (game.ActiveCampaignMissionInstance == 0 || message.MissionInstance != game.ActiveCampaignMissionInstance ||
            ObjectList() == nullptr)
        {
            Dropped("a stale campaign mech pilot outcome", fromID);
            return;
        }

        const auto mover = std::dynamic_pointer_cast<MCMover>(ObjectList()->FindObjectFromPart(message.PartId));
        const std::shared_ptr<MCMechWarrior> pilot = mover != nullptr ? mover->GetPilot() : nullptr;
        if (message.Died == 0 || pilot == nullptr)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: campaign mech pilot outcome for part={} found no pilot (died={})", message.PartId,
                message.Died != 0));
            return;
        }

        const int32_t statusBefore = static_cast<int32_t>(pilot->Status);
        const float woundsBefore = pilot->Wounds;
        const MCPilotDeathApplied applied = MCApplyPilotDeath(statusBefore, woundsBefore, message.Ejected != 0);
        pilot->Wounds = applied.Wounds;
        pilot->Status = static_cast<decltype(pilot->Status)>(applied.Status);
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: applied campaign mech pilot outcome missionInstance={} part={} pilot={} ejected={} "
            "status={}->{} wounds={:.2f}->{:.2f}",
            message.MissionInstance, message.PartId, pilot->Name, message.Ejected != 0, statusBefore,
            static_cast<int32_t>(pilot->Status), woundsBefore, pilot->Wounds));
    }

    /// <summary>
    /// Shows another player's map ping on this player's tactical map: a yellow dot for ten seconds. Any player may send
    /// one (it changes nothing in the game); one for another mission, or not a finite point, is dropped.
    /// </summary>
    void HandleCampaignMapPing(uint32_t fromID, std::span<const uint8_t> bytes)
    {
        MCMultiPlayer& game = Game();
        if (!game.CooperativeCampaign || bytes.size() != sizeof(MCMPCampaignMapPingMessage))
        {
            Dropped("a campaign map ping with an invalid size", fromID);
            return;
        }

        const MCMPCampaignMapPingMessage message = ReadLinkupMessage<MCMPCampaignMapPingMessage>(bytes);
        const std::shared_ptr<MCTacticalMap> map = TacticalMap();
        if (game.ActiveCampaignMissionInstance == 0 || message.MissionInstance != game.ActiveCampaignMissionInstance ||
            !InMultiplayerMission() || map == nullptr || !std::isfinite(message.X) || !std::isfinite(message.Y))
        {
            Dropped("a stale or malformed campaign map ping", fromID);
            return;
        }

        map->Pings.Add(message.X, message.Y, MCPort::Milliseconds());
        LogCooperativeCampaignDiagnostic(
            std::format("MCMP_PING;event=received;t={:.1f};missionInstance={};from={};at=({:.0f},{:.0f})", ScenarioTime,
                        message.MissionInstance, fromID, message.X, message.Y));
    }

    /// <summary>
    /// Takes the host's word that a mech or ground vehicle has withdrawn: this guest's copy of it leaves the map too. The
    /// copy runs no brain, so it was never given the Withdraw order, and stayed standing where the host's had left.
    /// </summary>
    void HandleCampaignMoverWithdrawn(uint32_t fromID, std::span<const uint8_t> bytes)
    {
        MCMultiPlayer& game = Game();
        if (!game.CooperativeCampaign || game.IsHost || fromID != game.HostID ||
            bytes.size() != sizeof(MCMPCampaignMoverWithdrawnMessage))
        {
            Dropped("a campaign mover withdrawal from an invalid peer or with an invalid size", fromID);
            return;
        }

        const MCMPCampaignMoverWithdrawnMessage message = ReadLinkupMessage<MCMPCampaignMoverWithdrawnMessage>(bytes);
        if (game.ActiveCampaignMissionInstance == 0 || message.MissionInstance != game.ActiveCampaignMissionInstance ||
            !InMultiplayerMission() || ObjectList() == nullptr || TacticalInterface() == nullptr)
        {
            Dropped("a stale campaign mover withdrawal", fromID);
            return;
        }

        const auto mover = std::dynamic_pointer_cast<MCMover>(ObjectList()->FindObjectFromPart(message.PartId));
        const bool mechOrVehicle = mover != nullptr && (mover->ObjectClass == MCObjectClass::BattleMech ||
                                                        mover->ObjectClass == MCObjectClass::GroundVehicle);
        const std::shared_ptr<MCMechWarrior> pilot = mechOrVehicle ? mover->GetPilot() : nullptr;
        if (pilot == nullptr)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP_WITHDRAW;event=no-unit;t={:.1f};missionInstance={};part={};found={}", ScenarioTime,
                message.MissionInstance, message.PartId, mover != nullptr));
            return;
        }

        const int32_t pilotStatusBefore = static_cast<int32_t>(pilot->Status);
        const int32_t statusBefore = static_cast<int32_t>(mover->Status);
        const MCVector3D position = mover->GetPosition();
        const bool taken = mover->TakeHostWithdrawal();
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP_WITHDRAW;event={};t={:.1f};missionInstance={};part={};name={};commander={};at=({:.0f},{:.0f});"
            "status={};pilotStatus={}->{}",
            taken ? "applied" : "already", ScenarioTime, message.MissionInstance, message.PartId, mover->DebugStatus,
            static_cast<int32_t>(mover->CommanderId), position.X, position.Y, statusBefore, pilotStatusBefore,
            static_cast<int32_t>(pilot->Status)));
    }

    /// <summary>Applies or queues the host's post-mission state for one pilot card.</summary>
    void HandleCampaignPilotResults(uint32_t fromID, std::span<const uint8_t> bytes)
    {
        MCMultiPlayer& game = Game();
        if (!game.CooperativeCampaign || game.IsHost || fromID != game.HostID ||
            bytes.size() != sizeof(MCMPCampaignPilotResultsMessage))
        {
            Dropped("cooperative campaign pilot results from an invalid peer or with an invalid size", fromID);
            return;
        }

        const MCMPCampaignPilotResultsMessage message = ReadLinkupMessage<MCMPCampaignPilotResultsMessage>(bytes);
        const auto terminator = std::ranges::find(message.Callsign, '\0');
        if (terminator == message.Callsign.begin() || message.Rank > 3 ||
            !std::ranges::all_of(message.SkillRanks, [](float value) { return std::isfinite(value) && 0.0f <= value && value <= 100.0f; }) ||
            !std::ranges::all_of(message.SkillPoints, [](float value) { return std::isfinite(value) && 0.0f <= value; }))
        {
            Dropped("malformed cooperative campaign pilot results", fromID);
            return;
        }

        MCCampaignPilotResultsState state;
        state.Rank = message.Rank;
        state.SkillRanks = message.SkillRanks;
        state.SkillPoints = message.SkillPoints;
        game.ReceiveCampaignPilotResults(std::string(message.Callsign.begin(), terminator), state);
    }

    /// <summary>Applies a complete host salvage snapshot after direct receipt or chunk reassembly.</summary>
    void HandleCampaignMechSalvageSnapshot(uint32_t fromID, std::span<const uint8_t> bytes)
    {
        const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || multiplayer->IsHost ||
            fromID != multiplayer->HostID || bytes.size() < sizeof(MCMPCampaignMechSalvageMessage))
        {
            return;
        }

        const MCMPCampaignMechSalvageMessage salvage = ReadLinkupMessage<MCMPCampaignMechSalvageMessage>(bytes);
        if (multiplayer->ActiveCampaignMissionInstance == 0 ||
            salvage.MissionInstance != multiplayer->ActiveCampaignMissionInstance)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: rejected host salvage state from missionInstance={} activeMissionInstance={} part={}",
                salvage.MissionInstance, multiplayer->ActiveCampaignMissionInstance, salvage.PartId));
            return;
        }
        const std::shared_ptr<MCBaseObject> object = ObjectList()->FindObjectFromPart(salvage.PartId);
        const std::shared_ptr<MCBattleMech> mech =
            object != nullptr && object->ObjectClass == MCObjectClass::BattleMech
                ? std::static_pointer_cast<MCBattleMech>(object)
                : nullptr;
        if (mech == nullptr || mech->GetAlignment() == HomeTeam()->Alignment || salvage.Status > 2 ||
            salvage.NumBodyLocations != mech->NumBodyLocations() ||
            salvage.NumArmorLocations != mech->NumArmorLocations() ||
            salvage.NumInventoryItems != mech->Inventory.size() ||
            static_cast<uint16_t>(salvage.NumOther) + salvage.NumWeapons + salvage.NumAmmos !=
                salvage.NumInventoryItems ||
            (salvage.Sensor != 0xff && salvage.Sensor >= salvage.NumInventoryItems))
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: rejected host salvage state for invalid or mismatched enemy mech part {}", salvage.PartId));
            return;
        }

        const size_t headerSize = sizeof(MCMPCampaignMechSalvageMessage);
        const size_t expectedSize = headerSize + salvage.NumArmorLocations +
                                    static_cast<size_t>(salvage.NumBodyLocations) * 2 +
                                    static_cast<size_t>(salvage.NumCriticalSpaces) * 2 +
                                    static_cast<size_t>(salvage.NumInventoryItems) * 7;
        size_t localCriticalSpaces = 0;
        for (int32_t location = 0; location < mech->NumBodyLocations(); location++)
        {
            localCriticalSpaces += mech->BodyAt(location).CriticalSpaces.size();
        }

        if (bytes.size() != expectedSize || salvage.NumCriticalSpaces != localCriticalSpaces)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: rejected host salvage state part={} bytes={} expected={} criticalSpaces={} local={}",
                salvage.PartId, bytes.size(), expectedSize, salvage.NumCriticalSpaces, localCriticalSpaces));
            return;
        }

        size_t offset = headerSize;
        for (int32_t i = 0; i < mech->NumArmorLocations(); i++)
        {
            mech->Armor[static_cast<size_t>(i)].CurArmor = ByteAt(bytes, offset++);
        }

        for (int32_t location = 0; location < mech->NumBodyLocations(); location++)
        {
            mech->BodyAt(location).CurInternalStructure = ByteAt(bytes, offset++);
            mech->BodyAt(location).DamageState = ByteAt(bytes, offset++);
        }

        for (int32_t location = 0; location < mech->NumBodyLocations(); location++)
        {
            for (MCCriticalSpace& space : mech->BodyAt(location).CriticalSpaces)
            {
                space.InventoryID = ByteAt(bytes, offset++);
                space.Hit = ByteAt(bytes, offset++);
            }
        }

        mech->NumOther = salvage.NumOther;
        mech->NumWeapons = salvage.NumWeapons;
        mech->NumAmmos = salvage.NumAmmos;
        mech->Sensor = salvage.Sensor;
        for (MCInventoryItem& item : mech->Inventory)
        {
            item.MasterID = ByteAt(bytes, offset++);
            item.Health = ByteAt(bytes, offset++);
            item.Disabled = ByteAt(bytes, offset++) != 0 ? 1 : 0;
            std::memcpy(&item.Amount, bytes.data() + offset, sizeof(item.Amount));
            offset += sizeof(item.Amount);
            item.BodyLocation = ByteAt(bytes, offset++);
            item.FacesForward = ByteAt(bytes, offset++);
        }

        const int previousStatus = mech->Status;
        const bool enteredDisabledState = previousStatus == 0 && salvage.Status != 0;
        mech->Status = salvage.Status;
        mech->NotMineYet = salvage.NotMineYet != 0;
        if (enteredDisabledState)
        {
            // A guest can receive the authoritative disable after local hit processing leaves its animation active.
            // Queue the fall once on the state transition; duplicate snapshots must not restart the animation.
            mech->DisableThisFrame = true;
        }
        if (salvage.Status == 2)
        {
            const int removeResult = TacticalMap()->RemoveSalvage(*mech, 1);
            TacticalMap()->RefreshSalvageList();
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: applied host destroyed-mech state missionInstance={} part={} previousStatus={} status={} "
                "disableAnimationQueued={} removeResult={} bytes={} criticalSpaces={}",
                salvage.MissionInstance, salvage.PartId, previousStatus, mech->Status, enteredDisabledState,
                removeResult, bytes.size(), localCriticalSpaces));
            return;
        }

        const int addResult = TacticalMap()->AddSalvage(mech);
        TacticalMap()->RefreshSalvageList();
        const MCInventoryItem* sensorItem = mech->Sensor < mech->Inventory.size() ? &mech->Inventory[mech->Sensor] : nullptr;
        const int32_t sensorMasterID = sensorItem != nullptr ? sensorItem->MasterID : -1;
        const int32_t sensorHealth = sensorItem != nullptr ? sensorItem->Health : -1;
        const int32_t sensorExpectedHealth =
            sensorMasterID >= 0
                ? static_cast<int8_t>(MasterComponentList[static_cast<size_t>(sensorMasterID)].Health)
                : -1;
        const bool sensorDisplayEligible = sensorItem != nullptr && sensorHealth == sensorExpectedHealth;
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: received host salvage state part={} previousStatus={} localAddResult={} localStatus={} "
            "disableAnimationQueued={} weapons={} sensor={} "
            "sensorMasterID={} sensorHealth={} sensorExpectedHealth={} sensorDisplayEligible={} bytes={} "
            "criticalSpaces={}",
            salvage.PartId, previousStatus, addResult, mech->Status, enteredDisabledState, mech->NumWeapons,
            mech->Sensor, sensorMasterID, sensorHealth, sensorExpectedHealth, sensorDisplayEligible, bytes.size(),
            localCriticalSpaces));
    }

    /// <summary>Reassembles one reliable host salvage snapshot sent as transport-sized chunks.</summary>
    void HandleCampaignMechSalvageChunk(uint32_t fromID, std::span<const uint8_t> bytes)
    {
        MCMultiPlayer& game = Game();
        if (!game.CooperativeCampaign || game.IsHost || fromID != game.HostID ||
            bytes.size() < sizeof(MCMPCampaignMechSalvageChunkMessage))
        {
            Dropped("a cooperative campaign salvage chunk from an invalid peer", fromID);
            return;
        }

        const MCMPCampaignMechSalvageChunkMessage chunk =
            ReadLinkupMessage<MCMPCampaignMechSalvageChunkMessage>(bytes);
        if (game.ActiveCampaignMissionInstance == 0 ||
            chunk.MissionInstance != game.ActiveCampaignMissionInstance)
        {
            Dropped("a cooperative campaign salvage chunk from a stale mission", fromID);
            return;
        }
        const size_t payloadSize = bytes.size() - sizeof(chunk);
        if (chunk.TransferID == 0 || chunk.TotalSize < sizeof(MCMPCampaignMechSalvageMessage) ||
            chunk.TotalSize > MCMultiPlayer::MsgBufferSize || chunk.ChunkSize == 0 ||
            chunk.ChunkSize != payloadSize || chunk.Offset > chunk.TotalSize ||
            chunk.ChunkSize > chunk.TotalSize - chunk.Offset)
        {
            Dropped("a malformed cooperative campaign salvage chunk", fromID);
            return;
        }

        const uint64_t key = (static_cast<uint64_t>(fromID) << 32) | chunk.TransferID;
        auto transferIt = game.CampaignMechSalvageTransfers.find(key);
        if (transferIt == game.CampaignMechSalvageTransfers.end())
        {
            constexpr size_t MaxPendingCampaignMechSalvageTransfers = 16;
            if (game.CampaignMechSalvageTransfers.size() >= MaxPendingCampaignMechSalvageTransfers)
            {
                Dropped("a cooperative campaign salvage snapshot while the receive queue is full", fromID);
                return;
            }

            MCCampaignMechSalvageTransfer transfer;
            transfer.TotalSize = chunk.TotalSize;
            transfer.Snapshot.resize(chunk.TotalSize);
            transfer.ReceivedBytes.resize(chunk.TotalSize);
            transferIt = game.CampaignMechSalvageTransfers.emplace(key, std::move(transfer)).first;
        }

        MCCampaignMechSalvageTransfer& transfer = transferIt->second;
        if (transfer.TotalSize != chunk.TotalSize)
        {
            game.CampaignMechSalvageTransfers.erase(transferIt);
            Dropped("inconsistent metadata in a cooperative campaign salvage transfer", fromID);
            return;
        }

        const auto* payload = bytes.data() + sizeof(chunk);
        for (size_t index = 0; index < payloadSize; index++)
        {
            const size_t destination = static_cast<size_t>(chunk.Offset) + index;
            if (transfer.ReceivedBytes[destination] == 0)
            {
                transfer.Snapshot[destination] = payload[index];
                transfer.ReceivedBytes[destination] = 1;
                transfer.ReceivedSize++;
            }
            else if (transfer.Snapshot[destination] != payload[index])
            {
                game.CampaignMechSalvageTransfers.erase(transferIt);
                Dropped("conflicting duplicate bytes in a cooperative campaign salvage transfer", fromID);
                return;
            }
        }

        if (transfer.ReceivedSize != transfer.TotalSize)
        {
            return;
        }

        std::vector<uint8_t> snapshot = std::move(transfer.Snapshot);
        game.CampaignMechSalvageTransfers.erase(transferIt);
        LogCooperativeCampaignDiagnostic(std::format("MCMP: reassembled host salvage snapshot ({} bytes)",
                                                      snapshot.size()));
        HandleCampaignMechSalvageSnapshot(fromID, snapshot);
    }
}

void MultiPlayerApplicationCallback(MCFidpMessage& msg)
{
    const uint32_t fromID = msg.FromID;
    const std::span<const uint8_t> bytes = msg.Bytes();
    MCMultiPlayer& game = Game();
    const auto type = static_cast<MCMPMessageType>(msg.Type());

    if (!MaySend(type, fromID))
    {
        Dropped(std::format("message {} (the server's or host's)", static_cast<uint32_t>(type)), fromID);
        return;
    }

    switch (type)
    {
        case MCMPMessageType::NewServer:
        {
            HandleAppNewServer(fromID, bytes);
            break;
        }

        case MCMPMessageType::PlayerRemoved:
        {
            HandleLocalPlayerRemoved();
            break;
        }

        case MCMPMessageType::Latency:
        {
            if (game.SessionManager->ReadyToChooseServer())
            {
                game.SwitchServers();
            }

            break;
        }

        case MCMPMessageType::Chat:
        {
            game.ChatCallback(msg);
            break;
        }

        case MCMPMessageType::PlayerCheckIn:
        {
            HandleAppPlayerCheckIn(fromID, bytes);
            break;
        }

        case MCMPMessageType::PlayerSetup:
        {
            HandleAppPlayerSetup(fromID, bytes);
            break;
        }

        case MCMPMessageType::PlayerCheckInReceipt:
        {
            HandleAppPlayerCheckInReceipt(fromID, bytes);
            break;
        }

        case MCMPMessageType::StartPlanning:
        {
            HandleAppStartPlanning(fromID, bytes);
            break;
        }

        case MCMPMessageType::StartScenario:
        {
            HandleAppStartScenario(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignStartScenario:
        {
            HandleAppStartScenario(fromID, bytes);
            break;
        }

        case MCMPMessageType::EndScenario:
        {
            HandleAppEndScenario(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignAdvance:
        {
            if (bytes.size() == sizeof(MCFIGuaranteedMessageHeader))
            {
                HandleAppCampaignAdvance(fromID);
            }
            break;
        }

        case MCMPMessageType::CampaignResultsReady:
        {
            HandleAppCampaignResultsReady(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignSaveChunk:
        {
            HandleAppCampaignSaveChunk(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignIdentitySaveAck:
        {
            HandleAppCampaignIdentitySaveAck(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignMoverProtocolVersion:
        {
            HandleAppCampaignMoverProtocolVersion(fromID, bytes);
            break;
        }

        case MCMPMessageType::PlayerOrder:
        case MCMPMessageType::CampaignPlayerOrder:
        {
            HandleAppPlayerOrder(fromID, bytes);
            break;
        }

        case MCMPMessageType::PlayerMoverGroup:
        {
            HandleAppPlayerMoverGroup(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignPlayerMoverGroup:
        {
            HandleAppCampaignPlayerMoverGroup(fromID, bytes);
            break;
        }

        case MCMPMessageType::PlayerArtillery:
        {
            HandleAppPlayerArtillery(fromID, bytes);
            break;
        }

        case MCMPMessageType::MoverUpdate:
        {
            HandleAppMoverUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignMoverUpdate:
        {
            HandleAppCampaignMoverUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::TurretUpdate:
        {
            HandleAppTurretUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::MoverWeaponFireUpdate:
        {
            HandleAppMoverWeaponFireUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignMoverWeaponFireUpdate:
        {
            HandleAppCampaignMoverWeaponFireUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::TurretWeaponFireUpdate:
        {
            HandleAppTurretWeaponFireUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignTurretWeaponFireUpdate:
        {
            HandleAppCampaignTurretWeaponFireUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::MoverCriticalHitUpdate:
        {
            HandleAppMoverCriticalHitUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignMoverCriticalHitUpdate:
        {
            HandleAppCampaignMoverCriticalHitUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::WeaponHitUpdate:
        {
            HandleAppWeaponHitUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::WorldStateUpdate:
        {
            HandleAppWorldStateUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::DeployForce:
        {
            // The bytes received, not the whole buffer: the handler reads no further than the message (issue #25).
            if (GlobalLog() != nullptr)
            {
                GlobalLog()->HandleDeployForceMessage(fromID, bytes);
            }

            break;
        }

        case MCMPMessageType::RemoveForce:
        {
            if (GlobalLog() != nullptr)
            {
                GlobalLog()->HandleRemoveForceMessage(fromID, bytes);
            }

            break;
        }

        case MCMPMessageType::CampaignUnitOwner:
        {
            if (GlobalLog() != nullptr)
            {
                GlobalLog()->HandleCampaignUnitOwnerMessage(fromID, bytes);
            }

            break;
        }

        case MCMPMessageType::CampaignPurchaseRequest:
        {
            if (GlobalLog() != nullptr)
            {
                GlobalLog()->HandleCampaignPurchaseRequest(fromID, bytes);
            }

            break;
        }

        case MCMPMessageType::CampaignPurchaseCommit:
        {
            if (GlobalLog() != nullptr)
            {
                GlobalLog()->HandleCampaignPurchaseCommit(fromID, bytes);
            }

            break;
        }

        case MCMPMessageType::CampaignPurchaseRejected:
        {
            if (GlobalLog() != nullptr)
            {
                GlobalLog()->HandleCampaignPurchaseRejected(fromID, bytes);
            }

            break;
        }

        case MCMPMessageType::CampaignUnitProfileRequest:
        {
            if (GlobalLog() != nullptr)
            {
                GlobalLog()->HandleCampaignUnitProfileRequest(fromID, bytes);
            }

            break;
        }

        case MCMPMessageType::CampaignUnitProfileRequestChunk:
        {
            HandleCampaignUnitProfileChunk(fromID, bytes, false);
            break;
        }

        case MCMPMessageType::CampaignUnitProfileCommit:
        {
            if (GlobalLog() != nullptr)
            {
                GlobalLog()->HandleCampaignUnitProfileCommit(fromID, bytes);
            }

            break;
        }

        case MCMPMessageType::CampaignUnitProfileCommitChunk:
        {
            HandleCampaignUnitProfileChunk(fromID, bytes, true);
            break;
        }

        case MCMPMessageType::CampaignPilotRequest:
        {
            if (GlobalLog() != nullptr)
            {
                GlobalLog()->HandleCampaignPilotRequest(fromID, bytes);
            }

            break;
        }

        case MCMPMessageType::CampaignPilotCommit:
        {
            if (GlobalLog() != nullptr)
            {
                GlobalLog()->HandleCampaignPilotCommit(fromID, bytes);
            }

            break;
        }

        case MCMPMessageType::CampaignMechAssignmentRequest:
        {
            if (GlobalLog() != nullptr)
            {
                GlobalLog()->HandleCampaignMechAssignmentRequest(fromID, bytes);
            }

            break;
        }

        case MCMPMessageType::CampaignMechAssignmentCommit:
        {
            if (GlobalLog() != nullptr)
            {
                GlobalLog()->HandleCampaignMechAssignmentCommit(fromID, bytes);
            }

            break;
        }

        case MCMPMessageType::CampaignSaleCommit:
        {
            if (GlobalLog() != nullptr)
            {
                GlobalLog()->HandleCampaignSaleCommit(fromID, bytes);
            }

            break;
        }

        case MCMPMessageType::CampaignPilotResults:
        {
            HandleCampaignPilotResults(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignObjectiveStatus:
        {
            HandleCampaignObjectiveStatus(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignObjectiveResults:
        {
            HandleCampaignObjectiveResults(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignScriptCue:
        {
            HandleCampaignScriptCue(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignCrateCapture:
        {
            HandleCampaignCrateCapture(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignVehiclePilotOutcome:
        {
            HandleCampaignVehiclePilotOutcome(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignMechPilotOutcome:
        {
            HandleCampaignMechPilotOutcome(fromID, bytes);
            break;
        }

        case MCMPMessageType::ConfiguredMatchGaveUp:
        {
            // The host gave the match start up: this guest's session screen says so.
            if (!Game().IsHost)
            {
                MPGuestHostGaveUp();
            }

            break;
        }

        case MCMPMessageType::CampaignMoverWithdrawn:
        {
            HandleCampaignMoverWithdrawn(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignMapPing:
        {
            HandleCampaignMapPing(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignPause:
        {
            HandleAppCampaignPause(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignDifficulty:
        {
            HandleAppCampaignDifficulty(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignStartupDone:
        {
            HandleAppCampaignStartupDone(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignUnitTransferRequest:
        {
            HandleAppCampaignUnitTransferRequest(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignUnitTransferCommit:
        {
            HandleAppCampaignUnitTransferCommit(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignMapReveal:
        {
            HandleCampaignMapReveal(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignMechSalvage:
        {
            HandleCampaignMechSalvageSnapshot(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignMechSalvageChunk:
        {
            HandleCampaignMechSalvageChunk(fromID, bytes);
            break;
        }

        case MCMPMessageType::PlayerUpdate:
        {
            HandleAppPlayerUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::PrepareScenario:
        {
            if (game.CooperativeCampaign)
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP: received prepare-scenario sender={} host={} logistics={} missionInstance={} "
                    "prepareAlreadyReceived={}",
                    fromID, fromID == game.HostID, game.InLogistics, game.ActiveCampaignMissionInstance,
                    game.PrepareScenarioReceived));
            }
            game.PlayerCheckedIn.fill(0);
            game.ResetCampaignDeploymentReadyCooldowns();
            game.PrepareScenarioReceived = true;

            if (GlobalLog() != nullptr)
            {
                if (game.CooperativeCampaign)
                {
                    LogCooperativeCampaignDiagnostic("MCMP: prepare-scenario requesting mission load");
                }
                GlobalLog()->HandlePrepareScenarioMessage();
                if (game.CooperativeCampaign)
                {
                    LogCooperativeCampaignDiagnostic("MCMP: prepare-scenario mission request returned");
                }
            }

            break;
        }

        case MCMPMessageType::ReadyForBattle:
        case MCMPMessageType::CampaignNotReadyForBattle:
        {
            HandleAppReadyForBattle(fromID, bytes, type == MCMPMessageType::ReadyForBattle);
            break;
        }

        case MCMPMessageType::CampaignDeploymentReadyRequest:
        {
            HandleAppCampaignDeploymentReadyRequest(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignDeploymentReadyChanged:
        {
            HandleAppCampaignDeploymentReadyChanged(fromID, bytes);
            break;
        }

        case MCMPMessageType::CampaignDeploymentReadyReset:
        {
            if (game.CooperativeCampaign && fromID == game.HostID && game.InLogistics && !game.InMission &&
                !game.PrepareScenarioReceived && bytes.size() == sizeof(MCFIGuaranteedMessageHeader))
            {
                game.PlayerCheckedIn.fill(0);
                game.ResetCampaignDeploymentReadyCooldowns();
            }
            break;
        }

        case MCMPMessageType::FileInquiry:
        {
            HandleAppFileInquiry(fromID, bytes);
            break;
        }

        case MCMPMessageType::FileReport:
        {
            HandleAppFileReport(fromID, bytes);
            break;
        }

        case MCMPMessageType::LoadMission:
        {
            HandleAppLoadMission(fromID, bytes);
            break;
        }

        case MCMPMessageType::Start:
        {
            HandleAppStart(fromID, bytes);
            break;
        }

        case MCMPMessageType::JoinTeam:
        {
            HandleAppJoinTeam(fromID, bytes);
            break;
        }

        case MCMPMessageType::SwitchScreen:
        {
            HandleAppSwitchScreen(fromID, bytes);
            break;
        }

        case MCMPMessageType::RPUpdate:
        {
            HandleAppRPUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::TechbaseChange:
        {
            HandleAppTechbaseChange(fromID, bytes);
            break;
        }

        case MCMPMessageType::StartMatch:
        {
            MPHandleStartMatch(fromID, bytes);
            break;
        }

        case MCMPMessageType::SessionCheckIn:
        {
            // A sender without a number (gone, or not yet numbered) is ignored; the original read through the null
            // player or wrote before the table (issue #25).
            const int32_t playerNumber = PlayerNumberOf(fromID);
            Assert(playerNumber >= 0 && playerNumber <= 5, 0, "PNUM BAD");

            if (playerNumber < 0)
            {
                Dropped("a session check-in from no player", fromID);
                break;
            }

            game.PlayerSessionCheckIn[static_cast<size_t>(playerNumber)] = 1;

            if (GlobalLog() != nullptr && GlobalLog()->SessionScreen != nullptr)
            {
                GlobalLog()->SessionScreen->SomeoneCheckedIn();
            }

            break;
        }

        default:
        {
            break;
        }
    }
}

void MCMultiPlayer::ApplyStandingCampaignMapReveals()
{
    if (!CooperativeCampaign || IsHost || ActiveCampaignMissionInstance == 0 || Terrain() == nullptr)
    {
        return;
    }

    CampaignMapRevealsStanding.ApplyStanding(
        ActiveCampaignMissionInstance, CampaignMapRevealClockSeconds(), [](const CampaignMapRevealKey& reveal)
        {
            const MCVector3D center(reveal.X, reveal.Y, 0.0f);
            const MCVector3D lookVector(0.0f, 0.0f, 0.0f);
            Terrain()->MarkRadiusSeen(center, lookVector, 360.0f, reveal.Radius, static_cast<uint8_t>(reveal.TeamId));
        });
}
