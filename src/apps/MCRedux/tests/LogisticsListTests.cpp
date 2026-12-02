#include "stdafx.h"
#include "MCTest.h"
#include "gui/MCGuiGlobals.h"
#include "gui/MCGuiSystem.h"
#include "gui/MCScrollPane.h"
#include "lib/MCFitIniFile.h"
#include "logistics/MCPurchaseDlg.h"
#include "logistics/MCLogPort.h"
#include "logistics/MCRepairScreen.h"
#include "logistics/MCUnitLimits.h"
#include "main/MCForceMessages.h"
#include "main/MCGameContext.h"
#include "main/MCLogistics.h"
#include "network/MCMultiPlayer.h"

namespace
{
    /// <summary>A logistics layer with empty lists and no screens, as <c>GlobalLog()</c> while it lives.</summary>
    class LogisticsScope
    {
    public:
        LogisticsScope() : _Saved(GlobalLog()) { SetGlobalLog(_Logistics); }

        ~LogisticsScope() { SetGlobalLog(_Saved); }

        LogisticsScope(const LogisticsScope&) = delete;
        LogisticsScope& operator=(const LogisticsScope&) = delete;

    private:
        std::weak_ptr<MCLogistics> _Saved;
        std::shared_ptr<MCLogistics> _Logistics = std::make_shared<MCLogistics>();

    public:
        MCLogistics& Logistics = *_Logistics;
    };

    /// <summary>A mech record with no profile behind it.</summary>
    std::shared_ptr<MCLogMech> Mech(int32_t sortKey, float tonnage, bool assigned = false)
    {
        auto mech = std::make_shared<MCLogMech>();
        mech->SortKey = sortKey;
        mech->CurTonnage = tonnage;
        mech->Assigned = assigned;
        mech->PilotIndex = -1;
        return mech;
    }

    /// <summary>A vehicle record with no profile behind it.</summary>
    std::shared_ptr<MCLogVehicle> Vehicle(float tonnage, bool assigned = false)
    {
        auto vehicle = std::make_shared<MCLogVehicle>();
        vehicle->CurTonnage = tonnage;
        vehicle->Assigned = assigned;
        return vehicle;
    }

    /// <summary>A pilot record with no profile behind it.</summary>
    std::shared_ptr<MCLogWarrior> Warrior(int32_t rank, std::string_view callsign, int32_t id = 0,
                                          bool assigned = false)
    {
        auto warrior = std::make_shared<MCLogWarrior>();
        warrior->Rank = rank;
        warrior->Callsign = callsign;
        warrior->Id = id;
        warrior->Assigned = assigned;
        warrior->Health = MCLogWarrior::FullHealth;
        return warrior;
    }

    /// <summary>The sort keys of <paramref name="list"/>'s mechs in list order.</summary>
    std::vector<int32_t> SortKeys(const MCLogMechList& list)
    {
        std::vector<int32_t> keys;

        for (const std::shared_ptr<MCLogMech>& mech : list.Mechs)
        {
            keys.push_back(mech->SortKey);
        }

        return keys;
    }

    /// <summary>The tonnages of <paramref name="list"/>'s vehicles in list order.</summary>
    std::vector<float> Tonnages(const MCLogVehicleList& list)
    {
        std::vector<float> tonnages;

        for (const std::shared_ptr<MCLogVehicle>& vehicle : list.Vehicles)
        {
            tonnages.push_back(vehicle->CurTonnage);
        }

        return tonnages;
    }

    /// <summary>The callsigns of <paramref name="list"/>'s pilots in list order.</summary>
    std::vector<std::string> Callsigns(const MCLogWarriorList& list)
    {
        std::vector<std::string> callsigns;

        for (const std::shared_ptr<MCLogWarrior>& warrior : list.Warriors)
        {
            callsigns.push_back(warrior->Callsign);
        }

        return callsigns;
    }

    /// <summary>A copy record for an inventory (no master component list needed).</summary>
    std::shared_ptr<MCLogInventoryStat> Copy(uint8_t statID, int32_t itemNum)
    {
        auto stat = std::make_shared<MCLogInventoryStat>();
        stat->StatID = statID;
        stat->ItemNum = itemNum;
        stat->Amount = 1;
        return stat;
    }

    /// <summary>An item record of component <paramref name="masterID"/> holding <paramref name="copies"/>.</summary>
    std::shared_ptr<MCLogInventoryItem> Item(uint8_t masterID, std::vector<std::shared_ptr<MCLogInventoryStat>> copies)
    {
        auto item = std::make_shared<MCLogInventoryItem>();
        item->MasterID = masterID;
        item->Count = static_cast<int32_t>(copies.size());
        item->Stats = std::move(copies);
        return item;
    }

    /// <summary>The DirectInput scan codes of <paramref name="word"/> (letters only).</summary>
    std::vector<int16_t> ScanCodes(std::string_view word)
    {
        // A..Z on a US keyboard.
        static constexpr std::array<int16_t, 26> letters = {30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50,
                                                            49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44};
        std::vector<int16_t> codes;

        for (const char letter : word)
        {
            codes.push_back(letters[static_cast<size_t>(letter - 'A')]);
        }

        return codes;
    }
}

TEST_CASE("logistics: a mech list keeps its mechs by tonnage when sorted, first when not")
{
    MCLogMechList list;
    list.AddMech(Mech(1, 50.0f), true);
    list.AddMech(Mech(2, 30.0f), true);
    list.AddMech(Mech(3, 70.0f), true);
    // An equal tonnage goes before the mech it equals.
    list.AddMech(Mech(4, 50.0f), true);
    CHECK(SortKeys(list) == (std::vector<int32_t>{2, 4, 1, 3}));
    list.AddMech(Mech(5, 90.0f), false);
    CHECK(SortKeys(list) == (std::vector<int32_t>{5, 2, 4, 1, 3}));

    // Positions: a negative one reads the first mech (the original walked from the head); past the end there is none.
    std::shared_ptr<MCLogMech> mech;
    CHECK_EQ(list.GetMechInfo(2, mech), 0);
    CHECK_EQ(mech->SortKey, 4);
    CHECK_EQ(list.GetMechInfo(-1, mech), 0);
    CHECK_EQ(mech->SortKey, 5);
    CHECK_EQ(list.GetMechInfo(5, mech), -1);
    CHECK(mech == nullptr);
    CHECK_EQ(list.GetMechPilotIndex(9), -1);

    // Taking one out keeps it alive; removing deletes it.
    std::shared_ptr<MCLogMech> extracted = list.ExtractMech(1);
    REQUIRE(extracted != nullptr);
    CHECK_EQ(extracted->SortKey, 2);
    CHECK(list.ExtractMech(9) == nullptr);
    CHECK_EQ(list.RemoveMech(*extracted), -1);
    CHECK_EQ(list.GetMechIndex(extracted), -1);
    CHECK_EQ(list.RemoveMech(0), 0);
    CHECK(SortKeys(list) == (std::vector<int32_t>{4, 1, 3}));
    CHECK_EQ(list.RemoveMech(3), -1);
    list.Clear();
    CHECK_EQ(list.GetMechCount(), 0);
}

