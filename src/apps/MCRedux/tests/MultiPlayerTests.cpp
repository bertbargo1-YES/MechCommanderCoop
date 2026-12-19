#include "stdafx.h"
#include "MCTest.h"
#include "MCMock.h"
#include "linkup/MCFidpMessage.h"
#include "main/MCGameContext.h"
#include "main/MCInventoryList.h"
#include "main/MCLogistics.h"
#include "main/MCLogisticsShared.h"
#include "logistics/MCLogButton.h"
#include "gui/MCScrollPane.h"
#include "object/MCStatusChunk.h"
#include "main/MCCoopDiagnostics.h"
#include "gui/MCGuiGlobals.h"
#include "mission/MCMission.h"
#include "mission/MCScenario.h"
#include "iface/MCMechBar.h"
#include "iface/MCTacticalInterface.h"
#include "fakes/MCLoopbackTransport.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCFidpSession.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCPreferencesMenu.h"
#include "network/MCMultiPlayer.h"
#include "object/MCTeam.h"
#include "network/MCMultiPlayerHandlers.h"
#include "network/MCMultiPlayerMessages.h"
#include "network/MCMPWorldStatePackets.h"
#include "network/MCMPCampaignMoverRoster.h"
#include "main/MCCampaignOwnership.h"
#include "object/MCArtilleryChunk.h"
#include "object/MCArtillery.h"
#include "object/MCBattleMech.h"
#include "object/MCForces.h"
#include "object/MCMasterComponent.h"
#include "object/MCMechWarrior.h"
#include "object/MCTrainCar.h"
#include "object/MCTurret.h"
#include "object/MCTurretType.h"
#include "object/MCWeaponFireChunk.h"
#include "object/MCWeaponShotInfo.h"
#include "network/MCWorldStateChunk.h"
#include "platform/MCFrameLog.h"
#include "terrain/MCTacticalMap.h"
#include "color/MCPalette.h"

// The game's side of multiplayer: the packed world-state and weapon-hit chunks the server sends, the queues they wait
// in, and the handlers that apply the server's updates on a client.

namespace
{
    /// <summary>Gives <paramref name="scope"/> a new multiplayer game (no session).</summary>
    MCMultiPlayer& InstallGame(MCTestContextScope& scope)
    {
        scope.Context().SetMultiPlayer(std::make_shared<MCMultiPlayer>());
        return *scope.Context().MultiPlayer();
    }

    /// <summary>A mover whose network updates the test can watch.</summary>
    class FakeMover : public MCBattleMech
    {
    public:
        int32_t HandleMoveChunk(uint32_t chunk) override
        {
            MoveChunks(chunk);
            return 0;
        }

        int32_t HandleStatusChunk(int32_t updateAge, uint32_t chunk) override
        {
            StatusChunks(updateAge, chunk);
            return 0;
        }

        std::shared_ptr<MCMechWarrior> GetPilot() override { return FakePilot; }

        MCMock::Calls<uint32_t> MoveChunks;
        MCMock::Calls<int32_t, uint32_t> StatusChunks;
        std::shared_ptr<MCMechWarrior> FakePilot = std::make_shared<MCMechWarrior>();
    };

    /// <summary>A client of a two-player LAN game in a running mission.</summary>
    struct ClientGame
    {
        ClientGame()
        {
            Scope.Context().SetScenario(std::make_unique<MCScenario>());
            InstallGame(Scope);
            Game = Scope.Context().MultiPlayer();
            NumLanPlayers = 2;
            Game->InMission = true;
        }

        ~ClientGame() { NumLanPlayers = 1; }

        MCTestContextScope Scope;
        /// <summary>The game, pinned until the scope ends.</summary>
        std::shared_ptr<MCMultiPlayer> Game;
    };

    /// <summary>A message of the game's: its header word, then <paramref name="body"/>.</summary>
    std::vector<uint8_t> Message(MCMPMessageType type, std::initializer_list<uint8_t> body)
    {
        std::vector<uint8_t> bytes{static_cast<uint8_t>(type), 0};
        bytes.insert(bytes.end(), body);
        return bytes;
    }

    /// <summary>Appends a little-endian word.</summary>
    void PutWord(std::vector<uint8_t>& bytes, uint32_t word)
    {
        for (int i = 0; i < 4; i++)
        {
            bytes.push_back(static_cast<uint8_t>(word >> (8 * i)));
        }
    }

    /// <summary>A chunk packed, then unpacked again from its word alone.</summary>
    MCWorldStateChunk RoundTrip(MCWorldStateChunk& chunk)
    {
        chunk.Pack();
        MCWorldStateChunk received;
        received.Data = chunk.Data;
        received.Unpack();
        return received;
    }

    MCWeaponFireChunk RoundTrip(MCWeaponFireChunk& chunk, MCBigGameObject& attacker);
}

TEST_CASE("campaign ownership resolves saved slots before overrides and defaults to host")
{
    using MCCampaignOwnership::ResolveOwnerSlot;
    constexpr uint32_t Unassigned = MCCampaignOwnership::UnassignedOwnerSlot;
    constexpr size_t TeamSize = 3;

    CHECK_EQ(ResolveOwnerSlot(2, 1, 0, 0, TeamSize), 2);
    CHECK_EQ(ResolveOwnerSlot(Unassigned, 1, 0, 0, TeamSize), 1);
    CHECK_EQ(ResolveOwnerSlot(Unassigned, Unassigned, 2, 0, TeamSize), 2);
    CHECK_EQ(ResolveOwnerSlot(Unassigned, Unassigned, std::nullopt, 1, TeamSize), 1);
    CHECK_EQ(ResolveOwnerSlot(9, 8, 7, 1, TeamSize), 1);
}

TEST_CASE("multiplayer order flags keep sorting separate from group 3 and queued orders")
{
    using namespace MCMPPlayerOrderFlags;
    const uint8_t group3 = Group(3);

    CHECK(Has(group3, Group(3)));
    CHECK(!Has(group3, SortMovers));
    CHECK(Has(SortMovers, SortMovers));
    CHECK(!Has(SortMovers, Group(3)));
    CHECK(Has(QueuePlayerOrder, QueuePlayerOrder));
    CHECK(!Has(QueuePlayerOrder, SortMovers));
}

TEST_CASE("update periods: a co-op campaign takes the LAN set however it was launched; other games keep theirs")
{
    constexpr std::array<float, 3> lanSet{0.2f, 0.5f, 0.33f};
    constexpr std::array<float, 3> slowSet{0.33f, 1.0f, 0.75f};

    // The original's rule: the short periods only on a LAN outside a lobby.
    CHECK(MCMultiPlayer::DefaultUpdateFrequencies(true, false, false) == lanSet);
    CHECK(MCMultiPlayer::DefaultUpdateFrequencies(true, true, false) == slowSet);
    CHECK(MCMultiPlayer::DefaultUpdateFrequencies(false, false, false) == slowSet);
    CHECK(MCMultiPlayer::DefaultUpdateFrequencies(false, true, false) == slowSet);

    // A co-op campaign host is started with -host (a lobby launch): it gets the short periods all the same.
    CHECK(MCMultiPlayer::DefaultUpdateFrequencies(true, true, true) == lanSet);
    CHECK(MCMultiPlayer::DefaultUpdateFrequencies(false, true, true) == lanSet);
    CHECK(MCMultiPlayer::DefaultUpdateFrequencies(true, false, true) == lanSet);
}

TEST_CASE("co-op test commands: only the host of a co-op campaign started with -coop-test-commands has them")
{
    const bool before = CooperativeTestCommandsOn;
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    game.CooperativeCampaign = true;
    game.IsHost = true;

    // The launchers given to players do not pass the switch: a co-op host has no test commands.
    CooperativeTestCommandsOn = false;
    CHECK(!game.HostTestCommandsEnabled());

    // With the switch: the host of a cooperative campaign, and nobody else.
    CooperativeTestCommandsOn = true;
    CHECK(game.HostTestCommandsEnabled());
    game.IsHost = false;
    CHECK(!game.HostTestCommandsEnabled());
    game.IsHost = true;
    game.CooperativeCampaign = false;
    CHECK(!game.HostTestCommandsEnabled());

    CooperativeTestCommandsOn = before;
}

TEST_CASE("quit prompt: in a co-op campaign only the host can end the mission; other games keep theirs")
{
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);

    // The host runs the mission and decides its result; a guest that ended its own copy was left on a results screen
    // while the mission went on.
    game.CooperativeCampaign = true;
    game.IsHost = true;
    CHECK(game.MayEndMissionFromQuitPrompt());
    game.IsHost = false;
    CHECK(!game.MayEndMissionFromQuitPrompt());

    // Any player of another multiplayer game may quit, as in the original.
    game.CooperativeCampaign = false;
    CHECK(game.MayEndMissionFromQuitPrompt());
    game.IsHost = true;
    CHECK(game.MayEndMissionFromQuitPrompt());
}

TEST_CASE("quit prompt: the co-op host's abort is sent to the guests as the end of the scenario, result 3")
{
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    MCMultiPlayer& game = InstallGame(scope);

    // No session: nothing to send.
    game.CooperativeCampaign = true;
    game.IsHost = true;
    CHECK_EQ(game.SendQuitPromptEndScenario(), -1);

    REQUIRE_EQ(game.Start(), 0);
    game.SessionManager->ConnectTcp("127.0.0.1:28886");
    MCFidpSession session(MultiPlayerAppGuid);
    session.SetName("quit prompt abort test");
    REQUIRE_EQ(game.SessionManager->HostSession(session, "Host"), 0);
    game.IsServer = true;
    game.HostID = game.SessionManager->MyPlayer()->Id;
    game.ServerID = game.HostID;
    game.CooperativeCampaignProtocolCompatible = true;
    game.ActiveCampaignMissionInstance = 1;
    game.ScenarioResult = 0;
    GamePaused = false;

    // A guest never sends it (it has no prompt), and another multiplayer game keeps the original's way out (the
    // player who quits leaves the session; the others play on).
    game.IsHost = false;
    CHECK_EQ(game.SendQuitPromptEndScenario(), -1);
    game.IsHost = true;
    game.CooperativeCampaign = false;
    CHECK_EQ(game.SendQuitPromptEndScenario(), -1);
    game.CooperativeCampaign = true;
    CHECK_EQ(game.ScenarioResult, 0);

    // The host's abort goes out as an EndScenario carrying result 3: the message a guest ends its mission on. Handing
    // the host its own message shows what is on the wire.
    game.HandleOwnMessages = true;
    CHECK_EQ(game.SendQuitPromptEndScenario(), 0);
    game.HandleOwnMessages = false;
    CHECK_EQ(game.ScenarioResult, MCMultiPlayer::QuitPromptScenarioResult);
    CHECK_EQ(MCMultiPlayer::QuitPromptScenarioResult, 3);

    // A guest that receives it takes the result (its scenario's next turn ends on it) and is no longer paused.
    game.IsHost = false;
    game.ScenarioResult = 0;
    GamePaused = true;
    MCMPLongMessage end{};
    end.Header = GuaranteedHeader(MCMPMessageType::EndScenario);
    end.Value = MCMultiPlayer::QuitPromptScenarioResult;
    std::array<uint8_t, sizeof(end)> endWire{};
    std::memcpy(endWire.data(), &end, sizeof(end));
    HandleAppEndScenario(game.HostID, endWire);
    CHECK_EQ(game.ScenarioResult, 3);
    CHECK(!GamePaused);
    GamePaused = false;
}

TEST_CASE("campaign mover roster indexes cover zero through 79 and reject reserved values")
{
    using namespace MCMPCampaignMoverRoster;
    for (const int32_t index : {0, 23, 24, 31, 32, 63, 64, 79})
    {
        CHECK(IsValidIndex(index));
        CHECK_EQ(DecodeIndex(*EncodeIndex(index)), index);
    }
    CHECK(!IsValidIndex(-1));
    CHECK(!IsValidIndex(80));
    CHECK_EQ(DecodeIndex(80), -1);
    CHECK_EQ(DecodeIndex(0x7f), -1);
}

TEST_CASE("campaign mover capacity is selected before registration and scenario reset frees every slot")
{
    CHECK_EQ(MCMultiPlayer::MoverCapacityForMode(true), 80);
    CHECK_EQ(MCMultiPlayer::MoverCapacityForMode(false), 24);

    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    game.CooperativeCampaign = true;
    std::array<std::shared_ptr<FakeMover>, MCMPCampaignMoverRoster::Capacity> movers;
    for (int32_t index = 0; index < MCMultiPlayer::MoverCapacityForMode(game.CooperativeCampaign); ++index)
    {
        movers[static_cast<size_t>(index)] = std::make_shared<FakeMover>();
        game.AddToMoverRoster(movers[static_cast<size_t>(index)]);
        CHECK_EQ(movers[static_cast<size_t>(index)]->NetRosterIndex, index);
    }
    CHECK_EQ(game.NumMovers, 80);
    game.AddToMoverRoster(movers.back());
    CHECK_EQ(game.NumMovers, 80);

    game.NumLocalMovers = 3;
    game.NumTurrets = 2;
    game.MoverUpdateSequence = 9;
    game.ActiveCampaignMissionInstance = 4;
    game.ResetScenarioRosters();
    CHECK_EQ(game.NumMovers, 0);
    CHECK_EQ(game.NumLocalMovers, 0);
    CHECK_EQ(game.NumTurrets, 0);
    CHECK_EQ(game.MoverUpdateSequence, 0u);
    CHECK_EQ(game.ActiveCampaignMissionInstance, 0u);
    CHECK(game.RosterMover(0) == nullptr);

    const auto nextMissionMover = std::make_shared<FakeMover>();
    game.AddToMoverRoster(nextMissionMover);
    CHECK_EQ(nextMissionMover->NetRosterIndex, 0);
}

/// <summary>
/// A co-op guest's first logistics button is MAIN MENU and opens the menu over the session, where the preferences,
/// the return and the quit work and the rest is greyed out. A guest that is ready takes its READY back first; a
/// multiplayer match still asks to leave.
/// </summary>
TEST_CASE("campaign co-op menus: a guest's MAIN MENU opens the menu, and only preferences, return and quit work in it")
{
    // The click (in a session, host, ready, launching, un-ready cooldown): a match asks to exit, a co-op session opens
    // the menu, a ready guest has its READY taken back first.
    CHECK(MCLogMenuClickFor(false, false, false, false, false) == MCLogMenuClick::AskToExit);
    CHECK(MCLogMenuClickFor(false, true, true, true, true) == MCLogMenuClick::AskToExit);
    CHECK(MCLogMenuClickFor(true, true, false, false, false) == MCLogMenuClick::OpenMainMenu);
    CHECK(MCLogMenuClickFor(true, true, true, true, true) == MCLogMenuClick::OpenMainMenu);
    CHECK(MCLogMenuClickFor(true, false, false, false, false) == MCLogMenuClick::OpenMainMenu);
    CHECK(MCLogMenuClickFor(true, false, true, false, false) == MCLogMenuClick::UnreadyThenOpen);
    CHECK(MCLogMenuClickFor(true, false, true, false, true) == MCLogMenuClick::WaitToUnready);
    CHECK(MCLogMenuClickFor(true, false, true, true, false) == MCLogMenuClick::WaitForLaunch);
    CHECK(MCLogMenuClickFor(true, false, false, true, false) == MCLogMenuClick::WaitForLaunch);

    // The guest's menu: preferences, return to game and quit; nothing else.
    CHECK(MCCoopGuestMenuButtonAllowed(true, false, false));
    CHECK(MCCoopGuestMenuButtonAllowed(false, true, false));
    CHECK(MCCoopGuestMenuButtonAllowed(false, false, true));
    CHECK(!MCCoopGuestMenuButtonAllowed(false, false, false));
}

/// <summary>
/// A guest's copies of the mission's own units (the enemy's, scripted allies) are driven by the host, as its copies
/// of the players' units are, instead of also running a second copy of their AI.
/// </summary>
TEST_CASE("campaign co-op scenario: a guest's copies of the mission's mechs and vehicles are driven by the host")
{
    // (authored control, control data: 1 mech, 2 vehicle, 3 elemental, is the host)
    CHECK_EQ(MCCoopAuthoredPartControlType(2, 1, false), 3u);
    CHECK_EQ(MCCoopAuthoredPartControlType(2, 2, false), 3u);

    // The host keeps the authored AI control.
    CHECK_EQ(MCCoopAuthoredPartControlType(2, 1, true), 2u);
    CHECK_EQ(MCCoopAuthoredPartControlType(2, 2, true), 2u);

    // An elemental has no network control, and any other control stays as authored.
    CHECK_EQ(MCCoopAuthoredPartControlType(2, 3, false), 2u);
    CHECK_EQ(MCCoopAuthoredPartControlType(1, 1, false), 1u);
    CHECK_EQ(MCCoopAuthoredPartControlType(3, 2, false), 3u);
}

/// <summary>
/// The retail main menu's EXPANSION CAMPAIGN button names a "grey" picture that is its lit picture, so a co-op guest
/// saw the button lit although it was disabled. A grey picture is made for such a button the way the screen's other
/// buttons are greyed: each lit palette index becomes the index the other buttons' grey pictures hold most often there.
/// </summary>
TEST_CASE("logistics buttons: a button whose grey picture is its lit picture is greyed the way the others are")
{
    MCGreyLook look;
    const auto greyOf = [&look](int32_t index) { return static_cast<int32_t>(look.Of(static_cast<uint8_t>(index))); };
    CHECK(!look.Learned());
    CHECK_EQ(greyOf(31), 31);

    // The same picture twice, or pictures of different sizes, teach nothing.
    const std::array<uint8_t, 6> lit = {31, 31, 32, 42, 31, 30};
    const std::array<uint8_t, 2> shortGrey = {36, 36};
    look.Learn(lit, lit);
    look.Learn(lit, shortGrey);
    CHECK(!look.Learned());

    // The main menu's own pairs: white 31 goes to 36 (twice) and once to 38; the bar's 42 stays; 30 goes to 36.
    const std::array<uint8_t, 6> greyed = {36, 36, 38, 42, 38, 36};
    look.Learn(lit, greyed);
    CHECK(look.Learned());
    CHECK_EQ(greyOf(31), 36);
    CHECK_EQ(greyOf(32), 38);
    CHECK_EQ(greyOf(42), 42);
    CHECK_EQ(greyOf(30), 36);
    // An index no picture showed stays as it is.
    CHECK_EQ(greyOf(7), 7);

    const std::array<uint8_t, 5> other = {31, 42, 32, 7, 30};
    std::array<uint8_t, 5> grey{};
    look.Apply(other, grey);
    CHECK((grey == std::array<uint8_t, 5>{36, 42, 38, 7, 36}));
}

/// <summary>
/// The briefing map's lance boxes are the same with two players as with three, 1 2 3 in player 1, 2 and 3's colours;
/// there is no split "S2" box.
/// </summary>
TEST_CASE("campaign co-op briefing map: the lance boxes are 1 2 3 whatever the number of players")
{
    CHECK_EQ(CooperativeLanceBadgeText(0), std::string("1"));
    CHECK_EQ(CooperativeLanceBadgeText(1), std::string("2"));
    CHECK_EQ(CooperativeLanceBadgeText(2), std::string("3"));
}

/// <summary>
/// The diagnostic log lines: a guest's warps (one line a second for each unit), a
/// turret shot replayed at a target far out of range, and the clicks on a logistics screen's column of screen buttons.
/// </summary>
TEST_CASE("campaign co-op diagnostics: warps, far turret shots and screen button clicks are told apart")
{
    // A warp is logged at once, then again a second later; a clock that ran back starts afresh.
    CHECK(MCNetWarpLogDue(12.0f, -1000.0f));
    CHECK(!MCNetWarpLogDue(12.2f, 12.0f));
    CHECK(!MCNetWarpLogDue(12.99f, 12.0f));
    CHECK(MCNetWarpLogDue(13.0f, 12.0f));
    CHECK(MCNetWarpLogDue(3.0f, 500.0f));

    // A turret's shot is "far" a quarter past its weapon's longest range.
    CHECK(!MCTurretShotIsFar(400.0f, 400.0f));
    CHECK(!MCTurretShotIsFar(500.0f, 400.0f));
    CHECK(MCTurretShotIsFar(500.5f, 400.0f));

    // A turret's miss goes to the guests with the point it lands on in a co-op campaign; a match keeps the original's
    // (25, 25, 0), the middle of the map.
    CHECK(MCTurretMissSentWhereItLands(true));
    CHECK(!MCTurretMissSentWhereItLands(false));

    // The four screen buttons: main menu, briefing, purchasing, Mech Bay, 0x12 apart from y 0x10, x 2 to 0xd0.
    CHECK_EQ(MCLogScreenTabAt(2, 0x10), 0);
    CHECK_EQ(MCLogScreenTabAt(0xd0, 0x21), 0);
    CHECK_EQ(MCLogScreenTabAt(100, 0x22), 1);
    CHECK_EQ(MCLogScreenTabAt(100, 0x34), 2);
    CHECK_EQ(MCLogScreenTabAt(100, 0x46), 3);
    CHECK_EQ(MCLogScreenTabAt(100, 0x57), 3);
    CHECK_EQ(MCLogScreenTabAt(100, 0x58), -1);
    CHECK_EQ(MCLogScreenTabAt(100, 0x0f), -1);
    CHECK_EQ(MCLogScreenTabAt(1, 0x22), -1);
    CHECK_EQ(MCLogScreenTabAt(0xd1, 0x22), -1);

    CHECK_EQ(MCLogisticsStateName(1), std::string_view("main menu"));
    CHECK_EQ(MCLogisticsStateName(2), std::string_view("purchasing"));
    CHECK_EQ(MCLogisticsStateName(3), std::string_view("briefing"));
    CHECK_EQ(MCLogisticsStateName(4), std::string_view("mech bay"));
    CHECK_EQ(MCLogisticsStateName(8), std::string_view("other"));
}

/// <summary>
/// The host deployed three mechs and then dragged a fourth out of the force; the
/// original's bookkeeping moved every later drop slot's index up one by hand, and the co-op re-sort that follows then
/// took each of those slots for the unit one place before its own. The host's JagerMech slot became the guest's
/// Vulture: the two screens' drop weights differed by 30 tons and the host's check before launch took everyone's READY
/// back each time. In a co-op campaign the slots are left for the re-sort, which follows the units themselves.
/// </summary>
TEST_CASE("campaign co-op lobby: a mech dragged out of the force leaves the other drop slots on their own units")
{
    // The host's force that night, by list index: 0 Commando, 1 Catapult A, 2 Hunchback W (guest), 3 Raven,
    // 4 Catapult W, 5 Hunchback J (leaving), 6 Cougar (guest), 7 Vulture (guest), 8 JagerMech, 9 Awesome (guest).
    constexpr int32_t leaving = 5;

    // Co-op: the leaving unit's own slot empties, every other slot keeps its index for the re-sort to follow.
    CHECK_EQ(MCDropSlotIndexAfterLeaving(5, leaving, true), -1);
    CHECK_EQ(MCDropSlotIndexAfterLeaving(8, leaving, true), 8);
    CHECK_EQ(MCDropSlotIndexAfterLeaving(4, leaving, true), 4);
    CHECK_EQ(MCDropSlotIndexAfterLeaving(3, leaving, true), 3);
    CHECK_EQ(MCDropSlotIndexAfterLeaving(-1, leaving, true), -1);

    // The original (one player, a list that just closes the gap): later slots move up one.
    CHECK_EQ(MCDropSlotIndexAfterLeaving(5, leaving, false), -1);
    CHECK_EQ(MCDropSlotIndexAfterLeaving(8, leaving, false), 7);
    CHECK_EQ(MCDropSlotIndexAfterLeaving(6, leaving, false), 5);
    CHECK_EQ(MCDropSlotIndexAfterLeaving(4, leaving, false), 4);
    CHECK_EQ(MCDropSlotIndexAfterLeaving(-1, leaving, false), -1);
}

/// <summary>
/// The Mech Bay's screen buttons took no clicks while its reserve list was scrolled down: the rows scrolled off the
/// top of the list are not drawn, but they were still found under the mouse,
/// and they lie over the buttons. Nothing of a scrolling pane is under a point outside the pane.
/// </summary>
TEST_CASE("logistics lists: a row scrolled out of its pane is not under the mouse")
{
    // The Mech Bay's reserve list, about (7, 106) and 172 by 270; the guest's dead clicks were at (160, 48) on a row
    // the log placed at (8, 33), 173 by 43.
    constexpr int32_t left = 7;
    constexpr int32_t top = 106;
    constexpr int32_t width = 172;
    constexpr int32_t height = 270;

    CHECK(!MCPointInBox(160, 48, left, top, width, height));
    CHECK(!MCPointInBox(168, 44, left, top, width, height));
    CHECK(MCPointInBox(160, 150, left, top, width, height));

    // The edges: left and top in, right and bottom out.
    CHECK(MCPointInBox(left, top, left, top, width, height));
    CHECK(!MCPointInBox(left - 1, top, left, top, width, height));
    CHECK(!MCPointInBox(left, top - 1, left, top, width, height));
    CHECK(MCPointInBox(left + width - 1, top + height - 1, left, top, width, height));
    CHECK(!MCPointInBox(left + width, top, left, top, width, height));
    CHECK(!MCPointInBox(left, top + height, left, top, width, height));
}

