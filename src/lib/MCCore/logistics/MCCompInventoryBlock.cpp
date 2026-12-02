#include "stdafx.h"
#include "logistics/MCCompInventoryBlock.h"
#include "gui/MCGuiEvent.h"
#include "gui/MCGuiFont.h"
#include "gui/MCGuiGlobals.h"
#include "gui/MCScrollPane.h"
#include "main/MCGamePaths.h"
#include "logistics/MCLogRows.h"
#include "logistics/MCMechRepairBlock.h"
#include "logistics/MCPurchaseDlg.h"
#include "logistics/MCPurchaseScreen.h"
#include "logistics/MCRepairScreen.h"
#include "logistics/MCTicker.h"
#include "logistics/MCUnitLimits.h"
#include "main/MCCoopDiagnostics.h"
#include "main/MCLogistics.h"
#include "network/MCMultiPlayerMessages.h"
#include "main/MCGameStrings.h"
#include "object/MCMasterComponent.h"
#include "vfx/MCVfxFunctions.h"

namespace
{
    /// <summary>The component rows' drag.</summary>
    MCDragState CompDrag;

    /// <summary>The string table index of the range word of a weapon with long range <paramref name="range"/>.</summary>
    uint32_t RangeWord(float range)
    {
        return range < 76.0f ? 0x55 : range < 151.0f ? 0x50 : 0x6d;
    }

    /// <summary>
    /// Mounts the dragged component on <paramref name="mech"/> (the one selected on the repair screen): undeploys it,
    /// and when it has the free tonnage adds the component (and a weapon's ammo) to its inventory.
    /// </summary>
    /// <returns>True when mounted; false after showing the "too heavy" message.</returns>
    bool MountComponent(MCLogInventoryItem& item, MCLogMech& mech)
    {
        if (!GlobalLog()->CanEditCooperativeUnit(mech))
        {
            return false;
        }

        if (mech.Deployed != 0)
        {
            mech.RepairBlock->UndeployMech();
        }

        uint8_t masterID = item.MasterID;
        MCMasterComponent& component = MasterComponentList[masterID];
        bool withAmmo = UsesAmmo(masterID);
        double tons = component.Tonnage;

        if (withAmmo)
        {
            tons += MasterComponentList[component.AmmoMasterId].Tonnage;
        }

        if (tons > static_cast<double>(mech.CurTonnage) - mech.UsedTonnage)
        {
            ShowLogMessage(99, true);
            return false;
        }

        PlayLogSound(0x34);
        mech.Inventory->AddItem(masterID, mech.Inventory->CreateStat(masterID, 0, 1, 1, 0xff), false);

        if (withAmmo)
        {
            mech.Inventory->AddItem(component.AmmoMasterId, mech.Inventory->CreateStat(masterID, 0, 0, -1, 0xff),
                                    false);
        }

        float added = static_cast<float>(tons);
        mech.UsedTonnage += added;
        mech.WeaponTonnage += added;
        mech.RepairBlock->SetInventory(std::nullopt);
        mech.CalcBR();
        GlobalLog()->RepairScreen->SelectMech(mech.SharedAs<MCLogMech>());

        // Mounting changes both the mech's fit and the shared component stockpile. Dragging an item off a mech already
        // sends its profile; without this the other clients keep the mech as it was, so a refit that removes and then
        // equips parts left it looking empty everywhere but on the machine that did it.
        GlobalLog()->SyncCooperativeUnitProfile(mech);
        return true;
    }
}

MCCompInventoryBlock::~MCCompInventoryBlock()
{
    MCCompInventoryBlock::Destroy();
}

