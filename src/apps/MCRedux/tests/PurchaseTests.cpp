#include "stdafx.h"
#include "MCTest.h"
#include "ScreenInput.h"
#include "TestGame.h"
#include "fakes/MCLoopbackTransport.h"
#include "gui/MCGuiSystem.h"
#include "gui/MCGuiTimerManager.h"
#include "lib/MCFitIniFile.h"
#include "lib/MCPacketFile.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCFidpSession.h"
#include "logistics/MCCompInventoryBlock.h"
#include "logistics/MCCompPurchaseBlock.h"
#include "logistics/MCInventoryBlock.h"
#include "logistics/MCLogRows.h"
#include "logistics/MCMechInventoryBlock.h"
#include "logistics/MCMechPurchaseBlock.h"
#include "logistics/MCMechRepairBlock.h"
#include "logistics/MCMissionLogisticsBridge.h"
#include "logistics/MCPilotInventoryBlock.h"
#include "logistics/MCRepairScreen.h"
#include "logistics/MCPilotPurchaseBlock.h"
#include "logistics/MCPurMechList.h"
#include "logistics/MCPurPilotList.h"
#include "logistics/MCPurVehicleList.h"
#include "logistics/MCPurchaseScreen.h"
#include "logistics/MCPurchaseDlg.h"
#include "logistics/MCSessionScreen.h"
#include "logistics/MCUnitLimits.h"
#include "logistics/MCVehiclePurchaseBlock.h"
#include "main/MCGamePaths.h"
#include "logistics/MCMainMenu.h"
#include "main/MCGameContext.h"
#include "main/MCLogistics.h"
#include "ai/MCMoveGeometry.h"
#include "network/MCMultiPlayer.h"
#include "platform/MCFileSystem.h"
#include "object/MCMasterComponent.h"
#include "object/MCObjectTypeManager.h"

// The shop and the repair bay (P3-log-2): the shop's lists, prices and stock, the unit limit, what a mech can mount,
// the repair order, the session screen's player order, and buying and selling by dragging between the panes.

using namespace MCScreenInput;

namespace
{
    /// <summary>A test context whose GUI system has a 640x480 screen window and timers (no display): for the rows.</summary>
    struct GuiContext
    {
        GuiContext()
        {
            Scope.Context().SetGuiSystem(std::make_unique<MCGuiSystem>());
            GuiSystem().ScreenWidth = 640;
            GuiSystem().ScreenHeight = 480;
            GuiSystem().TimerManager = std::make_unique<MCGuiTimerManager>();
            GuiSystem().MakeScreen(640, 480);
        }

        MCTestContextScope Scope;
    };

    /// <summary>
    /// What the shop lists need to read the retail profiles: the FastFiles, the master component list, the profile path,
    /// a GUI context for their rows, and a <c>GlobalLog()</c> with its block store and empty unit lists (no screens).
    /// </summary>
    class ShopFixture
    {
    public:
        ShopFixture()
        {
            MCTestGame::OpenFastFiles();

            if (MasterComponentList.empty())
            {
                InitMasterComponentListExcel(GamePath(ObjectPath, "compbas", ".csv"), 0xff, 1.0f, 0.0f);
            }

            ProfilePath = "data\\missions\\profiles\\";
            _Saved = GlobalLog();
            SetGlobalLog(_Logistics);
        }

        ~ShopFixture() { SetGlobalLog(_Saved); }

    private:
        GuiContext _Gui;
        std::shared_ptr<MCLogistics> _Logistics = std::make_shared<MCLogistics>();
        std::weak_ptr<MCLogistics> _Saved;

    public:
        MCLogMechList& Mechs = *_Logistics->MechList;
        MCLogVehicleList& Vehicles = *_Logistics->VehicleList;
        MCLogMechList& ForceMechs = *_Logistics->ForceMechList;
        MCLogVehicleList& ForceVehicles = *_Logistics->ForceVehicleList;
    };

    /// <summary>A pilot for hire with <paramref name="rank"/> and <paramref name="callsign"/> (no profile read).</summary>
    std::shared_ptr<MCPurPilotData> Pilot(int32_t rank, std::string_view callsign, int32_t descIndex)
    {
        auto pilot = std::make_shared<MCPurPilotData>();
        pilot->Rank = rank;
        pilot->Callsign = callsign;
        pilot->DescIndex = descIndex;
        return pilot;
    }

    /// <summary>The callsigns of <paramref name="pilots"/> in list order.</summary>
    std::vector<std::string> Callsigns(const MCPurPilotList& pilots)
    {
        std::vector<std::string> names;

        for (const auto& pilot : pilots.Pilots)
        {
            names.push_back(pilot->Callsign);
        }

        return names;
    }

    /// <summary>
    /// A mech profile's price by the shop's rule, read straight from the profile: its ResourcePoints, 40 per armor point,
    /// each item's component price and 50 per internal structure point.
    /// </summary>
    int32_t ProfilePrice(std::string_view name)
    {
        MCFitIniFile file;
        REQUIRE_EQ(file.Open(GamePath(ProfilePath, name, ".fit")), 0);
        int32_t price = 0;
        REQUIRE_EQ(file.SeekBlock("General"), 0);
        REQUIRE_EQ(file.ReadIdLong("ResourcePoints", price), 0);
        REQUIRE_EQ(file.SeekBlock("CurArmorPoints"), 0);

        for (const std::string_view location :
             {"Head", "CenterTorso", "LeftTorso", "RightTorso", "LeftArm", "RightArm", "LeftLeg", "RightLeg",
              "RearCenterTorso", "RearLeftTorso", "RearRightTorso"})
        {
            uint8_t points = 0;
            REQUIRE_EQ(file.ReadIdUChar(location, points), 0);
            price += 40 * points;
        }

        REQUIRE_EQ(file.SeekBlock("InventoryInfo"), 0);
        uint8_t other = 0;
        uint8_t weapons = 0;
        uint8_t ammo = 0;
        file.ReadIdUChar("NumOther", other);
        file.ReadIdUChar("NumWeapons", weapons);
        file.ReadIdUChar("NumAmmo", ammo);

        for (int32_t item = 0; item < other + weapons + ammo; ++item)
        {
            REQUIRE_EQ(file.SeekBlock(std::format("Item:{}", item)), 0);
            uint8_t masterID = 0;
            REQUIRE_EQ(file.ReadIdUChar("MasterID", masterID), 0);
            price += MasterComponentList[masterID].ResourcePoints;
        }

        int32_t internal = 0;

        for (const std::string_view location :
             {"Head", "CenterTorso", "LeftTorso", "RightTorso", "LeftArm", "RightArm", "LeftLeg", "RightLeg"})
        {
            REQUIRE_EQ(file.SeekBlock(location), 0);
            uint8_t points = 0;
            REQUIRE_EQ(file.ReadIdUChar("CurInternalStructure", points), 0);
            internal += points;
        }

        return price + 50 * internal;
    }

    /// <summary>The first master component of <paramref name="form"/> from <paramref name="first"/> on, or -1.</summary>
    int32_t FindComponent(MCComponentForm form, int32_t first = 0)
    {
        for (int32_t id = first; id < NumMasterComponents(); ++id)
        {
            if (MasterComponentList[id].Form == form)
            {
                return id;
            }
        }

        return -1;
    }

