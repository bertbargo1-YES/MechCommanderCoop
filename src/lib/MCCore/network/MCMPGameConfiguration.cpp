#include "stdafx.h"
#include "network/MCMPGameConfiguration.h"
#include <algorithm>
#include <format>
#include <limits>
#include <optional>
#include <set>
#include "lib/MCFile.h"
#include "lib/MCFitIniFile.h"
#include "lib/MCPacketFile.h"
#include "logistics/MCBriefingScreen.h"
#include "logistics/MCLogMenus.h"
#include "logistics/MCPreferencesMenu.h"
#include "logistics/MCTicker.h"
#include "linkup/MCFidpGroup.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCSessionManager.h"
#include "main/MCCoopDiagnostics.h"
#include "main/MCGamePaths.h"
#include "main/MCLogistics.h"
#include "network/MCMultiPlayer.h"
#include "network/MCMultiPlayerMessages.h"
#include "platform/MCFileSystem.h"
#include "sound/MCSoundSystem.h"

MPGameConfiguration GameConfiguration;

namespace
{
    /// <summary>How long the host waits for every guest to say it has the mission file.</summary>
    // 30 s (it was 15): a guaranteed message that is not acknowledged goes again 1.5, 4.5, 9, 15 and 22.5 s after
    // its first try, and an internet start of 2026-11-19 took 12 s; the notice on the session screen says 30.
    constexpr uint32_t FileReportTimeoutMs = 30000;

    /// <summary>What a mission file says about its own settings.</summary>
    struct MissionInfo
    {
        int32_t Team1Points = 0;
        int32_t Team2Points = 0;
        /// <summary>A locked mission fixes the tech bases (team 1 Inner Sphere, team 2 Clan).</summary>
        bool Locked = false;
    };

    /// <summary>
    /// Reads the settings the session screen's <c>LoadMission</c> reads from a mission file, without the screen and
    /// without asserting: a file that can't be read is the caller's to report.
    /// </summary>
    std::optional<MissionInfo> ReadMissionInfo(const std::string& path)
    {
        MCPacketFile packetFile;
        MCFitIniFile iniFile;

        if (packetFile.Open(path) != 0 || packetFile.SeekPacket(0) != 0 ||
            iniFile.Open(packetFile, packetFile.GetPacketSize()) != 0 || iniFile.SeekBlock("Multiplayer") != 0 ||
            iniFile.SeekBlock("ResourcePoints") != 0)
        {
            return std::nullopt;
        }

        MissionInfo info;
        uint32_t value = 0;
        const bool team1Missing = iniFile.ReadIdULong("Team1Points", value) != 0;

        if (!team1Missing)
        {
            info.Team1Points = static_cast<int32_t>(value);
        }

        const bool team2Missing = iniFile.ReadIdULong("Team2Points", value) != 0;

        if (!team2Missing)
        {
            info.Team2Points = static_cast<int32_t>(value);
        }

        if (team1Missing || team2Missing)
        {
            // An older file: one figure for both teams.
            uint32_t both = 0;

            if (iniFile.ReadIdULong("numPoints", both) != 0)
            {
                both = 0;
            }

            info.Team1Points = team1Missing ? static_cast<int32_t>(both) : info.Team1Points;
            info.Team2Points = team2Missing ? static_cast<int32_t>(both) : info.Team2Points;
        }

        info.Locked = iniFile.SeekBlock("Lock") == 0;
        iniFile.Close();
        return info;
    }

    /// <summary>Reads the shared wallet from packet zero of a cooperative campaign save.</summary>
    std::optional<int32_t> ReadCampaignResourcePoints(const std::string& path)
    {
        MCPacketFile packetFile;
        MCFitIniFile iniFile;

        if (packetFile.Open(path) != 0 || packetFile.SeekPacket(0) != 0 ||
            iniFile.Open(packetFile, packetFile.GetPacketSize()) != 0 || iniFile.SeekBlock("ResourcePoints") != 0)
        {
            return std::nullopt;
        }

        uint32_t points = 0;
        if (iniFile.ReadIdULong("numPoints", points) != 0)
        {
            return std::nullopt;
        }

        iniFile.Close();
        return static_cast<int32_t>(points);
    }

    /// <summary>Whether a scenario FIT is readable from a loose file or one of the game's FastFiles.</summary>
    bool HasScenarioFit(std::string_view scenario)
    {
        MCFitIniFile file;
        return file.Open(GamePath(MissionPath, scenario, ".fit")) == 0;
    }

    /// <summary>Where the host's side of a configured match is.</summary>
    enum class Step
    {
        Idle,
        AwaitingFiles,
        AwaitingCompanyIdentitySave,
        /// <summary>Started, or gave up: either way the host is not asked again.</summary>
        Finished
    };

    struct FileState
    {
        uint32_t PlayerId = 0;
        std::string Name;
        /// <summary>0 waiting, 1 has the file, 2 does not.</summary>
        int8_t State = 0;
    };

