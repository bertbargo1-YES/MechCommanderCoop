#include "stdafx.h"
#include "abl/MCAblRoutineList.h"
#include "abl/MCAblDebugger.h"
#include "ai/MCMoveSystem.h"
#include "gui/MCGuiSystem.h"
#include "iface/MCTacticalInterface.h"
#include "lib/MCDice.h"
#include "lib/MCFatal.h"
#include "lib/MCFile.h"
#include "lib/MCFrameOfRef.h"
#include "lib/MCVector2D.h"
#include "main/MCCoopDiagnostics.h"
#include "main/MCGameStrings.h"
#include "mission/MCScenario.h"
#include "mission/MCScenarioPart.h"
#include "network/MCMultiPlayer.h"
#include "object/MCArtillery.h"
#include "object/MCArtilleryType.h"
#include "object/MCArtilleryChunk.h"
#include "object/MCCameraDrone.h"
#include "object/MCCameraDroneType.h"
#include "object/MCBuilding.h"
#include "object/MCBuildingType.h"
#include "object/MCBuildingMarines.h"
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

namespace
{
    auto LogAuthoredObjectIdentity(std::string_view event, int32_t inputPartId,
                                   const std::shared_ptr<MCGameObject>& object, int32_t result,
                                   bool usedLegacyGroupAlias) -> void
    {
        const std::shared_ptr<MCScenario> scenario = Scenario();
        if (scenario == nullptr || object == nullptr)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP_IDMAP;event={};mission={};input_part={};resolved=none;result={}", event,
                scenario != nullptr ? scenario->ScenarioScript : "<none>", inputPartId, result));
            return;
        }

        const uint32_t authoredPart = object->IdNumber;
        std::string_view profile = "<not-scenario-part>";
        int32_t teamId = -1;
        int32_t active = -1;
        int32_t exists = -1;
        int32_t captureable = -1;
        if (authoredPart < scenario->Parts.size())
        {
            const MCPart& part = scenario->Parts[authoredPart];
            profile = part.ProfileName;
            teamId = part.TeamId;
            active = part.Active;
            exists = part.Exists;
            captureable = part.Captureable;
        }

        int32_t groupId = -1;
        int32_t memberId = -1;
        const auto mover = std::dynamic_pointer_cast<MCMover>(object);
        if (mover != nullptr)
        {
            for (int32_t commanderId = 0; commanderId < NumCommanders() && groupId < 0; ++commanderId)
            {
                const auto commander = CommanderById(commanderId);
                if (commander == nullptr)
                {
                    continue;
                }
                for (int32_t candidateGroup = 0; candidateGroup < MCCommander::MaxGroups && groupId < 0;
                     ++candidateGroup)
                {
                    const auto group = commander->GetGroup(candidateGroup);
                    if (group == nullptr)
                    {
                        continue;
                    }
                    for (int32_t candidateMember = 0; candidateMember < group->NumMovers(); ++candidateMember)
                    {
                        if (group->GetMover(candidateMember) == mover)
                        {
                            groupId = candidateGroup;
                            memberId = candidateMember;
                            break;
                        }
                    }
                }
            }
        }

        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP_IDMAP;event={};mission={};input_part={};resolution={};authored_part={};scenario_part={};"
            "runtime_part={};object_type={};profile={};commander={};team_id={};alignment={};group={};member={};"
            "network_roster={};active={};exists={};runtime_exists={};captureable={};captured={};result={}",
            event, scenario->ScenarioScript, inputPartId, usedLegacyGroupAlias ? "legacy_group_alias" : "direct_part",
            authoredPart, authoredPart, object->PartId, static_cast<int32_t>(object->ObjectClass), profile,
            object->GetCommanderId(), teamId, object->GetAlignment(), groupId, memberId,
            mover != nullptr ? mover->NetRosterIndex : -1, active, exists, object->GetExists(), captureable,
            object->IsCaptured(), result));
    }
}

// Changing objects: objective markers, tonnage, sensors, explosions, salvage, animation, capture, names, strikes, elementals, prisoners, trains, gates, unit status, repair.

auto ExecHbSetObjectivePos(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t objectiveNumber = abl.Top().Integer;
    abl.Pop();
    float x = abl.NextReal();
    float y = abl.NextReal();
    float z = abl.NextReal();

    // Co-op: a marker the host's script sets goes to the guests. A script often sets one only once an earlier
    // objective is decided, which a guest's own script run never sees happen (the host's objective status reaches it
    // first), so MIS0104's extraction point never showed on a guest's map. Sent when the marker moves, not each tick.
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();

    if (multiplayer != nullptr)
    {
        multiplayer->SendCampaignObjectivePosition(objectiveNumber, x, y, z);
    }

    Scenario()->Objectives.SetPosition(objectiveNumber, x, y, z);
    abl.GetCodeToken();
}

auto ExecHbSetTonnage(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t partId = abl.Top().Integer;
    abl.Pop();
    float tonnage = abl.NextReal();

    if (!IsGroupId(partId))
    {
        std::shared_ptr<MCGameObject> object = FindObject(abl, partId);

        if (object)
        {
            object->SetTonnage(tonnage);
        }
    }

    abl.GetCodeToken();
}

auto ExecHbSetSensorRange(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t partId = abl.Top().Integer;
    abl.Pop();
    abl.GetCodeToken();
    abl.ExecExpression();
    float range = abl.Top().Real;
    abl.Top().Integer = 0;

    if (!IsGroupId(partId))
    {
        std::shared_ptr<MCGameObject> object = FindObject(abl, partId);

        if (object)
        {
            switch (object->ObjectClass)
            {
                case MCObjectClass::BattleMech:
                case MCObjectClass::GroundVehicle:
                case MCObjectClass::Elemental:
                {
                    if (static_cast<MCMover&>(*object).SensorSystem.lock())
                    {
                        static_cast<MCMover&>(*object).SensorSystem.lock()->SetRange(range);
                    }
                    break;
                }
                case MCObjectClass::Artillery:
                {
                    static_cast<MCArtillery&>(*object).SensorRange = range;
                    static_cast<MCArtillery&>(*object).SensorSystem.lock()->SetRange(range);
                    break;
                }
                case MCObjectClass::Building:
                {
                    if (static_cast<MCBuilding&>(*object).SensorSystem.lock())
                    {
                        static_cast<MCBuilding&>(*object).SensorSystem.lock()->SetRange(range);
                    }
                    else
                    {
                        abl.Top().Integer = -1;
                    }
                    break;
                }
                default:
                    break;
            }
        }
    }

    abl.GetCodeToken();
}

