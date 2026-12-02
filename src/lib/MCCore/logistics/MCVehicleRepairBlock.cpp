#include "stdafx.h"
#include "logistics/MCVehicleRepairBlock.h"
#include "gui/MCGuiEvent.h"
#include "gui/MCGuiFont.h"
#include "gui/MCGuiGlobals.h"
#include "gui/MCScrollPane.h"
#include "lib/MCFatal.h"
#include "logistics/MCMechBriefBlock.h"
#include "logistics/MCDragIcon.h"
#include "logistics/MCLogRows.h"
#include "logistics/MCPurchaseScreen.h"
#include "logistics/MCRepairScreen.h"
#include "logistics/MCTicker.h"
#include "logistics/MCUnitLimits.h"
#include "logistics/MCVehicleInventoryBlock.h"
#include "main/MCCoopDiagnostics.h"
#include "main/MCLogistics.h"
#include "main/MCLogWarrior.h"
#include "main/MCLogisticsShared.h"
#include "main/MCGameStrings.h"
#include "network/MCMultiPlayer.h"
#include "object/MCMasterComponent.h"
#include "vfx/MCVfxFunctions.h"

namespace
{
    /// <summary>The width of the mech row's left part (pilot panel) copied onto a pilot-required vehicle's row.</summary>
    constexpr int32_t PilotPanelWidth = 128;

    /// <summary>Where the Repair All button sits in a vehicle's row: at the left of the damage diagram, in the grid.</summary>
    constexpr int32_t RepairButtonX = 0xe6;
    constexpr int32_t RepairButtonY = 0x30;

    /// <summary>The Repair All button's art: the mech row's enabled (lsrupm02) and greyed (lsrupm07) pictures.</summary>
    std::shared_ptr<MCLogPort> RepairButtonArt(bool enabled)
    {
        return GlobalLog()->RepairPorts[enabled ? 3 : 5];
    }

    /// <summary>What a vehicle row of the repair screen is doing with the mouse (one mouse: shared by every row).</summary>
    struct MCVehicleDrag
    {
        /// <summary>The vehicle is dragged with the left button held.</summary>
        bool LeftDrag = false;
        /// <summary>Set by a right-button press, cleared by the release.</summary>
        bool RightHeld = false;
        /// <summary>The vehicle is picked up.</summary>
        bool Vehicle = false;
        /// <summary>The drag icon's position.</summary>
        int32_t X = 0;
        int32_t Y = 0;
    };

    MCVehicleDrag Drag;

    MCRepairScreen& RepairScreen()
    {
        return *GlobalLog()->RepairScreen;
    }

    void DrawLine(const MCPane& pane, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint8_t color)
    {
        VfxLineDraw(pane, x0, y0, x1, y1, color);
    }
}

MCVehicleRepairBlock::~MCVehicleRepairBlock()
{
    MCVehicleRepairBlock::Destroy();
}

auto MCVehicleRepairBlock::Init(std::shared_ptr<MCLogVehicle> logVehicle) -> void
{
    _Vehicle = logVehicle;
    MCLogObject::InitWithoutPort(0, 0, 0x19a, 0x70);
}

auto MCVehicleRepairBlock::Destroy() -> void
{
    MCLogObject::Destroy();
}

