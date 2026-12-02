#include "stdafx.h"
#include "main/MCMissionGlobals.h"
#include "mission/MCMissionResultsScreen.h"
#include "lib/MCFatal.h"
#include "logistics/MCInventoryBlock.h"
#include "logistics/MCMechInventoryBlock.h"
#include "logistics/MCPilotInventoryBlock.h"
#include "logistics/MCVehicleInventoryBlock.h"
#include "logistics/MCCompInventoryBlock.h"
#include "logistics/MCDragIcon.h"
#include "logistics/MCLogRows.h"
#include "main/MCLogistics.h"
#include "color/MCPalette.h"
#include "gui/MCGuiButton.h"
#include "gui/MCGuiFont.h"
#include "gui/MCGuiPort.h"
#include "gui/MCGuiScrollTextObject.h"
#include "gui/MCUpdateDisplay.h"
#include "iface/MCFriendlyMechIcon.h"
#include "iface/MCTacticalInterface.h"
#include "main/MCCoopDiagnostics.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCSessionManager.h"
#include "main/MCGameStrings.h"
#include "mission/MCMission.h"
#include "mission/MCScenario.h"
#include "network/MCMultiPlayer.h"
#include "object/MCForces.h"
#include "object/MCGroundVehicle.h"
#include "object/MCMechWarrior.h"
#include "object/MCMover.h"
#include "sound/MCSoundSystem.h"
#include "terrain/MCTacticalMap.h"
#include "vfx/MCVfxFunctions.h"

uint32_t ResultsStepTicks = 20;
int EventsToMissionResultsScreen = 0;

namespace
{
    bool IsCampaignSummary()
    {
        const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        return multiplayer == nullptr || multiplayer->CooperativeCampaign;
    }

    /// <summary>Warrior status of a dead pilot.</summary>
    constexpr int32_t PilotDead = 4;
    /// <summary>Warrior status of a pilot whose icon shows the dead image.</summary>
    constexpr int32_t PilotMissing = 3;
    /// <summary>The kinds of kill a warrior counts.</summary>
    constexpr int32_t KillKinds = 7;
    /// <summary>GUI event: a mouse button went down.</summary>
    constexpr int32_t MouseDownEvent = 1;
    /// <summary>GUI event: a mouse button went up.</summary>
    constexpr int32_t MouseUpEvent = 4;
    /// <summary>GUI event: a key.</summary>
    constexpr int32_t KeyEvent = 10;
    /// <summary>GUI event: a timer fired.</summary>
    constexpr int32_t TimerEvent = 0x13;
    /// <summary>The scroll buttons' first repeat timer.</summary>
    constexpr int16_t ScrollDelayTimer = 4;
    /// <summary>The scroll buttons' fast repeat timer.</summary>
    constexpr int16_t ScrollRepeatTimer = 5;
    /// <summary>The multiplayer screen's timeout.</summary>
    constexpr int16_t TimeoutTimer = 10;

    /// <summary>
    /// A picture of <paramref name="warrior"/>'s icon without its 2-pixel frame: the pilot's own portrait for a pilot
    /// whose icon shows the dead image. (The original redrew the icon's own picture with the portrait swapped in,
    /// moved its pane's edges in by 2 and copied it onto the window; the icon draws itself through a view now, so it
    /// is drawn into a picture, which the screen copies each frame.)
    /// </summary>
    /// <returns>The picture, or null when the pilot's mover is unavailable.</returns>
    MCGuiOwned<MCGuiPort> TakeIconPicture(MCMechWarrior& warrior)
    {
        const std::shared_ptr<MCGameObject> vehicle =
            std::static_pointer_cast<MCGameObject>(LockObject(warrior.Vehicle));

        if (vehicle == nullptr)
        {
            return nullptr;
        }

        std::shared_ptr<MCFriendlyMechIcon> icon = TacticalInterface()->GetMechIconFromID(vehicle->PartId);
        const bool temporaryIcon = icon == nullptr || LockObject(icon->Mover) != vehicle;
        if (temporaryIcon)
        {
            // Script-created campaign units (for example a rescued pilot) may not have been added to every guest's
            // tactical mech bar. Build a temporary icon from the shared mover so the campaign results card still has
            // its mech art and pilot portrait.
            icon = MCMakeGui<MCFriendlyMechIcon>();
            if (icon->Init(0, 0, 0x34, 0x2e, {}) != 0)
            {
                return nullptr;
            }

            icon->SetID(vehicle->PartId);
            if (icon->PartId != vehicle->PartId)
            {
                return nullptr;
            }

            icon->Active = true;
            icon->Lance = 0;
        }

        const bool wasActive = icon->Active;
        const int32_t oldLance = icon->Lance;
        icon->Active = true;
        if (icon->Lance < 0 || icon->Lance >= static_cast<int32_t>(LanceColors.size()))
        {
            icon->Lance = 0;
        }

        const int32_t status = warrior.Status;
        // A campaign-piloted vehicle's pilot who ejected or died keeps the parachute or the skull on the card (as on the
        // unit bar) instead of the portrait a mech's ejected pilot gets.
        const bool crewedVehicleCasualty =
            (status == PilotMissing || status == PilotDead) && vehicle->ObjectClass == MCObjectClass::GroundVehicle &&
            static_cast<MCGroundVehicle&>(*vehicle).HasCampaignPilot;

        if (status == PilotMissing && !crewedVehicleCasualty)
        {
            icon->PilotImage->Init(warrior.Picture.data());
        }

        MCGuiOwned<MCGuiPort> picture = MCMakeGui<MCGuiPort>();
        picture->Init(icon->Port().Width(), icon->Port().Height());
        icon->UpdateModel();

        if (crewedVehicleCasualty)
        {
            // The images the unit bar uses: the skull (3) for a dead pilot, the parachute (4) for one who ejected.
            icon->PilotImage->Init(status == PilotDead ? 3 : 4);
            icon->ShowingWoundedPilot = true;
            icon->ShowingDeadPilot = true;
        }

        icon->DrawIcon(*picture);

        // A dynamically assigned campaign pilot can be present in the results roster before the local mover's pilot
        // link is refreshed. Keep this card tied to the results row's pilot identity.
        if (vehicle->GetPilot().get() != &warrior)
        {
            if (!warrior.Picture.empty() && !crewedVehicleCasualty)
            {
                icon->PilotImage->Init(warrior.Picture.data());
                VfxPaneCopy(icon->PilotImage->Frame(), 0, 0, picture->Frame(), 0x1c, 0xe, 0xfff);
            }

            if (!warrior.Callsign.empty())
            {
                WhiteFont->WriteString(picture->Frame(), 5, 3, warrior.Callsign.data(), -1);
            }
        }

        MCPane& pane = picture->Frame();
        pane.X0 += 2;
        pane.Y0 += 2;
        pane.X1 -= 2;
        pane.Y1 -= 2;

        icon->Active = wasActive;
        icon->Lance = oldLance;

        if (status == PilotMissing && !crewedVehicleCasualty)
        {
            icon->PilotImage->Init(4);
        }

        return picture;
    }

