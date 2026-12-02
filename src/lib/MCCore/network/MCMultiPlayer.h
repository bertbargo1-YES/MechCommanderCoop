#pragma once

// Original source: mcx\network\multplyr.cpp: the game's side of multiplayer. MultiPlayer owns the SessionManager
// (linkup), keeps the rosters of movers and turrets that are synchronised, queues the "chunks" (packed 32-bit records
// of moves, weapon fire, hits, status and world events) and sends them at fixed frequencies; the handlers in
// MCMultiPlayerHandlers apply the messages the other machines send.
//
// Port: SessionManager runs over platform/MCDirectPlay (TCP/UDP) instead of DirectPlay. MultiPlayer() stays null in a
// single-player game, as MPlayer did in the original. The chunk classes that single-player code also uses live with
// their objects: MoveChunk (ai/MCMoveChunk.h), StatusChunk (object/MCStatusChunk.h), WeaponFireChunk and
// WeaponHitChunk (object/MCWeaponFireChunk.h, object/MCWeaponHitChunk.h), ArtilleryChunk (object/MCArtilleryChunk.h).

#include "linkup/MCSessionManager.h"
#include "network/MCCoopUnitTransfer.h"
#include "network/MCMPGameConfiguration.h"
#include "network/MCMultiPlayerMessages.h"
#include "network/MCWorldStateChunk.h"
#include "object/MCWeaponHitChunk.h"
#include "object/MCWeaponShotInfo.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <string_view>
#include <limits>
#include <map>
#include <span>
#include <unordered_map>
#include <unordered_set>

class MCFidpMessage;
class MCFitIniFile;
class MCGameObject;
class MCBattleMech;
class MCMechWarrior;
class MCMover;
class MCMoverGroup;
class MCTacticalOrder;
class MCTurret;
class MCVector3D;

/// <summary>Reassembly state for one reliable co-op campaign unit profile transfer.</summary>
struct MCCampaignUnitProfileTransfer
{
    uint16_t UnitIndex = 0;
    uint8_t IsMech = 0;
    uint8_t Rejected = 0;
    int32_t SharedResourcePoints = 0;
    uint32_t CampaignRevision = 0;
    uint16_t ProfileSize = 0;
    std::vector<uint8_t> Profile;
    std::vector<uint8_t> ReceivedBytes;
    size_t ReceivedSize = 0;
};

/// <summary>Reassembly state for one reliable co-op campaign salvage snapshot.</summary>
struct MCCampaignMechSalvageTransfer
{
    uint32_t TotalSize = 0;
    std::vector<uint8_t> Snapshot;
    std::vector<uint8_t> ReceivedBytes;
    size_t ReceivedSize = 0;
};

/// <summary>A pilot's host-authoritative post-mission state, queued until the guest builds its results card.</summary>
struct MCCampaignPilotResultsState
{
    uint8_t Rank = 0;
    std::array<float, 4> SkillRanks{};
    std::array<float, 4> SkillPoints{};
};

/// <summary>The game's DirectPlay application GUID.</summary>
inline constexpr _GUID MultiPlayerAppGuid{0x09608800, 0x4815, 0x11d2, {0x92, 0xd2, 0x00, 0x60, 0x97, 0x3c, 0xfb, 0x2c}};

/// <summary>Whether a multiplayer game is set up by a lobby (SetupLobbyGame).</summary>
extern bool IsMPlayerGame;
/// <summary>Consecutive "session lost" system messages during a mission's start-up; over 10 ends the game.</summary>
extern int32_t BadSessionCounter;
/// <summary>The number of players in a LAN game (1 outside multiplayer).</summary>
extern int32_t NumLanPlayers;
/// <summary>The connection type of the last game, kept for the next session screen.</summary>
extern MCNetProtocol LastConnectionType;
/// <summary>The multiplayer game speed factor ("WarpFactor" of the Multiplayer block), used by mech and vehicle moves.</summary>
extern float WarpFactor;
/// <summary>
/// Port: the command line's <c>-coop-test-commands</c>. Without it the host-only test commands of a cooperative
/// campaign mission do nothing (see <see cref="MCMultiPlayer::HostTestCommandsEnabled"/>); the launchers given to
/// players do not pass it.
/// </summary>
extern bool CooperativeTestCommandsOn;
/// <summary>
/// Port: the command line's <c>-coop-base-dropzones</c> (the host launcher's "base game drop zones" choice). The host
/// of a cooperative campaign then offers only the drop slots each mission had in single player, at the mission's own
/// zones, and any player may fill any free one (see <see cref="MCMultiPlayer::BaseDropZones"/>).
/// </summary>
extern bool CooperativeBaseDropZonesOn;
/// <summary>
/// Port: the command line's <c>-coop-enemy-player-strikes</c> (the host launcher's choice): the mission's own scripted
/// Clan airstrikes come as the players' artillery, as co-op did before package 0.2.1.460 (see
/// <see cref="MCMultiPlayer::EnemyUsesPlayerStrikes"/>).
/// </summary>
extern bool CooperativeEnemyPlayerStrikesOn;

/// <summary>A player's DPID and the team it joined (MultiPlayer::PlayerTeams).</summary>
struct MCMPPlayerTeam
{
    uint32_t PlayerID = 0;
    int32_t Team = 0;
};

/// <summary>
/// Cooperative campaign exit zones for withdrawing units. The original removes a unit with the withdraw flag once it
/// is off the map or off this machine's camera view; in a host-authoritative co-op game only the host's camera would
/// count. For a mission listed here a withdrawing unit is instead withdrawn when it reaches one of the mission's exit
/// zones (or leaves the map), and a unit that is destroyed anywhere else counts as destroyed, whatever its withdraw
/// flag. The zones are the points the mission's own convoy scripts send their units to before the Withdraw order.
/// </summary>
namespace MCCoopWithdrawal
{
    /// <summary>An exit point in world coordinates and how close a unit has to be to count as having reached it.</summary>
    struct Zone
    {
        float X = 0.0f;
        float Y = 0.0f;
        float Radius = 0.0f;
    };

    /// <summary>How near an exit point a withdrawing unit must be (world units; 400 is 80 m at 0.2 m per unit).</summary>
    inline constexpr float ExitRadius = 400.0f;

    /// <summary>MIS0402 "Nets &amp; Fishes": the six exits m0402con1-con6 send the Ordnance Trucks to before they withdraw.</summary>
    inline constexpr std::array<Zone, 6> Mis0402Zones{{{-3551.0f, -3954.0f, ExitRadius},
                                                         {-650.0f, -6511.0f, ExitRadius},
                                                         {4127.0f, -3119.0f, ExitRadius},
                                                         {6575.0f, -914.0f, ExitRadius},
                                                         {3969.0f, 3452.0f, ExitRadius},
                                                         {1481.0f, 6080.0f, ExitRadius}}};

    /// <summary>
    /// MIS0203: the Ordnance convoy (<c>m0203t</c>, <c>tr</c>, <c>tas</c>) follows its authored path to the east edge,
    /// ending at (10364, 570), then withdraws; <c>m0203t2</c>'s path ends at (10700, 570).
    /// </summary>
    inline constexpr std::array<Zone, 2> Mis0203Zones{{{10364.0f, 570.0f, ExitRadius}, {10700.0f, 570.0f, ExitRadius}}};

    /// <summary>
    /// MIS0405: the scouts and groups 2 to 4 withdraw at (-1860, 9526) (a <c>MoveTo</c>, and the end of group 2's
    /// path); group 4's two paths end at (-10165, 1237), where it also withdraws.
    /// </summary>
    inline constexpr std::array<Zone, 2> Mis0405Zones{{{-1860.0f, 9526.0f, ExitRadius}, {-10165.0f, 1237.0f, ExitRadius}}};

    /// <summary>
    /// MCX0202 "convoy" and "convoy2" (the Clan supply convoys): both follow the twelve-point path <c>Convoy</c>, whose
    /// last point is (-6594, -941), then Withdraw; when the path fails they MoveTo the same point before Withdraw.
    /// </summary>
    inline constexpr std::array<Zone, 1> Mcx0202Zones{{{-6594.0f, -941.0f, ExitRadius}}};

    /// <summary>
    /// MCX0204: the Clan limousine (<c>mx0204Limo</c>, the "Capture APC" objective's vehicle; a withdrawn limousine fails
    /// the objective) follows <c>GoEast</c> (ending at (1588, 5960)) or <c>Gowest</c> (ending at (-3684, 3860)), then
    /// withdraws.
    /// </summary>
    inline constexpr std::array<Zone, 2> Mcx0204Zones{{{1588.0f, 5960.0f, ExitRadius}, {-3684.0f, 3860.0f, ExitRadius}}};

    /// <summary>Whether two scenario names match, ignoring case.</summary>
    inline bool SameMission(std::string_view a, std::string_view b)
    {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y)
                                                  { return std::tolower(static_cast<unsigned char>(x)) ==
                                                           std::tolower(static_cast<unsigned char>(y)); });
    }

    /// <summary>The exit zones of <paramref name="mission"/>, empty when the mission has none (the original rule applies).</summary>
    inline std::span<const Zone> ZonesFor(std::string_view mission)
    {
        if (SameMission(mission, "MIS0402"))
        {
            return Mis0402Zones;
        }

        if (SameMission(mission, "MIS0203"))
        {
            return Mis0203Zones;
        }

        if (SameMission(mission, "MIS0405"))
        {
            return Mis0405Zones;
        }

        if (SameMission(mission, "MCX0202"))
        {
            return Mcx0202Zones;
        }

        if (SameMission(mission, "MCX0204"))
        {
            return Mcx0204Zones;
        }

        return {};
    }

    /// <summary>The exit zones in force now: those of the running co-op campaign mission, empty otherwise.</summary>
    std::span<const Zone> ActiveZones();

    /// <summary>Whether (<paramref name="x"/>, <paramref name="y"/>) is inside any of <paramref name="zones"/>.</summary>
    inline bool InsideAnyZone(std::span<const Zone> zones, float x, float y)
    {
        return std::ranges::any_of(zones, [x, y](const Zone& zone)
                                   { return std::hypot(x - zone.X, y - zone.Y) <= zone.Radius; });
    }

    /// <summary>
    /// Whether a withdrawing unit at (<paramref name="x"/>, <paramref name="y"/>) leaves the co-op mission now. A mission
    /// with exit zones uses them. Any other uses the unit's own extraction point, the end of the move its Withdraw order
    /// gave it (<paramref name="hasGoal"/>, <paramref name="goalX"/>, <paramref name="goalY"/>), within
    /// <see cref="ExitRadius"/>: no camera decides (user, 2026-11-19: "so long as the enemy has made it to the extraction
    /// zone, they can leave. No camera necessary"; code review, MIS0106 lost ten units in 1.4 s off
    /// the host's screen). A brain that repeats its Withdraw moves the point on, up to the map edge or ground that
    /// cannot be crossed (MCMechWarrior::CalcWithdrawGoal).
    /// </summary>
    inline bool LeavesNow(std::span<const Zone> zones, bool hasGoal, float goalX, float goalY, float x, float y)
    {
        if (!zones.empty())
        {
            return InsideAnyZone(zones, x, y);
        }

        return hasGoal && std::hypot(x - goalX, y - goalY) <= ExitRadius;
    }

    /// <summary>
    /// Whether a destroyed unit with the withdraw flag counts as withdrawn (fled) rather than destroyed. Single player keeps
    /// the original: the flag alone. A co-op campaign counts it as fled only once it reached its exit zone, extraction
    /// point or the map edge (<paramref name="exitReached"/>); one destroyed on the way counts as destroyed.
    /// </summary>
    constexpr bool CountsAsWithdrawn(bool cooperativeCampaign, bool withdrawing, bool exitReached)
    {
        return withdrawing && (exitReached || !cooperativeCampaign);
    }
}