auto ExecHbSetExplDmg(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t partId = abl.Top().Integer;
    abl.Pop();
    float damage = abl.NextReal();

    if (!IsGroupId(partId))
    {
        std::shared_ptr<MCGameObject> object = FindObject(abl, partId);

        if (object)
        {
            object->SetExplDmg(damage);
        }
    }

    abl.GetCodeToken();
}

auto ExecHbSetExplRad(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t partId = abl.Top().Integer;
    abl.Pop();
    float radius = abl.NextReal();

    if (!IsGroupId(partId))
    {
        std::shared_ptr<MCGameObject> object = FindObject(abl, partId);

        if (object)
        {
            object->SetExplRad(radius);
        }
    }

    abl.GetCodeToken();
}

auto ExecHbSetSalvage(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t partId = abl.Top().Integer;
    abl.Pop();
    int32_t itemId = abl.NextInteger();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t numItems = abl.Top().Integer;
    int added = 0;

    if (!IsGroupId(partId))
    {
        std::shared_ptr<MCGameObject> object = FindObject(abl, partId);

        // An object without a salvage list (not a big object) takes nothing, yet the call still succeeds.
        if (object)
        {
            object->AddSalvage(static_cast<uint8_t>(itemId), static_cast<uint8_t>(numItems));
            added = 1;
        }
    }

    abl.Top().Integer = added;
    abl.GetCodeToken();
    return MCAblTypeId::Boolean;
}

auto ExecHbSetSalvageStatus(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t partId = abl.Top().Integer;
    abl.Pop();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t status = abl.Top().Integer;
    int result = 0;

    if (!IsGroupId(partId))
    {
        std::shared_ptr<MCGameObject> object = FindObject(abl, partId);

        if (object && TacticalMap() && (IsMover(*object) || object->IsBuilding()))
        {
            if (status == 1)
            {
                result = TacticalMap()->AddSalvage(object);
            }
            else
            {
                result = TacticalMap()->RemoveSalvage(*object, 1);
            }
        }
    }

    abl.Top().Integer = result;
    abl.GetCodeToken();
    return MCAblTypeId::Boolean;
}

auto ExecHbSetAnimation(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t partId = abl.Top().Integer;
    abl.Pop();
    uint32_t state = static_cast<uint32_t>(abl.NextInteger());
    int32_t subState = abl.NextInteger();

    if (!IsGroupId(partId))
    {
        std::shared_ptr<MCGameObject> object = FindObject(abl, partId);

        if (object)
        {
            if (object->ObjectClass == MCObjectClass::Building)
            {
                MCVfxBuildingAppearance& buildingAppearance = *static_cast<MCBuilding&>(*object).Appearance;

                if (state >= buildingAppearance.BuildType->AnimStates.size())
                {
                    buildingAppearance.AnimState = -1;
                }
                else
                {
                    buildingAppearance.AnimState = static_cast<int32_t>(state);
                }

                buildingAppearance.CurrentFrame = 0;
            }
            else if (object->ObjectClass == MCObjectClass::TreeBuilding)
            {
                static_cast<MCTreeBuilding&>(*object).Appearance->SetTypeId(static_cast<MCActorState>(state),
                                                                            static_cast<uint8_t>(subState));
            }
        }
    }

    abl.GetCodeToken();
}

auto ExecHbPlayWave(MCAblRuntime& abl) -> void
{
    // Original behaviour (OB-045): only the first of the two arguments is read; the code pointer is left on the
    // comma before the second.
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    abl.Pop();
    abl.GetCodeToken();
}

auto ExecHbSetRevealed(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t teamId = abl.Top().Integer;
    abl.Pop();
    // Original behaviour: the radius is read as a real even when the script passed an integer.
    float radius = abl.NextReal();
    abl.GetCodeToken();
    std::span<float> position = abl.NextReference<float>();
    abl.Pop();
    MCVector3D looker;
    looker.X = position[0];
    looker.Y = position[1];
    looker.Z = 0.0f;
    MCVector3D lookVector;
    lookVector.X = 0.0f;
    lookVector.Y = 0.0f;
    lookVector.Z = 0.0f;
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    const bool cooperativeCampaign = multiplayer != nullptr && multiplayer->CooperativeCampaign;
    // A script that holds a reveal (the captured HQ of MIS0504) re-issues it every tick, on the guests too (where
    // the reveal is deferred to the host). The host still applies it every tick; it sends and logs it only when the
    // throttle lets it, a guest logs it on the same schedule, and the guests hold it between the host's sends.
    const bool announce = !cooperativeCampaign || !IsCampaignMapRevealTeamValid(teamId) ||
                          multiplayer->ShouldSendCampaignMapReveal(static_cast<int8_t>(teamId), radius, looker.X,
                                                                   looker.Y);
    if (announce)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP_IDMAP;event=set_revealed;mission={};mission_instance={};team={};radius={};x={};y={};role={}",
            Scenario() != nullptr ? Scenario()->ScenarioScript : "<none>",
            multiplayer != nullptr ? multiplayer->ActiveCampaignMissionInstance : 0, teamId, radius, looker.X,
            looker.Y, cooperativeCampaign ? (multiplayer->IsHost ? "host" : "guest") : "single_player_or_pvp"));
    }
    if (!cooperativeCampaign || multiplayer->IsHost)
    {
        Terrain()->MarkRadiusSeen(looker, lookVector, 360.0f, radius, static_cast<uint8_t>(teamId));

        if (teamId == 1)
        {
            InnerSphereTeam()->ScanBattlefield();
        }
        else
        {
            ClanTeam()->ScanBattlefield();
        }

        if (AlliedTeam())
        {
            AlliedTeam()->ScanBattlefield();
        }
    }

    if (cooperativeCampaign)
    {
        if (multiplayer->IsHost)
        {
            if (announce)
            {
                const int32_t sendResult = IsCampaignMapRevealTeamValid(teamId)
                                               ? multiplayer->SendCampaignMapReveal(static_cast<int8_t>(teamId),
                                                                                    radius, looker.X, looker.Y)
                                               : -1;
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMP: authored reveal executed missionInstance={} team={} radius={} center=({}, {}) sendResult={}",
                    multiplayer->ActiveCampaignMissionInstance, teamId, radius, looker.X, looker.Y, sendResult));
            }
        }
        else if (announce)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: deferred local authored reveal to host missionInstance={} team={} radius={} center=({}, {})",
                multiplayer->ActiveCampaignMissionInstance, teamId, radius, looker.X, looker.Y));
        }
    }

    abl.GetCodeToken();
}

