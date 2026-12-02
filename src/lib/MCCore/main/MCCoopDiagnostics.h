#pragma once

#include <cstdint>
#include <format>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>

/// <summary>Writes a co-op campaign event to SDL logging and the current user's persistent diagnostic log.</summary>
void LogCooperativeCampaignDiagnostic(std::string_view message);

/// <summary>
/// The co-op campaign mission the diagnostics are about now: its mission instance number, the same on the host and the
/// guests (0 outside a co-op mission).
/// </summary>
uint32_t CooperativeDiagnosticMission();

/// <summary>
/// Port diagnostic (co-op Mech Bay): the shared parts stock as "master:count" pairs in master order, the parts with a
/// count of 0 left out. Night of 2026-11-19/20: a guest's stock held one more of part 143 than the host's for one Mech
/// Bay visit, and no machine logged the stock changes it made itself or what it held after a load.
/// </summary>
inline std::string MCCoopStockList(const std::map<int32_t, int32_t>& counts)
{
    std::string list;

    for (const auto& [master, count] : counts)
    {
        if (count != 0)
        {
            list += std::format("{}{}:{}", list.empty() ? "" : ",", master, count);
        }
    }

    return list;
}

/// <summary>A checksum of <see cref="MCCoopStockList"/> (FNV-1a), to compare two machines' stock in one glance.</summary>
inline uint32_t MCCoopStockChecksum(const std::map<int32_t, int32_t>& counts)
{
    uint32_t hash = 2166136261u;

    for (const char ch : MCCoopStockList(counts))
    {
        hash = (hash ^ static_cast<uint8_t>(ch)) * 16777619u;
    }

    return hash;
}

/// <summary>What changed between two stocks, as "master:before->after" in master order; empty when nothing did.</summary>
inline std::string MCCoopStockChanges(const std::map<int32_t, int32_t>& before, const std::map<int32_t, int32_t>& after)
{
    std::map<int32_t, std::pair<int32_t, int32_t>> both;

    for (const auto& [master, count] : before)
    {
        both[master].first = count;
    }

    for (const auto& [master, count] : after)
    {
        both[master].second = count;
    }

    std::string changes;

    for (const auto& [master, counts] : both)
    {
        if (counts.first != counts.second)
        {
            changes += std::format("{}{}:{}->{}", changes.empty() ? "" : ",", master, counts.first, counts.second);
        }
    }

    return changes;
}

/// <summary>
/// Port diagnostic: a "write this line once" memory that starts afresh with each co-op mission. A sitting plays several
/// missions in one process and they reuse the same part numbers (the Clan's units start at 2048 in every mission), so a
/// memory kept for the whole sitting left the second and later missions' logs without these lines (review of
/// 2026-11-19, finding 4).
/// </summary>
template <typename Key> class MCOncePerMission
{
public:
    /// <summary>True the first time <paramref name="key"/> is seen in the current mission.</summary>
    bool First(const Key& key) { return First(CooperativeDiagnosticMission(), key); }

    /// <summary>True the first time <paramref name="key"/> is seen in mission <paramref name="mission"/>.</summary>
    bool First(uint32_t mission, const Key& key)
    {
        if (mission != _Mission)
        {
            _Mission = mission;
            _Seen.clear();
        }

        return _Seen.insert(key).second;
    }

private:
    uint32_t _Mission = 0;
    std::set<Key> _Seen;
};

/// <summary>As <see cref="MCOncePerMission"/>, counting how often each key has been seen in the mission.</summary>
template <typename Key> class MCCountPerMission
{
public:
    /// <summary>Counts one more <paramref name="key"/> in the current mission and returns its count (1 the first time).</summary>
    int64_t Next(const Key& key) { return Next(CooperativeDiagnosticMission(), key); }

    /// <summary>Counts one more <paramref name="key"/> in mission <paramref name="mission"/> and returns its count.</summary>
    int64_t Next(uint32_t mission, const Key& key)
    {
        if (mission != _Mission)
        {
            _Mission = mission;
            _Counts.clear();
        }

        return ++_Counts[key];
    }

private:
    uint32_t _Mission = 0;
    std::map<Key, int64_t> _Counts;
};

/// <summary>
/// Port diagnostic (co-op, play session of 2026-11-24): the first damage building <paramref name="partId"/>
/// takes in a mission on this machine, once per part. In the first MIS0504 the host's script saw a barracks damaged
/// (getobjectdamage above 0) and sounded the general alarm, the guest's never did, and neither log held a hit on any
/// building at that moment. <paramref name="how"/> names the path: a weapon hit this machine sends on ("hit-sent"), one
/// it applies without sending (a guest taking the host's hit, "hit"), or a repair bay's spent points ("repair-points",
/// which no message carries). <paramref name="attackerPart"/> is -1 when nothing fired (burning, a collision).
/// </summary>
inline void LogCooperativeBuildingFirstDamage(int32_t partId, int32_t objectClass, std::string_view how, float before,
                                              float after, float level, int32_t attackerPart, bool host, float time)
{
    static MCOncePerMission<int32_t> logged;

    if (after <= before || !logged.First(partId))
    {
        return;
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCMP_BUILDING;event=first-damage;t={:.1f};part={};class={};how={};before={:.2f};after={:.2f};level={:.0f};"
        "attacker={};role={}",
        time, partId, objectClass, how, before, after, level, attackerPart, host ? "host" : "guest"));
}

/// <summary>
/// Whether the co-op mission is a different one from <paramref name="lastMission"/> (which is updated): the periodic
/// diagnostics begin again then, as well as when the mission clock runs back.
/// </summary>
inline bool CooperativeDiagnosticMissionChanged(uint32_t& lastMission)
{
    const uint32_t mission = CooperativeDiagnosticMission();

    if (mission == lastMission)
    {
        return false;
    }

    lastMission = mission;
    return true;
}