/// <summary>
/// A guest's side of the ready-up profile sync. Pressing Ready sends the profile of every unit the guest owns, each
/// stamped with the campaign revision, and the host raises that revision for every profile it accepts. A batch stamped
/// with one number was therefore accepted for its first unit and rejected as stale (and rolled back) for all the others.
/// A unit whose profile is byte for byte what the host last confirmed needs no new request, and the requests that remain
/// are stamped one revision apart, the way the host will have counted them by the time each arrives.
/// </summary>
namespace MCCoopProfileSync
{
    /// <summary>The profile bytes the host last confirmed for each of this guest's units, by permanent unit ID.</summary>
    class ConfirmedProfiles
    {
    public:
        void Record(uint16_t unitId, std::span<const uint8_t> profile)
        {
            _profiles[unitId].assign(profile.begin(), profile.end());
        }

        /// <summary>Whether <paramref name="profile"/> is exactly what was last recorded for the unit.</summary>
        bool Matches(uint16_t unitId, std::span<const uint8_t> profile) const
        {
            const auto found = _profiles.find(unitId);
            return found != _profiles.end() && std::ranges::equal(found->second, profile);
        }

        void Clear() { _profiles.clear(); }

    private:
        std::unordered_map<uint16_t, std::vector<uint8_t>> _profiles;
    };

    /// <summary>
    /// The revision to stamp the <paramref name="queued"/>th request (from 0) of one batch with, when the guest holds
    /// <paramref name="current"/>: the host raises its revision by one for each profile it accepts and skips 0 when it
    /// wraps.
    /// </summary>
    inline constexpr uint32_t RequestRevision(uint32_t current, uint32_t queued)
    {
        uint32_t revision = current;
        for (uint32_t step = 0; step < queued; ++step)
        {
            ++revision;
            if (revision == 0)
            {
                ++revision;
            }
        }
        return revision;
    }

    /// <summary>
    /// A guest's refit requests that the host has not answered yet. The host accepts a request only when it carries the
    /// host's own revision, and raises that revision for each one it accepts, so a guest that changes a unit again
    /// before the answer to its last change has come back must stamp the new request that many revisions ahead. Without
    /// this the guest's own previous change made its next one "stale": night of 2026-11-19/20 over a VPN, 22 of 28
    /// refusals were behind by exactly one, the one being the guest's own request of a second before.
    /// </summary>
    class PendingRequests
    {
    public:
        /// <summary>
        /// After this long with no new request the count is forgotten: an answer that never comes (a request the host
        /// let go without a reply) must not stamp every later request ahead for good.
        /// </summary>
        static constexpr uint32_t ForgetAfterMs = 20000;

        /// <summary>How many of this guest's requests are still unanswered at <paramref name="nowMs"/>.</summary>
        constexpr uint32_t Ahead(uint32_t nowMs)
        {
            if (_count != 0 && nowMs - _lastSentMs >= ForgetAfterMs)
            {
                _count = 0;
            }

            return _count;
        }

        /// <summary>A request went out at <paramref name="nowMs"/>.</summary>
        constexpr void Sent(uint32_t nowMs)
        {
            ++_count;
            _lastSentMs = nowMs;
        }

        /// <summary>The host answered one (accepted or refused).</summary>
        constexpr void Answered()
        {
            if (_count > 0)
            {
                --_count;
            }
        }

        constexpr void Clear() { _count = 0; }

    private:
        uint32_t _count = 0;
        uint32_t _lastSentMs = 0;
    };
}

/// <summary>
/// Where the numbered zone boxes go on the co-op briefing map. Each zone is its owner's numbered box, centred on the
/// zone's point; boxes whose points are close would overlap, so they are laid out apart, the first at its own point and
/// each later one at the nearest free place around its point, always inside the map picture.
/// </summary>
namespace MCCoopMapBadges
{
    /// <summary>The height of a zone box and the width of a one-owner box, in pixels (a shared zone's is twice as wide).</summary>
    inline constexpr int32_t BoxSize = 0x0f;

    /// <summary>A zone's point on the map and the width of its box.</summary>
    struct Request
    {
        int32_t X = 0;
        int32_t Y = 0;
        int32_t Width = BoxSize;
    };

    /// <summary>The top left corner of a placed box.</summary>
    struct Spot
    {
        int32_t Left = 0;
        int32_t Top = 0;

        friend constexpr bool operator==(const Spot&, const Spot&) = default;
    };

    /// <summary>Whether boxes at <paramref name="a"/> and <paramref name="b"/> overlap or come closer than <paramref name="gap"/> pixels.</summary>
    inline constexpr bool Overlaps(Spot a, int32_t aWidth, Spot b, int32_t bWidth, int32_t height, int32_t gap)
    {
        return a.Left < b.Left + bWidth + gap && b.Left < a.Left + aWidth + gap && a.Top < b.Top + height + gap &&
               b.Top < a.Top + height + gap;
    }

    /// <summary>
    /// A spot for each request, in order, inside the map picture (<paramref name="minLeft"/> to <paramref name="maxRight"/>,
    /// <paramref name="minTop"/> to <paramref name="maxBottom"/>), none overlapping another. A box goes where it is
    /// centred on its point if that is free, else at the nearest free place on a ring around the point (to the right,
    /// left, above, below, then the diagonals, at growing radii).
    /// </summary>
    inline std::vector<Spot> Place(std::span<const Request> requests, int32_t height, int32_t minLeft, int32_t minTop,
                                   int32_t maxRight, int32_t maxBottom, int32_t gap = 1)
    {
        std::vector<Spot> placed;
        placed.reserve(requests.size());

        const auto spotAround = [&](int32_t centerX, int32_t centerY, int32_t width)
        {
            return Spot{std::clamp(centerX - width / 2, minLeft, std::max(minLeft, maxRight - width)),
                        std::clamp(centerY - height / 2, minTop, std::max(minTop, maxBottom - height))};
        };
        const auto isFree = [&](Spot spot, int32_t width)
        {
            for (size_t other = 0; other < placed.size(); ++other)
            {
                if (Overlaps(spot, width, placed[other], requests[other].Width, height, gap))
                {
                    return false;
                }
            }
            return true;
        };

        static constexpr std::array<std::array<int32_t, 2>, 8> directions = {
            {{1, 0}, {-1, 0}, {0, -1}, {0, 1}, {1, -1}, {-1, -1}, {1, 1}, {-1, 1}}};
        constexpr int32_t radiusStep = 4;
        constexpr int32_t maxRadius = 160;

        for (const Request& request : requests)
        {
            Spot spot = spotAround(request.X, request.Y, request.Width);
            for (int32_t radius = radiusStep; radius <= maxRadius && !isFree(spot, request.Width); radius += radiusStep)
            {
                for (const std::array<int32_t, 2>& direction : directions)
                {
                    const Spot candidate =
                        spotAround(request.X + direction[0] * radius, request.Y + direction[1] * radius, request.Width);
                    if (isFree(candidate, request.Width))
                    {
                        spot = candidate;
                        break;
                    }
                }
            }
            placed.push_back(spot);
        }

        return placed;
    }
}

/// <summary>
/// Cooperative campaign deployment zones: one per lance (the host's is the mission's first, Player 2's the second,
/// Player 3's the third). A mission that authors fewer than three zones gets the missing lances placed beside the host,
/// from data only (no terrain), so that every client resolves the same points for the briefing markers and for the
/// tactical placement.
/// </summary>
namespace MCCoopDeployment
{
    /// <summary>The host uses lance zero; other teammates follow in team roster order.</summary>
    inline int32_t LanceForPlayer(std::span<const uint32_t> players, uint32_t host, uint32_t player)
    {
        if (std::ranges::find(players, host) == players.end())
        {
            return -1;
        }
        int32_t lance = 1;
        for (const uint32_t id : players)
        {
            if (id == player)
            {
                return id == host ? 0 : lance;
            }
            if (id != host)
            {
                ++lance;
            }
        }
        return -1;
    }

    inline constexpr int32_t DeployLanceCount = 3;
    inline constexpr int32_t DeployLanceSlots = 4;

    /// <summary>
    /// Whether the campaign player at <paramref name="playerIndex"/> (the host is 0) may deploy into
    /// <paramref name="slot"/> of <paramref name="lance"/>. With one or three players each owns one four-slot lance.
    /// Two players split the twelve slots six and six, so they share the second lance: the host takes the first lance
    /// and the second lance's first two slots, the guest the second lance's last two and the third lance.
    /// </summary>
    inline constexpr bool OwnsSlot(int32_t playerIndex, int32_t numPlayers, int32_t lance, int32_t slot)
    {
        if (numPlayers <= 0 || numPlayers > 3 || playerIndex < 0 || playerIndex >= numPlayers || lance < 0 ||
            lance >= DeployLanceCount || slot < 0 || slot >= DeployLanceSlots)
        {
            return false;
        }

        if (numPlayers == 2)
        {
            constexpr int32_t slotsEach = DeployLanceCount * DeployLanceSlots / 2;
            return (lance * DeployLanceSlots + slot) / slotsEach == playerIndex;
        }

        return lance == playerIndex;
    }

    /// <summary>The twelve drop slots, lance by lance (lance * 4 + slot).</summary>
    using DropSlotFlags = std::array<bool, DeployLanceCount * DeployLanceSlots>;

    /// <summary>
    /// The drop slots a mission offered in single player (the host's "base game drop zones" option): the first
    /// <paramref name="slotsPerZone"/>[z] slots of each of its first three zones, at most four a zone, as MCLogistics
    /// marked LocalDropSlot without multiplayer. MIS0101 has one zone of three slots; MIS0504 three of four.
    /// </summary>
    inline DropSlotFlags BaseGameDropSlots(std::span<const int32_t> slotsPerZone)
    {
        DropSlotFlags slots{};
        const size_t zones = std::min<size_t>(slotsPerZone.size(), DeployLanceCount);

        for (size_t zone = 0; zone < zones; ++zone)
        {
            const auto count = static_cast<size_t>(std::clamp(slotsPerZone[zone], 0, DeployLanceSlots));

            for (size_t slot = 0; slot < count; ++slot)
            {
                slots[zone * DeployLanceSlots + slot] = true;
            }
        }

        return slots;
    }