TEST_CASE("logistics: widgetless unit lists can be destroyed while the repair pane is alive")
{
    MCTestContextScope context;
    context.Context().SetGuiSystem(std::make_shared<MCGuiSystem>());
    LogisticsScope scope;
    scope.Logistics.RepairScreen = std::make_shared<MCRepairScreen>();
    scope.Logistics.RepairScreen->UnitPane = std::make_shared<MCScrollPane>();

    {
        MCLogMechList temporary;
        const std::shared_ptr<MCLogMech> mech = Mech(1, 25.0f);
        CHECK(mech->RepairBlock == nullptr);
        temporary.AddMech(mech, false);
    }

    {
        MCLogVehicleList temporary;
        const std::shared_ptr<MCLogVehicle> vehicle = Vehicle(15.0f);
        CHECK(vehicle->RepairBlock == nullptr);
        temporary.Vehicles.push_back(vehicle);
    }
}

TEST_CASE("logistics: a pilot list orders pilots by rank, then callsign, and heals the living")
{
    MCLogWarriorList list;
    list.AddWarrior(Warrior(1, "Hunter", 1), true);
    list.AddWarrior(Warrior(0, "Lynx", 2), true);
    list.AddWarrior(Warrior(1, "Beast", 3), true);
    list.AddWarrior(Warrior(2, "Ace", 4), true);
    list.AddWarrior(Warrior(1, "Zed", 5), true);
    CHECK(Callsigns(list) == (std::vector<std::string>{"Lynx", "Beast", "Hunter", "Zed", "Ace"}));
    // Unsorted: at the head.
    list.AddWarrior(Warrior(3, "Rookie", 6), false);
    CHECK_EQ(list.Warriors.front()->Callsign, std::string("Rookie"));
    CHECK(list.Exists("Beast"));
    CHECK(!list.Exists("beast"));
    CHECK_EQ(list.GetID(1), 2);
    CHECK_EQ(list.GetID(6), -1);

    // A pilot is removed by its id compared as a byte (OB-098): id 300 is never found as 300 & 0xff.
    list.AddWarrior(Warrior(0, "Stray", 300), false);
    CHECK_EQ(list.RemoveWarrior(static_cast<uint8_t>(300)), -1);
    CHECK_EQ(list.RemoveWarrior(3), 0);
    CHECK(!list.Exists("Beast"));
    std::string profile = "kept";
    CHECK_EQ(list.GetWarriorProfile(99, profile), -1);
    CHECK_EQ(profile, std::string("kept"));

    // Between missions the living, unsold pilots heal; a pilot can't heal below no wounds.
    MCLogWarrior& hurt = *list.Warriors.back();
    hurt.SetWounds(4);
    CHECK_EQ(hurt.Health, 2.0f);
    MCLogWarrior& scratched = *list.Warriors.front();
    scratched.SetWounds(1);
    MCLogWarrior& dead = *list.Warriors[1];
    dead.SetWounds(6);
    CHECK_EQ(dead.WarriorStatus, MCLogWarrior::StatusKilled);
    CHECK(dead.Sold);
    CHECK_EQ(dead.Health, 0.0f);
    list.Heal(2);
    CHECK_EQ(hurt.Wounds, 2.0f);
    CHECK_EQ(hurt.Health, 4.0f);
    CHECK_EQ(scratched.Wounds, 0.0f);
    CHECK_EQ(scratched.Health, MCLogWarrior::FullHealth);
    CHECK_EQ(dead.Health, 0.0f);
}

TEST_CASE("logistics: reordering moves units changing side next to each other into place (OB-097)")
{
    LogisticsScope scope;
    MCLogistics& logistics = scope.Logistics;

    // Two neighbours assigned in one go: both go to the head of the force, the later in front.
    logistics.MechList->AddMech(Mech(30, 0.0f, true), false);
    logistics.MechList->AddMech(Mech(20, 0.0f, true), false);
    logistics.MechList->AddMech(Mech(10, 0.0f), false);
    logistics.ForceMechList->AddMech(Mech(40, 0.0f, true), false);
    logistics.ReorderMechs();
    CHECK(SortKeys(*logistics.MechList) == (std::vector<int32_t>{10}));
    CHECK(SortKeys(*logistics.ForceMechList) == (std::vector<int32_t>{30, 20, 40}));

    // Two neighbours unassigned in one go: both back in the mech list by sort key.
    for (const std::shared_ptr<MCLogMech>& mech : logistics.ForceMechList->Mechs)
    {
        mech->Assigned = mech->SortKey == 40;
    }

    logistics.ReorderMechs();
    CHECK(SortKeys(*logistics.MechList) == (std::vector<int32_t>{10, 20, 30}));
    CHECK(SortKeys(*logistics.ForceMechList) == (std::vector<int32_t>{40}));

    // Vehicles go back by tonnage.
    logistics.ForceVehicleList->Vehicles.push_back(Vehicle(5.0f));
    logistics.ForceVehicleList->Vehicles.push_back(Vehicle(20.0f));
    logistics.VehicleList->Vehicles.push_back(Vehicle(10.0f));
    logistics.ReorderVehicles();
    CHECK(Tonnages(*logistics.VehicleList) == (std::vector<float>{5.0f, 10.0f, 20.0f}));
    CHECK(logistics.ForceVehicleList->Vehicles.empty());

    // Pilots: assigned ones into the assigned list by rank, unassigned ones back by rank, then callsign.
    logistics.WarriorList->AddWarrior(Warrior(2, "Ace", 1, true), false);
    logistics.WarriorList->AddWarrior(Warrior(0, "Lynx", 2, true), false);
    logistics.WarriorList->AddWarrior(Warrior(1, "Hunter", 3), false);
    logistics.ReorderWarriors();
    CHECK(Callsigns(*logistics.AssignedWarriorList) == (std::vector<std::string>{"Lynx", "Ace"}));
    CHECK(Callsigns(*logistics.WarriorList) == (std::vector<std::string>{"Hunter"}));

    for (const std::shared_ptr<MCLogWarrior>& warrior : logistics.AssignedWarriorList->Warriors)
    {
        warrior->Assigned = false;
    }

    logistics.WarriorList->AddWarrior(Warrior(0, "Bravo", 4), true);
    logistics.ReorderWarriors();
    CHECK(Callsigns(*logistics.WarriorList) == (std::vector<std::string>{"Bravo", "Lynx", "Hunter", "Ace"}));
    CHECK(logistics.AssignedWarriorList->Warriors.empty());
}