auto ExecHbGetSalvage(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t partId = abl.Top().Integer;
    abl.Pop();
    int32_t listSize = abl.NextInteger();
    abl.GetCodeToken();
    std::span<int32_t> itemIds = abl.NextReference<int32_t>();
    abl.Pop();
    abl.GetCodeToken();
    std::span<int32_t> itemCounts = abl.NextReference<int32_t>();
    abl.Pop();

    // Issue #25: the size comes from the script; no more entries than both arrays hold are written.
    listSize = std::clamp<int32_t>(listSize, 0, static_cast<int32_t>(std::min(itemIds.size(), itemCounts.size())));

    for (int32_t i = 0; i < listSize; i++)
    {
        itemIds[i] = -1;
        itemCounts[i] = -1;
    }

    std::shared_ptr<MCBaseObject> object = ObjectList()->FindObjectFromPart(partId);

    if (object)
    {
        const std::span<const MCSalvageItem> salvage = static_cast<MCGameObject&>(*object).GetSalvage();

        for (size_t i = 0; i < salvage.size() && i < static_cast<size_t>(listSize); i++)
        {
            itemIds[i] = salvage[i].ItemId;
            itemCounts[i] = salvage[i].NumItems;
        }
    }

    abl.GetCodeToken();
}

auto ExecHbRefit(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t targetId = abl.Top().Integer;
    abl.Pop();
    uint32_t params = static_cast<uint32_t>(abl.NextInteger());

    if (abl.Brain.Object() && IsMover(*abl.Brain.Object()))
    {
        std::shared_ptr<MCMechWarrior> pilot = abl.Brain.Object()->GetPilot();

        if (pilot)
        {
            std::shared_ptr<MCBaseObject> target = ObjectList()->FindObjectFromPart(targetId);

            if (target && target->ObjectClass == MCObjectClass::BattleMech)
            {
                pilot->OrderRefit(MCOrderOrigin::Commander, std::static_pointer_cast<MCGameObject>(target), params);
            }
        }
    }

    abl.GetCodeToken();
}

auto ExecHbSetCaptured(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t partId = abl.Top().Integer;
    abl.Pop();
    std::shared_ptr<MCBaseObject> object = ObjectList()->FindObjectFromPart(partId);

    if (object)
    {
        static_cast<MCGameObject&>(*object).SetCaptured();
    }

    abl.GetCodeToken();
}

auto ExecHbCaptureObject(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t targetId = abl.Top().Integer;
    abl.Pop();
    uint32_t params = static_cast<uint32_t>(abl.NextInteger());
    // Port fix: the original leaves the target register unset when the current object isn't a mover (and then
    // orders its pilot anyway).
    std::shared_ptr<MCBaseObject> target;

    if (abl.Brain.Object() && IsMover(*abl.Brain.Object()))
    {
        target = ObjectList()->FindObjectFromPart(targetId);
    }

    if (target)
    {
        abl.Brain.Object()->GetPilot()->OrderCapture(MCOrderOrigin::Commander,
                                                     std::static_pointer_cast<MCGameObject>(target), params);
    }

    abl.GetCodeToken();
}

auto ExecHbSetCaptureable(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t partId = abl.Top().Integer;
    abl.Pop();
    int32_t captureable = abl.NextInteger() == 1 ? 1 : 0;
    std::shared_ptr<MCBaseObject> object = ObjectList()->FindObjectFromPart(partId);

    if (object)
    {
        if (MultiPlayer())
        {
            static_cast<MCGameObject&>(*object).ClearCaptured();
        }

        switch (object->ObjectClass)
        {
            case MCObjectClass::GroundVehicle:
                static_cast<MCGroundVehicle&>(*object).Captureable = captureable;
                break;
            case MCObjectClass::Building:
                static_cast<MCBuilding&>(*object).Captureable = captureable;
                break;
            case MCObjectClass::TreeBuilding:
                static_cast<MCTreeBuilding&>(*object).Captureable = captureable;
                break;
            case MCObjectClass::Turret:
                // Original behaviour (OB-044): a turret's flag goes where tree buildings keep theirs, +0x110,
                // which is the turret's lastFireTime.
                static_cast<MCTurret&>(*object).LastFireTime = std::bit_cast<float>(captureable);
                break;
            default:
                break;
        }
    }

    if (const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        multiplayer != nullptr && multiplayer->CooperativeCampaign)
    {
        const int32_t appliedCaptureable =
            object != nullptr && object->ObjectClass == MCObjectClass::GroundVehicle
                ? static_cast<MCGroundVehicle&>(*object).Captureable
                : captureable;
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: authored setCaptureable part={} class={} requested={} applied={} found={} role={}", partId,
            object != nullptr ? std::to_underlying(object->ObjectClass) : -1, captureable, appliedCaptureable,
            object != nullptr, multiplayer->IsHost ? "host" : "guest"));
    }

    LogAuthoredObjectIdentity("set_captureable", partId,
                              object != nullptr ? std::static_pointer_cast<MCGameObject>(object) : nullptr,
                              object != nullptr ? static_cast<MCGameObject&>(*object).IsCaptureable() : -1, false);

    abl.GetCodeToken();
}