auto MCVehicleRepairBlock::LeaveForce() const -> void
{
    const int32_t vehicleSlot = SlotIndex - GlobalLog()->ForceMechList->GetMechCount();

    for (auto& lance : GlobalLog()->DeploySlots)
    {
        for (auto& slot : lance)
        {
            if (slot.Vehicle < 0)
            {
                continue;
            }

            if (slot.Vehicle == vehicleSlot)
            {
                Assert(Vehicle() != nullptr, 0, "Vehicle is NULL");
                const std::shared_ptr<MCMechBriefBlock> brief = Vehicle()->BriefBlock;
                Assert(brief != nullptr, 0, "vehicleBrief is NULL");

                if (!brief->Parent.expired())
                {
                    brief->ParentObject()->RemoveChild(*brief);
                }

                brief->ShowGuiWindow(false);
                slot.Vehicle = -1;

                // Port fix (co-op): the other players' screens still show the vehicle in its drop slot; a mech that
                // leaves the force takes its slot back on every client (MCMechRepairBlock::UndeployMech), and so
                // does a vehicle. Without it the guests keep a deployed ghost the host no longer has.
                if (MultiPlayer() != nullptr)
                {
                    GlobalLog()->SendRemoveForceMessage(static_cast<int32_t>(&lance - std::data(GlobalLog()->DeploySlots)),
                                                        static_cast<int32_t>(&slot - std::data(lance)));
                }
            }
            else
            {
                // Port fix: only the deployed vehicles after the one leaving move up a row, as the mechs' slots do. The
                // original moved every other one up, even those before it, so the first drop slots' vehicles were
                // taken for the wrong units (or for none, and the slot looked free to the next deployment). In a co-op
                // campaign none moves here: ReorderVehicles (below) points the slots at their units again by identity
                // (see MCDropSlotIndexAfterLeaving).
                slot.Vehicle = MCDropSlotIndexAfterLeaving(slot.Vehicle, vehicleSlot,
                                                           MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign);
            }
        }
    }

    std::shared_ptr<MCLogVehicle> leaving = Vehicle();

    // The vehicle gives its campaign pilot back to the roster before it leaves the force.
    if (leaving->PilotIndex >= 0)
    {
        GlobalLog()->ReleaseVehiclePilot(GlobalLog()->ForceVehicleList->GetVehicleIndex(leaving));
        RepairScreen().CreatePilotInvBlock();
        RepairScreen().SetUpPilotInv(true, true);
    }

    leaving->Deployed = false;
    leaving->Assigned = false;

    if (leaving == RepairScreen().SelectedVehicle())
    {
        RepairScreen().ClearSelectedVehicle();
    }

    GlobalLog()->ReorderVehicles();
    MCVehicleRepairBlock& block = *leaving->RepairBlock;

    if (!block.Parent.expired())
    {
        block.ParentObject()->RemoveChild(block);
    }

    RepairScreen().RemoveVehicleFromList(*leaving);
    MCRepairScreen::CreateVhclInvBlock();
    RepairScreen().SetUpVhclInv(true, true);
    if (!GlobalLog()->SyncCooperativeVehicleForceAssignment(*leaving, false))
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: failed to synchronize vehicle force-to-reserve move stableId={} profile={}",
            leaving->CooperativeMechID, leaving->FileName));
    }
}