    /// <summary>Copies an icon picture from <see cref="TakeIconPicture"/> to (<paramref name="x"/>, <paramref name="y"/>) of <paramref name="target"/>.</summary>
    void DrawIconPicture(const MCGuiOwned<MCGuiPort>& picture, MCPane& target, int32_t x, int32_t y)
    {
        if (picture != nullptr)
        {
            picture->CopyTo(target, x, y, false);
        }
    }

    /// <summary>The left and top of single-player pilot line <paramref name="index"/>'s box.</summary>
    void PilotBox(int32_t index, int32_t& left, int32_t& top)
    {
        if (index < 6)
        {
            left = 0xe8;
            top = index * 0x42 + 0x2c;
        }
        else
        {
            left = 0x18a;
            top = index * 0x42 - 0x160;
        }
    }

    /// <summary>The length in pixels of a skill bar for <paramref name="skill"/> (55 across the skill range).</summary>
    int32_t SkillBarLength(int32_t skill)
    {
        const int32_t aboveMinimum = static_cast<int32_t>(skill - static_cast<double>(MinPilotSkill));
        return static_cast<int32_t>(static_cast<double>(aboveMinimum * 55) /
                                    (static_cast<double>(MaxPilotSkill) - MinPilotSkill));
    }

    /// <summary>The kills of <paramref name="warrior"/>, all kinds together.</summary>
    int32_t TotalKills(const MCMechWarrior& warrior)
    {
        int32_t kills = 0;

        for (int32_t kind = 0; kind < KillKinds; kind++)
        {
            kills += warrior.NumKilled[kind][1];
        }

        return kills;
    }

    /// <summary>Writes <paramref name="text"/> with <paramref name="font"/> at (<paramref name="x"/>, <paramref name="y"/>).</summary>
    void WriteText(MCGuiFont& font, MCPane& pane, int32_t x, int32_t y, std::string text, int32_t width = -1)
    {
        font.WriteString(pane, x, y, text.data(), width);
    }

    /// <summary>The move-on button's event routine: on release, closes the results screen.</summary>
    void MoveOnButtonHandleEvent(MCGuiObject& object, MCGuiEvent& event)
    {
        if (event.Type == MouseUpEvent)
        {
            if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
            {
                auto& button = static_cast<MCGuiButton&>(object);
                if (button.Disabled || MultiPlayer()->SendCampaignResultsReady() != 0)
                {
                    return;
                }

                button.Disabled = true;
                SoundSystem()->PlayInterfaceSample(0x3a);
                return;
            }

            Mission()->CloseResultsScreen();
        }
    }

    /// <summary>The pilot switch button's event routine: shows the multiplayer pilot list for the button's state.</summary>
    void PilotSwitchHandleEvent(MCGuiObject& object, MCGuiEvent& event)
    {
        if (event.Type == MouseDownEvent)
        {
            Mission()->ResultsScreen->ShowMPPilots(static_cast<MCGuiToolButton&>(object).Pushed == 0);
        }
    }
}

MCMissionResultsScreen::~MCMissionResultsScreen()
{
    Destroy();
}

auto MCMissionResultsScreen::Init() -> int32_t
{
    int32_t result = MCGuiObject::Init(0x28, 0xf, 0x230, 0x1bc, {});
    Assert(result == 0, static_cast<uint32_t>(result), " error initializing mission results screen display elements ");
    // (The original loaded the art into the window's own picture.)
    result = SetBackground(const_cast<char*>(IsCampaignSummary() ? "mr_bkgd.tga" : "mrm_bkgd.tga"));
    Assert(result == 0, static_cast<uint32_t>(result), " error initializing mission results screen display elements ");

    // The original drops this init's result.
    _MoveOnPort = MCMakeGui<MCGuiPort>();
    _MoveOnPort->Init(const_cast<char*>("mr_ms00.tga"));

    _MoveOnButton = MCMakeGui<MCGuiButton>();
    _MoveOnButton->Init(0x1bc, 6, 0x6b, 0x12, {});
    _MoveOnButton->SetUpPicture(const_cast<char*>("mr_ms01.tga"));
    _MoveOnButton->SetDownPicture(const_cast<char*>("mr_ms02.tga"));
    AddChild(_MoveOnButton);
    _MoveOnButton->SetEventRoutine(MoveOnButtonHandleEvent);
    _MoveOnButton->SetTransparent(true);

    if (MultiPlayer() != nullptr && !MultiPlayer()->CooperativeCampaign)
    {
        MCGuiOwned<MCGuiToolButton> switchButton = MCMakeGui<MCGuiToolButton>();
        switchButton->Init(0xe4, 0x1e, 0x148, 0xb, {});
        switchButton->SetUpPicture(const_cast<char*>("mrm_bkgd00.tga"));
        switchButton->SetDownPicture(const_cast<char*>("mrm_bkgd01.tga"));
        switchButton->Framed = false;
        switchButton->Draw();
        switchButton->Draw();
        AddChild(switchButton);
        switchButton->SetEventRoutine(PilotSwitchHandleEvent);
        _PilotSwitchButton = std::move(switchButton);
    }

    _SuccessPort = MCMakeGui<MCGuiPort>();
    _FailurePort = MCMakeGui<MCGuiPort>();
    result = _SuccessPort->Init(const_cast<char*>("guimr08.tga"));
    Assert(result == 0, static_cast<uint32_t>(result), " error initializing mission results screen display elements ");
    result = _FailurePort->Init(const_cast<char*>("guimr07.tga"));
    Assert(result == 0, static_cast<uint32_t>(result), " error initializing mission results screen display elements ");
    _NextDrawTime = 0;

    if (IsCampaignSummary())
    {
        // (The original loaded the pictures into the objects' own ports.)
        const auto makeScrollButton = [this](std::string picture, int32_t x, int32_t y)
        {
            MCGuiOwned<MCGuiObject> button = MCMakeGui<MCGuiObject>();
            button->SetDrawsLive();
            button->Init(0, 0, 0xb, 0xb, {});
            button->SetBackground(picture.data());
            button->ShowGuiWindow(false);
            AddChild(button);
            button->MoveTo(x, y, false);
            return button;
        };

        _ScrollUpButton = makeScrollButton("mfddbg04.tga", 0xcf, 0x15b);
        _ScrollDownButton = makeScrollButton("mfddbg05.tga", 0xcf, 0x1a7);
        _ScrollUpRect = {0xcf, 0x15b, 0xda, 0x166};
        _ScrollDownRect = {0xcf, 0x1a7, 0xda, 0x1b2};
        _ScrollBarRect = {0xcf, 0x169, 0xda, 0x1a4};
    }

    return result;
}