    struct HostMatch
    {
        Step Current = Step::Idle;
        uint32_t Deadline = 0;
        /// <summary>Port diagnostic: when the guests were asked for the file (MCPort::Milliseconds), 0 before.</summary>
        uint32_t InquirySentMs = 0;
        /// <summary>Why the start was given up, for the session screen's notice; empty when it was not.</summary>
        std::string GaveUpWhy;
        /// <summary>The mission file as the guests are asked for it (the same string the session screen sends).</summary>
        std::string Path;
        uint32_t FileFingerprint = 0;
        uint32_t CompanySaveFingerprint = 0;
        bool HostCompanyPrepared = false;
        MPMatchState Match;
        std::vector<FileState> Files;
    };

    HostMatch Pending;

    /// <summary>
    /// Port diagnostic: one line for each step of the host's configured match start, with the milliseconds since the
    /// guests were asked for the file. Session of 2026-11-19 (internet): a guest sat on the session screen for 12 s
    /// before the match began, one resend short of the 15 s give-up, and nothing recorded where the time went.
    /// </summary>
    void LogStartStep(std::string_view step, std::string_view detail = {})
    {
        const uint32_t now = MCPort::Milliseconds();
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP_START;event={};role=host;afterMs={};{}", step,
            Pending.InquirySentMs != 0 ? static_cast<int64_t>(now - Pending.InquirySentMs) : int64_t{-1}, detail));
    }

    void GiveUp(std::string_view why)
    {
        SDL_Log("Match: %.*s; the match is left to the host", static_cast<int>(why.size()), why.data());
        LogStartStep("gave-up", std::format("why={}", why));
        Pending.GaveUpWhy = std::string(why);

        // The guests sit on the same session screen: tell them, so theirs says so too.
        if (const std::shared_ptr<MCMultiPlayer> game = MultiPlayer();
            game != nullptr && game->IsHost && game->SessionManager != nullptr && GameConfiguration.CooperativeCampaign)
        {
            game->SendConfiguredMatchGaveUp();
        }
        // The reason must not be lost: a co-op launch that stops here looks like an ordinary multiplayer session, so
        // it goes into the co-op log as well as the console, and the host is told on screen.
        LogCooperativeCampaignDiagnostic(std::format("Match: co-op configured match stopped: {}", why));
        if (GlobalLog() != nullptr && GlobalLog()->Ticker != nullptr)
        {
            GlobalLog()->Ticker->SetString(std::format("Co-op stopped: {}", why));
        }
        if (GameConfiguration.CooperativeCampaign && GlobalLog() != nullptr && GlobalLog()->MessageDialog != nullptr)
        {
            ShowMenuMessage(std::format("Co-op could not start: {}. The match is left to the host.", why));
        }
        // The host's briefing buttons were locked while the guests took the company save (StartMatch); a start that
        // is given up there left them locked for good, so the host could do nothing but close the game.
        if (Pending.HostCompanyPrepared && GlobalLog() != nullptr && GlobalLog()->BriefingScreen != nullptr)
        {
            GlobalLog()->BriefingScreen->ButtonsLocked = false;
        }
        Pending.Current = Step::Finished;
        Pending.Files.clear();
    }

    /// <summary>The player ids of the session, ascending (the order the ready lights use).</summary>
    std::vector<uint32_t> SortedSessionIds()
    {
        std::vector<uint32_t> ids;

        for (const auto& player : MultiPlayer()->SessionManager->GetPlayers(nullptr))
        {
            ids.push_back(player->Id);
        }

        std::ranges::sort(ids);
        return ids;
    }

    /// <summary>
    /// Puts the players in their team groups and tells this machine its own side: what the session screen's
    /// <c>AssignPlayer</c> does on every machine as the host's join-team messages arrive.
    /// </summary>
    void ApplyTeams(const MPMatchState& match)
    {
        MCMultiPlayer& game = *MultiPlayer();
        MCSessionManager& manager = *game.SessionManager;
        const uint32_t localId = manager.MyPlayer()->Id;

        for (int32_t team = 1; team <= 2; ++team)
        {
            const auto& players = team == 1 ? match.Team1Players : match.Team2Players;
            const uint32_t groupId = team == 1 ? game.InnerSphereGroupID : game.ClanGroupID;

            for (const uint32_t id : players)
            {
                if (id == MPMatchState::NoPlayer)
                {
                    continue;
                }

                manager.AddPlayerToGroup(groupId, id);

                if (id == localId)
                {
                    game.HomeTeam = team == 1 ? 0 : 1;
                    game.HomeTeamGroupID = groupId;
                    game.EnemyTeamGroupID = team == 1 ? game.ClanGroupID : game.InnerSphereGroupID;
                }
            }
        }
    }

    /// <summary>
    /// The one way into the mech bay for a configured match, host and guest alike: the tail of the session screen's
    /// start, without the session screen.
    /// </summary>
    bool EnterMechBay(const std::string& mission, const std::string& scenario, bool cooperativeCampaign,
                      const MPMatchState& match)
    {
        MCMultiPlayer& game = *MultiPlayer();
        game.Match = match;
        game.Cooperative = GameConfiguration.Cooperative;
        game.CooperativeCampaign = cooperativeCampaign;
        ApplyTeams(match);
        GlobalLog()->SetUpPlayerLights(SortedSessionIds());
        game.SessionManager->SendLatencyInfo();
        SoundSystem()->PlayBettySample(0x19);
        GlobalLog()->InitializeMultiplayer();
        if (cooperativeCampaign)
        {
            if (GlobalLog()->LoadCampaign(mission, ".sav", false, true, scenario) != 0)
            {
                SDL_Log("Match: could not load the authoritative campaign save %s", mission.c_str());
                return false;
            }
        }
        else
        {
            if (GlobalLog()->LoadCampaign(mission, ".MPK", false, false) != 0)
            {
                SDL_Log("Match: could not load mission %s", mission.c_str());
                return false;
            }
        }
        GlobalLog()->SetUpBriefingScreen(false);
        return true;
    }

    /// <summary>Every guest has the file: lock the session, tell the guests and go to the mech bay.</summary>
    void StartMatch()
    {
        MCMultiPlayer& game = *MultiPlayer();
        LogStartStep("start-match", std::format("coop={}", GameConfiguration.CooperativeCampaign));
        game.SessionManager->LockSession();
        const MPMatchState& match = Pending.Match;

        GameConfiguration.CampaignUnitOwners.clear();

        if (GameConfiguration.CooperativeCampaign)
        {
            std::vector<const MPGamePlayer*> teamRoster;

            for (const MPGamePlayer& player : GameConfiguration.Roster)
            {
                if (player.Team == 1)
                {
                    teamRoster.push_back(&player);
                }
            }

            std::ranges::sort(teamRoster, {}, [](const MPGamePlayer* player) { return player->Slot; });

            for (const MPCampaignUnitOwnerRequest& request : GameConfiguration.CampaignUnitOwnerRequests)
            {
                const auto owner = std::ranges::find_if(teamRoster, [&](const MPGamePlayer* player)
                                                        { return player->Name == request.PlayerName; });

                if (owner != teamRoster.end())
                {
                    const uint8_t ownerIndex = static_cast<uint8_t>(std::distance(teamRoster.begin(), owner));
                    SDL_Log("Match: campaign force entry %u assigned to %s (team slot order %u)", request.UnitIndex,
                            (*owner)->Name.c_str(), ownerIndex);
                    GameConfiguration.CampaignUnitOwners.push_back(
                        {static_cast<uint16_t>(request.UnitIndex), ownerIndex});
                }
            }
        }

        if (GameConfiguration.CooperativeCampaign && !Pending.HostCompanyPrepared)
        {
            const std::string& mission = GameConfiguration.Mission;
            const std::string& scenario = GameConfiguration.CampaignScenario;

            // The retail PREFS.CFG says easy, and a host that never picked a difficulty played the campaign on it
            // (test session, 2026-11-14: "sent host difficulty=0"). Such a host starts on regular; one that picked
            // a difficulty keeps it. Before the mech bay, so the first announcement to the guests carries it.
            const int32_t difficultyBefore = GameDifficulty;
            if (UseRegularDifficultyUnlessChosen())
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP: host difficulty {} was never picked by the player; the campaign starts on regular (1)",
                    difficultyBefore));
            }

            if (!EnterMechBay(mission, scenario, true, match))
            {
                GiveUp("host could not load its campaign save to prepare authoritative company IDs");
                return;
            }

            GlobalLog()->LogCooperativeCompanyMechIdentities("host-startup-before-save");

            if (MCLogistics::SaveCampaign(mission) != 0)
            {
                GiveUp("host could not save the migrated company IDs before synchronization");
                return;
            }

            Pending.CompanySaveFingerprint = MPGameFileFingerprint(Pending.Path);
            if (Pending.CompanySaveFingerprint == 0)
            {
                GiveUp("host could not verify the migrated company save");
                return;
            }

            Pending.HostCompanyPrepared = true;
            if (GlobalLog()->BriefingScreen != nullptr)
            {
                GlobalLog()->BriefingScreen->ButtonsLocked = true;
            }
            for (FileState& file : Pending.Files)
            {
                file.State = 0;
            }
            Pending.Current = Step::AwaitingCompanyIdentitySave;
            Pending.Deadline = MCPort::Milliseconds() + FileReportTimeoutMs;

            if (Pending.Files.empty())
            {
                StartMatch();
                return;
            }

            if (game.SendCampaignIdentitySave(mission) != 0)
            {
                GiveUp("host could not send the authoritative company save to guests");
                return;
            }
            return;
        }

        MCMPStartMatchMessage header{};
        header.Tagger.Clear();
        header.Header = GuaranteedHeader(MCMPMessageType::StartMatch);
        header.Team1Points = match.Team1Points;
        header.Team2Points = match.Team2Points;
        header.Team1TechBase = match.Team1TechBase;
        header.Team2TechBase = match.Team2TechBase;
        header.Cooperative = GameConfiguration.Cooperative;
        header.CooperativeCampaign = GameConfiguration.CooperativeCampaign;
        header.NumCampaignUnitOwners = static_cast<uint8_t>(GameConfiguration.CampaignUnitOwners.size());

        for (int32_t team = 1; team <= 2; ++team)
        {
            const auto& players = team == 1 ? match.Team1Players : match.Team2Players;

            for (size_t slot = 0; slot < players.size(); ++slot)
            {
                if (players[slot] != MPMatchState::NoPlayer)
                {
                    header.Players[header.NumPlayers++] = {players[slot], static_cast<int8_t>(team),
                                                           static_cast<int8_t>(slot)};
                }
            }
        }

        const std::string& mission = GameConfiguration.Mission;
        const std::string& scenario = GameConfiguration.CampaignScenario;
        std::vector<uint8_t> buffer(sizeof(header) + mission.size() + scenario.size() + 2 +
                                        GameConfiguration.CampaignUnitOwners.size() * 3,
                                    0);
        std::memcpy(buffer.data(), &header, sizeof(header));
        std::ranges::copy(mission, buffer.begin() + sizeof(header));
        if (GameConfiguration.CooperativeCampaign)
        {
            std::ranges::copy(scenario, buffer.begin() + sizeof(header) + mission.size() + 1);
        }

        size_t ownerOffset = sizeof(header) + mission.size() + scenario.size() + 2;

        for (const MPCampaignUnitOwner& owner : GameConfiguration.CampaignUnitOwners)
        {
            buffer[ownerOffset++] = static_cast<uint8_t>(owner.UnitIndex & 0xff);
            buffer[ownerOffset++] = static_cast<uint8_t>(owner.UnitIndex >> 8);
            buffer[ownerOffset++] = owner.OwnerIndex;
        }

        game.SessionManager->SendMessageToGroup(0, buffer);

        if (Pending.HostCompanyPrepared && GlobalLog()->BriefingScreen != nullptr)
        {
            GlobalLog()->BriefingScreen->ButtonsLocked = false;
        }

        Pending.Current = Step::Finished;
        Pending.Files.clear();
        if (!Pending.HostCompanyPrepared)
        {
            EnterMechBay(mission, scenario, GameConfiguration.CooperativeCampaign, match);
        }
    }
}