    /// <summary>Fills every armor and internal structure location of <paramref name="mech"/> (<paramref name="points"/> each).</summary>
    void FillMech(MCLogMech& mech, uint8_t points)
    {
        for (auto& location : mech.Armor)
        {
            location = {points, points};
        }

        for (auto& location : mech.Internals)
        {
            location = {points, points};
        }
    }
}

TEST_CASE("logistics: the session screen lists player ids in order, empty slots last")
{
    const std::array<uint32_t, 3> ids = {0x30, 0x10, 0x20};
    const auto sorted = MCSessionScreen::SortedPlayerIds(ids);
    const uint32_t none = MCSessionScreen::NoPlayer;
    CHECK(sorted == (std::array<uint32_t, MCSessionScreen::MaxPlayers>{0x10, 0x20, 0x30, none, none, none}));

    // A full session.
    const std::array<uint32_t, 6> full = {6, 5, 4, 3, 2, 1};
    CHECK(MCSessionScreen::SortedPlayerIds(full) ==
          (std::array<uint32_t, MCSessionScreen::MaxPlayers>{1, 2, 3, 4, 5, 6}));
}

TEST_CASE("logistics: a unit sells for half its value in the campaign, all of it in a single mission")
{
    REQUIRE(MultiPlayer() == nullptr);
    const bool saved = Solo;
    Solo = false;
    CHECK_EQ(MCInventoryBlock::SalePrice(2500), 1250);
    CHECK_EQ(MCInventoryBlock::SalePrice(75), 37);
    Solo = true;
    CHECK_EQ(MCInventoryBlock::SalePrice(2500), 2500);
    Solo = saved;
}

TEST_CASE("logistics: pilots for hire are listed by rank, then callsign")
{
    MCPurPilotList pilots;
    pilots.Insert(Pilot(1, "Delta", 1));
    pilots.Insert(Pilot(0, "Alpha", 2));
    pilots.Insert(Pilot(1, "Charlie", 3));
    pilots.Insert(Pilot(2, "Bravo", 4));
    CHECK(Callsigns(pilots) == (std::vector<std::string>{"Alpha", "Charlie", "Delta", "Bravo"}));
    CHECK_EQ(pilots.GetPilotCount(), 4);
    CHECK_EQ(pilots.GetVisiblePilotCount(), 4);

    // Hiring one takes it off the visible list but not off the list.
    pilots.SetPilotStatus(3, MCPurPilotData::Hired);
    CHECK_EQ(pilots.GetVisiblePilotCount(), 3);
    std::shared_ptr<MCPurPilotData> found;
    REQUIRE_EQ(pilots.GetPilotInfo(1, found), 0);
    CHECK_EQ(found->Status, MCPurPilotData::Hired);
    CHECK_EQ(pilots.GetPilotInfo(4, found), -1);
    pilots.SetPilotStatus(4, MCPurPilotData::OffShop);
    CHECK_EQ(pilots.GetVisiblePilotCount(), 2);

    // Original behaviour (OB-165): the callsign walk ignores rank, so a lower-ranked pilot with a later callsign goes
    // after the higher-ranked ones it passes.
    MCPurPilotList quirk;
    quirk.Insert(Pilot(1, "Bravo", 1));
    quirk.Insert(Pilot(0, "Zulu", 2));
    CHECK(Callsigns(quirk) == (std::vector<std::string>{"Bravo", "Zulu"}));
}

TEST_CASE("logistics: the unit limit caps a purchase at the room left")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    ShopFixture shop;
    // Units with no profile behind them: only their number counts.
    auto fill = [](auto& units, size_t count)
    {
        using Unit = typename std::remove_reference_t<decltype(units)>::value_type::element_type;
        units.clear();

        for (size_t i = 0; i < count; ++i)
        {
            units.push_back(std::make_unique<Unit>());
        }
    };

    fill(shop.Mechs.Mechs, 30);
    fill(shop.Vehicles.Vehicles, 10);
    fill(shop.ForceMechs.Mechs, 3);
    fill(shop.ForceVehicles.Vehicles, 2);
    CHECK_EQ(NumUnits(), 45);
    CHECK_EQ(MaxPurchase(10), 5);
    CHECK_EQ(MaxPurchase(3), 3);
    CHECK_EQ(MaxPurchase(5), 5);
    // Unlimited stock (-1) is capped by the room.
    CHECK_EQ(MaxPurchase(-1), 5);
    CHECK(!CheckMaxUnits());
    fill(shop.Mechs.Mechs, 35);
    CHECK_EQ(MaxPurchase(10), 0);
}

TEST_CASE("game: the shop prices a mech by its profile and keeps its stock")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    ShopFixture shop;
    MCPurMechList mechs;
    mechs.AddMech("PM100100", 2, "PM100100", 0, "PM100100", 1);
    REQUIRE_EQ(mechs.GetMechCount(), 1);
    std::shared_ptr<MCPurMech> mech;
    REQUIRE_EQ(mechs.GetMechInfo(0, mech), 0);
    CHECK_EQ(mech->Variants[0]->Cost, ProfilePrice("PM100100"));
    CHECK_EQ(mech->Variants[0]->Name, std::string("Commando A"));
    CHECK_EQ(mech->Variants[0]->NumAvailable, 2);
    CHECK_EQ(mech->Variants[1]->NumAvailable, 1);
    CHECK_EQ(mech->Variants[2]->NumAvailable, 0);
    CHECK_EQ(mech->Block->CurVariant, 0);

    // Stock changes add up and stop at none.
    CHECK_EQ(mechs.ModMech("PM100100", -5, 3, 1), 0);
    CHECK_EQ(mech->Variants[0]->NumAvailable, 0);
    CHECK_EQ(mech->Variants[1]->NumAvailable, 2);
    CHECK_EQ(mech->Variants[2]->NumAvailable, 3);
    CHECK_EQ(mechs.ModMech("PM999999", 1, 1, 1), -1);

    // A mech out of its first variant shows the next one in stock; the newest mech comes first.
    mechs.AddMech("PM100100", 0, "PM100100", 0, "PM100100", 4);
    REQUIRE_EQ(mechs.GetMechInfo(0, mech), 0);
    CHECK_EQ(mech->Block->CurVariant, 1);
    CHECK_EQ(mech->Variants[1]->NumAvailable, 4);
    mechs.Clear();
    CHECK_EQ(mechs.GetMechCount(), 0);
}