auto MCMissionResultsScreen::Destroy() -> void
{
    EventsToMissionResultsScreen = 0;
    _Results = {};
    _SuccessPort.reset();
    _FailurePort.reset();
    _MoveOnPort.reset();
    _BestPilotIcon.reset();
    _PilotIcons.clear();
    _CommanderLines.clear();
    _MoveOnButton.reset();
    _ScrollUpButton.reset();
    _ScrollDownButton.reset();
    _PilotSwitchButton.reset();

    // The debriefing text box belongs to the tactical map; it is only taken off the screen.
    if (const std::shared_ptr<MCGuiScrollTextObject> text = _TextObject.lock(); text != nullptr)
    {
        RemoveChild(*text);
    }

    MCGuiObject::Destroy();
    GuiSystem().CursorHidden = false;

    if (!_ScenarioEnded && Scenario() != nullptr)
    {
        _ScenarioEnded = true;
        std::shared_ptr<MCMission> mission = Mission();
        mission->EndScenario();

        if (GlobalGameSegment == 0)
        {
            if (!mission->GameOver)
            {
                GamePaused = false;
                mission->State = MCMissionState::Logistics;
                return;
            }

            if (InDemo != 0)
            {
                GamePaused = false;
                mission->CurrentMovie = 2;
                mission->State = MCMissionState::FeatureScreen;
                mission->NextState = MCMissionState::FeatureScreen;
                return;
            }

            mission->CurrentMovie = 3;
            mission->State = MCMissionState::PlayMovie;
            mission->NextState = MCMissionState::PlayMovie;
        }

        GamePaused = false;
    }
}

auto MCMissionResultsScreen::MouseWheel(int32_t steps, int32_t xPos, int32_t yPos) -> bool
{
    const std::shared_ptr<MCGuiScrollTextObject> text = _TextObject.lock();

    if (!IsCampaignSummary() || text == nullptr)
    {
        return false;
    }

    return text->MouseWheel(steps, xPos, yPos);
}

auto MCMissionResultsScreen::HandleEvent(MCGuiEvent& event) -> void
{
    MCGuiObject::HandleEvent(event);

    switch (event.Type)
    {
        case MouseDownEvent:
        {
            if (!IsCampaignSummary())
            {
                break;
            }

            const POINT point{event.X - GlobalX(), event.Y - GlobalY()};

            if (PtInRect(_ScrollUpRect, point))
            {
                GuiSystem().Grab(weak_from_this());
                _ScrollUpButton->ShowGuiWindow(true);
                GuiSystem().AddTimer(weak_from_this(), ScrollDelayTimer, TacticalInterface()->ScrollStart, 0, 0, false);
                _TextObject.lock()->ReceiveClick(-1, 0);
                return;
            }

            if (PtInRect(_ScrollDownRect, point))
            {
                GuiSystem().Grab(weak_from_this());
                _ScrollDownButton->ShowGuiWindow(true);
                GuiSystem().AddTimer(weak_from_this(), ScrollDelayTimer, TacticalInterface()->ScrollStart, 0, 0, false);
                _TextObject.lock()->ReceiveClick(1, 0);
                return;
            }

            if (PtInRect(_ScrollBarRect, point))
            {
                // Original behaviour (OB-057): the line is picked from the cursor's screen y, not its window y, so the
                // click lands 15 pixels (the window's y) further down the text.
                _TextObject.lock()->ReceiveClick(0, event.Y - _ScrollBarRect.top);
                return;
            }
            break;
        }
        case MouseUpEvent:
        {
            GuiSystem().RemoveTimer(*this, ScrollDelayTimer);
            GuiSystem().RemoveTimer(*this, ScrollRepeatTimer);
            GuiSystem().Release();

            if (_ScrollUpButton != nullptr)
            {
                _ScrollUpButton->ShowGuiWindow(false);
            }

            if (_ScrollDownButton != nullptr)
            {
                _ScrollDownButton->ShowGuiWindow(false);
            }
            break;
        }
        case KeyEvent:
        {
            if (event.Key == 0x1b)
            {
                _SkipAnimation = true;
                return;
            }
            break;
        }
        case TimerEvent:
        {
            const int32_t timerId = event.Data;

            if (timerId == ScrollDelayTimer)
            {
                // The first repeat delay has passed: repeat five times as fast.
                GuiSystem().RemoveTimer(*this, ScrollDelayTimer);
                GuiSystem().AddTimer(weak_from_this(), ScrollRepeatTimer, TacticalInterface()->ScrollStart / 5, 0, 0,
                                     false);
            }
            else if (timerId != ScrollRepeatTimer)
            {
                if (timerId == TimeoutTimer)
                {
                    // The multiplayer timeout: close the screen (this object is deleted here).
                    Mission()->CloseResultsScreen();
                }

                return;
            }

            const POINT point{event.X - GlobalX(), event.Y - GlobalY()};

            if (PtInRect(_ScrollUpRect, point))
            {
                _TextObject.lock()->ReceiveClick(-1, 0);
                return;
            }

            if (PtInRect(_ScrollDownRect, point))
            {
                _TextObject.lock()->ReceiveClick(1, 0);
                return;
            }
            break;
        }

        default:
            break;
    }
}

auto MCMissionResultsScreen::Display() -> void
{
    const std::optional<MCColorTable> hazePalette = GamePalette().GetHazePalette(-7);
    MCScreenVertex vertices[4] = {};
    vertices[1].X = GuiSystem().Width() - 1;
    vertices[2].X = GuiSystem().Width() - 1;
    vertices[2].Y = GuiSystem().Height() - 1;
    vertices[3].Y = GuiSystem().Height() - 1;
    VfxTranslatePolygon(ScreenPort()->Frame(), std::span(vertices, 4), *hazePalette);

    if (IsCampaignSummary())
    {
        while (_NextDrawTime != 0 && (_NextDrawTime <= MouseTicks || _SkipAnimation))
        {
            switch (_Step)
            {
                case MCResultsStep::ResourcePoints:
                {
                    if (ScenarioResult < 4 || Solo != 0)
                    {
                        _Step = MCResultsStep::Statistics;
                    }
                    else
                    {
                        StepResourcePoints();
                    }
                    break;
                }
                case MCResultsStep::Statistics:
                    StepStatistics();
                    break;
                case MCResultsStep::PrimaryObjectives:
                case MCResultsStep::SecondaryObjectives:
                    StepObjectives();
                    break;
                case MCResultsStep::Pilots:
                    StepPilots();
                    break;
                case MCResultsStep::Debriefing:
                    StepDebriefing();
                    break;

                default:
                    break;
            }
        }
    }

    // (The original copied the window's picture to the screen and displayed the children.)
    if (DisplayPort != nullptr)
    {
        DrawInFramePass(*DisplayPort);
    }
}