bool MPGameConfiguration::Validate(std::string& why) const
{
    if (Mission.empty() || Mission.find_first_of("\\/:") != std::string::npos)
    {
        why = "needs a mission's bare name";
        return false;
    }

    if (Roster.empty() || Roster.size() > MCMPStartMatchMessage::MaxMatchPlayers)
    {
        why = "needs 1-6 -slot entries";
        return false;
    }

    std::set<std::pair<int, int>> taken;
    std::set<std::string> names;
    std::array<int, 2> perTeam{};

    for (const MPGamePlayer& player : Roster)
    {
        if ((player.Team != 1 && player.Team != 2) || player.Slot < 0 ||
            static_cast<size_t>(player.Slot) >= MPMatchState::TeamSlots ||
            !taken.insert({player.Team, player.Slot}).second || !names.insert(player.Name).second)
        {
            why = "a -slot entry has a bad team or slot, or repeats a name or slot";
            return false;
        }

        ++perTeam[static_cast<size_t>(player.Team - 1)];
    }

    if (perTeam[0] == 0 || (!Cooperative && perTeam[1] == 0) || (Cooperative && perTeam[1] != 0) ||
        (Cooperative && perTeam[0] > 3))
    {
        why = Cooperative ? "co-op needs 1-3 players on team 1 only" : "needs a player on each team";
        return false;
    }

    if (!CampaignUnitOwnerRequests.empty() && !CooperativeCampaign)
    {
        why = "-unit-owner is only valid with -coop-campaign";
        return false;
    }

    if (CampaignUnitOwnerRequests.size() > std::numeric_limits<uint8_t>::max())
    {
        why = "too many -unit-owner entries";
        return false;
    }

    std::set<uint16_t> assignedUnits;

    for (const MPCampaignUnitOwnerRequest& request : CampaignUnitOwnerRequests)
    {
        const auto player = std::ranges::find_if(Roster, [&](const MPGamePlayer& candidate)
                                                 { return candidate.Name == request.PlayerName; });

        if (request.UnitIndex > std::numeric_limits<uint16_t>::max() ||
            !assignedUnits.insert(static_cast<uint16_t>(request.UnitIndex)).second || player == Roster.end() ||
            player->Team != 1)
        {
            why = "a -unit-owner entry has a repeated/out-of-range unit or names a player outside team 1";
            return false;
        }
    }

    return true;
}