TEST_CASE("game: the shop lists vehicles by tonnage and keeps their stock")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    ShopFixture shop;
    MCPurVehicleList vehicles;

    for (const std::string_view name : {"PV20500", "PV20000", "PV21000", "PV20100"})
    {
        vehicles.AddVehicle(name, 1);
    }

    REQUIRE_EQ(vehicles.GetVehicleCount(), 4);

    for (size_t i = 1; i < vehicles.Vehicles.size(); ++i)
    {
        MCTest::Scope scope(std::format("vehicle {}", i));
        CHECK(vehicles.Vehicles[i - 1]->Data->CurTonnage <= vehicles.Vehicles[i]->Data->CurTonnage);
    }

    // A vehicle's price is its own plus its components'.
    for (const auto& vehicle : vehicles.Vehicles)
    {
        MCTest::Scope scope(vehicle->Data->FileName);
        int32_t price = vehicle->Data->BaseCost;

        for (const std::shared_ptr<MCLogInventoryItem>& item : vehicle->Data->Inventory->Items)
        {
            price += MasterComponentList[item->MasterID].ResourcePoints * item->Count;
        }

        CHECK_EQ(vehicle->Data->Cost, price);
    }

    CHECK_EQ(vehicles.ModVehicle("PV20000", 3), 0);
    CHECK_EQ(vehicles.ModVehicle("PV20000", -10), 0);
    std::shared_ptr<MCPurVehicle> found;

    for (int32_t i = 0; i < vehicles.GetVehicleCount(); ++i)
    {
        vehicles.GetVehicleInfo(i, found);

        if (found->Data->FileName == "PV20000")
        {
            break;
        }
    }

    CHECK_EQ(found->Data->NumAvailable, 0);
    CHECK_EQ(vehicles.ModVehicle("PV99999", 1), -1);
}

TEST_CASE("shop stock: a negative stock is unlimited and always allows a purchase")
{
    CHECK(StockAllows(UnlimitedStock, 1));
    CHECK(StockAllows(UnlimitedStock, 40));
    CHECK(StockAllows(3, 3));
    CHECK(!StockAllows(2, 3));
    CHECK(!StockAllows(0, 1));
    MCPurVehicleData data;
    data.NumAvailable = UnlimitedStock;
    CHECK(data.Unlimited());
    data.NumAvailable = 0;
    CHECK(!data.Unlimited());
}

