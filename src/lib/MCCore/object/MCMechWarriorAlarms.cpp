#include "stdafx.h"
#include "object/MCMechWarrior.h"
#include "abl/MCAblRuntime.h"
#include "lib/MCFatal.h"
#include "main/MCCoopDiagnostics.h"
#include "network/MCMultiPlayer.h"
#include "object/MCMover.h"
#include "object/MCMoverGameSystem.h"
#include "object/MCObjectQueue.h"
#include "object/MCObjectSystem.h"
#include "sound/MCRadio.h"

// The pilot's alarms: raising them, and the handlers the game runs before the brain's.

const std::array<std::string_view, NumPilotAlarms> PilotAlarmFunctionName = {"handletargetofweaponfire",
                                                                             "handlehitbyweaponfire",
                                                                             "handledamagetakenrate",
                                                                             "handledeathofmate",
                                                                             "handlecripplingoffriendlyvehicle",
                                                                             "handledestructionoffriendlyvehicle",
                                                                             "handleincapacitationofvehicle",
                                                                             "handledestructionofvehicle",
                                                                             "handlewithdraw",
                                                                             "handlemoralebreak",
                                                                             "handlecollision",
                                                                             "handleguardbreach",
                                                                             "handlekilledtarget",
                                                                             "handlematefiredweapon",
                                                                             "handleplayerorder",
                                                                             "handlenomovepath",
                                                                             "handlegateclosing"};

namespace
{
    /// <summary>
    /// Port diagnostic (co-op host): "no move path" for a mover the players do not command, with the reason the game
    /// gave (triggerId, a negative code: -4 and -13 are the common ones in MCMechWarriorMovement.cpp), once per mover and
    /// reason in 10 seconds. A group that stands by a bridge for minutes (MIS0404, session of 2026-11-16) is a group
    /// that cannot find its way, and nothing said so.
    /// </summary>
    void LogCooperativeNoMovePath(MCMechWarrior& pilot, uint32_t triggerId)
    {
        const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();

        // -14 is raised whenever an order is cleared in the ordinary way (MCMechWarriorOrders.cpp): not a failure.
        if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || !multiplayer->IsHost ||
            !multiplayer->InMission || static_cast<int32_t>(triggerId) == -14)
        {
            return;
        }

        const auto vehicle = std::static_pointer_cast<MCMover>(LockObject(pilot.Vehicle));

        if (vehicle == nullptr || (vehicle->CommanderId >= 0 && vehicle->CommanderId <= 2))
        {
            return;
        }

        static std::unordered_map<int64_t, float> last;
        static float lastClock = 0.0f;
        static uint32_t lastMission = 0;

        if (CooperativeDiagnosticMissionChanged(lastMission) || ScenarioTime < lastClock)
        {
            last.clear();
        }

        lastClock = ScenarioTime;
        const int64_t key = static_cast<int64_t>(vehicle->PartId) * 4096 + (static_cast<int32_t>(triggerId) & 0xfff);

        if (const auto found = last.find(key); found != last.end() && ScenarioTime - found->second < 10.0f)
        {
            return;
        }

        last[key] = ScenarioTime;
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP_AI;event=nomovepath;t={:.0f};part={};name={};commander={};reason={};at=({:.0f},{:.0f})", ScenarioTime,
            vehicle->PartId, vehicle->DebugStatus, static_cast<int32_t>(vehicle->CommanderId),
            static_cast<int32_t>(triggerId), vehicle->GetPosition().X, vehicle->GetPosition().Y));
    }
}

auto MCMechWarrior::TriggerAlarm(MCPilotAlarmType alarm, uint32_t triggerId) -> int32_t
{
    if (alarm == MCPilotAlarmType::NoMovePath)
    {
        LogCooperativeNoMovePath(*this, triggerId);
    }

    MCPilotAlarm& pilotAlarm = AlarmOf(alarm);

    if (pilotAlarm.NumTriggers == MCPilotAlarm::MaxTriggers)
    {
        return -1;
    }

    pilotAlarm.Trigger[pilotAlarm.NumTriggers] = triggerId;
    pilotAlarm.NumTriggers++;
    return 0;
}

auto MCMechWarrior::HandleAlarm(MCPilotAlarmType alarm, uint32_t triggerId) -> int32_t
{
    const auto mover = std::static_pointer_cast<MCMover>(LockObject(Vehicle));
    Assert(mover != nullptr, 0, " bad vehicle for pilot ");

    if (mover->GetAwake() == 0)
    {
        return 0;
    }

    if (alarm == MCPilotAlarmType::VehicleIncapacitated)
    {
        HandleOwnVehicleIncapacitation(triggerId);
    }
    else if (alarm == MCPilotAlarmType::VehicleDestroyed)
    {
        HandleOwnVehicleDestruction(triggerId);
    }
    else if (alarm == MCPilotAlarmType::VehicleWithdrawn)
    {
        HandleOwnVehicleWithdrawn();
    }

    const auto alarmIndex = static_cast<size_t>(alarm);

    if ((MultiPlayer() == nullptr || MultiPlayer()->IsServer != 0) && BrainAlarmHandled[alarmIndex])
    {
        const std::shared_ptr<MCGameObject> vehicle = LockObject(Vehicle);
        MCAblBrainScope brain(GetGroup(), vehicle, static_cast<int32_t>(vehicle->ObjectClass), weak_from_this());
        AblRuntime()->Brain.Alarm = std::to_underlying(alarm);
        Brain->Execute({}, Brain->FindFunction(PilotAlarmFunctionName[alarmIndex], true));
    }

    return 0;
}