std::vector<uint32_t> MPMatchState::TeamPlayerIds(bool myTeam, uint32_t localId) const
{
    // Team 2 when the local player is on it and myTeam is set, or when it isn't and myTeam is clear.
    const bool onTeam2 = std::ranges::find(Team2Players, localId) != Team2Players.end();
    const auto& players = myTeam == onTeam2 ? Team2Players : Team1Players;
    std::vector<uint32_t> ids;

    for (const uint32_t id : players)
    {
        if (id != NoPlayer)
        {
            ids.push_back(id);
        }
    }

    return ids;
}

namespace
{
    /// <summary>Guest: the host's campaign save question has arrived; the host has said it gave up.</summary>
    bool GuestSawCampaignInquiry = false;
    bool GuestHostGaveUp = false;
}

void MPGuestSawCampaignInquiry()
{
    GuestSawCampaignInquiry = true;
}

void MPGuestHostGaveUp()
{
    GuestHostGaveUp = true;
    LogCooperativeCampaignDiagnostic("MCMP_START;event=host-gave-up-received;role=guest");
}

std::string MPConfiguredMatchNotice()
{
    const std::shared_ptr<MCMultiPlayer> game = MultiPlayer();

    if (game == nullptr || game->SessionManager == nullptr || game->InLogistics || game->InMission)
    {
        return {};
    }

    MCSessionManager& manager = *game->SessionManager;

    if (!manager.IsHost)
    {
        // A guest that joined from the command line: it learns that a co-op start has begun from the host's question.
        if (!LobbyLaunchArgs.Active)
        {
            return {};
        }

        return MPStartNoticeText(GuestHostGaveUp           ? MPStartNoticeKind::GuestFailed
                                 : GuestSawCampaignInquiry ? MPStartNoticeKind::Starting
                                                           : MPStartNoticeKind::GuestWaiting);
    }

    if (!GameConfiguration.Active || !GameConfiguration.CooperativeCampaign)
    {
        return {};
    }

    switch (Pending.Current)
    {
        case Step::Idle:
        {
            std::vector<std::string> missing;
            const auto& players = manager.GetPlayers(nullptr);

            for (const MPGamePlayer& wanted : GameConfiguration.Roster)
            {
                if (std::ranges::none_of(players, [&wanted](const auto& player) { return player->Name == wanted.Name; }))
                {
                    missing.push_back(wanted.Name);
                }
            }

            return missing.empty() ? MPStartNoticeText(MPStartNoticeKind::Starting)
                                   : MPStartNoticeText(MPStartNoticeKind::HostWaiting, MPJoinNames(missing));
        }

        case Step::AwaitingFiles:
        case Step::AwaitingCompanyIdentitySave:
            return MPStartNoticeText(MPStartNoticeKind::Starting);

        default:
            return Pending.GaveUpWhy.empty() ? std::string()
                                             : MPStartNoticeText(MPStartNoticeKind::HostFailed, Pending.GaveUpWhy);
    }
}