    /// <summary>
    /// Whether the campaign player at <paramref name="playerIndex"/> may deploy into <paramref name="slot"/> of
    /// <paramref name="lance"/>: their own slots (<see cref="OwnsSlot"/>), or with the host's "base game drop zones"
    /// option any slot the mission offered (<paramref name="baseSlots"/>), first come, first served.
    /// </summary>
    inline constexpr bool MayDeployInSlot(bool baseDropZones, const DropSlotFlags& baseSlots, int32_t playerIndex,
                                          int32_t numPlayers, int32_t lance, int32_t slot)
    {
        if (!baseDropZones)
        {
            return OwnsSlot(playerIndex, numPlayers, lance, slot);
        }

        return numPlayers > 0 && numPlayers <= 3 && playerIndex >= 0 && playerIndex < numPlayers && lance >= 0 &&
               lance < DeployLanceCount && slot >= 0 && slot < DeployLanceSlots &&
               baseSlots[static_cast<size_t>(lance * DeployLanceSlots + slot)];
    }

    /// <summary>
    /// With the "base game drop zones" option, whether a deploy from commander <paramref name="incoming"/> takes a slot
    /// that commander <paramref name="held"/>'s unit already holds on this machine. A player's screen refuses a slot it
    /// shows taken, so this decides only a race: two players filling one free slot before either hears of the other.
    /// Every machine applies it the same way, so all end with the lower commander's unit in the slot (the host's
    /// first).
    /// </summary>
    inline constexpr bool BaseSlotClaimWins(int32_t incoming, int32_t held)
    {
        return incoming >= 0 && incoming < held;
    }

    /// <summary>
    /// The players (by index, -1 for none) whose units drop at <paramref name="lance"/>'s zone: its owner, and with two
    /// players the second lance's zone also takes the guest's units.
    /// </summary>
    inline constexpr std::array<int32_t, 2> ZoneOwners(int32_t numPlayers, int32_t lance)
    {
        if (numPlayers == 2)
        {
            switch (lance)
            {
                case 0:
                    return {0, -1};
                case 1:
                    return {0, 1};
                case 2:
                    return {1, -1};
                default:
                    break;
            }
        }

        return {lance >= 0 && lance < DeployLanceCount ? lance : -1, -1};
    }

    /// <summary>One slot's place relative to its zone, as the mission authors it (OffsetX, OffsetY, Rotation).</summary>
    struct SlotOffset
    {
        float X = 0.0f;
        float Y = 0.0f;
        float Rotation = 0.0f;
    };

    /// <summary>A lance's zone: the anchor on the map and the four slots' offsets from it.</summary>
    struct Zone
    {
        float X = 0.0f;
        float Y = 0.0f;
        std::array<SlotOffset, 4> Slots{};
    };

    enum class ZoneSource : uint8_t
    {
        /// <summary>Authored by the campaign mission.</summary>
        Mission,
        /// <summary>Placed beside the host because the mission has no zone for that lance.</summary>
        Fallback
    };

    struct ResolvedZones
    {
        std::array<Zone, 3> Zones{};
        std::array<ZoneSource, 3> Sources{ZoneSource::Mission, ZoneSource::Mission, ZoneSource::Mission};
    };

    /// <summary>The closest two units of different lances may be, in world units.</summary>
    constexpr float MinLanceSeparation = 100.0f;
    /// <summary>The free space kept between the host's formation and a fallback lance's.</summary>
    constexpr float FallbackLanceGap = 150.0f;

    /// <summary>
    /// A hand-chosen anchor for a fallback lance, for a mission whose generated place falls on ground units cannot
    /// stand on. The generator works from the mission's data alone (no terrain), so such a place is found by probing the
    /// mission's map and written here.
    /// </summary>
    struct FallbackAnchor
    {
        std::string_view Mission;
        size_t Lance = 0;
        float X = 0.0f;
        float Y = 0.0f;
    };

    /// <summary>
    /// The hand-chosen places of the lances whose generated place has a unit on ground it cannot stand on. Found by
    /// reading the real map of every mission of both campaigns (a retail-data test checks them): each is the nearest
    /// open place to the host's zone for a formation of four that keeps clear of the other lances.
    /// MCX0101 authors one drop zone, at (6150, -124); its generated second lance, at (6150, 168), landed in forest in
    /// the first MCX run, and the ground west of the host, along y -236 to -20, is open for 1000 world units.
    /// </summary>
    inline constexpr std::array<FallbackAnchor, 11> FallbackAnchors{{
        {"MCX0101", 1, 5700.0f, -124.0f},
        {"MCX0103", 2, -1540.0f, -3735.0f},
        {"mis0102", 1, -3255.0f, 3385.0f},
        {"mis0102", 2, -3468.0f, 3413.0f},
        {"mis0103", 2, 676.0f, -2671.0f},
        {"mis0201", 1, -4464.0f, -528.0f},
        {"mis0202", 2, 708.0f, -5883.0f},
        {"mis0305", 2, 5195.0f, -5483.0f},
        {"mis0401", 1, -3352.0f, -3498.0f},
        {"mis0401", 2, -3373.0f, -3827.0f},
        {"mis0502", 2, 4970.0f, -4200.0f},
    }};

    /// <summary>The hand-chosen anchor of <paramref name="lance"/> in <paramref name="mission"/>, or null.</summary>
    inline const FallbackAnchor* FallbackAnchorFor(std::string_view mission, size_t lance)
    {
        for (const FallbackAnchor& anchor : FallbackAnchors)
        {
            if (anchor.Lance == lance && MCCoopWithdrawal::SameMission(mission, anchor.Mission))
            {
                return &anchor;
            }
        }

        return nullptr;
    }

    /// <summary>
    /// A slot of an authored zone that stands on ground units cannot stand on, moved to the nearest open place. Co-op
    /// uses all four slots of a zone whatever its authored slot count (single player used only as many as the zone
    /// names), so an authored fourth slot nobody used before can be the blocked one.
    /// </summary>
    struct SlotOverride
    {
        std::string_view Mission;
        size_t Lance = 0;
        size_t Slot = 0;
        float X = 0.0f;
        float Y = 0.0f;
    };

    inline constexpr std::array<SlotOverride, 2> SlotOverrides{{
        {"mis0102", 0, 3, -213.0f, -153.0f},
        {"mis0105", 2, 1, 39.0f, -146.0f},
    }};

    inline float SlotDistance(const Zone& a, size_t slotA, const Zone& b, size_t slotB)
    {
        return std::hypot((a.X + a.Slots[slotA].X) - (b.X + b.Slots[slotB].X),
                          (a.Y + a.Slots[slotA].Y) - (b.Y + b.Slots[slotB].Y));
    }

    /// <summary>Whether every unit of <paramref name="a"/> keeps <paramref name="separation"/> from every unit of <paramref name="b"/>.</summary>
    inline bool LancesClear(const Zone& a, const Zone& b, float separation)
    {
        for (size_t slotA = 0; slotA < a.Slots.size(); ++slotA)
        {
            for (size_t slotB = 0; slotB < b.Slots.size(); ++slotB)
            {
                if (SlotDistance(a, slotA, b, slotB) < separation)
                {
                    return false;
                }
            }
        }

        return true;
    }

    /// <summary>
    /// The three lance zones: the mission's authored zones in order (the host's is the first and is never moved), then
    /// a fallback for each missing one. A fallback reuses the host's formation, is placed on the side away from the
    /// mission's second zone when it has one, and keeps clear of every lance already placed.
    /// </summary>
    inline ResolvedZones ResolveLanceZones(std::span<const Zone> authored, std::string_view mission = {})
    {
        ResolvedZones result;
        size_t placed = std::min<size_t>(authored.size(), 3);

        for (size_t index = 0; index < placed; ++index)
        {
            result.Zones[index] = authored[index];
        }

        if (placed == 0)
        {
            // No authored zone at all: a formation of four around the origin.
            result.Zones[0].Slots = {{{0.0f, 0.0f, 0.0f}, {0.0f, 100.0f, 0.0f}, {-100.0f, 0.0f, 0.0f},
                                      {-100.0f, 100.0f, 0.0f}}};
            result.Sources[0] = ZoneSource::Fallback;
            placed = 1;
        }

        const Zone host = result.Zones[0];

        // The host formation's size sets how far apart lances must be.
        float centerX = 0.0f;
        float centerY = 0.0f;
        for (const SlotOffset& slot : host.Slots)
        {
            centerX += slot.X / 4.0f;
            centerY += slot.Y / 4.0f;
        }
        float radius = 0.0f;
        float closest = std::numeric_limits<float>::max();
        for (size_t slot = 0; slot < host.Slots.size(); ++slot)
        {
            radius = std::max(radius, std::hypot(host.Slots[slot].X - centerX, host.Slots[slot].Y - centerY));
            for (size_t other = slot + 1; other < host.Slots.size(); ++other)
            {
                closest = std::min(closest, SlotDistance(host, slot, host, other));
            }
        }
        const float separation = std::max(MinLanceSeparation, closest == std::numeric_limits<float>::max() ? 0.0f : closest);
        const float spacing = 2.0f * radius + FallbackLanceGap;

        // Fallbacks go away from the mission's second zone when it has one, else along +Y; the next one flanks the other way.
        constexpr float pi = 3.14159265f;
        float preferred = pi / 2.0f;
        float distance = spacing;
        if (placed >= 2)
        {
            const float dx = result.Zones[1].X - host.X;
            const float dy = result.Zones[1].Y - host.Y;
            const float length = std::hypot(dx, dy);
            if (length > 1.0f)
            {
                preferred = std::atan2(-dy, -dx);
                distance = std::max(length, spacing);
            }
        }

        static constexpr std::array<float, 8> turns = {0.0f, 90.0f, -90.0f, 45.0f, -45.0f, 135.0f, -135.0f, 180.0f};
        static constexpr std::array<float, 4> rings = {1.0f, 1.5f, 2.0f, 3.0f};

        for (size_t lance = placed; lance < 3; ++lance)
        {
            Zone chosen = host;
            bool found = false;
            float chosenAngle = preferred;

            for (const float ring : rings)
            {
                for (const float turn : turns)
                {
                    const float angle = preferred + turn * pi / 180.0f;
                    Zone candidate = host;
                    candidate.X = host.X + std::cos(angle) * distance * ring;
                    candidate.Y = host.Y + std::sin(angle) * distance * ring;
                    bool clear = true;
                    for (size_t other = 0; other < lance && clear; ++other)
                    {
                        clear = LancesClear(candidate, result.Zones[other], separation);
                    }
                    if (clear)
                    {
                        chosen = candidate;
                        chosenAngle = angle;
                        found = true;
                        break;
                    }
                }
                if (found)
                {
                    break;
                }
            }

            if (!found)
            {
                chosen.X = host.X + std::cos(preferred) * distance * rings.back() * static_cast<float>(lance);
                chosen.Y = host.Y + std::sin(preferred) * distance * rings.back() * static_cast<float>(lance);
            }

            // A mission's hand-chosen anchor replaces the generated place; the next lance still flanks from the
            // generated one, so its own place does not move.
            if (const FallbackAnchor* anchor = FallbackAnchorFor(mission, lance); anchor != nullptr)
            {
                chosen.X = anchor->X;
                chosen.Y = anchor->Y;
            }

            result.Zones[lance] = chosen;
            result.Sources[lance] = ZoneSource::Fallback;
            // The next missing lance flanks the host on the opposite side.
            preferred = chosenAngle + pi;
        }

        // A blocked slot of a mission's zone moves last, so the fallback lances above still copy the host's formation as
        // it was authored.
        for (const SlotOverride& override : SlotOverrides)
        {
            if (override.Lance < result.Zones.size() && override.Slot < result.Zones[override.Lance].Slots.size() &&
                MCCoopWithdrawal::SameMission(mission, override.Mission))
            {
                result.Zones[override.Lance].Slots[override.Slot].X = override.X;
                result.Zones[override.Lance].Slots[override.Slot].Y = override.Y;
            }
        }

        return result;
    }

