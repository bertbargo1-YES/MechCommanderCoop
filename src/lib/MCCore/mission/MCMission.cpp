#include "stdafx.h"
#include "mission/MCMission.h"
#include "object/MCBattleMech.h"
#include "object/MCBattleMechType.h"
#include "object/MCGroundVehicle.h"
#include "object/MCMechWarrior.h"
#include "object/MCContactSystem.h"
#include "object/MCForces.h"
#include "object/MCSensorSystem.h"
#include "object/MCTeam.h"
#include "sprite/MCSpriteMath.h"
#include "object/MCMover.h"
#include "ai/MCMoveGeometry.h"
#include "lib/MCFatal.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCInventoryBlock.h"
#include "logistics/MCMechInventoryBlock.h"
#include "logistics/MCPilotInventoryBlock.h"
#include "logistics/MCVehicleInventoryBlock.h"
#include "logistics/MCCompInventoryBlock.h"
#include "logistics/MCDragIcon.h"
#include "logistics/MCLogRows.h"
#include "main/MCGamePaths.h"
#include "main/MCCoopDiagnostics.h"
#include "logistics/MCConnectMenu.h"
#include "gui/MCGuiSmackerWindow.h"
#include "logistics/MCMissionLogisticsBridge.h"
#include "camera/MCCamera.h"
#include "camera/MCMainWindow.h"
#include "color/MCPalette.h"
#include "gui/MCGuiButton.h"
#include "gui/MCGuiGlobals.h"
#include "gui/MCGuiPort.h"
#include "gui/MCUpdateDisplay.h"
#include "iface/MCTacticalInterface.h"
#include "lib/MCFile.h"
#include "lib/MCFitIniFile.h"
#include "linkup/MCFidpPlayer.h"
#include "logistics/MCPurchaseDlg.h"
#include "logistics/MCReusableDialog.h"
#include "logistics/MCFileScrollPane.h"
#include "logistics/MCGameList.h"
#include "logistics/MCLogComboBox.h"
#include "logistics/MCLogSlider.h"
#include "logistics/MCSplashScreen.h"
#include "main/MCSystemConfig.h"
#include "main/MCGameSession.h"
#include "main/MCLogistics.h"
#include "main/MCMissionGlobals.h"
#include "main/MCGameStrings.h"
#include "mission/MCMissionResultsScreen.h"
#include "mission/MCScenario.h"
#include "network/MCMultiPlayer.h"
#include "network/MCMPGameConfiguration.h"
#include "main/MCGameContext.h"
#include "object/MCGameSystemReader.h"
#include "object/MCMasterComponent.h"
#include "object/MCObjectTypeManager.h"
#include "sound/MCSoundSystem.h"
#include "engine/MCByteFlag.h"
#include "terrain/MCTacticalMap.h"
#include "terrain/MCTerrain.h"
#include "vfx/MCVfxFunctions.h"
#include "platform/MCFileSystem.h"
#include "platform/MCInput.h"
#include "platform/MCSmacker.h"
#include "platform/MCWin32Defs.h"
#include "logistics/MCBriefingScreen.h"

int32_t GlobalGameSegment = 0;
float MinPilotSkill = 0.0f;
float MaxPilotSkill = 0.0f;
uint32_t ScenarioResult = 0;
int SomethingOnFire = 0;

namespace
{
    /// <summary>
    /// An empty movie or scenario name list (the port's name): the mission heap's <c>malloc(0)</c> returned null.
    /// </summary>
    constexpr int32_t NoRamForMissionLists = static_cast<int32_t>(0xFACC0003);
    /// <summary>The logistics music.</summary>
    constexpr int32_t LogisticsTrack = 0x17;
    /// <summary>The briefing music.</summary>
    constexpr int32_t BriefingTrack = 0x16;

    /// <summary>
    /// Reads the names <c>&lt;prefix&gt;0</c> .. <c>&lt;prefix&gt;(count-1)</c> of the current block into
    /// <paramref name="names"/>.
    /// </summary>
    /// <returns>0, a FIT read error, or NoRamForMissionLists for a count of 0.</returns>
    int32_t ReadNameList(MCFitIniFile& file, std::string_view prefix, uint32_t count, std::vector<std::string>& names)
    {
        names.assign(count, std::string());

        if (count == 0)
        {
            return NoRamForMissionLists;
        }

        for (uint32_t i = 0; i < count; i++)
        {
            MCFitResult<std::string> name = file.Read<std::string>(std::format("{}{}", prefix, i));

            if (!name)
            {
                return std::to_underlying(name.error());
            }

            names[i] = std::move(*name);
        }

        return 0;
    }

    /// <summary>Reads entry <paramref name="name"/> as the original's ReadId calls did (zero when missing).</summary>
    template <MCFitValue T> int32_t ReadLegacy(MCFitIniFile& file, std::string_view name, T& value)
    {
        return MCGameSystemReader::ReadValue(file, name, value);
    }

    /// <summary>Reads a state entry (zero when missing).</summary>
    int32_t ReadState(MCFitIniFile& file, std::string_view name, MCMissionState& state)
    {
        uint32_t value = std::to_underlying(state);
        const int32_t result = ReadLegacy(file, name, value);
        state = static_cast<MCMissionState>(value);
        return result;
    }

    /// <summary>Switches a full-screen display back to 8 bits after a movie.</summary>
    void ResetFullScreenDisplay()
    {
        if (GFullScreen != 0)
        {
            GuiSystem().ResetDisplay(GuiSystem().Width(), GuiSystem().Height(), 8);
        }
    }

    /// <summary>A new callback running <paramref name="exec"/>, registered with the application.</summary>
    std::shared_ptr<MCGuiCallback> AddCallback(std::function<void()> exec)
    {
        auto callback = std::make_shared<MCGuiCallback>();
        callback->SetExec(std::move(exec));
        GuiSystem().AddCallback(callback);
        return callback;
    }

    /// <summary>Unregisters and frees <paramref name="callback"/>, if there is one.</summary>
    void RemoveCallback(std::shared_ptr<MCGuiCallback>& callback)
    {
        if (callback != nullptr)
        {
            if (HasGuiSystem())
            {
                GuiSystem().RemoveCallback(*callback);
            }

            callback.reset();
        }
    }
}

auto Mission() -> std::shared_ptr<MCMission>
{
    return MCGameContext::Current().Mission();
}

namespace
{
    /// <summary>
    /// Port diagnostic: in a co-op mission, twice a second for the first thirty seconds, one line of the state that
    /// decides whether the simulation is advancing. It is written from the per-frame callback, so it still appears if the
    /// scenario's own update is skipped (a guest stuck on the loading screen leaves no other trace).
    /// </summary>
    void LogCooperativeStartupHeartbeat(bool ranScenario)
    {
        const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        const std::shared_ptr<MCScenario> scenario = Scenario();

        if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || scenario == nullptr)
        {
            return;
        }

        constexpr uint32_t windowMs = 30000;
        constexpr uint32_t everyMs = 500;
        static const MCScenario* current = nullptr;
        static uint32_t firstMs = 0;
        static uint32_t lastMs = 0;
        const uint32_t now = MCPort::Milliseconds();

        if (current != scenario.get())
        {
            current = scenario.get();
            firstMs = now;
            lastMs = now - everyMs;
        }

        if (now - firstMs > windowMs || now - lastMs < everyMs)
        {
            return;
        }