/// <summary>
/// MIS0205 was won 18 ms after it started: the generated co-op scenario left the mission's [Trains] block out, so its
/// eleven cars were no train, and the script's isDead of a car that cannot be found reads as dead. The blocks that tie
/// parts into trains, elemental carriers and buses go over as they are.
/// </summary>
TEST_CASE("campaign co-op scenario: a mission's train, carrier and bus blocks are carried into the generated file")
{
    // The end of MIS0205's mission file, with DOS line ends as the install has them.
    const std::string_view mission = "[Commander1Group:4]\r\n"
                                     "l[12] Mates             = 22, 23, 24, 0, 0, 0, 0, 0, 0, 0, 0, 0\r\n"
                                     "\r\n"
                                     "[Trains]\r\n"
                                     "l NumTrains             = 1\r\n"
                                     "\r\n"
                                     "[Train0]\r\n"
                                     "l Numcars = 2\r\n"
                                     "l Car0 = 1\r\n"
                                     "l Car1 = 2\r\n"
                                     "\r\n"
                                     "FITend\r\n";
    CHECK_EQ(CooperativeScenarioCarrierBlocks(mission), std::string("[Trains]\n"
                                                                    "l NumTrains             = 1\n"
                                                                    "\n"
                                                                    "[Train0]\n"
                                                                    "l Numcars = 2\n"
                                                                    "l Car0 = 1\n"
                                                                    "l Car1 = 2\n"
                                                                    "\n"));

    // Carriers and buses too, whatever stands between them; other blocks, and ones that only start alike, stay out.
    const std::string_view mixed = "[Parts]\n"
                                   "ul NumParts = 3\n"
                                   "[Elemental Carriers]\n"
                                   "l Carriers = 1\n"
                                   "[ECarrier0]\n"
                                   "l Carrier = 3\n"
                                   "[Objectives]\n"
                                   "ul NumObjectives = 1\n"
                                   "[TrainingNotes]\n"
                                   "l Nothing = 0\n"
                                   "[BusBlock]\n"
                                   "l Buses = 1\n"
                                   "[bus0]\n"
                                   "l Bus = 2\n"
                                   "FITend\n"
                                   "[Trains]\n";
    CHECK_EQ(CooperativeScenarioCarrierBlocks(mixed), std::string("[Elemental Carriers]\n"
                                                                  "l Carriers = 1\n"
                                                                  "[ECarrier0]\n"
                                                                  "l Carrier = 3\n"
                                                                  "[BusBlock]\n"
                                                                  "l Buses = 1\n"
                                                                  "[bus0]\n"
                                                                  "l Bus = 2\n"));

    // A mission with none of them adds nothing.
    CHECK(CooperativeScenarioCarrierBlocks("[Parts]\nul NumParts = 1\n[Objectives]\nFITend\n").empty());
    CHECK(CooperativeScenarioCarrierBlocks("").empty());
}

/// <summary>
/// A co-op campaign's player 2 wears the port's deep crimson with navy (120, made from the game's red-with-navy 67)
/// and player 3 the host's gold with the port's dark forest green (119). The host keeps gamesys.fit's colour, and a
/// multiplayer match is unchanged.
/// </summary>
TEST_CASE("campaign co-op colours: player 2 wears crimson with navy, player 3 gold with forest green, the host the game's")
{
    // gamesys.fit: mPlayerColors = 31, 28, 17, 30, 27, 29.
    constexpr std::array<int32_t, 6> fromGameSystem = {31, 28, 17, 30, 27, 29};

    CHECK_EQ(MCPlayerPaintScheme(true, 0, fromGameSystem[0]), 31);
    CHECK_EQ(MCPlayerPaintScheme(true, 1, fromGameSystem[1]), 120);
    CHECK_EQ(MCPlayerPaintScheme(true, 2, fromGameSystem[2]), 119);
    CHECK_EQ(CoopPlayerTwoPaintScheme, MCPortPaintSchemes::CrimsonWithNavy);
    CHECK_EQ(CoopPlayerThreePaintScheme, MCPortPaintSchemes::GoldWithForestGreen);

    // A multiplayer match keeps every player's colour, the second player's too.
    for (int32_t commander = 0; commander < 6; ++commander)
    {
        CHECK_EQ(MCPlayerPaintScheme(false, commander, fromGameSystem[static_cast<size_t>(commander)]),
                 fromGameSystem[static_cast<size_t>(commander)]);
    }
}

TEST_CASE("port paint schemes: 119 is the host's 31 with a forest green second, 120 is 67 with a crimson main colour")
{
    // A fake set of the game's tables: 2 haze sets of 16 and 119 schemes, each table's entry e holding (table + e).
    constexpr int32_t haze = 16;
    const size_t gameTables = static_cast<size_t>(haze) * 2 + MCPortPaintSchemes::GameSchemes;
    std::vector<uint8_t> tables(gameTables * 256);
    for (size_t table = 0; table < gameTables; ++table)
    {
        for (size_t entry = 0; entry < 256; ++entry)
        {
            tables[table * 256 + entry] = static_cast<uint8_t>(table + entry);
        }
    }

    const std::vector<uint8_t> with = MCPortPaintSchemes::WithPortSchemes(tables, haze);
    REQUIRE_EQ(with.size(), (gameTables + 2) * 256);
    CHECK(std::equal(tables.begin(), tables.end(), with.begin()));

    const size_t added = (static_cast<size_t>(haze) * 2 + MCPortPaintSchemes::GoldWithForestGreen) * 256;
    const size_t base = (static_cast<size_t>(haze) * 2 + MCPortPaintSchemes::GoldWithForestGreenBase) * 256;
    for (size_t entry = 0; entry < 256; ++entry)
    {
        MCTest::Scope scope(std::format("entry {}", entry));
        if (entry >= 48 && entry <= 56)
        {
            CHECK_EQ(with[added + entry], MCPortPaintSchemes::ForestGreenSecond[entry - 48]);
        }
        else
        {
            // The main colour (40 to 47, the host's gold) and everything else as scheme 31 has them.
            CHECK_EQ(with[added + entry], tables[base + entry]);
        }
    }

    const size_t crimson = (static_cast<size_t>(haze) * 2 + MCPortPaintSchemes::CrimsonWithNavy) * 256;
    const size_t red = (static_cast<size_t>(haze) * 2 + MCPortPaintSchemes::CrimsonWithNavyBase) * 256;
    for (size_t entry = 0; entry < 256; ++entry)
    {
        MCTest::Scope scope(std::format("crimson entry {}", entry));
        if (entry >= 40 && entry < 48)
        {
            CHECK_EQ(with[crimson + entry], MCPortPaintSchemes::CrimsonMain[entry - 40]);
        }
        else
        {
            // The navy second colour and everything else as scheme 67 has them.
            CHECK_EQ(with[crimson + entry], tables[red + entry]);
        }
    }

    // Tables that are not exactly the game's are left as they are.
    std::vector<uint8_t> other(tables.begin(), tables.end() - 256);
    CHECK_EQ(MCPortPaintSchemes::WithPortSchemes(other, haze).size(), other.size());
}

/// <summary>
/// AlphaPal.ini makes some palette entries lights, which a mirrored sprite blends with the ground under it, and the
/// expansion's palette holds other colours in some: a paint scheme that used either would show white or blue.
/// </summary>
TEST_CASE("port paint schemes: no scheme uses a light, a water colour or a colour the expansion's palette changes")
{
    for (const int32_t entry : {0, 9, 96, 98, 100, 102, 104, 108, 112, 128, 159, 216, 223, 246, 255})
    {
        MCTest::Scope scope(std::format("entry {}", entry));
        CHECK(!MCPortPaintSchemes::IsPaintEntry(static_cast<uint8_t>(entry)));
    }

    for (const uint8_t entry : MCPortPaintSchemes::ForestGreenSecond)
    {
        MCTest::Scope scope(std::format("green {}", entry));
        CHECK(MCPortPaintSchemes::IsPaintEntry(entry));
    }

    for (const uint8_t entry : MCPortPaintSchemes::CrimsonMain)
    {
        MCTest::Scope scope(std::format("crimson {}", entry));
        CHECK(MCPortPaintSchemes::IsPaintEntry(entry));
    }
}

/// <summary>
/// The stall watch writes to the log when the game's thread stops finishing frames: at 2, 5, 10 and 30 seconds, then
/// once a minute, each once, and never while the game means to wait (a part named "idle...").
/// </summary>
TEST_CASE("stall watch: a stopped game is reported at 2, 5, 10 and 30 seconds, then every minute, and never while idle")
{
    // Nothing before two seconds; then each mark once.
    CHECK_EQ(MCFrameLog::StallToReport(500, 0, "logic"), 0u);
    CHECK_EQ(MCFrameLog::StallToReport(1500, 0, "logic"), 0u);
    CHECK_EQ(MCFrameLog::StallToReport(2000, 0, "logic"), 2000u);
    CHECK_EQ(MCFrameLog::StallToReport(2500, 2000, "logic"), 0u);
    CHECK_EQ(MCFrameLog::StallToReport(5000, 2000, "present.acquire"), 5000u);
    CHECK_EQ(MCFrameLog::StallToReport(9500, 5000, "present.acquire"), 0u);
    CHECK_EQ(MCFrameLog::StallToReport(10000, 5000, "present.acquire"), 10000u);
    CHECK_EQ(MCFrameLog::StallToReport(30000, 10000, "screen switch"), 30000u);
    CHECK_EQ(MCFrameLog::StallToReport(59500, 30000, "screen switch"), 0u);
    CHECK_EQ(MCFrameLog::StallToReport(60000, 30000, "screen switch"), 60000u);
    CHECK_EQ(MCFrameLog::StallToReport(119500, 60000, "screen switch"), 0u);
    CHECK_EQ(MCFrameLog::StallToReport(120000, 60000, "screen switch"), 120000u);

    // A watch that slept through a mark reports the latest one, once.
    CHECK_EQ(MCFrameLog::StallToReport(12000, 0, "logic"), 10000u);
    CHECK_EQ(MCFrameLog::StallToReport(12500, 10000, "logic"), 0u);

    // An inactive window is a wait, not a stall, however long.
    CHECK_EQ(MCFrameLog::StallToReport(600000, 0, "idle: the window is inactive"), 0u);
}

/// <summary>
/// MIS0205's first eleven parts are a train's cars. The scenario put every part on the mover roster as a mover, so
/// the host of a co-op campaign found no pilot at roster index 0 and never sent the start: both players stayed on the
/// loading screen. A train car is no mover and stays off the rosters.
/// </summary>
TEST_CASE("campaign co-op rosters: a train car is a scenario part but never a rostered mover")
{
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    game.CooperativeCampaign = true;
    game.CheckInId = 1;

    const auto car = std::make_shared<MCTrainCar>();
    car->ObjectClass = MCObjectClass::TrainCar;
    const auto enemy = std::make_shared<FakeMover>();
    enemy->ObjectClass = MCObjectClass::BattleMech;
    const auto hostUnit = std::make_shared<FakeMover>();
    hostUnit->ObjectClass = MCObjectClass::GroundVehicle;
    const auto ownUnit = std::make_shared<FakeMover>();
    ownUnit->ObjectClass = MCObjectClass::BattleMech;

    // The mission's order: the train first, then the enemy, then the players' units.
    CHECK(!game.AddPartObjectToRosters(car, false, 1));
    CHECK_EQ(game.NumMovers, 0);
    CHECK(game.AddPartObjectToRosters(enemy, false, 1));
    CHECK(game.AddPartObjectToRosters(hostUnit, true, 0));
    CHECK(game.AddPartObjectToRosters(ownUnit, true, 1));
    CHECK(!game.AddPartObjectToRosters(nullptr, true, 1));

    // Every roster slot holds a mover; the first is the first mover, not the car.
    CHECK_EQ(game.NumMovers, 3);
    CHECK(game.RosterMover(0) == enemy);
    CHECK_EQ(enemy->NetRosterIndex, 0);
    CHECK_EQ(hostUnit->NetRosterIndex, 1);
    CHECK_EQ(ownUnit->NetRosterIndex, 2);

    // A player's part goes on that player's roster; only this machine's player's goes among the local movers.
    CHECK(LockObject(game.PlayerMoverRoster[0][0]) == hostUnit);
    CHECK(LockObject(game.PlayerMoverRoster[1][0]) == ownUnit);
    CHECK_EQ(game.NumLocalMovers, 1);
    CHECK_EQ(ownUnit->NetPlayerId, 0);
    CHECK_EQ(hostUnit->NetPlayerId, -1);
}

/// <summary>
/// MCX0204 (72 turrets) stopped all three clients with "Too many turrets for multiplay" at the PvP roster's 64.
/// A campaign takes up to 200; a PvP match keeps its 64, which its 6-bit weapon-fire index needs (a 65th there ends the game, so it is not tried).
/// </summary>
TEST_CASE("campaign turret capacity holds the biggest mission and a PvP match keeps its limit")
{
    CHECK_EQ(MCMultiPlayer::TurretCapacityForMode(true), 200);
    CHECK_EQ(MCMultiPlayer::TurretCapacityForMode(false), 64);

    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    game.CooperativeCampaign = true;
    std::vector<std::shared_ptr<MCTurret>> turrets;
    for (int32_t index = 0; index < 105; ++index)
    {
        turrets.push_back(std::make_shared<MCTurret>());
        game.AddToTurretRoster(turrets.back());
        CHECK_EQ(turrets.back()->NetRosterIndex, index);
    }
    CHECK_EQ(game.NumTurrets, 105);
    CHECK(game.RosterTurret(104) == turrets.back());

    game.ResetScenarioRosters();
    CHECK_EQ(game.NumTurrets, 0);
    game.CooperativeCampaign = false;
    for (int32_t index = 0; index < MCMultiPlayer::LegacyMaxTurrets; ++index)
    {
        game.AddToTurretRoster(std::make_shared<MCTurret>());
    }
    CHECK_EQ(game.NumTurrets, 64);
}

TEST_CASE("campaign mover protocol can be negotiated before the guest receives StartMatch")
{
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    constexpr uint32_t HostId = 41;
    game.IsHost = false;
    game.CooperativeCampaign = false;
    game.HostID = HostId;
    game.ServerID = HostId;

    MCMPCampaignMoverProtocolVersionMessage message{};
    message.Header = GuaranteedHeader(MCMPMessageType::CampaignMoverProtocolVersion);
    message.Version = MCMPCampaignMoverProtocolVersion;
    std::array<uint8_t, sizeof(message)> wireMessage{};
    std::memcpy(wireMessage.data(), &message, sizeof(message));

    HandleAppCampaignMoverProtocolVersion(HostId, wireMessage);

    CHECK(game.CooperativeCampaignProtocolCompatible);
    CHECK(!game.CooperativeCampaign);

    message.Version = static_cast<uint16_t>(MCMPCampaignMoverProtocolVersion - 1);
    std::memcpy(wireMessage.data(), &message, sizeof(message));
    HandleAppCampaignMoverProtocolVersion(HostId, wireMessage);
    CHECK(!game.CooperativeCampaignProtocolCompatible);
}

TEST_CASE("campaign map reveal preserves signed authored teams and accepts a zero radius")
{
    for (const int8_t teamId : {-1, 0, 1, 2})
    {
        CHECK(IsCampaignMapRevealTeamValid(teamId));
        MCMPCampaignMapRevealMessage sent{};
        sent.TeamId = teamId;
        std::array<uint8_t, sizeof(sent)> wire{};
        std::memcpy(wire.data(), &sent, sizeof(sent));
        MCMPCampaignMapRevealMessage received{};
        std::memcpy(&received, wire.data(), sizeof(received));
        CHECK_EQ(received.TeamId, teamId);
    }
    CHECK(!IsCampaignMapRevealTeamValid(-2));
    CHECK(!IsCampaignMapRevealTeamValid(3));
    CHECK(!IsCampaignMapRevealTeamValid(256));

    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    MCMultiPlayer& game = InstallGame(scope);
    REQUIRE_EQ(game.Start(), 0);
    game.SessionManager->ConnectTcp("127.0.0.1:28895");
    MCFidpSession session(MultiPlayerAppGuid);
    session.SetName("campaign map reveal send test");
    REQUIRE_EQ(game.SessionManager->HostSession(session, "Host"), 0);
    game.IsHost = true;
    game.IsServer = true;
    game.HostID = game.SessionManager->MyPlayer()->Id;
    game.ServerID = game.HostID;
    game.CooperativeCampaign = true;
    game.CooperativeCampaignProtocolCompatible = true;
    game.ActiveCampaignMissionInstance = 1;
    GameConfiguration.CampaignScenario = "MIS0102";

    CHECK_EQ(game.SendCampaignMapReveal(-1, 0.0f, 0.0f, 0.0f), 0);
    CHECK_EQ(game.SendCampaignMapReveal(-2, 10.0f, 0.0f, 0.0f), -1);
    CHECK_EQ(game.SendCampaignMapReveal(1, -1.0f, 0.0f, 0.0f), -1);
}

TEST_CASE("campaign map reveal send throttle sends a repeated reveal once per refresh interval")
{
    CampaignMapRevealSendThrottle throttle;
    const CampaignMapRevealKey hq{1, 1, 60.0f, -720.0f, -4403.0f};

    // A script that re-issues the same reveal every tick sends it the first time and then once per interval.
    CHECK(throttle.ShouldSend(hq, 10.0));
    CHECK(!throttle.ShouldSend(hq, 10.016));
    CHECK(!throttle.ShouldSend(hq, 10.2));
    CHECK(throttle.ShouldSend(hq, 10.25));
    CHECK(!throttle.ShouldSend(hq, 10.3));
    CHECK(throttle.ShouldSend(hq, 10.6));

    // Any difference in the reveal is a different reveal and goes out at once.
    CHECK(throttle.ShouldSend({1, -1, 60.0f, -720.0f, -4403.0f}, 10.61));
    CHECK(throttle.ShouldSend({1, 1, 61.0f, -720.0f, -4403.0f}, 10.61));
    CHECK(throttle.ShouldSend({1, 1, 60.0f, -719.0f, -4403.0f}, 10.61));
    CHECK(throttle.ShouldSend({1, 1, 60.0f, -720.0f, -4402.0f}, 10.61));
    CHECK(throttle.ShouldSend({2, 1, 60.0f, -720.0f, -4403.0f}, 10.61));
    CHECK_EQ(throttle.Size(), size_t{6});

    // A clock that goes backwards never silences a reveal.
    CHECK(throttle.ShouldSend(hq, 5.0));

    // A runaway script cannot grow the table without bound.
    for (int32_t index = 0; index < 2000; index++)
    {
        throttle.ShouldSend({1, 1, 1.0f, static_cast<float>(index), 0.0f}, 20.0);
    }
    CHECK(throttle.Size() <= size_t{512});

    throttle.Reset();
    CHECK_EQ(throttle.Size(), size_t{0});
    CHECK(throttle.ShouldSend(hq, 30.0));
}

TEST_CASE("campaign map reveal standing applies only a reveal the host repeats, and only while it keeps arriving")
{
    CampaignMapRevealStanding standing;
    const CampaignMapRevealKey hq{3, 1, 60.0f, -720.0f, -4403.0f};
    const CampaignMapRevealKey oneShot{3, 1, 1000.0f, 6742.0f, -1634.0f};

    const auto applied = [&standing](uint32_t instance, double now)
    {
        std::vector<CampaignMapRevealKey> keys;
        standing.ApplyStanding(instance, now, [&keys](const CampaignMapRevealKey& key) { keys.push_back(key); });
        return keys;
    };

    // The first arrival is applied once by the handler and is not held: a reveal sent only once is seen as before.
    CHECK(standing.Received(oneShot, 1.0) == CampaignMapRevealReceipt::First);
    CHECK(!standing.IsStanding(oneShot, 1.0));
    CHECK(applied(3, 1.1).empty());

    // The same reveal arriving again within the window starts standing; further arrivals only refresh it.
    CHECK(standing.Received(hq, 2.0) == CampaignMapRevealReceipt::First);
    CHECK(applied(3, 2.1).empty());
    CHECK(standing.Received(hq, 2.25) == CampaignMapRevealReceipt::Repeated);
    CHECK(standing.IsStanding(hq, 2.25));
    CHECK(standing.Received(hq, 2.5) == CampaignMapRevealReceipt::Refreshed);

    // It is applied every frame between sends, for its own mission instance only.
    CHECK_EQ(applied(3, 2.6).size(), size_t{1});
    CHECK(applied(3, 3.4)[0] == hq);
    CHECK_EQ(applied(3, 3.5).size(), size_t{1});
    CHECK(applied(4, 3.0).empty());

    // It stops once the host stops sending it (the HQ lost, the mission over), and a late arrival starts over.
    CHECK(applied(3, 3.6).empty());
    CHECK(!standing.IsStanding(hq, 3.6));
    CHECK(standing.Received(hq, 9.0) == CampaignMapRevealReceipt::First);
    CHECK(applied(3, 9.1).empty());

    standing.Reset();
    CHECK_EQ(standing.Size(), size_t{0});
}

TEST_CASE("campaign vehicle pilot outcome: the host sends the decided fate once and a guest or a non-co-op game cannot")
{
    // The wire layout round-trips, and the protocol version moved with the new message.
    MCMPCampaignVehiclePilotOutcomeMessage sent{};
    sent.MissionInstance = 7;
    sent.PartId = 2061;
    sent.Died = 1;
    std::array<uint8_t, sizeof(sent)> wire{};
    std::memcpy(wire.data(), &sent, sizeof(sent));
    MCMPCampaignVehiclePilotOutcomeMessage received{};
    std::memcpy(&received, wire.data(), sizeof(received));
    CHECK_EQ(received.MissionInstance, 7u);
    CHECK_EQ(received.PartId, 2061);
    CHECK_EQ(received.Died, 1);
    CHECK_EQ(MCMPCampaignMoverProtocolVersion, 24);

    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    MCMultiPlayer& game = InstallGame(scope);
    REQUIRE_EQ(game.Start(), 0);
    game.SessionManager->ConnectTcp("127.0.0.1:28896");
    MCFidpSession session(MultiPlayerAppGuid);
    session.SetName("campaign vehicle pilot outcome test");
    REQUIRE_EQ(game.SessionManager->HostSession(session, "Host"), 0);
    game.IsHost = true;
    game.IsServer = true;
    game.HostID = game.SessionManager->MyPlayer()->Id;
    game.ServerID = game.HostID;
    game.CooperativeCampaign = true;
    game.CooperativeCampaignProtocolCompatible = true;

    // No mission instance yet: nothing goes out.
    CHECK_EQ(game.SendCampaignVehiclePilotOutcome(2061, true), -1);
    game.ActiveCampaignMissionInstance = 1;
    CHECK_EQ(game.SendCampaignVehiclePilotOutcome(2061, true), 0);
    CHECK_EQ(game.SendCampaignVehiclePilotOutcome(2062, false), 0);

    // A guest never sends it.
    game.IsHost = false;
    CHECK_EQ(game.SendCampaignVehiclePilotOutcome(2061, true), -1);
    game.IsHost = true;
    game.CooperativeCampaign = false;
    CHECK_EQ(game.SendCampaignVehiclePilotOutcome(2061, true), -1);
}

/// <summary>
/// MIS0401: Hunter's pilot died ejecting on the host (wounds 6.00) and "ejected" alive on the
/// guest (wounds 1.00), because a guest's pilot takes no wounds and the ejection reaches it as one bit. The host now
/// says when a player's mech pilot dies, and the guest applies it whichever of the message and the ejection comes first.
/// </summary>
TEST_CASE("campaign mech pilot outcome: the host reports a pilot's death, and a guest's pilot dies whichever comes first")
{
    // The wire layout round-trips.
    MCMPCampaignMechPilotOutcomeMessage sent{};
    sent.MissionInstance = 7;
    sent.PartId = 896;
    sent.Ejected = 1;
    std::array<uint8_t, sizeof(sent)> wire{};
    std::memcpy(wire.data(), &sent, sizeof(sent));
    MCMPCampaignMechPilotOutcomeMessage received{};
    std::memcpy(&received, wire.data(), sizeof(received));
    CHECK_EQ(received.MissionInstance, 7u);
    CHECK_EQ(received.PartId, 896);
    CHECK_EQ(received.Died, 1);
    CHECK_EQ(received.Ejected, 1);

    // What the guest's pilot becomes. The message first (still fit to fly): the ejection that follows takes it to six
    // wounds and death in MCMechWarrior::Eject, and still plays out; for a pilot that died outright, dead now.
    const MCPilotDeathApplied early = MCApplyPilotDeath(0, 0.0f, true);
    CHECK_EQ(early.Status, 0);
    CHECK_EQ(early.Wounds, 6.0f);
    const MCPilotDeathApplied outright = MCApplyPilotDeath(0, 0.0f, false);
    CHECK_EQ(outright.Status, 4);
    CHECK_EQ(outright.Wounds, 6.0f);
    // The ejection first (the guest's showed "ejected", wounds 1.00): dead now.
    const MCPilotDeathApplied late = MCApplyPilotDeath(3, 1.0f, true);
    CHECK_EQ(late.Status, 4);
    CHECK_EQ(late.Wounds, 6.0f);
    // Already dead stays as it is, whatever arrives again.
    const MCPilotDeathApplied again = MCApplyPilotDeath(4, 6.0f, true);
    CHECK_EQ(again.Status, 4);
    CHECK_EQ(again.Wounds, 6.0f);

    // Only the co-op host sends it, and only in a mission.
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    MCMultiPlayer& game = InstallGame(scope);
    REQUIRE_EQ(game.Start(), 0);
    game.SessionManager->ConnectTcp("127.0.0.1:28869");
    MCFidpSession session(MultiPlayerAppGuid);
    session.SetName("campaign mech pilot outcome test");
    REQUIRE_EQ(game.SessionManager->HostSession(session, "Host"), 0);
    game.IsHost = true;
    game.IsServer = true;
    game.HostID = game.SessionManager->MyPlayer()->Id;
    game.ServerID = game.HostID;
    game.CooperativeCampaign = true;
    game.CooperativeCampaignProtocolCompatible = true;
    CHECK_EQ(game.SendCampaignMechPilotOutcome(896, true), -1);
    game.ActiveCampaignMissionInstance = 1;
    CHECK_EQ(game.SendCampaignMechPilotOutcome(896, true), 0);
    CHECK_EQ(game.SendCampaignMechPilotOutcome(897, false), 0);
    game.IsHost = false;
    CHECK_EQ(game.SendCampaignMechPilotOutcome(896, true), -1);
    game.IsHost = true;
    game.CooperativeCampaign = false;
    CHECK_EQ(game.SendCampaignMechPilotOutcome(896, true), -1);
}