TEST_CASE("logistics: a pilot's index shifts with the pilots before it, and required units must be in the drop")
{
    LogisticsScope scope;
    MCLogistics& logistics = scope.Logistics;
    auto first = Mech(0, 50.0f);
    first->PilotIndex = 0;
    first->Chassis = 7;
    auto second = Mech(0, 50.0f);
    second->PilotIndex = 2;
    second->Chassis = 8;
    MCLogMech& deployed = *first;
    logistics.ForceMechList->AddMech(std::move(second), false);
    logistics.ForceMechList->AddMech(std::move(first), false);
    logistics.ShiftPilots(1, 3);
    CHECK_EQ(logistics.ForceMechList->GetMechPilotIndex(0), 0);
    CHECK_EQ(logistics.ForceMechList->GetMechPilotIndex(1), 5);

    // A required mech in the mech list needs a deployed force mech of its chassis.
    auto required = Mech(0, 50.0f);
    required->Required = true;
    required->Chassis = 7;
    logistics.MechList->AddMech(std::move(required), false);
    CHECK(!logistics.RequiredAssigned());
    deployed.Deployed = true;
    CHECK(logistics.RequiredAssigned());

    // A required force mech has to be deployed itself.
    logistics.ForceMechList->Mechs.back()->Required = true;
    CHECK(!logistics.RequiredAssigned());
    logistics.ForceMechList->Mechs.back()->Deployed = true;
    CHECK(logistics.RequiredAssigned());

    // A required vehicle needs a force vehicle of its chassis, deployed or not; a required force vehicle must deploy.
    auto vehicle = Vehicle(10.0f);
    vehicle->Required = true;
    vehicle->Chassis = 3;
    logistics.VehicleList->Vehicles.push_back(std::move(vehicle));
    CHECK(!logistics.RequiredAssigned());
    auto forceVehicle = Vehicle(10.0f);
    forceVehicle->Chassis = 3;
    logistics.ForceVehicleList->Vehicles.push_back(std::move(forceVehicle));
    CHECK(logistics.RequiredAssigned());
    logistics.ForceVehicleList->Vehicles.front()->Required = true;
    CHECK(!logistics.RequiredAssigned());

    // In multiplayer nothing is required.
    logistics.MultiplayerInitialized = true;
    CHECK(logistics.RequiredAssigned());
    logistics.MultiplayerInitialized = false;
}

TEST_CASE("vehicle pilots: only company vehicles outside the exempt types need a campaign pilot to deploy")
{
    // The exempt types, by chassis: Swiftwind, APC (both profiles), Pegasus, Mine Layer, Sweeper, Refit Truck (both
    // profiles), Light Transport and Armored Car (one chassis), Savannah, Centipede, Ammo Truck.
    for (const uint32_t chassis : {426u, 402u, 471u, 609u, 505u, 478u, 479u, 415u, 446u, 904u, 908u})
    {
        MCTest::Scope scope(std::format("exempt chassis {}", chassis));
        CHECK(MCLogVehicle::IsCrewExemptChassis(chassis));
        MCLogVehicle exempt;
        exempt.Chassis = chassis;
        CHECK(!exempt.RequiresCampaignPilot());
        CHECK(exempt.CanDeploy());
    }

    // The pilot-required test and shop types, among them the Harasser (412), Saracen (503) and Manticore (905).
    for (const uint32_t chassis : {412u, 503u, 905u, 472u, 43u, 474u, 425u, 405u, 424u, 473u, 416u, 470u, 903u, 907u, 906u})
    {
        MCTest::Scope scope(std::format("pilot-required chassis {}", chassis));
        CHECK(!MCLogVehicle::IsCrewExemptChassis(chassis));
        MCLogVehicle vehicle;
        vehicle.Chassis = chassis;
        CHECK(vehicle.RequiresCampaignPilot());
        CHECK(!vehicle.CanDeploy());
        vehicle.PilotIndex = 0;
        CHECK(vehicle.CanDeploy());
    }

    // Repair All: structure first, then armor, a point at a time, as far as the wallet goes.
    MCLogVehicle damaged;
    CHECK(!damaged.NeedsRepair());
    damaged.MaxInternalStructure = {10, 10, 10, 10, 10};
    damaged.CurInternalStructure = {10, 6, 10, 0, 10};
    damaged.MaxArmorPoints = {20, 20, 20, 20, 20};
    damaged.CurArmorPoints = {20, 15, 20, 20, 18};
    CHECK(damaged.NeedsRepair());
    int32_t wallet = 1000;
    // 14 structure points at 5 and 7 armor points at 2: 84.
    CHECK(!damaged.RepairWithin(wallet, 5, 2));
    CHECK_EQ(wallet, 1000 - 84);
    CHECK(!damaged.NeedsRepair());
    CHECK_EQ(damaged.CurInternalStructure[3], 10);
    CHECK_EQ(damaged.CurArmorPoints[1], 20);
    CHECK(!damaged.RepairWithin(wallet, 5, 2));
    CHECK_EQ(wallet, 1000 - 84);

    // Short of points: the structure goes first and the wallet is spent down to what a point costs.
    MCLogVehicle poor;
    poor.MaxInternalStructure = {10, 10, 10, 10, 10};
    poor.CurInternalStructure = {10, 6, 10, 0, 10};
    poor.MaxArmorPoints = {20, 20, 20, 20, 20};
    poor.CurArmorPoints = {10, 20, 20, 20, 20};
    int32_t purse = 33;
    CHECK(poor.RepairWithin(purse, 5, 2));
    CHECK_EQ(purse, 3);
    CHECK_EQ(poor.CurInternalStructure[1], 10);
    CHECK_EQ(poor.CurInternalStructure[3], 2);
    CHECK_EQ(poor.CurArmorPoints[0], 10);
    CHECK(poor.NeedsRepair());

    // The types that keep their built-in crew (the scout cars) need no pilot; the combat vehicles do.
    CHECK(MCLogVehicle::IsCrewExemptChassis(426));
    CHECK(!MCLogVehicle::IsCrewExemptChassis(412));

    // The refit trucks (478, 479) and the ammo truck (908) are the supply trucks, and only they: nothing repairs them, in
    // the Mech Bay or in a mission, so their card says so. The other crew-exempt types are repaired as usual.
    for (const uint32_t chassis : {478u, 479u, 908u})
    {
        MCTest::Scope scope(std::format("supply truck chassis {}", chassis));
        CHECK(MCLogVehicle::IsSupplyTruckChassis(chassis));
        MCLogVehicle truck;
        truck.Chassis = chassis;
        truck.MaxInternalStructure = {10, 10, 10, 10, 10};
        truck.CurInternalStructure = {10, 4, 10, 10, 10};
        truck.MaxArmorPoints = {20, 20, 20, 20, 20};
        truck.CurArmorPoints = {20, 20, 20, 20, 3};
        CHECK(!truck.NeedsRepair());
        int32_t purse = 1000;
        CHECK(!truck.RepairWithin(purse, 5, 2));
        CHECK_EQ(purse, 1000);
        CHECK_EQ(truck.CurInternalStructure[1], 4);
        CHECK_EQ(truck.CurArmorPoints[4], 3);
    }

    for (const uint32_t chassis : {426u, 402u, 471u, 609u, 505u, 415u, 446u, 904u, 412u, 503u, 905u})
    {
        MCTest::Scope scope(std::format("not a supply truck chassis {}", chassis));
        CHECK(!MCLogVehicle::IsSupplyTruckChassis(chassis));
        MCLogVehicle vehicle;
        vehicle.Chassis = chassis;
        vehicle.MaxInternalStructure = {10, 10, 10, 10, 10};
        vehicle.CurInternalStructure = {10, 4, 10, 10, 10};
        vehicle.MaxArmorPoints = {20, 20, 20, 20, 20};
        vehicle.CurArmorPoints = {20, 20, 20, 20, 20};
        CHECK(vehicle.NeedsRepair());
    }

    // The kinds, for the name line and the hover rules: the Shrek is a carrier, the Condor a hover tank, the Bulldog a
    // tank; the mine layer, the sweeper and the APC have no kind (their names say it).
    CHECK(MCLogVehicle::KindOf(470) == MCLogVehicle::Kind::Carrier);
    CHECK(MCLogVehicle::KindOf(474) == MCLogVehicle::Kind::HoverTank);
    CHECK(MCLogVehicle::KindOf(405) == MCLogVehicle::Kind::Tank);
    CHECK(MCLogVehicle::KindOf(609) == MCLogVehicle::Kind::Other);
    CHECK(MCLogVehicle::KindOf(505) == MCLogVehicle::Kind::Other);
    CHECK(MCLogVehicle::KindOf(402) == MCLogVehicle::Kind::Other);
    CHECK(MCLogVehicle::IsHover(MCLogVehicle::KindOf(471)));
    CHECK(MCLogVehicle::IsHover(MCLogVehicle::KindOf(446)));
    CHECK(MCLogVehicle::IsHover(MCLogVehicle::KindOf(412)));
    CHECK(!MCLogVehicle::IsHover(MCLogVehicle::KindOf(470)));
    CHECK(!MCLogVehicle::IsHover(MCLogVehicle::KindOf(426)));

    // A vehicle the mission handed over keeps its crew whatever its type.
    MCLogVehicle handedOver;
    handedOver.Chassis = 412;
    handedOver.NotMineYet = true;
    CHECK(!handedOver.RequiresCampaignPilot());
    CHECK(handedOver.CanDeploy());
}