        lastMs = now;
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: startup heartbeat t={}ms ranScenario={} turn={} startingUp={} countdown={} result={} sharedResult={} "
            "inMission={} instance={} paused={} endRequested={} missionState={} fps={:.1f}",
            now - firstMs, ranScenario, Turn, scenario->StartingUp, scenario->StartUpCountdown, ScenarioResult,
            multiplayer->ScenarioResult, multiplayer->InMission, multiplayer->ActiveCampaignMissionInstance,
            GamePaused, Mission() != nullptr ? Mission()->EndScenarioRequested : -1,
            Mission() != nullptr ? std::to_underlying(Mission()->State) : -1, FrameRate));
    }

    /// <summary>
    /// The second angle of a track line: a ground vehicle's turret, a mech's torso twist (both from the body), 0 for the
    /// rest. The host sends only a vehicle's turret; a mech's torso is each machine's own.
    /// </summary>
    float CooperativeTrackTurret(MCMover& mover)
    {
        if (mover.ObjectClass == MCObjectClass::GroundVehicle)
        {
            return static_cast<MCGroundVehicle&>(mover).TurretRotation;
        }

        if (mover.ObjectClass == MCObjectClass::BattleMech)
        {
            return static_cast<MCBattleMech&>(mover).TorsoRotation;
        }

        return 0.0f;
    }

    /// <summary>
    /// Port diagnostic (co-op host): every thirty seconds of the mission, one line for each mover on the map (the
    /// players' units too): where it is, how far it has moved since the last line, its state and its path. The
    /// 2026-11-16 session reported enemy mechs standing still for most of a fight (MIS0404), others walking to the far
    /// end of the map, and a player's mech not following its queued waypoints, and the log held only the positions at
    /// which units were hit, so none of them could be confirmed or ruled out.
    /// </summary>
    void LogCooperativeMoverTrack()
    {
        const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();

        if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || !multiplayer->IsHost ||
            !multiplayer->InMission || Scenario() == nullptr)
        {
            return;
        }

        constexpr float everySeconds = 30.0f;
        static float lastLogged = -1.0e9f;
        static std::array<std::array<float, 2>, MCMultiPlayer::MaxMovers> lastAt{};
        static std::array<bool, MCMultiPlayer::MaxMovers> hasLast{};
        static std::array<bool, MCMultiPlayer::MaxMovers> reportedDown{};
        static uint32_t lastMission = 0;

        // A new mission (or the scenario clock running back): begin again.
        if (CooperativeDiagnosticMissionChanged(lastMission) || ScenarioTime < lastLogged)
        {
            lastLogged = -1.0e9f;
            hasLast.fill(false);
            reportedDown.fill(false);
        }

        if (ScenarioTime - lastLogged < everySeconds)
        {
            return;
        }

        lastLogged = ScenarioTime;

        for (int32_t index = 0; index < multiplayer->NumMovers && index < MCMultiPlayer::MaxMovers; ++index)
        {
            const std::shared_ptr<MCMover> mover = multiplayer->RosterMover(index);

            if (mover == nullptr)
            {
                continue;
            }

            // A disabled or destroyed mover is reported once, as such, and then left out: it stands where it fell.
            const auto slot = static_cast<size_t>(index);
            const bool down = static_cast<bool>(mover->IsDisabled()) || static_cast<bool>(mover->IsDestroyed());

            if (down && reportedDown[slot])
            {
                continue;
            }

            reportedDown[slot] = down;
            const MCVector3D position = mover->GetPosition();
            const float moved = hasLast[slot] ? MCFlatDistance(position.X - lastAt[slot][0], position.Y - lastAt[slot][1])
                                              : -1.0f;
            lastAt[slot] = {position.X, position.Y};
            hasLast[slot] = true;
            const std::shared_ptr<MCMechWarrior> pilot = mover->GetPilot();
            const MCMovePath* path = pilot != nullptr ? &pilot->GetMovePath() : nullptr;
            // The body's facing and, for a ground vehicle, its turret's angle from the body (the 2026-11-16 session's
            // LRM carriers pointed different ways on the host's screen and the guest's).
            const float turret = CooperativeTrackTurret(*mover);
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP_TRACK;t={:.0f};part={};name={};commander={};alignment={};at=({:.0f},{:.0f});moved={:.0f};"
                "status={};disabled={};pathStep={};pathSteps={};order={};orderState={};stuck={};facing={:.0f};turret={:.0f}",
                ScenarioTime, mover->PartId, mover->DebugStatus, static_cast<int32_t>(mover->CommanderId),
                mover->GetAlignment(), position.X, position.Y, moved, static_cast<int32_t>(mover->Status),
                static_cast<bool>(mover->IsDisabled()), path != nullptr ? path->CurStep : -1,
                path != nullptr ? path->NumSteps : -1,
                pilot != nullptr ? static_cast<int32_t>(pilot->CurTacOrder.Code) : -1,
                pilot != nullptr ? static_cast<int32_t>(pilot->OrderState) : -1,
                // Standing (under 40 units since the last line) with a path still to walk and not disabled.
                moved >= 0.0f && moved < 40.0f && path != nullptr && path->NumSteps > path->CurStep &&
                    !static_cast<bool>(mover->IsDisabled()),
                MCActorFacing(*mover), turret));
        }
    }

    /// <summary>
    /// Port diagnostic (co-op, every machine): what the players' sensors are doing. One line when the mission starts
    /// (how many sensors this process has made, and when the players' sensors will first scan), one at the first scan,
    /// and one every thirty seconds with the sensors' state and how this machine shows the enemy (in sight, a sensor
    /// blip, nothing). Session of 2026-11-19: "Sensors stopped working" after MIS0103 had been retried several times,
    /// and no line in either log said anything about sensors. Read in the code and fixed the same day: a
    /// sensor's first scan was put off by 0.1 s for every sensor made earlier in the process, and each mission makes a
    /// new pool of 65 (<see cref="MCSensorFirstScanTime"/>). With the fix firstScanFrom is 0.25 in every mission,
    /// whatever madeInProcess says; these lines are how a played session shows it.
    /// </summary>
    void LogCooperativeSensors()
    {
        const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        const std::shared_ptr<MCTeam> home = HomeTeam();

        if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || !multiplayer->InMission ||
            Scenario() == nullptr || home == nullptr || !MCGameContext::Current().HasContactSystem())
        {
            return;
        }

        constexpr float everySeconds = 30.0f;
        static float lastLogged = -1.0e9f;
        static uint32_t lastMission = 0;
        static bool startLogged = false;
        static bool firstScanLogged = false;

        if (CooperativeDiagnosticMissionChanged(lastMission) || ScenarioTime < lastLogged)
        {
            lastLogged = -1.0e9f;
            startLogged = false;
            firstScanLogged = false;
        }

        // The players' team's sensors: how many there are, how many work, how many have scanned, when the next scan is.
        MCSensorSystemManager& sensors = SensorSystemManager();
        int32_t onTeam = 0;
        int32_t enabled = 0;
        int32_t scanned = 0;
        int32_t contactsHeld = 0;
        float nextScanMin = 1.0e9f;
        float nextScanMax = -1.0e9f;

        for (size_t id = 0; id < sensors.Size(); ++id)
        {
            MCSensorSystem& sensor = sensors.Sensor(static_cast<int32_t>(id));

            if (sensor.TeamSensorSlot == -1 || sensor.Team.lock() != home || LockObject(sensor.Owner) == nullptr)
            {
                continue;
            }

            ++onTeam;
            contactsHeld += sensor.NumContacts();
            nextScanMin = std::min(nextScanMin, sensor.NextScanTime);
            nextScanMax = std::max(nextScanMax, sensor.NextScanTime);

            if (sensor.Enabled() != 0)
            {
                ++enabled;
            }

            if (sensor.LastScanTime > 0.0f)
            {
                ++scanned;
            }
        }

        const std::string_view role = multiplayer->IsHost ? "host" : "guest";

        if (!startLogged && onTeam > 0)
        {
            startLogged = true;
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP_SENSOR;event=start;t={:.1f};role={};madeInProcess={};pool={};teamSensors={};firstScanFrom={:.2f};"
                "firstScanTo={:.2f}",
                ScenarioTime, role, MCSensorSystem::NumSensorsMade, sensors.Size(), onTeam, nextScanMin, nextScanMax));
        }

        if (!firstScanLogged && scanned > 0)
        {
            firstScanLogged = true;
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP_SENSOR;event=first-scan;t={:.1f};role={};teamSensors={};scanned={}", ScenarioTime, role, onTeam,
                scanned));
        }

        if (ScenarioTime - lastLogged < everySeconds)
        {
            return;
        }

        lastLogged = ScenarioTime;

        // The enemy's live movers as this machine shows them: 1 in sight, 2 a sensor blip, 0 nothing.
        int32_t enemies = 0;
        int32_t inSight = 0;
        int32_t blips = 0;
        int32_t unseen = 0;

        for (int32_t index = 0; index < multiplayer->NumMovers && index < MCMultiPlayer::MaxMovers; ++index)
        {
            const std::shared_ptr<MCMover> mover = multiplayer->RosterMover(index);

            if (mover == nullptr || mover->GetExists() == 0 || mover->GetAlignment() == home->Alignment ||
                static_cast<bool>(mover->IsDisabled()) || static_cast<bool>(mover->IsDestroyed()))
            {
                continue;
            }

            ++enemies;

            switch (mover->GetContactType(home->Id))
            {
                case 1:
                    ++inSight;
                    break;
                case 2:
                    ++blips;
                    break;
                default:
                    ++unseen;
                    break;
            }
        }

        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP_SENSOR;event=state;t={:.0f};role={};teamSensors={};working={};scanned={};contactsHeld={};nextScanFrom={:.1f};"
            "nextScanTo={:.1f};enemies={};inSight={};blips={};unseen={}",
            ScenarioTime, role, onTeam, enabled, scanned, contactsHeld, onTeam > 0 ? nextScanMin : -1.0f,
            onTeam > 0 ? nextScanMax : -1.0f, enemies, inSight, blips, unseen));
    }

    /// <summary>
    /// Port diagnostic (co-op, every machine): every thirty seconds of the mission, how many map vertices the players'
    /// side has seen on this machine and a checksum of them, beside the MCMP_FOG;event=stamp lines the terrain writes
    /// for each sight circle that uncovered ground (<c>MCTerrain::MarkSeen</c>). User report of 2026-11-30: "the guest
    /// could see ~1 tile further than the host". Each machine keeps its own fog and no log line said what it held.
    /// </summary>
    void LogCooperativeFog()
    {
        const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        const std::shared_ptr<MCTerrain> terrain = Terrain();

        if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || !multiplayer->InMission ||
            Scenario() == nullptr || HomeTeam() == nullptr || terrain == nullptr || terrain->ISVisibleBits == nullptr ||
            terrain->ClanVisibleBits == nullptr)
        {
            return;
        }

        constexpr float everySeconds = 30.0f;
        static float lastLogged = -1.0e9f;
        static uint32_t lastMission = 0;

        if (CooperativeDiagnosticMissionChanged(lastMission) || ScenarioTime < lastLogged)
        {
            lastLogged = -1.0e9f;
        }

        if (ScenarioTime - lastLogged < everySeconds)
        {
            return;
        }

        lastLogged = ScenarioTime;
        const MCByteFlag& bits = terrain->HomeVisibleBits();
        LogCooperativeCampaignDiagnostic(
            std::format("MCMP_FOG;event=state;t={:.0f};role={};grid={}x{};seen={};checksum={:08x}", ScenarioTime,
                        multiplayer->IsHost ? "host" : "guest", bits.Columns(), bits.Rows(), bits.CountSet(),
                        bits.Checksum()));
    }

    /// <summary>
    /// Port diagnostic (co-op guest): every thirty seconds of the mission, where each ground vehicle and mech is and
    /// which way its body and turret (a mech's: its torso twist) face on this machine, beside the host's angles, to set
    /// against the host's MCMP_TRACK lines. A vehicle copy turns to the host's facing (protocol 20); a mech copy does not
    /// yet, and these lines show whether its facing differs (code review).
    /// </summary>
    void LogCooperativeGuestVehicleFacing()
    {
        const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();

        if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || multiplayer->IsHost ||
            !multiplayer->InMission || Scenario() == nullptr)
        {
            return;
        }

        constexpr float everySeconds = 30.0f;
        static float lastLogged = -1.0e9f;
        static uint32_t lastMission = 0;

        if (CooperativeDiagnosticMissionChanged(lastMission) || ScenarioTime < lastLogged)
        {
            lastLogged = -1.0e9f;
        }

        if (ScenarioTime - lastLogged < everySeconds)
        {
            return;
        }

        lastLogged = ScenarioTime;

        for (int32_t index = 0; index < multiplayer->NumMovers && index < MCMultiPlayer::MaxMovers; ++index)
        {
            const std::shared_ptr<MCMover> mover = multiplayer->RosterMover(index);

            if (mover == nullptr ||
                (mover->ObjectClass != MCObjectClass::GroundVehicle && mover->ObjectClass != MCObjectClass::BattleMech) ||
                static_cast<bool>(mover->IsDisabled()) || static_cast<bool>(mover->IsDestroyed()))
            {
                continue;
            }

            const MCVector3D position = mover->GetPosition();
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP_TRACKG;t={:.0f};part={};name={};commander={};at=({:.0f},{:.0f});facing={:.0f};turret={:.0f};"
                "hostFacing={};hostTurret={}",
                ScenarioTime, mover->PartId, mover->DebugStatus, static_cast<int32_t>(mover->CommanderId), position.X,
                position.Y, MCActorFacing(*mover), CooperativeTrackTurret(*mover),
                mover->HasHostFacing ? std::format("{:.0f}", mover->HostBodyAngle) : std::string("none"),
                mover->HasHostFacing ? std::format("{:.0f}", mover->HostTurretAngle) : std::string("none")));
        }
    }
}