/// <summary>
/// A truck the host withdrew at its exit zone stayed on the guest's map. Since guests' copies of the mission's own
/// units are driven by the host they run no brain, so they never get the
/// Withdraw order that sets the flag, and nothing else said the unit had gone. The host now says so, once for a unit.
/// </summary>
/// <summary>
/// Over the internet both machines can sit on the plain multiplayer session screen for seconds while the host
/// checks the save, and it looks like the PvP lobby. The screen now says what is happening above its player list.
/// </summary>
/// <summary>
/// When the machines' Mech Bay stocks differ, the logs must show where that began. Each machine now logs its whole
/// stock with a checksum and every change to it.
/// </summary>
/// <summary>
/// With lag, refused refits were behind by exactly one revision, and the one was the guest's own request of a second
/// before, whose answer had not come back. A guest now stamps a request ahead by its own requests still unanswered.
/// </summary>
TEST_CASE("co-op refit requests: a guest stamps a request ahead by its own unanswered ones")
{
    MCCoopProfileSync::PendingRequests pending;
    // The log's case: the guest holds revision 8. Its first change goes out stamped 8; the host accepts and goes to 9.
    CHECK_EQ(MCCoopProfileSync::RequestRevision(8, pending.Ahead(1000)), 8u);
    pending.Sent(1000);
    // A second change 1.5 s later, the answer still on its way: stamped 9, which is what the host now holds (it went
    // out stamped 8 and was refused as stale).
    CHECK_EQ(MCCoopProfileSync::RequestRevision(8, pending.Ahead(2500)), 9u);
    pending.Sent(2500);
    CHECK_EQ(MCCoopProfileSync::RequestRevision(8, pending.Ahead(2600)), 10u);
    // The first answer arrives: the guest now holds 9 with one request outstanding, so the next is stamped 10 still.
    pending.Answered();
    CHECK_EQ(MCCoopProfileSync::RequestRevision(9, pending.Ahead(2700)), 10u);
    pending.Answered();
    CHECK_EQ(MCCoopProfileSync::RequestRevision(10, pending.Ahead(2800)), 10u);
    // An answer with nothing outstanding (the host changed this player's unit by itself) changes nothing.
    pending.Answered();
    CHECK_EQ(pending.Ahead(2900), 0u);

    // An answer that never comes is forgotten after 20 s without a new request, not counted for good.
    pending.Sent(5000);
    CHECK_EQ(pending.Ahead(5000 + MCCoopProfileSync::PendingRequests::ForgetAfterMs - 1), 1u);
    CHECK_EQ(pending.Ahead(5000 + MCCoopProfileSync::PendingRequests::ForgetAfterMs), 0u);
    pending.Sent(40000);
    pending.Clear();
    CHECK_EQ(pending.Ahead(40001), 0u);
}

TEST_CASE("co-op stock log: the list, its checksum and the changes between two stocks")
{
    const std::map<int32_t, int32_t> host = {{104, 1}, {143, 4}, {147, 0}};
    const std::map<int32_t, int32_t> guest = {{104, 1}, {143, 5}};
    // Parts with none in stock are left out, so a part at 0 and a part never listed read the same.
    CHECK_EQ(MCCoopStockList(host), std::string("104:1,143:4"));
    CHECK_EQ(MCCoopStockList(guest), std::string("104:1,143:5"));
    CHECK_EQ(MCCoopStockList({}), std::string());
    CHECK(MCCoopStockChecksum(host) != MCCoopStockChecksum(guest));
    CHECK_EQ(MCCoopStockChecksum(host), MCCoopStockChecksum({{143, 4}, {104, 1}}));

    // One more of 143, as on the guest; a part used up; a part that appears.
    CHECK_EQ(MCCoopStockChanges(host, guest), std::string("143:4->5"));
    CHECK_EQ(MCCoopStockChanges(guest, {{143, 5}}), std::string("104:1->0"));
    CHECK_EQ(MCCoopStockChanges({{143, 5}}, {{125, 2}, {143, 5}}), std::string("125:0->2"));
    CHECK_EQ(MCCoopStockChanges(host, host), std::string());
}

TEST_CASE("co-op start notice: the session screen says who is awaited, that it is starting, or that it failed")
{
    const std::array<std::string, 1> one = {"Alice"};
    const std::array<std::string, 2> two = {"Alice", "Carol"};
    const std::array<std::string, 3> three = {"Alice", "Carol", "Dave"};
    CHECK_EQ(MPJoinNames(std::span<const std::string>()), std::string());
    CHECK_EQ(MPJoinNames(one), std::string("Alice"));
    CHECK_EQ(MPJoinNames(two), std::string("Alice and Carol"));
    CHECK_EQ(MPJoinNames(three), std::string("Alice, Carol and Dave"));

    CHECK_EQ(MPStartNoticeText(MPStartNoticeKind::None), std::string());
    CHECK_EQ(MPStartNoticeText(MPStartNoticeKind::HostWaiting, MPJoinNames(one)),
             std::string("Co-op campaign: waiting for Alice to join"));
    CHECK_EQ(MPStartNoticeText(MPStartNoticeKind::Starting),
             std::string("Starting the co-op campaign. This can take up to 30 seconds. Don't close the game."));
    CHECK_EQ(MPStartNoticeText(MPStartNoticeKind::HostFailed, "Alice did not answer in time"),
             std::string("Co-op could not start: Alice did not answer in time. Close the game and host again."));
    CHECK_EQ(MPStartNoticeText(MPStartNoticeKind::GuestFailed),
             std::string("The host could not start co-op. Close the game and join again."));
    CHECK(!MPStartNoticeText(MPStartNoticeKind::GuestWaiting).empty());
    CHECK_EQ(static_cast<int32_t>(MCMPMessageType::ConfiguredMatchGaveUp), 93);
    CHECK_EQ(static_cast<int32_t>(MCMPMessageType::CampaignMapPing), 94);

    // No session, no notice.
    CHECK_EQ(MPConfiguredMatchNotice(), std::string());

    // The host begins the start only when every other player is in the all-players group (over a VPN the question
    // went out before the guest had joined the group, so the guest was never asked: seven of nine starts).
    const std::array<uint32_t, 2> guests = {232062980u, 232062984u};
    const std::array<uint32_t, 2> hostAndFirst = {232062976u, 232062980u};
    const std::array<uint32_t, 3> everyone = {232062976u, 232062980u, 232062984u};
    CHECK_EQ(MPPlayersNotInGroup(guests, std::span<const uint32_t>()).size(), size_t{2});
    REQUIRE_EQ(MPPlayersNotInGroup(guests, hostAndFirst).size(), size_t{1});
    CHECK_EQ(MPPlayersNotInGroup(guests, hostAndFirst)[0], 232062984u);
    CHECK(MPPlayersNotInGroup(guests, everyone).empty());
    CHECK(MPPlayersNotInGroup(std::span<const uint32_t>(), everyone).empty());
}

TEST_CASE("campaign mover withdrawn: the host reports a withdrawal once, and a guest's copy takes it once")
{
    // The wire layout round-trips.
    MCMPCampaignMoverWithdrawnMessage sent{};
    sent.MissionInstance = 9;
    sent.PartId = 2116;
    std::array<uint8_t, sizeof(sent)> wire{};
    std::memcpy(wire.data(), &sent, sizeof(sent));
    MCMPCampaignMoverWithdrawnMessage received{};
    std::memcpy(&received, wire.data(), sizeof(received));
    CHECK_EQ(received.MissionInstance, 9u);
    CHECK_EQ(received.PartId, 2116);
    CHECK_EQ(static_cast<int32_t>(MCMPMessageType::CampaignMoverWithdrawn), 92);

    // The host's side: the co-op host, a mech or a vehicle, and the first time only (the withdrawn branch of
    // HandleDestruction ran three times for truck 2116: exit zone, off the map, off the map again).
    CHECK(MCHostReportsWithdrawal(true, true, true, false));
    CHECK(!MCHostReportsWithdrawal(true, true, true, true));
    CHECK(!MCHostReportsWithdrawal(true, false, true, false)); // a guest reports nothing
    CHECK(!MCHostReportsWithdrawal(false, true, true, false)); // nor does another kind of game
    CHECK(!MCHostReportsWithdrawal(true, true, false, false)); // an elemental keeps its own AI on a guest

    // The guest's side. A copy that was never told to withdraw (flag clear, pilot fit) takes it; so does one this guest
    // shows destroyed (the host's unit, killed with its Withdraw order, left no wreck); one withdrawn here already does not.
    CHECK(MCGuestTakesHostWithdrawal(false, 0));
    CHECK(MCGuestTakesHostWithdrawal(false, 4));
    CHECK(MCGuestTakesHostWithdrawal(true, 0)); // the flag alone is not withdrawn: the pilot's alarm has not run
    CHECK(!MCGuestTakesHostWithdrawal(true, 2));

    // Only the co-op host sends it, and only in a mission.
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    MCMultiPlayer& game = InstallGame(scope);
    REQUIRE_EQ(game.Start(), 0);
    game.SessionManager->ConnectTcp("127.0.0.1:28870");
    MCFidpSession session(MultiPlayerAppGuid);
    session.SetName("campaign mover withdrawn test");
    REQUIRE_EQ(game.SessionManager->HostSession(session, "Host"), 0);
    game.IsHost = true;
    game.IsServer = true;
    game.HostID = game.SessionManager->MyPlayer()->Id;
    game.ServerID = game.HostID;
    game.CooperativeCampaign = true;
    game.CooperativeCampaignProtocolCompatible = true;
    CHECK_EQ(game.SendCampaignMoverWithdrawn(2116), -1);
    game.ActiveCampaignMissionInstance = 1;
    CHECK_EQ(game.SendCampaignMoverWithdrawn(2116), 0);
    game.IsHost = false;
    CHECK_EQ(game.SendCampaignMoverWithdrawn(2116), -1);
    game.IsHost = true;
    game.CooperativeCampaign = false;
    CHECK_EQ(game.SendCampaignMoverWithdrawn(2116), -1);
}

TEST_CASE("campaign pause: only the co-op host pauses a running mission, and a guest follows the host's numbered toggles")
{
    // The wire layout round-trips.
    MCMPCampaignPauseMessage sent{};
    sent.MissionInstance = 3;
    sent.Sequence = 9;
    sent.Paused = 1;
    std::array<uint8_t, sizeof(sent)> sentWire{};
    std::memcpy(sentWire.data(), &sent, sizeof(sent));
    MCMPCampaignPauseMessage received{};
    std::memcpy(&received, sentWire.data(), sizeof(received));
    CHECK_EQ(received.MissionInstance, 3u);
    CHECK_EQ(received.Sequence, 9u);
    CHECK_EQ(received.Paused, 1);

    const int32_t savedTurn = Turn;
    const uint32_t savedResult = ScenarioResult;
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    scope.Context().SetScenario(std::make_unique<MCScenario>());
    MCMultiPlayer& game = InstallGame(scope);
    REQUIRE_EQ(game.Start(), 0);
    game.SessionManager->ConnectTcp("127.0.0.1:28897");
    MCFidpSession session(MultiPlayerAppGuid);
    session.SetName("campaign pause test");
    REQUIRE_EQ(game.SessionManager->HostSession(session, "Host"), 0);
    game.IsHost = true;
    game.IsServer = true;
    game.HostID = game.SessionManager->MyPlayer()->Id;
    game.ServerID = game.HostID;
    game.CooperativeCampaign = true;
    game.CooperativeCampaignProtocolCompatible = true;
    Turn = 10;
    ScenarioResult = 0;
    GamePaused = false;

    // Nothing goes out before the mission runs, or during the start-up countdown.
    CHECK_EQ(game.SendCampaignPause(true), -1);
    game.InMission = true;
    game.ActiveCampaignMissionInstance = 1;
    CHECK(game.CanPauseCampaignMission());
    Scenario()->StartingUp = true;
    CHECK(!game.CanPauseCampaignMission());
    CHECK_EQ(game.SendCampaignPause(true), -1);
    CHECK(!GamePaused);
    Scenario()->StartingUp = false;

    // The host pauses: its own game freezes and the toggle is numbered.
    Scenario()->MissionStartTime = 1000;
    CHECK_EQ(game.SendCampaignPause(true), 0);
    CHECK(GamePaused);
    CHECK_EQ(game.CampaignPauseSequence, 1u);

    // A second press straight after is the double tap the cooldown swallows.
    CHECK(!game.ToggleCampaignPause());
    CHECK(GamePaused);

    // Once the final result is in, a new pause is refused, but resuming never is; the time spent paused moves the
    // mission clock on, so nothing ran down meanwhile.
    ScenarioResult = 1;
    CHECK(!game.CanPauseCampaignMission());
    game.CampaignPauseStartedMs -= 2000;
    CHECK_EQ(game.SendCampaignPause(false), 0);
    CHECK(!GamePaused);
    CHECK(Scenario()->MissionStartTime >= 3000u);
    CHECK_EQ(game.SendCampaignPause(true), -1);
    ScenarioResult = 0;

    // A guest never sends it, and a non-co-op game does not either.
    game.IsHost = false;
    CHECK_EQ(game.SendCampaignPause(true), -1);
    CHECK(!game.ToggleCampaignPause());

    // A guest takes the host's toggles in order, and only from the host.
    constexpr uint32_t StrangerId = 91;
    const auto toggle = [&](uint32_t from, uint32_t instance, uint32_t sequence, bool paused)
    {
        MCMPCampaignPauseMessage message{};
        message.Header = GuaranteedHeader(MCMPMessageType::CampaignPause);
        message.MissionInstance = instance;
        message.Sequence = sequence;
        message.Paused = paused ? 1 : 0;
        std::array<uint8_t, sizeof(message)> wire{};
        std::memcpy(wire.data(), &message, sizeof(message));
        HandleAppCampaignPause(from, wire);
    };
    game.CampaignPauseSequence = 0;
    toggle(StrangerId, 1, 1, true);
    CHECK(!GamePaused);
    toggle(game.HostID, 2, 1, true);
    CHECK(!GamePaused);
    toggle(game.HostID, 1, 1, true);
    CHECK(GamePaused);
    toggle(game.HostID, 1, 3, false);
    CHECK(!GamePaused);

    // A late copy of the older pause does not undo the newer resume.
    toggle(game.HostID, 1, 2, true);
    CHECK(!GamePaused);
    CHECK_EQ(game.CampaignPauseSequence, 3u);

    // A pause that arrives as the mission ends is ignored, and the end of the mission lifts a pause in force.
    ScenarioResult = 1;
    toggle(game.HostID, 1, 4, true);
    CHECK(!GamePaused);
    ScenarioResult = 0;
    toggle(game.HostID, 1, 5, true);
    CHECK(GamePaused);
    MCMPLongMessage end{};
    end.Header = GuaranteedHeader(MCMPMessageType::EndScenario);
    end.Value = 1;
    std::array<uint8_t, sizeof(end)> endWire{};
    std::memcpy(endWire.data(), &end, sizeof(end));
    HandleAppEndScenario(game.HostID, endWire);
    CHECK(!GamePaused);

    GamePaused = false;
    ScenarioResult = savedResult;
    Turn = savedTurn;
}

/// <summary>
/// The host's mission scripts announce objectives and set markers; a guest's own script run usually never reaches those
/// lines, so the host sends each as a cue. Only the host of a running co-op mission sends, and a guest plays a line once
/// whether its own script or the host's cue asks first.
/// </summary>
TEST_CASE("campaign script cue: only the co-op host sends one, and a guest plays a repeated line once")
{
    // The wire layout round-trips.
    MCMPCampaignScriptCueMessage sent{};
    sent.MissionInstance = 4;
    sent.Id = 1;
    sent.X = -4325.0f;
    sent.Y = -2718.0f;
    sent.Kind = static_cast<uint8_t>(MCCampaignScriptCueKind::ObjectivePosition);
    std::array<uint8_t, sizeof(sent)> wire{};
    std::memcpy(wire.data(), &sent, sizeof(sent));
    MCMPCampaignScriptCueMessage received{};
    std::memcpy(&received, wire.data(), sizeof(received));
    CHECK_EQ(received.MissionInstance, 4u);
    CHECK_EQ(received.Id, 1);
    CHECK_EQ(received.X, -4325.0f);
    CHECK_EQ(received.Y, -2718.0f);
    CHECK_EQ(received.Kind, 2);

    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    MCMultiPlayer& game = InstallGame(scope);
    REQUIRE_EQ(game.Start(), 0);
    game.SessionManager->ConnectTcp("127.0.0.1:28899");
    MCFidpSession session(MultiPlayerAppGuid);
    session.SetName("campaign script cue test");
    REQUIRE_EQ(game.SessionManager->HostSession(session, "Host"), 0);
    game.IsHost = true;
    game.IsServer = true;
    game.HostID = game.SessionManager->MyPlayer()->Id;
    game.ServerID = game.HostID;
    game.CooperativeCampaign = true;
    game.CooperativeCampaignProtocolCompatible = true;

    // No mission instance yet: nothing goes out.
    CHECK_EQ(game.SendCampaignScriptCue(MCCampaignScriptCueKind::Betty, 7), -1);
    game.ActiveCampaignMissionInstance = 1;
    CHECK_EQ(game.SendCampaignScriptCue(MCCampaignScriptCueKind::Betty, 7), 0);
    CHECK_EQ(game.CampaignScriptSoundPlayedMs.size(), 1u);

    // The same line again straight away is covered by the first cue; another line, or a marker, is its own.
    CHECK_EQ(game.SendCampaignScriptCue(MCCampaignScriptCueKind::Betty, 7), 0);
    CHECK_EQ(game.CampaignScriptSoundPlayedMs.size(), 1u);
    CHECK_EQ(game.SendCampaignScriptCue(MCCampaignScriptCueKind::Music, 7), 0);
    CHECK_EQ(game.CampaignScriptSoundPlayedMs.size(), 2u);
    CHECK_EQ(game.SendCampaignScriptCue(MCCampaignScriptCueKind::ObjectivePosition, 1, -4325.0f, -2718.0f, 0.0f), 0);
    CHECK_EQ(game.CampaignScriptSoundPlayedMs.size(), 2u);

    // The host always plays what its own scripts ask for.
    CHECK(game.AllowCampaignScriptSound(MCCampaignScriptCueKind::Betty, 7));
    CHECK(game.AllowCampaignScriptSound(MCCampaignScriptCueKind::Betty, 7));

    // A guest never sends, and plays a line once: the repeat inside the window is dropped, an older one plays again.
    game.IsHost = false;
    game.CampaignScriptSoundPlayedMs.clear();
    CHECK_EQ(game.SendCampaignScriptCue(MCCampaignScriptCueKind::Betty, 7), -1);
    CHECK(game.AllowCampaignScriptSound(MCCampaignScriptCueKind::Betty, 7));
    CHECK(!game.AllowCampaignScriptSound(MCCampaignScriptCueKind::Betty, 7));
    CHECK(game.AllowCampaignScriptSound(MCCampaignScriptCueKind::Betty, 8));
    CHECK(game.AllowCampaignScriptSound(MCCampaignScriptCueKind::Music, 7));
    game.CampaignScriptSoundPlayedMs[{static_cast<uint8_t>(MCCampaignScriptCueKind::Betty), 7}] -=
        MCMultiPlayer::CampaignScriptCueRepeatMs;
    CHECK(game.AllowCampaignScriptSound(MCCampaignScriptCueKind::Betty, 7));

    // A cue for another mission instance, or of an unknown kind, is refused.
    MCMPCampaignScriptCueMessage cue{};
    cue.MissionInstance = 2;
    cue.Kind = static_cast<uint8_t>(MCCampaignScriptCueKind::Betty);
    CHECK(!game.ReceiveCampaignScriptCue(cue));
    cue.MissionInstance = 1;
    cue.Kind = 3;
    CHECK(!game.ReceiveCampaignScriptCue(cue));

    // Outside a co-op campaign nothing is held back or sent.
    game.CooperativeCampaign = false;
    CHECK(game.AllowCampaignScriptSound(MCCampaignScriptCueKind::Betty, 7));
    CHECK(game.AllowCampaignScriptSound(MCCampaignScriptCueKind::Betty, 7));
    game.IsHost = true;
    CHECK_EQ(game.SendCampaignScriptCue(MCCampaignScriptCueKind::Betty, 7), -1);
}

/// <summary>
/// The shared co-op stock holds undamaged parts only, as the repair screen keeps it on the machine that makes a change;
/// the other machines must count a refit the same way or their stock drifts from the host's.
/// </summary>
TEST_CASE("campaign co-op stock: a damaged part taken off a unit is not counted back into the shared stock")
{
    // Mounting from the stock takes one; an undamaged part dragged off comes back.
    CHECK_EQ(MCCoopStockDelta(1, 2, 0, 0), 1);
    CHECK_EQ(MCCoopStockDelta(2, 1, 0, 0), -1);
    CHECK_EQ(MCCoopStockDelta(0, 3, 0, 0), 3);

    // A damaged part dragged off is thrown away (the session's broken Clan sensor): nothing comes back.
    CHECK_EQ(MCCoopStockDelta(1, 0, 1, 0), 0);
    CHECK_EQ(MCCoopStockDelta(2, 1, 1, 0), 0);

    // With one damaged and one sound copy, taking the sound one off returns it.
    CHECK_EQ(MCCoopStockDelta(2, 1, 1, 1), -1);

    // A damaged part moved onto this unit from another came from that unit, not from the stock.
    CHECK_EQ(MCCoopStockDelta(0, 1, 0, 1), 0);

    // Repairing a part the stock does not hold (an engine, internals) in place, or no change at all, leaves it alone.
    CHECK_EQ(MCCoopStockDelta(1, 1, 1, 0), 0);
    CHECK_EQ(MCCoopStockDelta(2, 2, 0, 0), 0);
}

TEST_CASE("campaign co-op stock: a weapon or equipment repaired in place takes its replacement from the shared stock")
{
    // Repair Items took a spare from the stock on the machine that clicked it, and the other
    // machine counted the repair as free, so one of them was a part short until the next mission's load.
    CHECK_EQ(MCCoopStockDelta(1, 1, 1, 0, true), 1);
    CHECK_EQ(MCCoopStockDelta(3, 3, 2, 0, true), 2);
    // A host's refusal sends the damaged copy back: the spare returns to the stock.
    CHECK_EQ(MCCoopStockDelta(1, 1, 0, 1, true), -1);

    // Everything else counts as it does for any part.
    CHECK_EQ(MCCoopStockDelta(1, 2, 0, 0, true), 1);
    CHECK_EQ(MCCoopStockDelta(2, 1, 0, 0, true), -1);
    CHECK_EQ(MCCoopStockDelta(0, 3, 0, 0, true), 3);
    CHECK_EQ(MCCoopStockDelta(1, 0, 1, 0, true), 0);
    CHECK_EQ(MCCoopStockDelta(2, 1, 1, 0, true), 0);
    CHECK_EQ(MCCoopStockDelta(2, 1, 1, 1, true), -1);
    CHECK_EQ(MCCoopStockDelta(0, 1, 0, 1, true), 0);
    CHECK_EQ(MCCoopStockDelta(2, 2, 0, 0, true), 0);
}

