#include "stdafx.h"
#include <unordered_map>
#include "abl/MCAblRoutineList.h"
#include "ai/MCMoveSystem.h"
#include "gui/MCGuiSystem.h"
#include "iface/MCTacticalInterface.h"
#include "lib/MCDice.h"
#include "lib/MCFatal.h"
#include "lib/MCFile.h"
#include "lib/MCFrameOfRef.h"
#include "lib/MCVector2D.h"
#include "main/MCCoopDiagnostics.h"
#include "mission/MCScenario.h"
#include "network/MCMultiPlayer.h"
#include "object/MCArtillery.h"
#include "object/MCArtilleryType.h"
#include "object/MCArtilleryChunk.h"
#include "object/MCCameraDrone.h"
#include "object/MCCameraDroneType.h"
#include "object/MCBuilding.h"
#include "object/MCBuildingType.h"
#include "object/MCBuildingMarines.h"
#include "object/MCCommander.h"
#include "object/MCObjectDrawing.h"
#include "object/MCMiscTerrainObject.h"
#include "object/MCMiscTerrainObjectType.h"
#include "object/MCMasterComponent.h"
#include "object/MCForces.h"
#include "object/MCContactSystem.h"
#include "object/MCBigGameObject.h"
#include "object/MCGate.h"
#include "object/MCGateType.h"
#include "object/MCMoverGroup.h"
#include "object/MCGroundVehicle.h"
#include "object/MCGroundVehicleType.h"
#include "object/MCGroundVehicleGameSystem.h"
#include "object/MCMover.h"
#include "object/MCMoverGameSystem.h"
#include "object/MCObjectSystem.h"
#include "object/MCObjectQueue.h"
#include "object/MCObjectType.h"
#include "object/MCTreeBuilding.h"
#include "object/MCTreeBuildingType.h"
#include "object/MCTerrainObject.h"
#include "object/MCTerrainObjectType.h"
#include "object/MCTrain.h"
#include "object/MCTrainCar.h"
#include "object/MCTrainCarType.h"
#include "object/MCTrainManager.h"
#include "object/MCTurret.h"
#include "object/MCTurretType.h"
#include "object/MCMechWarrior.h"
#include "sound/MCRadio.h"
#include "sound/MCSoundSystem.h"
#include "sprite/MCVfxAppearance.h"
#include "sprite/MCVfxBuildingAppearance.h"
#include "terrain/MCTacticalMap.h"
#include "terrain/MCTerrain.h"

// The helpers the routines share, and the dispatch from a routine key to its routine.

auto IsMover(const MCBaseObject& object) -> bool
{
    MCObjectClass objectClass = object.ObjectClass;
    return objectClass == MCObjectClass::BattleMech || objectClass == MCObjectClass::GroundVehicle ||
           objectClass == MCObjectClass::Elemental || objectClass == MCObjectClass::Mover;
}