TEST_CASE("game: the campaign vehicle shop preserves and replenishes limited stock")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    ShopFixture shop;
    MCLogistics& logistics = *GlobalLog();
    logistics.PurVehicleList = std::make_unique<MCPurVehicleList>();
    // The campaign's own early shop: a few vehicles with real counts.
    logistics.PurVehicleList->AddVehicle("pv21800", 0);
    logistics.PurVehicleList->AddVehicle("pv20000", 1);
    REQUIRE_EQ(logistics.PurVehicleList->GetVehicleCount(), 2);

    // Every authored mission boundary, including MIS0302 before MIS0301.
    struct Rule { const char* name; int32_t first; int32_t limit; };
    const Rule rules[] = {
        {"pv20000",0,2},{"pv31900",0,2},{"pv20500",0,2},{"pv33800",0,2},
        {"pv32300",0,2},{"pv22900",0,2},{"pv22800",0,2},{"pv21900",0,2},
        {"pv20900",3,2},{"pv21700",5,1},{"pv21800",5,2},{"pv21400",5,2},{"pv20800",5,2},
        {"pv20100",7,2},{"pv33300",7,2},{"pv22100",7,2},{"pv33500",7,2},
        {"pv21000",13,1},{"pv33400",13,2},{"pv22000",17,2},{"pv21300",17,2},
        {"pv33700",17,2},{"pv33600",19,1},
    };
    const auto special = [](int mission, std::string_view name)
    {
        return (mission == 1 && (name == "pv22000" || name == "pv20100" || name == "pv33500")) ||
               (mission == 6 && (name == "pv22000" || name == "pv33700" || name == "pv21300" || name == "pv21000")) ||
               (mission == 7 && (name == "pv21300" || name == "pv33700")) ||
               (mission == 9 && (name == "pv22000" || name == "pv21000"));
    };
    // The refit truck and the ammo truck are sold only in the first mission of each operation (MIS0101, MIS0201, MIS0301,
    // MIS0401, MIS0501: scenarios 0, 6, 13, 18, 24), one of each; their rows above do not apply.
    const auto truckStock = [](int mission, std::string_view name)
    {
        const bool truck = name == "pv32300" || name == "pv33800";
        const bool operationStart = mission == 0 || mission == 6 || mission == 13 || mission == 18 || mission == 24;
        return truck ? std::optional<int>(operationStart ? 1 : 0) : std::nullopt;
    };
    for (int mission = 0; mission < 30; ++mission)
    {
        logistics.CurrentMission = mission;
        CHECK_EQ(logistics.ApplyCampaignVehicleShop(), 23);
        for (const auto& rule : rules)
        {
            const auto found = std::ranges::find_if(logistics.PurVehicleList->Vehicles, [&](const auto& vehicle)
                                                    { return vehicle->Data->FileName == rule.name; });
            const int expected = truckStock(mission, rule.name).value_or(
                (mission >= rule.first ? rule.limit : 0) + (special(mission, rule.name) ? 1 : 0));
            CHECK(found != logistics.PurVehicleList->Vehicles.end());
            if (found != logistics.PurVehicleList->Vehicles.end())
            {
                CHECK_EQ((*found)->Data->NumAvailable, expected);
            }
        }
    }
    // Same-mission restoration retains a purchase; the next mission expires special stock.
    logistics.CurrentMission = 1;
    logistics.ApplyCampaignVehicleShop();
    CHECK_EQ(logistics.PurVehicleList->ModVehicle("pv22000", -1), 0);
    logistics.ApplyCampaignVehicleShop(MCLogistics::CampaignVehicleShopFile, true, 3);
    auto findStock = [&](std::string_view name)
    {
        const auto found = std::ranges::find_if(logistics.PurVehicleList->Vehicles, [&](const auto& vehicle)
                                                { return vehicle->Data->FileName == name; });
        return found == logistics.PurVehicleList->Vehicles.end() ? -1 : (*found)->Data->NumAvailable;
    };
    CHECK_EQ(findStock("pv22000"), 0);
    logistics.CurrentMission = 2;
    logistics.ApplyCampaignVehicleShop();
    CHECK_EQ(findStock("pv22000"), 0);

    // One of each truck at the start of an operation: buying one leaves none in that mission (also when the shop is
    // rebuilt from the save), none are sold in the missions between, and the next operation's first mission has one again.
    logistics.CurrentMission = 0;
    logistics.ApplyCampaignVehicleShop();
    CHECK_EQ(findStock("pv33800"), 1);
    CHECK_EQ(findStock("pv32300"), 1);
    CHECK_EQ(logistics.PurVehicleList->ModVehicle("pv33800", -1), 0);
    logistics.ApplyCampaignVehicleShop(MCLogistics::CampaignVehicleShopFile, true, 3);
    CHECK_EQ(findStock("pv33800"), 0);
    CHECK_EQ(findStock("pv32300"), 1);
    logistics.CurrentMission = 1;
    logistics.ApplyCampaignVehicleShop(MCLogistics::CampaignVehicleShopFile, true, 3);
    CHECK_EQ(findStock("pv33800"), 0);
    CHECK_EQ(findStock("pv32300"), 0);
    logistics.CurrentMission = 6;
    logistics.ApplyCampaignVehicleShop();
    CHECK_EQ(findStock("pv33800"), 1);
    CHECK_EQ(findStock("pv32300"), 1);

    // Version 2 had all vehicles stocked: one prior purchase consumes a one-unit special.
    logistics.CurrentMission = 29;
    logistics.ApplyCampaignVehicleShop();
    CHECK_EQ(logistics.PurVehicleList->ModVehicle("pv22000", -1), 0);
    logistics.CurrentMission = 1;
    logistics.ApplyCampaignVehicleShop(MCLogistics::CampaignVehicleShopFile, true, 2);
    CHECK_EQ(findStock("pv22000"), 0);
    CHECK_EQ(findStock("pv20100"), 1);
    CHECK_EQ(findStock("pv21700"), 0);
    logistics.ApplyCampaignVehicleShop(MCLogistics::CampaignVehicleShopFile, true, 3);
    CHECK_EQ(findStock("pv22000"), 0);

    // Version 1 used two units even for the missile types.
    logistics.CurrentMission = 29;
    logistics.ApplyCampaignVehicleShop();
    for (const auto& vehicle : logistics.PurVehicleList->Vehicles)
    {
        vehicle->Data->NumAvailable = 2;
    }
    logistics.PurVehicleList->ModVehicle("pv21000", -1);
    logistics.CurrentMission = 6;
    logistics.ApplyCampaignVehicleShop(MCLogistics::CampaignVehicleShopFile, true, 1);
    CHECK_EQ(findStock("pv21000"), 0);

    // A version-3 save from the shorter catalog has no locked rows. Reconstruct them at zero,
    // without replenishing an offer that was present and sold out in that same mission.
    logistics.CurrentMission = 1;
    logistics.ApplyCampaignVehicleShop();
    CHECK_EQ(logistics.PurVehicleList->ModVehicle("pv22000", -1), 0);
    std::erase_if(logistics.PurVehicleList->Vehicles, [](const auto& vehicle)
                  { return vehicle->Data->NumAvailable == 0 && vehicle->Data->FileName != "pv22000"; });
    CHECK_EQ(logistics.ApplyCampaignVehicleShop(MCLogistics::CampaignVehicleShopFile, true, 3), 23);
    CHECK_EQ(findStock("pv22000"), 0);
    CHECK_EQ(findStock("pv21700"), 0);
    logistics.CurrentMission = 17;
    logistics.ApplyCampaignVehicleShop();
    CHECK_EQ(findStock("pv22000"), 2);

    // A guest must not apply even a host-shaped purchase commit for a zero-stock row.
    logistics.CurrentMission = 0;
    logistics.ApplyCampaignVehicleShop();
    auto multiplayer = std::make_shared<MCMultiPlayer>();
    multiplayer->CooperativeCampaign = true;
    multiplayer->IsHost = false;
    multiplayer->HostID = 42;
    MCGameContext::Current().SetMultiPlayer(multiplayer);
    logistics.PurchaseDialog = MCMakeGui<MCPurchaseDlg>();
    MCMPCampaignPurchaseMessage commit{};
    FillCampaignPurchaseMessage(commit, 0, static_cast<uint8_t>(MCCampaignPurchaseKind::Vehicle), 1, "pv22000");
    commit.Sequence = 1;
    commit.FirstMechID = 100;
    commit.MechIDCount = 1;
    const int32_t balance = ResourcePoints;
    const int32_t owned = logistics.VehicleList->GetVehicleCount();
    logistics.HandleCampaignPurchaseCommit(42, std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(&commit), sizeof(commit)));
    CHECK_EQ(ResourcePoints, balance);
    CHECK_EQ(logistics.VehicleList->GetVehicleCount(), owned);
    CHECK_EQ(findStock("pv22000"), 0);
    CHECK_EQ(multiplayer->LastCampaignPurchaseSequence, 0u);
    MCGameContext::Current().SetMultiPlayer(nullptr);

    // A file that is not there leaves the shop as it was.
    CHECK_EQ(logistics.ApplyCampaignVehicleShop("nosuchpur"), -1);

    // The MCX campaign (Planet 1) runs the same schedule on its 12 missions, each Gold scenario index scaled by 12/30
    // and rounded (listed here independently of the code): rows first sold at Gold 0, 3, 5, 7, 13, 17 and 19 are first
    // sold at MCX 0, 1, 2, 3, 5, 7 and 8; the one-mission offers of Gold 1, 6, 7 and 9 are at MCX 0, 2, 3 and 4; the
    // trucks (one each) are on sale in the first mission of each of its three operations, MCX 0, 4 and 8.
    const int32_t planet = CurPlanet;
    const int32_t savedMission = logistics.CurrentMission;
    CurPlanet = 1;
    const auto mcxFirst = [](int goldFirst)
    {
        switch (goldFirst)
        {
            case 0: return 0;
            case 3: return 1;
            case 5: return 2;
            case 7: return 3;
            case 13: return 5;
            case 17: return 7;
            default: return 8;
        }
    };
    const auto mcxSpecial = [](int mission, std::string_view name)
    {
        return (mission == 0 && (name == "pv22000" || name == "pv20100" || name == "pv33500")) ||
               (mission == 2 && (name == "pv22000" || name == "pv33700" || name == "pv21300" || name == "pv21000")) ||
               (mission == 3 && (name == "pv21300" || name == "pv33700")) ||
               (mission == 4 && (name == "pv22000" || name == "pv21000"));
    };
    for (int mission = 0; mission < 12; ++mission)
    {
        logistics.CurrentMission = mission;
        CHECK_EQ(logistics.ApplyCampaignVehicleShop(), 23);
        const bool operationStart = mission == 0 || mission == 4 || mission == 8;
        for (const auto& rule : rules)
        {
            const std::string_view name = rule.name;
            const bool truck = name == "pv32300" || name == "pv33800";
            const int expected = truck ? (operationStart ? 1 : 0)
                                       : (mission >= mcxFirst(rule.first) ? rule.limit : 0) +
                                             (mcxSpecial(mission, name) ? 1 : 0);
            CHECK_EQ(findStock(name), expected);
            // From MCX0301 on every vehicle that is not one of the trucks is on sale.
            if (mission >= 8 && !truck)
            {
                CHECK(findStock(name) > 0);
            }
        }
    }

    // A purchase in an MCX mission is remembered when that mission's shop is set up again, and the next mission
    // restocks.
    logistics.CurrentMission = 2;
    logistics.ApplyCampaignVehicleShop();
    CHECK_EQ(findStock("pv21800"), 2);
    logistics.PurVehicleList->ModVehicle("pv21800", -1);
    logistics.ApplyCampaignVehicleShop(MCLogistics::CampaignVehicleShopFile, true, 3);
    CHECK_EQ(findStock("pv21800"), 1);
    logistics.CurrentMission = 3;
    logistics.ApplyCampaignVehicleShop();
    CHECK_EQ(findStock("pv21800"), 2);
    CurPlanet = planet;
    logistics.CurrentMission = savedMission;
}

