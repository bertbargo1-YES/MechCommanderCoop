#include "stdafx.h"
#include "logistics/MCLogRows.h"
#include "gui/MCGuiEvent.h"
#include "gui/MCGuiFont.h"
#include "gui/MCGuiGlobals.h"
#include "logistics/MCPurchaseDlg.h"
#include "logistics/MCPurchaseScreen.h"
#include "logistics/MCRepairScreen.h"
#include "logistics/MCReusableDialog.h"
#include "logistics/MCTicker.h"
#include "main/MCCoopDiagnostics.h"
#include "main/MCLogistics.h"
#include "main/MCGameStrings.h"
#include "mission/MCMission.h"
#include "network/MCMultiPlayer.h"
#include "object/MCMasterComponent.h"
#include "vfx/MCAgShape.h"
#include "vfx/MCVfxFunctions.h"

// AlphaTable row 0x100: the alpha colour greyed-out rows darken through.
auto LogisticFadetable() -> MCColorTable
{
    return std::span<const uint8_t>(AlphaTable).subspan(0x100 * 256).first<256>();
}

namespace
{
    /// <summary>The damage state of a diagram location from its armor left (-1 = undamaged).</summary>
    int32_t DiagramState(int32_t percent, uint8_t internals)
    {
        if (percent == 0)
        {
            return internals == 0 ? 3 : 2;
        }

        if (percent < 0x1a)
        {
            return 2;
        }

        if (percent < 0x33)
        {
            return 1;
        }

        return percent < 0x4c ? 0 : -1;
    }

    /// <summary>
    /// Draws diagram shape <paramref name="location"/> of <paramref name="shapes"/> at (<paramref name="xPos"/>,
    /// <paramref name="yPos"/>) of <paramref name="port"/>, recoloured for <paramref name="state"/>.
    /// </summary>
    /// <remarks>
    /// The original drew the shape into a 0x19 x 0x1e picture wiped to 0xff, recoloured its pixels 0xe7, 0xe8 and 0xea
    /// to the state's <see cref="IconFade"/> colours in memory, and copied the picture keyed on 0xff. The port draws the
    /// shape in place through a table that does the recolouring, which comes out the same.
    /// </remarks>
    void DrawDiagram(std::span<const uint8_t> shapes, int32_t location, int32_t state, MCLogPort& port, int32_t xPos,
                     int32_t yPos)
    {
        MCLogBlockPort diagram(port.Frame(), xPos, yPos, 0x19, 0x1e, true);

        if (state < 0 || MCAgShapeIsAlpha(shapes, location))
        {
            AGShapeDraw(diagram.Frame(), shapes, location, 0, 0);
            return;
        }

        // Built once and registered: a renderer reads translate tables only from registered blocks (the GPU drew an
        // unregistered one as the identity, so no damage showed).
        static const auto& recolor = []() -> const std::array<std::array<uint8_t, 256>, 4>&
        {
            static std::array<std::array<uint8_t, 256>, 4> tables{};

            for (size_t fade = 0; fade < tables.size(); ++fade)
            {
                for (size_t color = 0; color < 256; ++color)
                {
                    tables[fade][color] = static_cast<uint8_t>(color);
                }

                tables[fade][0xe7] = IconFade[fade][2];
                tables[fade][0xe8] = IconFade[fade][1];
                tables[fade][0xea] = IconFade[fade][0];
            }

            MCRenderer::RegisterData(std::span(tables[0].data(), sizeof(tables)), MCDataKind::Tables);
            return tables;
        }();

        MCAgDrawShape(diagram.Frame(), shapes, location, 0, 0, MCShapeOp::Xlat,
                      MCColorTable(recolor[static_cast<size_t>(state)]));
    }

    void DrawLine(const MCPane& pane, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint8_t color)
    {
        VfxLineDraw(pane, x0, y0, x1, y1, color);
    }
}

auto OnRepairScreen() -> bool
{
    return GlobalLog()->CurrentScreen() == GlobalLog()->RepairScreen;
}

auto OnPurchaseScreen() -> bool
{
    return GlobalLog()->CurrentScreen() == GlobalLog()->PurchaseScreen;
}

auto ShowLogMessage(uint32_t stringId, bool okayArt) -> void
{
    ShowLogMessage(LoadGameString(stringId, 0xfe), okayArt);
}