void MPBeginConfiguredMatch()
{
    const std::shared_ptr<MCMultiPlayer> game = MultiPlayer();

    if (!GameConfiguration.Active || Pending.Current != Step::Idle || game == nullptr || !game->IsHost ||
        game->SessionManager == nullptr)
    {
        return;
    }

    MCSessionManager& manager = *game->SessionManager;
    const auto& players = manager.GetPlayers(nullptr);

    // Port fix: wait until every other player is in the all-players group. The question below goes to that group, and a
    // guest joins it only after it has its player number and this host's set-up message. Over a VPN the host's screen
    // saw the player in the session and asked half a second to a second before the guest was in the group: the guest
    // was not asked at all, nothing repeated the question, and the host gave up (host logs of 2026-11-19 and 20:
    // "inquiry-sent" with no "file-report", no repeat lines; guest logs: no "inquiry-received"). The start begins on a
    // later refresh of this screen, when the group is complete.
    {
        std::vector<uint32_t> others;

        for (const auto& player : players)
        {
            if (player->Id != manager.MyPlayer()->Id && player->Id != manager.ServerID)
            {
                others.push_back(player->Id);
            }
        }

        const std::shared_ptr<MCFidpGroup> everyone = manager.GetGroup(game->AllPlayerGroupID);
        const std::vector<uint32_t> notYet =
            MPPlayersNotInGroup(others, everyone != nullptr ? std::span<const uint32_t>(everyone->Players)
                                                             : std::span<const uint32_t>());

        if (!notYet.empty())
        {
            static uint32_t lastLogged = 0;
            const uint32_t now = MCPort::Milliseconds();

            if (lastLogged == 0 || now - lastLogged >= 2000)
            {
                lastLogged = now;
                std::string names;

                for (const uint32_t id : notYet)
                {
                    const std::shared_ptr<MCFidpPlayer> player = manager.GetPlayer(id);
                    names += (names.empty() ? "" : ",") + (player != nullptr ? player->Name : std::to_string(id));
                }

                LogStartStep("waiting-for-group", std::format("players={};groupFound={}", names, everyone != nullptr));
            }

            return;
        }
    }

    MPMatchState match;

    // Each rostered player's id, by the name it joined with; the session must hold exactly the roster (a player on no
    // team would be left out of the mech bay).
    for (const MPGamePlayer& wanted : GameConfiguration.Roster)
    {
        const auto found =
            std::ranges::find_if(players, [&wanted](const auto& player) { return player->Name == wanted.Name; });

        if (found == players.end())
        {
            GiveUp(std::format("{} is not in the session", wanted.Name));
            return;
        }

        (wanted.Team == 1 ? match.Team1Players : match.Team2Players)[static_cast<size_t>(wanted.Slot)] = (*found)->Id;
    }

    if (players.size() != GameConfiguration.Roster.size())
    {
        GiveUp("the session has players the roster does not name");
        return;
    }

    // The host's own file first: a missing one is fatal to the mission loader, and here it is only a message.
    const std::string missionExtension = GameConfiguration.CooperativeCampaign ? ".sav" : ".mpk";
    Pending.Path = GamePath(SavePath, GameConfiguration.Mission, missionExtension);

    if (!FileExists(Pending.Path))
    {
        GiveUp(std::format("the mission file {} is not on the host", Pending.Path));
        return;
    }

    if (GameConfiguration.CooperativeCampaign)
    {
        // "auto" is resolved from the save when it is loaded (the mission the save is at), so there is no FIT to check yet.
        if (GameConfiguration.CampaignScenario.empty() ||
            GameConfiguration.CampaignScenario.find_first_of("\\/:") != std::string::npos ||
            (!MCIEquals(GameConfiguration.CampaignScenario, "auto") && !HasScenarioFit(GameConfiguration.CampaignScenario)))
        {
            GiveUp("the campaign scenario FIT is missing or has a bad name");
            return;
        }
    }
    else
    {
        const std::optional<MissionInfo> info = ReadMissionInfo(Pending.Path);

        if (!info.has_value())
        {
            GiveUp(std::format("the mission file {} can't be read", Pending.Path));
            return;
        }
    }

    // The mission's points are a team's pool, shared out among its players when the mission loads, so a figure for
    // each player is multiplied up by the team's size. A locked mission keeps its own points and tech bases.
    auto teamSize = [](const std::array<uint32_t, MPMatchState::TeamSlots>& team)
    {
        return static_cast<int32_t>(
            std::ranges::count_if(team, [](uint32_t id) { return id != MPMatchState::NoPlayer; }));
    };

    match.Team1Points = 0;
    match.Team2Points = 0;
    match.Team1TechBase = 1;
    match.Team2TechBase = -1;

    const std::optional<MissionInfo> info =
        GameConfiguration.CooperativeCampaign ? std::nullopt : ReadMissionInfo(Pending.Path);

    if (info.has_value())
    {
        match.Team1Points = info->Team1Points;
        match.Team2Points = info->Team2Points;

        if (info->Locked)
        {
            SDL_Log("Match: %s is a locked mission; its own points and tech bases are kept",
                    GameConfiguration.Mission.c_str());
        }
        else
        {
            if (GameConfiguration.Team1RpPerPlayer >= 0)
            {
                match.Team1Points = GameConfiguration.Team1RpPerPlayer * teamSize(match.Team1Players);
            }

            if (GameConfiguration.Team2RpPerPlayer >= 0)
            {
                match.Team2Points = GameConfiguration.Team2RpPerPlayer * teamSize(match.Team2Players);
            }

            if (GameConfiguration.Team1TechBase != 0)
            {
                match.Team1TechBase = GameConfiguration.Team1TechBase;
            }

            if (GameConfiguration.Team2TechBase != 0)
            {
                match.Team2TechBase = GameConfiguration.Team2TechBase;
            }
        }
    }

    if (GameConfiguration.CooperativeCampaign)
    {
        // The host may name the opening shared wallet with -team1rp (a test launch option: the campaign save's own
        // balance is only 5000 RP in the first mission); otherwise it is the save's balance. The campaign wallet is
        // shared by the whole squad, so the value is the wallet itself, not a per-player amount.
        if (GameConfiguration.Team1RpPerPlayer >= 0)
        {
            match.Team1Points = GameConfiguration.Team1RpPerPlayer;
        }
        else
        {
            const std::optional<int32_t> campaignPoints = ReadCampaignResourcePoints(Pending.Path);

            if (!campaignPoints.has_value())
            {
                GiveUp("the cooperative campaign save has no readable resource balance");
                return;
            }

            // The existing start-match packet carries the host's complete squad wallet to every peer.
            match.Team1Points = *campaignPoints;
        }
    }

    Pending.Match = match;
    Pending.Files.clear();
    Pending.FileFingerprint = MPGameFileFingerprint(Pending.Path);
    if (Pending.FileFingerprint == 0)
    {
        GiveUp("the host could not fingerprint its campaign save or mission file");
        return;
    }

    // Every other machine says whether it has the file (the server and the host have it already).
    for (const auto& player : players)
    {
        if (player->Id != manager.MyPlayer()->Id && player->Id != manager.ServerID)
        {
            Pending.Files.push_back({player->Id, player->Name, 0});
        }
    }

    if (Pending.Files.empty())
    {
        StartMatch();
        return;
    }

    Pending.Current = Step::AwaitingFiles;
    Pending.Deadline = MCPort::Milliseconds() + FileReportTimeoutMs;
    Pending.InquirySentMs = MCPort::Milliseconds();
    game->SendFileInquiry(Pending.Path);

    // Who was asked, and whether the session layer has numbered each one yet: a guaranteed message is not sent to a
    // player without a number, and a guest drops one that reaches it before it has its own.
    std::string asked;

    for (const FileState& file : Pending.Files)
    {
        const std::shared_ptr<MCFidpPlayer> player = manager.GetPlayer(file.PlayerId);
        asked += std::format("{}{}(numbered={},number={})", asked.empty() ? "" : ",", file.Name,
                             player != nullptr && player->HasPlayerNumber,
                             player != nullptr ? player->PlayerNumber : -1);
    }

    LogStartStep("inquiry-sent", std::format("timeoutMs={};guests={}", FileReportTimeoutMs, asked));
}