TEST_CASE("game: the expansion's campaign files carry what the co-op launch and scenario generator read")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    ShopFixture shop;

    // The expansion's master list: twelve missions in three operations of four, all on the second planet.
    MCFitIniFile master;
    REQUIRE_EQ(master.Open(GamePath(MissionPath, "xmechcmdr1", ".fit")), 0);
    REQUIRE_EQ(master.SeekBlock("Scenarios"), 0);
    const auto count = master.Read<uint32_t>("numScenarios");
    REQUIRE(count.has_value());
    CHECK_EQ(*count, 12u);

    for (uint32_t index = 0; index < *count; ++index)
    {
        const auto name = master.Read<std::string>(std::format("Scenario{}", index));
        REQUIRE(name.has_value());
        CHECK_EQ(*name, std::format("MCX0{}0{}", index / 4 + 1, index % 4 + 1));

        // The generator copies the mission up to its [Campaign] block and reads these from it.
        MCFitIniFile mission;
        REQUIRE_EQ(mission.Open(GamePath(MissionPath, *name, ".fit")), 0);
        REQUIRE_EQ(mission.SeekBlock("Planet"), 0);
        CHECK_EQ(mission.Read<int32_t>("Setting").value_or(-1), 1);
        CHECK_EQ(mission.SeekBlock("Artillery"), 0);
        CHECK_EQ(mission.SeekBlock("DropZone0"), 0);
        CHECK_EQ(mission.SeekBlock("Parts"), 0);
        CHECK_EQ(mission.SeekBlock("Campaign"), 0);
        // A "Null" support count (MCX0101) reads as no strikes there, not as an error the generator stops on.
        CHECK_EQ(mission.SeekBlock("Artillery"), 0);
        CHECK(mission.Read<int32_t>("NumSmallStrikes").value_or(0) >= 0);
    }

    // The expansion's shop is the 7-vehicle list the co-op roster replaces; its mission blocks are still read.
    MCFitIniFile shopFile;
    REQUIRE_EQ(shopFile.Open(GamePath(MissionPath, "xpur", ".fit")), 0);

    // The start files: the expansion's names the second planet (so the party's lobby switches to its campaign),
    // the Gold campaign's names none or the first.
    const std::string savedSavePath = SavePath;
    SavePath = "data\\savegame\\";
    const auto planetOf = [](std::string_view name) -> int32_t
    {
        MCPacketFile packet;
        MCFitIniFile file;
        if (packet.Open(GamePath(SavePath, name, ".pkk")) != 0 || packet.SeekPacket(0) != 0 ||
            file.Open(packet, packet.GetPacketSize()) != 0)
        {
            return -2;
        }

        return file.SeekBlock("Planet") == 0 ? file.Read<int32_t>("Setting").value_or(0) : 0;
    };
    const int32_t expansionPlanet = planetOf("xstart0");
    const int32_t goldPlanet = planetOf("start0");
    SavePath = savedSavePath;
    CHECK_EQ(expansionPlanet, 1);
    CHECK_EQ(goldPlanet, 0);
}

TEST_CASE("game: host prices co-op vehicle repair requests before changing company state")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    ShopFixture shop;
    MCLogistics& logistics = *GlobalLog();

    struct WalletScope
    {
        int32_t Saved = ResourcePoints;

        ~WalletScope() { ResourcePoints = Saved; }
    } walletScope;

    // The profiles written and parsed by the real request handler stay in a disposable overlay, never the install.
    const auto gameRoot = MCFileSystem::GameRoot();
    auto files = std::make_unique<MCDiskFileSource>();
    files->SetGameRoot(gameRoot);
    files->SetUserRoot(std::filesystem::temp_directory_path() / "mc_vehicle_repair_request_user");
    MCGameContext::Current().SetFiles(std::move(files));
    MCGameContext::Current().SetNet(std::make_unique<MCLoopbackTransport>());
    auto multiplayer = std::make_shared<MCMultiPlayer>();
    MCGameContext::Current().SetMultiPlayer(multiplayer);
    REQUIRE_EQ(multiplayer->Start(), 0);
    multiplayer->SessionManager->ConnectTcp("127.0.0.1:28896");
    MCFidpSession session(MultiPlayerAppGuid);
    session.SetName("vehicle repair billing test");
    REQUIRE_EQ(multiplayer->SessionManager->HostSession(session, "Host"), 0);
    multiplayer->HostID = multiplayer->SessionManager->MyPlayer()->Id;
    multiplayer->IsHost = true;
    multiplayer->CooperativeCampaign = true;

    MCFitIniFile profile;
    REQUIRE_EQ(profile.Open(GamePath(ProfilePath, "pv20500", ".fit")), 0);
    auto vehicle = shop.ForceVehicles.AddVehicle(profile, false, false, false);
    MCLogVehicleList proposedVehicles;
    auto proposed = proposedVehicles.AddVehicle(profile, false, false, false);
    REQUIRE(vehicle != nullptr && proposed != nullptr);
    vehicle->CooperativeMechID = proposed->CooperativeMechID = 71;
    vehicle->CooperativeOwnerSlot = proposed->CooperativeOwnerSlot = 1;
    const uint32_t guestID = multiplayer->HostID + 1;
    vehicle->CooperativeOwnerID = guestID;
    logistics.InternalCost = 5;
    logistics.ArmorCost = 2;
    ResourcePoints = 1000;
    REQUIRE(!vehicle->NeedsRepair());
    REQUIRE(vehicle->MaxInternalStructure[0] >= 1 && vehicle->MaxArmorPoints[0] >= 4);
    vehicle->CurInternalStructure[0] -= 1;
    vehicle->CurArmorPoints[0] -= 3;
    const auto damagedStructure = vehicle->CurInternalStructure;
    const auto damagedArmor = vehicle->CurArmorPoints;

    const auto makeRequest = [&](int32_t wallet)
    {
        REQUIRE_EQ(MCMissionLogisticsBridge::LogisticsVehicleProfileWriter("repair_request", *proposed, false), 0);
        MCFile file;
        REQUIRE_EQ(file.Open(GamePath(SaveTempPath, "repair_request", ".fit")), 0);
        std::vector<uint8_t> profileBytes(file.GetLength());
        REQUIRE_EQ(file.Read(profileBytes), static_cast<int32_t>(profileBytes.size()));
        REQUIRE(profileBytes.size() <= std::numeric_limits<uint16_t>::max());
        MCMPUnitProfileMessage request{};
        request.UnitIndex = 71;
        request.ProfileSize = static_cast<uint16_t>(profileBytes.size());
        request.CampaignRevision = multiplayer->CooperativeCampaignRevision;
        request.SharedResourcePoints = wallet;
        std::vector<uint8_t> bytes(sizeof(request) + profileBytes.size());
        std::memcpy(bytes.data(), &request, sizeof(request));
        std::memcpy(bytes.data() + sizeof(request), profileBytes.data(), profileBytes.size());
        return bytes;
    };
    const auto expectRejected = [&](int32_t wallet)
    {
        const int32_t balance = ResourcePoints;
        const uint32_t revision = multiplayer->CooperativeCampaignRevision;
        const auto structure = vehicle->CurInternalStructure;
        const auto armor = vehicle->CurArmorPoints;
        const auto inventory = vehicle->Inventory.get();
        logistics.HandleCampaignUnitProfileRequest(guestID, makeRequest(wallet));
        CHECK_EQ(ResourcePoints, balance);
        CHECK_EQ(multiplayer->CooperativeCampaignRevision, revision);
        CHECK(vehicle->CurInternalStructure == structure);
        CHECK(vehicle->CurArmorPoints == armor);
        CHECK(vehicle->Inventory.get() == inventory);
        CHECK(logistics.ComponentInventory->Items.empty());
    };

    // One structure point and three armor points cost exactly 11 RP on the host, not the guest's claimed bill.
    expectRejected(1000);
    expectRejected(990);
    expectRejected(988);
    ResourcePoints = 10;
    expectRejected(0);
    ResourcePoints = 1000;
    logistics.InternalCost = std::numeric_limits<int32_t>::max();
    expectRejected(1000);
    logistics.InternalCost = -1;
    expectRejected(1000);
    logistics.InternalCost = 5;

    // A partial Repair All that used the last available funds is valid too: one structure point for 5 RP.
    proposed->CurInternalStructure = damagedStructure;
    proposed->CurArmorPoints = damagedArmor;
    ++proposed->CurInternalStructure[0];
    ResourcePoints = 5;
    logistics.HandleCampaignUnitProfileRequest(guestID, makeRequest(0));
    CHECK_EQ(ResourcePoints, 0);
    CHECK(vehicle->CurInternalStructure == proposed->CurInternalStructure);
    CHECK(vehicle->CurArmorPoints == damagedArmor);
    CHECK_EQ(multiplayer->CooperativeCampaignRevision, 1u);

    // Reject attempts to trade added damage for a lower repair bill.
    proposed->CurInternalStructure = damagedStructure;
    ResourcePoints = 1000;
    expectRejected(1000);

    // Finish the remaining 6 RP of repairs, then replay the accepted request: no second debit or application.
    proposed->CurInternalStructure = vehicle->MaxInternalStructure;
    proposed->CurArmorPoints = vehicle->MaxArmorPoints;
    const auto accepted = makeRequest(994);
    logistics.HandleCampaignUnitProfileRequest(guestID, accepted);
    CHECK_EQ(ResourcePoints, 994);
    CHECK(!vehicle->NeedsRepair());
    CHECK_EQ(multiplayer->CooperativeCampaignRevision, 2u);
    const auto repairedInventory = vehicle->Inventory.get();
    logistics.HandleCampaignUnitProfileRequest(guestID, accepted);
    CHECK_EQ(ResourcePoints, 994);
    CHECK_EQ(multiplayer->CooperativeCampaignRevision, 2u);
    CHECK(vehicle->Inventory.get() == repairedInventory);

    // Deploy/profile synchronization without a repair has a zero bill and must keep the wallet unchanged.
    logistics.HandleCampaignUnitProfileRequest(guestID, makeRequest(994));
    CHECK_EQ(ResourcePoints, 994);
    CHECK_EQ(multiplayer->CooperativeCampaignRevision, 3u);
}

