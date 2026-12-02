#include "stdafx.h"
#include "logistics/MCPilotInventoryBlock.h"
#include "gui/MCGuiEvent.h"
#include "gui/MCGuiFont.h"
#include "gui/MCGuiGlobals.h"
#include "gui/MCScrollPane.h"
#include "main/MCGamePaths.h"
#include "logistics/MCLogRows.h"
#include "logistics/MCMechRepairBlock.h"
#include "logistics/MCPurPilotList.h"
#include "logistics/MCPurchaseDlg.h"
#include "logistics/MCPurchaseScreen.h"
#include "logistics/MCRepairScreen.h"
#include "logistics/MCTicker.h"
#include "logistics/MCUnitLimits.h"
#include "main/MCLogistics.h"
#include "main/MCCoopDiagnostics.h"
#include "network/MCMultiPlayerMessages.h"
#include "main/MCGameStrings.h"
#include "sound/MCSoundSystem.h"
#include "vfx/MCVfxFunctions.h"

namespace
{
    /// <summary>The pilot rows' drag.</summary>
    MCDragState PilotDrag;

    /// <summary>
    /// The row the next <see cref="MCPilotInventoryBlock::Init"/> takes. Never reset: the inventory screen renumbers the
    /// rows itself.
    /// </summary>
    int32_t NextPilotRow = 0;

    /// <summary>The rank name (string table 0x70..0x73); empty for a rank out of range.</summary>
    /// <remarks>Port fix: an out-of-range rank leaves the text empty (the original kept whatever was in the buffer).</remarks>
    std::string RankName(int32_t rank)
    {
        if (rank < 0 || rank > 3)
        {
            return {};
        }

        return LoadGameString(0x70 + static_cast<uint32_t>(rank), 0xfe);
    }

    /// <summary>
    /// Port (co-op): the pilot row was picked up or dropped after another player's change had already put the pilot in
    /// a unit (the list on screen was stale, or the change landed while the pilot was in hand). Nothing is shifted or
    /// assigned; the list is rebuilt and the refusal sounds (in play, 2026-11-20).
    /// </summary>
    /// <summary>Port (co-op): whether <paramref name="warrior"/> crews a force mech or vehicle.</summary>
    bool CrewsUnit(const std::shared_ptr<MCLogWarrior>& warrior)
    {
        const int32_t index = GlobalLog()->AssignedWarriorList->GetWarriorIndex(warrior);
        return index >= 0 && GlobalLog()->PilotInOtherUnit(index, nullptr);
    }

    void RefuseTakenPilot(MCLogInvScreen& screen, const MCLogWarrior& warrior, std::string_view when)
    {
        LogCooperativeCampaignDiagnostic(
            std::format("MCLogistics: pilot {} already taken by another player's change; {} refused", warrior.Callsign,
                        when));
        screen.CreatePilotInvBlock();
        screen.SetUpPilotInv(false, true);
        GlobalLog()->Ticker->SetString("That pilot was just given to another unit.");
        PlayLogSound(0x33);
    }
}

auto MCPilotInventoryBlock::DragActive() -> bool
{
    return !PilotDrag.Idle();
}

MCPilotInventoryBlock::~MCPilotInventoryBlock()
{
    MCPilotInventoryBlock::Destroy();
}

auto MCPilotInventoryBlock::Init(std::shared_ptr<MCLogWarrior> logWarrior) -> void
{
    _Mech.reset();
    _Vehicle.reset();
    _Warrior = logWarrior;
    InitRow();
    ListIndex = NextPilotRow;
    ++NextPilotRow;
    PortraitPort = std::make_shared<MCLogPort>();
    PortraitPort->Load(std::format("{}logart\\{}", ArtPath, Warrior()->Picture));
}

auto MCPilotInventoryBlock::Destroy() -> void
{
    _Warrior.reset();
    PortraitPort.reset();
    MCInventoryBlock::Destroy();
}