auto ExecHbIsCaptured(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t partId = abl.Top().Integer;
    int32_t numCaptured = 0;

    if (IsGroupId(partId))
    {
        const std::vector<std::shared_ptr<MCMover>> movers = GetGroupMovers(partId);
        const auto numMovers = static_cast<int32_t>(movers.size());

        for (int32_t i = 0; i < numMovers; i++)
        {
            if (movers[i]->IsCaptured())
            {
                numCaptured++;
            }
        }
    }
    else
    {
        // Co-op: a mission script's number names the mission's own unit (the Clan's or the allies'), not a unit of the
        // player who now holds that commander. MIS0301 asks isCaptured(910) about the Clan's Mobile HQ (commander 1,
        // group 1, member 2); with a second player in the game commander 1 is theirs, the HQ at commander 4's 2062
        // was passed over as "not the same team", and the reveal the capture earns never ran (host log, session of
        // 2026-11-15/16: legacy_lookup input_part=910 ... candidate_slots=commander4:team-1:part2062 ...
        // sameTeamfalse;result=unresolved).
        bool usedLegacyGroupAlias = false;
        std::shared_ptr<MCBaseObject> object = FindObject(abl, partId, &usedLegacyGroupAlias, true);

        if (object && static_cast<MCGameObject&>(*object).IsCaptured())
        {
            numCaptured = 1;
        }

        const std::shared_ptr<MCScenario> scenario = Scenario();
        const auto resolved = object != nullptr ? std::static_pointer_cast<MCGameObject>(object) : nullptr;
        const bool targetRelevant = partId == 910 || partId == 2062 ||
                                    (resolved != nullptr && resolved->IdNumber == 8);
        if (targetRelevant && scenario != nullptr)
        {
            static std::unordered_map<std::string, int32_t> lastLoggedResult;
            const std::string key = std::format("{}:{}:{}", partId,
                                                resolved != nullptr ? resolved->PartId : -1,
                                                scenario->ScenarioScript);
            const auto [it, inserted] = lastLoggedResult.emplace(key, numCaptured);
            if (inserted || it->second != numCaptured)
            {
                it->second = numCaptured;
                LogAuthoredObjectIdentity("is_captured", partId, resolved, numCaptured, usedLegacyGroupAlias);
            }
        }
    }

    abl.Top().Integer = numCaptured;
    abl.GetCodeToken();
    return MCAblTypeId::Integer;
}

auto ExecHbIsCapturable(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int captureable = 0;
    // The mission's own unit, as isCaptured reads the number (see ExecHbIsCaptured).
    std::shared_ptr<MCBaseObject> object = FindObject(abl, abl.Top().Integer, nullptr, true);

    if (object)
    {
        captureable = static_cast<MCGameObject&>(*object).IsCaptureable();
    }

    abl.Top().Integer = captureable != 0 ? 1 : 0;
    abl.GetCodeToken();
    return MCAblTypeId::Boolean;
}

auto ExecHbWasEverCapturable(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t captureable = 0;
    std::shared_ptr<MCBaseObject> object = ObjectList()->FindObjectFromPart(abl.Top().Integer);

    if (object)
    {
        switch (object->ObjectClass)
        {
            case MCObjectClass::GroundVehicle:
                captureable = static_cast<MCGroundVehicle&>(*object).Captureable;
                break;
            case MCObjectClass::Building:
                captureable = static_cast<MCBuilding&>(*object).Captureable;
                break;
            case MCObjectClass::TreeBuilding:
                captureable = static_cast<MCTreeBuilding&>(*object).Captureable;
                break;
            case MCObjectClass::Turret:
                // Original behaviour (OB-044): reads the turret's lastFireTime bits.
                captureable = std::bit_cast<int32_t>(static_cast<MCTurret&>(*object).LastFireTime);
                break;
            default:
                break;
        }
    }

    abl.Top().Integer = captureable != 0 ? 1 : 0;
    abl.GetCodeToken();
    return MCAblTypeId::Boolean;
}

namespace
{
    /// <summary>Replaces <paramref name="name"/> with string resource <paramref name="stringId"/>.</summary>
    auto SetNameFromResource(std::string& name, uint32_t stringId) -> void
    {
        name = LoadGameString(stringId, 0xfe);
    }

    /// <summary>What <c>__ftol</c> gives: the value truncated, or 0x80000000 for NaN or out of range.</summary>
    auto X87Ftol(double value) -> int32_t
    {
        if (!(value > -2147483649.0 && value < 2147483648.0))
        {
            return INT32_MIN;
        }

        return static_cast<int32_t>(value);
    }
}

auto ExecHbSetBuildingName(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t partId = abl.Top().Integer;
    abl.Pop();
    uint32_t stringId = static_cast<uint32_t>(abl.NextInteger());
    std::shared_ptr<MCBaseObject> object = ObjectList()->FindObjectFromPart(partId);

    if (object && static_cast<MCGameObject&>(*object).IsBuilding())
    {
        if (object->ObjectClass == MCObjectClass::Building)
        {
            SetNameFromResource(static_cast<MCBuilding&>(*object).Name, stringId);
        }

        if (object->ObjectClass == MCObjectClass::TreeBuilding)
        {
            SetNameFromResource(static_cast<MCTreeBuilding&>(*object).Name, stringId);
        }

        if (object->ObjectClass == MCObjectClass::Turret)
        {
            SetNameFromResource(static_cast<MCTurret&>(*object).Name, stringId);
        }
    }

    abl.GetCodeToken();
}