/// <summary>
/// The host's difficulty is the party's: only the host of a co-op campaign announces it, a guest adopts it from the host
/// alone (keeping its own setting aside) and has its own back when the session ends.
/// </summary>
TEST_CASE("campaign difficulty: guests adopt the host's setting for the session and get their own back")
{
    const int32_t savedDifficulty = GameDifficulty;

    // What goes on the wire is what the host's combat scaling reads: easy, hard, or regular for anything else.
    CHECK_EQ(MCMultiPlayer::CampaignDifficultyOnWire(0), 0);
    CHECK_EQ(MCMultiPlayer::CampaignDifficultyOnWire(1), 1);
    CHECK_EQ(MCMultiPlayer::CampaignDifficultyOnWire(2), 2);
    CHECK_EQ(MCMultiPlayer::CampaignDifficultyOnWire(3), 1);
    CHECK_EQ(MCMultiPlayer::CampaignDifficultyOnWire(-1), 1);

    {
        MCTestContextScope scope;
        scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
        MCMultiPlayer& game = InstallGame(scope);
        REQUIRE_EQ(game.Start(), 0);
        game.SessionManager->ConnectTcp("127.0.0.1:28899");
        MCFidpSession session(MultiPlayerAppGuid);
        session.SetName("campaign difficulty test");
        REQUIRE_EQ(game.SessionManager->HostSession(session, "Host"), 0);
        game.HostID = game.SessionManager->MyPlayer()->Id;
        game.ServerID = game.HostID;

        // Only the host of a co-op campaign announces it, and the host takes no one else's.
        game.IsHost = true;
        game.IsServer = true;
        GameDifficulty = 2;
        CHECK_EQ(game.SendCampaignDifficulty(), -1);
        game.CooperativeCampaign = true;
        CHECK_EQ(game.SendCampaignDifficulty(), 0);
        game.ApplyHostDifficulty(0);
        CHECK_EQ(GameDifficulty, 2);
        CHECK_EQ(game.HostDifficulty, -1);

        // A guest never announces one.
        game.IsHost = false;
        game.IsServer = false;
        CHECK_EQ(game.SendCampaignDifficulty(), -1);

        constexpr uint32_t StrangerId = 91;
        const auto announce = [&](uint32_t from, uint8_t difficulty)
        {
            MCMPCampaignDifficultyMessage message{};
            message.Header = GuaranteedHeader(MCMPMessageType::CampaignDifficulty);
            message.Difficulty = difficulty;
            std::array<uint8_t, sizeof(message)> wire{};
            std::memcpy(wire.data(), &message, sizeof(message));
            HandleAppCampaignDifficulty(from, wire);
        };

        // This guest's own setting is easy. Someone else's announcement, or a value out of range, changes nothing.
        GameDifficulty = 0;
        announce(StrangerId, 2);
        CHECK_EQ(GameDifficulty, 0);
        CHECK_EQ(game.HostDifficulty, -1);
        announce(game.HostID, 3);
        CHECK_EQ(GameDifficulty, 0);
        CHECK_EQ(game.HostDifficulty, -1);

        // The host's is adopted, with the guest's own kept aside; a later change by the host follows.
        announce(game.HostID, 2);
        CHECK_EQ(GameDifficulty, 2);
        CHECK_EQ(game.HostDifficulty, 2);
        CHECK_EQ(game.OwnDifficulty, 0);
        announce(game.HostID, 1);
        CHECK_EQ(GameDifficulty, 1);
        CHECK_EQ(game.HostDifficulty, 1);
        CHECK_EQ(game.OwnDifficulty, 0);
    }

    // The session is over: the guest's own setting is back.
    CHECK_EQ(GameDifficulty, 0);
    GameDifficulty = savedDifficulty;
}

/// <summary>
/// The retail PREFS.CFG says easy, so a host that never picked a difficulty played the campaign on easy. A co-op
/// host starts on regular unless the player picked the difficulty in the drop-down.
/// </summary>
TEST_CASE("campaign difficulty: a host that never picked one starts on regular")
{
    const int32_t savedDifficulty = GameDifficulty;
    const bool savedChosen = GameDifficultyChosen;

    // The install's easy, never picked: regular.
    GameDifficulty = 0;
    GameDifficultyChosen = false;
    CHECK(UseRegularDifficultyUnlessChosen());
    CHECK_EQ(GameDifficulty, 1);

    // Already regular: nothing to do.
    CHECK(!UseRegularDifficultyUnlessChosen());
    CHECK_EQ(GameDifficulty, 1);

    // Easy or hard that the player picked stays.
    GameDifficultyChosen = true;
    GameDifficulty = 0;
    CHECK(!UseRegularDifficultyUnlessChosen());
    CHECK_EQ(GameDifficulty, 0);
    GameDifficulty = 2;
    CHECK(!UseRegularDifficultyUnlessChosen());
    CHECK_EQ(GameDifficulty, 2);

    GameDifficulty = savedDifficulty;
    GameDifficultyChosen = savedChosen;
}

TEST_CASE("campaign pause: the host waits until every guest has reported that its start-up is over")
{
    const int32_t savedTurn = Turn;
    const uint32_t savedResult = ScenarioResult;
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    scope.Context().SetScenario(std::make_unique<MCScenario>());
    MCMultiPlayer& game = InstallGame(scope);
    REQUIRE_EQ(game.Start(), 0);
    game.SessionManager->ConnectTcp("127.0.0.1:28898");
    MCFidpSession session(MultiPlayerAppGuid);
    session.SetName("campaign pause startup test");
    REQUIRE_EQ(game.SessionManager->HostSession(session, "Alice"), 0);

    const std::shared_ptr<MCFidpPlayer> host = game.SessionManager->MyPlayer();
    host->HasPlayerNumber = true;
    host->PlayerNumber = 0;
    constexpr uint32_t BobId = 78;
    constexpr uint32_t CarolId = 79;
    auto bob = std::make_shared<MCFidpPlayer>(BobId, DPNAME{std::string("Bob"), std::nullopt}, 0);
    bob->HasPlayerNumber = true;
    bob->PlayerNumber = 1;
    auto carol = std::make_shared<MCFidpPlayer>(CarolId, DPNAME{std::string("Carol"), std::nullopt}, 0);
    carol->HasPlayerNumber = true;
    carol->PlayerNumber = 2;
    game.SessionManager->Players.push_back(bob);
    game.SessionManager->Players.push_back(carol);
    game.IsHost = true;
    game.IsServer = true;
    game.HostID = host->Id;
    game.ServerID = host->Id;
    game.CooperativeCampaign = true;
    game.CooperativeCampaignProtocolCompatible = true;
    game.Match.Team1Players = {host->Id, BobId, CarolId};
    game.InMission = true;
    game.ActiveCampaignMissionInstance = 1;
    Turn = 10;
    ScenarioResult = 0;
    GamePaused = false;

    const auto report = [&](uint32_t from, int8_t slot, uint32_t instance)
    {
        MCMPCampaignStartupDoneMessage message{};
        message.Header = GuaranteedHeader(MCMPMessageType::CampaignStartupDone);
        message.MissionInstance = instance;
        message.CheckInId = slot;
        std::array<uint8_t, sizeof(message)> wire{};
        std::memcpy(wire.data(), &message, sizeof(message));
        HandleAppCampaignStartupDone(from, wire);
    };

    // The host's own mission is running, but nobody else has said so: the pause waits for Bob, then Carol.
    CHECK(game.CanPauseCampaignMission());
    CHECK(game.HostPauseRefusal().find("Bob") != std::string::npos);
    CHECK_EQ(game.SendCampaignPause(true), -1);
    CHECK(!game.ToggleCampaignPause());
    CHECK(!GamePaused);

    // A report for another player's slot, or for another mission instance, counts for nothing.
    report(BobId, 2, 1);
    report(BobId, 1, 2);
    CHECK(game.HostPauseRefusal().find("Bob") != std::string::npos);

    report(BobId, 1, 1);
    CHECK(game.HostPauseRefusal().find("Carol") != std::string::npos);
    CHECK_EQ(game.SendCampaignPause(true), -1);

    report(CarolId, 2, 1);
    CHECK(game.HostPauseRefusal().empty());
    CHECK_EQ(game.SendCampaignPause(true), 0);
    CHECK(GamePaused);

    // Resuming is never held up, and the next mission starts waiting again.
    CHECK_EQ(game.SendCampaignPause(false), 0);
    CHECK(!GamePaused);
    game.ResetScenarioRosters();
    game.ActiveCampaignMissionInstance = 2;
    CHECK(game.HostPauseRefusal().find("Bob") != std::string::npos);

    // A guest that has left is not waited for.
    game.CampaignDepartedPlayers.insert(CarolId);
    report(BobId, 1, 2);
    CHECK(game.HostPauseRefusal().empty());

    // Only a guest reports, once per mission instance, and not before it has a mission instance.
    CHECK_EQ(game.SendCampaignStartupDone(), -1);
    game.IsHost = false;
    game.CampaignStartupReported = true;
    CHECK_EQ(game.SendCampaignStartupDone(), -1);
    game.CampaignStartupReported = false;
    game.ActiveCampaignMissionInstance = 0;
    CHECK_EQ(game.SendCampaignStartupDone(), -1);
    game.ActiveCampaignMissionInstance = 2;
    game.IsHost = true;

    // The refusal names the reason, so a press that does nothing can be explained from the log.
    Turn = 3;
    Scenario()->StartingUp = true;
    CHECK(game.PauseRefusal().find("starting up") != std::string::npos);
    Scenario()->StartingUp = false;
    Turn = 10;
    ScenarioResult = 2;
    CHECK(game.PauseRefusal().find("result") != std::string::npos);

    GamePaused = false;
    ScenarioResult = savedResult;
    Turn = savedTurn;
}

TEST_CASE("team status count: a co-op roster entry that never had a part id counts as destroyed, not as alive")
{
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    game.CooperativeCampaign = true;

    // A script's force-dead check treats nonexistent units as alive for ever, so an entry that can never be created
    // (no part id) must not count as one; an entry with an id that merely fails to resolve may still be created.
    MCTeam team(0, -1);
    team.Roster = {-1, 77};
    std::array<int32_t, 9> counts{};
    team.StatusCount(counts);
    CHECK_EQ(counts[2], 1);
    CHECK_EQ(counts[8], 1);
    CHECK_EQ(counts[0], 0);

    team.Roster = {-1, -1, -1};
    counts.fill(0);
    team.StatusCount(counts);
    CHECK_EQ(counts[2], 3);
    CHECK_EQ(counts[8], 0);
}

TEST_CASE("campaign scenario start self-dispatch uses the bounded packet sent to the party")
{
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    scope.Context().SetScenario(std::make_unique<MCScenario>());
    MCMultiPlayer& game = InstallGame(scope);
    REQUIRE_EQ(game.Start(), 0);
    game.SessionManager->ConnectTcp("127.0.0.1:28891");
    MCFidpSession session(MultiPlayerAppGuid);
    session.SetName("campaign start test");
    REQUIRE_EQ(game.SessionManager->HostSession(session, "Host"), 0);
    game.IsServer = true;
    game.IsHost = true;
    game.ServerID = game.SessionManager->MyPlayer()->Id;
    game.HostID = game.ServerID;
    game.CooperativeCampaign = true;
    game.CooperativeCampaignProtocolCompatible = true;
    game.HandleOwnMessages = true;

    CHECK_EQ(game.SendStartScenario(std::span<const int32_t>{}, "MIS0101"), 0);
    CHECK(game.InMission);
    CHECK_EQ(game.ActiveCampaignMissionInstance, 1u);
}

TEST_CASE("campaign tactical support is host-only and retains the authored shared allotment")
{
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);

    game.CooperativeCampaign = true;
    game.IsServer = true;
    CHECK(game.CanUseTacticalSupport());
    CHECK(!game.CanAcceptPlayerArtilleryRequest());
    CHECK_EQ(MCMultiPlayer::TacticalSupportForPlayer(true, 0, 0, 3), 3);
    CHECK_EQ(MCMultiPlayer::TacticalSupportForPlayer(true, 1, 0, 3), 0);
    CHECK_EQ(MCMultiPlayer::TacticalSupportForPlayer(true, 2, 0, 3), 0);

    game.IsServer = false;
    CHECK(!game.CanUseTacticalSupport());

    // Ordinary PvP keeps its existing per-player allotment and request path.
    game.CooperativeCampaign = false;
    CHECK(game.CanUseTacticalSupport());
    CHECK(game.CanAcceptPlayerArtilleryRequest());
    CHECK_EQ(MCMultiPlayer::TacticalSupportForPlayer(false, 1, 0, 1), 1);
}

TEST_CASE("co-op diagnostics: a logged-once line is once per mission, not once per sitting")
{
    // Missions reuse part numbers, so a sitting-long memory hid later missions' lines.
    MCOncePerMission<int32_t> once;
    CHECK(once.First(1, 2048));
    CHECK(!once.First(1, 2048));
    CHECK(once.First(1, 2049));
    CHECK(once.First(2, 2048)); // the next mission starts afresh
    CHECK(!once.First(2, 2048));

    MCCountPerMission<int64_t> counts;
    CHECK_EQ(counts.Next(5, 7), 1);
    CHECK_EQ(counts.Next(5, 7), 2);
    CHECK_EQ(counts.Next(6, 7), 1);

    uint32_t last = 0;
    CHECK(!CooperativeDiagnosticMissionChanged(last)); // no co-op mission in a unit test: instance 0, as before
    last = 3;
    CHECK(CooperativeDiagnosticMissionChanged(last));
    CHECK_EQ(last, 0u);
}

TEST_CASE("campaign mover update: an entry the host cannot fill is marked skipped, not the whole update stopped")
{
    // The marker cannot be a real status chunk: its body state (bits 0-2) and target
    // type (bits 5-7) would both be 7, and the largest of either is 5 (getting up) and 4.
    CHECK(MCIsSkippedCampaignMoverStatus(MCMPCampaignMoverSkippedStatus));
    CHECK((MCMPCampaignMoverSkippedStatus & 7u) > MCNetBodyState::GettingUp);
    CHECK(((MCMPCampaignMoverSkippedStatus >> 5) & 7u) > 4u);
    CHECK(!MCIsSkippedCampaignMoverStatus(0));
    CHECK(!MCIsSkippedCampaignMoverStatus(0x7fffffffU));
}

TEST_CASE("campaign co-op: the mission's enemy keeps the Clan airstrike, the players keep their artillery")
{
    // MIS0505's script calls strike 507 as the Clan (type 5). Co-op used to make it the players' ARTBig (20 a hit).
    static_assert(MCMultiPlayer::FirstScriptedCommanderId == 3);
    CHECK_EQ(ArtilleryTypeTable[1], 248); // ARTBig, the players' large artillery
    CHECK_EQ(ArtilleryTypeTable[5], 507); // BigStrike, the Clan's large airstrike

    // Co-op: the mission's commanders (3-5) keep the Clan kind, on the host and on a guest replaying it.
    for (const int32_t type : {4, 5, 6})
    {
        MCTest::Scope scope(std::format("type {}", type));
        CHECK(!MCArtilleryUsesInnerSphereStrike(true, true, 4, type));
        CHECK(!MCArtilleryUsesInnerSphereStrike(true, true, 3, type));
        CHECK(!MCArtilleryUsesInnerSphereStrike(true, true, 5, type));
        // A player's commander (0-2) and any other multiplayer game: the original conversion.
        CHECK(MCArtilleryUsesInnerSphereStrike(true, true, 0, type));
        CHECK(MCArtilleryUsesInnerSphereStrike(true, false, 4, type));
        // Single player never converts.
        CHECK(!MCArtilleryUsesInnerSphereStrike(false, false, 1, type));
    }

    // Inner Sphere types and the drone are never converted.
    CHECK(!MCArtilleryUsesInnerSphereStrike(true, false, 0, 1));
    CHECK(!MCArtilleryUsesInnerSphereStrike(true, false, 0, 7));
}

namespace
{
    /// <summary>Puts the host launch options of the command line back when a test ends.</summary>
    class RestoreHostLaunchOptions
    {
    public:
        RestoreHostLaunchOptions() = default;
        ~RestoreHostLaunchOptions()
        {
            CooperativeBaseDropZonesOn = _BaseDropZones;
            CooperativeEnemyPlayerStrikesOn = _EnemyPlayerStrikes;
        }
        RestoreHostLaunchOptions(const RestoreHostLaunchOptions&) = delete;
        RestoreHostLaunchOptions& operator=(const RestoreHostLaunchOptions&) = delete;

    private:
        bool _BaseDropZones = CooperativeBaseDropZonesOn;
        bool _EnemyPlayerStrikes = CooperativeEnemyPlayerStrikesOn;
    };
}

TEST_CASE("campaign co-op: the host's option makes the mission's Clan airstrikes the players' artillery")
{
    // -coop-enemy-player-strikes: the mission's commanders (3-5) get the players' kind.
    for (const int32_t type : {4, 5, 6})
    {
        MCTest::Scope scope(std::format("type {}", type));
        CHECK(MCArtilleryUsesInnerSphereStrike(true, true, 3, type, true));
        CHECK(MCArtilleryUsesInnerSphereStrike(true, true, 4, type, true));
        CHECK(MCArtilleryUsesInnerSphereStrike(true, true, 5, type, true));
        CHECK(MCArtilleryUsesInnerSphereStrike(true, true, 0, type, true));
        // Single player never converts, option or not.
        CHECK(!MCArtilleryUsesInnerSphereStrike(false, false, 4, type, true));
    }

    // The players' own kinds and the drone stay as they are.
    CHECK(!MCArtilleryUsesInnerSphereStrike(true, true, 4, 1, true));
    CHECK(!MCArtilleryUsesInnerSphereStrike(true, true, 4, 7, true));
}

TEST_CASE("campaign co-op: the host's launch options reach a guest in the difficulty message")
{
    RestoreHostLaunchOptions restore;
    // The options take a byte that was reserved: the message keeps its size.
    static_assert(sizeof(MCMPCampaignDifficultyMessage) == 0xc);
    CooperativeBaseDropZonesOn = false;
    CooperativeEnemyPlayerStrikesOn = false;
    CHECK_EQ(MCMultiPlayer::HostLaunchOptions(), uint8_t{0});
    CooperativeBaseDropZonesOn = true;
    CHECK_EQ(MCMultiPlayer::HostLaunchOptions(), MCMPCampaignHostOptionBaseDropZones);
    CooperativeEnemyPlayerStrikesOn = true;
    CHECK_EQ(MCMultiPlayer::HostLaunchOptions(),
             static_cast<uint8_t>(MCMPCampaignHostOptionBaseDropZones | MCMPCampaignHostOptionEnemyPlayerStrikes));

    // The host goes by its own command line, and ignores what a message says.
    MCTestContextScope scope;
    MCMultiPlayer& host = InstallGame(scope);
    host.CooperativeCampaign = true;
    host.IsHost = true;
    host.ApplyHostOptions(0);
    CHECK(host.BaseDropZones());
    CHECK(host.EnemyUsesPlayerStrikes());

    // A guest goes by the host's word only (here its own command line says yes to both).
    const auto guest = std::make_shared<MCMultiPlayer>();
    guest->CooperativeCampaign = true;
    guest->IsHost = false;
    CHECK(!guest->BaseDropZones());
    CHECK(!guest->EnemyUsesPlayerStrikes());
    guest->ApplyHostOptions(MCMPCampaignHostOptionBaseDropZones | 0x80);
    CHECK(guest->BaseDropZones());
    CHECK(!guest->EnemyUsesPlayerStrikes());
    CHECK_EQ(guest->HostOptions, MCMPCampaignHostOptionBaseDropZones);
    guest->ApplyHostOptions(MCMPCampaignHostOptionEnemyPlayerStrikes);
    CHECK(!guest->BaseDropZones());
    CHECK(guest->EnemyUsesPlayerStrikes());

    // Outside a co-op campaign neither applies.
    guest->CooperativeCampaign = false;
    CHECK(!guest->EnemyUsesPlayerStrikes());
    host.CooperativeCampaign = false;
    CHECK(!host.BaseDropZones());
}

TEST_CASE("campaign co-op: base game drop zones offer the mission's own slots to every player")
{
    // MIS0101: one zone of three slots; MIS0105: three zones of 4, 4 and 2.
    const std::array<int32_t, 1> mis0101{3};
    const MCCoopDeployment::DropSlotFlags one = MCCoopDeployment::BaseGameDropSlots(mis0101);
    const std::array<int32_t, 3> mis0105{4, 4, 2};
    const MCCoopDeployment::DropSlotFlags three = MCCoopDeployment::BaseGameDropSlots(mis0105);

    for (size_t slot = 0; slot < one.size(); ++slot)
    {
        MCTest::Scope scope(std::format("slot {}", slot));
        CHECK_EQ(one[slot], slot < 3);
        CHECK_EQ(three[slot], slot < 10);
    }

    // Counts out of range are clamped, and a fourth zone is not a lance.
    const std::array<int32_t, 4> odd{-1, 9, 0, 4};
    const MCCoopDeployment::DropSlotFlags clamped = MCCoopDeployment::BaseGameDropSlots(odd);
    for (size_t slot = 0; slot < clamped.size(); ++slot)
    {
        CHECK_EQ(clamped[slot], slot >= 4 && slot < 8);
    }

    // With the option any player may use any offered slot, and no other.
    for (int32_t player = 0; player < 3; ++player)
    {
        MCTest::Scope scope(std::format("player {}", player));
        CHECK(MCCoopDeployment::MayDeployInSlot(true, one, player, 3, 0, 0));
        CHECK(MCCoopDeployment::MayDeployInSlot(true, one, player, 3, 0, 2));
        CHECK(!MCCoopDeployment::MayDeployInSlot(true, one, player, 3, 0, 3));
        CHECK(!MCCoopDeployment::MayDeployInSlot(true, one, player, 3, 1, 0));
    }
    CHECK(MCCoopDeployment::MayDeployInSlot(true, three, 1, 2, 2, 1));
    CHECK(!MCCoopDeployment::MayDeployInSlot(true, three, 1, 2, 2, 2));
    CHECK(!MCCoopDeployment::MayDeployInSlot(true, one, 3, 3, 0, 0));
    CHECK(!MCCoopDeployment::MayDeployInSlot(true, one, 0, 3, 3, 0));
    CHECK(!MCCoopDeployment::MayDeployInSlot(true, one, 0, 3, 0, 4));
    // Without it each player keeps their own slots, whatever the mission offered.
    CHECK(!MCCoopDeployment::MayDeployInSlot(false, one, 1, 3, 0, 0));
    CHECK(MCCoopDeployment::MayDeployInSlot(false, one, 1, 3, 1, 0));

    // The mission's zones as they are: none generated for a lance it lacks, a blocked slot still moved.
    MCCoopDeployment::Zone a{100.0f, 200.0f, {}};
    a.Slots[1] = {10.0f, 20.0f, 45.0f};
    const std::array<MCCoopDeployment::Zone, 1> authoredOne{a};
    const MCCoopDeployment::ResolvedZones single = MCCoopDeployment::ResolveBaseLanceZones(authoredOne, "mis0101");
    CHECK_EQ(single.Zones[0].X, 100.0f);
    CHECK_EQ(single.Zones[0].Y, 200.0f);
    CHECK_EQ(single.Zones[0].Slots[1].Rotation, 45.0f);
    CHECK(single.Sources[0] == MCCoopDeployment::ZoneSource::Mission);
    CHECK(single.Sources[1] == MCCoopDeployment::ZoneSource::Fallback);
    CHECK(single.Sources[2] == MCCoopDeployment::ZoneSource::Fallback);
    CHECK_EQ(single.Zones[1].X, 100.0f);
    const MCCoopDeployment::ResolvedZones coop = MCCoopDeployment::ResolveLanceZones(authoredOne, "mis0101");
    CHECK(coop.Zones[1].X != 100.0f || coop.Zones[1].Y != 200.0f);
    const std::array<MCCoopDeployment::Zone, 3> authoredThree{a, a, a};
    const MCCoopDeployment::ResolvedZones mis0105Zones =
        MCCoopDeployment::ResolveBaseLanceZones(authoredThree, "mis0105");
    CHECK_EQ(mis0105Zones.Zones[2].Slots[1].X, 39.0f);
    CHECK_EQ(mis0105Zones.Zones[2].Slots[1].Y, -146.0f);
    CHECK_EQ(mis0105Zones.Zones[1].Slots[1].X, 10.0f);

    // Every player's screen offers the mission's slots.
    RestoreHostLaunchOptions restore;
    CooperativeBaseDropZonesOn = true;
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    game.CooperativeCampaign = true;
    game.IsHost = true;
    struct TestLogistics : MCLogistics
    {
        using MCLogistics::SetupSlotsForMultiplayer;
    };
    TestLogistics logistics;
    logistics.CooperativeBaseDropSlots = one;
    for (int32_t player = 0; player < 3; ++player)
    {
        logistics.SetupSlotsForMultiplayer(player, 3);
        CHECK(logistics.LocalDropSlot == one);
    }
}

TEST_CASE("campaign co-op: base game drop zones settle a race for one slot the same way on every machine")
{
    CHECK(MCCoopDeployment::BaseSlotClaimWins(0, 1));
    CHECK(MCCoopDeployment::BaseSlotClaimWins(1, 2));
    CHECK(!MCCoopDeployment::BaseSlotClaimWins(2, 1));
    CHECK(!MCCoopDeployment::BaseSlotClaimWins(1, 1));
    CHECK(!MCCoopDeployment::BaseSlotClaimWins(-1, 0));

    // Each machine starts with its own claim (or none) and takes the others' in any order: an empty slot takes a claim,
    // a held one only a winning claim. All three machines end with the lowest commander's unit.
    const std::array<std::array<int32_t, 3>, 4> claimSets{{{0, 1, 2}, {1, 2, -1}, {2, 0, -1}, {1, -1, -1}}};

    for (const std::array<int32_t, 3>& claims : claimSets)
    {
        std::vector<int32_t> claimants;
        for (const int32_t claim : claims)
        {
            if (claim >= 0)
            {
                claimants.push_back(claim);
            }
        }
        const int32_t winner = *std::ranges::min_element(claimants);

        for (int32_t machine = 0; machine < 3; ++machine)
        {
            std::vector<int32_t> order = claimants;
            std::ranges::sort(order);

            do
            {
                MCTest::Scope scope(std::format("machine {} winner {}", machine, winner));
                // The machine's own claim is there before any message.
                int32_t held = std::ranges::find(claimants, machine) != claimants.end() ? machine : -1;

                for (const int32_t incoming : order)
                {
                    if (incoming == machine)
                    {
                        continue;
                    }

                    if (held < 0 || MCCoopDeployment::BaseSlotClaimWins(incoming, held))
                    {
                        held = incoming;
                    }
                }

                CHECK_EQ(held, winner);
            } while (std::ranges::next_permutation(order).found);
        }
    }
}