auto PlayScenario() -> void
{
    // Port: a running scenario draws on the whole window, whatever its size now.
    if (Mission() != nullptr && Mission()->State == MCMissionState::Scenario)
    {
        MCFollowWindowSize();
    }

    GlobalPane = ScreenPort()->SharedFrame();
    bool ranScenario = false;

    if (Scenario() != nullptr && ScenarioResult == 0)
    {
        ranScenario = true;
        const auto mission = Mission();
        const auto multiplayer = MultiPlayer();
        const bool traceFirstCooperativeRun = multiplayer != nullptr && multiplayer->CooperativeCampaign &&
                                              mission != nullptr && mission->MarkFirstCooperativeScenarioRunTraced();
        if (traceFirstCooperativeRun)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: first tactical update begin scenario={} parts={} startup={} countdown={} state={}",
                mission->CurrentScenario >= 0 &&
                        static_cast<size_t>(mission->CurrentScenario) < mission->Scenarios.size()
                    ? mission->Scenarios[static_cast<size_t>(mission->CurrentScenario)]
                    : std::string("unknown"),
                Scenario()->NumParts(), Scenario()->StartingUp, Scenario()->StartUpCountdown,
                std::to_underlying(mission->State)));
        }
        ScenarioResult = static_cast<uint32_t>(Scenario()->Run());
        // The scenario can be gone when Run returns: a guest that loses its host ends it from the session's callback.
        if (traceFirstCooperativeRun && Scenario() != nullptr)
        {
            LogCooperativeCampaignDiagnostic(std::format("MCMP: first tactical update complete result={} startup={} "
                                                          "countdown={}",
                                                          ScenarioResult, Scenario()->StartingUp,
                                                          Scenario()->StartUpCountdown));
        }
    }

    LogCooperativeStartupHeartbeat(ranScenario);
    LogCooperativeMoverTrack();
    LogCooperativeGuestVehicleFacing();
    LogCooperativeSensors();
    LogCooperativeFog();

    if (SoundSystem() != nullptr && UseSound != 0)
    {
        SoundSystem()->Update();
    }
}

