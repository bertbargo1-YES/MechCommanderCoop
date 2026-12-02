#include "stdafx.h"
#include "logistics/MCVehiclePurchaseBlock.h"
#include "gui/MCGuiEvent.h"
#include "gui/MCGuiFont.h"
#include "gui/MCGuiGlobals.h"
#include "logistics/MCLogRows.h"
#include "logistics/MCPurVehicleList.h"
#include "logistics/MCPurchaseDlg.h"
#include "logistics/MCPurchaseScreen.h"
#include "logistics/MCStoreRow.h"
#include "logistics/MCTicker.h"
#include "logistics/MCUnitLimits.h"
#include "main/MCCoopDiagnostics.h"
#include "main/MCLogistics.h"
#include "main/MCLogVehicle.h"
#include "main/MCGameStrings.h"
#include "network/MCMultiPlayer.h"
#include "vfx/MCVfxFunctions.h"

namespace
{
    /// <summary>The vehicle rows' drag.</summary>
    MCDragState VehicleDrag;
}

MCVehiclePurchaseBlock::~MCVehiclePurchaseBlock()
{
    MCVehiclePurchaseBlock::Destroy();
}

auto MCVehiclePurchaseBlock::Init(std::shared_ptr<MCPurVehicle> newPurVehicle) -> void
{
    PicturePort.reset();
    _PurVehicle = newPurVehicle;
    MCLogObject::InitWithoutPort(0, 0, 0x19a, 0x70);
    const MCPurVehicleData& data = *PurVehicle()->Data;
    NameIndex = data.NameIndex;
    WeightClassText = LoadGameString(WeightClassString(data.CurTonnage), 0xf);
    ArmorText = LoadGameString(ArmorClassString(data.ArmorTonnage), 0xf);
}

auto MCVehiclePurchaseBlock::Destroy() -> void
{
    _PurVehicle.reset();
    WeightClassText.clear();
    ArmorText.clear();
    PicturePort.reset();
    MCLogObject::Destroy();
}

auto MCVehiclePurchaseBlock::OnBuyConfirmed(int32_t result, int32_t quantity) -> void
{
    if (result == 0)
    {
        return;
    }

    MCPurVehicleData& data = *PurVehicle()->Data;
    if (GlobalLog()->RequestCampaignPurchase(MCCampaignPurchaseKind::Vehicle, data.FileName, quantity))
    {
        return;
    }

    for (int32_t count = quantity; count > 0; --count)
    {
        const std::shared_ptr<MCLogVehicle> vehicle =
            GlobalLog()->VehicleList->AddVehicle(data.FileName.data(), false, true, true);
        if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
        {
            vehicle->CooperativeOwnerID = MultiPlayer()->HostID;
            const std::vector<uint32_t> teammates =
                MultiPlayer()->Match.TeamPlayerIds(true, MultiPlayer()->HostID);
            const auto host = std::ranges::find(teammates, MultiPlayer()->HostID);
            vehicle->CooperativeOwnerSlot =
                host != teammates.end() ? static_cast<uint32_t>(host - teammates.begin()) : 0;
        }
    }

    GlobalLog()->ReorderVehicles();
    const bool coOpCampaign = MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign;
    uint32_t firstUnitID = 0;
    uint16_t unitIDCount = 0;
    if (coOpCampaign && MultiPlayer()->IsHost)
    {
        // Allocate in the final shared reserve order, as mechs do, so every peer binds the IDs to the same vehicles.
        for (const std::shared_ptr<MCLogVehicle>& added : GlobalLog()->VehicleList->Vehicles)
        {
            if (added->CooperativeMechID != 0)
            {
                continue;
            }
            const uint32_t assignedID = GlobalLog()->EnsureCooperativeMechId(*added);
            if (unitIDCount == 0)
            {
                firstUnitID = assignedID;
            }
            if (assignedID != firstUnitID + unitIDCount)
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCVehiclePurchaseBlock: noncontiguous host purchase IDs first={} current={} count={}", firstUnitID,
                    assignedID, unitIDCount));
            }
            ++unitIDCount;
        }
    }
    MCPurchaseScreen::CreateVhclInvBlock();
    GlobalLog()->PurchaseScreen->SetUpVhclInv(true, true);
    // An unlimited type is not counted down.
    if (!data.Unlimited())
    {
        data.NumAvailable -= quantity;
    }
    DrawBackground(Row);
    ResourcePoints -= GlobalLog()->PurchaseDialog->UnitCost * quantity;
    GlobalLog()->BroadcastCampaignPurchase(MCCampaignPurchaseKind::Vehicle, data.FileName, quantity, firstUnitID,
                                           coOpCampaign ? unitIDCount : 0);
    CheckNumUnits();
}