TEST_CASE("campaign co-op artillery world-state replay does not spend guest charges")
{
    CHECK(ShouldConsumeArtilleryCharge(true, true, false));
    CHECK(ShouldConsumeArtilleryCharge(true, true, true));
    CHECK(!ShouldConsumeArtilleryCharge(true, false, true));

    // Local actions and ordinary PvP replication retain the original charge accounting.
    CHECK(ShouldConsumeArtilleryCharge(true, false, false));
    CHECK(ShouldConsumeArtilleryCharge(false, false, true));
}

TEST_CASE("campaign co-op purchase request carries no stale bytes from the shared message buffer")
{
    // A message started in the shared buffer holds the last message's bytes. Build one deliberately full of them.
    MCMPCampaignPurchaseMessage message{};
    std::memset(&message, 0xff, sizeof(message));

    FillCampaignPurchaseMessage(message, 7, static_cast<uint8_t>(MCCampaignPurchaseKind::Component), 2, "144");

    CHECK_EQ(message.RequestID, 7u);
    CHECK_EQ(message.Kind, static_cast<uint8_t>(MCCampaignPurchaseKind::Component));
    CHECK_EQ(message.Quantity, 2u);
    CHECK_EQ(std::string_view(message.ItemKey.data()), std::string_view("144"));
    // The host discards a request whose mech-ID fields are non-zero; the sequence and origin must be clear too.
    CHECK_EQ(message.FirstMechID, 0u);
    CHECK_EQ(message.MechIDCount, 0u);
    CHECK_EQ(message.Sequence, 0u);
    CHECK_EQ(message.OriginSlot, 0u);

    // A rejection carries only the request and kind.
    std::memset(&message, 0xff, sizeof(message));
    FillCampaignPurchaseMessage(message, 9, static_cast<uint8_t>(MCCampaignPurchaseKind::Pilot), 0, {});
    CHECK_EQ(message.RequestID, 9u);
    CHECK_EQ(message.FirstMechID, 0u);
    CHECK_EQ(message.ItemKey[0], '\0');
}

namespace
{
    using MCCoopDeployment::Zone;

    Zone MakeZone(float x, float y, std::array<std::array<float, 2>, 4> offsets)
    {
        Zone zone;
        zone.X = x;
        zone.Y = y;
        for (size_t slot = 0; slot < 4; ++slot)
        {
            zone.Slots[slot] = {offsets[slot][0], offsets[slot][1], 45.0f};
        }
        return zone;
    }

    // The formation MIS0101 authors (one zone), and MIS0104's two zones.
    Zone Mis0101Zone() { return MakeZone(-1900.0f, 1410.0f, {{{0, 0}, {-71, 71}, {-71, -71}, {-142, 0}}}); }
    Zone Mis0104Zone0() { return MakeZone(-3849.0f, -2602.0f, {{{0, 0}, {0, 100}, {-100, 0}, {-100, 100}}}); }
    Zone Mis0104Zone1() { return MakeZone(-4079.0f, -2900.0f, {{{0, 0}, {0, 200}, {-200, 0}, {-200, 200}}}); }

    void CheckLancesDistinctAndClear(const MCCoopDeployment::ResolvedZones& resolved)
    {
        for (size_t a = 0; a < 3; ++a)
        {
            for (size_t b = a + 1; b < 3; ++b)
            {
                CHECK(MCCoopDeployment::LancesClear(resolved.Zones[a], resolved.Zones[b],
                                                    MCCoopDeployment::MinLanceSeparation));
            }
        }
    }
}

TEST_CASE("campaign co-op reserve ownership message names the unit by ID, not by a force index")
{
    // No force index can reach the sentinel: a company holds at most 80 units and the force 16.
    CHECK_EQ(CampaignUnitOwnerReserveIndex, uint16_t{0xffff});
    CHECK(CampaignUnitOwnerReserveIndex > 80);

    MCMPCampaignUnitOwnerMessage message;
    message.UnitIndex = CampaignUnitOwnerReserveIndex;
    message.CooperativeMechID = 7;
    message.OwnerID = 42;

    std::array<uint8_t, sizeof(message)> bytes{};
    std::memcpy(bytes.data(), &message, sizeof(message));
    MCMPCampaignUnitOwnerMessage copy;
    std::memcpy(&copy, bytes.data(), sizeof(copy));
    CHECK_EQ(copy.UnitIndex, CampaignUnitOwnerReserveIndex);
    CHECK_EQ(copy.CooperativeMechID, 7u);
    CHECK_EQ(copy.OwnerID, 42u);
}

TEST_CASE("campaign co-op exit zones: MIS0402 has six, other missions none, and a unit counts inside a zone's radius")
{
    CHECK_EQ(MCCoopWithdrawal::ZonesFor("MIS0402").size(), 6u);
    CHECK_EQ(MCCoopWithdrawal::ZonesFor("mis0402").size(), 6u);
    CHECK(MCCoopWithdrawal::ZonesFor("MIS0401").empty());
    CHECK_EQ(MCCoopWithdrawal::ZonesFor("MIS0203").size(), 2u);
    CHECK_EQ(MCCoopWithdrawal::ZonesFor("MIS0405").size(), 2u);
    CHECK(MCCoopWithdrawal::InsideAnyZone(MCCoopWithdrawal::ZonesFor("MIS0203"), 10364.0f, 570.0f));
    CHECK(MCCoopWithdrawal::InsideAnyZone(MCCoopWithdrawal::ZonesFor("MIS0405"), -10165.0f, 1237.0f));
    CHECK(!MCCoopWithdrawal::InsideAnyZone(MCCoopWithdrawal::ZonesFor("MIS0405"), -3551.0f, -3954.0f));
    CHECK(MCCoopWithdrawal::ZonesFor("").empty());
    // The expansion's two withdrawing groups: the MCX0202 convoys and the MCX0204 limousine; its other missions none.
    CHECK_EQ(MCCoopWithdrawal::ZonesFor("MCX0202").size(), 1u);
    CHECK_EQ(MCCoopWithdrawal::ZonesFor("mcx0204").size(), 2u);
    CHECK(MCCoopWithdrawal::InsideAnyZone(MCCoopWithdrawal::ZonesFor("MCX0202"), -6594.0f, -941.0f));
    CHECK(MCCoopWithdrawal::InsideAnyZone(MCCoopWithdrawal::ZonesFor("MCX0204"), 1588.0f, 5960.0f));
    CHECK(MCCoopWithdrawal::InsideAnyZone(MCCoopWithdrawal::ZonesFor("MCX0204"), -3684.0f, 3860.0f));
    CHECK(!MCCoopWithdrawal::InsideAnyZone(MCCoopWithdrawal::ZonesFor("MCX0204"), -1212.0f, 1211.0f));
    CHECK(MCCoopWithdrawal::ZonesFor("MCX0201").empty());
    CHECK(MCCoopWithdrawal::ZonesFor("MCX0303").empty());

    const auto zones = MCCoopWithdrawal::ZonesFor("MIS0402");
    CHECK(MCCoopWithdrawal::InsideAnyZone(zones, -3551.0f, -3954.0f));
    CHECK(MCCoopWithdrawal::InsideAnyZone(zones, 4127.0f + 399.0f, -3119.0f));
    CHECK(!MCCoopWithdrawal::InsideAnyZone(zones, 4127.0f + 401.0f, -3119.0f));
    // The deployment area near the base is far from every exit.
    CHECK(!MCCoopWithdrawal::InsideAnyZone(zones, -2818.0f, 3259.0f));
    CHECK(!MCCoopWithdrawal::InsideAnyZone({}, 0.0f, 0.0f));
}

TEST_CASE("co-op map ping: a point and its mission travel intact, and each ping shows ten seconds")
{
    MCMPCampaignMapPingMessage sent{};
    sent.Header = GuaranteedHeader(MCMPMessageType::CampaignMapPing);
    sent.MissionInstance = 5;
    sent.X = -3551.5f;
    sent.Y = 1237.25f;
    std::array<uint8_t, sizeof(MCMPCampaignMapPingMessage)> wire{};
    std::memcpy(wire.data(), &sent, sizeof(sent));
    MCMPCampaignMapPingMessage received{};
    std::memcpy(&received, wire.data(), sizeof(received));
    CHECK_EQ(received.MissionInstance, 5u);
    CHECK_EQ(received.X, -3551.5f);
    CHECK_EQ(received.Y, 1237.25f);

    MCMapPings pings;
    pings.Add(100.0f, 200.0f, 1000);
    pings.Add(300.0f, 400.0f, 6000);
    CHECK_EQ(pings.Live(1000).size(), 2u);
    // Ten seconds after the first: it is gone, the second stays until its own ten seconds.
    CHECK_EQ(pings.Live(1000 + MCMapPings::LifetimeMs - 1).size(), 2u);
    CHECK_EQ(pings.Live(1000 + MCMapPings::LifetimeMs).size(), 1u);
    CHECK_EQ(pings.Live(1000 + MCMapPings::LifetimeMs).front().X, 300.0f);
    CHECK(pings.Live(6000 + MCMapPings::LifetimeMs).empty());

    // Across the millisecond counter's wrap.
    pings.Add(1.0f, 2.0f, 0xffffff00u);
    CHECK_EQ(pings.Live(0x100u).size(), 1u);
    CHECK(pings.Live(0xffffff00u + MCMapPings::LifetimeMs).empty());

    // At most MaxPings: the oldest gives way.
    for (size_t n = 0; n < MCMapPings::MaxPings + 3; n++)
    {
        pings.Add(static_cast<float>(n), 0.0f, 50000);
    }
    const std::span<const MCMapPings::Ping> live = pings.Live(50000);
    CHECK_EQ(live.size(), MCMapPings::MaxPings);
    CHECK_EQ(live.front().X, 3.0f);
}

TEST_CASE("campaign co-op withdrawal: a unit leaves at its exit zone or extraction point, whoever's camera is on it")
{
    // A mission with exit zones: only the zones count, never the unit's own withdraw goal.
    const auto zones = MCCoopWithdrawal::ZonesFor("MIS0402");
    CHECK(MCCoopWithdrawal::LeavesNow(zones, true, 0.0f, 0.0f, -3551.0f, -3954.0f));
    CHECK(!MCCoopWithdrawal::LeavesNow(zones, true, 0.0f, 0.0f, 0.0f, 0.0f));

    // Any other mission: within ExitRadius of the point OrderWithdraw set, and not before.
    CHECK(MCCoopWithdrawal::LeavesNow({}, true, 1000.0f, 2000.0f, 1000.0f, 2000.0f));
    CHECK(MCCoopWithdrawal::LeavesNow({}, true, 1000.0f, 2000.0f, 1000.0f + 399.0f, 2000.0f));
    CHECK(!MCCoopWithdrawal::LeavesNow({}, true, 1000.0f, 2000.0f, 1000.0f + 401.0f, 2000.0f));
    // No goal set yet (the order has not run): the unit stays.
    CHECK(!MCCoopWithdrawal::LeavesNow({}, false, 0.0f, 0.0f, 0.0f, 0.0f));

    // In co-op a withdrawing unit counts as withdrawn (not killed, not still fighting) only once it has left.
    CHECK(!MCCoopWithdrawal::CountsAsWithdrawn(true, true, false));
    CHECK(MCCoopWithdrawal::CountsAsWithdrawn(true, true, true));
    CHECK(!MCCoopWithdrawal::CountsAsWithdrawn(true, false, true));
    // Single player keeps the original rule: withdrawing is enough.
    CHECK(MCCoopWithdrawal::CountsAsWithdrawn(false, true, false));
    CHECK(!MCCoopWithdrawal::CountsAsWithdrawn(false, false, false));
}

TEST_CASE("campaign co-op deployment gives three players a lance each and two players six slots each")
{
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    game.CooperativeCampaign = true;
    struct TestLogistics : MCLogistics
    {
        using MCLogistics::SetupSlotsForMultiplayer;
    };
    TestLogistics logistics;
    // Three players: one four-slot lance each.
    for (int32_t player = 0; player < 3; ++player)
    {
        logistics.SetupSlotsForMultiplayer(player, 3);
        for (size_t slot = 0; slot < logistics.LocalDropSlot.size(); ++slot)
        {
            CHECK_EQ(logistics.LocalDropSlot[slot], slot / 4 == static_cast<size_t>(player));
            CHECK_EQ(
                MCCoopDeployment::OwnsSlot(player, 3, static_cast<int32_t>(slot / 4), static_cast<int32_t>(slot % 4)),
                slot / 4 == static_cast<size_t>(player));
        }
    }
    // Two players share the second lance: the host has the first lance and the second's first two slots, the guest the
    // second's last two and the third lance.
    for (int32_t player = 0; player < 2; ++player)
    {
        logistics.SetupSlotsForMultiplayer(player, 2);
        for (size_t slot = 0; slot < logistics.LocalDropSlot.size(); ++slot)
        {
            CHECK_EQ(logistics.LocalDropSlot[slot], slot / 6 == static_cast<size_t>(player));
            CHECK_EQ(
                MCCoopDeployment::OwnsSlot(player, 2, static_cast<int32_t>(slot / 4), static_cast<int32_t>(slot % 4)),
                slot / 6 == static_cast<size_t>(player));
        }
    }
    CHECK(MCCoopDeployment::OwnsSlot(0, 2, 1, 1));
    CHECK(!MCCoopDeployment::OwnsSlot(0, 2, 1, 2));
    CHECK(MCCoopDeployment::OwnsSlot(1, 2, 1, 2));
    CHECK(!MCCoopDeployment::OwnsSlot(1, 2, 0, 3));
    CHECK(!MCCoopDeployment::OwnsSlot(0, 2, 2, 0));
    CHECK(!MCCoopDeployment::OwnsSlot(2, 2, 2, 0));
    CHECK(!MCCoopDeployment::OwnsSlot(-1, 2, 0, 0));
    CHECK(!MCCoopDeployment::OwnsSlot(0, 0, 0, 0));
    CHECK(!MCCoopDeployment::OwnsSlot(3, 4, 3, 0));
    CHECK(!MCCoopDeployment::OwnsSlot(0, 2, 3, 0));
    CHECK(!MCCoopDeployment::OwnsSlot(0, 2, 0, 4));
    // The briefing map's zone markers: the shared second lance shows both players.
    CHECK_EQ(MCCoopDeployment::ZoneOwners(2, 0), (std::array<int32_t, 2>{0, -1}));
    CHECK_EQ(MCCoopDeployment::ZoneOwners(2, 1), (std::array<int32_t, 2>{0, 1}));
    CHECK_EQ(MCCoopDeployment::ZoneOwners(2, 2), (std::array<int32_t, 2>{1, -1}));
    for (int32_t lance = 0; lance < 3; ++lance)
    {
        CHECK_EQ(MCCoopDeployment::ZoneOwners(3, lance), (std::array<int32_t, 2>{lance, -1}));
    }
    const std::array<uint32_t, 3> reordered{22, 11, 33};
    CHECK_EQ(MCCoopDeployment::LanceForPlayer(reordered, 11, 11), 0);
    CHECK_EQ(MCCoopDeployment::LanceForPlayer(reordered, 11, 22), 1);
    CHECK_EQ(MCCoopDeployment::LanceForPlayer(reordered, 11, 33), 2);
    CHECK_EQ(MCCoopDeployment::LanceForPlayer(reordered, 11, 44), -1);
    CHECK_EQ(MCCoopDeployment::LanceForPlayer(reordered, 44, 11), -1);
    game.CooperativeCampaign = false;
    logistics.SetupSlotsForMultiplayer(1, 2);
    for (size_t slot = 0; slot < logistics.LocalDropSlot.size(); ++slot)
    {
        CHECK_EQ(logistics.LocalDropSlot[slot], slot >= 6);
    }
}

TEST_CASE("campaign co-op profile sync: a guest skips units the host already confirmed and stamps the rest in order")
{
    MCCoopProfileSync::ConfirmedProfiles confirmed;
    const std::vector<uint8_t> first{1, 2, 3};
    const std::vector<uint8_t> changed{1, 2, 4};
    const std::vector<uint8_t> longer{1, 2, 3, 4};
    CHECK(!confirmed.Matches(7, first));
    confirmed.Record(7, first);
    CHECK(confirmed.Matches(7, first));
    CHECK(!confirmed.Matches(7, changed));
    CHECK(!confirmed.Matches(7, longer));
    CHECK(!confirmed.Matches(8, first));
    confirmed.Record(7, changed);
    CHECK(confirmed.Matches(7, changed));
    CHECK(!confirmed.Matches(7, first));
    confirmed.Clear();
    CHECK(!confirmed.Matches(7, changed));

    CHECK_EQ(MCCoopProfileSync::RequestRevision(12, 0), 12u);
    CHECK_EQ(MCCoopProfileSync::RequestRevision(12, 5), 17u);
    CHECK_EQ(MCCoopProfileSync::RequestRevision(0xffffffffu, 1), 1u);
    CHECK_EQ(MCCoopProfileSync::RequestRevision(0xfffffffeu, 2), 1u);

    // A host that accepts one profile after another (raising its revision by one each, skipping 0 on wrap) finds every
    // request of a batch stamped with the revision it holds when that request arrives.
    for (const uint32_t start : {12u, 0xfffffffdu})
    {
        uint32_t host = start;
        for (uint32_t queued = 0; queued < 6; ++queued)
        {
            CHECK_EQ(MCCoopProfileSync::RequestRevision(start, queued), host);
            ++host;
            if (host == 0)
            {
                ++host;
            }
        }
    }
}

TEST_CASE("campaign co-op briefing map: numbered zone boxes never overlap and stay on the map")
{
    using MCCoopMapBadges::BoxSize;
    using MCCoopMapBadges::Overlaps;
    using MCCoopMapBadges::Place;
    using MCCoopMapBadges::Request;
    using MCCoopMapBadges::Spot;
    constexpr int32_t minLeft = 0x15a;
    constexpr int32_t minTop = 0x1b;
    constexpr int32_t maxRight = 0x272;
    constexpr int32_t maxBottom = 0x133;

    const auto check = [&](const std::vector<Request>& requests)
    {
        const std::vector<Spot> spots = Place(requests, BoxSize, minLeft, minTop, maxRight, maxBottom);
        REQUIRE_EQ(spots.size(), requests.size());
        for (size_t i = 0; i < spots.size(); ++i)
        {
            CHECK(spots[i].Left >= minLeft);
            CHECK(spots[i].Top >= minTop);
            CHECK(spots[i].Left + requests[i].Width <= maxRight);
            CHECK(spots[i].Top + BoxSize <= maxBottom);
            for (size_t j = i + 1; j < spots.size(); ++j)
            {
                CHECK(!Overlaps(spots[i], requests[i].Width, spots[j], requests[j].Width, BoxSize, 0));
            }
        }
        return spots;
    };

    // A box with room goes centred on its point.
    const Spot centred{450 - BoxSize / 2, 150 - BoxSize / 2};
    const std::vector<Spot> alone = check({{450, 150, BoxSize}});
    CHECK(alone[0] == centred);

    // All three zones on one point: the first stays on it, the others are laid out clear of it and of each other.
    const std::vector<Spot> stacked = check({{450, 150, BoxSize}, {450, 150, BoxSize}, {450, 150, BoxSize}});
    CHECK(stacked[0] == centred);

    // Close but not stacked, as in a two-zone mission with the third zone beside the host.
    check({{450, 150, BoxSize}, {458, 154, BoxSize}, {440, 160, BoxSize}});

    // Against the right edge and the corners, where the boxes are pushed in and then apart.
    check({{maxRight, 150, BoxSize}, {maxRight - 2, 156, BoxSize}, {maxRight, 140, BoxSize}});
    check({{minLeft, minTop, BoxSize}, {minLeft + 1, minTop + 1, BoxSize}, {minLeft, minTop + 3, BoxSize}});
    check({{maxRight, maxBottom, BoxSize}, {maxRight, maxBottom, BoxSize}, {maxRight - 1, maxBottom, BoxSize}});

    // A shared zone's box is twice as wide, and the layout is the same every time.
    const std::vector<Request> shared = {{450, 150, BoxSize}, {455, 152, BoxSize * 2}, {460, 150, BoxSize}};
    const std::vector<Spot> first = check(shared);
    CHECK(first == check(shared));
}

TEST_CASE("campaign co-op deployment: a one-zone mission keeps the host's zone and places two lances beside it")
{
    const std::array<Zone, 1> authored = {Mis0101Zone()};
    const MCCoopDeployment::ResolvedZones resolved = MCCoopDeployment::ResolveLanceZones(authored);

    CHECK_EQ(resolved.Zones[0].X, -1900.0f);
    CHECK_EQ(resolved.Zones[0].Y, 1410.0f);
    CHECK(resolved.Sources[0] == MCCoopDeployment::ZoneSource::Mission);
    CHECK(resolved.Sources[1] == MCCoopDeployment::ZoneSource::Fallback);
    CHECK(resolved.Sources[2] == MCCoopDeployment::ZoneSource::Fallback);
    CheckLancesDistinctAndClear(resolved);

    for (size_t lance = 1; lance < 3; ++lance)
    {
        // Beside the host: well clear of its formation, and within a short walk of it.
        const float distance = std::hypot(resolved.Zones[lance].X - resolved.Zones[0].X,
                                          resolved.Zones[lance].Y - resolved.Zones[0].Y);
        CHECK(distance > 250.0f);
        CHECK(distance < 700.0f);
        // The fallback keeps the host's formation (slot offsets and facing).
        CHECK_EQ(resolved.Zones[lance].Slots[1].X, -71.0f);
        CHECK_EQ(resolved.Zones[lance].Slots[1].Rotation, 45.0f);
    }

    // Two fallbacks flank the host on opposite sides.
    CHECK((resolved.Zones[1].Y - resolved.Zones[0].Y) * (resolved.Zones[2].Y - resolved.Zones[0].Y) < 0.0f);
}

TEST_CASE("campaign co-op deployment: a two-zone mission keeps both authored zones and supplies only the third")
{
    const std::array<Zone, 2> authored = {Mis0104Zone0(), Mis0104Zone1()};
    const MCCoopDeployment::ResolvedZones resolved = MCCoopDeployment::ResolveLanceZones(authored);

    CHECK_EQ(resolved.Zones[0].X, -3849.0f);
    CHECK_EQ(resolved.Zones[0].Y, -2602.0f);
    CHECK_EQ(resolved.Zones[1].X, -4079.0f);
    CHECK_EQ(resolved.Zones[1].Y, -2900.0f);
    CHECK_EQ(resolved.Zones[1].Slots[1].Y, 200.0f);
    CHECK(resolved.Sources[0] == MCCoopDeployment::ZoneSource::Mission);
    CHECK(resolved.Sources[1] == MCCoopDeployment::ZoneSource::Mission);
    CHECK(resolved.Sources[2] == MCCoopDeployment::ZoneSource::Fallback);
    CheckLancesDistinctAndClear(resolved);
    // The third is on the side of the host away from the second.
    const float awayX = (resolved.Zones[2].X - resolved.Zones[0].X) * (resolved.Zones[1].X - resolved.Zones[0].X);
    const float awayY = (resolved.Zones[2].Y - resolved.Zones[0].Y) * (resolved.Zones[1].Y - resolved.Zones[0].Y);
    CHECK(awayX + awayY < 0.0f);
}

TEST_CASE("campaign co-op deployment: a three-zone mission is used as authored")
{
    const std::array<Zone, 3> authored = {Mis0104Zone0(), Mis0104Zone1(), Mis0101Zone()};
    const MCCoopDeployment::ResolvedZones resolved = MCCoopDeployment::ResolveLanceZones(authored);

    for (size_t lance = 0; lance < 3; ++lance)
    {
        CHECK_EQ(resolved.Zones[lance].X, authored[lance].X);
        CHECK_EQ(resolved.Zones[lance].Y, authored[lance].Y);
        CHECK(resolved.Sources[lance] == MCCoopDeployment::ZoneSource::Mission);
    }
}

TEST_CASE("campaign co-op deployment: resolution is deterministic and a mission with no zone still yields three")
{
    const std::array<Zone, 1> authored = {Mis0101Zone()};
    const MCCoopDeployment::ResolvedZones first = MCCoopDeployment::ResolveLanceZones(authored);
    const MCCoopDeployment::ResolvedZones second = MCCoopDeployment::ResolveLanceZones(authored);
    for (size_t lance = 0; lance < 3; ++lance)
    {
        CHECK_EQ(first.Zones[lance].X, second.Zones[lance].X);
        CHECK_EQ(first.Zones[lance].Y, second.Zones[lance].Y);
    }

    const MCCoopDeployment::ResolvedZones none = MCCoopDeployment::ResolveLanceZones({});
    CheckLancesDistinctAndClear(none);
}