auto FindObject(MCAblRuntime& abl, int32_t partId, bool* usedLegacyGroupAlias, bool preferAuthoredForces,
                bool preferHumanDirect)
    -> std::shared_ptr<MCGameObject>
{
    if (usedLegacyGroupAlias != nullptr)
    {
        *usedLegacyGroupAlias = false;
    }

    if (partId == -1)
    {
        return abl.Brain.Object();
    }

    std::shared_ptr<MCBaseObject> object;
    bool legacyGroupAliasAmbiguous = false;

    // Authored mission scripts often refer to a mover by its legacy, part-id encoded commander/group/member
    // position (0x200 + (commander * 32 + group) * 12 + member). Co-op may move that authored unit to another
    // commander's runtime roster and assign it a different tactical part ID, so the numeric part lookup can point
    // at the wrong roster entry even though the authored group slot still contains the mover. Resolve legacy IDs
    // through the group slot on the same team. Keep normal PvP/single-player lookup unchanged.
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    const std::shared_ptr<MCGameObject> callerObject = abl.Brain.Object();
    const bool callerIsUnitBrain = callerObject != nullptr && IsMover(*callerObject);
    if (multiplayer != nullptr &&
        ShouldApplyLegacyGroupAlias(multiplayer->CooperativeCampaign, partId, callerIsUnitBrain))
    {
        constexpr int32_t MembersPerGroup = 12;
        constexpr int32_t GroupsPerCommander = MCCommander::MaxGroups;
        constexpr int32_t EncodedCommanderStride = GroupsPerCommander * MembersPerGroup;
        const int32_t encodedPartIndex = partId - MCMover::FirstPartId;
        const int32_t commanderId = encodedPartIndex / EncodedCommanderStride;
        const int32_t groupId = (encodedPartIndex / MembersPerGroup) % GroupsPerCommander;
        const int32_t memberId = encodedPartIndex % MembersPerGroup;

        if (commanderId < NumCommanders())
        {
            const std::shared_ptr<MCCommander> authoredCommander = CommanderById(commanderId);
            std::shared_ptr<MCTeam> authoredTeam = authoredCommander != nullptr ? authoredCommander->GetTeam() : nullptr;
            // Status and creation questions name the mission's authored forces. Authored commanders 1 and 2 (Clan and
            // Allied) are held by human players in co-op, whose team is the Inner Sphere's, so take the authored
            // team from the id rather than from whoever holds that commander now.
            if (preferAuthoredForces && multiplayer->CooperativeCampaign)
            {
                // A script can also hold the runtime id of a human player's unit (from getunitmates, contacts, ...),
                // which shares this numeric range. A live mover of a human commander (0-2) at exactly this part id is
                // that unit; authored Clan/Allied units live on commanders 4/5 at shifted ids, so they never match.
                if (preferHumanDirect && commanderId >= 1 && commanderId <= 2)
                {
                    const std::shared_ptr<MCMover> humanDirect =
                        std::dynamic_pointer_cast<MCMover>(ObjectList()->FindObjectFromPart(partId));
                    if (humanDirect != nullptr && IsCooperativeHumanCommander(humanDirect->GetCommanderId()))
                    {
                        return humanDirect;
                    }
                }
                authoredTeam = commanderId == 0   ? InnerSphereTeam()
                               : commanderId == 1 ? ClanTeam()
                               : commanderId == 2 ? AlliedTeam()
                                                  : authoredTeam;
            }
            // Legacy campaign IDs encode the original single-player force commander. Co-op may not create that
            // commander at all, so recover its authored team identity before searching the current commanders.
            if (authoredTeam == nullptr && multiplayer->CooperativeCampaign)
            {
                authoredTeam = commanderId == 0 ? InnerSphereTeam()
                               : commanderId == 1 ? ClanTeam()
                               : commanderId == 2 ? AlliedTeam()
                                                  : nullptr;
            }
            std::shared_ptr<MCMover> mover;
            std::vector<std::string> candidateSlots;
            std::vector<std::shared_ptr<MCMover>> matchingMovers;

            for (int32_t candidateCommanderId = 0; authoredTeam != nullptr && candidateCommanderId < NumCommanders();
                 ++candidateCommanderId)
            {
                const std::shared_ptr<MCCommander> candidate = CommanderById(candidateCommanderId);
                if (candidate == nullptr)
                {
                    continue;
                }

                const std::shared_ptr<MCMoverGroup> group = candidate->GetGroup(groupId);
                const std::shared_ptr<MCMover> occupant = group != nullptr ? group->GetMoverIfPresent(memberId) : nullptr;
                if (occupant != nullptr)
                {
                    const std::shared_ptr<MCTeam> candidateTeam = candidate->GetTeam();
                    const bool sameTeam = candidateTeam == authoredTeam;
                    candidateSlots.push_back(std::format(
                        "commander{}:team{}:part{}:authoredPart{}:sameTeam{}", candidateCommanderId,
                        candidateTeam != nullptr ? candidateTeam->Alignment : -99, occupant->PartId,
                        occupant->IdNumber, sameTeam));
                    if (sameTeam && std::ranges::find(matchingMovers, occupant) == matchingMovers.end())
                    {
                        matchingMovers.push_back(occupant);
                    }
                }
            }

            if (matchingMovers.size() == 1)
            {
                mover = matchingMovers.front();
                object = mover;
                if (usedLegacyGroupAlias != nullptr)
                {
                    *usedLegacyGroupAlias = true;
                }
                static MCOncePerMission<int32_t> loggedLegacyPartIds;
                if (loggedLegacyPartIds.First(partId))
                {
                    LogCooperativeCampaignDiagnostic(std::format(
                        "MCMP: authored legacy mover reference resolved authoredPart={} commander={} group={} "
                        "member={} runtimeCommander={} runtimePart={}",
                        partId, commanderId, groupId, memberId, mover->GetCommanderId(), mover->PartId));
                }
            }
            else if (matchingMovers.size() > 1)
            {
                legacyGroupAliasAmbiguous = true;

                // Diagnostic: an ambiguous alias suppresses the direct lookup below. Log the first occurrence per
                // (part, caller kind) in each mission and then at 100, 1000 and 10000, so the scale is visible without
                // flooding.
                static MCCountPerMission<int64_t> ambiguousCounts;
                const std::shared_ptr<MCGameObject> brainObject = abl.Brain.Object();
                const bool unitBrain = brainObject != nullptr && IsMover(*brainObject);
                const int64_t seen = ambiguousCounts.Next(static_cast<int64_t>(partId) * 2 + (unitBrain ? 1 : 0));
                // Several same-team commanders hold a unit in the decoded slot, so the authored reading is
                // ambiguous. When the runtime part ID names a live mover that is one of those slot occupants, it is
                // that mover: scripts get such IDs from getunitmates, getVehicleID and contacts. Returning nothing
                // here made distancetoobject fall back to its -1 default, which MIS0103's proximity test reads as
                // "close", so the Raven powered up at once. A direct hit that is not a candidate stays unresolved.
                const std::shared_ptr<MCBaseObject> direct = ObjectList()->FindObjectFromPart(partId);
                const std::shared_ptr<MCMover> directMover = std::dynamic_pointer_cast<MCMover>(direct);
                const bool directIsCandidate = IsLegacyAliasCandidate(matchingMovers, directMover);
                if (directIsCandidate)
                {
                    mover = directMover;
                    object = directMover;
                }

                if (seen == 1 || seen == 100 || seen == 1000 || seen == 10000)
                {
                    LogCooperativeCampaignDiagnostic(std::format(
                        "MCMP_IDMAP;event=legacy_lookup_ambiguous;mission={};input_part={};decoded_commander={};"
                        "decoded_group={};decoded_member={};unit_brain={};brain_part={};brain_commander={};"
                        "brain_alignment={};matches={};direct_found={};direct_part={};direct_commander={};"
                        "resolved_direct={};count={}",
                        Scenario() != nullptr ? Scenario()->ScenarioScript : "<none>", partId, commanderId, groupId,
                        memberId, unitBrain, brainObject != nullptr ? brainObject->PartId : -1,
                        brainObject != nullptr ? brainObject->GetCommanderId() : -1,
                        brainObject != nullptr ? brainObject->GetAlignment() : -99, matchingMovers.size(),
                        direct != nullptr, direct != nullptr ? direct->PartId : -1,
                        direct != nullptr ? static_cast<MCGameObject&>(*direct).GetCommanderId() : -1,
                        directIsCandidate, seen));
                }
            }

            // Diagnostic: a mission script's unit number that names nothing, neither through its group slot nor as a
            // part id, once per mission and number. It was kept for 910 alone (a Mobile HQ) until the session of
            // 2026-11-15/16, where 910 failed again in MIS0301 for another reason and nothing showed how many other
            // numbers do. A unit the script has yet to create is listed too, at the first question about it.
            if (mover == nullptr && !legacyGroupAliasAmbiguous)
            {
                // The direct lookup the function ends with, made here so that the line below is only written for a
                // number that names nothing at all.
                object = ObjectList()->FindObjectFromPart(partId);
                static std::unordered_set<int64_t> loggedFailedLegacyLookups;
                const int64_t key =
                    (static_cast<int64_t>(multiplayer->ActiveCampaignMissionInstance) << 32) |
                    static_cast<uint32_t>(partId);
                if (object == nullptr && loggedFailedLegacyLookups.insert(key).second)
                {
                    std::string candidates;
                    for (const std::string& candidate : candidateSlots)
                    {
                        if (!candidates.empty())
                        {
                            candidates += ",";
                        }
                        candidates += candidate;
                    }
                    LogCooperativeCampaignDiagnostic(std::format(
                        "MCMP_IDMAP;event=legacy_lookup;mission={};input_part={};decoded_commander={};"
                        "decoded_group={};decoded_member={};source_team_alignment={};authored_forces={};"
                        "candidate_slots={};result=unresolved",
                        Scenario() != nullptr ? Scenario()->ScenarioScript : "<none>", partId, commanderId, groupId,
                        memberId, authoredTeam != nullptr ? authoredTeam->Alignment : -99, preferAuthoredForces,
                        candidates.empty() ? (matchingMovers.size() > 1 ? "ambiguous" : "none") : candidates));
                }
            }
        }
    }

    // Runtime-authored references (for example, getVehicleID results) already resolve to their current roster slot.
    // Use the direct table only after trying the co-op group mapping so a stale legacy slot cannot mask the authored
    // unit when another mover happens to occupy that old numeric part ID.
    if (object == nullptr && !legacyGroupAliasAmbiguous)
    {
        object = ObjectList()->FindObjectFromPart(partId);
    }

    return std::static_pointer_cast<MCGameObject>(object);
}