    /// <summary>
    /// The lance zones with the host's "base game drop zones" option: the mission's authored zones as they are, no
    /// generated zone for a lance the mission lacks (that lance has no slots: <see cref="BaseGameDropSlots"/>; it keeps
    /// the host's zone so nothing reads an empty place), and the blocked-slot moves (<see cref="SlotOverrides"/>),
    /// which fix slots single player also used.
    /// </summary>
    inline ResolvedZones ResolveBaseLanceZones(std::span<const Zone> authored, std::string_view mission = {})
    {
        ResolvedZones result;
        const size_t placed = std::min<size_t>(authored.size(), DeployLanceCount);

        for (size_t lance = 0; lance < result.Zones.size(); ++lance)
        {
            if (lance < placed)
            {
                result.Zones[lance] = authored[lance];
            }
            else
            {
                result.Zones[lance] = placed > 0 ? authored[0] : Zone{};
                result.Sources[lance] = ZoneSource::Fallback;
            }
        }

        for (const SlotOverride& override : SlotOverrides)
        {
            if (override.Lance < placed && override.Slot < result.Zones[override.Lance].Slots.size() &&
                MCCoopWithdrawal::SameMission(mission, override.Mission))
            {
                result.Zones[override.Lance].Slots[override.Slot].X = override.X;
                result.Zones[override.Lance].Slots[override.Slot].Y = override.Y;
            }
        }

        return result;
    }
}

/// <summary>
/// The multiplayer game: the session, the players' check-in and teams, the synchronised rosters, the queues of
/// outgoing chunks and the update timers.
/// </summary>
class MCMultiPlayer
{
public:
    /// <summary>Local network-controlled movers, including up to twelve deployed units and scripted host rescues.</summary>
    static constexpr int32_t MaxLocalMovers = 24;
    /// <summary>The original global PvP mover roster capacity. Campaign co-op uses the larger campaign roster.</summary>
    static constexpr int32_t LegacyMaxMovers = 24;
    /// <summary>The campaign co-op mover roster; indexes 0..79 are encoded in seven bits.</summary>
    static constexpr int32_t MaxMovers = MCMPCampaignMoverRoster::Capacity;
    /// <summary>Returns the global mover capacity selected for a configured multiplayer mode.</summary>
    static constexpr int32_t MoverCapacityForMode(bool cooperativeCampaign)
    {
        return cooperativeCampaign ? MaxMovers : LegacyMaxMovers;
    }
    /// <summary>The synchronised turrets of a PvP match: a turret weapon-fire entry holds the roster index in 6 bits.</summary>
    static constexpr int32_t LegacyMaxTurrets = 64;
    /// <summary>
    /// The campaign co-op turret roster. The campaign weapon-fire entry holds the index in a byte, and 200 is the
    /// original editor's limit for the turrets of a single-player map; the biggest missions have 105 (MCX0304), 87
    /// (MIS0507) and 73 (MCX0301), more than the 64 of a PvP map (MCX0204, with 72, stopped at that).
    /// </summary>
    static constexpr int32_t MaxTurrets = 200;
    /// <summary>Returns the turret capacity selected for a configured multiplayer mode.</summary>
    static constexpr int32_t TurretCapacityForMode(bool cooperativeCampaign)
    {
        return cooperativeCampaign ? MaxTurrets : LegacyMaxTurrets;
    }
    /// <summary>The bytes a message is built in.</summary>
    static constexpr size_t MsgBufferSize = 0x1400;

    /// <summary>A game with no session, the chat handler and the startup parameters set.</summary>
    MCMultiPlayer();
    /// <summary>Deletes the SessionManager.</summary>
    ~MCMultiPlayer();

    MCMultiPlayer(const MCMultiPlayer&) = delete;
    MCMultiPlayer& operator=(const MCMultiPlayer&) = delete;

    /// <summary>
    /// Makes the SessionManager (if there is none), points its home directory at the working directory, installs the
    /// message callbacks and clears the message buffer.
    /// </summary>
    /// <remarks>The original's <c>init(heapSize, maxMessageSize, maxMessages)</c>; its arguments were not used.</remarks>
    int32_t Start();

    /// <summary>
    /// Reads the mover, turret and world-state update periods from prefs.cfg's Multiplayer block; a missing one or one
    /// outside 0-5 seconds takes the default for the connection (see <see cref="DefaultUpdateFrequencies"/>).
    /// </summary>
    void InitUpdateFrequencies();

    /// <summary>
    /// The default update periods in seconds, in the order of <see cref="BroadcastFrequencies"/> (mover, turret,
    /// world state): 0.2/0.5/0.33 on a LAN outside a lobby, else 0.33/1/0.75.
    /// </summary>
    /// <remarks>
    /// Port: a cooperative campaign takes the LAN set however it was launched. Its host is started with -host, which
    /// counts as a lobby launch, and the longer periods were sized for a modem; the host stays the only authority, it
    /// only tells the guests sooner.
    /// </remarks>
    static constexpr std::array<float, 3> DefaultUpdateFrequencies(bool lan, bool launchedFromLobby,
                                                                   bool cooperativeCampaign)
    {
        const bool fast = cooperativeCampaign || (lan && !launchedFromLobby);
        return fast ? std::array<float, 3>{0.2f, 0.5f, 0.33f} : std::array<float, 3>{0.33f, 1.0f, 0.75f};
    }

    /// <summary>
    /// Reads a scripted game's Multiplayer block (Server, NumPlayers, CheckInId, HomeTeam, frequencies, Protocol,
    /// SessionName, PlayerName) and connects.
    /// </summary>
    /// <returns>0, or SetupLobbyConnection's result.</returns>
    int32_t StartScriptedGame(MCFitIniFile& file);

    /// <summary>The number of players (the session's in a lobby game, else NumLanPlayers).</summary>
    int32_t NumPlayers() const;

    /// <summary>Connects the lobby's session; the server creates the groups and sends its setup.</summary>
    int32_t SetupLobbyGame();

    /// <summary>Adds a mover this machine controls (at most 12); stores its index in the mover.</summary>
    void AddToLocalMovers(std::shared_ptr<MCMover> mover);

    /// <summary>Adds a mover to the synchronised roster (at most 24); stores its index in the mover.</summary>
    void AddToMoverRoster(std::shared_ptr<MCMover> mover);

    /// <summary>Adds a mover to player <paramref name="playerNumber"/>'s roster (first free of 12 slots).</summary>
    void AddToPlayerMoverRoster(int32_t playerNumber, std::shared_ptr<MCMover> mover);

    /// <summary>
    /// Puts a scenario part's object on the rosters as the scenario creates it: the mover roster, and for a player's
    /// part that player's roster and, when the player is this machine's, the local movers. Returns whether the object
    /// went on.
    /// </summary>
    /// <remarks>
    /// Port (co-op): only a mover goes on. A train car is a scenario part too (MIS0205 has 11, MIS0401 13) and is no
    /// mover: it has no pilot, and the wire names it by its part id, never by a roster index. The scenario used to put
    /// every part on the mover roster as if it were one, so the host of a co-op campaign found a "mover" with no pilot
    /// at roster index 0 and never started MIS0205 (seen in a test session).
    /// </remarks>
    bool AddPartObjectToRosters(const std::shared_ptr<MCGameObject>& object, bool playerPart, int32_t commanderId);

    /// <summary>Adds a turret to the synchronised roster (at most 64); stores its index in the turret.</summary>
    void AddToTurretRoster(std::shared_ptr<MCTurret> turret);

    /// <summary>The mover at <paramref name="index"/> of the synchronised roster; null past <see cref="NumMovers"/>.</summary>
    /// <remarks>Issue #25: the index comes from another machine's message.</remarks>
    std::shared_ptr<MCMover> RosterMover(int32_t index) const;

    /// <summary>The turret at <paramref name="index"/> of the synchronised roster; null past <see cref="NumTurrets"/>.</summary>
    /// <remarks>Issue #25: the index comes from another machine's message.</remarks>
    std::shared_ptr<MCTurret> RosterTurret(int32_t index) const;

    /// <summary>Packs <paramref name="chunk"/> (checking it unpacks the same) and queues it.</summary>
    /// <returns>The number queued.</returns>
    int32_t AddWorldStateChunk(MCWorldStateChunk& chunk);

    int32_t AddMissionScriptMessageChunk(int32_t message, int32_t value);

    int32_t AddArtilleryChunk(int32_t commanderId, int32_t strikeType, const MCVector3D& location, int32_t seconds);

    int32_t AddMineChunk(int32_t tileRow, int32_t tileCol, int32_t teamId, int32_t mineState, int32_t explosionType);

    /// <summary>Queues a terrain fire (only buildings, trees, misc terrain objects and tree buildings burn).</summary>
    int32_t AddLightOnFireChunk(MCGameObject& object, int32_t seconds);

    int32_t AddPilotKillStat(MCMover& mover, int32_t killType);

    /// <summary>Packs <paramref name="chunk"/> (checking it unpacks the same) and queues it.</summary>
    int32_t AddWeaponHitChunk(MCWeaponHitChunk& chunk);

    /// <summary>
    /// Builds a weapon-hit chunk for a shot at <paramref name="target"/> and queues it. <paramref name="hitFlag"/> goes
    /// through WeaponHitChunk::Build to BuildMoverTarget.
    /// </summary>
    int32_t AddWeaponHitChunk(MCGameObject& target, MCWeaponShotInfo& shotInfo, int hitFlag);