auto ShowLogMessage(std::string_view text, bool okayArt) -> void
{
    MCReusableDialog& dialog = *GlobalLog()->MessageDialog;
    dialog.SetText(text);
    dialog.SetTwoButton(false);
    dialog.Callback = nullptr;

    if (okayArt)
    {
        dialog.OkButton->SetUpPicture("bh_okay.tga");
        dialog.OkButton->SetDownPicture("bg_okay.tga");
        dialog.OkButton->Disabled = false;
    }

    dialog.Activate();
}

auto OpenPurchaseDialog(int32_t purchaseType, int32_t unitCost, int32_t maxQuantity, std::string_view title,
                        std::string_view subtitle, MCOptionalRef<const MCGuiPort> picture,
                        std::function<void(int32_t result, int32_t quantity)> callback) -> void
{
    // Port (co-op, user decision 2026-12-01): only the host buys. A guest sees the markets, and a buy says so instead
    // of opening the dialog (its confirmation used to send the host a request that lag could overtake).
    if (const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        multiplayer != nullptr &&
        CooperativeGuestBuyRefused(multiplayer->CooperativeCampaign, multiplayer->IsHost, purchaseType))
    {
        LogCooperativeCampaignDiagnostic(std::format(
            "MCLogistics: guest buy refused before the dialog purchaseType={} item={} (only the host buys)",
            purchaseType, title));

        if (GlobalLog()->Ticker != nullptr)
        {
            GlobalLog()->Ticker->SetString("Only the host can buy. Ask the host to buy it for you.");
        }

        return;
    }

    MCPurchaseDlg& dialog = *GlobalLog()->PurchaseDialog;
    dialog.Init(purchaseType, unitCost, maxQuantity, title, subtitle, picture);
    dialog.SetCallback(std::move(callback));
    dialog.Activate();
}

auto WeightClassString(float tonnage) -> uint32_t
{
    if (tonnage < 40.0f)
    {
        return 0x4f;
    }

    if (tonnage < 60.0f)
    {
        return 0x50;
    }

    if (tonnage < 80.0f)
    {
        return 0x51;
    }

    return 0x52;
}

auto ArmorClassString(float armorTonnage) -> uint32_t
{
    if (armorTonnage <= 2.0f)
    {
        return 100;
    }

    if (armorTonnage <= 7.0f)
    {
        return 0x4f;
    }

    if (armorTonnage <= 12.0f)
    {
        return 0x65;
    }

    if (armorTonnage <= 17.0f)
    {
        return 0x51;
    }

    return 0x66;
}

auto OverPaneInside(MCGuiObject& posPane, MCGuiObject& widthPane, MCGuiObject& heightPane, MCGuiEvent& event) -> bool
{
    return posPane.GlobalX() < event.X && event.X < posPane.GlobalX() + widthPane.Width() - 0xd &&
           posPane.GlobalY() < event.Y && event.Y < posPane.GlobalY() + heightPane.Height();
}

auto OverPaneInside(MCGuiObject& pane, MCGuiEvent& event) -> bool
{
    return OverPaneInside(pane, pane, pane, event);
}

auto OverPaneArea(MCGuiObject& pane, int32_t xPos, int32_t yPos) -> bool
{
    return pane.GlobalX() <= xPos && xPos <= pane.GlobalX() + pane.Width() && pane.GlobalY() <= yPos &&
           yPos <= pane.GlobalY() + pane.Height();
}

auto OnRow(MCGuiObject& row, MCGuiEvent& event) -> bool
{
    return row.GlobalX() <= event.X && event.X <= row.GlobalX() + row.Width() && row.GlobalY() <= event.Y &&
           event.Y <= row.GlobalY() + row.Height();
}

auto WriteText(MCGuiFont& font, MCLogPort& port, int32_t xPos, int32_t yPos, std::string_view text) -> void
{
    font.WriteString(port.Frame(), xPos, yPos, text);
}

auto RowPicture(MCLogPort& art, MCLogPort& port, int32_t top, bool keyed) -> std::shared_ptr<MCLogBlockPort>
{
    auto row = std::make_shared<MCLogBlockPort>(port.Frame(), 0, top, art.Width(), art.Height(), keyed);
    art.CopyTo(row->Frame(), 0, 0, false);
    return row;
}

auto CopyArt(MCLogPort& port, int32_t xPos, int32_t yPos, std::string_view name) -> void
{
    LogScreenArt(name)->CopyTo(port.Frame(), xPos, yPos, true);
}

auto WipeBox(MCLogPort& port, int32_t xPos, int32_t yPos, int32_t width, int32_t height, int32_t color) -> void
{
    MCLogBlockPort box(port.Frame(), xPos, yPos, width, height, false);
    VfxPaneWipe(box.Frame(), static_cast<uint32_t>(color));
}