auto RunMission() -> void
{
    Mission()->Run();

    if (Scenario() == nullptr)
    {
        FrameLength =
            static_cast<float>(static_cast<uint32_t>(PerfStopTime - PrevStart)) / static_cast<float>(CountsPerSecond);
    }
}

MCMission::MCMission()
{
    if (HasGuiSystem())
    {
        _MissionCallback = AddCallback(RunMission);
    }
}

MCMission::~MCMission()
{
    Shutdown();
}

auto MCMission::MarkFirstCooperativeScenarioRunTraced() -> bool
{
    if (_FirstCooperativeScenarioRunTraced)
    {
        return false;
    }

    _FirstCooperativeScenarioRunTraced = true;
    return true;
}

auto MCMission::ReadLists(MCFitIniFile& file, bool campaign, bool readInDemo) -> int32_t
{
    int32_t result = file.SeekBlock("Movies");

    if (result != 0)
    {
        return result;
    }

    uint32_t numMovies = 0;
    result = ReadLegacy(file, "NumMovies", numMovies);

    if (result != 0)
    {
        return result;
    }

    if (readInDemo)
    {
        bool inDemo = false;
        InDemo = ReadLegacy(file, "InDemo", inDemo) == 0 && inDemo ? 1 : 0;
    }

    // A campaign may have no movies; a game segment must have some.
    if (campaign && numMovies == 0)
    {
        Movies.clear();
    }
    else if (result = ReadNameList(file, "Movie", numMovies, Movies); result != 0)
    {
        return result;
    }

    if (ReadLegacy(file, "WaitTime", WaitTime) != 0)
    {
        WaitTime = 120.0f;
    }

    result = file.SeekBlock("Scenarios");

    if (result != 0)
    {
        return result;
    }

    uint32_t numScenarios = 0;
    result = ReadLegacy(file, "NumScenarios", numScenarios);

    if (result != 0)
    {
        return result;
    }

    if (campaign)
    {
        result = ReadLegacy(file, "LastScenario", LastScenario);

        if (result != 0)
        {
            return result;
        }
    }

    return ReadNameList(file, "Scenario", numScenarios, Scenarios);
}

auto MCMission::Load(std::string_view missionName) -> int32_t
{
    if (GlobalGameSegment != 0)
    {
        // A game segment build: the mission FIT is the segment file itself.
        CheatsOn = true;
        _MissionFile = std::make_unique<MCFitIniFile>();
        int32_t result = _MissionFile->Open(GamePath(MissionPath, missionName, ".fit"));

        if (result == 0)
        {
            result = ReadLists(*_MissionFile, false, false);
        }

        return result != 0 ? result : SetupNextSegment(GlobalGameSegment);
    }

    // The campaign: the control file names the campaign file, whose FIT holds the movies and scenarios.
    MCPort::GetSystemTime(_LogisticsStart);
    std::string campaignFile;

    {
        MCFitIniFile controlFile;
        int32_t result = controlFile.Open(GamePath(MissionPath, missionName, ".fit"));

        if (result == 0)
        {
            result = controlFile.SeekBlock("Control");
        }

        uint32_t numCampaigns = 0;

        if (result == 0)
        {
            result = ReadLegacy(controlFile, "NumCampaigns", numCampaigns);
        }

        // Port fix: MCX.EXE leaves the name uninitialised (and splits stack garbage) when there are 2+ campaigns.
        if (result == 0 && numCampaigns < 2)
        {
            result = controlFile.SeekBlock("Campaign0");

            if (result == 0)
            {
                result = ReadLegacy(controlFile, "CampaignFile", campaignFile);
            }
        }

        if (result != 0)
        {
            return result;
        }
    }

    _MissionFile = std::make_unique<MCFitIniFile>();
    const std::string campaignName = MCFileSystem::ToUtf8(MCFileSystem::FromUtf8(campaignFile).stem());

    if (const int32_t result = _MissionFile->Open(GamePath(MissionPath, campaignName, ".fit")); result != 0)
    {
        return result;
    }

    if (FileExists("ixtlriimceourl"))
    {
        CheatsOn = true;
    }

    if (const int32_t result = ReadLists(*_MissionFile, true, true); result != 0)
    {
        return result;
    }

    // The component list, which logistics needs before any scenario has loaded it.
    if (MasterComponentList.empty())
    {
        // MCX.EXE allocates this FIT (Fatal " Game System File " when out of memory) and never frees it.
        MCFitIniFile gameSystemFile;
        uint32_t readResult = static_cast<uint32_t>(gameSystemFile.Open(GamePath(MissionPath, "gamesys", ".fit")));
        Assert(readResult == 0, readResult, " Could not open GameSys.Fit file ");
        readResult = static_cast<uint32_t>(gameSystemFile.SeekBlock("General"));
        Assert(readResult == 0, readResult, " Could not find General Block in GameSys ");
        float maxVisualRange = 0.0f;
        float maxWeaponRange = 0.0f;
        float baseSensorRange = 0.0f;
        readResult = static_cast<uint32_t>(ReadLegacy(gameSystemFile, "MaxVisualRange", maxVisualRange));
        Assert(readResult == 0, readResult, " Could not find MaxVisualRange in GameSys ");
        readResult = static_cast<uint32_t>(ReadLegacy(gameSystemFile, "MaxWeaponRange", maxWeaponRange));
        Assert(readResult == 0, readResult, " Could not find MaxWeaponRange in GameSys ");
        readResult = static_cast<uint32_t>(ReadLegacy(gameSystemFile, "BaseSensorRange", baseSensorRange));
        Assert(readResult == 0, readResult, " Could not find BaseSensorRange in GameSys ");
        gameSystemFile.Close();

        std::string componentName = GamePath(ObjectPath, "compbas", ".csv");
        const int32_t loadResult =
            InitMasterComponentListExcel(componentName.data(), 0xff, maxVisualRange / maxWeaponRange, baseSensorRange);
        Assert(loadResult == 0, static_cast<uint32_t>(loadResult), " Could not load compBas.csv ");
    }

    // Logistics.
    Logistics = std::make_shared<MCLogistics>();
    Logistics->Start();

    if (LaunchedFromLobby == 0)
    {
        // The result is dropped, as in the original.
        SetupNextSegment(GlobalGameSegment);
    }
    else
    {
        State = MCMissionState::Logistics;
        Assert(MultiPlayer() != nullptr, 0);

        if (MultiPlayer()->SetupLobbyGame() != 0)
        {
            std::string text = LoadGameString(0x370, 0xfe);
            MCReusableDialog& dialog = *GlobalLog()->MessageDialog;
            dialog.SetText(text.data());
            dialog.SetTwoButton(false);
            dialog.OkButton->Callback().SetExec(CancelToMPlayer);
            dialog.OkButton->SetUpPicture(const_cast<char*>("bh_okay.tga"));
            dialog.OkButton->SetDownPicture(const_cast<char*>("bg_okay.tga"));
            dialog.OkButton->Disabled = false;
            dialog.OkButton->Draw();
            dialog.Activate();
            GlobalLog()->SetCurrentScreen(GlobalLog()->MainScreen);
            GlobalLog()->LogisticsState = 1;
            GlobalLog()->ShowLogScreen(false, false);
        }
    }

    return 0;
}