namespace
{
    /// <summary>callstrike / callstrikeex: an artillery strike on an object, or on a point at ground level.</summary>
    auto CallStrike(int32_t strikeType, int32_t targetId, MCVector3D& position, int forClansOnPoint,
                    int forClansOnTarget, float delay, int32_t commanderOverride = -1) -> void
    {
        const auto target = std::static_pointer_cast<MCGameObject>(ObjectList()->FindObjectFromPart(targetId));

        if (!target)
        {
            position.Z = MCTerrain::GetTerrainElevation(position);
            MCTacticalInterface::CallStrike(strikeType, position, nullptr, false,
                                             commanderOverride < 0 && forClansOnPoint != 0, delay, commanderOverride);
        }
        else
        {
            MCTacticalInterface::CallStrike(strikeType, std::nullopt, target, false,
                                             commanderOverride < 0 && forClansOnTarget != 0, delay,
                                             commanderOverride);
        }
    }

    /// <summary>Runs a scripted co-op strike on the host, then lets the normal world-state chunk replicate it.</summary>
    auto CooperativeScriptStrikeCommander(bool forClans) -> int32_t
    {
        // The co-op FIT reserves commanders 0-2 for the human players and remaps the authored mission commanders
        // 0-2 to 3-5. Script callstrike's original single-player mapping is IS commander 0 / Clan commander 1.
        return forClans ? 4 : 3;
    }
}

auto ExecHbCallStrike(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();

    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer != nullptr && !multiplayer->CooperativeCampaign)
    {
        Fatal(0, " ABL: Calling ArtilleryStrike in Multiplayer game ");
    }

    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t strikeType = abl.Top().Integer;
    abl.Pop();
    int32_t targetId = abl.NextInteger();
    MCVector3D position;
    position.X = abl.NextReal();
    position.Y = abl.NextReal();
    position.Z = abl.NextReal();
    int forClans = abl.NextInteger() == 1 ? 1 : 0;
    if (multiplayer != nullptr && !multiplayer->IsServer)
    {
        abl.GetCodeToken();
        return;
    }
    // Original behaviour: the clan flag only counts for a strike on a point.
    CallStrike(strikeType, targetId, position, forClans, 0, -1.0f,
               multiplayer != nullptr ? CooperativeScriptStrikeCommander(forClans != 0) : -1);
    abl.GetCodeToken();
}

auto ExecHbCallStrikeEx(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();

    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    if (multiplayer != nullptr && !multiplayer->CooperativeCampaign)
    {
        Fatal(0, " ABL: Calling ArtilleryStrike in Multiplayer game ");
    }

    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t strikeType = abl.Top().Integer;
    abl.Pop();
    int32_t targetId = abl.NextInteger();
    MCVector3D position;
    position.X = abl.NextReal();
    position.Y = abl.NextReal();
    position.Z = abl.NextReal();
    int forClans = abl.NextInteger() == 1 ? 1 : 0;
    float delay = abl.NextReal();

    if (delay < 0.0f)
    {
        delay = 0.0f;
    }

    if (multiplayer != nullptr && !multiplayer->IsServer)
    {
        abl.GetCodeToken();
        return;
    }

    CallStrike(strikeType, targetId, position, forClans, forClans, delay,
               multiplayer != nullptr ? CooperativeScriptStrikeCommander(forClans != 0) : -1);
    abl.GetCodeToken();
}

auto ExecHbLoadElementals(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t carrierId = abl.Top().Integer;
    abl.Pop();

    if (abl.Brain.Object() && abl.Brain.Object()->ObjectClass == MCObjectClass::Elemental)
    {
        std::shared_ptr<MCBaseObject> carrier = ObjectList()->FindObjectFromPart(carrierId);

        if (carrier && carrier->ObjectClass == MCObjectClass::GroundVehicle &&
            static_cast<MCGroundVehicle&>(*carrier).ElementalCarrier != 0)
        {
            abl.Brain.Object()->GetPilot()->OrderLoadIntoCarrier(MCOrderOrigin::Commander,
                                                                 std::static_pointer_cast<MCGameObject>(carrier), 0);
        }
    }

    abl.GetCodeToken();
}

auto ExecHbDeployElementals(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    uint32_t params = static_cast<uint32_t>(abl.Top().Integer);
    abl.Pop();

    if (abl.Brain.Object() && abl.Brain.Object()->ObjectClass == MCObjectClass::GroundVehicle &&
        static_cast<MCGroundVehicle&>(*abl.Brain.Object()).ElementalCarrier != 0)
    {
        abl.Brain.Object()->GetPilot()->OrderDeployElementals(MCOrderOrigin::Commander, params);
    }

    abl.GetCodeToken();
}

auto ExecHbAddPrisoner(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t buildingId = abl.Top().Integer;
    abl.Pop();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t pilotIndex = abl.Top().Integer;
    int32_t result = -1;
    std::shared_ptr<MCBaseObject> object = ObjectList()->FindObjectFromPart(buildingId);

    if (object && static_cast<MCGameObject&>(*object).IsBuilding() && Scenario())
    {
        // Port fix: with no warriors at all the original fills the prison with the pointer -1.
        std::shared_ptr<MCMechWarrior> prisoner;

        for (uint32_t i = 1; i <= Scenario()->NumWarriors(); i++)
        {
            std::shared_ptr<MCMechWarrior> warrior = Scenario()->Warrior(i);

            if (warrior && warrior->Index == pilotIndex)
            {
                prisoner = warrior;
                break;
            }
        }

        if (prisoner)
        {
            // Original behaviour (OB-046): the prisoner goes into every empty slot, not just the first.
            std::span<std::weak_ptr<MCMechWarrior>> prisonSlots;

            if (object->ObjectClass == MCObjectClass::Building)
            {
                prisonSlots = static_cast<MCBuilding&>(*object).PrisonSlots;
            }
            else if (object->ObjectClass == MCObjectClass::TreeBuilding)
            {
                prisonSlots = static_cast<MCTreeBuilding&>(*object).PrisonSlots;
            }

            for (std::weak_ptr<MCMechWarrior>& slot : prisonSlots)
            {
                if (slot.lock() == nullptr)
                {
                    slot = prisoner;
                    result = 0;
                }
            }
        }
    }

    abl.Top().Integer = result;
    abl.GetCodeToken();
    return MCAblTypeId::Integer;
}