auto MCVehicleRepairBlock::HandleEvent(MCGuiEvent& event) -> void
{
    const std::shared_ptr<MCLogVehicle> ownedVehicle = Vehicle();
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    const bool hostCampaign = multiplayer != nullptr && multiplayer->CooperativeCampaign && multiplayer->IsHost;

    // The host reassigns a vehicle's owner with Shift+right-click, exactly as for mechs (see MCMechRepairBlock). It
    // runs before the edit gate: editing is limited to the assigned player, but assigning is the host's job whoever
    // currently owns the vehicle.
    static bool swallowRightUpAfterCycle = false;
    if (hostCampaign && ownedVehicle != nullptr && GlobalLog()->CurrentScreen() != GlobalLog()->PurchaseScreen)
    {
        if (event.Type == MCGuiEventType::RightButtonUp && swallowRightUpAfterCycle)
        {
            // The button-up of an ownership click must not also drop or pick up anything.
            swallowRightUpAfterCycle = false;
            return;
        }

        if (event.Type == MCGuiEventType::RightButtonDown)
        {
            swallowRightUpAfterCycle = false;
        }

        if (event.Type == MCGuiEventType::RightButtonDown && event.ShiftKey != 0)
        {
            const uint32_t previousOwner = ownedVehicle->CooperativeOwnerID;
            const bool reassigned = GlobalLog()->CycleCooperativeUnitOwner(*ownedVehicle);
            swallowRightUpAfterCycle = true;
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: Mech Bay shift-right-click vehicle assignment profile={} owner={} -> {} result={}",
                ownedVehicle->FileName, previousOwner, ownedVehicle->CooperativeOwnerID,
                reassigned ? "applied" : "rejected"));
            return;
        }
    }

    if (ownedVehicle != nullptr && !GlobalLog()->CanEditCooperativeUnit(*ownedVehicle))
    {
        // Port (co-op diagnostic): this also swallows the drop of a vehicle in hand (MCLogReadOnlyRowIgnoredDragClick).
        MCLogReadOnlyRowIgnoredDragClick(*this, event, "Mech Bay vehicle", ownedVehicle->FileName,
                                         ownedVehicle->CooperativeOwnerID);
        return;
    }

    if (GlobalLog()->CurrentScreen() == GlobalLog()->PurchaseScreen)
    {
        return;
    }

    if (!Parent.expired() && !Drag.LeftDrag && !Drag.RightHeld && (event.Type == 8 || event.Type == 9))
    {
        ParentObject()->HandleEvent(event);
        return;
    }

    const int32_t eventType = event.Type;

    switch (eventType)
    {
        case 1:
        {
            if (Drag.RightHeld)
            {
                return;
            }

            [[fallthrough]];
        }
        case 3:
        {
            if (Drag.LeftDrag)
            {
                break;
            }

            if (RepairScreen().SelectedVehicle() != Vehicle())
            {
                RepairScreen().SelectVehicle(Vehicle());
                return;
            }

            // The Repair All button of the selected vehicle (co-op campaign: its damage persists between missions).
            if (GlobalLog()->CampaignVehiclesNeedPilots() && Vehicle()->NeedsRepair())
            {
                if (const std::shared_ptr<MCLogPort> art = RepairButtonArt(true); art != nullptr)
                {
                    const int32_t localX = event.X - GlobalX();
                    const int32_t localY = event.Y - GlobalY();

                    if (localX >= RepairButtonX && localX < RepairButtonX + art->Width() && localY >= RepairButtonY &&
                        localY < RepairButtonY + art->Height())
                    {
                        RepairAll();
                        return;
                    }
                }
            }

            // A click (either button) on the pilot's portrait of the selected vehicle gives the pilot back to the
            // roster, as it does on a mech's row; it must not fall through to picking the vehicle up, which sends the
            // whole vehicle back to the reserve.
            if ((eventType == 1 || eventType == 3) && GlobalLog()->CampaignVehiclesNeedPilots() &&
                Vehicle()->RequiresCampaignPilot() && Vehicle()->PilotIndex >= 0)
            {
                const int32_t localX = event.X - GlobalX();
                const int32_t localY = event.Y - GlobalY();

                if (localX >= 6 && localX < 0x2a && localY >= 0x26 && localY < 0x5a)
                {
                    GlobalLog()->ReleaseVehiclePilot(GlobalLog()->ForceVehicleList->GetVehicleIndex(Vehicle()), true);
                    RepairScreen().CreatePilotInvBlock();
                    RepairScreen().SetUpPilotInv(true, true);
                    PlayLogSound(0x34);
                    return;
                }
            }

            if (!OnRow(*this, event))
            {
                PlayLogSound(0x33);
                return;
            }

            // Pick up the vehicle.
            PlayLogSound(0x35);
            GuiSystem().SetCursorVisible(false);
            GuiSystem().Grab(weak_from_this());
            Drag.Vehicle = true;
            (eventType == 1 ? Drag.LeftDrag : Drag.RightHeld) = true;
            Drag.Y = event.Y - 0xf;
            Drag.X = event.X - 0xf;
            std::shared_ptr<MCDragIcon> icon = MCDragIcon::Create();
            icon->Begin(Drag.X, Drag.Y, 0x1e, 0x1e, [this](MCLogPort& surface) { OnBeginDrag(surface); });
            icon->ShowOn(RepairScreen(), Drag.X, Drag.Y);
            return;
        }

        case 4:
        {
            if (Drag.RightHeld)
            {
                return;
            }

            [[fallthrough]];
        }
        case 6:
        {
            if (Drag.LeftDrag && eventType == 6)
            {
                return;
            }

            Drag.RightHeld = false;

            if (GuiSystem().GrabbedObject() == nullptr)
            {
                return;
            }

            GuiSystem().SetCursorVisible(true);
            PlayLogSound(0x34);
            GuiSystem().Release();
            Drag.LeftDrag = false;
            MCDragIcon::Remove();
            const bool onInventory = eventType == 6 || OverPaneInside(*(RepairScreen().InventoryPane), event);

            if (Drag.Vehicle)
            {
                // Dropped on the inventory, the vehicle leaves the force.
                Drag.Vehicle = false;

                if (onInventory)
                {
                    LeaveForce();
                }

                return;
            }

            // Original behaviour: the pilot drop of the mech rows, though vehicles take no pilots (the original's pilot
            // was never set, so only this inventory branch can run, shifting from pilot -1).
            if (onInventory)
            {
                GlobalLog()->ReorderWarriors();
                RepairScreen().CreatePilotInvBlock();
                RepairScreen().SetUpPilotInv(true, true);
                GlobalLog()->ShiftPilots(-1, -1);
            }
            break;
        }

        case 7:
        {
            if (Drag.LeftDrag)
            {
                Drag.Y = event.Y - 0xf;
                Drag.X = event.X - 0xf;
                MCDragIcon::Current()->MoveTo(Drag.X, Drag.Y, false);
            }

            if (event.Key == 0)
            {
                GlobalLog()->Ticker->SetString(LoadGameString(0x34, 0xfe));
            }
            break;
        }

        default:
            break;
    }
}

