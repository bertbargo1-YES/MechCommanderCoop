#pragma once

// Port: a multiplayer match whose settings are all known before anyone connects (a launcher's command line, a script).
// The ready room, the map selector and the wait for the mission's settings exist only to collect these values, so a
// configured match skips them: "Waiting for Players" goes straight to the mech bay.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

/// <summary>A player a launcher placed on a team: the name it launches with (-player), the team and the slot.</summary>
struct MPGamePlayer
{
    std::string Name;
    /// <summary>1 or 2.</summary>
    int8_t Team = 1;
    /// <summary>0 to 2 (the slot also decides which drop zones the player gets).</summary>
    int8_t Slot = 0;
};

/// <summary>Assigns one campaign force entry (mechs first, then vehicles) to a teammate's team-slot order.</summary>
struct MPCampaignUnitOwner
{
    uint16_t UnitIndex = 0;
    uint8_t OwnerIndex = 0;
};

/// <summary>A host's command-line request to assign a campaign force entry by player name.</summary>
struct MPCampaignUnitOwnerRequest
{
    uint32_t UnitIndex = 0;
    std::string PlayerName;
};

/// <summary>
/// Everything the ready room, the map selector and the settings wait would have collected. Fill it in (the host's
/// command line does: -matchmap, -team1rp, -team2rp, -team1tech, -team2tech, -slot) and the host starts the match with
/// <see cref="MPBeginConfiguredMatch"/> once every rostered player has joined.
/// </summary>
struct MPGameConfiguration
{
    bool Active = false;
    /// <summary>Lets a configured match put every human on one team and leave the other team to mission AI.</summary>
    bool Cooperative = false;
    /// <summary>Loads a local campaign save and launches one of its campaign FIT scenarios cooperatively.</summary>
    bool CooperativeCampaign = false;
    /// <summary>The mission's file name, without folder or extension.</summary>
    std::string Mission;
    /// <summary>The campaign scenario FIT basename when CooperativeCampaign is set.</summary>
    std::string CampaignScenario;
    /// <summary>Host-only requests from -unit-owner; guests receive their resolved slot assignments in StartMatch.</summary>
    std::vector<MPCampaignUnitOwnerRequest> CampaignUnitOwnerRequests;
    /// <summary>Resolved per-force owner overrides shared by all peers in a cooperative campaign.</summary>
    std::vector<MPCampaignUnitOwner> CampaignUnitOwners;
    /// <summary>Resource points for each player of team 1 and team 2; -1 keeps the mission file's.</summary>
    int32_t Team1RpPerPlayer = -1;
    int32_t Team2RpPerPlayer = -1;
    /// <summary>
    /// Test launch option -maxtonnage: the cooperative campaign's shared drop weight in tons, replacing the mission
    /// file's MaxTonnage. It is read on every client (give it to the host and the guests alike); -1 keeps the mission's.
    /// </summary>
    int32_t CampaignMaxTonnage = -1;
    /// <summary>1 Inner Sphere, -1 Clan, 0 keeps the mission's.</summary>
    int8_t Team1TechBase = 0;
    int8_t Team2TechBase = 0;
    std::vector<MPGamePlayer> Roster;

    /// <summary>Whether the configuration can be run, or why not (<paramref name="why"/>).</summary>
    [[nodiscard]] bool Validate(std::string& why) const;
};

extern MPGameConfiguration GameConfiguration;

/// <summary>
/// What the mech bay needs of a match: who is on each team, the tech bases and each team's resource point pool. The
/// session screen fills it as the match starts (<see cref="MCSessionScreen::PublishMatchState"/>); a configured match
/// fills it from the configuration. Nothing reads the session screen's widgets after this.
/// </summary>
struct MPMatchState
{
    static constexpr size_t TeamSlots = 3;
    static constexpr uint32_t NoPlayer = 0xffffffff;

    std::array<uint32_t, TeamSlots> Team1Players = {NoPlayer, NoPlayer, NoPlayer};
    std::array<uint32_t, TeamSlots> Team2Players = {NoPlayer, NoPlayer, NoPlayer};
    /// <summary>1 Inner Sphere, -1 Clan.</summary>
    int8_t Team1TechBase = 1;
    int8_t Team2TechBase = -1;
    /// <summary>A team's pool, shared out among its players when the mission loads.</summary>
    int32_t Team1Points = 0;
    int32_t Team2Points = 0;

    /// <summary>
    /// The ids of the players on the local player's team (<paramref name="myTeam"/>) or the other, by slot.
    /// </summary>
    [[nodiscard]] std::vector<uint32_t> TeamPlayerIds(bool myTeam, uint32_t localId) const;
};

/// <summary>
/// Host: every player the roster names has joined. Checks the roster against the session and the mission against every
/// machine, then sends the match to the guests and enters the mech bay. A problem is logged and the host is left on the
/// "Waiting for Players" screen to carry on by hand.
/// </summary>
void MPBeginConfiguredMatch();