void MPPollConfiguredMatch()
{
    if (Pending.Current == Step::AwaitingFiles && MCPort::Milliseconds() > Pending.Deadline)
    {
        std::vector<std::string> silent;

        for (const FileState& file : Pending.Files)
        {
            if (file.State == 0)
            {
                silent.push_back(file.Name);
            }
        }

        GiveUp(std::format("{} did not answer in time", silent.empty() ? std::string("a guest") : MPJoinNames(silent)));
    }
    else if (Pending.Current == Step::AwaitingCompanyIdentitySave && MCPort::Milliseconds() > Pending.Deadline)
    {
        GiveUp("a guest did not verify the host's complete company identity save; co-op was not started");
    }
}

void MPConfiguredMatchPlayerLeft(uint32_t playerId)
{
    if (Pending.Current != Step::AwaitingFiles && Pending.Current != Step::AwaitingCompanyIdentitySave)
    {
        return;
    }

    // Only a guest whose answer is still waited for: without this its answer was waited for until the deadline.
    const auto waitedFor = std::ranges::find_if(
        Pending.Files, [playerId](const FileState& file) { return file.PlayerId == playerId && file.State == 0; });

    if (waitedFor == Pending.Files.end())
    {
        return;
    }

    // A copy: GiveUp clears the list the name lives in.
    const std::string name = waitedFor->Name;
    GiveUp(std::format("{} left before the match started", name));
}