TEST_CASE("campaign co-op deployment: MCX0101's second lance has a hand-chosen place and nothing else moves")
{
    // MCX0101 authors the zone at (6150, -124); the generated second lance fell in forest on the retail map.
    MCCoopDeployment::Zone host;
    host.X = 6150.0f;
    host.Y = -124.0f;
    host.Slots = {{{0.0f, 0.0f, -135.0f}, {71.0f, -71.0f, -135.0f}, {71.0f, 71.0f, -135.0f}, {142.0f, 0.0f, -135.0f}}};
    const std::array<MCCoopDeployment::Zone, 1> authored = {host};

    const MCCoopDeployment::ResolvedZones plain = MCCoopDeployment::ResolveLanceZones(authored);
    const MCCoopDeployment::ResolvedZones mcx = MCCoopDeployment::ResolveLanceZones(authored, "MCX0101");
    const MCCoopDeployment::ResolvedZones lower = MCCoopDeployment::ResolveLanceZones(authored, "mcx0101");

    CHECK_EQ(plain.Zones[1].X, 6150.0f);
    CHECK_EQ(plain.Zones[1].Y, 168.0f);
    CHECK_EQ(mcx.Zones[1].X, 5700.0f);
    CHECK_EQ(mcx.Zones[1].Y, -124.0f);
    CHECK_EQ(lower.Zones[1].X, 5700.0f);
    CHECK(mcx.Sources[1] == MCCoopDeployment::ZoneSource::Fallback);

    // The host and the third lance are where they were, and the three lances stay apart.
    CHECK_EQ(mcx.Zones[0].X, plain.Zones[0].X);
    CHECK_EQ(mcx.Zones[2].X, plain.Zones[2].X);
    CHECK_EQ(mcx.Zones[2].Y, plain.Zones[2].Y);
    CheckLancesDistinctAndClear(mcx);

    // Other missions, and other lances of this one, are untouched.
    const MCCoopDeployment::ResolvedZones other = MCCoopDeployment::ResolveLanceZones(authored, "MIS0101");
    CHECK_EQ(other.Zones[1].X, plain.Zones[1].X);
    CHECK_EQ(other.Zones[1].Y, plain.Zones[1].Y);
    CHECK(MCCoopDeployment::FallbackAnchorFor("MCX0102", 1) == nullptr);
    CHECK(MCCoopDeployment::FallbackAnchorFor("MCX0101", 2) == nullptr);
}

TEST_CASE("campaign co-op deployment: hand-chosen anchors and slot overrides name real lances and slots")
{
    // A fallback anchor is for the second or third lance only; a lance the mission authors needs none.
    for (const MCCoopDeployment::FallbackAnchor& anchor : MCCoopDeployment::FallbackAnchors)
    {
        CHECK(anchor.Lance == 1 || anchor.Lance == 2);
        CHECK(!anchor.Mission.empty());
    }
    for (const MCCoopDeployment::SlotOverride& override : MCCoopDeployment::SlotOverrides)
    {
        CHECK(override.Lance < 3);
        CHECK(override.Slot < 4);
    }

    // MIS0102's authored zone has its fourth slot moved, and only that one; the fallback lances copy the authored
    // formation as it was.
    MCCoopDeployment::Zone host;
    host.X = -3255.0f;
    host.Y = 3135.0f;
    host.Slots = {{{0.0f, 0.0f, 0.0f}, {-71.0f, -71.0f, 0.0f}, {-142.0f, -142.0f, 0.0f}, {-213.0f, -213.0f, 0.0f}}};
    const std::array<MCCoopDeployment::Zone, 1> authored = {host};
    const MCCoopDeployment::ResolvedZones plain = MCCoopDeployment::ResolveLanceZones(authored);
    const MCCoopDeployment::ResolvedZones fixed = MCCoopDeployment::ResolveLanceZones(authored, "MIS0102");
    CHECK_EQ(fixed.Zones[0].Slots[3].X, -213.0f);
    CHECK_EQ(fixed.Zones[0].Slots[3].Y, -153.0f);
    CHECK_EQ(plain.Zones[0].Slots[3].Y, -213.0f);
    CHECK_EQ(fixed.Zones[0].Slots[2].Y, plain.Zones[0].Slots[2].Y);
    CHECK_EQ(fixed.Zones[1].Slots[3].Y, plain.Zones[1].Slots[3].Y);
    CHECK_EQ(fixed.Zones[1].X, -3255.0f);
    CHECK_EQ(fixed.Zones[1].Y, 3385.0f);
}

TEST_CASE("campaign co-op shop: only the host sells, and a sale message round-trips")
{
    CHECK(CampaignSaleAllowed(true));
    CHECK(!CampaignSaleAllowed(false));

    MCMPCampaignSaleMessage sent{};
    sent.Kind = static_cast<uint8_t>(MCCampaignPurchaseKind::Component);
    sent.MasterID = 144;
    sent.Quantity = 3;
    sent.UnitID = 77;
    sent.WalletAfter = 123456;
    std::memcpy(sent.Callsign.data(), "LYNX", 4);

    std::array<uint8_t, sizeof(sent)> bytes{};
    std::memcpy(bytes.data(), &sent, sizeof(sent));
    MCMPCampaignSaleMessage received{};
    std::memcpy(&received, bytes.data(), sizeof(received));

    CHECK_EQ(received.Kind, sent.Kind);
    CHECK_EQ(received.MasterID, 144u);
    CHECK_EQ(received.Quantity, 3u);
    CHECK_EQ(received.UnitID, 77u);
    CHECK_EQ(received.WalletAfter, 123456);
    CHECK_EQ(std::string_view(received.Callsign.data()), std::string_view("LYNX"));
}

TEST_CASE("campaign co-op shop: only the host buys; guests see the markets and buy nothing")
{
    // The host buys everything.
    CHECK(CampaignPurchaseAllowed(MCCampaignPurchaseKind::Mech, true));
    CHECK(CampaignPurchaseAllowed(MCCampaignPurchaseKind::Vehicle, true));
    CHECK(CampaignPurchaseAllowed(MCCampaignPurchaseKind::Pilot, true));
    CHECK(CampaignPurchaseAllowed(MCCampaignPurchaseKind::Component, true));
    // Guests buy nothing.
    CHECK(!CampaignPurchaseAllowed(MCCampaignPurchaseKind::Mech, false));
    CHECK(!CampaignPurchaseAllowed(MCCampaignPurchaseKind::Vehicle, false));
    CHECK(!CampaignPurchaseAllowed(MCCampaignPurchaseKind::Pilot, false));
    CHECK(!CampaignPurchaseAllowed(MCCampaignPurchaseKind::Component, false));

    // A guest's buy dialog (mech 0, pilot 2, component 4, vehicle 6) does not open; its sale dialogs (odd) are as
    // before (a guest's sale is a cancel), and the host's and single player's open.
    for (const int32_t buy : {0, 2, 4, 6})
    {
        MCTest::Scope scope(std::format("buy {}", buy));
        CHECK(CooperativeGuestBuyRefused(true, false, buy));
        CHECK(!CooperativeGuestBuyRefused(true, true, buy));
        CHECK(!CooperativeGuestBuyRefused(false, false, buy));
    }
    for (const int32_t sale : {1, 3, 5, 7})
    {
        CHECK(!CooperativeGuestBuyRefused(true, false, sale));
    }
}

TEST_CASE("campaign co-op Mech Bay edits belong to the assigned player, host included")
{
    constexpr uint32_t host = 100;
    constexpr uint32_t bob = 101;
    // A player edits their own unit.
    CHECK(MCMultiPlayer::CanEditCampaignUnit(host, host, true));
    CHECK(MCMultiPlayer::CanEditCampaignUnit(bob, bob, false));
    // The host does not edit a guest's unit, and guests do not edit the host's or each other's.
    CHECK(!MCMultiPlayer::CanEditCampaignUnit(host, bob, true));
    CHECK(!MCMultiPlayer::CanEditCampaignUnit(bob, host, false));
    CHECK(!MCMultiPlayer::CanEditCampaignUnit(bob, 102, false));
    // An unassigned unit is the host's to edit only.
    CHECK(MCMultiPlayer::CanEditCampaignUnit(host, 0, true));
    CHECK(!MCMultiPlayer::CanEditCampaignUnit(bob, 0, false));
}

TEST_CASE("campaign co-op guests mirror the host's confirmed support spends")
{
    // Only a guest replaying a host-confirmed campaign event lowers its copy of the shared pool.
    CHECK(ShouldMirrorArtilleryCharge(true, false, true));
    CHECK(!ShouldMirrorArtilleryCharge(true, true, true));
    CHECK(!ShouldMirrorArtilleryCharge(true, false, false));
    CHECK(!ShouldMirrorArtilleryCharge(false, false, true));

    // A mirrored spend never also counts as a local one.
    CHECK(!ShouldConsumeArtilleryCharge(true, false, true));
}

TEST_CASE("campaign co-op scripted strike commanders sit above the three player commanders and have charges")
{
    // Script callstrike maps authored Inner Sphere / Clan to commanders 3 / 4 (see CooperativeScriptStrikeCommander).
    static_assert(MCMultiPlayer::FirstScriptedCommanderId == 3);
    CHECK(MCMultiPlayer::FirstScriptedCommanderId > 2);
    CHECK(MCMultiPlayer::FirstScriptedCommanderId + 1 < MCForces::MaxCommanders);
    CHECK(MCMultiPlayer::ScriptedCommanderSupportCharges > 0);
}

TEST_CASE("campaign mover update: facing travels as one byte and a guest's copy turns the short way to the host's")
{
    // Version 20: two more bytes an entry, and a full 0x1ff packet still holds a useful number of units.
    CHECK_EQ(MCMPCampaignMoverUpdateEntrySize, size_t{11});
    CHECK((0x1ff - (sizeof(MCFIGuaranteedMessageHeader) + 4)) / MCMPCampaignMoverUpdateEntrySize >= 40u);

    // The byte round trip is within one 1.4-degree step, and wraps.
    for (const float angle : {0.0f, 45.0f, -45.0f, 90.0f, -135.0f, 179.0f, -179.0f, 359.0f, -720.0f + 30.0f})
    {
        MCTest::Scope scope(std::format("angle {}", angle));
        const float back = MCDecodeNetAngle(MCEncodeNetAngle(angle));
        CHECK(std::fabs(MCWrapDegrees(back - angle)) <= 360.0f / 256.0f);
    }
    CHECK_EQ(MCEncodeNetAngle(0.0f), 0);
    CHECK_EQ(MCEncodeNetAngle(-180.0f), 128);
    CHECK_EQ(MCDecodeNetAngle(64), 90.0f);
    CHECK_EQ(MCDecodeNetAngle(192), -90.0f);

    // The turn goes the short way round, in the control's sense for either handedness of the frame.
    CHECK_EQ(MCHostFacingTurn(30.0f, 0.0f, 1.0f, 3.0f), 30.0f);
    CHECK_EQ(MCHostFacingTurn(30.0f, 0.0f, -1.0f, 3.0f), -30.0f);
    CHECK_EQ(MCHostFacingTurn(-170.0f, 170.0f, 1.0f, 3.0f), 20.0f);
    CHECK_EQ(MCHostFacingTurn(170.0f, -170.0f, 1.0f, 3.0f), -20.0f);
    // Within the dead band it stays put.
    CHECK_EQ(MCHostFacingTurn(2.0f, 0.0f, 1.0f, 3.0f), 0.0f);

    // The control is the turn over the frame's limit, in 1/64 steps, never past full.
    CHECK_EQ(MCTurnControl(1.0f, 2.0f), 32);
    CHECK_EQ(MCTurnControl(-10.0f, 2.0f), -64);
    CHECK_EQ(MCTurnControl(5.0f, 0.0f), 0);
}

TEST_CASE("campaign mission results take home the three players' units, never the mission's allied AI")
{
    // MIS0501's authored allies run as commander 5 on the players' team; the results writer saved them into the
    // company (an "Allied Veteran" Catapult-W appeared in the roster).
    CHECK(MCMultiPlayer::IsCampaignPlayerCommander(0));
    CHECK(MCMultiPlayer::IsCampaignPlayerCommander(1));
    CHECK(MCMultiPlayer::IsCampaignPlayerCommander(2));
    CHECK(!MCMultiPlayer::IsCampaignPlayerCommander(-1));
    CHECK(!MCMultiPlayer::IsCampaignPlayerCommander(3));
    CHECK(!MCMultiPlayer::IsCampaignPlayerCommander(4));
    CHECK(!MCMultiPlayer::IsCampaignPlayerCommander(5));
}

TEST_CASE("campaign tactical support host number is the session host, not the local check-in")
{
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);

    game.CooperativeCampaign = true;
    game.IsServer = true;
    game.CheckInId = 0;
    CHECK_EQ(game.HostPlayerNumber(), 0);

    // A guest with no session yet cannot name the host; it must not fall back to its own number.
    game.IsServer = false;
    game.CheckInId = 2;
    CHECK_EQ(game.HostPlayerNumber(), -1);
    CHECK_EQ(game.TacticalSupportCommanderId, -1);
}

TEST_CASE("network: campaign co-op rejects a guest artillery request before applying it")
{
    ClientGame client;
    client.Game->IsServer = true;
    client.Game->CooperativeCampaign = true;
    client.Game->InMission = true;
    client.Scope.Context().SetForces(std::make_unique<MCForces>(false));
    Forces().MakeCommanders(MCForces::MaxCommanders);
    CommanderById(0)->NumLargeStrikes = 2;

    std::vector<uint8_t> request(sizeof(MCMPPlayerArtilleryMessage));
    request[0] = static_cast<uint8_t>(MCMPMessageType::PlayerArtillery);
    HandleAppPlayerArtillery(5, request);
    CHECK_EQ(CommanderById(0)->NumLargeStrikes, 2);
}

TEST_CASE("campaign deployment ready uses the host-anchored match roster instead of local PvP groups")
{
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    MCMultiPlayer& game = InstallGame(scope);
    REQUIRE_EQ(game.Start(), 0);
    game.SessionManager->ConnectTcp("127.0.0.1:28893");
    MCFidpSession session(MultiPlayerAppGuid);
    session.SetName("campaign ready participant test");
    REQUIRE_EQ(game.SessionManager->HostSession(session, "Alice"), 0);

    const std::shared_ptr<MCFidpPlayer> host = game.SessionManager->MyPlayer();
    REQUIRE(host != nullptr);
    host->HasPlayerNumber = true;
    host->PlayerNumber = 0;
    constexpr uint32_t BobId = 78;
    constexpr uint32_t CarolId = 79;
    auto bob = std::make_shared<MCFidpPlayer>(BobId, DPNAME{std::string("Bob"), std::nullopt}, 0);
    bob->HasPlayerNumber = true;
    bob->PlayerNumber = 1;
    auto carol = std::make_shared<MCFidpPlayer>(CarolId, DPNAME{std::string("Carol"), std::nullopt}, 0);
    carol->HasPlayerNumber = true;
    carol->PlayerNumber = 2;
    game.SessionManager->Players.push_back(bob);
    game.SessionManager->Players.push_back(carol);

    game.IsHost = true;
    game.IsServer = true;
    game.HostID = host->Id;
    game.ServerID = host->Id;
    game.CooperativeCampaign = true;
    game.InLogistics = true;
    game.Match.Team1Players = {host->Id, BobId, CarolId};

    // No local PvP team group includes Carol, but the shared campaign match roster does.
    game.HomeTeamGroupID = 0xfffffffe;
    CHECK(!game.IsMyTeammate(CarolId));
    CHECK(game.IsCampaignParticipant(CarolId));

    MCMPCampaignDeploymentReadyMessage request{};
    request.Header = GuaranteedHeader(MCMPMessageType::CampaignDeploymentReadyRequest);
    request.CheckInId = 2;
    request.Ready = 1;
    std::array<uint8_t, sizeof(request)> wire{};
    std::memcpy(wire.data(), &request, sizeof(request));
    HandleAppCampaignDeploymentReadyRequest(CarolId, wire);
    CHECK_EQ(game.PlayerCheckedIn[2], static_cast<int32_t>(CarolId));

    game.PlayerCheckedIn[0] = static_cast<int32_t>(host->Id);
    game.PlayerCheckedIn[1] = static_cast<int32_t>(BobId);
    CHECK(game.AllPlayersCheckedIn());
}

TEST_CASE("campaign co-op: a deployment change made by the host clears the host's own ready flags")
{
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    MCMultiPlayer& game = InstallGame(scope);
    REQUIRE_EQ(game.Start(), 0);
    game.SessionManager->ConnectTcp("127.0.0.1:28895");
    MCFidpSession session(MultiPlayerAppGuid);
    session.SetName("campaign host deployment ready test");
    REQUIRE_EQ(game.SessionManager->HostSession(session, "Alice"), 0);

    const std::shared_ptr<MCFidpPlayer> host = game.SessionManager->MyPlayer();
    REQUIRE(host != nullptr);
    host->HasPlayerNumber = true;
    host->PlayerNumber = 0;
    constexpr uint32_t BobId = 82;
    game.IsHost = true;
    game.IsServer = true;
    game.HostID = host->Id;
    game.ServerID = host->Id;
    game.CooperativeCampaign = true;
    game.InLogistics = true;

    MCLogistics logistics;
    logistics.MultiplayerInitialized = true;

    // Every guest clears all ready flags when it receives a deployment change, so the host must clear its own when it
    // makes one; otherwise a ready guest looks unready to itself and still ready to the host.
    game.PlayerCheckedIn[0] = static_cast<int32_t>(host->Id);
    game.PlayerCheckedIn[1] = static_cast<int32_t>(BobId);
    logistics.SendRemoveForceMessage(1, 2);
    CHECK(std::ranges::all_of(game.PlayerCheckedIn, [](int32_t id) { return id == 0; }));

    // Outside a co-op campaign the flags are the original game's business and stay as they are.
    game.CooperativeCampaign = false;
    game.PlayerCheckedIn[1] = static_cast<int32_t>(BobId);
    logistics.SendRemoveForceMessage(1, 2);
    CHECK_EQ(game.PlayerCheckedIn[1], static_cast<int32_t>(BobId));
}

TEST_CASE("campaign readiness confirmation accepts the host in the configured match roster")
{
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    MCMultiPlayer& game = InstallGame(scope);
    REQUIRE_EQ(game.Start(), 0);
    game.SessionManager->ConnectTcp("127.0.0.1:28894");
    MCFidpSession session(MultiPlayerAppGuid);
    session.SetName("campaign ready confirmation test");
    REQUIRE_EQ(game.SessionManager->HostSession(session, "Carol"), 0);

    const std::shared_ptr<MCFidpPlayer> host = game.SessionManager->MyPlayer();
    REQUIRE(host != nullptr);
    host->HasPlayerNumber = true;
    host->PlayerNumber = 2;
    constexpr uint32_t AliceId = 80;
    constexpr uint32_t BobId = 81;
    auto alice = std::make_shared<MCFidpPlayer>(AliceId, DPNAME{std::string("Alice"), std::nullopt}, 0);
    alice->HasPlayerNumber = true;
    alice->PlayerNumber = 0;
    auto bob = std::make_shared<MCFidpPlayer>(BobId, DPNAME{std::string("Bob"), std::nullopt}, 0);
    bob->HasPlayerNumber = true;
    bob->PlayerNumber = 1;
    game.SessionManager->Players.push_back(alice);
    game.SessionManager->Players.push_back(bob);

    game.IsHost = false;
    game.IsServer = false;
    game.HostID = AliceId;
    game.ServerID = AliceId;
    game.CooperativeCampaign = true;
    game.InLogistics = true;
    game.CheckInId = 2;
    game.Match.Team1Players = {AliceId, BobId, host->Id};

    // The local peer has no matching PvP team group, but Alice is the host and a campaign participant.
    game.HomeTeamGroupID = 0xfffffffe;
    CHECK(!game.IsMyTeammate(AliceId));
    CHECK(game.IsCampaignParticipant(AliceId));
    MCMPCampaignDeploymentReadyMessage changed{};
    changed.Header = GuaranteedHeader(MCMPMessageType::CampaignDeploymentReadyChanged);
    changed.CheckInId = 0;
    changed.Ready = 1;
    std::array<uint8_t, sizeof(changed)> wire{};
    std::memcpy(wire.data(), &changed, sizeof(changed));
    HandleAppCampaignDeploymentReadyChanged(AliceId, wire);
    CHECK_EQ(game.PlayerCheckedIn[0], static_cast<int32_t>(AliceId));
}

TEST_CASE("campaign mover-group send encoding resolves through receiver sparse local roster")
{
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    scope.Context().SetScenario(std::make_unique<MCScenario>());
    scope.Context().SetForces(std::make_unique<MCForces>(false));
    scope.Context().Forces().MakeCommanders(3);
    scope.Context().SetTacticalInterface(std::make_shared<MCTacticalInterface>());
    scope.Context().TacticalInterface()->MechBar = std::make_shared<MCMechBar>();
    MCMultiPlayer& game = InstallGame(scope);
    REQUIRE_EQ(game.Start(), 0);
    game.SessionManager->ConnectTcp("127.0.0.1:28892");
    MCFidpSession session(MultiPlayerAppGuid);
    session.SetName("campaign group test");
    REQUIRE_EQ(game.SessionManager->HostSession(session, "Host"), 0);
    game.IsServer = true;
    game.IsHost = true;
    game.CooperativeCampaign = true;
    game.InMission = true;

    constexpr uint32_t GuestId = 77;
    auto guest = std::make_shared<MCFidpPlayer>(GuestId, DPNAME{std::string("Guest"), std::nullopt}, 0);
    guest->PlayerNumber = 1;
    game.SessionManager->Players.push_back(guest);
    auto first = std::make_shared<MCBattleMech>();
    auto point = std::make_shared<MCBattleMech>();
    first->NetOwnerID = GuestId;
    point->NetOwnerID = GuestId;
    first->PartId = 1001;
    point->PartId = 1002;
    game.PlayerMoverRoster[1][7] = first;
    game.PlayerMoverRoster[1][21] = point;

    MCMPCampaignPlayerMoverGroupMessage message;
    message.CheckInId = 1;
    message.GroupId = 0;
    const std::array<int32_t, 2> memberIds{7, 21};
    REQUIRE(BuildCampaignPlayerMoverGroupMessage(message, memberIds, 1));
    CHECK_EQ(message.PointIndex, 21);
    CHECK_EQ(message.Members, (uint32_t{1} << 7) | (uint32_t{1} << 21));
    const std::array<int32_t, 2> duplicateIds{7, 7};
    CHECK(!BuildCampaignPlayerMoverGroupMessage(message, duplicateIds, 1));

    std::array<uint8_t, sizeof(message)> wireMessage{};
    std::memcpy(wireMessage.data(), &message, sizeof(message));
    wireMessage[0] = static_cast<uint8_t>(MCMPMessageType::CampaignPlayerMoverGroup);
    HandleAppCampaignPlayerMoverGroup(GuestId, wireMessage);
    CHECK(CommanderById(1)->GetGroup(0)->GetPoint() == point);
}

TEST_CASE("world-state update batches preserve order and stay within the network packet limit")
{
    MCTestContextScope scope;
    scope.Context().SetScenario(std::make_unique<MCScenario>());
    MCMultiPlayer& game = InstallGame(scope);
    game.CooperativeCampaign = true;
    game.InMission = true;

    std::vector<uint32_t> queued;
    queued.reserve(130);
    for (int32_t i = 0; i < 130; ++i)
    {
        MCWorldStateChunk scriptMessage;
        scriptMessage.BuildMissionScriptMessage(0, i);
        scriptMessage.Pack();
        queued.push_back(scriptMessage.Data);
    }
    std::vector<uint32_t> sent;
    std::vector<size_t> packetSizes;
    size_t receivedChunks = 0;

    MCMPWorldStatePackets::ForEachBatch(queued, [&](std::span<const uint32_t> batch)
    {
        CHECK(!batch.empty());
        CHECK(batch.size() <= MCMPWorldStatePackets::MaxChunksPerMessage);
        const size_t size = MCMPWorldStatePackets::ChunkOffset + batch.size_bytes();
        CHECK(size <= MCMPWorldStatePackets::MaxMessageSize);
        CHECK(batch.size() <= std::numeric_limits<uint8_t>::max());
        packetSizes.push_back(size);
        sent.insert(sent.end(), batch.begin(), batch.end());

        std::vector<uint8_t> wireMessage(size);
        wireMessage[0] = static_cast<uint8_t>(MCMPMessageType::WorldStateUpdate);
        wireMessage[8] = static_cast<uint8_t>(batch.size());
        std::memcpy(wireMessage.data() + MCMPWorldStatePackets::ChunkOffset, batch.data(), batch.size_bytes());
        HandleAppWorldStateUpdate(1, wireMessage);
        receivedChunks += wireMessage[8];
    });

    REQUIRE_EQ(packetSizes.size(), 2u);
    CHECK_EQ(packetSizes[0], 510u);
    CHECK_EQ(packetSizes[1], 30u);
    CHECK_EQ(sent, queued);
    CHECK_EQ(receivedChunks, queued.size());
}