auto IsGroupId(int32_t partId) -> bool
{
    return partId >= 1 && partId <= 0x1ff;
}

auto GroupMovers(MCMoverGroup& group) -> std::vector<std::shared_ptr<MCMover>>
{
    return group.GetMovers();
}

namespace
{
    /// <summary>The movers on <paramref name="team"/>'s roster.</summary>
    auto TeamMovers(MCTeam& team) -> std::vector<std::shared_ptr<MCMover>>
    {
        return team.GetRoster();
    }
}

auto GetGroupMovers(int32_t groupId) -> std::vector<std::shared_ptr<MCMover>>
{
    if (groupId < 0x21)
    {
        return GroupMovers(*CommanderById(0)->GetGroup(groupId - 1));
    }

    // Co-op holds authored commanders 1 (Clan) and 2 (Allied) at 4 and 5; 1 and 2 are human players there.
    const bool cooperative = MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign;

    if (groupId >= 0x149 && groupId < 0x169)
    {
        return GroupMovers(*CommanderById(CooperativeAuthoredCommander(cooperative, 2))->GetGroup(groupId - 0x149));
    }

    if (groupId >= 0xa5 && groupId < 0xc5)
    {
        return GroupMovers(*CommanderById(CooperativeAuthoredCommander(cooperative, 1))->GetGroup(groupId - 0xa5));
    }

    if (groupId == 500)
    {
        std::vector<std::shared_ptr<MCMover>> movers = TeamMovers(*InnerSphereTeam());

        // Campaign co-op appends the players' company mechs after the authored parts, so an authored player-side unit
        // such as MIS0103's Raven would come first. Scripts written for the single-player order (company first, then
        // the authored unit) rely on it: MIS0103 skips only the list's last entry when it checks who is close to the
        // Raven, so a Raven in front tests herself at distance 0 and powers up at once. Keep the company first.
        const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        const std::shared_ptr<MCScenario> scenario = Scenario();
        if (multiplayer != nullptr && multiplayer->CooperativeCampaign && scenario != nullptr)
        {
            PutCampaignCompanyFirst(movers,
                                    [&scenario](const std::shared_ptr<MCMover>& mover)
                                    {
                                        const uint32_t part = mover->IdNumber;
                                        return part < scenario->Parts.size() &&
                                               MCMultiPlayer::IsCampaignCompanyPart(scenario->Parts[part].PlayerPart,
                                                                                    scenario->Parts[part].Active,
                                                                                    scenario->Parts[part].Exists);
                                    });
        }

        return movers;
    }

    if (groupId == 0x1f6)
    {
        if (AlliedTeam() == nullptr)
        {
            return {};
        }

        return TeamMovers(*AlliedTeam());
    }

    if (groupId == 0x1f5)
    {
        return TeamMovers(*ClanTeam());
    }

    return {};
}