auto MCVehicleRepairBlock::RepairAll() -> void
{
    const std::shared_ptr<MCLogVehicle> vehicle = Vehicle();

    if (vehicle == nullptr || !vehicle->NeedsRepair())
    {
        return;
    }

    PlayLogSound(0x35);
    const int32_t walletBefore = ResourcePoints;
    const bool shortOfPoints =
        vehicle->RepairWithin(ResourcePoints, GlobalLog()->InternalCost, GlobalLog()->ArmorCost);
    GlobalLog()->SyncCooperativeUnitProfile(*vehicle);
    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: vehicle repair all stableId={} profile={} cost={} wallet={} stillDamaged={} short={}",
        vehicle->CooperativeMechID, vehicle->FileName, walletBefore - ResourcePoints, ResourcePoints,
        vehicle->NeedsRepair(), shortOfPoints));

    if (shortOfPoints)
    {
        GuiSystem().Release();
        Drag.LeftDrag = false;
        ShowLogMessage(0x57);
        PlayLogSound(0x33);
    }
}

auto MCVehicleRepairBlock::DrawDamageDiagram(MCLogPort& port) const -> void
{
    const std::shared_ptr<MCLogVehicle> vehicle = Vehicle();
    std::array<int32_t, 5> shade = {};

    for (size_t location = 0; location < shade.size(); ++location)
    {
        shade[location] =
            RepairShade(PercentLeft(vehicle->CurArmorPoints[location], vehicle->MaxArmorPoints[location]));
    }

    for (int32_t pass = 0; pass < 5; ++pass)
    {
        VfxShapeLookaside(ArmorShadeTable(pass));

        for (int32_t location = 0; location < 5; ++location)
        {
            if (shade[location] == pass)
            {
                VfxShapeTranslateDraw(port.Frame(), GlobalLog()->VehicleRepShapes[vehicle->NameIndex].Bytes(), location,
                                      0, 0);
            }
        }
    }
}

auto MCVehicleRepairBlock::DrawBackground(int32_t row, MCOptionalRef<MCLogPort> port) -> void
{
    if (row >= 0)
    {
        // The repair screen's rows are drawn each frame (DrawRow).
        return;
    }

    PaintRow(*port, 0, true, false);
}

auto MCVehicleRepairBlock::DrawRow(MCLogPort& port, int32_t top) -> void
{
    // Framed while selected (the original's frame stayed until the row was painted again).
    PaintRow(port, top, false, RepairScreen().SelectedVehicle() == Vehicle());
}

auto MCVehicleRepairBlock::OnBeginDrag(MCLogPort& surface) const -> void
{
    VfxPaneWipe(surface.Frame(), 0x10);

    for (int32_t location = 0; location < 5; ++location)
    {
        MCLogistics::DrawVehicleBodyLoc(*Vehicle(), location, surface, 2, 0);
    }
}