TEST_CASE("campaign combat chunk indexes round-trip across byte and five-bit boundaries")
{
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    game.CooperativeCampaign = true;
    game.NumMovers = MCMultiPlayer::MaxMovers;

    const std::vector<MCMasterComponent> savedComponents = MasterComponentList;
    MasterComponentList.assign(8, MCMasterComponent{});
    for (MCMasterComponent& component : MasterComponentList)
    {
        component.Form = MCComponentForm::WeaponEnergy;
    }
    const auto turretType = std::make_shared<MCTurretType>();
    turretType->WeaponType = 0;
    const auto attacker = std::make_shared<MCTurret>();
    attacker->ObjectClass = MCObjectClass::Turret;
    attacker->ObjType = turretType;

    std::array<std::shared_ptr<MCBattleMech>, MCMultiPlayer::MaxMovers> targets{};
    for (const int32_t index : {23, 24, 31, 32, 63, 64, 79})
    {
        auto target = std::make_shared<MCBattleMech>();
        target->ObjectClass = MCObjectClass::BattleMech;
        target->NetRosterIndex = index;
        targets[static_cast<size_t>(index)] = target;
        game.MoverRoster[static_cast<size_t>(index)] = target;

        MCWeaponFireChunk fire;
        fire.Init();
        fire.BuildMoverTarget(*target, 2, 1, 90.0f, 0, 0, 0, 5);
        MCWeaponFireChunk decodedFire = RoundTrip(fire, *attacker);
        CHECK_EQ(decodedFire.TargetId, index);
        CHECK_EQ(decodedFire.HitLocation, 5);

        MCWeaponHitChunk hit;
        hit.TargetType = 0;
        hit.TargetId = index;
        hit.Damage = 12.25f;
        hit.Cause = -4;
        hit.HitLocation = 5;
        hit.EntryAngle = 3;
        hit.Refit = 1;
        hit.Pack();
        MCWeaponHitChunk decodedHit;
        decodedHit.Data = hit.Data;
        decodedHit.Unpack();
        CHECK_EQ(decodedHit.TargetId, index);
        CHECK_EQ(decodedHit.Cause, -4);
        CHECK_EQ(decodedHit.HitLocation, 5);
        CHECK_EQ(decodedHit.EntryAngle, 3);
        CHECK_EQ(decodedHit.Refit, 1);

        MCStatusChunk status;
        status.TargetType = 1;
        status.TargetId = index;
        status.BodyState = 3;
        status.Pack();
        MCStatusChunk decodedStatus;
        decodedStatus.Data = status.Data;
        decodedStatus.Unpack();
        CHECK_EQ(StatusChunkUnpackErr, 0);
        CHECK_EQ(decodedStatus.TargetId, index);

        MCWorldStateChunk kill;
        kill.BuildPilotKillStat(index, 2, MCMultiPlayer::MaxMovers);
        kill.Pack();
        MCWorldStateChunk decodedKill;
        decodedKill.Data = kill.Data;
        CHECK(decodedKill.Unpack());
        CHECK_EQ(decodedKill.Param1, index);
    }

    MasterComponentList[0].Form = MCComponentForm::WeaponMissile;
    const auto missileTarget = targets[79];
    MCWeaponFireChunk missileFire;
    missileFire.Init();
    missileFire.BuildMoverTarget(*missileTarget, 7, 1, 90.0f, 9, 7, 3, 11);
    const MCWeaponFireChunk decodedMissileFire = RoundTrip(missileFire, *attacker);
    CHECK(missileFire.Data > std::numeric_limits<uint32_t>::max());
    CHECK_EQ(decodedMissileFire.TargetId, 79);
    CHECK_EQ(decodedMissileFire.NumMissiles, 9);
    CHECK_EQ(decodedMissileFire.NumMissilesPastAms, 7);
    CHECK_EQ(decodedMissileFire.NumAntiMissileShots, 3);
    CHECK_EQ(decodedMissileFire.HitLocation, 11);

    MCTacticalOrder order;
    const auto target = std::static_pointer_cast<MCGameObject>(game.RosterMover(79));
    order.Reset(MCOrderOrigin::Player, MCTacticalOrderCode::AttackObject, 1);
    order.Target = target;
    order.Pack();
    MCTacticalOrder decodedOrder;
    decodedOrder.Data[0] = order.Data[0];
    decodedOrder.Data[1] = order.Data[1];
    decodedOrder.Unpack();
    CHECK(LockObject(decodedOrder.Target) == target);

    // The campaign extension carries local selection flags 12-23 and point id 21 outside the legacy packed words.
    MCTacticalOrder campaignMove;
    campaignMove.Reset(MCOrderOrigin::Player, MCTacticalOrderCode::MoveToPoint, 1);
    const uint32_t selected = (uint32_t{1} << 12) | (uint32_t{1} << 21) | (uint32_t{1} << 23);
    campaignMove.GroupFlags = selected;
    campaignMove.PointLocalMoverId = 21;
    campaignMove.Pack();

    MCMPCampaignPlayerOrderMessage campaignPacket;
    campaignPacket.PackedOrder = {campaignMove.Data[0], campaignMove.Data[1]};
    campaignPacket.GroupFlagsHigh = static_cast<uint16_t>(selected >> 12);
    campaignPacket.PointLocalMoverId = 21;
    MCTacticalOrder decodedCampaignMove;
    decodedCampaignMove.Data[0] = campaignPacket.PackedOrder[0];
    decodedCampaignMove.Data[1] = campaignPacket.PackedOrder[1];
    decodedCampaignMove.Unpack();
    decodedCampaignMove.GroupFlags |= static_cast<uint32_t>(campaignPacket.GroupFlagsHigh) << 12;
    decodedCampaignMove.PointLocalMoverId = static_cast<int8_t>(campaignPacket.PointLocalMoverId);

    CHECK_EQ(decodedCampaignMove.Code, MCTacticalOrderCode::MoveToPoint);
    CHECK_EQ(decodedCampaignMove.AttackParams.AimLocation, -1);
    CHECK_EQ(decodedCampaignMove.AttackParams.Type, 1);
    CHECK_EQ(decodedCampaignMove.AttackParams.Method, 0);
    CHECK_EQ(decodedCampaignMove.GroupFlags, selected);
    CHECK_EQ(decodedCampaignMove.PointLocalMoverId, 21);
    CHECK_EQ(sizeof(MCMPCampaignPlayerOrderMessage), size_t{0x1d});

    MasterComponentList = savedComponents;
}

TEST_CASE("campaign mover fire queue advances after a partial packet drain")
{
    auto firstMover = std::make_shared<FakeMover>();
    auto secondMover = std::make_shared<FakeMover>();
    firstMover->NumWeaponFireChunks[0] = 50;
    secondMover->NumWeaponFireChunks[0] = 4;
    for (uint64_t index = 0; index < 50; ++index)
    {
        firstMover->WeaponFireChunks[0][static_cast<size_t>(index)] = 1000 + index;
    }
    for (uint64_t index = 0; index < 4; ++index)
    {
        secondMover->WeaponFireChunks[0][static_cast<size_t>(index)] = 2000 + index;
    }

    const std::array<std::shared_ptr<MCMover>, 2> movers{firstMover, secondMover};
    std::array<uint64_t, 52> packet{};
    const auto drainPacket = [&]
    {
        size_t count = 0;
        for (const auto& mover : movers)
        {
            count += static_cast<size_t>(mover->GrabCampaignWeaponFireChunks(
                0, std::span<uint64_t>(packet).subspan(count)));
        }
        return count;
    };

    const size_t firstPacketCount = drainPacket();
    REQUIRE_EQ(firstPacketCount, size_t{52});
    for (size_t index = 0; index < 50; ++index)
    {
        CHECK_EQ(packet[index], 1000u + index);
    }
    CHECK_EQ(packet[50], 2000u);
    CHECK_EQ(packet[51], 2001u);
    CHECK_EQ(firstMover->NumWeaponFireChunks[0], 0);
    CHECK_EQ(secondMover->NumWeaponFireChunks[0], 2);

    const size_t secondPacketCount = drainPacket();
    REQUIRE_EQ(secondPacketCount, size_t{2});
    CHECK_EQ(packet[0], 2002u);
    CHECK_EQ(packet[1], 2003u);
    CHECK_EQ(secondMover->NumWeaponFireChunks[0], 0);
}

TEST_CASE("co-op match configuration accepts one to three friendly players only")
{
    for (int32_t playerCount = 1; playerCount <= 3; ++playerCount)
    {
        MPGameConfiguration configuration;
        configuration.Mission = "campaign1";
        configuration.Cooperative = true;
        configuration.CooperativeCampaign = true;

        for (int32_t index = 0; index < playerCount; ++index)
        {
            configuration.Roster.push_back(
                {std::format("Player{}", index + 1), 1, static_cast<int8_t>(index)});
        }

        std::string why;
        CHECK(configuration.Validate(why));
    }

    MPGameConfiguration opposingTeam;
    opposingTeam.Mission = "campaign1";
    opposingTeam.Cooperative = true;
    opposingTeam.CooperativeCampaign = true;
    opposingTeam.Roster = {{"Player1", 1, 0}, {"Player2", 1, 1}, {"Player3", 1, 2}, {"Enemy", 2, 0}};
    std::string why;
    CHECK(!opposingTeam.Validate(why));
    CHECK_EQ(why, "co-op needs 1-3 players on team 1 only");
}

/// <summary>
/// Each world event packs into one word, the 4-bit type at the bottom: a mine (column 4-13, row 14-23, state 24-26,
/// team 27), a terrain fire (item 4-6, vertex 7-15, block 16-23, seconds 24-31), an artillery strike (column, row,
/// seconds + 1 at 24-28, strike type 29-31), a script message (message 4-11, value + 32000 at 12-27) and a pilot's kill
/// (kind 4-6, mover 7-11).
/// </summary>
TEST_CASE("network: each world-state chunk packs into its word and unpacks to the same event")
{
    MCWorldStateChunk mine;
    mine.BuildMine(5, 7, 1, 3, 2);
    MCWorldStateChunk received = RoundTrip(mine);
    CHECK_EQ(mine.Data, (7u << 4) | (5u << 14) | (5u << 24) | (1u << 27));
    CHECK(received.EqualTo(mine));
    CHECK_EQ(received.Param2, 5);

    // A fire on terrain object 0x1000 + block 3 * 0xc80 + vertex 17 * 8 + item 5, for 40 seconds.
    const auto burning = std::make_shared<MCBattleMech>();
    burning->PartId = 0x1000 + 3 * 0xc80 + 17 * 8 + 5;
    MCWorldStateChunk fire;
    fire.BuildTerrainFire(*burning, 40);
    received = RoundTrip(fire);
    CHECK_EQ(fire.Data, 1u | (5u << 4) | (17u << 7) | (3u << 16) | (40u << 24));
    CHECK(received.EqualTo(fire));
    CHECK_EQ(received.ObjectWid, burning->PartId);

    // OB-104 (kept): only 6 of the seconds' 8 bits are unpacked, so 100 seconds come back as 36.
    fire.BuildTerrainFire(*burning, 100);
    CHECK_EQ(RoundTrip(fire).Param1, 100 - 64);

    // Commander 3's strike of type 6 at cell (100, 200), in 30 seconds; and one landing now (-1).
    MCWorldStateChunk strike;
    strike.Type = MCWorldStateChunk::Artillery + 3;
    strike.TileRow = 100;
    strike.TileCol = 200;
    strike.Param1 = 6;
    strike.Param2 = 30;
    received = RoundTrip(strike);
    CHECK_EQ(strike.Data, 5u | (200u << 4) | (100u << 14) | (31u << 24) | (6u << 29));
    CHECK(received.EqualTo(strike));
    strike.Param2 = -1;
    CHECK_EQ(RoundTrip(strike).Param2, -1);

    MCWorldStateChunk script;
    script.BuildMissionScriptMessage(200, -1234);
    received = RoundTrip(script);
    CHECK_EQ(script.Data, 8u | (200u << 4) | (static_cast<uint32_t>(32000 - 1234) << 12));
    CHECK_EQ(received.Param2, -1234);
    script.BuildMissionScriptMessage(0, 32000);
    CHECK_EQ(RoundTrip(script).Param2, 32000);

    MCWorldStateChunk kill;
    kill.BuildPilotKillStat(17, 4, 24);
    received = RoundTrip(kill);
    CHECK_EQ(kill.Data, 9u | (4u << 4) | (17u << 7));
    CHECK(received.EqualTo(kill));
}

/// <summary>
/// A hit on a mover packs, from the low bit: target type 0 (2 bits), damage in quarter points (10), the roster index
/// (12-16), cause + 7 (17-19), hit location + 2 (20-23), entry angle (24-25) and the refit flag (26).
/// </summary>
TEST_CASE("network: a weapon hit on a mover packs its damage in quarter points and its roster index")
{
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    game.NumMovers = 4;

    MCWeaponHitChunk hit = EmptyWeaponHitChunk();
    hit.TargetType = 0;
    hit.TargetId = 3;
    hit.Cause = -2;
    hit.Damage = 12.25f;
    hit.HitLocation = 4;
    hit.EntryAngle = 2;
    CHECK_EQ(game.AddWeaponHitChunk(hit), 1);
    CHECK_EQ(hit.Data, 0u | (49u << 2) | (3u << 12) | (5u << 17) | (6u << 20) | (2u << 24));

    MCWeaponHitChunk received = EmptyWeaponHitChunk();
    received.Data = hit.Data;
    received.Unpack();
    CHECK(received.EqualTo(hit) != 0);
    CHECK_EQ(received.Damage, 12.25f);
}

/// <summary>
/// A hit on anything but a mover goes by the target's class: a building, tree, turret or gate as a terrain object
/// (item at bits 12-14, vertex 15-23, block 24-31), a train car by train (20-27) and car (12-19) with the entry quadrant
/// (28-29), a camera drone as train 0x80; the damage in quarter points sits at bits 2-11 for all of them.
/// </summary>
TEST_CASE("network: a weapon hit on a terrain object, train car or camera drone packs the target by its class")
{
    MCTestContextScope scope;
    InstallGame(scope);
    MCWeaponShotInfo shot;
    shot.Damage = 6.5f;
    shot.EntryAngle = 180.0f;

    const auto building = std::make_shared<MCBattleMech>();
    building->ObjectClass = MCObjectClass::Building;
    building->PartId = 0x1000 + 3 * 0xc80 + 17 * 8 + 5;
    MCWeaponHitChunk hit = EmptyWeaponHitChunk();
    hit.Build(*building, shot, 0);
    hit.Pack();
    CHECK_EQ(hit.Data, 1u | (26u << 2) | (5u << 12) | (17u << 15) | (3u << 24));
    MCWeaponHitChunk received = EmptyWeaponHitChunk();
    received.Data = hit.Data;
    received.Unpack();
    CHECK(received.EqualTo(hit) != 0);
    CHECK_EQ(received.TargetId, building->PartId);

    const auto car = std::make_shared<MCBattleMech>();
    car->ObjectClass = MCObjectClass::TrainCar;
    car->PartId = 0x7d000 + 7 * 100 + 12;
    hit = EmptyWeaponHitChunk();
    hit.Build(*car, shot, 0);
    hit.Pack();
    CHECK_EQ(hit.Data, 2u | (26u << 2) | (12u << 12) | (7u << 20) | (1u << 28));
    received = EmptyWeaponHitChunk();
    received.Data = hit.Data;
    received.Unpack();
    CHECK(received.EqualTo(hit) != 0);
    CHECK_EQ(received.TargetId, car->PartId);

    const auto drone = std::make_shared<MCBattleMech>();
    drone->ObjectClass = MCObjectClass::CameraDrone;
    drone->PartId = 0x802c8 + 3;
    hit = EmptyWeaponHitChunk();
    hit.Build(*drone, shot, 0);
    hit.Pack();
    CHECK_EQ(hit.Data, 2u | (26u << 2) | (3u << 12) | (0x80u << 20) | (1u << 28));
    received = EmptyWeaponHitChunk();
    received.Data = hit.Data;
    received.Unpack();
    CHECK_EQ(received.TargetId, drone->PartId);
    CHECK_EQ(received.Damage, 6.5f);
}

/// <summary>
/// A plain terrain object (class 0x16) is not in the original's list: its hit went out as the empty chunk, which is
/// "roster mover 0, no damage" to whoever receives it. A co-op campaign names it by its part id like a building.
/// </summary>
TEST_CASE("network: a co-op hit on a plain terrain object names the object, not roster mover 0")
{
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    game.NumMovers = 4;
    MCWeaponShotInfo shot;
    shot.Damage = 8.0f;
    CHECK(MCPlainTerrainHitNamesItsObject(true));
    CHECK(!MCPlainTerrainHitNamesItsObject(false));

    // A plain terrain object: part 53696, block 15, vertex 200, item 0.
    const auto object = std::make_shared<MCBattleMech>();
    object->ObjectClass = MCObjectClass::TerrainObject;
    object->PartId = 53696;

    // A multiplayer match keeps the original's empty chunk.
    MCWeaponHitChunk hit = EmptyWeaponHitChunk();
    hit.Build(*object, shot, 0);
    CHECK_EQ(hit.TargetType, 0);
    CHECK_EQ(hit.TargetId, 0);
    CHECK_EQ(hit.Damage, 0.0f);

    game.CooperativeCampaign = true;
    hit = EmptyWeaponHitChunk();
    hit.Build(*object, shot, 0);
    CHECK_EQ(hit.TargetType, 1);
    CHECK_EQ(hit.TargetId, 53696);
    hit.Pack();
    CHECK_EQ(hit.Data, 1u | (32u << 2) | (0u << 12) | (200u << 15) | (15u << 24));
    MCWeaponHitChunk received = EmptyWeaponHitChunk();
    received.Data = hit.Data;
    received.Unpack();
    CHECK(received.EqualTo(hit) != 0);
    CHECK_EQ(received.TargetType, 1);
    CHECK_EQ(received.TargetId, object->PartId);
    CHECK_EQ(received.Damage, 8.0f);

    // A class that was in the list is as it was.
    object->ObjectClass = MCObjectClass::Building;
    hit = EmptyWeaponHitChunk();
    hit.Build(*object, shot, 0);
    CHECK_EQ(hit.TargetType, 1);
    CHECK_EQ(hit.TargetId, 53696);
}

namespace
{
    /// <summary>A weapon fire chunk packed, then unpacked again from its word alone for <paramref name="attacker"/>.</summary>
    MCWeaponFireChunk RoundTrip(MCWeaponFireChunk& chunk, MCBigGameObject& attacker)
    {
        chunk.Pack();
        MCWeaponFireChunk received;
        received.Init();
        received.Data = chunk.Data;
        received.Unpack(attacker);
        return received;
    }
}

/// <summary>
/// A weapon fired packs, from the low bit: the target type (2 bits), the weapon index (5) and the hit flag (1), then
/// the target: a mover's roster index (5 bits), hit location + 2 (4) and entry quadrant (2); a terrain object's item
/// (3), vertex (9) and block (8); a train car's car (8), train (8) and quadrant (2), a camera drone being train 0x80;
/// a map cell's column (10) and row (10). A missile weapon puts its counts below the target, 4 bits each: on a mover
/// the anti-missile shots, the missiles past them and the missiles fired; on anything else the missiles fired alone.
/// The receiver knows the weapon fires missiles from the attacker's own weapon.
/// </summary>
TEST_CASE("network: a weapon fire chunk packs its target, weapon and missiles, and unpacks to the same shot")
{
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    game.NumMovers = 8;

    // A turret attacker whose weapon is a laser, then a missile launcher.
    const std::vector<MCMasterComponent> savedComponents = MasterComponentList;
    MasterComponentList.assign(2, MCMasterComponent{});
    MasterComponentList[0].Form = MCComponentForm::WeaponEnergy;
    MasterComponentList[1].Form = MCComponentForm::WeaponMissile;
    const auto turretType = std::make_shared<MCTurretType>();
    turretType->WeaponType = 0;
    const auto attacker = std::make_shared<MCTurret>();
    attacker->ObjectClass = MCObjectClass::Turret;
    attacker->ObjType = turretType;

    // Weapon 7 hits roster mover 5 in location 3, from the right (100 degrees).
    const auto target = std::make_shared<MCBattleMech>();
    target->NetRosterIndex = 5;
    MCWeaponFireChunk fire;
    fire.Init();
    fire.BuildMoverTarget(*target, 7, 1, 100.0f, 0, 0, 0, 3);
    MCWeaponFireChunk received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 0u | (7u << 2) | (1u << 7) | (5u << 8) | (5u << 13) | (3u << 17));
    CHECK(received.EqualTo(fire) != 0);

    // A missed shot at terrain object 0x1000 + block 3 * 0xc80 + vertex 17 * 8 + item 5.
    const auto building = std::make_shared<MCBattleMech>();
    building->PartId = 0x1000 + 3 * 0xc80 + 17 * 8 + 5;
    fire.Init();
    fire.BuildTerrainTarget(*building, 2, 0, 0);
    received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 1u | (2u << 2) | (5u << 8) | (17u << 11) | (3u << 20));
    CHECK(received.EqualTo(fire) != 0);
    CHECK_EQ(received.TargetId, building->PartId);

    // Car 12 of train 7, from behind; and camera drone 3 (train 0x80), from the left.
    const auto car = std::make_shared<MCBattleMech>();
    car->PartId = 0x7d000 + 7 * 100 + 12;
    fire.Init();
    fire.BuildTrainTarget(*car, 1, 1, 180.0f, 0);
    received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 2u | (1u << 2) | (1u << 7) | (12u << 8) | (7u << 16) | (1u << 24));
    CHECK(received.EqualTo(fire) != 0);
    CHECK_EQ(received.TargetId, car->PartId);

    const auto drone = std::make_shared<MCBattleMech>();
    drone->PartId = 0x802c8 + 3;
    fire.Init();
    fire.BuildCameraDroneTarget(*drone, 1, 1, -90.0f, 0);
    received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 2u | (1u << 2) | (1u << 7) | (3u << 8) | (0x80u << 16) | (2u << 24));
    CHECK_EQ(received.TargetId, drone->PartId);
    CHECK_EQ(received.EntryAngle, 2);

    // Map cell (row 300, column 700).
    fire.Init();
    fire.TargetType = 3;
    fire.TargetCell = {300, 700};
    fire.WeaponIndex = 4;
    received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 3u | (4u << 2) | (700u << 8) | (300u << 18));
    CHECK(received.TargetCell == fire.TargetCell);

    // With the missile launcher: 9 missiles at the mover, 2 shot down by 3 anti-missile shots, from the front.
    turretType->WeaponType = 1;
    fire.Init();
    fire.BuildMoverTarget(*target, 7, 1, 0.0f, 9, 7, 3, 3);
    received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 0u | (7u << 2) | (1u << 7) | (3u << 8) | (7u << 12) | (9u << 16) | (5u << 20) | (5u << 25));
    CHECK(received.EqualTo(fire) != 0);

    // At a map cell, only the missiles fired go: all of them count as past the anti-missile systems.
    fire.Init();
    fire.TargetType = 3;
    fire.TargetCell = {300, 700};
    fire.NumMissiles = 6;
    fire.NumMissilesPastAms = 6;
    received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 3u | (6u << 8) | (700u << 12) | (300u << 22));
    CHECK_EQ(received.NumMissiles, 6);
    CHECK_EQ(received.NumMissilesPastAms, 6);
    CHECK(received.TargetCell == fire.TargetCell);

    attacker->ObjType = nullptr;
    MasterComponentList = savedComponents;
}

/// <summary>
/// An artillery strike packs into one word: the commander (bits 0-2), the strike type (3-5), the cell's column (6-15)
/// and row (16-25), and the seconds to impact + 1 (26-31), so -1 (the type's own time) goes as 0.
/// </summary>
TEST_CASE("network: an artillery strike packs its commander, type, cell and seconds into one word")
{
    MCArtilleryChunk strike;
    strike.CommanderId = 3;
    strike.StrikeType = 2;
    strike.CellRow = 300;
    strike.CellCol = 700;
    strike.Seconds = 20;
    strike.Pack();
    CHECK_EQ(strike.Data, 3u | (2u << 3) | (700u << 6) | (300u << 16) | (21u << 26));

    MCArtilleryChunk received;
    received.Data = strike.Data;
    received.Unpack();
    CHECK(received.EqualTo(strike) != 0);

    strike.Seconds = -1;
    strike.Pack();
    CHECK_EQ(strike.Data >> 26, 0u);
    received.Data = strike.Data;
    received.Unpack();
    CHECK_EQ(received.Seconds, -1);
    CHECK_EQ(received.CellRow, 300);
}