auto MCMission::ReloadCampaign(std::string_view missionName) -> int32_t
{
    MCFitIniFile file;
    const int32_t result = file.Open(GamePath(MissionPath, missionName, ".fit"));
    return result != 0 ? result : ReadLists(file, true, false);
}

auto MCMission::SetupNextSegment(int32_t segment) -> int32_t
{
    int32_t result = _MissionFile->SeekBlock(std::format("GameSegment{}", segment));

    if (result == 0)
    {
        result = ReadState(*_MissionFile, "GameState", State);
    }

    if (result == 0)
    {
        result = ReadLegacy(*_MissionFile, "SmackerMovieId", reinterpret_cast<uint32_t&>(CurrentMovie));
    }

    if (result == 0)
    {
        result = ReadLegacy(*_MissionFile, "ScenarioId", reinterpret_cast<uint32_t&>(CurrentScenario));
    }

    if (result == 0)
    {
        result = ReadState(*_MissionFile, "NextGameState", NextState);
    }

    if (result != 0)
    {
        return result;
    }

    if (GlobalGameSegment == 0)
    {
        Logistics->GetCurrentMission();
        return 0;
    }

    State = MCMissionState::StartScenario;
    return 0;
}

auto MCMission::Shutdown() -> void
{
    Movies.clear();
    Scenarios.clear();
    _RequestedScenario.reset();
    _MissionFile.reset();
    RemoveCallback(ScenarioCallback);
    RemoveCallback(_InterfaceUpdateCallback);

    if (Scenario() != nullptr)
    {
        SaveWindowStatus();
        Scenario()->Unload();
        MCGameContext::Current().SetScenario(nullptr);
    }

    RemoveCallback(_MissionCallback);

    if (GlobalLog() != nullptr)
    {
        if (Logistics != nullptr)
        {
            Logistics.reset();
        }

        SetGlobalLog({});
    }

    State = MCMissionState::Start;
}

auto MCMission::Run() -> int32_t
{
    KeepScreenBlack = false;
    // The states that end up back in logistics share the tails of the binary's switch; these flags stand in for its
    // two jump targets (reset the display first, or not).
    bool resetDisplay = false;
    bool toLogistics = false;

    switch (State)
    {
        case MCMissionState::Start:
        {
            if (CurrentMovie == -1)
            {
                break;
            }

            if (NextState == MCMissionState::PlayMovie)
            {
                State = MCMissionState::PlayMovie;
                break;
            }

            if (GFullScreen != 0)
            {
                GuiSystem().ResetDisplay(GuiSystem().Width(), GuiSystem().Height(), 8);
                GuiSystem().PaletteCycle = 1;
                GuiSystem().ActivatePalette(GamePalette().RgbData, 0, 0x100);
            }

            toLogistics = true;
            break;
        }
        case MCMissionState::Logistics:
        {
            if (Logistics != nullptr && Logistics->CurrentScreen()->IsShowing() == 0)
            {
                Logistics->ShowLogScreen(true, false);
            }

            EscapedSmackerMovie = 0;
            MovieOver = 0;
            GuiSystem().SetCursorVisible(true);

            if (SoundSystem() != nullptr)
            {
                if (Logistics == nullptr)
                {
                    break;
                }

                const bool onMainScreen = Logistics->CurrentScreen() == Logistics->MainScreen;

                if (onMainScreen && _PlayingLogisticsMusic != 1)
                {
                    SoundSystem()->PlayDigitalMusic(LogisticsTrack, true);
                    _PlayingLogisticsMusic = 1;
                }

                if (!onMainScreen && _PlayingLogisticsMusic != 2)
                {
                    SoundSystem()->PlayDigitalMusic(BriefingTrack, true);
                    _PlayingLogisticsMusic = 2;
                }
            }

            if (Logistics != nullptr && MultiPlayer() != nullptr)
            {
                MultiPlayer()->ProcessReceiveList();
            }
            break;
        }
        case MCMissionState::Results:
        {
            if (MultiPlayer() != nullptr && MultiPlayer()->SessionManager != nullptr)
            {
                MultiPlayer()->ProcessReceiveList();
            }

            if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign && MultiPlayer()->IsHost &&
                MultiPlayer()->AllCampaignResultsReady())
            {
                CooperativeCampaignAdvanceReceived = true;
            }

            if (CooperativeCampaignAdvanceReceived)
            {
                CooperativeCampaignAdvanceReceived = false;
                CloseResultsScreen();
            }
            break;
        }
        case MCMissionState::Scenario:
        {
            if ((ScenarioResult != 0 || EndScenarioRequested != 0) && !Scenario()->StartingUp)
            {
                Scenario()->SetupBonus();
                ResultsScreen->Activate();
                State = MCMissionState::Results;
                _PlayingLogisticsMusic = 0;
            }
            break;
        }
        case MCMissionState::MoviePlaying:
        {
            if (GuiSystem().SmackerWindow != nullptr)
            {
                break;
            }

            if (NextState == MCMissionState::PlayMovie)
            {
                if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
                {
                    LogCooperativeCampaignDiagnostic(
                        std::format("MCMission: co-op movie {} finished on {}", CurrentMovie,
                                    MultiPlayer()->IsHost ? "host" : "guest"));
                }
                State = MCMissionState::PlayMovie;
                CurrentMovie++;

                if (CurrentMovie == 2)
                {
                    NextState = MCMissionState::Logistics;
                }
                else if (CurrentMovie == 5)
                {
                    NextState = MCMissionState::Quit;
                    State = MCMissionState::Quit;
                }
                else
                {
                    NextState = MCMissionState::PlayMovie;
                }
                break;
            }

            if (GameOver)
            {
                State = MCMissionState::Quit;
                break;
            }

            resetDisplay = true;
            break;
        }
        case MCMissionState::PlayMovie:
        {
            const int32_t movie = CurrentMovie;

            if (movie == -1)
            {
                break;
            }

            if (EscapedSmackerMovie == 0)
            {
                if (SoundSystem() != nullptr)
                {
                    SoundSystem()->StopDigitalMusic();
                }

                std::string movieName = GamePath(CDmoviePath, Movies[static_cast<size_t>(movie)], ".smk");
                // MCX.EXE: when movie 1 (the opening) isn't installed, it scans drives C: to Z: for a CD-ROM holding
                // \data\movies\opening.smk. The port reads movies from the install only.
                const int32_t movieResult = GuiSystem().StartSmackerMovie(movieName);
                if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
                {
                    LogCooperativeCampaignDiagnostic(
                        std::format("MCMission: co-op movie {} ({}) started on {} result={:08x} gameOver={}", movie,
                                    movieName, MultiPlayer()->IsHost ? "host" : "guest",
                                    static_cast<uint32_t>(movieResult), GameOver));
                }
                State = MCMissionState::MoviePlaying;
                _PlayingLogisticsMusic = 0;
                break;
            }

            EscapedSmackerMovie = 0;

            if (GameOver)
            {
                if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
                {
                    LogCooperativeCampaignDiagnostic("MCMission: co-op campaign over, leaving the game after the movie");
                }
                State = MCMissionState::Quit;
                break;
            }

            ResetFullScreenDisplay();
            _PlayingLogisticsMusic = 0;
            toLogistics = true;
            break;
        }
        case MCMissionState::StartScenario:
        {
            if (CurrentScenario != -1)
            {
                if (SoundSystem() != nullptr)
                {
                    SoundSystem()->StopDigitalMusic();
                }

                const std::string scenarioName = (MultiPlayer() == nullptr || GlobalLog() == nullptr)
                                                     ? Scenarios[static_cast<size_t>(CurrentScenario)]
                                                     : std::string(GlobalLog()->MpMissionName);
                StartScenario(scenarioName);
                GuiSystem().SetCursorVisible(true);
            }
            break;
        }
        case MCMissionState::SegmentMoviePlaying:
        {
            // (The original waited here for a second movie window, which nothing in MCX.EXE ever opened.)
            if (NextState == MCMissionState::PlayMovie)
            {
                if (CurrentMovie++ != 0)
                {
                    State = MCMissionState::PlayMovie;
                    NextState = MCMissionState::Logistics;
                    break;
                }

                State = MCMissionState::SegmentMovie;
                NextState = MCMissionState::PlayMovie;
                break;
            }

            if (InDemo != 0 && CurrentMovie == 2)
            {
                ResetFullScreenDisplay();
                State = MCMissionState::FeatureScreen;
                break;
            }

            if (GameOver && CurrentMovie == 3)
            {
                State = MCMissionState::Quit;
                break;
            }

            resetDisplay = true;
            break;
        }
        case MCMissionState::Quit:
            MCInput::PostMessage(WM_CLOSE, 0, 0);
            break;
        case MCMissionState::FeatureScreen:
        {
            if (!RunFeatureScreen())
            {
                return 0;
            }
            break;
        }

        default:
            break;
    }

    if (_RequestedScenario.has_value())
    {
        const std::string scenarioName = std::move(*_RequestedScenario);
        _RequestedScenario.reset();
        StartScenario(scenarioName);
    }

    if (resetDisplay)
    {
        ResetFullScreenDisplay();
        toLogistics = true;
    }

    if (toLogistics)
    {
        State = MCMissionState::Logistics;

        if (GlobalGameSegment == 0)
        {
            Logistics->GetCurrentMission();
        }
    }

    if (SoundSystem() != nullptr && (Scenario() == nullptr || EventsToMissionResultsScreen != 0))
    {
        SoundSystem()->Update();
    }

    return 0;
}