auto DrawInfoDescription(MCLogPort& port, int32_t width, int32_t height, std::string_view description, int32_t xPos,
                         int32_t yPos) -> void
{
    if (description.empty())
    {
        return;
    }

    // Drawn in place: the original wrote it into a picture wiped to 0xff and copied that keyed on 0xff.
    MCLogBlockPort picture(port.Frame(), xPos, yPos, width, height, true);
    GuiSystem().TextFormatter.Process(description, picture, 0, 0);
}

auto PrepareInfoDescription(std::string& description) -> void
{
    if (description.size() > 3)
    {
        description[3] = '9';
    }
}

auto ComponentForm(uint8_t masterID) -> MCComponentForm
{
    return MasterComponentList[masterID].Form;
}

auto IsWeapon(MCComponentForm form) -> bool
{
    return form == MCComponentForm::WeaponEnergy || form == MCComponentForm::WeaponBallistic ||
           form == MCComponentForm::WeaponMissile;
}

auto IsEquipment(MCComponentForm form) -> bool
{
    return form == MCComponentForm::Sensor || form == MCComponentForm::Ecm || form == MCComponentForm::Probe;
}

auto UsesAmmo(uint8_t masterID) -> bool
{
    return ComponentForm(masterID) == MCComponentForm::WeaponBallistic ||
           ComponentForm(masterID) == MCComponentForm::WeaponMissile;
}

auto WeaponWorth(const MCMasterComponent& component) -> int16_t
{
    auto perTen = static_cast<int16_t>(static_cast<int32_t>(static_cast<double>(component.Damage) * 10.0 /
                                                            static_cast<double>(component.RecycleTime)));
    return static_cast<int16_t>(
        static_cast<int32_t>(static_cast<double>(perTen) * static_cast<double>(component.WeaponRange[3]) *
                             static_cast<double>(0.041666668f)));
}

auto RepairShade(uint32_t percent) -> int32_t
{
    if (percent >= 0x33)
    {
        return percent < 0x4c ? 2 : 1;
    }

    if (percent >= 0x1a)
    {
        return 3;
    }

    return percent != 0 ? 4 : 0;
}

auto PercentLeft(uint8_t current, uint8_t maximum) -> uint32_t
{
    // Port fix: a zero maximum counts as 0% (the original divided by zero).
    if (maximum == 0)
    {
        return 0;
    }

    return static_cast<uint32_t>(current) * 100 / maximum;
}

auto ArmorShadeTable(int32_t shade) -> MCColorTable
{
    static constexpr int32_t tables[5] = {4, 0, 1, 2, 3};
    return GlobalLog()->ShapeLookaside[static_cast<size_t>(tables[shade])];
}

auto InternalShadeTable(int32_t shade) -> MCColorTable
{
    static constexpr int32_t tables[5] = {9, 5, 6, 7, 8};
    return GlobalLog()->ShapeLookaside[static_cast<size_t>(tables[shade])];
}

auto DrawTonnageBar(const MCPane& pane, int32_t xPos, int32_t fill) -> void
{
    DrawLine(pane, xPos + 1, 9, xPos + 0x35, 9, 0xed);
    DrawLine(pane, xPos, 10, xPos + 0x35, 10, 0xce);
    DrawLine(pane, xPos, 11, xPos + 0x35, 11, 0xce);
    DrawLine(pane, xPos + 1, 12, xPos + 0x35, 12, 0xae);
    DrawLine(pane, xPos + 0x36, 10, xPos + 0x36, 11, 0xae);

    if (fill == 0)
    {
        return;
    }

    int32_t end = fill + xPos;
    DrawLine(pane, xPos + 1, 9, end, 9, 0xe3);
    DrawLine(pane, xPos, 10, xPos, 11, 0xe3);
    DrawLine(pane, xPos + 1, 12, end, 12, 0xe5);
    DrawLine(pane, end + 1, 10, end + 1, 11, 0xe5);
    DrawLine(pane, xPos + 1, 10, end, 10, 0xe4);
    DrawLine(pane, xPos + 1, 11, end, 11, 0xe4);
    DrawLine(pane, end + 2, 10, end + 2, 11, 0x10);
    VfxPixelWrite(pane, end + 1, 9, 0x10);
    VfxPixelWrite(pane, end + 1, 12, 0x10);
}