TEST_CASE("vehicle pilots: a pilot crews one unit across mechs and vehicles, and the campaign decides who needs one")
{
    // A co-op campaign (no session: the assignments below are the authoritative ones).
    MCTestContextScope context;
    context.Context().SetMultiPlayer(std::make_shared<MCMultiPlayer>());
    context.Context().MultiPlayer()->CooperativeCampaign = true;
    LogisticsScope scope;
    MCLogistics& logistics = scope.Logistics;
    logistics.AssignedWarriorList->Warriors.push_back(Warrior(0, "ALPHA", 1, true));
    logistics.AssignedWarriorList->Warriors.push_back(Warrior(1, "BRAVO", 2, true));
    logistics.AssignedWarriorList->Warriors.push_back(Warrior(2, "CHARLIE", 3, true));

    auto harasser = Vehicle(25.0f, true);
    harasser->Chassis = 412;
    auto swiftwind = Vehicle(5.0f, true);
    swiftwind->Chassis = 426;
    auto mech = Mech(0, 50.0f, true);
    logistics.ForceVehicleList->Vehicles.push_back(harasser);
    logistics.ForceVehicleList->Vehicles.push_back(swiftwind);
    logistics.ForceMechList->Mechs.push_back(mech);

    // A campaign vehicle takes a pilot by index and gives it back with -1.
    CHECK(logistics.CampaignVehiclesNeedPilots());
    CHECK(!logistics.CanDeployVehicle(*harasser));
    logistics.SetVehiclePilot(0, 1, false, true);
    CHECK_EQ(harasser->PilotIndex, 1);
    CHECK(logistics.CanDeployVehicle(*harasser));
    CHECK(logistics.PilotInOtherUnit(1, nullptr));
    CHECK(!logistics.PilotInOtherUnit(1, harasser.get()));
    CHECK(!logistics.PilotInOtherUnit(0, nullptr));

    // That pilot cannot also take the mech, and a mech's pilot cannot take the vehicle.
    logistics.SetPilot(0, 1, false, true);
    CHECK_EQ(mech->PilotIndex, -1);
    mech->PilotIndex = 2;
    logistics.SetVehiclePilot(0, 2, false, true);
    CHECK_EQ(harasser->PilotIndex, 1);

    // The exempt vehicle takes no pilot.
    logistics.SetVehiclePilot(1, 0, false, true);
    CHECK_EQ(swiftwind->PilotIndex, -1);
    CHECK(logistics.CanDeployVehicle(*swiftwind));

    // Pilot indexes shift for vehicles as for mechs, and a negative one takes the pilot off.
    logistics.ShiftPilots(1, 2);
    CHECK_EQ(harasser->PilotIndex, 3);
    CHECK_EQ(mech->PilotIndex, 4);
    logistics.SetVehiclePilot(0, -1, false, true);
    CHECK_EQ(harasser->PilotIndex, -1);
    CHECK(!logistics.CanDeployVehicle(*harasser));

    // A pilot index that names nobody is refused.
    logistics.SetVehiclePilot(0, 9, false, true);
    CHECK_EQ(harasser->PilotIndex, -1);

    // Outside the co-op campaign (single player, player-versus-player, instant action) vehicles need no pilot.
    context.Context().MultiPlayer()->CooperativeCampaign = false;
    CHECK(!logistics.CampaignVehiclesNeedPilots());
    CHECK(logistics.CanDeployVehicle(*harasser));
    logistics.SetVehiclePilot(0, 0, false, true);
    CHECK_EQ(harasser->PilotIndex, -1);
    context.Context().MultiPlayer()->CooperativeCampaign = true;
}

TEST_CASE("co-op pilots: a pilot already in one mech is refused for a second, whoever asks")
{
    // In play (2026-11-20): the guest's request put LYNX in the Mad Cat on the host, and the host's stale pilot list
    // put LYNX in its own Hunchback 0.8 s later. From then on the host's pilot indexes were off, and picking up a mech's
    // pilot at an index past the list ended the game.
    MCTestContextScope context;
    context.Context().SetMultiPlayer(std::make_shared<MCMultiPlayer>());
    context.Context().MultiPlayer()->CooperativeCampaign = true;
    LogisticsScope scope;
    MCLogistics& logistics = scope.Logistics;
    logistics.AssignedWarriorList->Warriors.push_back(Warrior(0, "HUNTER", 1, true));
    logistics.AssignedWarriorList->Warriors.push_back(Warrior(1, "LYNX", 2, true));
    auto madCat = Mech(0, 75.0f, true);
    auto hunchback = Mech(1, 50.0f, true);
    logistics.ForceMechList->Mechs.push_back(madCat);
    logistics.ForceMechList->Mechs.push_back(hunchback);

    // The Mad Cat has LYNX (set directly: the records here have no rows to draw a boarded pilot on).
    madCat->PilotIndex = 1;
    CHECK(logistics.PilotInOtherUnit(1, hunchback.get()));
    CHECK(!logistics.PilotInOtherUnit(1, madCat.get()));
    CHECK(!logistics.PilotInOtherUnit(0, nullptr));

    // The Hunchback is refused LYNX, by an authoritative update (a guest's request applied on the host, the host's
    // commit applied on a guest) as by the player's own drop.
    logistics.SetPilot(1, 1, false, true);
    CHECK_EQ(hunchback->PilotIndex, -1);
    logistics.SetPilot(1, 1, false, false);
    CHECK_EQ(hunchback->PilotIndex, -1);
    CHECK_EQ(madCat->PilotIndex, 1);
}