bool MPConfiguredMatchFileReport(uint32_t playerId, uint32_t fileFingerprint)
{
    if (Pending.Current != Step::AwaitingFiles)
    {
        return false;
    }

    for (FileState& file : Pending.Files)
    {
        if (file.PlayerId == playerId)
        {
            LogStartStep("file-report", std::format("player={};sameFile={}", file.Name,
                                                    fileFingerprint == Pending.FileFingerprint));

            if (GameConfiguration.CooperativeCampaign)
            {
                file.State = 1; // The host replaces this local save with the authoritative full company save.
                if (fileFingerprint != Pending.FileFingerprint)
                {
                    SDL_Log("Match: %s has a different local save; host will replace it before co-op starts",
                            file.Name.c_str());
                }
            }
            else
            {
                file.State = fileFingerprint != 0 && fileFingerprint == Pending.FileFingerprint ? 1 : 2;
            }
        }
    }

    std::string missing;
    bool waiting = false;

    for (const FileState& file : Pending.Files)
    {
        waiting = waiting || file.State == 0;

        if (file.State == 2)
        {
            missing += (missing.empty() ? "" : ", ") + file.Name;
        }
    }

    if (!missing.empty())
    {
        GiveUp(std::format("{} have a missing or mismatched campaign save/mission file", missing));
    }
    else if (!waiting)
    {
        StartMatch();
    }

    return true;
}

bool MPConfiguredMatchIdentitySaveReport(uint32_t playerId, uint32_t fingerprint, bool accepted)
{
    if (Pending.Current != Step::AwaitingCompanyIdentitySave)
    {
        return false;
    }

    for (FileState& file : Pending.Files)
    {
        if (file.PlayerId == playerId)
        {
            file.State = accepted && fingerprint == Pending.CompanySaveFingerprint ? 1 : 2;
            if (file.State == 2)
            {
                GiveUp(std::format("{} could not verify the host's authoritative company IDs; co-op was not started",
                                   file.Name));
                return true;
            }
            SDL_Log("Match: %s verified host company save fingerprint %08x", file.Name.c_str(),
                    static_cast<unsigned int>(fingerprint));
        }
    }

    if (std::ranges::all_of(Pending.Files, [](const FileState& file) { return file.State == 1; }))
    {
        StartMatch();
    }
    return true;
}

uint32_t MPGameFileFingerprint(std::string_view fileName)
{
    MCFile file;
    if (file.Open(fileName) != 0)
    {
        return 0;
    }

    std::vector<uint8_t> contents(file.GetLength());
    file.Read(contents);
    file.Close();

    // FNV-1a over the complete file catches same-name saves with differing campaign state without adding packet size.
    uint32_t hash = 2166136261u;
    for (const uint8_t byte : contents)
    {
        hash = (hash ^ byte) * 16777619u;
    }
    return hash == 0 ? 1 : hash;
}