auto MCPilotInventoryBlock::Draw() -> void
{
    if (!Enabled)
    {
        DrawDisabled();
    }
}

auto MCPilotInventoryBlock::DrawBackground() -> void
{
    // On the repair screen a pilot can only go to the selected mech, and only when it has none.
    GreyedOut = false;

    if (OnRepairScreen())
    {
        std::shared_ptr<MCLogMech> selected = GlobalLog()->RepairScreen->SelectedMech();
        GreyedOut = selected == nullptr || selected->PilotIndex >= 0;

        // With no mech selected, a selected vehicle that needs a pilot and has none takes it.
        if (selected == nullptr)
        {
            const std::shared_ptr<MCLogVehicle> vehicle = GlobalLog()->RepairScreen->SelectedVehicle();
            GreyedOut = vehicle == nullptr || !GlobalLog()->CampaignVehiclesNeedPilots() ||
                        !vehicle->RequiresCampaignPilot() || vehicle->PilotIndex >= 0;
        }
    }

    MoveTo(0, WinHeight * ListIndex, false);
}

auto MCPilotInventoryBlock::DrawRow(MCLogPort& port, int32_t top) -> void
{
    std::shared_ptr<MCLogBlockPort> row = RowPicture(*GlobalLog()->InvBlockPort, port, top, true);
    PortraitPort->CopyTo(row->Frame(), 3, 2, true);
    WriteText(*YellowDropFont, *row, 0x26, 7, Warrior()->Callsign);
    WriteText(*BlueDropFont, *row, 0x26, 0x15,
              std::format("{} {}", RankName(Warrior()->Rank), LoadGameString(0x287, 0xfe)));

    if (GreyedOut)
    {
        MCLogistics::Darken(0, LogisticFadetable(), *row);
    }
}

auto MCPilotInventoryBlock::DrawInfo(MCLogPort& port) -> void
{
    const std::shared_ptr<MCLogWarrior> warrior = Warrior();
    MCLogistics::DrawPilotSkillBar(*warrior, 3, 0x56, 0x192, 0, 0x36, WinHeight, port);
    MCLogistics::DrawPilotSkillBar(*warrior, 0, 0x56, 0x19b, 0, 0x36, WinHeight, port);
    MCLogistics::DrawPilotSkillBar(*warrior, 1, 0x56, 0x1a4, 0, 0x36, WinHeight, port);
    MCLogistics::DrawPilotSkillBar(*warrior, 2, 0x56, 0x1ad, 0, 0x36, WinHeight, port);
    PortraitPort->CopyTo(port.Frame(), 9, 0x196, true);
    WriteText(*YellowDropFont, port, 0x9c, 0x19a, RankName(warrior->Rank));
    // One pip per point of health left.
    int32_t x = 0xf;

    for (int32_t pip = 0; static_cast<float>(pip) < warrior->Health; ++pip, x += 3)
    {
        AGPixelWrite(port.Frame(), x, 0x192, 0xcf);
        AGPixelWrite(port.Frame(), x + 1, 0x192, 0xcf);
        AGPixelWrite(port.Frame(), x + 1, 0x193, 0xee);
        AGPixelWrite(port.Frame(), x, 0x193, 0xcf);
    }

    DrawInfoDescription(port, 0xc3, 0x22, warrior->Description, 7, 0x1b8);
}

auto MCPilotInventoryBlock::OfferSale() -> void
{
    const std::shared_ptr<MCLogWarrior> warrior = Warrior();
    MCLogPort picture;
    picture.Load(std::format("{}logart\\{}", ArtPath, warrior->Picture));
    int32_t price = SalePrice(GlobalLog()->PilotCosts[warrior->Rank]);
    OpenPurchaseDialog(3, -price, 1, warrior->Callsign, LoadGameString(0x5f, 0xfe), picture,
                       [this](int32_t result, int32_t) { OnSellConfirmed(result); });
}