auto MCCompInventoryBlock::Init(std::shared_ptr<MCLogInventoryItem> newItem) -> void
{
    _Item = newItem;
    InitRow();
    const MCMasterComponent& component = MasterComponentList[Item()->MasterID];
    MCComponentForm form = component.Form;
    Tonnage = component.Tonnage;

    if (UsesAmmo(Item()->MasterID))
    {
        Tonnage = MasterComponentList[component.AmmoMasterId].Tonnage + Tonnage;
    }

    WeightText = std::format("{:.1f} {}", Tonnage, LoadGameString(0x6e, 0xfe));
    float range = 0.0f;

    if (IsWeapon(form))
    {
        // Weapons: the long range as a word, damage and recycle time.
        range = component.WeaponRange[3];
        RangeText = LoadGameString(RangeWord(range), 0xfe);
        double damage = component.Damage;

        if (component.WeaponFlags == 4)
        {
            damage *= 3.0;
        }

        DamageText = std::format("{:.2f}", damage);
        RecycleText = std::format("{:.2f} s", component.RecycleTime);
    }
    else
    {
        std::string notApplicable = LoadGameString(0x6c, 0xfe);

        if (form == MCComponentForm::Probe)
        {
            RangeText = notApplicable;
        }
        else
        {
            // Original behaviour (OB-078): other equipment than ECM and sensors formats the item pointer's bits as the
            // range; for a heap address that is a denormal, so it read "0.0 m".
            const float shown =
                form == MCComponentForm::Ecm || form == MCComponentForm::Sensor ? component.RangeOrHeat : 0.0f;
            RangeText = std::format("{:.1f} m", shown);
        }

        DamageText = notApplicable;
        RecycleText = notApplicable;
    }

    // The icon: the range colour's block background, name, a caption and the component picture.
    const std::string_view background = range < 76.0f ? "greeninv.tga" : range < 151.0f ? "blueinv.tga" : "redinv.tga";
    const std::string backgroundPath = std::format("{}logart\\{}", ArtPath, background);
    IconPort = std::make_shared<MCLogPort>();
    IconPort->Load(backgroundPath);
    auto own = std::make_shared<MCLogPort>();
    own->Load(backgroundPath);
    SetOwnPort(std::move(own));
    WriteText(*YellowDropFont, *IconPort, 0x26, 7, component.Name);
    WriteText(*BlueDropFont, *IconPort, 0x26, 0x15, LoadGameString(0x37d, 0xfe));
    MCLogPort picture;
    picture.Load(std::format("{}logart\\lscicc{:02}.tga", ArtPath, Item()->RangeIndex));
    picture.CopyTo(IconPort->Frame(), 3, 2, true);

    if (component.TechBase == 1)
    {
        // Clan technology: a small mark in the range colour.
        const float longRange = component.WeaponRange[3];
        int32_t color = longRange < 76.0f ? 0xe : longRange < 151.0f ? 0xe5 : 0xee;
        MCPane& frame = IconPort->Frame();
        VfxLineDraw(frame, 5, 7, 5, 8, color);
        VfxLineDraw(frame, 6, 5, 6, 8, color);
        VfxLineDraw(frame, 7, 4, 7, 8, color);
        VfxLineDraw(frame, 8, 5, 8, 8, color);
        VfxLineDraw(frame, 9, 7, 9, 8, color);
    }
}

auto MCCompInventoryBlock::Destroy() -> void
{
    _Item.reset();
    IconPort.reset();
    MCInventoryBlock::Destroy();
}

auto MCCompInventoryBlock::CanMount(uint8_t masterID, float tonnage, MCOptionalRef<const MCLogMech> selected) -> bool
{
    if (!selected.has_value())
    {
        return false;
    }

    const MCLogMech& mech = *selected;

    if (static_cast<double>(mech.CurTonnage) - mech.UsedTonnage < tonnage)
    {
        return false;
    }

    // One ECM, sensor or probe per mech.
    const MCComponentForm form = ComponentForm(masterID);

    if (IsEquipment(form))
    {
        for (const std::shared_ptr<MCLogInventoryItem>& mounted : mech.Inventory->Items)
        {
            if (form == ComponentForm(mounted->MasterID))
            {
                return false;
            }
        }
    }

    // Some components only fit the mechs of name index 5, 0xe and 0x10.
    const bool restricted = std::ranges::contains(RestrictedComps, masterID);
    return !restricted || mech.NameIndex == 0xe || mech.NameIndex == 0x10 || mech.NameIndex == 5;
}

auto MCCompInventoryBlock::AddSpare(uint8_t masterID) -> std::shared_ptr<MCLogInventoryItem>
{
    MCInventoryList& spares = *GlobalLog()->ComponentInventory;
    spares.AddItem(masterID, spares.CreateStat(masterID, 0, 1, 0, 0xff), false);
    std::shared_ptr<MCLogInventoryItem> item = spares.GetItemInfo(spares.GetIndexFromMasterID(masterID));
    MCInventoryList::MakeInventoryBlock(*item).InventoryIndex = spares.NumItems() - 1;
    return item;
}

auto MCCompInventoryBlock::OfferSale() -> void
{
    const std::shared_ptr<MCLogInventoryItem> item = Item();
    PlayLogSound(0x34);
    MCLogPort picture;
    picture.Load(std::format("{}logart\\lscicc{:02}.tga", ArtPath, item->RangeIndex));
    const MCMasterComponent& component = MasterComponentList[item->MasterID];
    int32_t price = SalePrice(component.ResourcePoints);
    OpenPurchaseDialog(5, -price, item->Count, component.Name, {}, picture,
                       [this](int32_t result, int32_t quantity) { OnSellConfirmed(result, quantity); });
}