void MPHandleStartMatch(uint32_t fromId, std::span<const uint8_t> message)
{
    const std::shared_ptr<MCMultiPlayer> game = MultiPlayer();

    auto drop = [fromId](std::string_view why)
    { SDL_Log("Match: dropped a start-match from player %u: %.*s", fromId, static_cast<int>(why.size()), why.data()); };

    if (game == nullptr || game->SessionManager == nullptr || GlobalLog() == nullptr)
    {
        return;
    }

    // The host sends it once, to players still waiting; one already in logistics or a mission has no use for it.
    if (game->IsHost || game->InLogistics || game->InMission)
    {
        drop("not a guest waiting to start");
        return;
    }

    if (message.size() < sizeof(MCMPStartMatchMessage))
    {
        drop("too short");
        return;
    }

    const auto start = ReadLinkupMessage<MCMPStartMatchMessage>(message);
    LogCooperativeCampaignDiagnostic(std::format("MCMP_START;event=start-match-received;role=guest;from={};coop={}",
                                                  fromId, start.CooperativeCampaign != 0));
    const std::string_view missionText = MessageText(message, sizeof(MCMPStartMatchMessage));
    const size_t missionEnd = sizeof(MCMPStartMatchMessage) + missionText.size() + 1;
    const std::string_view scenarioText = start.CooperativeCampaign && missionEnd <= message.size()
                                             ? MessageText(message, missionEnd)
                                             : std::string_view{};
    const std::string mission(missionText);
    const std::string scenario(scenarioText);
    std::vector<MPCampaignUnitOwner> campaignOwners;
    const size_t ownerOffset = missionEnd + scenarioText.size() + 1;
    const size_t ownerBytes = static_cast<size_t>(start.NumCampaignUnitOwners) * 3;

    if (start.Cooperative > 1 || start.CooperativeCampaign > 1)
    {
        drop("invalid cooperative mode flags");
        return;
    }

    if (!start.CooperativeCampaign && start.NumCampaignUnitOwners != 0)
    {
        drop("unit-owner entries in a non-campaign match");
        return;
    }

    if (ownerOffset > message.size() || ownerBytes > message.size() - ownerOffset)
    {
        drop("short campaign unit-owner list");
        return;
    }

    for (size_t index = 0; index < start.NumCampaignUnitOwners; ++index)
    {
        const size_t offset = ownerOffset + index * 3;
        campaignOwners.push_back({static_cast<uint16_t>(message[offset] | (message[offset + 1] << 8)),
                                  message[offset + 2]});
    }

    // The host sends the mission's bare name (LoadCampaign adds the folder and extension), as the session screen's
    // start does.
    if (mission.empty() || !MCFileSystem::IsContainedPath(mission) || mission.find_first_of("\\/") != std::string::npos ||
        (start.CooperativeCampaign &&
         (scenario.empty() || !MCFileSystem::IsContainedPath(scenario) ||
          scenario.find_first_of("\\/") != std::string::npos ||
          !HasScenarioFit(scenario))))
    {
        drop("a mission outside the game's folders");
        return;
    }

    if (start.CooperativeCampaign)
    {
        const std::string authoritativeSavePath = GamePath(SavePath, mission, ".sav");
        if (!game->CooperativeCampaignIdentitySaveReceived || game->CooperativeCampaignIdentitySaveName != mission ||
            game->CooperativeCampaignIdentitySaveFingerprint == 0 ||
            MPGameFileFingerprint(authoritativeSavePath) != game->CooperativeCampaignIdentitySaveFingerprint)
        {
            drop("the complete host company identity save was not received and verified");
            return;
        }
    }

    if (start.NumPlayers == 0 || start.NumPlayers > MCMPStartMatchMessage::MaxMatchPlayers ||
        (start.Team1TechBase != 1 && start.Team1TechBase != -1) ||
        (start.Team2TechBase != 1 && start.Team2TechBase != -1) || start.Team1Points < 0 || start.Team2Points < 0)
    {
        drop("bad settings");
        return;
    }

    MPMatchState match;
    match.Team1Points = start.Team1Points;
    match.Team2Points = start.Team2Points;
    match.Team1TechBase = start.Team1TechBase;
    match.Team2TechBase = start.Team2TechBase;
    const uint32_t localId = game->SessionManager->MyPlayer()->Id;
    bool localPlaced = false;

    for (size_t index = 0; index < start.NumPlayers; ++index)
    {
        const MCMPMatchPlayer& player = start.Players[index];
        auto& team = player.Team == 1 ? match.Team1Players : match.Team2Players;

        if ((player.Team != 1 && player.Team != 2) || player.Slot < 0 ||
            static_cast<size_t>(player.Slot) >= MPMatchState::TeamSlots ||
            team[static_cast<size_t>(player.Slot)] != MPMatchState::NoPlayer ||
            game->SessionManager->GetPlayer(player.PlayerID) == nullptr)
        {
            drop("a bad or repeated player, team or slot");
            return;
        }

        team[static_cast<size_t>(player.Slot)] = player.PlayerID;
        localPlaced = localPlaced || player.PlayerID == localId;
    }

    if (!localPlaced)
    {
        drop("this player is on no team");
        return;
    }

    const size_t homePlayerCount = static_cast<size_t>(std::ranges::count_if(
        match.Team1Players, [](uint32_t id) { return id != MPMatchState::NoPlayer; }));
    std::set<uint16_t> assignedUnits;

    for (const MPCampaignUnitOwner& owner : campaignOwners)
    {
        if (owner.OwnerIndex >= homePlayerCount || !assignedUnits.insert(owner.UnitIndex).second)
        {
            drop("bad or repeated campaign unit-owner entry");
            return;
        }
    }

    GameConfiguration.Cooperative = start.Cooperative != 0;
    GameConfiguration.CooperativeCampaign = start.CooperativeCampaign != 0;
    GameConfiguration.Mission = mission;
    GameConfiguration.CampaignScenario = scenario;
    GameConfiguration.CampaignUnitOwners = std::move(campaignOwners);
    if (!EnterMechBay(mission, scenario, start.CooperativeCampaign != 0, match))
    {
        drop("the authoritative campaign save could not be loaded");
        return;
    }
    if (start.CooperativeCampaign)
    {
        GlobalLog()->LogCooperativeCompanyMechIdentities("guest-startup-after-load");
    }
}