    /// <summary>Moves up to <paramref name="chunks"/>' size of the queued weapon-hit words into it.</summary>
    /// <returns>How many.</returns>
    size_t GrabWeaponHitChunks(std::span<uint32_t> chunks);

    int32_t ConnectIpx() const;

    /// <summary>Hosts a session named <paramref name="sessionName"/> for <paramref name="maxPlayers"/>.</summary>
    int32_t CreateSession(std::string_view sessionName, std::string_view playerName, int32_t maxPlayers);

    /// <summary>Hosts a session under the scripted game's names.</summary>
    int32_t CreateSession(int32_t maxPlayers);

    /// <summary>Joins session <paramref name="sessionName"/> as <paramref name="playerName"/>.</summary>
    int32_t JoinSession(std::string_view sessionName, std::string_view playerName);

    /// <summary>Joins the scripted game's session under its player name.</summary>
    int32_t JoinSession();

    /// <summary>Runs the SessionManager's message pump.</summary>
    int32_t ProcessReceiveList() const;

    /// <summary>Services the DirectPlay transport without processing game messages.</summary>
    void PumpNetworkTransport() const;

    /// <summary>Sends chat <paramref name="text"/> to <paramref name="toID"/> (0 = everyone).</summary>
    int32_t SendChat(uint32_t toID, std::string_view text);

    /// <summary>Asks the host to buy <paramref name="quantity"/> of the cooperative campaign shop item.</summary>
    int32_t SendCampaignPurchaseRequest(MCCampaignPurchaseKind kind, std::string_view itemKey, int32_t quantity);

    /// <summary>Broadcasts a host-accepted cooperative campaign purchase.</summary>
    int32_t SendCampaignPurchaseCommit(MCCampaignPurchaseKind kind, std::string_view itemKey, int32_t quantity,
                                       uint32_t requestID, uint8_t originSlot, uint32_t firstMechID = 0,
                                       uint16_t mechIDCount = 0);

    /// <summary>Tells the requesting guest the host could not honor a shop purchase.</summary>
    int32_t SendCampaignPurchaseRejected(uint32_t playerID, MCCampaignPurchaseKind kind, uint32_t requestID);

    /// <summary>
    /// Sends a guest-owned refit profile to the host for validation. A request that follows <paramref
    /// name="revisionAhead"/> others in the same batch is stamped that many revisions ahead (see MCCoopProfileSync).
    /// </summary>
    int32_t SendCampaignUnitProfileRequest(uint16_t unitIndex, bool isMech, int32_t sharedResourcePoints,
                                           std::span<const uint8_t> profile, uint32_t revisionAhead = 0);

    /// <summary>Broadcasts the host-validated refit profile to every peer.</summary>
    int32_t SendCampaignUnitProfileCommit(uint16_t unitIndex, bool isMech, int32_t sharedResourcePoints,
                                          std::span<const uint8_t> profile, bool rejected = false);

    /// <summary>Sends a guest's stable-callsign pilot assignment to the host for validation.</summary>
    int32_t SendCampaignPilotRequest(uint16_t mechIndex, uint32_t cooperativeMechID, std::string_view callsign);

    /// <summary>Broadcasts the host-validated pilot assignment to every peer.</summary>
    int32_t SendCampaignPilotCommit(uint16_t mechIndex, uint32_t cooperativeMechID, std::string_view callsign,
                                    bool rejected = false);

    /// <summary>Sends a reserve/force request for a company mech to the host.</summary>
    int32_t SendCampaignMechAssignmentRequest(uint16_t mechIndex, uint32_t cooperativeMechID, bool assignedToForce);

    /// <summary>Commits a reserve/force assignment for a company mech to all peers.</summary>
    int32_t SendCampaignMechAssignmentCommit(uint16_t mechIndex, uint32_t cooperativeMechID, bool assignedToForce,
                                             bool rejected = false);

    /// <summary>Broadcasts the host's committed sale of a company mech, vehicle, pilot or spare component.</summary>
    int32_t SendCampaignSaleCommit(MCCampaignPurchaseKind kind, uint32_t unitID, uint8_t masterID, uint16_t quantity,
                                   std::string_view callsign, int32_t walletAfter);

    /// <summary>Broadcasts the host's post-mission skill state for one pilot results card.</summary>
    int32_t SendCampaignPilotResults(const MCMechWarrior& warrior);
    /// <summary>Applies or queues a host-authoritative pilot result received by a campaign guest.</summary>
    void ReceiveCampaignPilotResults(std::string callsign, const MCCampaignPilotResultsState& state);
    /// <summary>Applies pilot results that arrived before the guest built its results screen.</summary>
    void ApplyPendingCampaignPilotResults();

    /// <summary>Begins objective synchronization for the campaign scenario instance in the start message.</summary>
    bool BeginCampaignMissionInstance(uint32_t instance);
    /// <summary>Publishes a host objective-status change to every campaign participant.</summary>
    int32_t SendCampaignObjectiveStatus(uint8_t objective, uint8_t status);
    /// <summary>Sends the host's final objective statuses and earned-RP breakdown.</summary>
    int32_t SendCampaignObjectiveResults(int32_t resourcePointsEarned);
    /// <summary>Applies a validated authoritative objective update on a guest.</summary>
    bool ReceiveCampaignObjectiveStatus(const MCMPCampaignObjectiveStatusMessage& message);
    /// <summary>Applies or queues a validated host results snapshot on a guest.</summary>
    bool ReceiveCampaignObjectiveResults(const MCMPCampaignObjectiveResultsMessage& message);
    /// <summary>
    /// Host: sends one thing a mission script just played or marked (a Betty line, music, an objective marker) to the
    /// guests of the running mission. Does nothing on a guest or outside a co-op mission.
    /// </summary>
    int32_t SendCampaignScriptCue(MCCampaignScriptCueKind kind, int32_t id, float x = 0.0f, float y = 0.0f,
                                  float z = 0.0f);
    /// <summary>
    /// Host: sends the marker a script is about to give objective <paramref name="objective"/>, when it differs from
    /// the one the objective has (call before setting it). Does nothing on a guest or outside a co-op mission.
    /// </summary>
    void SendCampaignObjectivePosition(int32_t objective, float x, float y, float z);
    /// <summary>Guest: plays or applies a script cue of the host's for the active mission.</summary>
    bool ReceiveCampaignScriptCue(const MCMPCampaignScriptCueMessage& message);
    /// <summary>
    /// Guest: whether a script sound (<paramref name="kind"/>, <paramref name="id"/>) should play now, and notes that
    /// it does. The guest's own script run and the host's cue can both ask for the same line; the second within
    /// <see cref="CampaignScriptCueRepeatMs"/> is dropped. Always true on the host and outside a co-op campaign.
    /// </summary>
    bool AllowCampaignScriptSound(MCCampaignScriptCueKind kind, int32_t id);
    /// <summary>How long a guest ignores a repeat of a script sound it just played.</summary>
    static constexpr uint32_t CampaignScriptCueRepeatMs = 3000;
    /// <summary>Whether this guest has the final objective/reward snapshot for the active scenario.</summary>
    bool HasCampaignObjectiveResults() const;
    int32_t CampaignObjectiveResourcePointsEarned() const { return _CampaignObjectiveResourcePointsEarned; }

    /// <summary>Broadcasts the host's normal campaign salvage result for one enemy mech.</summary>
    int32_t SendCampaignMechSalvage(const MCBattleMech& mech);
    /// <summary>Broadcasts one host-confirmed captured vehicle/building and its salvage to all co-op peers.</summary>
    int32_t SendCampaignCrateCapture(MCGameObject& object, int32_t captorPartId, uint8_t radioMessage);
    /// <summary>Replays all confirmed captured-salvage objects before the mission results summary is built.</summary>
    int32_t SendCampaignCrateSalvageSnapshot();
    /// <summary>Broadcasts one host-authored permanent map reveal to all campaign participants.</summary>
    int32_t SendCampaignMapReveal(int8_t teamId, float radius, float x, float y);
    /// <summary>
    /// Whether an authored reveal should be sent now (host) or logged (a guest, whose script run defers the reveal to
    /// the host). A script that re-issues one reveal every tick gets it once per
    /// <see cref="CampaignMapRevealRefreshSeconds"/>; the guests hold it between the host's sends.
    /// </summary>
    bool ShouldSendCampaignMapReveal(int8_t teamId, float radius, float x, float y);
    /// <summary>
    /// Host: tells every guest the fate of the campaign pilot of destroyed company vehicle part <paramref name="partId"/>
    /// (died, or ejected and lives), decided once when the vehicle was destroyed.
    /// </summary>
    int32_t SendCampaignVehiclePilotOutcome(int32_t partId, bool died);
    /// <summary>
    /// Host only: tells the guests the pilot of the player's mech <paramref name="partId"/> died, <paramref name="ejected"/>
    /// when it died ejecting (the guest's copy takes wounds from nobody, so it ejected alive otherwise).
    /// </summary>
    int32_t SendCampaignMechPilotOutcome(int32_t partId, bool ejected);
    /// <summary>
    /// Host only: tells the guests that the mech or ground vehicle <paramref name="partId"/> has withdrawn from the running
    /// mission, so their copy of it (which runs no brain and is given no Withdraw order) leaves the map as well.
    /// </summary>
    int32_t SendCampaignMoverWithdrawn(int32_t partId);
    /// <summary>
    /// Co-op: tells every other player this player pinged world point (<paramref name="x"/>, <paramref name="y"/>) on
    /// the tactical map. Any player sends it, during a mission; 0 when sent.
    /// </summary>
    int32_t SendCampaignMapPing(float x, float y);
    /// <summary>
    /// Host only: tells the guests that the start of the command-line (co-op) match was given up, so their session
    /// screen says so instead of "waiting for the host".
    /// </summary>
    int32_t SendConfiguredMatchGaveUp();
    /// <summary>
    /// Why the running co-op mission cannot start a pause on this machine now (not running, in the start-up countdown,
    /// a result already set, the end requested, on the results screen), or empty when it can. Resuming is always allowed.
    /// </summary>
    std::string PauseRefusal() const;
    bool CanPauseCampaignMission() const { return PauseRefusal().empty(); }
    /// <summary>
    /// Port: whether this machine may use the test commands of a cooperative campaign mission: "/" (reveal the map and
    /// show every enemy), Ctrl+Alt+right-click (destroy an enemy mech's cockpit) and Right Shift+right-click (kill an
    /// enemy or a structure). Only the host of a cooperative campaign started with <c>-coop-test-commands</c>.
    /// </summary>
    bool HostTestCommandsEnabled() const { return CooperativeTestCommandsOn && CooperativeCampaign && IsHost; }
    /// <summary>
    /// Port: whether this machine's player may end the running mission from the quit prompt (Escape, then Enter). In a
    /// cooperative campaign only the host: it alone runs the mission and decides its result, and a guest that ended
    /// its own copy sat on a results screen while the mission went on, then missed the campaign's advance. Any player
    /// of another multiplayer game may, as in the original (it leaves the session).
    /// </summary>
    bool MayEndMissionFromQuitPrompt() const { return !CooperativeCampaign || IsHost; }
    /// <summary>The scenario result of a mission ended from the quit prompt (an abort: lost, no campaign advance).</summary>
    static constexpr int32_t QuitPromptScenarioResult = 3;
    /// <summary>
    /// Port: the host of a cooperative campaign ended the mission from the quit prompt; tells the guests, so that the
    /// mission ends for the whole party. Nothing did: the host's own result never passes through the scenario script's
    /// end (<see cref="SendEndScenario"/> is sent from there), so each guest played on in a mission the host had left
    /// until it quit from its own prompt, which a guest no longer has. Returns -1 for anyone but that host.
    /// </summary>
    int32_t SendQuitPromptEndScenario();
    /// <summary>
    /// Host: <see cref="PauseRefusal"/>, and also not before every guest has reported that its start-up is over (a
    /// guest that has left does not count). Empty when the host may start a pause.
    /// </summary>
    std::string HostPauseRefusal() const;
    /// <summary>Guest: tells the host this mission's start-up countdown is over (once per mission instance).</summary>
    /// <returns>0 when sent, -1 when not a co-op guest, no mission instance yet, or already sent.</returns>
    int32_t SendCampaignStartupDone();
    /// <summary>
    /// Host: the "~" key. Pauses a running mission or resumes a paused one for every player (a short cooldown stops a
    /// double tap flipping it back).
    /// </summary>
    /// <returns>True when the state changed.</returns>
    bool ToggleCampaignPause();
    /// <summary>Host: tells every guest to pause or resume, and does the same here.</summary>
    /// <returns>0, or -1 when this is not the co-op host or the mission cannot be paused.</returns>
    int32_t SendCampaignPause(bool paused);
    /// <summary>
    /// Puts this machine in or out of the pause. Resuming moves the mission clock and the real-time timers on by the
    /// time spent paused, so nothing ran down meanwhile.
    /// </summary>
    void ApplyCampaignPause(bool paused);
    /// <summary>Resumes if paused (the mission is ending, or the host that paused it has gone).</summary>
    void ClearCampaignPause();