auto MCCompInventoryBlock::OnSellConfirmed(int32_t result, int32_t quantity) const -> void
{
    // In a co-op campaign only the host sells; a guest's sale is a cancel.
    if (result == 0 || !GlobalLog()->CanSellCooperatively())
    {
        return;
    }

    std::shared_ptr<MCLogInventoryItem> sold = Item();

    if (sold == nullptr)
    {
        return;
    }

    // Port fix (co-op): the box opened with the count of that moment; a guest's refit may have taken some since (see
    // MCSaleQuantityInStock). Never more than is left, and nothing when none is.
    const int32_t chosen = quantity;
    quantity = MCSaleQuantityInStock(chosen, sold->Count);

    if (quantity != chosen)
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: component sale cut at OK: the stock changed while the box was open masterId={} chosen={} "
            "inStock={} sold={}",
            sold->MasterID, chosen, sold->Count, quantity));

        if (GlobalLog()->Ticker != nullptr)
        {
            GlobalLog()->Ticker->SetString(quantity > 0
                                               ? std::format("Only {} left in stock: {} sold.", quantity, quantity)
                                               : std::string("None of that part is left in stock. Nothing was sold."));
        }
    }

    if (quantity <= 0)
    {
        MCPurchaseScreen::CreateCompInvBlock();
        GlobalLog()->PurchaseScreen->SetUpCompInv(false, true);
        return;
    }

    const uint8_t soldMasterID = sold->MasterID;
    sold->Count -= quantity;

    if (sold->Count == 0)
    {
        MCPurchaseScreen::CreateCompInvBlock();
        GlobalLog()->PurchaseScreen->SetUpCompInv(false, true);
    }
    else
    {
        sold->InventoryBlock->DrawBackground();
    }

    ResourcePoints -= GlobalLog()->PurchaseDialog->UnitCost * quantity;
    GlobalLog()->BroadcastCampaignSale(MCCampaignPurchaseKind::Component, 0, soldMasterID,
                                       static_cast<uint16_t>(quantity), {});
}