TEST_CASE("vehicle pilots: a co-op mission's vehicle results keep survivors with pilot and condition and release a lost pilot")
{
    MCTestContextScope context;
    context.Context().SetMultiPlayer(std::make_shared<MCMultiPlayer>());
    context.Context().MultiPlayer()->CooperativeCampaign = true;
    LogisticsScope scope;
    MCLogistics& logistics = scope.Logistics;
    logistics.AssignedWarriorList->Warriors.push_back(Warrior(0, "ALPHA", 1, true));
    logistics.AssignedWarriorList->Warriors.push_back(Warrior(1, "BRAVO", 2, true));
    logistics.AssignedWarriorList->Warriors.push_back(Warrior(2, "CHARLIE", 3, true));

    const auto companyVehicle = [](uint32_t chassis, uint32_t id, int32_t pilot, bool deployed)
    {
        auto vehicle = Vehicle(30.0f, true);
        vehicle->Chassis = chassis;
        vehicle->CooperativeMechID = id;
        vehicle->PilotIndex = pilot;
        vehicle->Deployed = deployed;
        vehicle->CurInternalStructure = {1, 1, 1, 1, 1};
        vehicle->CurArmorPoints = {2, 2, 2, 2, 2};
        return vehicle;
    };
    // A Harasser that survives (pilot BRAVO), a Saracen that is lost (pilot CHARLIE), an exempt Swiftwind that
    // survives, and a Manticore that stayed home (pilot ALPHA).
    auto harasser = companyVehicle(412, 101, 1, true);
    auto saracen = companyVehicle(503, 102, 2, true);
    auto swiftwind = companyVehicle(426, 103, -1, true);
    auto manticore = companyVehicle(905, 104, 0, false);

    for (const auto& vehicle : {harasser, saracen, swiftwind, manticore})
    {
        logistics.ForceVehicleList->Vehicles.push_back(vehicle);
    }

    const std::string path = (std::filesystem::temp_directory_path() / "mc_vehicle_results_test.fit").string();
    {
        std::ofstream out(path, std::ios::binary);
        out << "FITini\n[VehicleResults]\nul NumVehicleResults = 2\n"
               "[VehicleResult0]\nul CoopMechID = 101\n"
               "uc Structure0 = 3\nuc Structure1 = 4\nuc Structure2 = 5\nuc Structure3 = 6\nuc Structure4 = 7\n"
               "uc Armor0 = 10\nuc Armor1 = 11\nuc Armor2 = 12\nuc Armor3 = 13\nuc Armor4 = 14\n"
               "[VehicleResult1]\nul CoopMechID = 103\n"
               "uc Structure0 = 1\nuc Structure1 = 1\nuc Structure2 = 1\nuc Structure3 = 1\nuc Structure4 = 1\n"
               "uc Armor0 = 0\nuc Armor1 = 0\nuc Armor2 = 0\nuc Armor3 = 0\nuc Armor4 = 0\nFITend\n";
    }

    MCFitIniFile results;
    REQUIRE_EQ(results.Open(path), 0);
    logistics.ApplyCooperativeVehicleResults(results);
    results.Close();
    std::error_code ignored;
    std::filesystem::remove(path, ignored);

    // The survivors are home, undeployed; the lost vehicle is gone; the one that stayed home is untouched.
    REQUIRE_EQ(logistics.ForceVehicleList->Vehicles.size(), size_t{3});
    CHECK(!harasser->Deployed);
    CHECK_EQ(harasser->PilotIndex, 1);
    CHECK_EQ(harasser->CurInternalStructure[0], 3);
    CHECK_EQ(harasser->CurInternalStructure[4], 7);
    CHECK_EQ(harasser->CurArmorPoints[0], 10);
    CHECK_EQ(harasser->CurArmorPoints[4], 14);
    CHECK(std::ranges::find(logistics.ForceVehicleList->Vehicles, saracen) == logistics.ForceVehicleList->Vehicles.end());
    CHECK(!swiftwind->Deployed);
    CHECK_EQ(swiftwind->PilotIndex, -1);
    CHECK_EQ(manticore->PilotIndex, 0);

    // The lost vehicle's pilot left the assigned list for the roster; the others stayed assigned.
    REQUIRE_EQ(logistics.AssignedWarriorList->Warriors.size(), size_t{2});
    CHECK_EQ(logistics.AssignedWarriorList->Warriors[0]->Callsign, std::string("ALPHA"));
    CHECK_EQ(logistics.AssignedWarriorList->Warriors[1]->Callsign, std::string("BRAVO"));
    REQUIRE_EQ(logistics.WarriorList->Warriors.size(), size_t{1});
    CHECK_EQ(logistics.WarriorList->Warriors[0]->Callsign, std::string("CHARLIE"));
    CHECK(!logistics.WarriorList->Warriors[0]->Assigned);
}

TEST_CASE("vehicle pilots: a vehicle leaving the force gives its pilot back to the roster and the others close up")
{
    MCTestContextScope context;
    context.Context().SetMultiPlayer(std::make_shared<MCMultiPlayer>());
    context.Context().MultiPlayer()->CooperativeCampaign = true;
    LogisticsScope scope;
    MCLogistics& logistics = scope.Logistics;
    logistics.AssignedWarriorList->Warriors.push_back(Warrior(0, "ALPHA", 1, true));
    logistics.AssignedWarriorList->Warriors.push_back(Warrior(1, "BRAVO", 2, true));
    logistics.AssignedWarriorList->Warriors.push_back(Warrior(2, "CHARLIE", 3, true));

    auto first = Vehicle(30.0f, true);
    first->Chassis = 412;
    first->PilotIndex = 0;
    auto second = Vehicle(30.0f, true);
    second->Chassis = 503;
    second->PilotIndex = 2;
    auto mech = Mech(0, 50.0f, true);
    mech->PilotIndex = 1;
    logistics.ForceVehicleList->Vehicles.push_back(first);
    logistics.ForceVehicleList->Vehicles.push_back(second);
    logistics.ForceMechList->Mechs.push_back(mech);

    CHECK(logistics.ReleaseVehiclePilot(0));
    CHECK_EQ(first->PilotIndex, -1);
    CHECK_EQ(logistics.AssignedWarriorList->Warriors.size(), size_t{2});
    REQUIRE_EQ(logistics.WarriorList->Warriors.size(), size_t{1});
    CHECK_EQ(logistics.WarriorList->Warriors[0]->Callsign, std::string("ALPHA"));
    CHECK(!logistics.WarriorList->Warriors[0]->Assigned);
    // The mech's and the other vehicle's pilots moved up by one.
    CHECK_EQ(mech->PilotIndex, 0);
    CHECK_EQ(second->PilotIndex, 1);
    CHECK_EQ(logistics.AssignedWarriorList->Warriors[0]->Callsign, std::string("BRAVO"));
    CHECK_EQ(logistics.AssignedWarriorList->Warriors[1]->Callsign, std::string("CHARLIE"));

    // A vehicle with no pilot, or no such vehicle, has nothing to give back.
    CHECK(logistics.ReleaseVehiclePilot(0));
    CHECK(!logistics.ReleaseVehiclePilot(9));
}