auto ExecHbSetTrainSpeed(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t partId = abl.Top().Integer;
    abl.Pop();
    float speed = abl.NextReal();
    std::shared_ptr<MCBaseObject> object = ObjectList()->FindObjectFromPart(partId);

    if (object && object->ObjectClass == MCObjectClass::TrainCar)
    {
        std::shared_ptr<MCTrain> train = static_cast<MCTrainCar&>(*object).Train.lock();

        if (std::fabs(speed) > train->MaxSpeed)
        {
            speed = speed > 0.0f ? train->MaxSpeed : -train->MaxSpeed;
        }

        train->DesiredSpeed = speed;
    }

    abl.GetCodeToken();
}

namespace
{
    /// <summary>lockgateopen / lockgateclosed / releasegatelock: sets a gate's two lock flags.</summary>
    auto SetGateLocks(MCAblRuntime& abl, int32_t blownOpen, int32_t lockedClosed) -> void
    {
        abl.GetCodeToken();
        abl.GetCodeToken();
        abl.ExecExpression();
        int32_t partId = abl.Top().Integer;
        abl.Pop();
        std::shared_ptr<MCBaseObject> object = ObjectList()->FindObjectFromPart(partId);

        if (object && object->ObjectClass == MCObjectClass::Gate)
        {
            static_cast<MCGate&>(*object).BlownOpen = blownOpen;
            static_cast<MCGate&>(*object).LockedClosed = lockedClosed;
        }

        abl.GetCodeToken();
    }
}

auto ExecHbLockGateOpen(MCAblRuntime& abl) -> void
{
    SetGateLocks(abl, 1, 0);
}

auto ExecHbLockGateClosed(MCAblRuntime& abl) -> void
{
    SetGateLocks(abl, 0, 1);
}

auto ExecHbReleaseGateLock(MCAblRuntime& abl) -> void
{
    SetGateLocks(abl, 0, 0);
}

auto ExecHbIsGateOpen(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t partId = abl.Top().Integer;
    abl.Top().Integer = 0;

    if (!IsGroupId(partId))
    {
        std::shared_ptr<MCBaseObject> object = ObjectList()->FindObjectFromPart(partId);

        if (object && object->ObjectClass == MCObjectClass::Gate)
        {
            abl.Top().Integer = static_cast<MCGate&>(*object).IsOpen != 0 ? 1 : 0;
        }
    }

    abl.GetCodeToken();
    return MCAblTypeId::Integer;
}

namespace
{
    /// <summary>How much of a pilot's worth is left by wounds (0 to 6).</summary>
    constexpr float WoundEffectiveness[7] = {1.0f, 0.95f, 0.85f, 0.75f, 0.5f, 0.3f, 0.0f};

    /// <summary>An armor location's share left, scaled into 0.4 .. 1.0.</summary>
    auto ArmorFactor(const MCArmorLocation& location) -> double
    {
        return static_cast<double>(location.CurArmor) / static_cast<double>(location.MaxArmor) * 0.6 + 0.4;
    }

    /// <summary>getunitstatus of a mech: its armor state times its weapon effectiveness (without the pilot).</summary>
    auto MechStatus(MCMover& mech) -> float
    {
        // Armor locations: 0 head, 1 center torso, 2 / 3 arms, 4 / 5 side torsos, 8 rear center torso, 9 / 10 legs.
        const std::span<MCArmorLocation> armor = mech.Armor;
        float centerArmor = armor[1].CurArmor;
        uint8_t centerMax = armor[1].MaxArmor;

        if (centerArmor > armor[8].CurArmor)
        {
            centerArmor = armor[8].CurArmor;
            centerMax = armor[8].MaxArmor;
        }

        double head = ArmorFactor(armor[0]);
        double sides = static_cast<double>(armor[5].CurArmor + armor[4].CurArmor) /
                           static_cast<double>(armor[5].MaxArmor + armor[4].MaxArmor) * 0.25 +
                       0.75;
        float sidesFactor = static_cast<float>(sides);
        int32_t limbMax = armor[10].MaxArmor + armor[9].MaxArmor + armor[3].MaxArmor + armor[2].MaxArmor;
        double limbs =
            static_cast<double>(armor[10].CurArmor + armor[9].CurArmor + armor[3].CurArmor + armor[2].CurArmor) /
                static_cast<double>(limbMax) * 0.25 +
            0.75;
        double center = (static_cast<double>(centerArmor) / static_cast<double>(centerMax) + 1.0) * 0.5;
        return static_cast<float>(center * limbs * sidesFactor * sidesFactor * static_cast<float>(head));
    }

    /// <summary>getunitstatus of a ground vehicle: the product of its five armor locations' factors.</summary>
    auto VehicleStatus(MCMover& vehicle) -> float
    {
        const std::span<MCArmorLocation> armor = vehicle.Armor;
        double turret = 1.0;

        if (armor[4].MaxArmor != 0)
        {
            turret = ArmorFactor(armor[4]);
        }

        return static_cast<float>(turret * ArmorFactor(armor[0]) * ArmorFactor(armor[1]) * ArmorFactor(armor[2]) *
                                  ArmorFactor(armor[3]));
    }

    /// <summary>The share of <paramref name="damageLevel"/> the damage leaves (at least 0).</summary>
    auto HealthLeft(MCGameObject& object, uint32_t damageLevel) -> double
    {
        float maxDamage = static_cast<float>(static_cast<int32_t>(damageLevel));
        float left = maxDamage - object.GetDamage();

        if (left < 0.0f)
        {
            left = 0.0f;
        }

        return static_cast<double>(left) / static_cast<double>(static_cast<int32_t>(damageLevel));
    }