auto MCVehiclePurchaseBlock::HandleEvent(MCGuiEvent& event) -> void
{
    int32_t localX = event.X - GlobalX();
    int32_t localY = event.Y - GlobalY();

    if (!MCStoreRow::PreHandleEvent(*this, VehicleDrag, event))
    {
        return;
    }

    int32_t type = event.Type;

    switch (type)
    {
        case 1:
        {
            if (VehicleDrag.Carrying)
            {
                return;
            }

            [[fallthrough]];
        }
        case 3:
        {
            if ((VehicleDrag.Dragging && type == 3) || CheckMaxUnits())
            {
                return;
            }

            if ((localX < 0x94 || localX > 0xc9 || localY < 5 || localY > 0x15) && OnRow(*this, event) &&
                PurVehicle()->Data->NumAvailable != 0)
            {
                // Pick the vehicle up (left button drags, right button carries).
                (type == 1 ? VehicleDrag.Dragging : VehicleDrag.Carrying) = true;
                PlayLogSound(0x35);
                GuiSystem().SetCursorVisible(false);
                GuiSystem().Grab(weak_from_this());
                VehicleDrag.X = event.X - 0x10;
                VehicleDrag.Y = event.Y - 0x10;
                MCStoreRow::MakeDragIcon(VehicleDrag, [this](MCLogPort& surface) { OnBeginDrag(surface); });
                return;
            }
            break;
        }

        case 4:
        {
            if (VehicleDrag.Carrying)
            {
                return;
            }

            [[fallthrough]];
        }
        case 6:
        {
            if (VehicleDrag.Dragging && type == 6)
            {
                return;
            }

            VehicleDrag.Carrying = false;

            if (GuiSystem().GrabbedObject() == nullptr)
            {
                return;
            }

            GuiSystem().Release();
            GuiSystem().SetCursorVisible(true);
            VehicleDrag.Dragging = false;
            MCDragIcon::Remove();

            if (type != 6 && !MCStoreRow::OverInventory(event))
            {
                if (MCStoreRow::OverStore(event))
                {
                    PlayLogSound(0x34);
                    return;
                }
                break;
            }

            // Buy it.
            MCPurVehicleData& data = *PurVehicle()->Data;

            if (data.Cost > ResourcePoints)
            {
                PlayLogSound(0x33);
                ShowLogMessage(0x4d);
                return;
            }

            PlayLogSound(0x34);
            OpenPurchaseDialog(6, data.Cost, MaxPurchase(data.NumAvailable), data.Name, {}, MCOptionalOf(PicturePort),
                               [this](int32_t result, int32_t quantity) { OnBuyConfirmed(result, quantity); });
            return;
        }

        case 7:
        {
            if (VehicleDrag.Dragging)
            {
                VehicleDrag.Y = event.Y - 0xf;
                VehicleDrag.X = event.X - 0xf;
                MCDragIcon::Current()->MoveTo(VehicleDrag.X, VehicleDrag.Y, false);
                return;
            }

            if (event.Key == 0)
            {
                GlobalLog()->Ticker->SetString(LoadGameString(0x30, 0xfe));
            }

            return;
        }

        default:
            return;
    }

    PlayLogSound(0x33);
}