auto DrawInventoryList(MCInventoryList& inventory, MCLogPort& port, int32_t* linesWritten) -> std::optional<std::string>
{
    std::vector<int32_t> shortRange;
    std::vector<int32_t> mediumRange;
    std::vector<int32_t> longRange;
    int32_t index = 0;

    for (const std::shared_ptr<MCLogInventoryItem>& item : inventory.Items)
    {
        const int32_t position = index++;
        const MCMasterComponent& component = MasterComponentList[item->MasterID];
        MCComponentForm form = component.Form;

        if (!IsWeapon(form) && form != MCComponentForm::Weapon)
        {
            continue;
        }

        if (component.WeaponRange[3] < 76.0f)
        {
            shortRange.push_back(position);
        }
        else if (component.WeaponRange[3] < 151.0f)
        {
            mediumRange.push_back(position);
        }
        else
        {
            longRange.push_back(position);
        }
    }

    std::optional<std::string> last;
    int32_t line = 0;

    auto writeLine = [&](MCLogInventoryItem& item)
    {
        last = std::format("{} {}", item.Count, std::string_view(item.Name));
        WriteText(*GreenFont, port, 0x14a, (GreenFont->Height() + 1) * line + 4, *last);
        ++line;
    };

    for (const std::vector<int32_t>& group : {std::cref(shortRange), std::cref(mediumRange), std::cref(longRange)})
    {
        for (int32_t position : group)
        {
            writeLine(*inventory.GetItemInfo(position));
        }
    }

    for (const std::shared_ptr<MCLogInventoryItem>& item : inventory.Items)
    {
        if (IsEquipment(MasterComponentList[item->MasterID].Form))
        {
            writeLine(*item);
        }
    }

    if (linesWritten != nullptr)
    {
        *linesWritten = line;
    }

    return last;
}

auto DrawVehiclePilotLine(MCLogPort& port, int32_t xPos, int32_t yPos, bool pilotRequired, bool unableToRepair)
    -> void
{
    // Yellow for a vehicle that keeps its built-in crew (the green font is the loadout lines' own colour and did not
    // stand out), red for one that needs a campaign pilot.
    MCGuiFont& font = pilotRequired ? *RedFont : *YellowFont;
    WriteText(font, port, xPos, yPos, pilotRequired ? "Pilot Required" : "No Pilot Required!");

    // A refit or ammo truck, which nothing repairs: a red line beneath.
    if (unableToRepair)
    {
        WriteText(*RedFont, port, xPos, yPos + font.Height() + 1, "UNABLE TO REPAIR!");
    }
}

auto DrawBattleRatingGauge(MCLogPort& work, int32_t rating, int32_t pilotModifier) -> void
{
    // The battle rating bar: 80 pixels at 18010, rising from y 0x58; the pilot modifier adds to it (or eats into it).
    int32_t clamped = static_cast<int32_t>(rating > 18010.0 ? 18010.0 : static_cast<double>(rating));
    int32_t bar = static_cast<int32_t>(static_cast<double>(clamped) * (1.0 / 18010.0) * 80.0);

    if (const std::shared_ptr<MCLogPort> art = LogScreenArt("lsrupm09.tga"))
    {
        art->CopyTo(work.Frame(), 0x72, 5, false);
    }

    MCPane& pane = work.Frame();
    int32_t barTop = 0x57 - bar;
    DrawLine(pane, 0x74, 0x58, 0x78, 0x58, 0xe5);
    DrawLine(pane, 0x74, barTop, 0x78, barTop, 0xe3);
    int32_t top0 = 0x58 - bar;
    DrawLine(pane, 0x73, 0x57, 0x73, top0, 0xe3);
    DrawLine(pane, 0x79, 0x57, 0x79, top0, 0xe5);

    for (int32_t x = 0x74; x <= 0x78; ++x)
    {
        DrawLine(pane, x, 0x57, x, top0, 0xe4);
    }

    DrawLine(pane, 0x74, 0x56 - bar, 0x78, 0x56 - bar, 0x10);
    VfxPixelWrite(pane, 0x73, barTop, 0x10);
    VfxPixelWrite(pane, 0x79, barTop, 0x10);

    const int32_t modifier = pilotModifier;

    if (modifier > 0)
    {
        // A good pilot: a red extension on top (up to the 18010 mark, and at least 7 pixels down from the top).
        double extra = clamped + modifier <= 18010.0 ? static_cast<double>(modifier) : 18010.0 - clamped;
        int32_t added = static_cast<int32_t>(static_cast<double>(static_cast<int32_t>(extra)) * (1.0 / 18010.0) * 80.0);
        int32_t extensionTop = 0x58 - added - bar;

        if (extensionTop < 7)
        {
            extensionTop = 0x52 - bar;
        }

        if (extensionTop != 0)
        {
            DrawLine(pane, 0x73, barTop, 0x73, extensionTop, 0xec);

            for (int32_t x = 0x74; x <= 0x78; ++x)
            {
                DrawLine(pane, x, barTop, x, extensionTop, 0xc);
            }

            DrawLine(pane, 0x79, barTop, 0x79, extensionTop, 0x54);
            DrawLine(pane, 0x74, extensionTop - 1, 0x78, extensionTop - 1, 0xec);
        }
    }
    else if (modifier < 0)
    {
        // A poor pilot: the top of the bar turns dark.
        int32_t taken = ~static_cast<int32_t>(static_cast<double>(modifier) * (1.0 / 18010.0) * 80.0);

        if (taken > bar)
        {
            taken = bar;
        }

        if (taken != 0)
        {
            DrawLine(pane, 0x74, barTop, 0x78, barTop, 0xae);
            int32_t bottom = taken - bar + 0x58;
            DrawLine(pane, 0x73, top0, 0x73, bottom, 0xae);

            for (int32_t x = 0x74; x <= 0x78; ++x)
            {
                DrawLine(pane, x, top0, x, bottom, 0xce);
            }

            DrawLine(pane, 0x79, top0, 0x79, bottom, 0xed);
        }
    }
}