/// <summary>
/// The server sends a shot's damage in quarter points (rounded down) and its entry angle as a quadrant: front from -45
/// to 45 degrees, left from -135 to -45, right from 45 to 135, the rest the rear; the angle it keeps is the quadrant's
/// middle (0, -90, 90, 180). A client, or a single-player game, keeps both as they are.
/// </summary>
TEST_CASE("network: the server rounds a shot's damage to quarter points and its angle to the quadrant's middle")
{
    const std::array<std::tuple<float, int8_t, float>, 9> angles = {{{0.0f, 0, 0.0f},
                                                                     {45.0f, 0, 0.0f},
                                                                     {-45.0f, 0, 0.0f},
                                                                     {-46.0f, 2, -90.0f},
                                                                     {-134.0f, 2, -90.0f},
                                                                     {46.0f, 3, 90.0f},
                                                                     {134.0f, 3, 90.0f},
                                                                     {135.0f, 1, 180.0f},
                                                                     {-170.0f, 1, 180.0f}}};

    for (const auto& [angle, quadrant, middle] : angles)
    {
        MCTest::Scope scope(std::format("angle {}", angle));
        CHECK_EQ(AngleQuadrant(angle), quadrant);
        CHECK_EQ(SnapAngle(angle), middle);
    }

    CHECK_EQ(QuarterPoints(12.3f), 12.25f);
    CHECK_EQ(QuarterPoints(12.74f), 12.5f);
    CHECK_EQ(QuarterPoints(3.0f), 3.0f);

    MCWeaponShotInfo shot;
    shot.SetDamage(7.6f);
    shot.SetEntryAngle(100.0f);
    CHECK_EQ(shot.Damage, 7.6f);
    CHECK_EQ(shot.EntryAngle, 100.0f);

    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    shot.SetDamage(7.6f);
    CHECK_EQ(shot.Damage, 7.6f);
    game.IsServer = true;
    shot.SetDamage(7.6f);
    shot.SetEntryAngle(100.0f);
    CHECK_EQ(shot.Damage, 7.5f);
    CHECK_EQ(shot.EntryAngle, 90.0f);
    shot.Init(nullptr, 4, 9.9f, 2, -100.0f);
    CHECK_EQ(shot.Damage, 9.75f);
    CHECK_EQ(shot.EntryAngle, -90.0f);
    CHECK_EQ(shot.MasterId, 4);
    CHECK_EQ(shot.HitLocation, 2);
}

/// <summary>
/// The server's chunks wait in queues without a limit: world events with a tally per type (sent all at once, the
/// tally then cleared), weapon hits handed out a message's worth at a time, oldest first.
/// </summary>
TEST_CASE("network: chunks queue in order, world events tallied by type, hits taken a message's worth at a time")
{
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    game.NumMovers = 4;

    for (int32_t i = 0; i < 1100; i++)
    {
        game.AddMineChunk(i % 1000, 7, 0, 1, 0);
    }

    CHECK_EQ(game.AddMissionScriptMessageChunk(3, 9), 1101);
    const auto mover = std::make_shared<FakeMover>();
    mover->NetRosterIndex = 1;
    CHECK_EQ(game.AddPilotKillStat(*mover, 2), 1102);
    CHECK_EQ(game.WorldStateChunkTally[MCWorldStateChunk::Mine], 1100);
    CHECK_EQ(game.WorldStateChunkTally[MCWorldStateChunk::MissionScriptMessage], 1);
    CHECK_EQ(game.WorldStateChunkTally[MCWorldStateChunk::PilotKillStat], 1);
    CHECK_EQ(game.WorldStateChunks[1] >> 14 & 0x3ff, 1u);

    for (int32_t i = 0; i < 3; i++)
    {
        MCWeaponHitChunk hit = EmptyWeaponHitChunk();
        hit.TargetId = i;
        hit.Damage = static_cast<float>(i + 1);
        game.AddWeaponHitChunk(hit);
    }

    const std::vector<uint32_t> queued = game.WeaponHitChunks;
    std::array<uint32_t, 2> first{};
    CHECK_EQ(game.GrabWeaponHitChunks(first), size_t{2});
    CHECK_EQ(first[0], queued[0]);
    CHECK_EQ(first[1], queued[1]);
    CHECK(game.WeaponHitChunks == (std::vector<uint32_t>{queued[2]}));

    // A new game starts with empty queues.
    game.ResetForNewGame();
    CHECK(game.WorldStateChunks.empty());
    CHECK(game.WeaponHitChunks.empty());
}

/// <summary>The multiplayer game is a context system: absent in a single-player game, a scope's own while it lasts.</summary>
TEST_CASE("network: the multiplayer game is the context's, and gone with it")
{
    CHECK(MultiPlayer() == nullptr);

    {
        MCTestContextScope scope;
        MCMultiPlayer& game = InstallGame(scope);
        CHECK(MultiPlayer().get() == &game);
        // A new game: nobody checked in, no team, no roles yet.
        CHECK_EQ(game.CheckInId, -1);
        CHECK_EQ(game.HomeTeam, -1);
        CHECK(!game.IsServer);
        CHECK_EQ(NumLanPlayers, 1);
        CHECK(game.SessionManager == nullptr);
        scope.Context().SetMultiPlayer(nullptr);
        CHECK(MultiPlayer() == nullptr);
    }

    CHECK(MultiPlayer() == nullptr);
}

/// <summary>
/// A message is built over the last one in the buffer: the original wrote only the fields it set, so the others keep the
/// earlier message's bytes, and the header is the new type's.
/// </summary>
TEST_CASE("network: a message built in the buffer keeps the bytes of the fields it doesn't set")
{
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    game.MsgBuffer.fill(0xab);
    auto start = game.StartGuaranteedMessage<MCMPStartScenarioMessage>(MCMPMessageType::StartScenario);
    CHECK_EQ(start.Header, GuaranteedHeader(MCMPMessageType::StartScenario));
    CHECK_EQ(start.PlayerValues[5], static_cast<int32_t>(0xabababab));
    CHECK_EQ(start.MoverFlags[23], 0xab);
    start.PlayerValues[0] = 7;
    game.PutMessage(start);
    CHECK_EQ(ReadLinkupMessage<MCMPStartScenarioMessage>(game.Built(sizeof(start))).PlayerValues[0], 7);
    CHECK_EQ(ReadLinkupMessage<MCMPStartScenarioMessage>(game.Built(sizeof(start))).PlayerValues[1],
             static_cast<int32_t>(0xabababab));
    // Past the layout the buffer is untouched (a mission name goes there).
    CHECK_EQ(game.MsgBuffer[sizeof(start)], 0xab);
    // A plain message sets only its header word.
    game.MsgBuffer.fill(0xab);
    game.StartPlainMessage(MCMPMessageType::MoverUpdate);
    CHECK_EQ(LinkupHeaderOf(game.Built(2)), PlainHeader(MCMPMessageType::MoverUpdate));
    CHECK_EQ(game.MsgBuffer[2], 0xab);
}

/// <summary>
/// A client applies the server's mover update: each rostered mover gets its move chunk, its status chunk with the
/// update's age, and its pilot the id of the order it runs. An update older than the last one is dropped.
/// </summary>
TEST_CASE("network: a client hands each mover its move and status chunks and drops an older update")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    const auto first = std::make_shared<FakeMover>();
    const auto second = std::make_shared<FakeMover>();
    game.AddToMoverRoster(first);
    game.AddToMoverRoster(second);
    CHECK_EQ(second->NetRosterIndex, 1);
    game.MoverUpdateSequence = 4;

    // Update 6: two move chunks, two status chunks, two order ids.
    std::vector<uint8_t> update = Message(MCMPMessageType::MoverUpdate, {6, 0});
    PutWord(update, 0x11111111);
    PutWord(update, 0x22222222);
    PutWord(update, 0x33333333);
    PutWord(update, 0x44444444);
    update.push_back(9);
    update.push_back(12);
    HandleAppMoverUpdate(1, update);
    CHECK_CALLED_WITH(first->MoveChunks, 0x11111111u);
    CHECK_CALLED_WITH(second->MoveChunks, 0x22222222u);
    // Two updates (4 and 5) were missed: the status is two updates old.
    CHECK_CALLED_WITH(first->StatusChunks, 2, 0x33333333u);
    CHECK_CALLED_WITH(second->StatusChunks, 2, 0x44444444u);
    CHECK_EQ(first->FakePilot->LastTacOrderId, 9);
    CHECK_EQ(second->FakePilot->LastTacOrderId, 12);
    CHECK_EQ(int{game.MoverUpdateSequence}, 7);

    // Update 5 arrives late: nothing happens.
    update[2] = 5;
    HandleAppMoverUpdate(1, update);
    CHECK_CALLED(first->MoveChunks, 1);
    CHECK_EQ(int{game.MoverUpdateSequence}, 7);

    // The server sends these; it doesn't apply them, but counts on from them.
    game.IsServer = true;
    update[2] = 8;
    HandleAppMoverUpdate(1, update);
    CHECK_CALLED(first->MoveChunks, 1);
    CHECK_EQ(int{game.MoverUpdateSequence}, 9);
}

/// <summary>
/// A client points each rostered turret at the mover the server's turret update names by roster index; 0xff is no
/// target. Outside a mission with company, the update is ignored.
/// </summary>
TEST_CASE("network: a client aims each turret at the rostered mover the server names")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    const auto target = std::make_shared<FakeMover>();
    game.AddToMoverRoster(target);
    const auto aiming = std::make_shared<MCTurret>();
    const auto idle = std::make_shared<MCTurret>();
    game.AddToTurretRoster(aiming);
    game.AddToTurretRoster(idle);
    CHECK_EQ(idle->NetRosterIndex, 1);
    idle->Target = target;

    HandleAppTurretUpdate(1, Message(MCMPMessageType::TurretUpdate, {0, 0, 0, 0xff}));
    CHECK(LockObject(aiming->Target) == target);
    CHECK(LockObject(idle->Target) == nullptr);
    CHECK_EQ(int{game.TurretUpdateSequence}, 1);

    // Alone in the session (the other player left), the game is no longer synchronised.
    NumLanPlayers = 1;
    HandleAppTurretUpdate(1, Message(MCMPMessageType::TurretUpdate, {1, 0, 0xff, 0}));
    CHECK(LockObject(aiming->Target) == target);
    CHECK_EQ(int{game.TurretUpdateSequence}, 1);
}

/// <summary>The session messages a client keeps: the planning has started, and the scenario's result.</summary>
TEST_CASE("network: the start-planning and end-scenario messages set the game's state")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    game.InMission = false;
    HandleAppStartPlanning(1, Message(MCMPMessageType::StartPlanning, {0, 0, 0, 0, 0, 0}));
    CHECK(game.InLogistics);

    std::vector<uint8_t> end = Message(MCMPMessageType::EndScenario, {0, 0, 0, 0, 0, 0});
    PutWord(end, 2);
    HandleAppEndScenario(1, end);
    CHECK_EQ(game.ScenarioResult, 2);
}

namespace
{
    /// <summary>Hands <paramref name="bytes"/> to the game as a message from player <paramref name="fromID"/>.</summary>
    void Deliver(uint32_t fromID, std::span<const uint8_t> bytes)
    {
        MCFidpMessage msg(0, 0x200);
        msg.FromID = fromID;
        msg.SetMessageBuffer(bytes);
        MultiPlayerApplicationCallback(msg);
    }
}

/// <summary>
/// What runs the game (here the planning's start and the scenario's end) is taken only from the server or the session's
/// host; from any other player it is dropped (issue #25: the original took it from anyone).
/// </summary>
TEST_CASE("network: the server's and host's messages are dropped from anyone else")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    game.InMission = false;
    game.ServerID = 7;
    game.HostID = 8;

    std::vector<uint8_t> end = Message(MCMPMessageType::EndScenario, {0, 0, 0, 0, 0, 0});
    PutWord(end, 3);
    Deliver(9, end);
    CHECK_EQ(game.ScenarioResult, 0);
    Deliver(7, end);
    CHECK_EQ(game.ScenarioResult, 3);
    end[8] = 4;
    Deliver(8, end);
    CHECK_EQ(game.ScenarioResult, 4);

    const std::vector<uint8_t> planning = Message(MCMPMessageType::StartPlanning, {0, 0, 0, 0, 0, 0});
    Deliver(9, planning);
    CHECK(!game.InLogistics);
    Deliver(8, planning);
    CHECK(game.InLogistics);
}

/// <summary>
/// The server's updates name movers, turrets and targets by index, and events by type; a client skips any it doesn't
/// have (issue #25: the original read and wrote past its rosters, or was fatal), and keeps the ones it does.
/// </summary>
TEST_CASE("network: a client skips update entries that name movers, turrets or events it doesn't have")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    const auto mover = std::make_shared<FakeMover>();
    game.AddToMoverRoster(mover);
    const auto turret = std::make_shared<MCTurret>();
    game.AddToTurretRoster(turret);
    turret->Target = mover;

    // A turret aimed at roster index 30 (of one) has no target.
    HandleAppTurretUpdate(1, Message(MCMPMessageType::TurretUpdate, {0, 0, 30}));
    CHECK(LockObject(turret->Target) == nullptr);
    HandleAppTurretUpdate(1, Message(MCMPMessageType::TurretUpdate, {1, 0, 0}));
    CHECK(LockObject(turret->Target) == mover);

    // Weapon fire and critical hits for movers 20 and 21, and turret 40: nobody gets them.
    std::vector<uint8_t> fire = Message(MCMPMessageType::MoverWeaponFireUpdate, {0, 0, 0, 0, 0, 0, 20, 2, 1, 1});
    fire.resize(0x22);
    PutWord(fire, 0x12345678);
    PutWord(fire, 0x12345678);
    HandleAppMoverWeaponFireUpdate(1, fire);
    CHECK_EQ(mover->NumWeaponFireChunks[1], 0);
    HandleAppTurretWeaponFireUpdate(
        1, Message(MCMPMessageType::TurretWeaponFireUpdate, {0, 0, 0, 0, 0, 0, 1, 40 << 2 | 1, 0, 0, 0, 0}));
    CHECK(turret->WeaponFireChunks[1].empty());
    std::vector<uint8_t> critical = Message(MCMPMessageType::MoverCriticalHitUpdate, {0, 0, 0, 0, 0, 0, 100, 1, 1});
    critical.resize(0x3b, 0x11);
    HandleAppMoverCriticalHitUpdate(1, critical);
    CHECK_EQ(mover->NumCriticalHitChunks[1], 0);

    // Weapon hits on roster mover 31 and of target type 3 hit nothing.
    std::vector<uint8_t> hits = Message(MCMPMessageType::WeaponHitUpdate, {0, 0, 0, 0, 0, 0, 2});
    PutWord(hits, 31u << 12 | 4u << 2);
    PutWord(hits, 3u | 4u << 2);
    HandleAppWeaponHitUpdate(1, hits);
    CHECK_EQ(mover->TotalDamageTaken, 0.0f);

    // A world event of a type the game doesn't have, and a kill of kind 7 (the pilot counts six kinds and the
    // elementals), change nothing.
    std::vector<uint8_t> world = Message(MCMPMessageType::WorldStateUpdate, {0, 0, 0, 0, 0, 0, 2, 0});
    PutWord(world, 12);
    PutWord(world, MCWorldStateChunk::PilotKillStat | 7u << 4);
    HandleAppWorldStateUpdate(1, world);

    for (const auto& kills : mover->FakePilot->NumKilled)
    {
        CHECK_EQ(kills[1], 0);
    }

    // The mover the server does have still gets its fire.
    fire[8] = 0;
    fire[9] = 1;
    HandleAppMoverWeaponFireUpdate(1, fire);
    CHECK_EQ(mover->NumWeaponFireChunks[1], 1);
}

/// <summary>
/// A critical hit the server sends names a body location and critical space; one on an empty space (item 0xff) or a
/// location the mech doesn't have is skipped (issue #25: the original hit inventory item -1).
/// </summary>
TEST_CASE("network: a critical hit on an empty critical space hits no item")
{
    ClientGame client;
    const auto mech = std::make_shared<FakeMover>();
    mech->Body.resize(1);
    mech->Body[0].CriticalSpaces.resize(2);
    mech->Body[0].CriticalSpaces[0].InventoryID = 0xff;
    mech->Body[0].CriticalSpaces[1].InventoryID = 3;
    const std::array<uint8_t, 4> chunks{0x00, 0x01, 0x05, 0x70};
    mech->AddCriticalHitChunks(1, chunks);
    CHECK_EQ(mech->NumCriticalHitChunks[1], 4);
    mech->UpdateCriticalHitChunks(1);
    CHECK_EQ(mech->NumCriticalHitChunks[1], 0);
    CHECK(mech->Inventory.empty());
    CHECK_EQ(mech->Body[0].DamageState, 0);
}

/// <summary>
/// A mech the host takes as salvage in a co-op campaign loses its sensor (its pilot was killed in the
/// head or ejected): the item is destroyed and the critical spaces it sits in read as hit, which is what the salvage
/// list and the salvaged mech's profile go by. Nothing else is touched.
/// </summary>
TEST_CASE("salvage: a mech taken as salvage has its sensor destroyed, in the item and in its slots")
{
    const std::vector<MCMasterComponent> savedComponents = MasterComponentList;
    MasterComponentList.assign(2, MCMasterComponent{});
    MasterComponentList[0].Form = MCComponentForm::WeaponEnergy;
    MasterComponentList[0].Health = 3;
    MasterComponentList[1].Form = MCComponentForm::Sensor;
    MasterComponentList[1].Health = 2;

    {
        ClientGame client;
        const auto mech = std::make_shared<FakeMover>();
        mech->Inventory.resize(2);
        mech->Inventory[0].MasterID = 0;
        mech->Inventory[0].Health = 3;
        mech->Inventory[1].MasterID = 1;
        mech->Inventory[1].Health = 2;
        mech->Sensor = 1;
        mech->Body.resize(2);
        mech->Body[0].CriticalSpaces.resize(2);
        mech->Body[0].CriticalSpaces[0].InventoryID = 0xff;
        mech->Body[0].CriticalSpaces[1].InventoryID = 1;
        mech->Body[1].CriticalSpaces.resize(1);
        mech->Body[1].CriticalSpaces[0].InventoryID = 0;

        CHECK(mech->DestroySensorAsSalvage());
        CHECK_EQ(mech->Inventory[1].Health, 0);
        CHECK_EQ(mech->Body[0].CriticalSpaces[1].Hit, 1);

        // The weapon, its slot and the empty slot are as they were.
        CHECK_EQ(mech->Inventory[0].Health, 3);
        CHECK_EQ(mech->Body[1].CriticalSpaces[0].Hit, 0);
        CHECK_EQ(mech->Body[0].CriticalSpaces[0].Hit, 0);

        // Already destroyed, or no sensor at all: nothing to do.
        CHECK(!mech->DestroySensorAsSalvage());
        mech->Sensor = 0xff;
        CHECK(!mech->DestroySensorAsSalvage());
    }

    MasterComponentList = savedComponents;
}

/// <summary>
/// A co-op guest wakes its copy of a mech the host powered up, read from the host's status chunks: parked (shut down)
/// and then standing or moving. In MIS0401 the host woke the Masakari when the APC reached it, and the
/// guest's own copy of the script never did.
/// </summary>
TEST_CASE("co-op wake-up: a guest wakes its copy when the host's goes from parked to standing or moving")
{
    using namespace MCNetBodyState;
    const auto parked = static_cast<int32_t>(Parked);

    // Powered up on the host: parked, then on its feet.
    CHECK(MCNetHostPoweredUp(parked, Standing));
    CHECK(MCNetHostPoweredUp(parked, Moving));

    // An authored inactive mech at the start: no chunk yet, or standing (or moving) before it parks.
    CHECK(!MCNetHostPoweredUp(-1, Standing));
    CHECK(!MCNetHostPoweredUp(-1, Moving));
    CHECK(!MCNetHostPoweredUp(-1, Parked));
    CHECK(!MCNetHostPoweredUp(static_cast<int32_t>(Standing), Parked));
    CHECK(!MCNetHostPoweredUp(static_cast<int32_t>(Moving), Parked));

    // Still parked, or a mech that was already up: nothing new.
    CHECK(!MCNetHostPoweredUp(parked, Parked));
    CHECK(!MCNetHostPoweredUp(static_cast<int32_t>(Standing), Moving));
    CHECK(!MCNetHostPoweredUp(static_cast<int32_t>(Moving), Standing));

    // Falls are not power-ups.
    CHECK(!MCNetHostPoweredUp(parked, FallenForward));
    CHECK(!MCNetHostPoweredUp(parked, GettingUp));
    CHECK(!MCNetHostPoweredUp(static_cast<int32_t>(FallenBackward), Standing));
}

/// <summary>
/// The host of a co-op campaign says a mech on the ground is getting up from the moment it is told to, not once it
/// stands: the original sent "fallen" until the stand-up had played out, and a guest's copy began its own after it.
/// </summary>
TEST_CASE("co-op falls: the host reports a mech on the ground as getting up as soon as it starts to")
{
    using namespace MCNetBodyState;

    // Lying there with nothing to do: fallen, as before.
    CHECK_EQ(MCNetBodyStateToSend(FallenForward, 7, -1), FallenForward);
    CHECK_EQ(MCNetBodyStateToSend(FallenBackward, 8, -1), FallenBackward);

    // Told to stand, walk or run: getting up, whichever way it lies.
    CHECK_EQ(MCNetBodyStateToSend(FallenForward, 7, 1), GettingUp);
    CHECK_EQ(MCNetBodyStateToSend(FallenBackward, 8, 2), GettingUp);
    CHECK_EQ(MCNetBodyStateToSend(FallenBackward, 8, 3), GettingUp);

    // Told to lie the other way, or still on its way down (its state is not on the ground yet): fallen.
    CHECK_EQ(MCNetBodyStateToSend(FallenBackward, 8, 7), FallenBackward);
    CHECK_EQ(MCNetBodyStateToSend(FallenForward, 2, 7), FallenForward);

    // A mech on its feet, or shut down, is sent as it reads.
    CHECK_EQ(MCNetBodyStateToSend(Standing, 1, -1), Standing);
    CHECK_EQ(MCNetBodyStateToSend(Moving, 2, 3), Moving);
    CHECK_EQ(MCNetBodyStateToSend(Parked, 0, -1), Parked);

    // The new state fits the chunk's three bits and survives the packing.
    MCStatusChunk chunk;
    chunk.BodyState = GettingUp;
    chunk.Pack();
    MCStatusChunk unpacked;
    unpacked.Data = chunk.Data;
    unpacked.Unpack();
    CHECK_EQ(unpacked.BodyState, GettingUp);
}

/// <summary>
/// A guest's copy of a mech goes down when the host's is on the ground and gets up when the host's starts to, wherever
/// the copy is on its path (the original took both only at the end of a path, so a mech knocked down while it walked
/// or stood never fell on a guest). While it is down, or on its way down or up, its path waits.
/// </summary>
TEST_CASE("co-op falls: a guest's copy goes down with the host's and gets up with it")
{
    using namespace MCNetBodyState;
    using enum MCNetFallAction;

    // The host's is on the ground.
    for (const uint32_t host : {FallenBackward, FallenForward})
    {
        // Walking, running or standing here: down it goes.
        CHECK(MCNetFallActionFor(host, 1, -1) == Fall);
        CHECK(MCNetFallActionFor(host, 2, -1) == Fall);
        CHECK(MCNetFallActionFor(host, 3, 2) == Fall);
        // Already down, on its way down, or still getting up from an earlier fall: wait.
        CHECK(MCNetFallActionFor(host, 7, -1) == Hold);
        CHECK(MCNetFallActionFor(host, 8, -1) == Hold);
        CHECK(MCNetFallActionFor(host, 2, 8) == Hold);
        CHECK(MCNetFallActionFor(host, 7, 1) == Hold);
    }

    // The host's is getting up: so does this one, once; while it rises, wait; on its feet, nothing.
    CHECK(MCNetFallActionFor(GettingUp, 7, -1) == Rise);
    CHECK(MCNetFallActionFor(GettingUp, 8, -1) == Rise);
    CHECK(MCNetFallActionFor(GettingUp, 8, 1) == Hold);
    CHECK(MCNetFallActionFor(GettingUp, 1, -1) == None);

    // The host's is up already (this one fell behind): get up at once.
    for (const uint32_t host : {Moving, Standing, Parked})
    {
        CHECK(MCNetFallActionFor(host, 7, -1) == Rise);
        CHECK(MCNetFallActionFor(host, 8, 2) == Hold);
        // Still on its way down: let it land, then it rises.
        CHECK(MCNetFallActionFor(host, 2, 7) == Hold);
    }

    // Both on their feet: the path is followed as ever, a jump included.
    CHECK(MCNetFallActionFor(Moving, 2, -1) == None);
    CHECK(MCNetFallActionFor(Moving, 2, 3) == None);
    CHECK(MCNetFallActionFor(Standing, 1, 6) == None);
    CHECK(MCNetFallActionFor(Parked, 0, -1) == None);
}

/// <summary>
/// A player checks in only for itself: a check-in naming a check-in id the sender doesn't have is dropped (issue #25:
/// the original wrote any id 0-5, or past the table, into the server's check-in list).
/// </summary>
TEST_CASE("network: a check-in for another player is dropped")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    game.IsServer = true;
    game.InMission = false;
    std::vector<uint8_t> checkIn = Message(MCMPMessageType::PlayerCheckIn, {0, 0, 0, 0, 0, 0, 1, 0});
    HandleAppPlayerCheckIn(5, checkIn);
    checkIn[8] = 0x7f;
    HandleAppPlayerCheckIn(5, checkIn);
    CHECK(std::ranges::all_of(game.PlayerCheckedIn, [](int32_t id) { return id == 0; }));
}