auto FindWarrior(MCAblRuntime& abl, int32_t warriorIndex) -> std::shared_ptr<MCMechWarrior>
{
    if (warriorIndex == -1)
    {
        return abl.Brain.Warrior();
    }

    if (warriorIndex < 1 || static_cast<uint32_t>(warriorIndex) > Scenario()->NumWarriors())
    {
        return nullptr;
    }

    return Scenario()->Warrior(warriorIndex);
}

auto GetDamageLevel(MCGameObject& object, uint32_t& damageLevel) -> bool
{
    std::shared_ptr<MCObjectType> type = object.GetObjectType();

    switch (object.ObjectClass)
    {
        case MCObjectClass::Building:
        {
            damageLevel = static_cast<MCBuildingType&>(*type).DmgLevel;
            return true;
        }
        case MCObjectClass::Turret:
        {
            damageLevel = static_cast<MCTurretType&>(*type).DmgLevel;
            return true;
        }
        case MCObjectClass::TerrainObject:
        {
            damageLevel = static_cast<MCTerrainObjectType&>(*type).DmgLevel;
            return true;
        }
        case MCObjectClass::TreeBuilding:
        {
            damageLevel = static_cast<MCTreeBuildingType&>(*type).DmgLevel;
            return true;
        }
        case MCObjectClass::MiscTerrainObject:
        {
            auto& miscType = static_cast<MCMiscTerrainObjectType&>(*type);

            switch (static_cast<MCMiscTerrainObject&>(object).Kind)
            {
                case MCMiscTerrainKind::Bridge:
                {
                    damageLevel = miscType.BridgeDmgLevel;
                    return true;
                }
                case MCMiscTerrainKind::Forest:
                {
                    damageLevel = miscType.ForestDmgLevel;
                    return true;
                }
                case MCMiscTerrainKind::Wall:
                {
                    damageLevel = miscType.WallDmgLevel;
                    return true;
                }
                case MCMiscTerrainKind::MediumWall:
                {
                    damageLevel = miscType.MediumWallDmgLevel;
                    return true;
                }
                case MCMiscTerrainKind::LightWall:
                {
                    damageLevel = miscType.LightWallDmgLevel;
                    return true;
                }
                default:
                    return false;
            }
        }

        default:
            return false;
    }
}