TEST_CASE("logistics: an inventory's lookups stop at the copies it holds (OB-091)")
{
    MCInventoryList list;
    std::vector<std::shared_ptr<MCLogInventoryStat>> copies;
    copies.push_back(Copy(0, 0));
    copies.push_back(Copy(1, 1));
    list.Items.push_back(Item(9, std::move(copies)));
    std::vector<std::shared_ptr<MCLogInventoryStat>> single;
    single.push_back(Copy(2, 2));
    list.Items.push_back(Item(4, std::move(single)));

    // The lookups find a copy among the first Count copies of each item.
    CHECK_EQ(list.GetMasterID(1), 9);
    CHECK_EQ(list.GetMasterID(2), 4);
    CHECK_EQ(list.GetMasterID(7), 0xff);
    CHECK_EQ(list.GetIndexFromMasterID(4), 1);
    CHECK(list.GetItemStatIndex(2) == list.Items[1]);
    list.Items[0]->Count = 1;
    CHECK_EQ(list.GetMasterID(1), 0xff);
    CHECK_EQ(list.HitItem(1, 3), -1);

    // A count above the copies (AddCountToItem changes it alone) finds no copy past them.
    list.AddCountToItem(5, 4);
    CHECK_EQ(list.GetItemCount(4), 6);
    CHECK_EQ(list.GetItemStatID(4, 0), 2);
    CHECK_EQ(list.GetItemStatID(4, 3), -1);
    list.AddCountToItem(-10, 4);
    CHECK_EQ(list.GetItemCount(4), 0);

    // An id below every item's is not there (the list runs from the highest id down).
    CHECK_EQ(list.GetItemCount(2), 0);
    CHECK_EQ(list.RemoveItem(2, -1), -1);
    CHECK_EQ(list.GetMasterIDFromIndex(5), 0xff);
    CHECK_EQ(list.GetMasterIDFromIndex(-1), 9);
    list.Clear();
    CHECK_EQ(list.NumItems(), 0);
    CHECK_EQ(list.GetMasterIDFromIndex(-1), 0xff);
}

TEST_CASE("logistics: deploy and remove force messages pack and unpack")
{
    MCDeployForce mech;
    mech.IsMech = true;
    mech.ClanSide = true;
    mech.NameVariant = 2;
    mech.Lance = 1;
    mech.Slot = 3;
    mech.NameIndex = 17;
    mech.PilotNameIndex = 5;
    mech.Items = {0x90, 0x7b, 0x0d};
    const std::vector<uint8_t> bytes = PackDeployForce(mech);

    // The guaranteed header (type 32), the flags, the indexes, a pad byte, the count, then each id and a zero byte.
    REQUIRE_EQ(bytes.size(), 0xdu + 3 * 2);
    CHECK_EQ(bytes[0], 32);
    CHECK_EQ(bytes[1], 0x10);
    CHECK_EQ(bytes[8], 1 | 2 | (2 << 2) | (1 << 4) | (3 << 6));
    CHECK_EQ(bytes[9], 17);
    CHECK_EQ(bytes[10], 5);
    CHECK_EQ(bytes[11], 0);
    CHECK_EQ(bytes[12], 3);
    CHECK_EQ(bytes[0xd], 0x90);
    CHECK_EQ(bytes[0xe], 0);
    CHECK_EQ(bytes[0x11], 0x0d);

    REQUIRE(UnpackDeployForce(bytes).has_value());
    const MCDeployForce back = *UnpackDeployForce(bytes);
    CHECK(back.IsMech);
    CHECK(back.ClanSide);
    CHECK_EQ(back.NameVariant, 2);
    CHECK_EQ(back.Lance, 1);
    CHECK_EQ(back.Slot, 3);
    CHECK_EQ(back.NameIndex, 17);
    CHECK_EQ(back.PilotNameIndex, 5);
    CHECK(back.Items == mech.Items);

    // A vehicle of the Inner Sphere: no variant, no pilot. A count over 255 sends its low byte's worth.
    MCDeployForce vehicle;
    vehicle.NameIndex = 4;
    vehicle.Items.assign(300, 0x41);
    const std::vector<uint8_t> vehicleBytes = PackDeployForce(vehicle);
    CHECK_EQ(vehicleBytes.size(), 0xdu + 44 * 2);
    REQUIRE(UnpackDeployForce(vehicleBytes).has_value());
    const MCDeployForce vehicleBack = *UnpackDeployForce(vehicleBytes);
    CHECK(!vehicleBack.IsMech);
    CHECK(!vehicleBack.ClanSide);
    CHECK_EQ(vehicleBack.PilotNameIndex, 0xff);
    CHECK_EQ(vehicleBack.Items.size(), 44u);

    MCDeployForce campaignMech;
    campaignMech.IsMech = true;
    campaignMech.ClanSide = true;
    campaignMech.Lance = 2;
    campaignMech.Slot = 3;
    campaignMech.CampaignUnit = true;
    campaignMech.CampaignUnitIndex = 0x1234;
    const std::vector<uint8_t> campaignBytes = PackDeployForce(campaignMech);
    REQUIRE_EQ(campaignBytes.size(), 0xdu);
    CHECK_EQ(campaignBytes[8], 1 | 2 | (2 << 4) | (3 << 6));
    CHECK_EQ(campaignBytes[9], 0x34);
    CHECK_EQ(campaignBytes[10], 0x12);
    CHECK_EQ(campaignBytes[11], 0xc7);
    CHECK_EQ(campaignBytes[12], 0);
    REQUIRE(UnpackDeployForce(campaignBytes).has_value());
    const MCDeployForce campaignMechBack = *UnpackDeployForce(campaignBytes);
    CHECK(campaignMechBack.CampaignUnit);
    CHECK(campaignMechBack.IsMech);
    CHECK(campaignMechBack.ClanSide);
    CHECK_EQ(campaignMechBack.CampaignUnitIndex, 0x1234);
    CHECK_EQ(campaignMechBack.Lance, 2);
    CHECK_EQ(campaignMechBack.Slot, 3);
    CHECK(campaignMechBack.Items.empty());

    const std::vector<uint8_t> remove = PackRemoveForce(2, 1);
    REQUIRE_EQ(remove.size(), 10u);
    CHECK_EQ(remove[0], 33);
    CHECK_EQ(remove[1], 0x10);
    CHECK(UnpackRemoveForce(remove) == std::optional<int32_t>(9));

    // A message from another machine that is shorter than it says (issue #25) unpacks to nothing.
    CHECK(!UnpackDeployForce(std::span(bytes).first(bytes.size() - 1)).has_value());
    CHECK(!UnpackDeployForce(std::span(bytes).first(0xc)).has_value());
    CHECK(!UnpackRemoveForce(std::span(remove).first(9)).has_value());
}