auto MCMissionResultsScreen::Draw() -> void
{
    if (const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        multiplayer != nullptr && multiplayer->CooperativeCampaign && !_CoopFirstDrawLogged)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMissionResultsScreen: first card draw tick={} scenarioTime={:.2f} pilotRows={} scenarioResult={}",
            MouseTicks, ActualTime, _Results.Pilots.size(), ScenarioResult));
        _CoopFirstDrawLogged = true;
    }

    MCGuiObject::Draw();

    if (_MoveOnPort != nullptr)
    {
        _MoveOnPort->CopyTo(Port().Frame(), 4, 4, true);
    }

    if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign && GreyFont != nullptr)
    {
        const auto [readyCount, playerCount] = MultiPlayer()->CampaignResultsReadiness();
        WriteText(*GreyFont, Port().Frame(), 4, 0x18,
                  _MoveOnButton->Disabled ? "Ready; waiting for the party." : "Click Move On to ready up.", 0x130);
        WriteText(*GreyFont, Port().Frame(), 0x148, 0x20,
                  std::format("Ready: {}/{}", readyCount, playerCount));
    }

    if (IsCampaignSummary())
    {
        DrawResourcePoints();
        DrawStatistics();
        DrawObjectiveList();
        // The pilots the steps have reached.
        const auto lines = static_cast<int32_t>(_Results.Pilots.size());
        const int32_t pilots =
            _Step == MCResultsStep::Pilots ? _StepIndex : (_Step > MCResultsStep::Pilots ? lines : 0);

        for (int32_t i = 0; i < pilots; i++)
        {
            DrawPilot(i);
        }
    }
    else
    {
        DrawMPSummary();
        DrawMPPilotList();
        DrawMPObjectives();
    }
}

auto MCMissionResultsScreen::AdvanceStep() -> void
{
    _StepIndex = 0;
    _Step = static_cast<MCResultsStep>(std::to_underlying(_Step) + 1);
}

auto MCMissionResultsScreen::StepResourcePoints() -> void
{
    const int32_t shown = _StepIndex * 1000;

    if (_Results.ResourcePointsEarned < shown)
    {
        _ShownResourcePoints = _Results.ResourcePointsEarned;
        AdvanceStep();
        _NextDrawTime = ResultsStepTicks + MouseTicks;

        if (!_SkipAnimation)
        {
            SoundSystem()->PlayInterfaceSample(0x43);
        }
    }
    else
    {
        _ShownResourcePoints = shown;
        _NextDrawTime = ResultsStepTicks / 20 + MouseTicks;

        if (!_SkipAnimation)
        {
            SoundSystem()->PlayInterfaceSample(0x42);
        }

        _StepIndex++;
    }
}

auto MCMissionResultsScreen::StepStatistics() -> void
{
    _NextDrawTime = ResultsStepTicks / 2 + MouseTicks;

    if (_StepIndex < 4)
    {
        _StepIndex++;
    }
    else if (_StepIndex == 4)
    {
        AdvanceStep();
        _NextDrawTime = ResultsStepTicks + MouseTicks;
    }

    if (!_SkipAnimation)
    {
        SoundSystem()->PlayInterfaceSample(0x47);
    }
}

auto MCMissionResultsScreen::ShowsTonnageBonus() -> bool
{
    std::shared_ptr<const MCScenario> scenario = Scenario();
    const MCScenarioObjective& bonus = scenario->Objectives[scenario->Objectives.Count()];

    if (const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        multiplayer != nullptr && multiplayer->CooperativeCampaign && !multiplayer->IsHost)
    {
        return multiplayer->HasCampaignObjectiveResults() &&
               multiplayer->CampaignObjectiveResourcePointsEarned() > 0 &&
               bonus.Type == MCScenarioObjective::TonnageBonus && bonus.Status == MCScenarioObjective::Succeeded &&
               bonus.Points > 0;
    }

    return IsCampaignSummary() && bonus.Type == MCScenarioObjective::TonnageBonus && bonus.Points > 0 &&
           ScenarioResult > 3 && Solo == 0;
}

auto MCMissionResultsScreen::StepObjectives() -> void
{
    // The primary step lists the type 0 objectives, the secondary step the type 1 ones.
    const uint32_t wantedType =
        _Step != MCResultsStep::PrimaryObjectives ? MCScenarioObjective::Secondary : MCScenarioObjective::Primary;
    const MCObjectiveList& objectives = Scenario()->Objectives;
    bool drew = objectives[_StepIndex].Type == wantedType;

    if (_StepIndex == objectives.Count())
    {
        // After the secondary objectives: the tonnage bonus, when it was earned.
        if (_Step == MCResultsStep::SecondaryObjectives && ShowsTonnageBonus())
        {
            SoundSystem()->PlayBettySample(10);
            drew = true;
        }

        AdvanceStep();
    }
    else
    {
        _StepIndex++;
    }

    if (drew && IsCampaignSummary())
    {
        if (!_SkipAnimation)
        {
            SoundSystem()->PlayInterfaceSample(0x47);
        }

        _NextDrawTime = ResultsStepTicks + MouseTicks;
    }
}

auto MCMissionResultsScreen::StepPilots() -> void
{
    const int32_t index = _StepIndex;
    _NextDrawTime = ResultsStepTicks + MouseTicks;

    if (index == static_cast<int32_t>(_Results.Pilots.size()))
    {
        AdvanceStep();
        return;
    }

    if (const std::shared_ptr<MCMechWarrior> warrior = _Results.Pilots[static_cast<size_t>(index)].Warrior.lock();
        warrior != nullptr)
    {
        _PilotIcons[static_cast<size_t>(index)] = TakeIconPicture(*warrior);
        _StepIndex++;
    }

    if (!_SkipAnimation)
    {
        SoundSystem()->PlayInterfaceSample(0x10);
    }
}

auto MCMissionResultsScreen::StepDebriefing() -> void
{
    const std::shared_ptr<MCGuiScrollTextObject> text = _TextObject.lock();
    text->ShowGuiWindow(true);

    if (const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        multiplayer != nullptr && multiplayer->CooperativeCampaign && IsCampaignSummary())
    {
        const bool emptied = text->TextBuffer.empty() && !_SalvageLines.empty();
        LogCooperativeCampaignDiagnostic(std::format(
            "MCMissionResults: debriefing salvage text bytes={} snapshotLines={}{}", text->TextBuffer.size(),
            _SalvageLines.size(), emptied ? " (emptied since the snapshot: restoring it)" : ""));

        if (emptied)
        {
            for (const auto& [line, color] : _SalvageLines)
            {
                if (line.empty())
                {
                    text->PrintBlank(color);
                }
                else
                {
                    text->Print(line, color);
                }
            }

            text->ResetPortSize();
        }
    }

    if (text->TextBuffer.empty())
    {
        std::string line = LoadGameString(0x361, 0xfe);
        text->FontIndex = 1;
        text->Print(line.data(), 0x1f);
    }

    text->Draw();
    _NextDrawTime = 0;
    _Step = MCResultsStep::Done;

    if (!_SkipAnimation)
    {
        SoundSystem()->PlayInterfaceSample(0x32);
    }
}