    /// <summary>The damage taken as a share of <paramref name="damageLevel"/>, both truncated, capped at 1.</summary>
    auto DamageTaken(MCGameObject& object, int32_t damageLevel) -> double
    {
        int32_t damage = X87Ftol(object.GetDamage());

        if (damage > damageLevel)
        {
            damage = damageLevel;
        }

        return static_cast<double>(damage) / static_cast<double>(damageLevel);
    }
}

auto ExecHbGetUnitStatus(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    std::shared_ptr<MCBaseObject> baseObject = ObjectList()->FindObjectFromPart(abl.Top().Integer);
    abl.Top().Integer = 0;

    if (baseObject)
    {
        const auto object = std::static_pointer_cast<MCGameObject>(baseObject);
        // Port fix: other classes scale an uninitialized local in the original.
        double status = 0.0;

        switch (object->ObjectClass)
        {
            case MCObjectClass::BattleMech:
            case MCObjectClass::GroundVehicle:
            {
                const auto mover = std::static_pointer_cast<MCMover>(object);
                float weaponShare;
                float armorStatus;

                if (object->ObjectClass == MCObjectClass::BattleMech)
                {
                    weaponShare = mover->WeaponEffectiveness / mover->MaxWeaponEffectiveness;
                    armorStatus = MechStatus(*mover);
                }
                else
                {
                    weaponShare = mover->MaxWeaponEffectiveness == 0.0f
                                      ? 1.0f
                                      : mover->WeaponEffectiveness / mover->MaxWeaponEffectiveness;
                    armorStatus = VehicleStatus(*mover);
                }

                // Port fix: wounds past 6 index past the table in the original.
                int32_t wounds = std::clamp(X87Ftol(object->GetPilot()->Wounds), 0, 6);
                float pilotShare = WoundEffectiveness[wounds];

                if (object->IsDestroyed() || object->IsDisabled())
                {
                    status = 0.0f * armorStatus * weaponShare;
                }
                else
                {
                    status = pilotShare * armorStatus * weaponShare;
                }
                break;
            }

            case MCObjectClass::Building:
                status = HealthLeft(*object, static_cast<MCBuildingType&>(*object->GetObjectType()).DmgLevel);
                break;
            case MCObjectClass::TreeBuilding:
                status = HealthLeft(*object, static_cast<MCTreeBuildingType&>(*object->GetObjectType()).DmgLevel);
                break;
            case MCObjectClass::MiscTerrainObject:
            {
                uint32_t damageLevel = 0;
                // Original behaviour: a kind getDamageLevel doesn't list divides 0 by 0.
                GetDamageLevel(*object, damageLevel);
                status = 1.0 - DamageTaken(*object, static_cast<int32_t>(damageLevel));
                break;
            }

            case MCObjectClass::TrainCar:
                // Original behaviour (OB-047): a train car reports the damage taken, not the health left.
                status = DamageTaken(*object, static_cast<MCTrainCarType&>(*object->GetObjectType()).Damage);
                break;
            case MCObjectClass::Turret:
                status = 1.0 - DamageTaken(*object, static_cast<int32_t>(
                                                        static_cast<MCTurretType&>(*object->GetObjectType()).DmgLevel));
                break;
            case MCObjectClass::Gate:
                status = 1.0 - DamageTaken(*object, static_cast<int32_t>(
                                                        static_cast<MCGateType&>(*object->GetObjectType()).DmgLevel));
                break;
            default:
                break;
        }

        abl.Top().Real = static_cast<float>(status * 100.0);
    }

    abl.GetCodeToken();
    return MCAblTypeId::Real;
}

auto ExecHbRelPosPoint(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    std::span<float> point = abl.NextReference<float>();
    abl.Pop();
    float angle = abl.NextReal();
    float distance = abl.NextReal();
    uint32_t flags = static_cast<uint32_t>(abl.NextInteger());
    abl.GetCodeToken();
    std::span<float> result = abl.NextReference<float>();
    abl.Pop();
    MCVector3D start;
    start.X = ArrayArgumentAt<float>(point, 0);
    start.Y = ArrayArgumentAt<float>(point, 1);
    start.Z = 0.0f;
    MCVector3D position = RelativePositionToPoint(start, angle, distance, flags);
    PutArrayArgument(result, {position.X, position.Y, position.Z});
    abl.GetCodeToken();
}

auto ExecHbRelPosObject(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t partId = abl.Top().Integer;
    abl.Pop();
    float angle = abl.NextReal();
    float distance = abl.NextReal();
    uint32_t flags = static_cast<uint32_t>(abl.NextInteger());
    abl.GetCodeToken();
    std::span<float> result = abl.NextReference<float>();
    abl.Pop();
    std::shared_ptr<MCGameObject> object = FindObject(abl, partId);

    if (object)
    {
        MCVector3D position = object->RelativePosition(angle, distance, flags);
        PutArrayArgument(result, {position.X, position.Y, position.Z});
    }

    abl.GetCodeToken();
}

namespace
{
    /// <summary>The damage state of the body location an armor location covers (the rear locations, from
    /// numBodyLocations on, cover the torsos from 1 on).</summary>
    auto ArmorLocationState(MCMover& mover, int32_t armorIndex) -> uint8_t
    {
        if (armorIndex < mover.NumBodyLocations())
        {
            return mover.BodyAt(armorIndex).DamageState;
        }

        return mover.BodyAt(armorIndex - mover.NumBodyLocations() + 1).DamageState;
    }
}