// Logistics diagrams and the mech's condition (their code sits with the rows that draw them)

auto MCLogistics::DrawMechBodyLoc(MCLogMech& mech, int32_t location, MCLogPort& port, int32_t xPos, int32_t yPos)
    -> void
{
    const MCLogMech::ArmorPoints& armor = mech.Armor[location];
    int32_t percent = static_cast<int32_t>(static_cast<double>(armor.CurArmor) / armor.MaxArmor * 100.0f);

    if (location >= 1 && location <= 3)
    {
        // A torso counts its weaker side, front or rear.
        const MCLogMech::ArmorPoints& rear = mech.Armor[location + 7];
        int32_t rearPercent = static_cast<int32_t>(static_cast<double>(rear.CurArmor) / rear.MaxArmor * 100.0f);

        if (rearPercent < percent)
        {
            percent = rearPercent;
        }
    }

    int32_t state = DiagramState(percent, mech.Internals[location].CurArmor);
    DrawDiagram(GlobalLog()->MechIconShapes[mech.NameIndex].Bytes(), location, state, port, xPos, yPos);
}

auto MCLogistics::DrawVehicleBodyLoc(MCLogVehicle& vehicle, int32_t location, MCLogPort& port, int32_t xPos,
                                     int32_t yPos) -> void
{
    uint8_t maxArmor = vehicle.MaxArmorPoints[location];

    if (maxArmor == 0)
    {
        return;
    }

    int32_t percent = static_cast<int32_t>(static_cast<double>(vehicle.CurArmorPoints[location]) / maxArmor * 100.0f);
    int32_t state = DiagramState(percent, vehicle.CurInternalStructure[location]);
    DrawDiagram(GlobalLog()->VehicleIconShapes[vehicle.NameIndex].Bytes(), location, state, port, xPos, yPos);
}

auto MCLogistics::DrawPilotSkillBar(MCLogWarrior& warrior, int32_t skill, int32_t xPos, int32_t yPos, int32_t row,
                                    int32_t width, int32_t rowHeight, MCLogPort& port) -> void
{
    DrawPilotSkillBar(warrior.Skills[skill], xPos, yPos, row, width, rowHeight, port);
}