auto MCMissionResultsScreen::DrawResourcePoints() -> void
{
    if (_ShownResourcePoints < 0)
    {
        return;
    }

    FillBox(0x149, 9, 0x185, 0x14, 0x10);
    WriteText(*LgWhiteFont, Port().Frame(), 0x14a, 10, std::to_string(_ShownResourcePoints));
}

auto MCMissionResultsScreen::DrawStatistics() -> void
{
    static constexpr std::array<int32_t, 5> statisticY = {0x33, 0x40, 0x4d, 0x5a, 0x67};
    const std::array<int32_t, 5> values = _Results.Statistics.Values();
    // The statistics the steps have reached: each step shows one.
    const int32_t shown = _Step == MCResultsStep::Statistics ? _StepIndex : (_Step > MCResultsStep::Statistics ? 5 : 0);

    for (int32_t i = 0; i < shown; i++)
    {
        WriteText(*LgWhiteFont, Port().Frame(), 0xcc, statisticY[static_cast<size_t>(i)],
                  std::to_string(values[static_cast<size_t>(i)]));
    }
}

auto MCMissionResultsScreen::DrawObjectiveList() -> void
{
    const std::string pointsName = LoadGameString(0x363, 0xfe);
    const std::string bonusHeader = LoadGameString(0x360, 0xfe);
    const std::string secondaryHeader = LoadGameString(0x362, 0xfe);
    const MCObjectiveList& objectives = Scenario()->Objectives;
    int32_t y = 0x92;
    bool headerDrawn = false;

    // Each step (primary or secondary, objective 0 .. count) the steps have passed, laid out as the original drew them.
    for (const MCResultsStep step : {MCResultsStep::PrimaryObjectives, MCResultsStep::SecondaryObjectives})
    {
        const uint32_t wantedType =
            step != MCResultsStep::PrimaryObjectives ? MCScenarioObjective::Secondary : MCScenarioObjective::Primary;

        for (int32_t index = 0; index <= objectives.Count(); index++)
        {
            if (step > _Step || (step == _Step && index >= _StepIndex))
            {
                return;
            }

            const MCScenarioObjective& objective = objectives[index];

            if (objective.Type == wantedType)
            {
                if (wantedType == MCScenarioObjective::Secondary && !headerDrawn)
                {
                    WriteText(*MedBlueFont, Port().Frame(), 0xf, y, secondaryHeader);
                    headerDrawn = true;
                    y += 0xe;
                }

                std::shared_ptr<MCGuiFont> font = GreyFont;
                bool listed = true;

                if (objective.Status == MCScenarioObjective::Succeeded)
                {
                    _SuccessPort->CopyTo(Port().Frame(), 0xb, y - 1, false);
                    font = GreenFont;
                }
                else if (objective.Status == MCScenarioObjective::Failed)
                {
                    _FailurePort->CopyTo(Port().Frame(), 0xb, y - 1, false);
                    font = RedFont;
                }
                else if (objective.Status != MCScenarioObjective::Pending)
                {
                    listed = false;
                }

                if (listed && font != nullptr)
                {
                    WriteText(*font, Port().Frame(), 0x17, y, objective.Name);
                    const int32_t nameY = y;
                    y = nameY + 10;

                    if (IsCampaignSummary() && objective.Points != 0)
                    {
                        WriteText(*font, Port().Frame(), 0x1d, nameY + 10,
                                  std::format("{} {}", objective.Points, pointsName));
                        y += 10;
                    }
                    else
                    {
                        y = nameY + 0xd;
                    }
                }
            }

            if (index == objectives.Count() && step == MCResultsStep::SecondaryObjectives && ShowsTonnageBonus())
            {
                const MCScenarioObjective& bonus = objectives[objectives.Count()];
                WriteText(*BlueFont, Port().Frame(), 0xf, y, bonusHeader);
                const int32_t markY = y + 10;
                y += 0xb;
                _SuccessPort->CopyTo(Port().Frame(), 0xb, markY, false);
                WriteText(*GreenFont, Port().Frame(), 0x17, y, bonus.Name);
                const int32_t nameY = y;
                y = nameY + 10;
                WriteText(*GreenFont, Port().Frame(), 0x1d, nameY + 10, std::format("{} {}", bonus.Points, pointsName));
                y += 0xb;
            }
        }
    }
}