TEST_CASE("game: a mech mounts a component its free tonnage, one of each equipment and its chassis allow")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    ShopFixture shop;
    const int32_t weapon = FindComponent(MCComponentForm::WeaponEnergy);
    const int32_t ecm = FindComponent(MCComponentForm::Ecm);
    const int32_t sensor = FindComponent(MCComponentForm::Sensor);
    REQUIRE(weapon >= 0 && ecm >= 0 && sensor >= 0);

    MCLogMech mech;
    mech.Inventory = std::make_unique<MCInventoryList>();
    MCInventoryList& inventory = *mech.Inventory;
    mech.CurTonnage = 30.0f;
    mech.UsedTonnage = 25.0f;
    mech.NameIndex = 4;
    const auto id = [](int32_t value) { return static_cast<uint8_t>(value); };

    // Five tons free.
    CHECK(MCCompInventoryBlock::CanMount(id(weapon), 5.0f, mech));
    CHECK(!MCCompInventoryBlock::CanMount(id(weapon), 5.5f, mech));
    CHECK(!MCCompInventoryBlock::CanMount(id(weapon), 0.0f, std::nullopt));

    // One ECM: a second is refused, a sensor still fits.
    inventory.AddItem(id(ecm), inventory.CreateStat(0, 0, 0, 1, 0xff), false);
    CHECK(!MCCompInventoryBlock::CanMount(id(ecm), 0.0f, mech));
    CHECK(MCCompInventoryBlock::CanMount(id(sensor), 0.0f, mech));

    // The restricted components fit only the mechs of name index 5, 14 and 16.
    for (uint8_t restricted : RestrictedComps)
    {
        MCTest::Scope scope(std::format("component {}", restricted));

        if (IsEquipment(MasterComponentList[restricted].Form))
        {
            continue;
        }

        mech.NameIndex = 4;
        CHECK(!MCCompInventoryBlock::CanMount(restricted, 0.0f, mech));

        for (int32_t allowed : {5, 14, 16})
        {
            mech.NameIndex = allowed;
            CHECK(MCCompInventoryBlock::CanMount(restricted, 0.0f, mech));
        }
    }
}

TEST_CASE("logistics: armor repair fills the head first, then the most damaged location")
{
    const auto owned = std::make_shared<MCLogMech>();
    MCLogMech& mech = *owned;
    FillMech(mech, 12);
    mech.Armor[0] = {9, 6};
    // The left arm at half, the center torso at three quarters (it counts a fifth more damaged: 60%).
    mech.Armor[4] = {12, 6};
    mech.Armor[1] = {16, 12};
    GuiContext gui;
    MCMechRepairBlock block;
    block.SetMech(owned);

    // Three points all go to the head.
    block.RepairArmor(3);
    CHECK_EQ(mech.Armor[0].CurArmor, 9);
    CHECK_EQ(mech.Armor[4].CurArmor, 6);
    CHECK_EQ(mech.Armor[1].CurArmor, 12);

    // Then the left arm (50%, 58%), the center torso (60%), the center torso (65% < the arm's 67%), the left arm.
    block.RepairArmor(2);
    CHECK_EQ(mech.Armor[4].CurArmor, 8);
    CHECK_EQ(mech.Armor[1].CurArmor, 12);
    block.RepairArmor(3);
    CHECK_EQ(mech.Armor[1].CurArmor, 14);
    CHECK_EQ(mech.Armor[4].CurArmor, 9);

    // A head point short goes there before the rest.
    mech.Armor[0].CurArmor = 8;
    block.RepairArmor(1);
    CHECK_EQ(mech.Armor[0].CurArmor, 9);
    CHECK_EQ(mech.Armor[4].CurArmor, 9);

    // A negative count repairs it all.
    block.RepairArmor(-1);

    for (const auto& location : mech.Armor)
    {
        CHECK_EQ(location.CurArmor, location.MaxArmor);
    }

    block.SetMech({});
}

TEST_CASE("logistics: internal structure repair goes to the most damaged location")
{
    const auto owned = std::make_shared<MCLogMech>();
    MCLogMech& mech = *owned;
    FillMech(mech, 6);
    // The head at a third counts 30% more damaged (23%); the left arm at a third counts as it is.
    mech.Internals[0] = {3, 1};
    mech.Internals[4] = {6, 2};
    GuiContext gui;
    MCMechRepairBlock block;
    block.SetMech(owned);
    block.RepairInternal(1);
    CHECK_EQ(mech.Internals[0].CurArmor, 2);
    CHECK_EQ(mech.Internals[4].CurArmor, 2);
    // The head at two thirds counts 47%; the arm's 33% is lower.
    block.RepairInternal(1);
    CHECK_EQ(mech.Internals[0].CurArmor, 2);
    CHECK_EQ(mech.Internals[4].CurArmor, 3);
    block.RepairInternal(-1);

    for (const auto& location : mech.Internals)
    {
        CHECK_EQ(location.CurArmor, location.MaxArmor);
    }

    block.SetMech({});
}