auto MCPilotInventoryBlock::OnSellConfirmed(int32_t result) const -> void
{
    std::shared_ptr<MCLogWarrior> warrior = Warrior();

    // In a co-op campaign only the host sells; a guest's sale is a cancel.
    if (!GlobalLog()->CanSellCooperatively())
    {
        result = 0;
    }

    if (CrewsUnit(warrior))
    {
        // Port (co-op): another player's change put the pilot in a unit while the sale dialog was open.
        RefuseTakenPilot(*GlobalLog()->PurchaseScreen, *warrior, "sale");
        return;
    }

    if (result == 0)
    {
        warrior->Assigned = false;
        GlobalLog()->ShiftPilots(warrior->InventoryBlock->ListIndex, -1);
        GlobalLog()->ReorderWarriors();
        GlobalLog()->PurchaseScreen->CreatePilotInvBlock();
        GlobalLog()->PurchaseScreen->SetUpPilotInv(false, true);
        return;
    }

    int32_t row = warrior->InventoryBlock->ListIndex;
    SoundSystem()->PlayPilotSpeech(warrior->PilotAudio, 2);
    warrior->Sold = true;
    GlobalLog()->PurPilotList->SetPilotStatus(warrior->DescIndex, MCPurPilotData::SoldBack);
    GlobalLog()->AssignedWarriorList->RemoveWarrior(static_cast<uint8_t>(warrior->Id));
    GlobalLog()->ShiftPilots(row, -1);
    GlobalLog()->ReorderWarriors();
    ResourcePoints -= GlobalLog()->PurchaseDialog->UnitCost;
    GlobalLog()->BroadcastCampaignSale(MCCampaignPurchaseKind::Pilot, 0, 0, 1, warrior->Callsign);
}

auto MCPilotInventoryBlock::BoardMech(MCLogMech& mech, int32_t row) const -> bool
{
    // Only the mech's assigned player boards a pilot. The caller puts the dragged pilot back in the inventory on a
    // refusal (BackToInventory plays the failure sound, 0x33, for a drop that is not on the inventory); returning here
    // alone would leave the pilot in the assigned list with no mech (lost from the pilot list).
    if (!GlobalLog()->CanEditCooperativeUnit(mech))
    {
        GlobalLog()->Ticker->SetString("Only the player this mech is assigned to can assign it a pilot.");
        return false;
    }

    MCPilotInventoryBlock& block = *Warrior()->InventoryBlock;
    int32_t pilotRow = block.ListIndex;
    GlobalLog()->SetPilot(row, pilotRow);

    if (mech.PilotIndex != pilotRow)
    {
        // Refused (the pilot is already in another unit): the caller puts it back.
        return false;
    }

    block._Mech = mech.SharedAs<MCLogMech>();
    mech.RepairBlock->DrawBR(std::nullopt);
    Screen()->CreatePilotInvBlock();
    Screen()->SetUpPilotInv(false, true);
    SoundSystem()->PlayPilotSpeech(Warrior()->PilotAudio, 2);
    return true;
}

auto MCPilotInventoryBlock::BoardVehicle(MCLogVehicle& vehicle, int32_t vehicleIndex) const -> bool
{
    if (!GlobalLog()->CampaignVehiclesNeedPilots() || !vehicle.RequiresCampaignPilot())
    {
        GlobalLog()->Ticker->SetString("This vehicle keeps its built-in crew.");
        return false;
    }

    if (!GlobalLog()->CanEditCooperativeUnit(vehicle))
    {
        GlobalLog()->Ticker->SetString("Only the player this vehicle is assigned to can assign it a pilot.");
        return false;
    }

    const int32_t pilotRow = Warrior()->InventoryBlock->ListIndex;
    GlobalLog()->SetVehiclePilot(vehicleIndex, pilotRow);

    if (vehicle.PilotIndex != pilotRow)
    {
        return false;
    }

    Screen()->CreatePilotInvBlock();
    Screen()->SetUpPilotInv(false, true);
    SoundSystem()->PlayPilotSpeech(Warrior()->PilotAudio, 2);
    return true;
}