    /// <summary>
    /// A co-op player gives <paramref name="mover"/>, a unit this machine commands, to player <paramref name="toPlayer"/>
    /// for the rest of the mission. The host does it at once; a guest asks the host.
    /// </summary>
    /// <returns>Empty when it was done or asked for, else why it cannot be.</returns>
    std::string GiveCampaignUnit(const MCMover& mover, int32_t toPlayer);
    /// <summary>
    /// Host: checks a transfer of the unit in slot <paramref name="fromSlot"/> of player <paramref name="fromPlayer"/>,
    /// picks the slot and lance it takes, sends the decision to every peer and applies it here.
    /// </summary>
    /// <returns>Empty when committed, else why it was refused.</returns>
    std::string HostTransferCampaignUnit(int32_t fromPlayer, int32_t fromSlot, int32_t toPlayer,
                                         MCCampaignUnitTransferReason reason);
    /// <summary>
    /// Every peer: moves one unit's command as the host decided. The unit leaves the old commander's tables, lance
    /// and tactical bar and joins the new one's. Its commander id, which says whose unit it is for the mission results
    /// and the campaign, does not change.
    /// </summary>
    void ApplyCampaignUnitTransfer(const MCMPCampaignUnitTransferCommitMessage& commit);
    /// <summary>
    /// Host: takes every unit player <paramref name="departedPlayer"/> commanded, and keeps them itself (as player
    /// <paramref name="hostPlayer"/>, this machine's own number when -1).
    /// </summary>
    void TakeOverDepartedCampaignUnits(int32_t departedPlayer, int32_t hostPlayer = -1);
    /// <summary>
    /// Host: takes the units of every player number that has units in the mission but no player in the session (or one
    /// that left, or that the session removed). A player who drops between the launch and the start of the mission is
    /// gone before <see cref="PlayerLeftGame"/> can hand its units over (there is no mission instance yet), so this
    /// runs once when the mission has started (see <see cref="CampaignAbsentTakeoverPending"/>).
    /// </summary>
    /// <param name="hostPlayer">The player number that takes them (this machine's own when -1).</param>
    void TakeOverAbsentCampaignPlayersUnits(int32_t hostPlayer = -1);
    /// <summary>Guest: applies the reveals the host keeps repeating again (called each frame after the visible bits are cleared).</summary>
    void ApplyStandingCampaignMapReveals();

    /// <summary>
    /// The most guaranteed messages a save transfer leaves unverified for one guest before it waits: under the 40 a
    /// receive pass takes from one sender, and far under the 128 at which the session layer removes the guest.
    /// </summary>
    static constexpr int CampaignTransferMaxUnverified = 32;
    /// <summary>How long a save transfer waits for a guest's verifies before it stops waiting for that guest.</summary>
    static constexpr std::chrono::milliseconds CampaignTransferVerifyTimeout{3000};
    /// <summary>
    /// Host: called before each message of a campaign save transfer. The transfers send hundreds of guaranteed messages
    /// in one call, and the session layer removes a player who has 128 of them unverified; this waits for the guests'
    /// verifies (no message handler runs meanwhile) so a healthy guest never gets there. A guest that does not answer
    /// in time is added to <paramref name="unresponsive"/> and no longer waited for.
    /// </summary>
    void WaitForCampaignTransferRoom(std::vector<uint32_t>& unresponsive);

    /// <summary>The host advances every cooperative campaign peer from mission results.</summary>
    int32_t SendCampaignAdvance();

    /// <summary>Sends the host's complete, migrated campaign save before guests enter co-op Logistics.</summary>
    int32_t SendCampaignIdentitySave(std::string_view saveName);
    /// <summary>
    /// Host: sends the campaign save <paramref name="saveName"/> it just loaded in the logistics screens to every guest,
    /// with the <paramref name="scenario"/> it is at and the shared <paramref name="resourcePoints"/>; each guest loads
    /// it in place of its own company.
    /// </summary>
    int32_t SendCampaignLobbyReload(std::string_view saveName, std::string_view scenario, int32_t resourcePoints);
    /// <summary>Advertises the versioned campaign-only mover packet formats before startup state is transferred.</summary>
    int32_t SendCampaignMoverProtocolVersion();
    /// <summary>
    /// The difficulty value the host's combat scaling works with, for the wire: 0 easy, 2 hard, anything else regular
    /// (as <c>MCDifficultySettings</c> reads <c>GameDifficulty</c>).
    /// </summary>
    static constexpr uint8_t CampaignDifficultyOnWire(int32_t difficulty)
    {
        return difficulty == 0 ? 0 : difficulty == 2 ? 2 : 1;
    }
    /// <summary>
    /// Host: tells every guest the difficulty the co-op campaign is played at (this machine's setting) and the host's
    /// launch options (<see cref="HostLaunchOptions"/>).
    /// </summary>
    int32_t SendCampaignDifficulty();
    /// <summary>The host's launch options as MCMPCampaignHostOption... bits: this machine's command line.</summary>
    static uint8_t HostLaunchOptions();
    /// <summary>Guest: keeps the host's launch options for the session (logged when they change).</summary>
    void ApplyHostOptions(uint8_t options);
    /// <summary>
    /// Co-op: whether the host chose the base game's drop zones (host: <c>-coop-base-dropzones</c>; guest: the host's
    /// word). Each mission then offers only its single-player drop slots, at its own zones, to any player.
    /// </summary>
    bool BaseDropZones() const
    {
        return CooperativeCampaign && (IsHost ? CooperativeBaseDropZonesOn
                                              : (HostOptions & MCMPCampaignHostOptionBaseDropZones) != 0);
    }
    /// <summary>
    /// Co-op: whether the mission's own Clan airstrikes come as the players' artillery (host:
    /// <c>-coop-enemy-player-strikes</c>; guest: the host's word). The host makes the strike, so only its value acts.
    /// </summary>
    bool EnemyUsesPlayerStrikes() const
    {
        return CooperativeCampaign && (IsHost ? CooperativeEnemyPlayerStrikesOn
                                              : (HostOptions & MCMPCampaignHostOptionEnemyPlayerStrikes) != 0);
    }
    /// <summary>
    /// Guest: adopts the host's <paramref name="difficulty"/> (0-2) as <c>GameDifficulty</c> for the session, keeping its
    /// own setting in <see cref="OwnDifficulty"/> for its preferences file and for when the session ends. The host
    /// ignores it.
    /// </summary>
    void ApplyHostDifficulty(int32_t difficulty);

    /// <summary>Reports whether the host's initial company save was written and verified by the host.</summary>
    int32_t SendCampaignIdentitySaveAck(uint32_t fingerprint, bool accepted);

    /// <summary>Saves and captures the authoritative company state immediately before a co-op mission starts.</summary>
    int32_t CaptureCooperativeCampaignMissionStartSave();

    /// <summary>Restores the authoritative company save captured before the current co-op mission.</summary>
    int32_t RestoreCooperativeCampaignMissionStartSave();

    /// <summary>Records this player's campaign results ready-up and broadcasts it to the party.</summary>
    int32_t SendCampaignResultsReady();

    /// <summary>Whether every currently connected friendly player is ready to leave campaign results.</summary>
    bool AllCampaignResultsReady() const;

    /// <summary>Campaign results ready-player count followed by the connected friendly player count.</summary>
    std::pair<int32_t, int32_t> CampaignResultsReadiness() const;

    int32_t SendPlayerCheckIn();

    /// <summary>The server's setup message to <paramref name="toID"/> (0 = everyone): the group ids.</summary>
    int32_t SendPlayerSetup(uint32_t toID, uint32_t innerSphereGroupID, uint32_t clanGroupID);

    int32_t SendStartPlanning();

    int32_t SendReadyForBattle(bool isReady = true);
    int32_t SendCampaignDeploymentReadyChanged(int32_t checkInId, bool isReady);
    bool IsReadyForBattle(int32_t playerNumber) const;
    bool CampaignUnreadyCooldownActive(int32_t playerNumber) const;
    void RecordCampaignDeploymentReadyChange(int32_t playerNumber, bool isReady);
    void ResetCampaignDeploymentReadyCooldowns();
    void SendResetCampaignDeploymentReady();

    /// <summary>Only the host may select or activate campaign co-op tactical support.</summary>
    [[nodiscard]] bool CanUseTacticalSupport() const { return !CooperativeCampaign || IsServer; }

    /// <summary>
    /// Campaign co-op reserves commanders 0-2 for the human players; the authored mission commanders (and so the
    /// strikes its scripts call) run as commanders 3-5.
    /// </summary>
    static constexpr int32_t FirstScriptedCommanderId = 3;