auto MCMissionResultsScreen::DrawPilot(int32_t index) -> void
{
    const MCMissionPilotResult& result = _Results.Pilots[static_cast<size_t>(index)];
    const std::shared_ptr<MCMechWarrior> warrior = result.Warrior.lock();

    if (warrior == nullptr)
    {
        return;
    }

    const auto line = [this](int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t color)
    { VfxLineDraw(Port().Frame(), x0, y0, x1, y1, color); };
    const auto pixel = [this](int32_t x, int32_t y) { AGPixelWrite(Port().Frame(), x, y, 0x10); };

    int32_t left;
    int32_t top;
    PilotBox(index, left, top);
    uint32_t stringId;

    if (warrior->Status == PilotDead)
    {
        stringId = 0x356;
    }
    else if (warrior->Wounds <= 4.0f)
    {
        stringId = 0x358;
    }
    else
    {
        stringId = 0x357;
    }

    std::string text = LoadGameString(stringId, 0xfe);

    // A campaign pilot who got out of a destroyed vehicle shows as ejected (the mech cards say Active for the
    // survivors of an ejection; a vehicle pilot's fate is the 40/60 roll, so the card says which it was).
    if (warrior->Status != PilotDead && (warrior->Status == 3 || warrior->Status == 5 || warrior->Status == 6))
    {
        const auto unit = std::static_pointer_cast<MCGameObject>(LockObject(warrior->Vehicle));

        if (unit != nullptr && unit->ObjectClass == MCObjectClass::GroundVehicle &&
            static_cast<MCGroundVehicle&>(*unit).HasCampaignPilot)
        {
            text = "Ejected";
        }
    }

    const int32_t textY = top + 3;
    WriteText(*WhiteFont, Port().Frame(), left + 3, textY, text);

    // The rank; a rank outside 0..3 leaves the status text in place.
    const int32_t rank = static_cast<int8_t>(warrior->Rank);

    if (rank >= 0 && rank <= 3)
    {
        text = LoadGameString(0x70 + static_cast<uint32_t>(rank), 0xfe);
    }

    std::shared_ptr<MCGuiFont> rankFont = result.OldRank < rank ? YellowFont : WhiteFont;
    WriteText(*rankFont, Port().Frame(), left + 0x39, textY, text);
    WriteText(*WhiteFont, Port().Frame(), left + 0x8c, textY, std::to_string(TotalKills(*warrior)));

    // A bar per skill: the old value, and the gain in another colour.
    int32_t barY = top + 0x18;

    for (const int32_t skill : ResultsSkillOrder)
    {
        const int32_t oldLength = SkillBarLength(result.Skills[static_cast<size_t>(skill)]);
        const int32_t newLength = SkillBarLength(static_cast<int32_t>(warrior->SkillRank[skill]));
        if (skill == SkillGunnery)
        {
            const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
            if (multiplayer != nullptr && multiplayer->CooperativeCampaign)
            {
                if (_PilotGunneryDrawStates.size() <= static_cast<size_t>(index))
                {
                    _PilotGunneryDrawStates.resize(static_cast<size_t>(index) + 1);
                }

                PilotGunneryDrawState& drawState = _PilotGunneryDrawStates[static_cast<size_t>(index)];
                if (!drawState.Logged || drawState.OldSkill != result.Skills[SkillGunnery] ||
                    drawState.NewSkill != warrior->SkillRank[SkillGunnery] || drawState.OldPixels != oldLength ||
                    drawState.NewPixels != newLength)
                {
                    const auto mover = std::dynamic_pointer_cast<MCMover>(warrior->Vehicle.lock());
                    LogCooperativeCampaignDiagnostic(std::format(
                        "MCMissionResultsScreen: gunnery draw tick={} firstDraw={} pilot={} row={} step={} "
                        "part={} commander={} netPlayer={} oldRaw={} newRaw={:.2f} oldPixels={} newPixels={}",
                        MouseTicks, !drawState.Logged, warrior->Callsign, index, static_cast<int32_t>(_Step),
                        mover != nullptr ? mover->PartId : -1, mover != nullptr ? mover->GetCommanderId() : -1,
                        mover != nullptr ? mover->NetPlayerId : -1, result.Skills[SkillGunnery],
                        warrior->SkillRank[SkillGunnery], oldLength, newLength));
                    drawState = {true, result.Skills[SkillGunnery], warrior->SkillRank[SkillGunnery], oldLength,
                                 newLength};
                }
            }
        }
        const int32_t barLeft = left + 0x62;
        line(barLeft, barY - 1, barLeft, barY, 0xe3);

        if (oldLength == newLength)
        {
            const int32_t end = oldLength + barLeft;
            const int32_t fillEnd = end - 2;
            line(left + 99, barY - 2, fillEnd, barY - 2, 0xe3);
            pixel(end - 1, barY - 2);
            line(end, barY - 2, end, barY + 1, 0x10);
            pixel(end - 1, barY + 1);
            line(end - 1, barY - 1, end - 1, barY, 0xe3);
            line(left + 99, barY + 1, fillEnd, barY + 1, 0xe5);
            line(left + 99, barY - 1, fillEnd, barY - 1, 0xe4);
            line(left + 99, barY, fillEnd, barY, 0xe4);
        }
        else
        {
            const int32_t oldEnd = oldLength + barLeft;
            line(left + 99, barY - 2, oldEnd, barY - 2, 0xe3);
            line(left + 99, barY - 1, oldEnd, barY - 1, 0xe4);
            line(left + 99, barY, oldEnd, barY, 0xe4);
            line(left + 99, barY + 1, oldEnd, barY + 1, 0xe5);
            const int32_t end = barLeft + newLength;
            const int32_t gainStart = oldEnd + 1;
            line(gainStart, barY - 2, end - 2, barY - 2, 0xa3);
            line(gainStart, barY - 1, end - 2, barY - 1, 0xf2);
            line(gainStart, barY, end - 2, barY, 0xf2);
            line(gainStart, barY + 1, end - 2, barY + 1, 0xf1);
            pixel(end - 1, barY - 2);
            line(end, barY - 2, end, barY + 1, 0x10);
            pixel(end - 1, barY + 1);
            line(end - 1, barY - 2, end - 1, barY + 1, 0xf1);
        }

        barY += 9;
    }

    DrawIconPicture(_PilotIcons[static_cast<size_t>(index)], Port().Frame(), left + 4, top + 0x10);
}

auto MCMissionResultsScreen::DrawMPPilotList() -> void
{
    const auto line = [this](int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t color)
    { VfxLineDraw(Port().Frame(), x0, y0, x1, y1, color); };
    const auto pixel = [this](int32_t x, int32_t y) { AGPixelWrite(Port().Frame(), x, y, 0x10); };

    // Clear the twelve pilot boxes (six per column) and their empty skill bars.
    for (int32_t row = -0x160; row <= 0x1b7; row += 0x42)
    {
        const int32_t left = row < 0x2c ? 0xe8 : 0x18a;
        const int32_t top = row < 0x2c ? row + 0x18c : row;
        const auto boxLeft = static_cast<int16_t>(left);
        const auto boxTop = static_cast<int16_t>(top);
        FillBox(boxLeft + 1, boxTop + 1, boxLeft + 0x70, boxTop + 10, 0x12);
        FillBox(boxLeft + 0x8c, boxTop + 1, boxLeft + 0x9a, boxTop + 10, 0x12);
        FillBox(boxLeft + 4, boxTop + 0x10, boxLeft + 0x33, boxTop + 0x39, 0x10);
        int32_t barY = top + 0x18;

        for (int32_t bar = 0; bar < 4; bar++)
        {
            line(left + 99, barY - 2, left + 0x97, barY - 2, 0x32);
            line(left + 99, barY - 1, left + 0x97, barY - 1, 0x12);
            line(left + 99, barY, left + 0x97, barY, 0x12);
            line(left + 99, barY + 1, left + 0x97, barY + 1, 0x14);
            line(left + 0x62, barY - 1, left + 0x62, barY, 0x32);
            line(left + 0x98, barY - 1, left + 0x98, barY, 0x14);
            barY += 9;
        }
    }

    int32_t rowBase = -0x160;

    for (size_t i = 0; i < _Results.Pilots.size(); i++)
    {
        const std::shared_ptr<MCMechWarrior> warrior = _Results.Pilots[i].Warrior.lock();

        if (warrior == nullptr || (warrior->Alignment == HomeTeam()->Alignment) != _MpShowHomeSide)
        {
            continue;
        }

        const int32_t left = rowBase < 0x2c ? 0xe8 : 0x18a;
        const int32_t top = rowBase < 0x2c ? rowBase + 0x18c : rowBase;
        const auto mover = std::static_pointer_cast<MCMover>(LockObject(warrior->Vehicle));
        WriteText(*WhiteFont, Port().Frame(), left + 3, top + 2, mover->NetName.data());
        WriteText(*WhiteFont, Port().Frame(), left + 0x8c, top + 3, std::to_string(TotalKills(*warrior)));
        int32_t barY = top + 0x17;

        for (const int32_t skill : ResultsSkillOrder)
        {
            const int32_t length = SkillBarLength(static_cast<int32_t>(warrior->SkillRank[skill]));
            line(left + 0x62, barY, left + 0x62, barY + 1, 0xe3);
            const int32_t end = left + 0x62 + length;
            const int32_t fillEnd = end - 2;
            line(left + 99, barY - 1, fillEnd, barY - 1, 0xe3);
            pixel(end - 1, barY - 1);
            line(end, barY - 1, end, barY + 2, 0x10);
            pixel(end - 1, barY + 2);
            line(end - 1, barY, end - 1, barY + 1, 0xe3);
            line(left + 99, barY + 2, fillEnd, barY + 2, 0xe5);
            line(left + 99, barY, fillEnd, barY, 0xe4);
            line(left + 99, barY + 1, fillEnd, barY + 1, 0xe4);
            barY += 9;
        }

        DrawIconPicture(_PilotIcons[i], Port().Frame(), left + 4, top + 0x10);
        rowBase += 0x42;
    }
}