/// <summary>
/// Host: gives up on guests that never confirm the mission file or the company save. Called as the waiting screen
/// refreshes and from the session's frame callback, so the deadline also runs out once the host has left that screen
/// for the mech bay.
/// </summary>
void MPPollConfiguredMatch();

/// <summary>
/// Port (user request, 2026-11-20): what the session screen says above its player list while a command-line (co-op)
/// match is being set up. Both machines show the plain multiplayer session screen until the host has checked the save
/// with every guest; in the internet session of 2026-11-19 that took 12 s, it was taken for the PvP lobby, and the
/// guest closed the game as the match was starting.
/// </summary>
enum class MPStartNoticeKind
{
    None,
    /// <summary>Host: a player named on its command line has not joined yet (the detail names who).</summary>
    HostWaiting,
    /// <summary>Guest: in the session, and the host has not begun the start.</summary>
    GuestWaiting,
    /// <summary>Host and guest: the host is checking the save with the guests.</summary>
    Starting,
    /// <summary>Host: the start was given up (the detail says why).</summary>
    HostFailed,
    /// <summary>Guest: the host said it gave the start up.</summary>
    GuestFailed
};

/// <summary>The session screen's notice for <paramref name="kind"/>; empty for none.</summary>
inline std::string MPStartNoticeText(MPStartNoticeKind kind, std::string_view detail = {})
{
    switch (kind)
    {
        case MPStartNoticeKind::HostWaiting:
            return std::format("Co-op campaign: waiting for {} to join", detail);
        case MPStartNoticeKind::GuestWaiting:
            return "Joined the host's game: waiting for the host to start. Don't close the game.";
        case MPStartNoticeKind::Starting:
            return "Starting the co-op campaign. This can take up to 30 seconds. Don't close the game.";
        case MPStartNoticeKind::HostFailed:
            return std::format("Co-op could not start: {}. Close the game and host again.", detail);
        case MPStartNoticeKind::GuestFailed:
            return "The host could not start co-op. Close the game and join again.";
        default:
            return {};
    }
}

/// <summary>
/// The names of a list joined for a sentence: "Alice", "Alice and Carol", "Alice, Carol and Dave".
/// </summary>
inline std::string MPJoinNames(std::span<const std::string> names)
{
    std::string joined;

    for (size_t i = 0; i < names.size(); ++i)
    {
        joined += i == 0 ? "" : (i + 1 == names.size() ? " and " : ", ");
        joined += names[i];
    }

    return joined;
}

/// <summary>
/// The players of <paramref name="wanted"/> that are not yet in <paramref name="members"/> (ids). The host asks the
/// guests about the save through the all-players group, which a guest joins only after it has its player number and
/// the host's set-up message; a guest that has joined the session but not yet the group was simply not asked, the
/// question was never repeated, and the host gave up after its wait (sessions of 2026-11-19 and 20 over a VPN: seven of
/// nine starts). The host now begins the start once this is empty.
/// </summary>
inline std::vector<uint32_t> MPPlayersNotInGroup(std::span<const uint32_t> wanted, std::span<const uint32_t> members)
{
    std::vector<uint32_t> missing;

    for (const uint32_t id : wanted)
    {
        if (std::ranges::find(members, id) == members.end())
        {
            missing.push_back(id);
        }
    }

    return missing;
}

/// <summary>The notice the session screen shows on this machine now (see MPStartNoticeKind); empty for none.</summary>
std::string MPConfiguredMatchNotice();
/// <summary>Guest: the host's question about a campaign save has arrived, so the co-op start has begun.</summary>
void MPGuestSawCampaignInquiry();
/// <summary>Guest: the host said it gave the co-op start up.</summary>
void MPGuestHostGaveUp();

/// <summary>
/// Host: player <paramref name="playerId"/> left the session. When the match is still waiting for that player's answer
/// (the mission file or the company save), the start is given up at once and the host is told who left.
/// </summary>
void MPConfiguredMatchPlayerLeft(uint32_t playerId);

/// <summary>
/// A guest's (or the host's own) report of whether it has the mission file. Returns true when a configured match was
/// waiting for it (the session screen then ignores it).
/// </summary>
bool MPConfiguredMatchFileReport(uint32_t playerId, uint32_t fileFingerprint);
/// <summary>Host: records a guest's verified application of the complete startup company save.</summary>
bool MPConfiguredMatchIdentitySaveReport(uint32_t playerId, uint32_t fingerprint, bool accepted);
/// <summary>FNV-1a fingerprint of a game file, used to compare configured campaign starts across peers.</summary>
uint32_t MPGameFileFingerprint(std::string_view fileName);

/// <summary>
/// Guest: the host's start-match message (see <c>MCMPStartMatchMessage</c>): takes the teams, tech bases and points,
/// and enters the mech bay.
/// </summary>
void MPHandleStartMatch(uint32_t fromId, std::span<const uint8_t> message);