auto MCMission::RunFeatureScreen() -> bool
{
    if (FeatureScreen != nullptr && !_FeatureMusicPlaying)
    {
        SoundSystem()->PlayDigitalMusic(8, false);
        _FeatureMusicPlaying = true;
    }

    if (FeatureScreen == nullptr)
    {
        // The demo's feature screen: features.tga with the palette from its own colour map.
        MCFile pictureFile;
        std::string fileName = std::format("{}{}", std::string_view(ArtPath), "features.tga");

        if (pictureFile.Open(fileName) != 0)
        {
            fileName = "features.tga";

            if (pictureFile.Open(fileName) != 0)
            {
                GeneralMsg(std::format("Error reading '{}'", fileName));
            }
        }

        const uint32_t size = pictureFile.FileSize();

        if (size == 0)
        {
            GeneralMsg(std::format("Error reading '{}'", fileName));
            return false;
        }

        std::vector<uint8_t> picture(size);
        pictureFile.Read(picture);
        pictureFile.Close();
        // The TGA's colour map starts at +0x12, as 256 BGR triples of 8-bit components.
        std::array<uint8_t, 0x300> palette = {};

        for (int32_t i = 0; i < 0x100; i++)
        {
            palette[i * 3 + 0] = picture[0x12 + i * 3 + 2] >> 2;
            palette[i * 3 + 1] = picture[0x12 + i * 3 + 1] >> 2;
            palette[i * 3 + 2] = picture[0x12 + i * 3 + 0] >> 2;
        }

        GuiSystem().SetCursorVisible(false);
        FeatureScreen = MCMakeGui<MCGuiObject>();
        FeatureScreen->Init(0, 0, 640, 480, {});
        // The picture is copied onto the screen's own (MCX.EXE never freed it).
        MCGuiOwned<MCGuiPort> picturePort = MCMakeGui<MCGuiPort>();
        picturePort->Init(const_cast<char*>("features.tga"));
        picturePort->CopyTo(FeatureScreen->Port().Frame(), 0, 0, false);
        ScreenWindow()->AddChild(FeatureScreen);
        FeatureScreen->ShowGuiWindow(true);
        GuiSystem().ActivatePalette(palette, 0, 0x100);
    }

    if (FeatureScreenDone != 0)
    {
        FeatureScreen.reset();
        State = MCMissionState::Quit;
    }

    return true;
}