    /// <summary>
    /// Whether a commander is one of the human players (0-2) rather than the mission's own: the Clan (4), the authored
    /// allies (5) and the rest. Only a human player's units go home into the company when a campaign mission ends; an
    /// allied AI mech shares the players' team but is the mission's (MIS0501's "Allied Veteran" Catapults were saved
    /// into the company as if they were the players' own).
    /// </summary>
    static constexpr bool IsCampaignPlayerCommander(int32_t commanderId)
    {
        return commanderId >= 0 && commanderId < FirstScriptedCommanderId;
    }

    /// <summary>
    /// Whether a co-op campaign player may edit a company unit in the Mech Bay: only the player it is assigned to.
    /// Host authority over the shared simulation does not extend to editing a guest's mechs. An unassigned unit
    /// (owner id 0) can be edited by the host only.
    /// </summary>
    static constexpr bool CanEditCampaignUnit(uint32_t myPlayerId, uint32_t ownerPlayerId, bool isHost)
    {
        return ownerPlayerId == myPlayerId || (ownerPlayerId == 0 && isHost);
    }

    /// <summary>
    /// The commander (player number 0-2) that owns scripted player-side units such as rescue targets and reinforcements:
    /// always the host's. Authored FITs give these units commander 0, which is the host only when the host happens to
    /// hold slot 0; an unknown host number falls back to 0.
    /// </summary>
    static constexpr int32_t ScriptedPlayerPartCommander(int32_t hostPlayerNumber)
    {
        return hostPlayerNumber >= 0 && hostPlayerNumber < FirstScriptedCommanderId ? hostPlayerNumber : 0;
    }

    /// <summary>
    /// Whether a scenario part is one of the players' company mechs in campaign co-op: a player part that exists and is
    /// active at the start. An authored player-side unit that starts inactive (a rescue target such as MIS0103's
    /// Raven) is not.
    /// </summary>
    static constexpr bool IsCampaignCompanyPart(bool playerPart, int32_t active, int32_t exists)
    {
        return playerPart && active != 0 && exists != 0;
    }

    /// <summary>
    /// Which of the <paramref name="count"/> local movers the starting camera looks at: the first company mech, or
    /// the first mover when there is none. Scripted rescues owned by the host (the Raven) are local movers too, and
    /// sort ahead of the company by part number, so the first mover alone put the host's camera on her.
    /// </summary>
    template <typename IsCompany> static int32_t StartCameraMoverIndex(int32_t count, IsCompany isCompany)
    {
        for (int32_t index = 0; index < count; index++)
        {
            if (isCompany(index))
            {
                return index;
            }
        }

        return 0;
    }

    /// <summary>
    /// Single-player gives the scripted Clan commander 999 of each support type. In campaign co-op the scripted
    /// commanders get the same, so authored CallStrike/CallStrikeEx calls are not dropped for want of a charge; they
    /// never draw on the players' shared pool.
    /// </summary>
    static constexpr int32_t ScriptedCommanderSupportCharges = 999;

    /// <summary>Player-artillery messages are remote requests; campaign support is host-only.</summary>
    [[nodiscard]] bool CanAcceptPlayerArtilleryRequest() const { return !CooperativeCampaign; }

    /// <summary>Campaign tactical support is a shared pool owned by the host's commander.</summary>
    [[nodiscard]] static int32_t TacticalSupportForPlayer(bool cooperativeCampaign, int32_t playerNumber,
                                                           int32_t hostPlayerNumber, int32_t sideSupport)
    {
        return !cooperativeCampaign || playerNumber == hostPlayerNumber ? sideSupport : 0;
    }

    /// <summary>
    /// The commander that owns the shared campaign support pool on this client: the host's player number, or -1 before
    /// the generated scenario has named it. Every client holds a copy; only the host's spends are authoritative.
    /// </summary>
    int32_t TacticalSupportCommanderId = -1;

    /// <summary>
    /// The host's player number as this client sees it. A guest cannot use <see cref="CheckInId"/> for this: that is the
    /// guest's own number. Returns -1 when the host's player is not (yet) known.
    /// </summary>
    [[nodiscard]] int32_t HostPlayerNumber() const;

    int32_t SendPrepareScenario();

    /// <summary>
    /// Records the new server <paramref name="serverID"/>; a machine that just became server announces it and takes
    /// over the movers' orders.
    /// </summary>
    void SetServer(uint32_t serverID);

    /// <summary>The server starts the scenario on every machine.</summary>
    int32_t SendStartScenario(std::span<const int32_t> playerValues, std::string_view missionName);

    int32_t SendEndScenario(int32_t result);

    /// <summary>Sends a player's tactical order for its movers or groups to the server.</summary>
    int32_t SendPlayerOrder(MCTacticalOrder& order, bool sortMovers, std::span<const int32_t> moverParts,
                            std::span<const std::weak_ptr<MCMoverGroup>> groups, bool queuePlayerOrder);

    int32_t SendPlayerMoverGroup(int32_t groupId, std::span<const std::shared_ptr<MCMover>> movers, int32_t pointIndex);

    int32_t SendPlayerArtillery(int32_t strikeType, const MCVector3D& location, int32_t seconds);

    /// <summary>Broadcasts every rostered mover's move chunk, status chunk and its pilot's order id.</summary>
    int32_t SendMoverUpdate();

    int32_t SendTurretUpdate();

    int32_t SendMoverWeaponFireUpdate();

    int32_t SendTurretWeaponFireUpdate();

    int32_t SendMoverCriticalHitUpdate();

    int32_t SendWeaponHitUpdate();

    int32_t SendWorldStateUpdate();

    int32_t SendFileInquiry(std::string_view fileName);

    /// <summary>The server's per-frame sends: world state and weapons, movers and turrets, each on its timer.</summary>
    int32_t UpdateClients();

    int PlayersInSession() const;

    /// <summary>The ids of the players in this machine's team group, or none without the group.</summary>
    std::optional<std::vector<uint32_t>> PlayersOnHomeTeam() const;

    /// <summary>The ids of the players in the other team's group, or none without the group.</summary>
    std::optional<std::vector<uint32_t>> PlayersOnEnemyTeam() const;

    bool IsMyTeammate(uint32_t playerID) const;

    /// <summary>Whether a numbered session player belongs to the host's configured campaign team.</summary>
    bool IsCampaignParticipant(uint32_t playerID) const;

    /// <summary>Whether every numbered player has checked in.</summary>
    bool AllPlayersCheckedIn();

    void SwitchServers();

    /// <summary>Handles player <paramref name="playerID"/> leaving: host and server hand-over, messages, ending a lone game.</summary>
    void PlayerLeftGame(uint32_t playerID);

    void LeaveSession();

    /// <summary>Clears the rosters, check-ins, teams, timers and queues for the next game.</summary>
    void ResetForNewGame();

    /// <summary>Clears mission-scoped network rosters before loading another cooperative campaign scenario.</summary>
    void ResetScenarioRosters();

    /// <summary>Clears everything <see cref="ResetForNewGame"/> does and the groups, ids, names and roles.</summary>
    void InitStartupParameters();

    /// <summary>Starts a guaranteed message of <paramref name="type"/> in the message buffer.</summary>
    void StartGuaranteedMessage(MCMPMessageType type);

    /// <summary>
    /// Starts a guaranteed message of <paramref name="type"/> in the message buffer and returns it as a
    /// <typeparamref name="T"/>, for <see cref="PutMessage"/> once its fields are set.
    /// </summary>
    /// <remarks>
    /// The fields hold what the buffer holds: the original wrote only the fields it set, so the others keep the bytes of
    /// the last message built there.
    /// </remarks>
    template <class T> T StartGuaranteedMessage(MCMPMessageType type)
    {
        StartGuaranteedMessage(type);
        return ReadLinkupMessage<T>(MsgBuffer);
    }

    /// <summary>Starts a plain message of <paramref name="type"/> in the message buffer.</summary>
    void StartPlainMessage(MCMPMessageType type);

    /// <summary>Writes the message layout <paramref name="message"/> at the start of the message buffer.</summary>
    template <class T> void PutMessage(const T& message)
    {
        static_assert(std::is_trivially_copyable_v<T> && sizeof(T) <= MsgBufferSize);
        std::memcpy(MsgBuffer.data(), &message, sizeof(T));
    }

    /// <summary>The first <paramref name="size"/> bytes of the message buffer.</summary>
    std::span<const uint8_t> Built(size_t size) const { return std::span(MsgBuffer).first(size); }

    /// <summary>The first <paramref name="size"/> bytes of the message buffer, for a send (which may set its flags).</summary>
    std::span<uint8_t> Outgoing(size_t size) { return std::span(MsgBuffer).first(size); }