TEST_CASE("game: the repair bay lists weapons by damage, lowest first")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    ShopFixture shop;
    // Three weapons with different damage, in the inventory in id order.
    std::vector<int32_t> ids;

    for (int32_t id = 0; id < NumMasterComponents() && ids.size() < 3; ++id)
    {
        const MCComponentForm form = MasterComponentList[id].Form;
        const bool newDamage = std::ranges::none_of(
            ids, [id](int32_t other) { return MasterComponentList[other].Damage == MasterComponentList[id].Damage; });

        if (IsWeapon(form) && newDamage)
        {
            ids.push_back(id);
        }
    }

    REQUIRE_EQ(ids.size(), size_t{3});
    MCInventoryList inventory;

    for (int32_t id : ids)
    {
        inventory.AddItem(static_cast<uint8_t>(id), inventory.CreateStat(0, 0, 0, 1, 0xff), false);
    }

    std::vector<int32_t> entries = {0, 1, 2};
    std::vector<int32_t> hits = {10, 20, 30};
    MCMechRepairBlock::SortByDamage(entries, hits, inventory);
    auto damage = [&inventory](int32_t entry)
    { return MasterComponentList[inventory.GetMasterIDFromIndex(entry)].Damage; };
    CHECK(damage(entries[0]) < damage(entries[1]));
    CHECK(damage(entries[1]) < damage(entries[2]));

    // Each damage figure stays with its entry.
    for (size_t i = 0; i < entries.size(); ++i)
    {
        CHECK_EQ(hits[i], 10 * (entries[i] + 1));
    }
}

namespace
{
    /// <summary>Runs the logistics screens for two seconds: a screen change or a dialog settles.</summary>
    void Settle()
    {
        for (int32_t frame = 0; frame < 30; frame++)
        {
            MCTestGame::RunFrame(1.0f / 15.0f);
        }
    }

    /// <summary>The purchase dialog's accept button.</summary>
    void Accept()
    {
        Click(316, 299);
        Settle();
    }

    /// <summary>The store's first row dragged onto the inventory.</summary>
    void BuyFirst()
    {
        Drag(300, 80, 100, 200);
        Settle();
    }

    /// <summary>The inventory's first row dragged onto the store.</summary>
    void SellFirst()
    {
        Drag(100, 120, 300, 200);
        Settle();
    }

    /// <summary><paramref name="pilot"/>'s inventory row dragged onto the unit pane's first row.</summary>
    void DragPilot(MCLogWarrior& pilot)
    {
        REQUIRE(pilot.InventoryBlock != nullptr);
        MCPilotInventoryBlock& row = *pilot.InventoryBlock;
        Drag(row.GlobalX() + 40, row.GlobalY() + row.Height() / 2, 300, 60);
    }

    /// <summary>The unit in inventory row 0 of <paramref name="list"/>, if any.</summary>
    std::shared_ptr<MCLogMech> FirstInventoryMech(MCLogMechList& list)
    {
        for (const std::shared_ptr<MCLogMech>& mech : list.Mechs)
        {
            if (mech->InventoryBlock != nullptr && mech->InventoryBlock->ListIndex == 0)
            {
                return mech;
            }
        }

        return nullptr;
    }
}

TEST_CASE_ISOLATED("game: the purchase screen buys and sells mechs, vehicles, components and pilots by dragging")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    Settle();
    NewCampaign();
    Settle();
    GlobalLog()->SetUpPurchaseScreen(true);
    Settle();
    REQUIRE(GlobalLog()->CurrentScreen() == GlobalLog()->PurchaseScreen);
    ResourcePoints = 100000;

    // A mech: the shown variant's price, one more in the inventory, one less in stock.
    {
        MCTest::Scope scope("mech");
        MCPurMech& purMech = *GlobalLog()->PurMechList->Mechs.front();

        for (const auto& variant : purMech.Variants)
        {
            variant->NumAvailable = 2;
        }

        const MCPurMechData& shown = *purMech.Variants[static_cast<size_t>(purMech.Block->CurVariant)];
        const int32_t mechs = GlobalLog()->MechList->GetMechCount();
        BuyFirst();
        Accept();
        CHECK_EQ(GlobalLog()->MechList->GetMechCount(), mechs + 1);
        CHECK_EQ(ResourcePoints, 100000 - shown.Cost);
        CHECK_EQ(shown.NumAvailable, 1);
    }

    // Selling the inventory's first mech back returns half its value.
    {
        MCTest::Scope scope("mech sale");
        // The value as the sale works it out: the mech's price as it is now. (The pin ends before the sale: kept, it
        // would keep the sold mech alive, and the inventory information would still show it.)
        const int32_t value = []
        {
            const std::shared_ptr<MCLogMech> sold = FirstInventoryMech(*GlobalLog()->MechList);
            REQUIRE(sold != nullptr);
            REQUIRE(!sold->Required);
            sold->CalcMechCost(false);
            return sold->ResourcePoints;
        }();
        const int32_t points = ResourcePoints;
        const int32_t mechs = GlobalLog()->MechList->GetMechCount();
        // What the store has of every mech: selling one back must not put it on the shelf again.
        const auto mechStock = []
        {
            int32_t total = 0;

            for (const std::shared_ptr<MCPurMech>& purMech : GlobalLog()->PurMechList->Mechs)
            {
                for (const auto& variant : purMech->Variants)
                {
                    total += variant->NumAvailable;
                }
            }

            return total;
        };
        const int32_t stockBefore = mechStock();
        SellFirst();
        Accept();
        CHECK_EQ(GlobalLog()->MechList->GetMechCount(), mechs - 1);
        CHECK_EQ(ResourcePoints, points + value / 2);
        CHECK_EQ(mechStock(), stockBefore);
    }

    // A vehicle.
    {
        MCTest::Scope scope("vehicle");
        Click(200, 350);
        Settle();
        MCPurVehicleData& data = *GlobalLog()->PurVehicleList->Vehicles.front()->Data;
        data.NumAvailable = 2;
        const int32_t vehicles = GlobalLog()->VehicleList->GetVehicleCount();
        const int32_t points = ResourcePoints;
        BuyFirst();
        Accept();
        CHECK_EQ(GlobalLog()->VehicleList->GetVehicleCount(), vehicles + 1);
        CHECK_EQ(ResourcePoints, points - data.Cost);
        CHECK_EQ(data.NumAvailable, 1);
    }

    // Selling a vehicle back refunds half and does not put it on the shelf again: the store's stock stays as it was.
    {
        MCTest::Scope scope("vehicle sale");
        const auto vehicleStock = []
        {
            int32_t total = 0;

            for (const auto& vehicle : GlobalLog()->PurVehicleList->Vehicles)
            {
                total += vehicle->Data->NumAvailable;
            }

            return total;
        };
        const int32_t vehicles = GlobalLog()->VehicleList->GetVehicleCount();
        const int32_t stockBefore = vehicleStock();
        const int32_t points = ResourcePoints;
        SellFirst();
        Accept();
        CHECK_EQ(GlobalLog()->VehicleList->GetVehicleCount(), vehicles - 1);
        CHECK(ResourcePoints > points);
        CHECK_EQ(vehicleStock(), stockBefore);
    }

    // A component: the store row drawn first (row 0).
    {
        MCTest::Scope scope("component");
        Click(200, 280);
        Settle();
        std::shared_ptr<MCLogInventoryItem> stock;

        for (const std::shared_ptr<MCLogInventoryItem>& item : GlobalLog()->PurchaseComponents->Items)
        {
            if (item->PurchaseBlock->Row == 0)
            {
                stock = item;
            }
        }

        REQUIRE(stock != nullptr);
        stock->Count = 3;
        const uint8_t masterID = stock->MasterID;
        MCInventoryList& spares = *GlobalLog()->ComponentInventory;
        const int32_t index = spares.GetIndexFromMasterID(masterID);
        const int32_t before = index < 0 ? 0 : spares.GetItemInfo(index)->Count;
        const int32_t points = ResourcePoints;
        BuyFirst();
        Accept();
        std::shared_ptr<MCLogInventoryItem> bought = spares.GetItemInfo(spares.GetIndexFromMasterID(masterID));
        REQUIRE(bought != nullptr);
        CHECK_EQ(bought->Count, before + 1);
        CHECK_EQ(stock->Count, 2);
        CHECK_EQ(ResourcePoints, points - MasterComponentList[masterID].ResourcePoints);
    }

    // A pilot: hired, off the store, paid for.
    {
        MCTest::Scope scope("pilot");
        // The campaign starts with no pilot for hire: one goes up for hire, as a later mission's shop puts them.
        REQUIRE(GlobalLog()->PurPilotList->GetPilotCount() > 0);
        GlobalLog()->PurPilotList->Pilots.back()->Status = MCPurPilotData::ForHire;
        GlobalLog()->PurchaseScreen->CreatePurVehiclePane(true);
        Click(200, 180);
        Settle();
        std::shared_ptr<MCPurPilotData> hired;

        for (const auto& pilot : GlobalLog()->PurPilotList->Pilots)
        {
            if (pilot->Status == MCPurPilotData::ForHire && pilot->Block->Row == 0)
            {
                hired = pilot;
            }
        }

        REQUIRE(hired != nullptr);
        const int32_t pilots = GlobalLog()->WarriorList->GetWarriorCount();
        const int32_t visible = GlobalLog()->PurPilotList->GetVisiblePilotCount();
        const int32_t points = ResourcePoints;
        const int32_t cost = hired->Cost;
        BuyFirst();
        Accept();
        CHECK_EQ(GlobalLog()->WarriorList->GetWarriorCount(), pilots + 1);
        CHECK_EQ(hired->Status, MCPurPilotData::Hired);
        CHECK_EQ(GlobalLog()->PurPilotList->GetVisiblePilotCount(), visible - 1);
        CHECK_EQ(ResourcePoints, points - cost);

        // Sold back, the pilot is marked sold and is not for hire again (the saved shop keeps that status).
        std::shared_ptr<MCLogWarrior> hiredWarrior;

        for (const std::shared_ptr<MCLogWarrior>& warrior : GlobalLog()->WarriorList->Warriors)
        {
            if (warrior->DescIndex == hired->DescIndex)
            {
                hiredWarrior = warrior;
            }
        }

        REQUIRE(hiredWarrior != nullptr);
        REQUIRE(hiredWarrior->InventoryBlock != nullptr);
        MCPilotInventoryBlock& hiredRow = *hiredWarrior->InventoryBlock;
        Drag(hiredRow.GlobalX() + 40, hiredRow.GlobalY() + hiredRow.Height() / 2, 300, 200);
        Settle();
        Accept();
        CHECK_EQ(GlobalLog()->WarriorList->GetWarriorCount(), pilots);
        CHECK_EQ(hired->Status, MCPurPilotData::SoldBack);
        CHECK_EQ(GlobalLog()->PurPilotList->GetVisiblePilotCount(), visible - 1);
    }

    // Not enough points: nothing is bought.
    {
        MCTest::Scope scope("too dear");
        Click(200, 120);
        Settle();
        ResourcePoints = 10;
        const int32_t mechs = GlobalLog()->MechList->GetMechCount();
        BuyFirst();
        CHECK_EQ(GlobalLog()->MechList->GetMechCount(), mechs);
        CHECK_EQ(ResourcePoints, 10);
    }
}