auto ExecHbRepair(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t partId = abl.Top().Integer;
    abl.Pop();
    float points = abl.NextReal();
    std::shared_ptr<MCBaseObject> object = ObjectList()->FindObjectFromPart(partId);

    if (object && object->ObjectClass == MCObjectClass::BattleMech)
    {
        // Fills internal structure first, then armor, location by location, skipping destroyed ones.
        const auto mech = std::static_pointer_cast<MCMover>(object);

        for (int32_t i = 0; i < mech->NumBodyLocations(); i++)
        {
            MCBodyLocation& location = mech->BodyAt(i);
            float needed = static_cast<float>(location.MaxInternalStructure) - location.CurInternalStructure;

            if (location.DamageState != 2 && needed > 0.0f)
            {
                if (points <= needed)
                {
                    location.CurInternalStructure += points;
                    points = 0.0f;
                    break;
                }

                points -= needed;
                location.CurInternalStructure = static_cast<float>(location.MaxInternalStructure);
            }
        }

        for (int32_t i = 0; i < mech->NumArmorLocations(); i++)
        {
            MCArmorLocation& location = mech->Armor[i];
            float needed = static_cast<float>(location.MaxArmor) - location.CurArmor;

            if (ArmorLocationState(*mech, i) != 2 && needed > 0.0f)
            {
                if (points <= needed)
                {
                    location.CurArmor += points;
                    break;
                }

                points -= needed;
                location.CurArmor = static_cast<float>(location.MaxArmor);
            }
        }
    }

    abl.GetCodeToken();
}

auto ExecHbGetRepairState(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t partId = abl.Top().Integer;
    abl.Pop();
    // The percentage of internal structure and armor left, over the locations that aren't destroyed.
    double sum = 0.0;
    int32_t maximum = 0;
    std::shared_ptr<MCBaseObject> object = ObjectList()->FindObjectFromPart(partId);

    if (object && IsMover(*object))
    {
        const auto mover = std::static_pointer_cast<MCMover>(object);

        for (int32_t i = 0; i < mover->NumBodyLocations(); i++)
        {
            if (mover->BodyAt(i).DamageState != 2)
            {
                sum += mover->BodyAt(i).CurInternalStructure;
                maximum += mover->BodyAt(i).MaxInternalStructure;
            }
        }

        for (int32_t i = 0; i < mover->NumArmorLocations(); i++)
        {
            if (ArmorLocationState(*mover, i) != 2)
            {
                sum += mover->Armor[i].CurArmor;
                maximum += mover->Armor[i].MaxArmor;
            }
        }
    }

    if (maximum != 0)
    {
        abl.PushInteger(X87Ftol(sum * 100.0 / static_cast<double>(maximum)));
    }
    else
    {
        // Original behaviour (OB-111): with no object, or no location left, MCX.EXE divides by zero and __ftol turns
        // the NaN or infinity into 0x80000000.
        abl.PushInteger(INT32_MIN);
    }

    abl.GetCodeToken();
    return MCAblTypeId::Integer;
}

auto ExecHbIsTeamTargeting(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t teamId = abl.Top().Integer;
    abl.Pop();
    uint32_t targetId = static_cast<uint32_t>(abl.NextInteger());
    uint32_t exceptId = static_cast<uint32_t>(abl.NextInteger());
    std::shared_ptr<MCTeam> team;

    if (teamId == 500)
    {
        team = InnerSphereTeam();
    }
    else if (teamId == 0x1f6)
    {
        team = AlliedTeam();
    }
    else if (teamId == 0x1f5)
    {
        team = ClanTeam();
    }

    int targeting = 0;

    if (team)
    {
        targeting = team->IsTargeting(targetId, exceptId);
    }

    abl.PushInteger(targeting != 0 ? 1 : 0);
    abl.GetCodeToken();
    return MCAblTypeId::Boolean;
}

auto ExecHbGetFixed(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    int32_t moverId = abl.Top().Integer;
    abl.Pop();
    int32_t bayId = abl.NextInteger();
    uint32_t params = static_cast<uint32_t>(abl.NextInteger());

    // -1 ordered, 0 order refused, 1 bay out of points, 2 wrong kind of bay, 3 already this bay's, 4 bay busy,
    // 5 already being fixed, 6 needs nothing, 7 not a mech or vehicle, 8 not a repair bay, 9 other side.
    int32_t result = -1;
    std::shared_ptr<MCBaseObject> bayObject = ObjectList()->FindObjectFromPart(bayId);

    if (!bayObject || bayObject->ObjectClass != MCObjectClass::TreeBuilding ||
        static_cast<MCTreeBuilding&>(*bayObject).CanRefit == 0)
    {
        result = 8;
    }
    else
    {
        const auto bay = std::static_pointer_cast<MCTreeBuilding>(bayObject);

        if (bay->GetRefitPoints() > 0.0f)
        {
            std::shared_ptr<MCBaseObject> moverObject = ObjectList()->FindObjectFromPart(moverId);

            if (!moverObject || (moverObject->ObjectClass != MCObjectClass::BattleMech &&
                                 moverObject->ObjectClass != MCObjectClass::GroundVehicle))
            {
                result = 7;
            }
            else
            {
                const auto mover = std::static_pointer_cast<MCMover>(moverObject);

                if (bay->GetAlignment() != mover->GetAlignment())
                {
                    result = 9;
                }
                else if (LockObject(bay->RefitBuddy))
                {
                    result = (LockObject(bay->RefitBuddy) != mover) ? 4 : 3;
                }
                else
                {
                    // A mech bay fixes mechs only, a vehicle bay vehicles only.
                    bool rightBay = (mover->ObjectClass == MCObjectClass::BattleMech) == (bay->MechBay != 0);

                    if (!rightBay)
                    {
                        result = 2;
                    }
                    else if (LockObject(mover->RefitBuddy))
                    {
                        result = 5;
                    }
                    else if (mover->NeedsRefit(0) == 0)
                    {
                        result = 6;
                    }
                    else
                    {
                        result = mover->GetPilot()->OrderGetFixed(MCOrderOrigin::Commander, bay, params) != 0 ? -1 : 0;
                    }
                }
            }
        }
        else
        {
            result = 1;
        }
    }

    abl.PushInteger(result);
    abl.GetCodeToken();
    return MCAblTypeId::Integer;
}