namespace
{
    /// <summary>Runs a routine and gives its result type.</summary>
    using MCAblRoutineHandler = std::function<MCAblTypeId(MCAblRuntime&)>;

    /// <summary>A routine with a result type.</summary>
    template <auto Routine> auto Value(MCAblRuntime& abl) -> MCAblTypeId
    {
        return Routine(abl);
    }

    /// <summary>A routine the dispatch gives no result type (whatever it returns).</summary>
    template <auto Routine> auto Void(MCAblRuntime& abl) -> MCAblTypeId
    {
        Routine(abl);
        return MCAblTypeId::None;
    }

    /// <summary>getweaponsready, getweaponslocked, getweaponsinrange.</summary>
    template <MCAblRoutineKey Key> auto Weapons(MCAblRuntime& abl) -> MCAblTypeId
    {
        return ExecHbGetWeapons(abl, Key);
    }

    /// <summary>The routine of each key that has one (the original's execStandardRoutineCall switch).</summary>
    const auto Handlers = []
    {
        std::array<MCAblRoutineHandler, static_cast<size_t>(MCAblRoutineKey::Count)> table{};
        auto set = [&](MCAblRoutineKey key, MCAblRoutineHandler handler)
        { table[static_cast<size_t>(key)] = std::move(handler); };
        set(MCAblRoutineKey::Return, Void<ExecStdReturn>);
        set(MCAblRoutineKey::Print, Void<ExecStdPrint>);
        set(MCAblRoutineKey::Concat, Value<ExecStdConcat>);
        set(MCAblRoutineKey::Abs, Value<ExecStdAbs>);
        set(MCAblRoutineKey::Round, Value<ExecStdRound>);
        set(MCAblRoutineKey::Sqrt, Value<ExecStdSqrt>);
        set(MCAblRoutineKey::Trunc, Value<ExecStdTrunc>);
        set(MCAblRoutineKey::Random, Value<ExecStdRandom>);
        set(MCAblRoutineKey::SetMaxLoops, Value<ExecStdSetMaxLoops>);
        set(MCAblRoutineKey::Fatal, Value<ExecStdFatal>);
        set(MCAblRoutineKey::Assert, Value<ExecStdAssert>);
        set(MCAblRoutineKey::GetModuleHandle, Value<ExecStdGetModHandle>);
        set(MCAblRoutineKey::GetId, Value<ExecHbGetId>);
        set(MCAblRoutineKey::GetTime, Value<ExecHbGetTime>);
        set(MCAblRoutineKey::GetTimeLeft, Value<ExecHbGetTimeLeft>);
        set(MCAblRoutineKey::GetWarriorStatus, Value<ExecHbGetWarriorStatus>);
        set(MCAblRoutineKey::SelectUnit, Value<ExecHbSelectUnit>);
        set(MCAblRoutineKey::SelectWarrior, Value<ExecHbSelectWarrior>);
        set(MCAblRoutineKey::SelectObject, Value<ExecHbSelectObject>);
        set(MCAblRoutineKey::GetContacts, Value<ExecHbGetContacts>);
        set(MCAblRoutineKey::GetEnemyCount, Value<ExecHbGetEnemyCount>);
        set(MCAblRoutineKey::SelectContact, Value<ExecHbSelectContact>);
        set(MCAblRoutineKey::GetContactId, Value<ExecHbGetContactId>);
        set(MCAblRoutineKey::IsContact, Value<ExecHbIsContact>);
        set(MCAblRoutineKey::GetContactStatus, Value<ExecHbGetContactStatus>);
        set(MCAblRoutineKey::GetContactRelativePosition, Value<ExecHbGetContactRelativePosition>);
        set(MCAblRoutineKey::GetTarget, Value<ExecHbGetTarget>);
        set(MCAblRoutineKey::SetTarget, Void<ExecHbSetTarget>);
        set(MCAblRoutineKey::GetWeaponsReady, Weapons<MCAblRoutineKey::GetWeaponsReady>);
        set(MCAblRoutineKey::GetWeaponsLocked, Weapons<MCAblRoutineKey::GetWeaponsLocked>);
        set(MCAblRoutineKey::GetWeaponsInRange, Weapons<MCAblRoutineKey::GetWeaponsInRange>);
        set(MCAblRoutineKey::GetWeaponShots, Value<ExecHbGetWeaponShots>);
        set(MCAblRoutineKey::GetWeaponRanges, Void<ExecHbGetWeaponRanges>);
        set(MCAblRoutineKey::GetObjectPosition, Value<ExecHbGetObjectPosition>);
        set(MCAblRoutineKey::GetIntegerMemory, Value<ExecHbGetMemoryInteger>);
        set(MCAblRoutineKey::GetRealMemory, Value<ExecHbGetMemoryReal>);
        set(MCAblRoutineKey::GetAlarmTriggers, Value<ExecHbGetAlarmTriggers>);
        set(MCAblRoutineKey::GetChallenger, Value<ExecHbGetChallenger>);
        set(MCAblRoutineKey::GetFireRanges, Value<ExecHbGetFireRanges>);
        set(MCAblRoutineKey::GetAttackers, Value<ExecHbGetAttackers>);
        set(MCAblRoutineKey::GetAttackerInfo, Value<ExecHbGetAttackerInfo>);
        set(MCAblRoutineKey::SetChallenger, Value<ExecHbSetChallenger>);
        set(MCAblRoutineKey::GetTimeWithoutOrders, Value<ExecHbGetTimeWithoutOrders>);
        set(MCAblRoutineKey::SetRadio, Void<ExecHbSetRadio>);
        set(MCAblRoutineKey::SetMoveGoal, Value<ExecHbSetMoveGoal>);
        set(MCAblRoutineKey::SetIntegerMemory, Void<ExecHbSetMemoryInteger>);
        set(MCAblRoutineKey::SetRealMemory, Void<ExecHbSetMemoryReal>);
        set(MCAblRoutineKey::HasMoveGoal, Value<ExecHbHasMoveGoal>);
        set(MCAblRoutineKey::HasMovePath, Value<ExecHbHasMovePath>);
        set(MCAblRoutineKey::SortWeapons, Void<ExecHbSortWeapons>);
        set(MCAblRoutineKey::GetVisualRange, Value<ExecHbGetVisualRange>);
        set(MCAblRoutineKey::GetUnitMates, Value<ExecHbGetUnitMates>);
        set(MCAblRoutineKey::GetTacOrder, Value<ExecHbGetTacOrder>);
        set(MCAblRoutineKey::GetLastTacOrder, Value<ExecHbGetLastTacOrder>);
        set(MCAblRoutineKey::SetOrderMode, Value<ExecHbSetOrderMode>);
        set(MCAblRoutineKey::OrderWait, Value<ExecHbWait>);
        set(MCAblRoutineKey::OrderMoveTo, Value<ExecHbMoveToPoint>);
        set(MCAblRoutineKey::OrderMoveToObject, Value<ExecHbMoveToObject>);
        set(MCAblRoutineKey::OrderMoveToContact, Value<ExecHbMoveToContact>);
        set(MCAblRoutineKey::OrderTraversePath, Value<ExecHbOrderPowerUp>);
        set(MCAblRoutineKey::OrderPatrolPath, Value<ExecHbOrderPowerUp>);
        set(MCAblRoutineKey::AttackClosestTarget, Value<ExecHbOrderPowerUp>);
        set(MCAblRoutineKey::AttackPerOrders, Value<ExecHbOrderPowerUp>);
        set(MCAblRoutineKey::Retreat, Value<ExecHbOrderPowerUp>);
        set(MCAblRoutineKey::FireUponEnemyFireOnly, Value<ExecHbOrderPowerUp>);
        set(MCAblRoutineKey::OrderPowerUp, Value<ExecHbOrderPowerUp>);
        set(MCAblRoutineKey::OrderPowerDown, Value<ExecHbOrderPowerDown>);
        set(MCAblRoutineKey::OrderAttackObject, Value<ExecHbOrderAttackObject>);
        set(MCAblRoutineKey::OrderAttackContact, Value<ExecHbOrderAttackContact>);
        set(MCAblRoutineKey::OrderWithdraw, Value<ExecHbObjWithdraw>);
        set(MCAblRoutineKey::DamageObject, Value<ExecHbDamageObject>);
        set(MCAblRoutineKey::SetAttackRadius, Value<ExecHbSetAttackRadius>);
        set(MCAblRoutineKey::OrderTest, Value<ExecHbOrderTest>);
        set(MCAblRoutineKey::PlaySmacker, Value<ExecHbPlaySmacker>);
        set(MCAblRoutineKey::ObjectChangeSides, Void<ExecHbObjectChangeSides>);
        set(MCAblRoutineKey::DistanceToObject, Value<ExecHbDistanceToObject>);
        set(MCAblRoutineKey::DistanceToPosition, Value<ExecHbDistanceToPosition>);
        set(MCAblRoutineKey::ObjectSuicide, Void<ExecHbObjectSuicide>);
        set(MCAblRoutineKey::ObjectCreate, Value<ExecHbObjectCreate>);
        set(MCAblRoutineKey::ObjectExists, Value<ExecHbObjectExists>);
        set(MCAblRoutineKey::ObjectStatus, Value<ExecHbObjectStatus>);
        set(MCAblRoutineKey::ObjectVisible, Value<ExecHbObjectVisible>);
        set(MCAblRoutineKey::ObjectClass, Value<ExecHbObjectClass>);
        set(MCAblRoutineKey::ObjectSide, Value<ExecHbObjectSide>);
        set(MCAblRoutineKey::ObjectCommander, Value<ExecHbObjectCommander>);
        set(MCAblRoutineKey::SetTimer, Value<ExecHbSetTimer>);
        set(MCAblRoutineKey::CheckTimer, Value<ExecHbChkTimer>);
        set(MCAblRoutineKey::EndTimer, Void<ExecHbEndTimer>);
        set(MCAblRoutineKey::SetObjectiveTimer, Value<ExecHbSetObjectiveTimer>);
        set(MCAblRoutineKey::CheckObjectiveTimer, Value<ExecHbCheckObjectiveTimer>);
        set(MCAblRoutineKey::SetObjectiveStatus, Value<ExecHbSetObjectiveStatus>);
        set(MCAblRoutineKey::CheckObjectiveStatus, Value<ExecHbCheckObjectiveStatus>);
        set(MCAblRoutineKey::SetObjectiveType, Value<ExecHbSetObjectiveType>);
        set(MCAblRoutineKey::CheckObjectiveType, Value<ExecHbCheckObjectiveType>);
        set(MCAblRoutineKey::PlayDigitalMusic, Value<ExecHbPlayDigitalMusic>);
        set(MCAblRoutineKey::StopMusic, Value<ExecHbStopMusic>);
        set(MCAblRoutineKey::PlaySoundEffect, Value<ExecHbPlaySoundEffect>);
        set(MCAblRoutineKey::PlayVideo, Value<ExecHbPlayVideo>);
        set(MCAblRoutineKey::PlaySpeech, Value<ExecHbPlaySpeech>);
        set(MCAblRoutineKey::PlayBetty, Value<ExecHbPlayBetty>);
        set(MCAblRoutineKey::SetObjectActive, Value<ExecHbSetObjActive>);
        set(MCAblRoutineKey::ObjectInWithdrawal, Value<ExecHbObjInWithdraw>);
        set(MCAblRoutineKey::ObjectTypeId, Value<ExecHbObjTypeId>);
        set(MCAblRoutineKey::GetTerrainObjectPartId, Value<ExecHbTerrainObjectId>);
        set(MCAblRoutineKey::GetVehiclePartId, Value<ExecHbVehicleId>);
        set(MCAblRoutineKey::GetVehicleId, Value<ExecHbGetVehicleId>);
        set(MCAblRoutineKey::GetWeaponAmmo, Value<ExecHbGetWeaponAmmo>);
        set(MCAblRoutineKey::ObjectStatusCount, Value<ExecHbObjectStatusCount>);
        set(MCAblRoutineKey::InArea, Value<ExecHbInArea>);
        set(MCAblRoutineKey::GetRelativePositionToPoint, Void<ExecHbRelPosPoint>);
        set(MCAblRoutineKey::GetRelativePositionToObject, Void<ExecHbRelPosObject>);
        set(MCAblRoutineKey::GetSensorsWorking, Value<ExecHbGetSensors>);
        set(MCAblRoutineKey::GetCurrentBRValue, Value<ExecHbGetBRValue>);
        set(MCAblRoutineKey::GetArmorPts, Value<ExecHbGetArmorPts>);
        set(MCAblRoutineKey::GetPilotId, Value<ExecHbGetPilotId>);
        set(MCAblRoutineKey::GetPilotWounds, Value<ExecHbGetPilotWounds>);
        set(MCAblRoutineKey::SetPilotWounds, Void<ExecHbSetPilotWounds>);
        set(MCAblRoutineKey::GetObjectActive, Value<ExecHbGetObjActive>);
        set(MCAblRoutineKey::GetObjectMaxDmg, Value<ExecHbGetObjDmgPts>);
        set(MCAblRoutineKey::GetObjectDamage, Value<ExecHbGetObjDamage>);
        set(MCAblRoutineKey::SetObjectDamage, Void<ExecHbSetObjDamage>);
        set(MCAblRoutineKey::GetGlobalValue, Value<ExecHbGetGlobalValue>);
        set(MCAblRoutineKey::SetGlobalValue, Void<ExecHbSetGlobalValue>);
        set(MCAblRoutineKey::SetObjectivePos, Void<ExecHbSetObjectivePos>);
        set(MCAblRoutineKey::SetPotentialContact, Value<ExecHbSetPotentialContact>);
        set(MCAblRoutineKey::SetSensorRange, Void<ExecHbSetSensorRange>);
        set(MCAblRoutineKey::SetTonnage, Void<ExecHbSetTonnage>);
        set(MCAblRoutineKey::PlayWaveFile, Void<ExecHbPlayWave>);
        set(MCAblRoutineKey::SetExplosionDamage, Void<ExecHbSetExplDmg>);
        set(MCAblRoutineKey::SetExplosionRadius, Void<ExecHbSetExplRad>);
        set(MCAblRoutineKey::GetSalvage, Void<ExecHbGetSalvage>);
        set(MCAblRoutineKey::SetSalvage, Void<ExecHbSetSalvage>);
        set(MCAblRoutineKey::SetSalvageStatus, Void<ExecHbSetSalvageStatus>);
        set(MCAblRoutineKey::SetAnimation, Void<ExecHbSetAnimation>);
        set(MCAblRoutineKey::SetRevealed, Void<ExecHbSetRevealed>);
        set(MCAblRoutineKey::OrderRefit, Void<ExecHbRefit>);
        set(MCAblRoutineKey::OrderCapture, Void<ExecHbCaptureObject>);
        set(MCAblRoutineKey::SetCaptured, Void<ExecHbSetCaptured>);
        set(MCAblRoutineKey::SetCaptureable, Void<ExecHbSetCaptureable>);
        set(MCAblRoutineKey::IsCaptured, Value<ExecHbIsCaptured>);
        set(MCAblRoutineKey::IsCapturable, Value<ExecHbIsCapturable>);
        set(MCAblRoutineKey::WasEverCapturable, Value<ExecHbWasEverCapturable>);
        set(MCAblRoutineKey::SetBuildingName, Void<ExecHbSetBuildingName>);
        set(MCAblRoutineKey::CallStrike, Void<ExecHbCallStrike>);
        set(MCAblRoutineKey::OrderLoadElementals, Void<ExecHbLoadElementals>);
        set(MCAblRoutineKey::OrderDeployElementals, Void<ExecHbDeployElementals>);
        set(MCAblRoutineKey::AddPrisoner, Value<ExecHbAddPrisoner>);
        set(MCAblRoutineKey::SetTrainSpeed, Void<ExecHbSetTrainSpeed>);
        set(MCAblRoutineKey::LockGateOpen, Void<ExecHbLockGateOpen>);
        set(MCAblRoutineKey::LockGateClosed, Void<ExecHbLockGateClosed>);
        set(MCAblRoutineKey::ReleaseGateLock, Void<ExecHbReleaseGateLock>);
        set(MCAblRoutineKey::IsGateOpen, Value<ExecHbIsGateOpen>);
        set(MCAblRoutineKey::CallStrikeEx, Void<ExecHbCallStrikeEx>);
        set(MCAblRoutineKey::GetUnitStatus, Value<ExecHbGetUnitStatus>);
        set(MCAblRoutineKey::Repair, Void<ExecHbRepair>);
        set(MCAblRoutineKey::GetFixed, Value<ExecHbGetFixed>);
        set(MCAblRoutineKey::GetRepairState, Value<ExecHbGetRepairState>);
        set(MCAblRoutineKey::IsTeamTargeting, Value<ExecHbIsTeamTargeting>);
        set(MCAblRoutineKey::SendMessage, Void<ExecHbSendMessage>);
        set(MCAblRoutineKey::GetMessage, Value<ExecHbGetMessage>);
        set(MCAblRoutineKey::GetHomeTeam, Value<ExecHbGetHomeTeam>);
        set(MCAblRoutineKey::SetStrikes, Void<ExecHbSetStrikes>);
        set(MCAblRoutineKey::GetStrikes, Value<ExecHbGetStrikes>);
        set(MCAblRoutineKey::IsServer, Value<ExecHbIsServer>);
        set(MCAblRoutineKey::AddStrikes, Void<ExecHbAddStrikes>);
        return table;
    }();
}

auto ExecStandardRoutineCall(MCAblRuntime& abl, MCAblRoutineKey key) -> MCAblTypeId
{
    if (const MCAblRoutineHandler& handler = Handlers[static_cast<size_t>(key)]; handler)
    {
        return handler(abl);
    }

    // Original behaviour (OB-050): among others the module name and mode routines, the guard routines, the scans,
    // getmaxarmor, getobjectdmgpts and setcurrentbrvalue compile but have no runtime routine.
    Fatal(0, std::format(" ABL: Undefined ABL RoutineKey in {}:{}", abl.CurrentModule()->Name(), abl.LineNumber()));
}