auto MCVehicleRepairBlock::PaintRow(MCLogPort& port, int32_t top, bool briefing, bool framed) -> void
{
    const std::shared_ptr<MCLogPort> rowArt = LogScreenArt(briefing ? "lsbbkv00.tga" : "lsrupv00.tga");

    if (rowArt == nullptr)
    {
        return;
    }

    MCLogBlockPort back(port.Frame(), 0, top, rowArt->Width(), rowArt->Height(), true);
    VfxPaneCopy(rowArt->Frame(), 0, 0, back.Frame(), 0, 0, -1);

    // A vehicle that needs a campaign pilot has the mech row's pilot panel (portrait, callsign, rank, skills) in place
    // of the speed and type texts; the payload list and the diagram keep their places. Exempt vehicles are as before.
    // The briefing's panel for the selected unit has it too (the same left strip as the mech's briefing panel).
    const bool pilotPanel = GlobalLog()->CampaignVehiclesNeedPilots() && Vehicle()->RequiresCampaignPilot();
    const std::shared_ptr<MCLogPort> panelArt = briefing ? LogScreenArt("lsbbkm00.tga") : GlobalLog()->RepairBackPort;

    if (pilotPanel && panelArt != nullptr)
    {
        MCPane left = panelArt->Frame();
        left.X1 = left.X0 + PilotPanelWidth - 1;
        VfxPaneCopy(left, 0, 0, back.Frame(), 0, 0, -1);
    }

    CopyArt(back, 5, 4, std::format("lscflv{:02}.tga", Vehicle()->NameIndex));
    const int32_t diagramX = briefing ? 0x124 : 0x11d;

    // The damage diagram, drawn over a copy of the vehicle's mask.
    if (const std::shared_ptr<MCLogPort> maskArt = LogScreenArt(std::format("vmask{:02}.tga", Vehicle()->NameIndex)))
    {
        MCLogBlockPort mask(back.Frame(), diagramX, 8, maskArt->Width(), maskArt->Height(), true);
        VfxPaneCopy(maskArt->Frame(), 0, 0, mask.Frame(), 0, 0, -1);
        DrawDamageDiagram(mask);
    }

    SetBar(back, diagramX);
    // The equipment and weapons, one "count name" line each.
    MCInventoryList& inventory = *Vehicle()->Inventory;
    int32_t line = 0;

    for (int32_t index = 0; index < inventory.NumItems(); ++index)
    {
        MCComponentForm form = MasterComponentList[inventory.GetMasterIDFromIndex(index)].Form;

        if (IsEquipment(form) || IsWeapon(form) || form == MCComponentForm::Weapon)
        {
            std::shared_ptr<MCLogInventoryItem> item = inventory.GetItemInfo(index);
            WriteText(*GreenFont, back, 0x8e, (GreenFont->Height() + 1) * line + 0x16,
                      std::format("{} {}", item->Count, item->Name));
            ++line;
        }
    }

    // Co-op campaign, a vehicle with a pilot panel (not the briefing's copy): the mech row's battle rating gauge (the
    // capsule with the lightning bolt), with the pilot's fit for the vehicle's weight class on it.
    if (pilotPanel && !briefing)
    {
        Vehicle()->CalcBR();
        Vehicle()->CalcPilotModifier();
        DrawBattleRatingGauge(back, Vehicle()->BattleRating, Vehicle()->PilotModifier);
    }

    // Co-op campaign: whether the vehicle needs a campaign pilot, under its payload as on the shop card.
    if (!briefing && GlobalLog()->CampaignVehiclesNeedPilots())
    {
        DrawVehiclePilotLine(back, 0x8e, (GreenFont->Height() + 1) * line + 0x19, Vehicle()->RequiresCampaignPilot(),
                             MCLogVehicle::IsSupplyTruckChassis(Vehicle()->Chassis));
    }

    const std::string& weightClass = Vehicle()->InventoryBlock->WeightClassText;
    WriteText(*BlueFont, back, 6, 0x11,
              MCFormatPrintf(LoadGameString(0x53, 0xfe).c_str(), static_cast<double>(Vehicle()->CurTonnage),
                             weightClass.c_str()));
    if (pilotPanel)
    {
        PaintPilot(back, 0);
    }
    else
    {
        WriteText(*YellowDropFont, back, 6, 0x29, std::format("{} m/s", Vehicle()->MaxMoveSpeed));
        WriteText(*YellowDropFont, back, 6, 0x3b, weightClass);
    }

    if (briefing)
    {
        return;
    }

    // The Repair All button, lit when the vehicle is damaged (co-op campaign: its damage persists between missions).
    if (GlobalLog()->CampaignVehiclesNeedPilots())
    {
        if (const std::shared_ptr<MCLogPort> button = RepairButtonArt(Vehicle()->NeedsRepair()); button != nullptr)
        {
            button->CopyTo(back.Frame(), RepairButtonX, RepairButtonY, true);
        }
    }

    const bool cooperative = MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign;
    const bool readOnlyOwner = cooperative && !GlobalLog()->CanEditCooperativeUnit(*Vehicle());

    if (framed)
    {
        // The selected vehicle's frame.
        DrawLine(back.Frame(), 1, 0, Width(), 0, 0xf2);
        DrawLine(back.Frame(), 1, 0, 1, Height() - 3, 0xf2);
        DrawLine(back.Frame(), 1, Height() - 3, Width(), Height() - 3, 0xf2);
        DrawLine(back.Frame(), Width(), 0, Width(), Height() - 3, 0xf2);
    }

    // Shadowed unless it is the selected row and the local player may edit it, as the mech rows are.
    if (!framed || readOnlyOwner)
    {
        MCLogistics::Darken(0, LogisticFadetable(), back);
    }

    if (cooperative)
    {
        // The owner's coloured outline and number, drawn after the shadowing so they stay legible.
        DrawCooperativeOwnerMarker(back.Frame(), 0, 0, rowArt->Width(), rowArt->Height(), Vehicle()->CooperativeOwnerSlot,
                                   0xd8, 1);
    }
}