auto MCCompInventoryBlock::HandleEvent(MCGuiEvent& event) -> void
{
    const std::shared_ptr<MCLogInventoryItem> item = Item();

    if (!PreHandleEvent(CompDrag, event))
    {
        return;
    }

    std::shared_ptr<MCLogInvScreen> screen = Screen();

    if (CompDrag.Idle())
    {
        // The info block: picture, range, damage, recycle time and description.
        MCLogInvScreen::DrawBlankInvInfoBlock(-1);
        PrepareInfoDescription(item->Description);
        screen->ShowComponentInfo(*this, false);
    }

    // Where a drop that didn't mount or sell ends: the sound, then the copy goes back to the row.
    auto returnToInventory = [&](uint32_t sample)
    {
        PlayLogSound(sample);

        if (!OnPurchaseScreen() && !CompDrag.Carrying)
        {
            ++item->Count;
        }

        if (item->Count > 1)
        {
            DrawBackground();
        }
        else
        {
            MCLogInvScreen::CreateCompInvBlock();
            screen->SetUpCompInv(false, true);
        }

        CompDrag.Carrying = false;
    };

    switch (event.Type)
    {
        case 1:
        {
            // Left button down: drag one copy (off the row on the repair screen). A row with no copies left (a co-op
            // stock change can leave one on screen) has nothing to drag; taking one would count the stock below zero.
            if (CantMount || CompDrag.Carrying || item->Count <= 0)
            {
                break;
            }

            PlayLogSound(0x35);
            GuiSystem().SetCursorVisible(false);
            GuiSystem().Grab(weak_from_this());
            CompDrag.Dragging = true;
            MakeDragIcon(CompDrag, event);

            if (screen.get() != GlobalLog()->PurchaseScreen.get())
            {
                if (--item->Count != 0)
                {
                    DrawBackground();
                }
                else
                {
                    MCLogInvScreen::CreateCompInvBlock();
                    screen->SetUpCompInv(false, false);
                }
            }

            MCDragIcon::Current()->Raise();
            break;
        }

        case 3:
        {
            // Right button down: pick one copy up (not from a row with none left, as above).
            if (CantMount || CompDrag.Dragging || item->Count <= 0)
            {
                break;
            }

            CompDrag.Carrying = true;
            PlayLogSound(0x35);
            GuiSystem().SetCursorVisible(false);
            GuiSystem().Grab(weak_from_this());
            MakeDragIcon(CompDrag, event);

            if (screen.get() != GlobalLog()->PurchaseScreen.get() && --item->Count != 0)
            {
                DrawBackground();
            }

            MCDragIcon::Current()->Raise();
            break;
        }

        case 4:
        {
            // Left button up: drop the dragged copy.
            if (!CompDrag.Dragging)
            {
                break;
            }

            GuiSystem().SetCursorVisible(true);
            GuiSystem().Release();
            CompDrag.Dragging = false;
            MCDragIcon::Remove();

            if (OnRepairScreen())
            {
                DrawDropArt(*screen, 2);
                std::shared_ptr<MCScrollPane> unitPane = screen->UnitPane;

                if (OverPaneInside(*unitPane, event))
                {
                    // Onto a mech: it must be the selected one.
                    int32_t index = (event.Y - unitPane->GlobalY() + unitPane->GetScrollOffset()) / 0x70;

                    if (index < unitPane->NumberOfChildren() && index < GlobalLog()->ForceMechList->GetMechCount())
                    {
                        std::shared_ptr<MCLogMech> target;
                        GlobalLog()->ForceMechList->GetMechInfo(index, target);

                        if (target != nullptr && target == GlobalLog()->RepairScreen->SelectedMech() &&
                            MountComponent(*item, *target))
                        {
                            break;
                        }
                    }

                    returnToInventory(0x33);
                    break;
                }

                returnToInventory(
                    OverPaneInside(*screen->InventoryPane, *screen->InventoryPane, *screen->UnitPane, event) ? 0x34
                                                                                                             : 0x33);
                break;
            }

            if (OverPaneInside(*screen->UnitPane, event))
            {
                OfferSale();
                break;
            }

            returnToInventory(
                OverPaneInside(*screen->InventoryPane, *screen->UnitPane, *screen->UnitPane, event) ? 0x34 : 0x33);
            break;
        }

        case 6:
        {
            // Right button up: put down the carried copy.
            if (!CompDrag.Carrying)
            {
                break;
            }

            GuiSystem().SetCursorVisible(true);
            GuiSystem().Release();
            MCDragIcon::Remove();
            MCLogInvScreen::CreateCompInvBlock();
            screen->SetUpCompInv(false, true);

            if (OnRepairScreen())
            {
                // Onto the selected mech.
                // Original behaviour (OB-079): when it can't be mounted, the copy taken off the row at the pick-up is
                // not given back (the count is only restored while nothing is carried), so it is lost.
                std::shared_ptr<MCLogMech> selected = GlobalLog()->RepairScreen->SelectedMech();

                if (selected != nullptr && MountComponent(*item, *selected))
                {
                    CompDrag.Carrying = false;
                    break;
                }

                returnToInventory(0x33);
                break;
            }

            OfferSale();
            CompDrag.Carrying = false;
            break;
        }

        case 7:
        {
            // Mouse move: the dragged icon follows (a carried one only updates its position); otherwise the ticker
            // shows the row's help.
            if (CompDrag.Dragging)
            {
                CompDrag.Y = event.Y - 0xf;
                CompDrag.X = event.X - 0xf;
                MCDragIcon::Current()->MoveTo(CompDrag.X, CompDrag.Y, false);
            }
            else if (CompDrag.Carrying)
            {
                CompDrag.X = event.X - 0xf;
                CompDrag.Y = event.Y - 0xf;
            }
            else if (event.Key == 0)
            {
                GlobalLog()->Ticker->SetString(LoadGameString(OnPurchaseScreen() ? 0x2d : 0x32, 0xfe));
            }
            break;
        }

        default:
            break;
    }
}

auto MCCompInventoryBlock::DrawBackground() -> void
{
    if (ListIndex < 0)
    {
        ShowGuiWindow(false);
        return;
    }

    ShowGuiWindow(true);
    CantMount = !OnPurchaseScreen() &&
                !CanMount(Item()->MasterID, Tonnage, MCOptionalOf(GlobalLog()->RepairScreen->SelectedMech()));
}

auto MCCompInventoryBlock::DrawRow(MCLogPort& port, int32_t top) -> void
{
    // Put together in place, as the original did in the block's own picture, then copied opaque.
    std::shared_ptr<MCLogBlockPort> row = RowPicture(*IconPort, port, top, false);
    WriteText(*BlueDropFont, *row, 0x67, 0x15, std::format("{}", Item()->Count));

    if (CantMount)
    {
        MCLogistics::Darken(0, LogisticFadetable(), *row);
    }
}