TEST_CASE("logistics: a cheat code typed in full fires once, a wrong key starts over")
{
    LogisticsScope scope;
    MCLogistics& logistics = scope.Logistics;
    const bool cheats = CheatsOn;
    const int32_t points = ResourcePoints;
    CheatsOn = true;
    LogCurCheatChar = 0;
    ResourcePoints = 100;

    // POUNDOFFLESH: a million resource points.
    for (const int16_t key : ScanCodes("POUNDOFFLESH"))
    {
        logistics.ProcessCheatCode(key);
    }

    CHECK_EQ(ResourcePoints, 1000100);
    CHECK_EQ(LogCurCheatChar, 0);

    // A wrong key part way: nothing fires, the next key starts a code from its first letter.
    for (const int16_t key : ScanCodes("POUNDX"))
    {
        logistics.ProcessCheatCode(key);
    }

    CHECK_EQ(LogCurCheatChar, 0);

    for (const int16_t key : ScanCodes("OFFLESH"))
    {
        logistics.ProcessCheatCode(key);
    }

    CHECK_EQ(ResourcePoints, 1000100);

    // With the cheats off, nothing is matched.
    CheatsOn = false;

    for (const int16_t key : ScanCodes("POUNDOFFLESH"))
    {
        logistics.ProcessCheatCode(key);
    }

    CHECK_EQ(ResourcePoints, 1000100);
    CheatsOn = cheats;
    ResourcePoints = points;
    LogCurCheatChar = 0;
}

TEST_CASE("co-op briefing: the map picture's baked drop-zone flags are painted over, the pins and terrain are not")
{
    constexpr int32_t width = 80;
    constexpr int32_t height = 40;
    constexpr uint8_t terrain = 100;
    constexpr uint8_t pin = 120;
    std::vector<uint8_t> picture(static_cast<size_t>(width * height), terrain);

    // The flag sprite as the campaign pictures carry it: black outline, light grey fill, a gold star, text.
    const std::array<std::string_view, 12> flag = {
        "@@@@@@@@@@@@@@@@@@@@@@@@@@@",
        "@############################@",
        "@##@@@@@#####41112###61######@",
        "@#@@@o@@@#####ee335#53ac#####@",
        "@#@@*o*@@###8@4###8@@@4#####@",
        "@#@o****oo@###4@d35###4@8####@",
        "@#@@.**o@@@##ca115###ce######@",
        "@#@@@@o@@@##7@3#####7@3#####@",
        "@##@@@@@@####cb######ce######@",
        "@###########35######35########@",
        "@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@",
        "..............................."};
    const auto paint = [&](int32_t left, int32_t top)
    {
        for (size_t row = 0; row < flag.size(); row++)
        {
            for (size_t column = 0; column < flag[row].size(); column++)
            {
                uint8_t index = terrain;

                switch (flag[row][column])
                {
                    case '#': index = 27; break;
                    case '@': index = 16; break;
                    case '*': index = 163; break;
                    case 'o': index = 170; break;
                    case '.': index = terrain; break;
                    case 'e': index = 202; break;
                    default: index = 23; break;
                }

                picture[static_cast<size_t>((top + static_cast<int32_t>(row)) * width + left +
                                            static_cast<int32_t>(column))] = index;
            }
        }
    };

    // A numbered pin (red, with a black outline) and a stretch of black coast, away from the flags.
    for (int32_t y = 30; y < 36; y++)
    {
        for (int32_t x = 60; x < 66; x++)
        {
            picture[static_cast<size_t>(y * width + x)] = (x == 60 || y == 30) ? 16 : pin;
        }
    }
    for (int32_t x = 5; x < 40; x++)
    {
        picture[static_cast<size_t>(35 * width + x)] = 16;
    }

    const std::vector<uint8_t> before = picture;

    // No flag, nothing changes.
    CHECK_EQ(MCLogPort::ClearBakedDropFlags(picture, width, height), 0);
    CHECK(picture == before);

    paint(4, 4);
    CHECK_EQ(MCLogPort::ClearBakedDropFlags(picture, width, height), 1);

    // The flag is gone into the terrain; the pin and the coast stay as they were.
    for (int32_t y = 0; y < height; y++)
    {
        for (int32_t x = 0; x < width; x++)
        {
            MCTest::Scope scope(std::format("pixel {} {}", x, y));
            CHECK_EQ(picture[static_cast<size_t>(y * width + x)], before[static_cast<size_t>(y * width + x)]);
        }
    }

    // Two flags (the later missions have up to three) are both painted over.
    paint(4, 4);
    paint(40, 14);
    CHECK_EQ(MCLogPort::ClearBakedDropFlags(picture, width, height), 2);
    CHECK(picture == before);

    // A small patch of fill is not a flag.
    for (int32_t i = 0; i < 6; i++)
    {
        picture[static_cast<size_t>(8 * width + 50 + i)] = 27;
    }
    const std::vector<uint8_t> patch = picture;
    CHECK_EQ(MCLogPort::ClearBakedDropFlags(picture, width, height), 0);
    CHECK(picture == patch);
}

/// <summary>
/// A unit with no pilot has a negative pilot index (-1, or -8 for a salvaged mech as the mission results write it), and
/// the pilot list reads a negative index as its first pilot (MCLogWarriorList::Position, "a negative one the first").
/// The results' release of mechs whose pilot ejected or died read a pilotless force mech's "pilot" so: with the first
/// assigned pilot ejected, the pilotless mech went to the reserve in place of that pilot's own (code
/// review). In a co-op campaign the release now passes a pilotless mech over; single player keeps the original.
/// </summary>
TEST_CASE("co-op logistics: the results' release passes over a force mech with no pilot")
{
    LogisticsScope scope;
    MCLogistics& logistics = scope.Logistics;
    logistics.AssignedWarriorList->AddWarrior(Warrior(0, "Gunman", 1, true), false);
    logistics.AssignedWarriorList->AddWarrior(Warrior(3, "Hunter", 2, true), true);
    REQUIRE(Callsigns(*logistics.AssignedWarriorList) == (std::vector<std::string>{"Gunman", "Hunter"}));

    // What the list does with a negative index: the reason the release must not ask it.
    std::shared_ptr<MCLogWarrior> pilot;
    CHECK_EQ(logistics.AssignedWarriorList->GetWarriorInfo(-1, pilot), 0);
    REQUIRE(pilot != nullptr);
    CHECK_EQ(pilot->Callsign, std::string("Gunman"));
    pilot.reset();
    CHECK_EQ(logistics.AssignedWarriorList->GetWarriorInfo(-8, pilot), 0);
    REQUIRE(pilot != nullptr);
    CHECK_EQ(pilot->Callsign, std::string("Gunman"));
    // Past the end is nothing, as the callers expect of every index that names no pilot.
    CHECK_EQ(logistics.AssignedWarriorList->GetWarriorInfo(2, pilot), -1);
    CHECK(pilot == nullptr);

    // The rule: co-op passes over every negative index; a real pilot is read as before; single player is unchanged.
    static_assert(MCResultsReleaseSkipsMech(true, -1));
    static_assert(MCResultsReleaseSkipsMech(true, -8));
    static_assert(MCResultsReleaseSkipsMech(true, -2));
    static_assert(!MCResultsReleaseSkipsMech(true, 0));
    static_assert(!MCResultsReleaseSkipsMech(true, 5));
    static_assert(!MCResultsReleaseSkipsMech(false, -1));
    static_assert(!MCResultsReleaseSkipsMech(false, 0));
    CHECK(MCResultsReleaseSkipsMech(true, -1));
}