auto MCMission::StartScenario(std::string_view name) -> void
{
    // A copy: the name may live in the logistics phase this frees.
    std::string scenarioName(name);
    _FirstCooperativeScenarioRunTraced = false;

    SoundSystem()->PlayBettySample(0x13);
    EndScenarioRequested = 0;
    ResultsScreen = MCMakeGui<MCMissionResultsScreen>();
    ResultsScreen->Init();

    if (GlobalGameSegment == 0)
    {
        GlobalLog()->PrepareScenario(scenarioName, "bridge");
    }

    if (Logistics != nullptr)
    {
        // Destroyed before the pointers to it are cleared, as in the original.
        Logistics.reset();
        SetGlobalLog({});
    }

    // How long logistics took: the time of day of (end - start) as a FILETIME, so whole days are dropped.
    SYSTEMTIME logisticsEnd{};
    MCPort::GetSystemTime(logisticsEnd);
    const uint64_t startTicks = MCPort::SystemTimeToFileTime(_LogisticsStart);
    const uint64_t endTicks = MCPort::SystemTimeToFileTime(logisticsEnd);
    SYSTEMTIME elapsed{};
    MCPort::FileTimeToSystemTime(endTicks - startTicks, elapsed);
    TotalLogisticsTime = static_cast<float>(elapsed.wMinute) * 60.0f + static_cast<float>(elapsed.wHour) * 3600.0f +
                         static_cast<float>(elapsed.wSecond) + static_cast<float>(elapsed.wMilliseconds / 1000);

    GamePalette().Activate();
    InitAlphaLookup(GamePalette().Colors());
    GuiSystem().PaletteCycle = 1;
    GuiSystem().SetCursorVisible(false);

    MCGameContext::Current().SetScenario(std::make_unique<MCScenario>());

    if (GlobalGameSegment == 0)
    {
        scenarioName = "bridge";
    }

    // Port: the scenario's windows are made at the window's size.
    MCFollowWindowSize();

    if (const int32_t result = Scenario()->Load(scenarioName); result != 0)
    {
        Fatal(result, " Couldnt init scenario ");
    }

    if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMP: scenario load completed name={} localMovers={} networkMovers={} parts={}", scenarioName,
            MultiPlayer()->NumLocalMovers, MultiPlayer()->NumMovers, Scenario()->NumParts()));

        for (uint32_t partNumber = 1; partNumber <= Scenario()->NumParts(); ++partNumber)
        {
            const MCPart& scenarioPart = Scenario()->Parts[partNumber];
            const std::shared_ptr<MCBaseObject> baseObject = scenarioPart.Object.lock();
            const std::shared_ptr<MCMover> mover = std::dynamic_pointer_cast<MCMover>(baseObject);
            if (mover == nullptr)
            {
                continue;
            }

            const std::shared_ptr<MCMechWarrior> pilot = mover->GetPilot();
            std::string chassis = "n/a";
            std::string variant = "n/a";
            if (const auto mech = std::dynamic_pointer_cast<MCBattleMech>(mover); mech != nullptr)
            {
                if (const auto mechType = std::dynamic_pointer_cast<MCBattleMechType>(mech->ObjType); mechType != nullptr)
                {
                    chassis = std::format("{}({})", mechType->Chassis, mechType->MechId);
                    variant = mechType->Name;
                }
            }

            const bool companyPart = scenarioPart.PlayerPart && scenarioPart.Active != 0 && scenarioPart.Exists != 0;
            uint32_t companyMechID = 0;
            if (companyPart && scenarioPart.ControlDataType == 1 && !scenarioPart.ProfileName.empty())
            {
                MCFitIniFile profile;
                if (profile.Open(GamePath(SaveTempPath, scenarioPart.ProfileName, ".fit")) == 0 &&
                    profile.SeekBlock("General") == 0)
                {
                    companyMechID = profile.Read<uint32_t>("CoopMechID").value_or(0);
                    profile.Close();
                }
            }
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP: tactical initial roster scenarioPart={} profile={} source={} stableId={} "
                "forceIndex=not-carried-to-tactical tacticalRosterId={} chassis={} variant={} "
                "ownerSlot={} commander={} pilot={} pilotProfile={} playerPart={} exists={} active={}",
                partNumber, scenarioPart.ProfileName, companyPart ? "campaign-generated" : "authored-mission",
                companyMechID == 0 ? std::string("none") : std::format("{}", companyMechID),
                mover->PartId, chassis, variant,
                companyPart ? std::format("{}", scenarioPart.CommanderId) : std::string("none"),
                mover->GetCommanderId(), pilot != nullptr ? pilot->Callsign : std::string("<none>"),
                scenarioPart.Pilot, scenarioPart.PlayerPart, scenarioPart.Exists, scenarioPart.Active));
        }
    }

    if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic("MCMP: tactical interface start begin");
    }
    TacticalInterface()->StartScenario();
    if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic("MCMP: tactical interface start complete");
    }
    LoadWindowStatus();
    if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic("MCMP: tactical window status loaded");
    }
    ScenarioResult = 0;
    if (MultiPlayer() != nullptr)
    {
        // A guest takes its result from the host's (see MCScenario::Run). The session outlives a co-op mission, so the
        // previous mission's result (5 for a win) would end the next mission before its first tick on every guest.
        MultiPlayer()->ScenarioResult = 0;
    }
    State = MCMissionState::Scenario;
    WaitTimer = WaitTime;
    ARedrawScreen();
    if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic("MCMP: tactical first redraw requested");
    }
    ScenarioCallback = AddCallback(PlayScenario);

    if (_InterfaceUpdateCallback == nullptr)
    {
        _InterfaceUpdateCallback = std::make_shared<MCGuiCallback>();
    }

    _InterfaceUpdateCallback->SetExec(UpdateMouseStateCallback);
    GuiSystem().AddCallback(_InterfaceUpdateCallback);
    if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic("MCMP: mission scenario startup complete");
    }
}

auto MCMission::RequestScenario(std::string_view scenarioName) -> void
{
    _RequestedScenario = std::string(scenarioName);
}

auto MCMission::StopScenarioCallbacks() -> void
{
    RemoveCallback(_InterfaceUpdateCallback);
    TacticalInterface()->HideTags();
    RemoveCallback(ScenarioCallback);
}

auto MCMission::CloseResultsScreen() -> void
{
    if (ResultsScreen != nullptr)
    {
        // Destroyed while still the mission's, as in the original (it ends the scenario).
        ResultsScreen->Destroy();
        ResultsScreen.reset();
    }
}

auto MCMission::StartLogistics() -> MCLogistics&
{
    MCPort::GetSystemTime(_LogisticsStart);
    Logistics = std::make_shared<MCLogistics>();
    Logistics->Start();
    return *Logistics;
}