auto MCMechWarrior::GetAlarmTriggers(MCPilotAlarmType alarm, std::span<uint32_t> triggerList) -> int32_t
{
    const MCPilotAlarm& pilotAlarm = AlarmOf(alarm);
    std::copy_n(pilotAlarm.Trigger.begin(), pilotAlarm.NumTriggers, triggerList.begin());
    return pilotAlarm.NumTriggers;
}

auto MCMechWarrior::CheckAlarms() -> int32_t
{
    std::optional<MCAblBrainScope> brain;

    if (Brain != nullptr)
    {
        const std::shared_ptr<MCGameObject> vehicle = LockObject(Vehicle);
        brain.emplace(GetGroup(), vehicle, static_cast<int32_t>(vehicle->ObjectClass), weak_from_this());
    }

    for (int32_t code = 0; code < NumPilotAlarms; code++)
    {
        const auto alarm = static_cast<MCPilotAlarmType>(code);

        if (AlarmOf(alarm).NumTriggers == 0)
        {
            continue;
        }

        switch (alarm)
        {
            case MCPilotAlarmType::TargetOfWeaponFire:
                HandleTargetOfWeaponFire();
                break;
            case MCPilotAlarmType::HitByWeaponFire:
                HandleHitByWeaponFire();
                break;
            case MCPilotAlarmType::DamageTakenRate:
                HandleDamageTakenRate();
                break;
            case MCPilotAlarmType::DeathOfMate:
                HandleUnitMateDeath();
                break;
            case MCPilotAlarmType::FriendlyVehicleCrippled:
                HandleFriendlyVehicleCrippled();
                break;
            case MCPilotAlarmType::FriendlyVehicleDestroyed:
                HandleFriendlyVehicleDestruction();
                break;
            case MCPilotAlarmType::VehicleIncapacitated:
                HandleOwnVehicleIncapacitation(0);
                break;
            case MCPilotAlarmType::VehicleDestroyed:
                HandleOwnVehicleDestruction(0);
                break;
            case MCPilotAlarmType::VehicleWithdrawn:
                HandleOwnVehicleWithdrawn();
                break;
            case MCPilotAlarmType::MoraleBreak:
                HandleMoraleBreak();
                break;
            case MCPilotAlarmType::Collision:
                HandleCollision();
                break;
            case MCPilotAlarmType::KilledTarget:
                HandleKilledTarget();
                break;
            case MCPilotAlarmType::MateFiredWeapon:
                HandleUnitMateFiredWeapon();
                break;
            case MCPilotAlarmType::PlayerOrder:
                HandlePlayerOrder();
                break;
            case MCPilotAlarmType::NoMovePath:
                HandleNoMovePath();
                break;
            case MCPilotAlarmType::GateClosing:
                HandleGateClosing();
                break;
            default:
                break;
        }

        const auto alarmIndex = static_cast<size_t>(code);

        if ((MultiPlayer() == nullptr || MultiPlayer()->IsServer != 0) && Brain != nullptr &&
            BrainAlarmHandled[alarmIndex])
        {
            AblRuntime()->Brain.Alarm = code;
            Brain->Execute({}, Brain->FindFunction(PilotAlarmFunctionName[alarmIndex], true));
        }

        ClearAlarm(alarm);
    }

    return 0;
}

auto MCMechWarrior::HandleTargetOfWeaponFire() -> int32_t
{
    // The original told the interface here (InterfaceObject::ObjectAttacked, an empty hook).
    return 0;
}

auto MCMechWarrior::HandleHitByWeaponFire() -> int32_t
{
    if (AlarmOf(MCPilotAlarmType::HitByWeaponFire).Trigger[0] != 0)
    {
        RadioMessage(MCRadioMessageType::UnderAttack, 1);
    }

    return 0;
}

auto MCMechWarrior::HandleCollision() -> int32_t
{
    ObjectList()->FindObjectFromPart(static_cast<int32_t>(AlarmOf(MCPilotAlarmType::Collision).Trigger[0]));
    return 0;
}

auto MCMechWarrior::HandleDamageTakenRate() -> int32_t
{
    return 0;
}