namespace
{
    /// <summary>A logistics with every drop slot empty, in a co-op campaign or not.</summary>
    void EmptyDropSlots(MCLogistics& logistics)
    {
        for (auto& lance : logistics.DeploySlots)
        {
            for (auto& slot : lance)
            {
                slot.Unit = -1;
                slot.Vehicle = -1;
            }
        }
    }
}

/// <summary>
/// A mech the host sells on the purchase screen is dragged out of the reserve first, which puts it in the force list for
/// the drag (MCMechInventoryBlock: Assigned, ReorderMechs); in a co-op campaign that list is sorted by company id, so it
/// lands between the deployed mechs, and the drop slots follow their units. The sale took it out by its index and then
/// reordered, and ReorderMechs remembered each slot's unit from indices one too high behind it: a slot named the next
/// mech, and the last slot an index past the end (code review). RemoveSoldMech sends it back to the
/// reserve first, while every index is right.
/// </summary>
TEST_CASE("co-op logistics: selling a mech dragged out of the reserve leaves the drop slots on their units")
{
    MCTestContextScope context;
    context.Context().SetMultiPlayer(std::make_shared<MCMultiPlayer>());
    context.Context().MultiPlayer()->CooperativeCampaign = true;
    LogisticsScope scope;
    MCLogistics& logistics = scope.Logistics;
    EmptyDropSlots(logistics);

    auto company = [](uint32_t id, bool assigned)
    {
        auto mech = Mech(0, 50.0f, assigned);
        mech->CooperativeMechID = id;
        return mech;
    };
    const std::shared_ptr<MCLogMech> a = company(5, true);
    const std::shared_ptr<MCLogMech> b = company(9, true);
    const std::shared_ptr<MCLogMech> c = company(11, true);
    const std::shared_ptr<MCLogMech> sold = company(7, false);
    const std::shared_ptr<MCLogMech> reserve = company(8, false);
    logistics.ForceMechList->Mechs = {a, b, c};
    logistics.MechList->Mechs = {sold, reserve};
    logistics.DeploySlots[0][0].Unit = 0;
    logistics.DeploySlots[0][1].Unit = 1;
    logistics.DeploySlots[0][2].Unit = 2;

    // The drag: the reserve mech joins the force, sorted in by its id; the slots follow their units.
    sold->Assigned = true;
    logistics.ReorderMechs();
    REQUIRE_EQ(logistics.ForceMechList->GetMechIndex(sold), 1);
    CHECK_EQ(logistics.DeploySlots[0][0].Unit, 0);
    CHECK_EQ(logistics.DeploySlots[0][1].Unit, 2);
    CHECK_EQ(logistics.DeploySlots[0][2].Unit, 3);

    // The sale, as OnSellConfirmed does it.
    logistics.RemoveSoldMech(sold);

    // The mech is gone from the company, the other reserve mech stays, and a, b, c hold their slots at 0, 1, 2.
    CHECK_EQ(logistics.ForceMechList->GetMechCount(), 3);
    CHECK_EQ(logistics.ForceMechList->GetMechIndex(sold), -1);
    CHECK_EQ(logistics.MechList->GetMechIndex(sold), -1);
    CHECK_EQ(logistics.MechList->GetMechCount(), 1);
    CHECK_EQ(logistics.MechList->GetMechIndex(reserve), 0);
    CHECK_EQ(logistics.DeploySlots[0][0].Unit, logistics.ForceMechList->GetMechIndex(a));
    CHECK_EQ(logistics.DeploySlots[0][1].Unit, logistics.ForceMechList->GetMechIndex(b));
    CHECK_EQ(logistics.DeploySlots[0][2].Unit, logistics.ForceMechList->GetMechIndex(c));
    CHECK_EQ(logistics.DeploySlots[0][1].Unit, 1);
    CHECK_EQ(logistics.DeploySlots[0][2].Unit, 2);
}

TEST_CASE("logistics: selling a mech dragged out of the reserve takes it out of the force in single player as before")
{
    LogisticsScope scope;
    MCLogistics& logistics = scope.Logistics;
    EmptyDropSlots(logistics);
    const std::shared_ptr<MCLogMech> kept = Mech(0, 50.0f, true);
    const std::shared_ptr<MCLogMech> sold = Mech(0, 60.0f, false);
    logistics.ForceMechList->Mechs = {kept};
    logistics.MechList->Mechs = {sold};

    sold->Assigned = true;
    logistics.ReorderMechs();
    REQUIRE(logistics.ForceMechList->GetMechIndex(sold) >= 0);
    logistics.RemoveSoldMech(sold);

    CHECK_EQ(logistics.ForceMechList->GetMechCount(), 1);
    CHECK_EQ(logistics.ForceMechList->GetMechIndex(kept), 0);
    CHECK_EQ(logistics.ForceMechList->GetMechIndex(sold), -1);
    CHECK_EQ(logistics.MechList->GetMechCount(), 0);
}

/// <summary>
/// The buy/sell box acts on what is true when OK is pressed, not when it opened (code review). In a
/// co-op campaign a guest's refit or repair bill can land on the host while its box is open: a sale of more spare parts
/// than are left drove the count below zero, and a purchase the wallet no longer covered took it below zero.
/// </summary>
TEST_CASE("co-op logistics: the buy/sell box goes by the stock and the wallet at OK")
{
    // A sale: never more than is in stock now.
    static_assert(MCSaleQuantityInStock(2, 2) == 2);
    static_assert(MCSaleQuantityInStock(1, 5) == 1);
    static_assert(MCSaleQuantityInStock(2, 1) == 1);
    static_assert(MCSaleQuantityInStock(2, 0) == 0);
    static_assert(MCSaleQuantityInStock(3, -2) == 0);
    static_assert(MCSaleQuantityInStock(0, 4) == 0);
    static_assert(MCSaleQuantityInStock(-1, 4) == 0);

    // A buy in a co-op campaign: the wallet must cover it at OK (types 0, 2, 4, 6 buy).
    static_assert(MCPurchaseStillCovered(true, 4, 500, 2, 1000));
    static_assert(!MCPurchaseStillCovered(true, 4, 500, 2, 999));
    static_assert(!MCPurchaseStillCovered(true, 0, 12000, 1, 11999));
    static_assert(MCPurchaseStillCovered(true, 2, 3000, 1, 3000));
    static_assert(MCPurchaseStillCovered(true, 6, 3000, 0, -50));
    // A sale's cost is negative and always stands (types 1, 3, 5, 7 sell); so does everything outside a co-op campaign.
    static_assert(MCPurchaseStillCovered(true, 5, -250, 3, -100));
    static_assert(MCPurchaseStillCovered(true, 1, -9000, 1, 0));
    static_assert(MCPurchaseStillCovered(false, 4, 500, 2, 999));
    static_assert(MCPurchaseStillCovered(false, 0, 12000, 1, 0));
    CHECK(MCSaleQuantityInStock(2, 0) == 0);
    CHECK(!MCPurchaseStillCovered(true, 4, 500, 2, 999));
}