auto MCLogistics::DrawPilotSkillBar(int32_t value, int32_t xPos, int32_t yPos, int32_t row, int32_t width,
                                    int32_t rowHeight, MCLogPort& port) -> void
{
    MCPane& pane = port.Frame();
    int32_t top = row * rowHeight + yPos;
    int32_t right = xPos + width;
    // The empty bar.
    DrawLine(pane, xPos, top, right - 1, top, 0x32);
    DrawLine(pane, xPos, top + 1, xPos, top + 2, 0x32);
    DrawLine(pane, xPos + 1, top + 3, right - 1, top + 3, 0x14);
    DrawLine(pane, right, top + 1, right, top + 2, 0x14);
    DrawLine(pane, xPos + 1, top + 1, right - 1, top + 1, 0x33);
    DrawLine(pane, xPos + 1, top + 2, right - 1, top + 2, 0x33);

    if (value == 0)
    {
        return;
    }

    // The filled part.
    double scale =
        static_cast<double>(width) / (static_cast<double>(MaxPilotSkill) - static_cast<double>(MinPilotSkill));
    int32_t end =
        static_cast<int32_t>((static_cast<double>(value) - static_cast<double>(MinPilotSkill)) * scale) + xPos;
    DrawLine(pane, xPos + 1, top, end - 1, top, 0xe3);
    DrawLine(pane, xPos, top + 1, xPos, top + 2, 0xe3);
    DrawLine(pane, xPos + 1, top + 3, end - 1, top + 3, 0xe5);
    DrawLine(pane, end, top + 1, end, top + 2, 0xe5);
    DrawLine(pane, xPos + 1, top + 1, end - 1, top + 1, 0xe4);
    DrawLine(pane, xPos + 1, top + 2, end - 1, top + 2, 0xe4);
    DrawLine(pane, end + 1, top + 1, end + 1, top + 2, 0x10);
    VfxPixelWrite(pane, end, top, 0x10);
    VfxPixelWrite(pane, end, top + 3, 0x10);
}

auto MCLogMech::CalcStatus() -> float
{
    StatusValue = 0.0f;

    if ((UsesNetworkPilot() && NetworkPilot.expired()) || (!UsesNetworkPilot() && PilotIndex < 0))
    {
        return 0.0f;
    }

    float pilotFactor = 0.0f;
    std::shared_ptr<MCLogWarrior> warrior;

    if (UsesNetworkPilot())
    {
        warrior = NetworkPilot.lock();
    }
    else
    {
        GlobalLog()->AssignedWarriorList->GetWarriorInfo(PilotIndex, warrior);
    }

    if (warrior != nullptr)
    {
        pilotFactor = static_cast<float>(static_cast<double>(warrior->Skills[3]) * 0.02);
    }

    // The firepower left: the undamaged weapons' worth over all weapons' worth (0/0 without a pilot).
    double working = 0.0;
    double total = 0.0;

    for (const std::shared_ptr<MCLogInventoryItem>& item : Inventory->Items)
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
                working += static_cast<double>(value) * pilotFactor;
            }

            total += static_cast<double>(value) * pilotFactor;
        }
    }

    auto firepower = static_cast<float>(working / total);

    if (std::isnan(firepower) || firepower == 0.0f)
    {
        return StatusValue;
    }

    // The body: the head's armor, the weaker of two torso locations, the legs' and the side torsos' armor.
    auto head = static_cast<float>(static_cast<double>(Armor[0].CurArmor) / Armor[0].MaxArmor * 0.6 + 0.4);
    double weakCurrent = Armor[1].CurArmor;
    double weakMaximum = Armor[1].MaxArmor;

    if (static_cast<double>(Armor[8].CurArmor) < weakCurrent)
    {
        weakCurrent = Armor[8].CurArmor;
        weakMaximum = Armor[8].MaxArmor;
    }

    auto legs = static_cast<float>(static_cast<double>(Armor[5].CurArmor + Armor[4].CurArmor) /
                                       (Armor[5].MaxArmor + Armor[4].MaxArmor) * 0.25 +
                                   0.75);
    double sides = static_cast<double>(Armor[9].CurArmor + Armor[10].CurArmor + Armor[3].CurArmor + Armor[2].CurArmor) /
                       (Armor[10].MaxArmor + Armor[9].MaxArmor + Armor[3].MaxArmor + Armor[2].MaxArmor) * 0.25 +
                   0.75;
    double body = sides * ((weakCurrent / weakMaximum + 1.0) * 0.5) * legs * legs * head;

    if (std::isnan(body) || body == 0.0)
    {
        return StatusValue;
    }

    // The pilot's wounds.
    static constexpr float woundFactors[7] = {1.0f, 0.95f, 0.85f, 0.75f, 0.5f, 0.3f, 0.0f};
    float woundFactor = head;

    if (warrior != nullptr)
    {
        auto wounds = static_cast<int32_t>(warrior->Wounds);
        // Port fix: wounds past the table read 0 (the original read the stack beyond it).
        woundFactor = wounds >= 0 && wounds < 7 ? woundFactors[wounds] : 0.0f;
    }

    StatusValue = static_cast<float>(static_cast<double>(woundFactor) * body * firepower);
    return StatusValue;
}