auto MCVehiclePurchaseBlock::DrawBackground(int32_t) -> void
{
    MCPurVehicleData& data = *PurVehicle()->Data;

    if (data.NumAvailable != 0)
    {
        // The diagram, kept for the purchase dialog (the original parked the row's picture in picturePort first).
        PicturePort = std::make_shared<MCLogPort>();
        PicturePort->Init(0x1e, 0x1e);
        VfxPaneWipe(PicturePort->Frame(), 0x10);

        for (int32_t location = 0; location < 5; ++location)
        {
            AGShapeDraw(PicturePort->Frame(), GlobalLog()->VehicleIconShapes[data.NameIndex].Bytes(), location, 4, 0);
        }
    }

    PrepareInfoDescription(data.Description);
}

auto MCVehiclePurchaseBlock::DrawRow(MCLogPort& port, int32_t top) const -> void
{
    MCPurchaseScreen& screen = *GlobalLog()->PurchaseScreen;
    std::shared_ptr<MCLogBlockPort> work = RowPicture(*screen.VehicleTabPort, port, top, false);
    MCPurVehicleData& data = *PurVehicle()->Data;
    WriteText(*YellowDropFont, *work, 0x52, 0x24,
              std::format("{:.0f} {}", data.CurTonnage, LoadGameString(0x6e, 0xfe)));
    WriteText(*YellowDropFont, *work, 0x52, 0x2d, WeightClassText);
    WriteText(*YellowDropFont, *work, 0xa7, 0x24, ArmorText);
    WriteText(*YellowDropFont, *work, 0x52, 0x36, std::format("{} m/s", data.MaxMoveSpeed));
    int32_t listedLines = 0;
    DrawInventoryList(*data.Inventory, *work, &listedLines);

    // Co-op campaign: whether the type needs a campaign pilot, in the loadout column (it took a line of the
    // description before, which pushed the description's last line off the card).
    if (GlobalLog()->CampaignVehiclesNeedPilots())
    {
        DrawVehiclePilotLine(*work, 0x14a, (GreenFont->Height() + 1) * listedLines + 7,
                             !MCLogVehicle::IsCrewExemptChassis(data.Chassis),
                             MCLogVehicle::IsSupplyTruckChassis(data.Chassis));
    }

    std::string stock;

    if (data.NumAvailable == 0)
    {
        // Sold out: the "sold out" name art, a blank picture and the sold-out mark.
        CopyArt(*work, 5, 4, std::format("lspfdv{:02}.tga", data.NameIndex));
        WipeBox(*work, 0xed, 6, 0x4b, 100, 0x10);
        AGShapeDraw(work->Frame(), GlobalLog()->VehicleRepShapes[data.NameIndex].Bytes(), 6, 0xed, 6);
        stock = "0";
    }
    else
    {
        int32_t index = data.NameIndex;
        CopyArt(*work, 5, 4, std::format("lspflv{:02}.tga", index));
        // The picture.
        MCLogBlockPort picture(work->Frame(), 0xed, 6, 0x4b, 100, true);
        VfxPaneWipe(picture.Frame(), 0x10);
        VfxShapeLookaside(GlobalLog()->ShapeLookaside[0]);

        for (int32_t shape = 0; shape < 5; ++shape)
        {
            VfxShapeTranslateDraw(picture.Frame(), GlobalLog()->VehicleRepShapes[index].Bytes(), shape, 0, 0);
        }

        for (int32_t location = 0; location < 5; ++location)
        {
            AGShapeDraw(work->Frame(), GlobalLog()->VehicleIconShapes[index].Bytes(), location, 9, 0x22);
        }

        // A negative stock shows the "unlimited" mark.
        stock = data.NumAvailable < 1 ? LoadGameString(0x385, 0xfe) : std::format("{}", data.NumAvailable);
    }

    WriteText(*YellowDropFont, *work, 0x25, 0x12, stock);
    WriteText(*YellowDropFont, *work, 0x52, 0x12, std::format("{}", data.Cost));
    DrawInfoDescription(*work, 0xc6, 0x26, data.Description, 6, 0x43);
}

auto MCVehiclePurchaseBlock::OnBeginDrag(MCLogPort& surface) -> void
{
    // The square at (6, 0x21) of the row, over the store's colour 0x10.
    VfxPaneWipe(surface.Frame(), 0x10);
    MCDragIcon::DrawFrom(surface, 6, 0x21, [this](MCLogPort& port) { DrawRow(port, 0); });
}