auto MCMissionResultsScreen::DrawMPSummary() -> void
{
    // Port fix: MCX.EXE reads the best pilot without checking there is one.
    if (!_Results.Pilots.empty())
    {
        // The best pilot.
        const std::shared_ptr<MCMechWarrior> best = _Results.Pilots[0].Warrior.lock();
        const auto bestMover = std::static_pointer_cast<MCMover>(LockObject(best->Vehicle));
        WriteText(*MedWhiteFont, Port().Frame(), 0x70, 0x40, bestMover->NetName.data(), 0x68);
        WriteText(*MedWhiteFont, Port().Frame(), 0x70, 0x4d,
                  LoadGameString(best->Alignment == HomeTeam()->Alignment ? 0xb6 : 0xb7, 0xfe));
        WriteText(*MedWhiteFont, Port().Frame(), 0xca, 0x4d, std::to_string(_Results.Pilots[0].OldRank));
        DrawIconPicture(_BestPilotIcon, Port().Frame(), 0xb, 0x2f);
    }

    static constexpr std::array<int32_t, 5> statisticY = {100, 0x70, 0x7c, 0x88, 0x94};
    const std::array<int32_t, 5> statistics = _Results.Statistics.Values();

    for (size_t i = 0; i < statistics.size(); i++)
    {
        WriteText(*MedWhiteFont, Port().Frame(), 0xcc, statisticY[i], std::to_string(statistics[i]));
    }

    WriteText(*MedWhiteFont, Port().Frame(), 0xb8, 0xa0, _TimeText);

    // The commanders by kills.
    int32_t row = 0;

    for (const CommanderLine& commander : _CommanderLines)
    {
        const int32_t rowY = static_cast<int16_t>(row) * 0xc + 0xbe;
        WriteText(*MedBlueFont, Port().Frame(), 0x1a, rowY, std::format("{}.", commander.Place));
        WriteText(*MedWhiteFont, Port().Frame(), 0x28, rowY, commander.Name, 0x68);
        WriteText(*MedWhiteFont, Port().Frame(), 0xcc, rowY, std::to_string(commander.Score));
        row++;
    }
}

auto MCMissionResultsScreen::DrawMPObjectives() -> void
{
    // Only the primary objectives of the home team are listed (the original's loop over the types stops after the
    // first, so its secondary header is never drawn).
    const MCObjectiveList& objectives = Scenario()->Objectives;
    int32_t y = 0x11d;
    const int32_t first = HomeTeam()->FirstObjective;
    const int32_t end = first + static_cast<int32_t>(HomeTeam()->NumObjectives);

    for (int32_t i = first; i < end; i++)
    {
        const MCScenarioObjective& objective = objectives[i];

        if (objective.Type != MCScenarioObjective::Primary)
        {
            continue;
        }

        std::shared_ptr<MCGuiFont> font = GreyFont;

        if (objective.Status == MCScenarioObjective::Succeeded)
        {
            _SuccessPort->CopyTo(Port().Frame(), 0xb, y - 1, false);
            font = GreenFont;
        }
        else if (objective.Status == MCScenarioObjective::Failed)
        {
            _FailurePort->CopyTo(Port().Frame(), 0xb, y - 1, false);
            font = RedFont;
        }
        else if (objective.Status != MCScenarioObjective::Pending)
        {
            continue;
        }

        if (font != nullptr)
        {
            WriteText(*font, Port().Frame(), 0x17, y, objective.Name);
            y += 0xd;
        }
    }
}