auto MCPilotInventoryBlock::BackToInventory(MCGuiEvent& event) const -> void
{
    std::shared_ptr<MCLogInvScreen> screen = Screen();

    if (CrewsUnit(Warrior()))
    {
        // Port (co-op): another player's change put the pilot in a unit while it was in hand; it stays there.
        RefuseTakenPilot(*screen, *Warrior(), "drop");
        return;
    }

    Warrior()->Assigned = false;
    GlobalLog()->ShiftPilots(Warrior()->InventoryBlock->ListIndex, -1);
    GlobalLog()->ReorderWarriors();
    screen->CreatePilotInvBlock();
    screen->SetUpPilotInv(false, true);
    PlayLogSound(OverPaneInside(*screen->InventoryPane, event) ? 0x34 : 0x33);
}

auto MCPilotInventoryBlock::HandleEvent(MCGuiEvent& event) -> void
{
    const std::shared_ptr<MCLogWarrior> warrior = Warrior();

    if (!PreHandleEvent(PilotDrag, event))
    {
        return;
    }

    std::shared_ptr<MCLogInvScreen> screen = Screen();

    if (PilotDrag.Idle())
    {
        // The info block: skills, portrait, rank, wounds and description.
        MCLogInvScreen::DrawBlankInvInfoBlock(-1);
        PrepareInfoDescription(warrior->Description);
        screen->ShowInfo(MCInvInfoBox::Kind::Pilot, weak_from_this());
    }

    switch (event.Type)
    {
        case 1:
        {
            // Left button down: drag the pilot.
            if (GreyedOut || PilotDrag.Carrying)
            {
                break;
            }

            if (warrior->Assigned)
            {
                // Port (co-op): a stale row; another player's change already took the pilot.
                RefuseTakenPilot(*screen, *warrior, "pick-up");
                break;
            }

            SoundSystem()->PlayPilotSpeech(warrior->PilotAudio, 10);
            GuiSystem().SetCursorVisible(false);
            GuiSystem().Grab(weak_from_this());
            PilotDrag.Dragging = true;
            MakeDragIcon(PilotDrag, event);
            warrior->Assigned = true;
            GlobalLog()->ReorderWarriors();
            GlobalLog()->ShiftPilots(warrior->InventoryBlock->ListIndex, 1);
            screen->CreatePilotInvBlock();
            screen->SetUpPilotInv(false, false);
            MCDragIcon::Current()->Raise();
            break;
        }

        case 3:
        {
            // Right button down: pick the pilot up.
            if (GreyedOut || PilotDrag.Dragging)
            {
                break;
            }

            if (warrior->Assigned)
            {
                // Port (co-op): a stale row; another player's change already took the pilot.
                RefuseTakenPilot(*screen, *warrior, "pick-up");
                break;
            }

            PilotDrag.Carrying = true;
            SoundSystem()->PlayPilotSpeech(warrior->PilotAudio, 10);
            GuiSystem().SetCursorVisible(false);
            GuiSystem().Grab(weak_from_this());
            MakeDragIcon(PilotDrag, event);
            MCDragIcon::Current()->Raise();
            break;
        }

        case 4:
        {
            // Left button up: drop the dragged pilot.
            if (PilotDrag.Carrying || GuiSystem().GrabbedObject() == nullptr)
            {
                break;
            }

            GuiSystem().SetCursorVisible(true);
            GuiSystem().Release();
            PilotDrag.Dragging = false;
            MCDragIcon::Remove();
            DrawDropArt(*screen, 1);

            if (OverPaneInside(*screen->UnitPane, event))
            {
                if (OnPurchaseScreen())
                {
                    // Dropped on the store: offer to sell the pilot.
                    OfferSale();
                    break;
                }

                // Dropped on a mech: it must be the selected one.
                std::shared_ptr<MCScrollPane> pane = screen->UnitPane;
                int32_t index = (event.Y - pane->GlobalY() + pane->GetScrollOffset()) / 0x70;

                if (index < pane->NumberOfChildren() && index < GlobalLog()->ForceMechList->GetMechCount())
                {
                    std::shared_ptr<MCLogMech> target;
                    GlobalLog()->ForceMechList->GetMechInfo(index, target);

                    if (target != nullptr && target == GlobalLog()->RepairScreen->SelectedMech())
                    {
                        if (BoardMech(*target, index))
                        {
                            break;
                        }
                    }
                }
                else if (const int32_t vehicleIndex = index - GlobalLog()->ForceMechList->GetMechCount();
                         vehicleIndex >= 0 && index < pane->NumberOfChildren() &&
                         vehicleIndex < GlobalLog()->ForceVehicleList->GetVehicleCount())
                {
                    // The vehicle rows follow the mech rows.
                    std::shared_ptr<MCLogVehicle> target;
                    GlobalLog()->ForceVehicleList->GetVehicleInfo(vehicleIndex, target);

                    if (target != nullptr && target == GlobalLog()->RepairScreen->SelectedVehicle())
                    {
                        if (BoardVehicle(*target, vehicleIndex))
                        {
                            break;
                        }
                    }
                }
            }

            BackToInventory(event);
            break;
        }

        case 6:
        {
            // Right button up: put down the carried pilot.
            if (PilotDrag.Dragging)
            {
                break;
            }

            PilotDrag.Carrying = false;

            if (GuiSystem().GrabbedObject() == nullptr)
            {
                break;
            }

            GuiSystem().SetCursorVisible(true);
            GuiSystem().Release();
            MCDragIcon::Remove();

            if (warrior->Assigned)
            {
                // Port (co-op): carried pilots are not marked assigned until put down, so another player's change
                // took this one while it was carried. Assigning it again here shifted every unit's pilot index a
                // second time (in play, 2026-11-20).
                RefuseTakenPilot(*screen, *warrior, "drop");
                break;
            }

            warrior->Assigned = true;
            GlobalLog()->ReorderWarriors();
            GlobalLog()->ShiftPilots(warrior->InventoryBlock->ListIndex, 1);
            screen->CreatePilotInvBlock();
            screen->SetUpPilotInv(false, true);
            DrawDropArt(*screen, 1);

            if (OnPurchaseScreen())
            {
                OfferSale();
                break;
            }

            // Onto the selected mech; with none, back to the inventory (the block is this one still: the lists were
            // only renumbered).
            if (std::shared_ptr<MCLogMech> selected = GlobalLog()->RepairScreen->SelectedMech(); selected != nullptr)
            {
                if (BoardMech(*selected, selected->RepairBlock->SlotIndex))
                {
                    break;
                }
            }
            else if (std::shared_ptr<MCLogVehicle> vehicle = GlobalLog()->RepairScreen->SelectedVehicle();
                     vehicle != nullptr)
            {
                const int32_t vehicleIndex = GlobalLog()->ForceVehicleList->GetVehicleIndex(vehicle);
                if (vehicleIndex >= 0 && BoardVehicle(*vehicle, vehicleIndex))
                {
                    break;
                }
            }

            BackToInventory(event);
            break;
        }

        case 7:
        {
            // Mouse move: the dragged icon follows; otherwise the ticker shows the row's help.
            if (!PilotDrag.Dragging)
            {
                if (event.Key == 0)
                {
                    GlobalLog()->Ticker->SetString(LoadGameString(OnPurchaseScreen() ? 0x2e : 0x33, 0xfe));
                }
            }
            else
            {
                PilotDrag.X = event.X - 0xf;
                PilotDrag.Y = event.Y - 0xf;
                MCDragIcon::Current()->MoveTo(PilotDrag.X, PilotDrag.Y, false);
            }
            break;
        }

        default:
            break;
    }
}