TEST_CASE_ISOLATED("game: a pilot dragged onto a force mech on the repair screen becomes its pilot")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    Settle();
    NewCampaign();
    Settle();
    GlobalLog()->SetUpRepairScreen(true);
    Settle();
    REQUIRE(GlobalLog()->CurrentScreen() == GlobalLog()->RepairScreen);

    // The pilots tab: the inventory's first pilot, and the force's first mech.
    Click(202, 180);
    Settle();
    std::shared_ptr<MCLogWarrior> pilot;

    for (const std::shared_ptr<MCLogWarrior>& warrior : GlobalLog()->WarriorList->Warriors)
    {
        if (warrior->InventoryBlock.get() != nullptr && warrior->InventoryBlock->ListIndex == 0)
        {
            pilot = warrior;
        }
    }

    std::shared_ptr<MCLogMech> mech;

    for (const std::shared_ptr<MCLogMech>& forceMech : GlobalLog()->ForceMechList->Mechs)
    {
        if (forceMech->RepairBlock.get() != nullptr && forceMech->RepairBlock->SlotIndex == 0)
        {
            mech = forceMech;
        }
    }

    REQUIRE(pilot != nullptr);
    REQUIRE(mech != nullptr);
    const int32_t id = pilot->Id;
    std::shared_ptr<MCLogWarrior> previous;
    REQUIRE_EQ(GlobalLog()->AssignedWarriorList->GetWarriorInfo(mech->PilotIndex, previous), 0);
    REQUIRE(previous != nullptr && previous->Id != id);
    const int32_t previousId = previous->Id;

    // A mech with a pilot takes no other: the inventory's pilots are greyed and can't be picked up.
    Click(300, 60);
    Settle();
    REQUIRE(GlobalLog()->RepairScreen->SelectedMech() == mech);
    Click(202, 180);
    Settle();
    CHECK(pilot->InventoryBlock->GreyedOut);
    DragPilot(*pilot);
    Settle();
    std::shared_ptr<MCLogWarrior> flying;
    REQUIRE_EQ(GlobalLog()->AssignedWarriorList->GetWarriorInfo(mech->PilotIndex, flying), 0);
    CHECK_EQ(flying->Id, previousId);

    // The mech's pilot dragged off its portrait into the inventory leaves the seat empty.
    MCMechRepairBlock& row = *mech->RepairBlock;
    Drag(row.GlobalX() + 30, row.GlobalY() + 0x40, 100, 200);
    Settle();
    CHECK_EQ(mech->PilotIndex, -1);
    bool unseated = false;

    for (const std::shared_ptr<MCLogWarrior>& warrior : GlobalLog()->WarriorList->Warriors)
    {
        unseated = unseated || warrior->Id == previousId;
    }

    CHECK(unseated);

    // Now the pilot dropped on the selected mech takes the seat.
    Click(202, 180);
    Settle();
    CHECK(!pilot->InventoryBlock->GreyedOut);
    DragPilot(*pilot);
    Settle();
    REQUIRE_EQ(GlobalLog()->AssignedWarriorList->GetWarriorInfo(mech->PilotIndex, flying), 0);
    REQUIRE(flying != nullptr);
    CHECK_EQ(flying->Id, id);
}