auto MCMissionResultsScreen::Activate() -> int32_t
{
    EventsToMissionResultsScreen = 1;

    // Whatever ended the mission, a multiplayer pause ends with it.
    if (MultiPlayer() != nullptr)
    {
        MultiPlayer()->ClearCampaignPause();
    }

    _SkipAnimation = false;
    Mission()->StopScenarioCallbacks();
    GuiSystem().CursorHidden = false;
    GuiSystem().SetCurrentCursor(static_cast<MCCursorType>(0));
    GuiSystem().CursorHidden = true;
    GuiSystem().Release();

    _StepIndex = 0;
    _Step = MCResultsStep::ResourcePoints;
    _CoopFirstDrawLogged = false;
    _NextDrawTime = MouseTicks;
    ScreenWindow()->AddChild(weak_from_this());
    SetDepth(0x5f);

    // The move-on button's label: "mission failed" when the scenario (or the home side) lost.
    if (IsCampaignSummary())
    {
        if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
        {
            MultiPlayer()->CampaignResultsReady.fill(false);
            _MoveOnButton->Disabled = !MultiPlayer()->IsHost && !MultiPlayer()->HasCampaignObjectiveResults();
        }

        // Co-op fix: an abort (result 3: no skill-ups, no campaign advance) is a lost mission too; the original's
        // "< 3" left its move-on label saying "mission successful" while the Betty line (< 4) and the rest of the card
        // already treat it as failed. The single-player campaign keeps the original's label.
        const bool coopCampaign = MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign;

        if (ScenarioResult < 3 || (coopCampaign && ScenarioResult == 3))
        {
            _MoveOnPort->Destroy();
            _MoveOnPort->Init(const_cast<char*>("mr_mf00.tga"));
            _MoveOnButton->SetUpPicture(const_cast<char*>("mr_mf01.tga"));
            _MoveOnButton->SetDownPicture(const_cast<char*>("mr_mf02.tga"));
        }
    }
    else
    {
        _MoveOnPort->Destroy();
        _MoveOnPort->Init(
            const_cast<char*>(HomeSideLost(ScenarioResult, HomeTeam()->Alignment) ? "mr_mf00.tga" : "mrm_ms00.tga"));
    }

    // (The original copied the label onto the window here and freed it; Draw shows it.)
    _MoveOnButton->Draw();
    const MCScenario& scenario = *Scenario();

    if (IsCampaignSummary())
    {
        if (const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
            multiplayer != nullptr && multiplayer->CooperativeCampaign && multiplayer->IsHost)
        {
            multiplayer->SendCampaignCrateSalvageSnapshot();
        }

        _Results = MultiPlayer() == nullptr ? GatherSinglePlayerResults(scenario, ScenarioResult)
                                            : GatherCooperativeCampaignResults(scenario, ScenarioResult);
        if (const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
            multiplayer != nullptr && multiplayer->CooperativeCampaign)
        {
            if (multiplayer->IsHost)
            {
                const int32_t result = multiplayer->SendCampaignObjectiveResults(_Results.ResourcePointsEarned);
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCMissionResults: final objective snapshot send result={} earnedRP={}", result,
                    _Results.ResourcePointsEarned));
            }
            else if (multiplayer->HasCampaignObjectiveResults())
            {
                ApplyCampaignResultsSnapshot(multiplayer->CampaignObjectiveResourcePointsEarned());
            }
        }
        _PilotIcons.clear();
        _PilotIcons.resize(_Results.Pilots.size());
        _PilotGunneryDrawStates.clear();
        _PilotGunneryDrawStates.resize(_Results.Pilots.size());
        _ShownResourcePoints = -1;

        // Borrow the tactical map's text box for the debriefing.
        const std::shared_ptr<MCTacticalMap> tacMap = TacticalMap();
        if (const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
            multiplayer != nullptr && multiplayer->CooperativeCampaign)
        {
            // The list's text was last built when the salvage page was open or a mech was added; a critical hit
            // since (a sensor lost, a weapon lost) is not in it. Rebuild it so the screen shows what is salvaged.
            tacMap->UpdateSalvage();
            const std::vector<std::shared_ptr<MCGameObject>> salvage = tacMap->Salvage.Pins();
            std::string entries;
            size_t listed = 0;
            for (const std::shared_ptr<MCGameObject>& object : salvage)
            {
                if (object == nullptr)
                {
                    continue;
                }

                if (!entries.empty())
                {
                    entries += ',';
                }
                ++listed;
                entries += std::format("{}:{}:{}", object->PartId, static_cast<int32_t>(object->ObjectClass),
                                       static_cast<int32_t>(object->Status));
            }

            // The lines the list shows now (each is its colour byte, the text and a newline).
            _SalvageLines.clear();
            const std::string& buffer = tacMap->SalvageText->TextBuffer;
            for (size_t at = 0; at < buffer.size();)
            {
                const size_t end = buffer.find('\n', at + 1);
                if (end == std::string::npos)
                {
                    break;
                }

                _SalvageLines.emplace_back(buffer.substr(at + 1, end - at - 1), static_cast<uint8_t>(buffer[at]));
                at = end + 1;
            }

            LogCooperativeCampaignDiagnostic(std::format(
                "MCMissionResults: salvage snapshot host={} listed={} entries=[{}] textBytes={} textLines={}",
                multiplayer->IsHost, listed, entries, buffer.size(), _SalvageLines.size()));
        }

        tacMap->RemoveChild(*tacMap->SalvageText);
        const std::shared_ptr<MCGuiScrollTextObject> text = tacMap->SalvageText;
        _TextObject = text;
        AddChild(text);
        text->MoveTo(10, 0x15b, false);
        text->Resize(0xc4, 0x59);
        text->ShowGuiWindow(false);

        SoundSystem()->PlayBettySample(ScenarioResult < 4 ? 0xb : 0x12);
    }
    else
    {
        if (IsMPlayerGame != 0 && !MultiPlayer()->CooperativeCampaign)
        {
            GuiSystem().AddTimer(weak_from_this(), TimeoutTimer, 90000, 0, 0, false);
        }

        _Results = MultiPlayer()->CooperativeCampaign ? GatherCooperativeCampaignResults(scenario, ScenarioResult)
                                                      : GatherMultiplayerResults(scenario);

        // (The original drew the summary, the home side's pilots and the objectives into the window's picture here;
        // Draw shows them each frame from what is kept below.)
        // Port fix: MCX.EXE reads the best pilot without checking there is one.
        if (!_Results.Pilots.empty())
        {
            _BestPilotIcon = TakeIconPicture(*_Results.Pilots[0].Warrior.lock());
        }

        _PilotIcons.clear();

        for (const MCMissionPilotResult& pilot : _Results.Pilots)
        {
            const std::shared_ptr<MCMechWarrior> warrior = pilot.Warrior.lock();
            _PilotIcons.push_back(warrior != nullptr ? TakeIconPicture(*warrior) : nullptr);
        }

        const int32_t seconds = static_cast<int32_t>(std::fmod(static_cast<double>(ActualTime), 60.0));
        _TimeText = std::format("{:02}:{:02}", static_cast<int32_t>(ActualTime) / 60, seconds);

        // The commanders by kills.
        _CommanderLines.clear();

        for (int32_t i = 0; i < static_cast<int32_t>(_Results.Commanders.size()); i++)
        {
            const MCMissionCommanderScore& score = _Results.Commanders[static_cast<size_t>(i)];
            auto player = score.Score < 0 ? nullptr : MultiPlayer()->SessionManager->GetPlayerNumber(score.CommanderId);

            if (player != nullptr)
            {
                _CommanderLines.push_back({i + 1, player->Name, score.Score});
            }
        }

        if (!MultiPlayer()->CooperativeCampaign)
        {
            ShowMPPilots(true);
        }
        SoundSystem()->PlayBettySample(HomeSideLost(ScenarioResult, HomeTeam()->Alignment) ? 0xb : 0x12);
    }

    if (MultiPlayer() != nullptr && MultiPlayer()->SessionManager != nullptr && Mission()->EndScenarioRequested != 0 &&
        !MultiPlayer()->CooperativeCampaign)
    {
        MultiPlayer()->LeaveSession();
        MultiPlayer()->InMission = true;
    }
    else if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
    {
        // The co-op party returns to Logistics together after the campaign debrief; keep the session for the next
        // ready-up and mission instead of leaving it like a one-off multiplayer match.
        MultiPlayer()->InMission = false;
    }

    SomethingOnFire = 0;
    _ScenarioEnded = false;
    return 0;
}

void MCMissionResultsScreen::ApplyCampaignResultsSnapshot(int32_t resourcePointsEarned)
{
    _Results.ResourcePointsEarned = std::max(resourcePointsEarned, 0);
    _ShownResourcePoints = -1;
    _MoveOnButton->Disabled = false;
}