auto MCMission::EndScenario() -> void
{
    TotalScenarioTime = ScenarioTime;
    DisplayAllContacts = false;

    if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
    {
        const std::shared_ptr<MCScenario> scenario = Scenario();
        LogCooperativeCampaignDiagnostic(std::format("MCMission: co-op scenario ended with result {} on {} ({})",
                                                      ScenarioResult, MultiPlayer()->IsServer ? "host" : "guest",
                                                      scenario != nullptr ? scenario->ScenarioScript : "no scenario"));
    }

    if (GlobalGameSegment == 0 && (MultiPlayer() == nullptr || MultiPlayer()->CooperativeCampaign))
    {
        std::string bridgeName = Scenario()->ScenarioScript;

        if (const int32_t result = MCMissionLogisticsBridge::MissionResultsStartingFitWriter(bridgeName.data());
            result != 0)
        {
            Fatal(result, " Unable to write Mission to Logistics Bridge File ");
        }

        if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
        {
            LogCooperativeCampaignDiagnostic("MCMission: results bridge file completed");
        }
    }

    EndScenarioRequested = 0;
    RemoveCallback(ScenarioCallback);
    TacticalInterface()->EndScenario();
    if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
    {
        LogCooperativeCampaignDiagnostic("MCMission: tactical interface ended");
    }
    SomethingOnFire = 0;

    if (SoundSystem() != nullptr)
    {
        SoundSystem()->PurgeSoundSystem();
    }

    // (MCX.EXE worked out the resource points here and threw them away: the results screen already counted them.)
    if (Scenario() != nullptr)
    {
        Scenario()->Unload();
        MCGameContext::Current().SetScenario(nullptr);
        if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
        {
            LogCooperativeCampaignDiagnostic("MCMission: scenario unloaded");
        }
    }

    if (ScenarioResult > 3)
    {
        if (Solo != 0)
        {
            // A won solo (quick-start) mission: back to the main screen.
            MCLogistics& logistics = StartLogistics();
            LastLogisticsMissionState = CurrentScenario;
            State = MCMissionState::Logistics;
            logistics.CurrentScreen()->ShowGuiWindow(false);
            logistics.SetCurrentScreen(logistics.MainScreen);
            logistics.LogisticsState = 1;
            logistics.ShowLogScreen(true, true);
            Solo = false;
            return;
        }

        if (static_cast<uint32_t>(CurrentScenario) == LastScenario)
        {
            GameOver = true;

            // Port fix: the co-op block below is skipped once GameOver is set, so the host never told the guests the
            // campaign was won and they waited on the results screen while the host watched the victory movie. The
            // guests close their results screen on the advance and reach the same movie.
            if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign && MultiPlayer()->IsHost &&
                MultiPlayer()->SendCampaignAdvance() != 0)
            {
                LogCooperativeCampaignDiagnostic("MCMission: failed to send final campaign completion to peers");
            }
        }
    }

    if (ScenarioResult < 3 && Solo != 0)
    {
        // A lost solo mission: restart the campaign at its first briefing.
        MCLogistics& logistics = StartLogistics();
        LastLogisticsMissionState = 0;
        State = MCMissionState::Logistics;
        Solo = true;
        logistics.CurrentMission = 0;
        CurrentScenario = 0;
        CurrentMovie = 1;
        char startName[] = "start1";
        char extension[] = ".pkk";
        logistics.LoadCampaign(startName, extension, true, false);
        logistics.SetUpBriefingScreen(false);
        logistics.ShowLogScreen(true, false);
        return;
    }

    // Port fix: a guest whose host quit mid-mission has already left the session (HandleLocalPlayerRemoved), so there is
    // no local player to set the briefing up for; the co-op return to logistics below dereferenced it and crashed the
    // guest. Such a guest takes the ordinary multiplayer way back to the main screen instead.
    const bool sessionAlive = MultiPlayer() != nullptr && MultiPlayer()->SessionManager != nullptr &&
                              MultiPlayer()->SessionManager->MyPlayer() != nullptr;

    if (GlobalGameSegment == 0 && !GameOver && MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign &&
        sessionAlive)
    {
        int32_t missionId = CurrentScenario;

        if (ScenarioResult >= 4)
        {
            missionId++;
        }

        if (missionId >= 0 && static_cast<size_t>(missionId) < Scenarios.size())
        {
            const std::string nextScenario = Scenarios[static_cast<size_t>(missionId)];
            if (ScenarioResult < 4 && MultiPlayer()->IsHost)
            {
                if (const int32_t restoreResult = MultiPlayer()->RestoreCooperativeCampaignMissionStartSave();
                    restoreResult != 0)
                {
                    Fatal(static_cast<uint32_t>(restoreResult),
                          " Unable to restore the pre-mission co-op campaign save after defeat ");
                }
            }

            GameConfiguration.CampaignScenario = nextScenario;
            MultiPlayer()->InMission = false;
            MultiPlayer()->InLogistics = true;
            MultiPlayer()->PrepareScenarioReceived = false;
            MultiPlayer()->PlayerCheckedIn.fill(0);

            MCLogistics& logistics = StartLogistics();
            std::vector<uint32_t> playerIds;

            for (const auto& player : MultiPlayer()->SessionManager->GetPlayers(nullptr))
            {
                playerIds.push_back(player->Id);
            }

            std::ranges::sort(playerIds);
            logistics.SetUpPlayerLights(playerIds);
            logistics.InitializeMultiplayer();
            LastLogisticsMissionState = 0;
            State = MCMissionState::Logistics;

            const int32_t loadResult =
                logistics.LoadCampaign(GameConfiguration.Mission, ".sav", false, false, nextScenario);
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMission: postmission load player={} save={} nextScenario={} result={}",
                MultiPlayer()->IsHost ? "host" : "guest", GameConfiguration.Mission, nextScenario, loadResult));
            if (loadResult != 0)
            {
                Fatal(static_cast<uint32_t>(loadResult), " Unable to load co-op campaign after mission results ");
            }

            logistics.SetUpBriefingScreen(false);
            if (MultiPlayer()->IsHost && MultiPlayer()->SendCampaignAdvance() != 0)
            {
                LogCooperativeCampaignDiagnostic("MCMission: failed to send host campaign advance to peers");
            }
            LogCooperativeCampaignDiagnostic(std::format("MCMission: co-op party returned to Logistics for {}",
                                                          nextScenario));
            return;
        }

        GameOver = true;
        if (MultiPlayer()->IsHost && MultiPlayer()->SendCampaignAdvance() != 0)
        {
            LogCooperativeCampaignDiagnostic("MCMission: failed to send final campaign completion to peers");
        }
    }

    if (GlobalGameSegment == 0 && !GameOver)
    {
        MCLogistics& logistics = StartLogistics();

        if (MultiPlayer() == nullptr)
        {
            // The campaign: a win moves on to the next mission, anything else replays this one.
            int32_t missionId = CurrentScenario;

            if (ScenarioResult < 4)
            {
                logistics.CurrentMission = missionId;
            }
            else
            {
                missionId++;
                logistics.CurrentMission = missionId;
                CurrentScenario = missionId;
            }

            CurrentMovie = missionId + 1;
            logistics.GetCurrentMission();
            const bool replay = ScenarioResult < 4;
            std::string startName =
                std::format("start{}", replay ? logistics.CurrentMission + 1 : logistics.CurrentMission);
            char extension[] = ".pkk";
            logistics.LoadCampaign(startName, extension, replay, false);
            logistics.SetUpBriefingScreen(false);
            logistics.ShowLogScreen(true, false);
            return;
        }

        LastLogisticsMissionState = 0;
        MultiPlayer()->ChatCallback = LogisticsChatCallback;
        State = MCMissionState::Logistics;
        logistics.CurrentScreen()->ShowGuiWindow(false);
        logistics.SetCurrentScreen(logistics.MainScreen);
        logistics.LogisticsState = 1;
        logistics.ShowLogScreen(true, true);

        if (MultiPlayer()->InMission != 0)
        {
            if (IsMPlayerGame != 0)
            {
                KillTheGame();
            }

            MCGameContext::Current().SetMultiPlayer(nullptr);
        }
    }
    else
    {
        State = MCMissionState::Quit;
        WaitTimer = WaitTime;
        CurrentScenario = -1;
    }
}

auto MCMission::SaveWindowStatus() -> void
{
    MCFitIniFile windowFile;
    // windows.tmp in the original: under the process ID, as copies of the game on one machine share the user folder
    // and leave a multiplayer mission together.
    const std::string tempName = std::format("windows.{}.tmp", MCPort::ProcessId());

    if (windowFile.Open(tempName, MCFileMode::Create) != 0)
    {
        return;
    }

    windowFile.WriteBlock("Info");

    if (MainHolder()->GetPane(0) != nullptr && MainHolder()->GetPane(0)->GetCamera() != nullptr)
    {
        // The original's zoomed-out mode (camera scale 1); the port's zoom isn't saved.
        windowFile.WriteIdBoolean("MainZoomed", false);
    }

    windowFile.WriteIdBoolean("TacHidden", TacticalMap()->IsHidden());
    windowFile.WriteIdBoolean("ShowPalette", TacticalMap()->PaletteFrame->IsShowing());
    windowFile.Close();
    MCFileSystem::RemoveFile("windows.fit");
    MCFileSystem::RenameFile(tempName, "windows.fit");
}

auto MCMission::LoadWindowStatus() -> void
{
    MCFitIniFile windowFile;
    MainHolder()->SetTiled(false);
    TacticalMap()->ShowGuiWindow(true);
    MainHolder()->ZoomActivePane();
    TacticalMap()->HideMe(false);

    if (windowFile.Open("windows.fit") != 0)
    {
        return;
    }

    if (windowFile.SeekBlock("Info") == 0)
    {
        TacticalMap()->PaletteFrame->ShowGuiWindow(windowFile.Read<bool>("ShowPalette").value_or(true));
    }

    windowFile.Close();
}