    std::unique_ptr<MCSessionManager> SessionManager;
    /// <summary>Where messages are built.</summary>
    std::array<uint8_t, MsgBufferSize> MsgBuffer{};
    uint32_t AllPlayerGroupID = 0;
    uint32_t InnerSphereGroupID = 0;
    uint32_t ClanGroupID = 0;
    /// <summary>The group of this machine's team (one of the two above).</summary>
    uint32_t HomeTeamGroupID = 0;
    uint32_t EnemyTeamGroupID = 0;
    /// <summary>The server's DPID.</summary>
    uint32_t ServerID = 0;
    /// <summary>The host's DPID (SendToHost; the server takes over when the host leaves).</summary>
    uint32_t HostID = 0;
    int32_t NumLocalMovers = 0;
    int32_t NumMovers = 0;
    int32_t NumTurrets = 0;
    /// <summary>The movers this machine controls.</summary>
    std::array<std::weak_ptr<MCMover>, MaxLocalMovers> LocalMovers{};
    /// <summary>Every synchronised mover, by roster index.</summary>
    std::array<std::weak_ptr<MCMover>, MaxMovers> MoverRoster{};
    /// <summary>Per player number: its movers.</summary>
    std::array<std::array<std::weak_ptr<MCMover>, MaxLocalMovers>, MaxLinkupPlayers> PlayerMoverRoster{};
    /// <summary>Every synchronised turret, by roster index.</summary>
    std::array<std::weak_ptr<MCTurret>, MaxTurrets> TurretRoster{};
    /// <summary>
    /// Set around a send to have this machine also handle the message itself (the host's own chat, setup, start
    /// planning, ...).
    /// </summary>
    bool HandleOwnMessages = false;
    /// <summary>Whether this machine is the server.</summary>
    bool IsServer = false;
    /// <summary>Whether this machine hosted the session.</summary>
    bool IsHost = false;
    /// <summary>An authored multiplayer co-op match, distinct from the campaign co-op adapter.</summary>
    bool Cooperative = false;
    /// <summary>Whether the current multiplayer session is using the campaign co-op adapter.</summary>
    bool CooperativeCampaign = false;
    /// <summary>Host-ordered shared-wallet/profile revision used to reject stale concurrent refit requests.</summary>
    uint32_t CooperativeCampaignRevision = 0;
    /// <summary>The host's campaign save as it stood immediately before the current mission launched.</summary>
    std::vector<uint8_t> CooperativeCampaignMissionStartSave;
    /// <summary>The campaign save basename paired with the mission-start snapshot.</summary>
    std::string CooperativeCampaignMissionStartSaveName;
    /// <summary>The next per-client request number for host-validated campaign shop purchases.</summary>
    uint32_t CampaignPurchaseRequestID = 0;
    /// <summary>The host's next accepted purchase sequence, sent to peers for ordered, duplicate-safe application.</summary>
    uint32_t CampaignPurchaseSequence = 0;
    /// <summary>The last host purchase sequence applied on this peer.</summary>
    uint32_t LastCampaignPurchaseSequence = 0;
    /// <summary>Next unique transfer id for locally sent co-op campaign unit profiles.</summary>
    uint32_t CampaignUnitProfileTransferID = 0;
    /// <summary>In-progress reliable unit profile transfers, keyed by sender id and transfer id.</summary>
    std::unordered_map<uint64_t, MCCampaignUnitProfileTransfer> CampaignUnitProfileTransfers;
    /// <summary>Next unique transfer id for host campaign salvage snapshots.</summary>
    uint32_t CampaignMechSalvageTransferID = 0;
    /// <summary>In-progress reliable salvage snapshot transfers, keyed by sender id and transfer id.</summary>
    std::unordered_map<uint64_t, MCCampaignMechSalvageTransfer> CampaignMechSalvageTransfers;
    /// <summary>Captured salvage-bearing mission objects already confirmed in this campaign mission instance.</summary>
    std::unordered_set<int32_t> CampaignCapturedCrateParts;
    /// <summary>Results received before the local campaign summary has gathered its pilot rows.</summary>
    std::unordered_map<std::string, MCCampaignPilotResultsState> PendingCampaignPilotResults;
    /// <summary>Whether this peer has captured pre-mission pilot values for its current campaign result screen.</summary>
    bool CampaignPilotResultsGathered = false;
    /// <summary>Host monotonic counter and current shared id for co-op campaign tactical instances.</summary>
    uint32_t CampaignMissionInstanceCounter = 0;
    uint32_t ActiveCampaignMissionInstance = 0;
    /// <summary>Guest: the difficulty the host announced for this session (0-2), or -1 before it has.</summary>
    int32_t HostDifficulty = -1;
    /// <summary>Guest: this machine's own difficulty setting while <see cref="HostDifficulty"/> is in force.</summary>
    int32_t OwnDifficulty = -1;
    /// <summary>Guest: the host's launch options (MCMPCampaignHostOption... bits) from its difficulty
    /// message.</summary>
    uint8_t HostOptions = 0;
    /// <summary>Guest: whether <see cref="HostOptions"/> has come yet (its first value is logged).</summary>
    bool HostOptionsKnown = false;
    /// <summary>Host: the last pause toggle sent. Guest: the last one applied (older ones are dropped).</summary>
    uint32_t CampaignPauseSequence = 0;
    /// <summary>When (<c>MCPort::Milliseconds</c>) this machine went into the current pause.</summary>
    uint32_t CampaignPauseStartedMs = 0;
    /// <summary>Host: when the pause was last toggled, and whether it has been yet (the cooldown skips the first).</summary>
    uint32_t CampaignPauseToggledMs = 0;
    bool CampaignPauseToggled = false;
    /// <summary>Host: the guests that reported this mission instance's start-up over. Guest: whether this one did.</summary>
    std::unordered_set<uint32_t> CampaignStartupDone;
    bool CampaignStartupReported = false;
    /// <summary>Host: the last unit transfer sent. Guest: the last one applied (older ones are dropped).</summary>
    uint32_t CampaignUnitTransferSequence = 0;
    /// <summary>
    /// The scenario part ids of the units whose command passed to someone other than the player they belong to. After
    /// the mission they go to the host, to be handed out again.
    /// </summary>
    std::unordered_set<int32_t> CampaignTradedParts;
    /// <summary>Per player number: which command slots a transfer has freed, and when (host).</summary>
    std::array<std::array<MCCoopUnitTransfer::SlotState, MaxLocalMovers>, MaxLinkupPlayers> CampaignTransferSlots{};
    /// <summary>
    /// Host: set when the start-scenario message goes out; the first network update of the running mission then takes
    /// over the units of players who are not there (<see cref="TakeOverAbsentCampaignPlayersUnits"/>).
    /// </summary>
    bool CampaignAbsentTakeoverPending = false;
    /// <summary>Host: which authored reveals went out when. Guest: the reveals the host keeps repeating.</summary>
    CampaignMapRevealSendThrottle CampaignMapRevealSends;
    CampaignMapRevealStanding CampaignMapRevealsStanding;
    uint32_t CampaignObjectiveUpdateSequence = 0;
    uint32_t LastCampaignObjectiveUpdateSequence = 0;
    bool CampaignObjectiveResultsReceived = false;
    int32_t _CampaignObjectiveResourcePointsEarned = 0;
    /// <summary>
    /// When (<c>MCPort::Milliseconds</c>) each script sound, by kind and id, was last sent to the guests (host) or
    /// played (guest).
    /// </summary>
    std::map<std::pair<uint8_t, int32_t>, uint32_t> CampaignScriptSoundPlayedMs;
    /// <summary>Bytes of the host's current post-mission campaign save being received.</summary>
    std::vector<uint8_t> CooperativeCampaignSaveTransfer;
    std::string CooperativeCampaignSaveTransferName;
    uint32_t CooperativeCampaignSaveTransferFingerprint = 0;
    uint8_t CooperativeCampaignSaveTransferPurpose = 0;
    uint32_t CooperativeCampaignSaveExpectedSize = 0;
    uint32_t CooperativeCampaignSaveReceivedSize = 0;
    bool CooperativeCampaignSaveReceived = false;
    /// <summary>The startup company save was verified locally before accepting the start-match message.</summary>
    bool CooperativeCampaignIdentitySaveReceived = false;
    /// <summary>True only after this peer accepts the required campaign mover protocol version.</summary>
    bool CooperativeCampaignProtocolCompatible = false;
    uint32_t CooperativeCampaignIdentitySaveFingerprint = 0;
    std::string CooperativeCampaignIdentitySaveName;
    /// <summary>A host advance arrived before the complete campaign save transfer finished.</summary>
    bool CooperativeCampaignAdvancePending = false;
    /// <summary>Per player slot: ready to leave the current co-op mission results screen.</summary>
    std::array<bool, MaxLinkupPlayers> CampaignResultsReady{};
    /// <summary>Raised only while applying a host-accepted purchase, so callbacks do not submit it again.</summary>
    bool ApplyingCampaignPurchaseCommit = false;
    /// <summary>Set when the host left and the server took over.</summary>
    bool HostLeft = false;
    /// <summary>This machine's check-in id (player slot; -1 until known, 0 on a scripted server).</summary>
    int32_t CheckInId = -1;
    /// <summary>This machine's team (-1 until chosen).</summary>
    int32_t HomeTeam = -1;
    /// <summary>
    /// Port: who is on each team, the tech bases and the points pools the mech bay starts from. Set as the match starts
    /// (the session screen's start, or a configured match's); the mech bay reads it, never the session screen.
    /// </summary>
    MPMatchState Match;
    std::string SessionName;
    std::string PlayerName;
    /// <summary>Per player number: checked in (the DPID on a scripted server).</summary>
    std::array<int32_t, MaxLinkupPlayers> PlayerCheckedIn{};
    /// <summary>
    /// Co-op campaign: the players who joined the match and then left it (by their id). The ready check no longer waits
    /// for them; a player who has not joined yet is not in this set, and is still waited for.
    /// </summary>
    std::unordered_set<uint32_t> CampaignDepartedPlayers;
    /// <summary>Per player number: the earliest time an accepted Ready state may be reversed.</summary>
    std::array<std::chrono::steady_clock::time_point, MaxLinkupPlayers> CampaignUnreadyAvailableAt{};
    static constexpr std::chrono::milliseconds CampaignReadyCooldown{750};
    /// <summary>Per player number: set by message 45 (SessionScreen::SomeoneCheckedIn).</summary>
    std::array<int32_t, MaxLinkupPlayers> PlayerSessionCheckIn{};
    /// <summary>Set by the start-planning message: the players are in logistics.</summary>
    bool InLogistics = false;
    /// <summary>Whether a mission runs (UpdateClients only sends then).</summary>
    bool InMission = false;
    /// <summary>
    /// Set by the prepare-scenario message and cleared once the scenario starts: a dropped connection then ends the
    /// scenario instead of going back to the session screen.
    /// </summary>
    bool PrepareScenarioReceived = false;
    /// <summary>The scenario result the end-scenario message carried.</summary>
    int32_t ScenarioResult = 0;
    /// <summary>Each player's DPID and team.</summary>
    std::array<MCMPPlayerTeam, MaxLinkupPlayers> PlayerTeams{};
    /// <summary>The chat handler (HandleAppChat; the logistics screens and the mission install their own).</summary>
    std::function<void(MCFidpMessage& msg)> ChatCallback;
    /// <summary>scenarioTime of the next mover update.</summary>
    float NextMoverUpdateTime = 0;
    /// <summary>Seconds between mover updates.</summary>
    float MoverUpdateFrequency = 0;
    /// <summary>The number of the next mover update (receivers drop older ones).</summary>
    uint16_t MoverUpdateSequence = 0;
    float NextTurretUpdateTime = 0;
    float TurretUpdateFrequency = 0;
    /// <summary>The number of the next turret update (receivers drop older ones).</summary>
    uint16_t TurretUpdateSequence = 0;
    float NextWorldStateUpdateTime = 0;
    float WorldStateUpdateFrequency = 0;
    /// <summary>
    /// The update periods in seconds, as InitUpdateFrequencies settled them: mover updates, turret updates, world-state
    /// (and weapon) updates.
    /// </summary>
    std::array<float, 3> BroadcastFrequencies{};
    /// <summary>Queued packed weapon-hit chunks.</summary>
    std::vector<uint32_t> WeaponHitChunks;
    /// <summary>Queued packed world-state chunks.</summary>
    std::vector<uint32_t> WorldStateChunks;
    /// <summary>Per world-state type: how many were queued since the last update (statistics).</summary>
    std::array<int32_t, MCWorldStateChunk::NumTypes> WorldStateChunkTally{};
};

/// <summary>The multiplayer game, or null in a single-player game.</summary>
std::shared_ptr<MCMultiPlayer> MultiPlayer();

/// <summary>Shows the "connecting" dialog of the logistics screen.</summary>
void ShowConnectStatus();

/// <summary>Hides the "connecting" dialog.</summary>
void DestroyConnectStatusWindow();

/// <summary>Reads the Multiplayer block of the game system file (WarpFactor).</summary>
int32_t LoadMultiplayerGameSystem(MCFitIniFile& file);