auto MCMechWarrior::HandleUnitMateDeath() -> int32_t
{
    const int32_t mateId = static_cast<int32_t>(AlarmOf(MCPilotAlarmType::DeathOfMate).Trigger[0]);

    if (LockObject(Vehicle)->PartId == mateId)
    {
        return 0;
    }

    return GetMoverFromPartId(mateId) != nullptr ? 0 : -1;
}

auto MCMechWarrior::HandleFriendlyVehicleCrippled() -> int32_t
{
    return 0;
}

auto MCMechWarrior::HandleFriendlyVehicleDestruction() -> int32_t
{
    return 0;
}

auto MCMechWarrior::HandleOwnVehicleIncapacitation(uint32_t cause) -> int32_t
{
    const auto mover = std::static_pointer_cast<MCMover>(LockObject(Vehicle));
    Assert(mover != nullptr, 0, " pilot has no vehicle ");

    if (cause < 2 || cause == 0x42)
    {
        mover->HandleEjection();
    }

    ClearCurTacOrder(0, 0);
    OrderState = MCOrderState::General;

    for (std::unique_ptr<MCMovePath>& path : MoveOrders.Path)
    {
        path->NumSteps = 0;
    }

    MoveOrders.Reset();
    PathManager().Remove(*this);
    AttackOrders.Reset();
    SetLastTarget(nullptr, 0, 0);
    return 0;
}

auto MCMechWarrior::HandleOwnVehicleDestruction(uint32_t cause) const -> int32_t
{
    Assert(LockObject(Vehicle) != nullptr, 0, "handleOwnVehicleDestruction:pilot has no vehicle ");
    return 0;
}

auto MCMechWarrior::HandleOwnVehicleWithdrawn() -> int32_t
{
    Assert(LockObject(Vehicle) != nullptr, 0, "handleOwnVehicleWithdrawn:pilot has no vehicle ");
    Status = 2;
    return 0;
}

auto MCMechWarrior::HandleMoraleBreak() -> int32_t
{
    MCTacticalOrder order;
    order.Reset();
    order.Reset(MCOrderOrigin::Self, MCTacticalOrderCode::Withdraw, 0);
    SetAlarmTacOrder(order, 10);
    return 0;
}

auto MCMechWarrior::HandleKilledTarget() -> int32_t
{
    std::shared_ptr<MCBaseObject> target =
        ObjectList()->FindObjectFromPart(static_cast<int32_t>(AlarmOf(MCPilotAlarmType::KilledTarget).Trigger[0]));

    if (target == nullptr)
    {
        return 0;
    }

    // Count the kill and score gunnery points by what it was.
    int32_t killType = -1;
    float points = 10.0f;
    MCRadioMessageType message;

    switch (target->ObjectClass)
    {
        case MCObjectClass::BattleMech:
        {
            killType = static_cast<int32_t>(std::static_pointer_cast<MCGameObject>(target)->GetMechClass());
            points = KillSkill[killType];
            NumKilled[killType][1]++;
            message = MCRadioMessageType::MechDestroyed;
            break;
        }
        case MCObjectClass::GroundVehicle:
        case MCObjectClass::Turret:
        {
            killType = 5;
            points = KillSkill[4];
            NumKilled[5][1]++;
            message = MCRadioMessageType::VehicleDestroyed;
            break;
        }
        case MCObjectClass::Elemental:
        {
            killType = 6;
            points = KillSkill[5];
            NumKilled[6][1]++;
            message = MCRadioMessageType::ObjectDestroyed;
            break;
        }
        default:
            message = MCRadioMessageType::ObjectDestroyed;
            break;
    }

    RadioMessage(message, 0);

    // A tenth for killing one of our own (or an ally's).
    if (std::abs(std::static_pointer_cast<MCGameObject>(target)->GetAlignment() - Alignment) < 2)
    {
        points = points * 0.1f;
    }

    SkillPoints[SkillGunnery] = points + SkillPoints[SkillGunnery];

    if (MultiPlayer() != nullptr && MultiPlayer()->IsServer != 0 && killType != -1)
    {
        MultiPlayer()->AddPilotKillStat(static_cast<MCMover&>(*LockObject(Vehicle)), killType);
    }

    return 0;
}

auto MCMechWarrior::HandleUnitMateFiredWeapon() -> int32_t
{
    return 0;
}

auto MCMechWarrior::HandlePlayerOrder() -> int32_t
{
    if (GetVehicleStatus() == 5 && CurTacOrder.Code != MCTacticalOrderCode::PowerDown)
    {
        OrderPowerUp(0, MCOrderOrigin::Self);
    }

    return 0;
}

auto MCMechWarrior::HandleNoMovePath() -> int32_t
{
    if (CurTacOrder.Code == MCTacticalOrderCode::GetFixed)
    {
        ClearCurTacOrder(1, 0);
        RadioMessage(MCRadioMessageType::MoveBlocked, 0);
    }

    return 0;
}

auto MCMechWarrior::HandleGateClosing() -> int32_t
{
    return 0;
}