auto MCVehicleRepairBlock::PaintPilot(MCLogPort& port, int32_t top) const -> void
{
    const std::shared_ptr<MCLogVehicle> vehicle = Vehicle();
    std::shared_ptr<MCLogWarrior> warrior;

    if (vehicle == nullptr || vehicle->PilotIndex < 0 ||
        GlobalLog()->AssignedWarriorList->GetWarriorInfo(vehicle->PilotIndex, warrior) != 0 || warrior == nullptr)
    {
        return;
    }

    // As the mech row's pilot panel (MCMechRepairBlock::PaintPilot), at the same places.
    if (const std::shared_ptr<MCLogPort> portrait = LogScreenArt(warrior->Picture))
    {
        portrait->CopyTo(port.Frame(), 6, top + 0x26, true);
    }

    WriteText(*YellowDropFont, port, 0x2d, top + 0x2a, warrior->Callsign);

    if (warrior->Rank >= 0 && warrior->Rank <= 3)
    {
        WriteText(*YellowDropFont, port, 0x2d, top + 0x3c,
                  LoadGameString(0x70 + static_cast<uint32_t>(warrior->Rank), 0xfe));
    }

    MCLogistics::DrawPilotSkillBar(*warrior, 3, 0x2e, top + 0x4a, 0, 0x36, WinHeight, port);
    MCLogistics::DrawPilotSkillBar(*warrior, 0, 0x2e, top + 0x53, 0, 0x36, WinHeight, port);
    MCLogistics::DrawPilotSkillBar(*warrior, 1, 0x2e, top + 0x5c, 0, 0x36, WinHeight, port);
    MCLogistics::DrawPilotSkillBar(*warrior, 2, 0x2e, top + 0x65, 0, 0x36, WinHeight, port);

    // One 2x2 pip per point of health.
    int32_t xPos = 0xc;

    for (auto pips = static_cast<int32_t>(warrior->Health); pips > 0; --pips)
    {
        AGPixelWrite(port.Frame(), xPos, top + 0x22, 0xcf);
        AGPixelWrite(port.Frame(), xPos + 1, top + 0x22, 0xcf);
        AGPixelWrite(port.Frame(), xPos + 1, top + 0x23, 0xee);
        AGPixelWrite(port.Frame(), xPos, top + 0x23, 0xcf);
        xPos += 3;
    }
}

auto MCVehicleRepairBlock::SetBar(MCLogPort& port, int32_t xPos) const -> void
{
    const std::shared_ptr<MCLogVehicle> vehicle = Vehicle();
    // The firepower left (1 without weapons), times each location's armor (at least 40% each).
    double working = 0.0;
    double total = 0.0;
    double firepower = 1.0;

    if (!vehicle->Inventory->Items.empty())
    {
        for (const std::shared_ptr<MCLogInventoryItem>& item : vehicle->Inventory->Items)
        {
            const MCMasterComponent& component = MasterComponentList[item->MasterID];

            if (!IsWeapon(component.Form) || item->Stats.empty())
            {
                continue;
            }

            int16_t value = WeaponWorth(component);

            for (const std::shared_ptr<MCLogInventoryStat>& stat : item->Stats)
            {
                if (stat->Hits == 0)
                {
                    working += value;
                }

                total += value;
            }
        }

        if (total != 0.0)
        {
            firepower = working / total;
        }
    }

    auto armorFactor = [&vehicle](int32_t location)
    { return static_cast<double>(vehicle->CurArmorPoints[location]) / vehicle->MaxArmorPoints[location] * 0.6 + 0.4; };

    double last = 1.0;

    if (static_cast<float>(vehicle->MaxArmorPoints[4]) != 0.0f)
    {
        last = armorFactor(4);
    }

    double status = last * armorFactor(3) * armorFactor(2) * armorFactor(1) * armorFactor(0) * firepower;
    uint8_t color;

    if (!(status >= 0.5))
    {
        color = status > 0.2 ? 0xf2 : 0xef;
    }
    else
    {
        color = 0xb;
    }

    auto end = static_cast<int32_t>(status * 74.0 + xPos);

    for (int32_t y = 2; y <= 5; ++y)
    {
        DrawLine(port.Frame(), xPos, y, end, y, color);
    }
}
