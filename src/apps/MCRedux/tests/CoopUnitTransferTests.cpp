#include "stdafx.h"
#include "MCTest.h"
#include "fakes/MCLoopbackTransport.h"
#include "gui/MCHardwareCursor.h"
#include "iface/MCMechBar.h"
#include "iface/MCTacticalInterface.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCFidpSession.h"
#include "linkup/MCSessionManager.h"
#include "main/MCGameContext.h"
#include "mission/MCScenario.h"
#include "network/MCCoopUnitTransfer.h"
#include "network/MCMultiPlayer.h"
#include "network/MCMultiPlayerMessages.h"
#include "object/MCBattleMech.h"
#include "object/MCCommander.h"
#include "object/MCForces.h"
#include "object/MCMoverGroup.h"

// Handing the command of a unit from one co-op player to another during a mission: the host's choice of the slot and
// lance the unit takes, the refusals, and the wire messages.

namespace
{
    using MCCoopUnitTransfer::SlotState;

    /// <summary>A player's slots with the first <paramref name="used"/> held by units.</summary>
    std::array<SlotState, MCCoopUnitTransfer::SlotCount> SlotsWithFirstUsed(int32_t used)
    {
        std::array<SlotState, MCCoopUnitTransfer::SlotCount> slots{};

        for (int32_t slot = 0; slot < used; ++slot)
        {
            slots[static_cast<size_t>(slot)].Occupied = true;
        }

        return slots;
    }
}

TEST_CASE("co-op unit transfer takes the highest free slot, clear of the low ones the mission loaded")
{
    // Four own units and a rescue hold slots 0-4; a unit arriving takes the top of the 24.
    auto slots = SlotsWithFirstUsed(5);
    CHECK_EQ(MCCoopUnitTransfer::PickSlot(slots, 1000), 23);

    // Each arrival that follows takes the next one down.
    slots[23].Occupied = true;
    CHECK_EQ(MCCoopUnitTransfer::PickSlot(slots, 1000), 22);
    slots[22].Occupied = true;
    slots[21].Occupied = true;
    CHECK_EQ(MCCoopUnitTransfer::PickSlot(slots, 1000), 20);

    // A full table has none.
    CHECK_EQ(MCCoopUnitTransfer::PickSlot(SlotsWithFirstUsed(MCCoopUnitTransfer::SlotCount), 1000), -1);
}

TEST_CASE("co-op unit transfer does not reuse a slot it freed until an order in flight has had time to arrive")
{
    auto slots = SlotsWithFirstUsed(5);

    // Slot 23 was freed at 5000 ms: slot 22 is taken meanwhile, then 23 again after the delay.
    slots[23].Freed = true;
    slots[23].FreedAtMs = 5000;
    CHECK_EQ(MCCoopUnitTransfer::PickSlot(slots, 5000), 22);
    CHECK_EQ(MCCoopUnitTransfer::PickSlot(slots, 5000 + MCCoopUnitTransfer::SlotReuseDelayMs - 1), 22);
    CHECK_EQ(MCCoopUnitTransfer::PickSlot(slots, 5000 + MCCoopUnitTransfer::SlotReuseDelayMs), 23);

    // The clock wrapping round does not free it early or hold it forever.
    slots[23].FreedAtMs = 0xffffff00u;
    CHECK_EQ(MCCoopUnitTransfer::PickSlot(slots, 0x00000010u), 22);
    CHECK_EQ(MCCoopUnitTransfer::PickSlot(slots, 0xffffff00u + MCCoopUnitTransfer::SlotReuseDelayMs), 23);

    // A slot a unit holds is never free, freed once or not.
    slots[23].Occupied = true;
    CHECK_EQ(MCCoopUnitTransfer::PickSlot(slots, 0xffffff00u + MCCoopUnitTransfer::SlotReuseDelayMs), 22);
}

TEST_CASE("co-op unit transfer joins a lance that has units and room, else the first empty one")
{
    using Lances = std::array<int32_t, MCCoopUnitTransfer::LanceCount>;

    // A player with a lance of four takes the unit into it.
    CHECK_EQ(MCCoopUnitTransfer::PickLance(Lances{4, 0, 0, 0}), 0);
    CHECK_EQ(MCCoopUnitTransfer::PickLance(Lances{0, 3, 0, 0}), 1);

    // A player who lost every unit gets the first lance.
    CHECK_EQ(MCCoopUnitTransfer::PickLance(Lances{0, 0, 0, 0}), 0);

    // The tactical bar shows twelve units at most, whichever lances hold them.
    CHECK_EQ(MCCoopUnitTransfer::PickLance(Lances{4, 4, 4, 0}), -1);
    CHECK_EQ(MCCoopUnitTransfer::PickLance(Lances{11, 0, 0, 0}), 0);
    CHECK_EQ(MCCoopUnitTransfer::PickLance(Lances{12, 0, 0, 0}), -1);

    // A full lance is skipped for one with room.
    CHECK_EQ(MCCoopUnitTransfer::PickLance(Lances{0, 4, 0, 0}), 1);
}

TEST_CASE("co-op unit transfer refuses a player to themselves, an absent player and numbers out of range")
{
    constexpr int32_t players = 6;
    CHECK(MCCoopUnitTransfer::PlayersRefusal(1, 2, players, true) == nullptr);
    CHECK(MCCoopUnitTransfer::PlayersRefusal(1, 1, players, true) != nullptr);
    CHECK(MCCoopUnitTransfer::PlayersRefusal(1, 2, players, false) != nullptr);
    CHECK(MCCoopUnitTransfer::PlayersRefusal(-1, 2, players, true) != nullptr);
    CHECK(MCCoopUnitTransfer::PlayersRefusal(1, players, players, true) != nullptr);
    CHECK(MCCoopUnitTransfer::PlayersRefusal(players, 1, players, true) != nullptr);
}

TEST_CASE("co-op unit transfer messages keep their values on the wire")
{
    MCMPCampaignUnitTransferCommitMessage sent{};
    sent.MissionInstance = 9;
    sent.Sequence = 3;
    sent.RosterIndex = 41;
    sent.FromPlayer = 1;
    sent.FromSlot = 2;
    sent.ToPlayer = 0;
    sent.ToSlot = 23;
    sent.ToGroup = 2;
    sent.Reason = static_cast<uint8_t>(MCCampaignUnitTransferReason::Departed);

    std::array<uint8_t, sizeof(sent)> wire{};
    std::memcpy(wire.data(), &sent, sizeof(sent));
    MCMPCampaignUnitTransferCommitMessage received{};
    std::memcpy(&received, wire.data(), sizeof(received));
    CHECK_EQ(received.MissionInstance, 9u);
    CHECK_EQ(received.Sequence, 3u);
    CHECK_EQ(received.RosterIndex, 41);
    CHECK_EQ(received.FromPlayer, 1);
    CHECK_EQ(received.FromSlot, 2);
    CHECK_EQ(received.ToPlayer, 0);
    CHECK_EQ(received.ToSlot, 23);
    CHECK_EQ(received.ToGroup, 2);
    CHECK_EQ(received.Reason, static_cast<uint8_t>(MCCampaignUnitTransferReason::Departed));

    MCMPCampaignUnitTransferRequestMessage request{};
    request.MissionInstance = 9;
    request.CheckInId = 2;
    request.FromSlot = 3;
    request.ToPlayer = 1;
    std::array<uint8_t, sizeof(request)> requestWire{};
    std::memcpy(requestWire.data(), &request, sizeof(request));
    MCMPCampaignUnitTransferRequestMessage requestReceived{};
    std::memcpy(&requestReceived, requestWire.data(), sizeof(requestReceived));
    CHECK_EQ(requestReceived.MissionInstance, 9u);
    CHECK_EQ(requestReceived.CheckInId, 2);
    CHECK_EQ(requestReceived.FromSlot, 3);
    CHECK_EQ(requestReceived.ToPlayer, 1);
}

namespace
{
    constexpr uint32_t OwnerId = 41;
    constexpr uint32_t FriendId = 42;
    constexpr int32_t OwnerPlayer = 1;
    constexpr int32_t FriendPlayer = 2;

    /// <summary>
    /// The host of a three-player co-op mission with two guests: the owner (player 1) commands two mechs, the friend
    /// (player 2) none.
    /// </summary>
    struct TransferHost
    {
        TransferHost()
        {
            Scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
            Scope.Context().SetScenario(std::make_unique<MCScenario>());
            Scope.Context().SetForces(std::make_unique<MCForces>(false));
            Scope.Context().Forces().MakeCommanders(3);
            Scope.Context().SetTacticalInterface(std::make_shared<MCTacticalInterface>());
            Scope.Context().TacticalInterface()->MechBar = std::make_shared<MCMechBar>();
            Scope.Context().SetMultiPlayer(std::make_shared<MCMultiPlayer>());
            Game = Scope.Context().MultiPlayer();
            REQUIRE_EQ(Game->Start(), 0);
            Game->SessionManager->ConnectTcp("127.0.0.1:28899");
            MCFidpSession session(MultiPlayerAppGuid);
            session.SetName("unit transfer test");
            REQUIRE_EQ(Game->SessionManager->HostSession(session, "Host"), 0);
            Game->IsServer = true;
            Game->IsHost = true;
            Game->CooperativeCampaign = true;
            Game->InMission = true;
            Game->ActiveCampaignMissionInstance = 5;
            Game->CheckInId = 0;

            auto owner = std::make_shared<MCFidpPlayer>(OwnerId, DPNAME{std::string("Owner"), std::nullopt}, 0);
            owner->PlayerNumber = OwnerPlayer;
            Game->SessionManager->Players.push_back(owner);
            auto friendPlayer = std::make_shared<MCFidpPlayer>(FriendId, DPNAME{std::string("Friend"), std::nullopt}, 0);
            friendPlayer->PlayerNumber = FriendPlayer;
            Game->SessionManager->Players.push_back(friendPlayer);

            // The owner's two mechs sit in its first two slots and its first lance, the first one leading it.
            const std::shared_ptr<MCMoverGroup> lance = CommanderById(OwnerPlayer)->GetGroup(0);

            for (size_t index = 0; index < Mechs.size(); ++index)
            {
                Mechs[index] = std::make_shared<MCBattleMech>();
                Mechs[index]->PartId = 1001 + static_cast<int32_t>(index);
                Mechs[index]->SetExists(1);
                Mechs[index]->SetCommanderId(OwnerPlayer);
                Mechs[index]->NetOwnerID = OwnerId;
                Game->AddToMoverRoster(Mechs[index]);
                Game->AddToPlayerMoverRoster(OwnerPlayer, Mechs[index]);
                lance->Add(Mechs[index]);
            }

            lance->SetPoint(Mechs[0]);
        }

        /// <summary>The unit in <paramref name="player"/>'s slot <paramref name="slot"/>.</summary>
        std::shared_ptr<MCMover> Unit(int32_t player, int32_t slot) const
        {
            return LockObject(Game->PlayerMoverRoster[static_cast<size_t>(player)][static_cast<size_t>(slot)]);
        }

        MCTestContextScope Scope;
        std::shared_ptr<MCMultiPlayer> Game;
        std::array<std::shared_ptr<MCBattleMech>, 2> Mechs;
    };
}

TEST_CASE("co-op unit transfer on the host moves the unit's tables, owner and lance and keeps its commander")
{
    TransferHost host;
    MCMultiPlayer& game = *host.Game;
    const std::shared_ptr<MCBattleMech> pointMech = host.Mechs[0];
    const std::shared_ptr<MCBattleMech> otherMech = host.Mechs[1];
    REQUIRE(host.Unit(OwnerPlayer, 0) == pointMech);
    REQUIRE(host.Unit(OwnerPlayer, 1) == otherMech);

    // The owner's lance leader is handed to the friend, who has no units: it takes the top slot and the first lance.
    const std::string refusal =
        game.HostTransferCampaignUnit(OwnerPlayer, 0, FriendPlayer, MCCampaignUnitTransferReason::Departed);
    CHECK_EQ(refusal, std::string());
    CHECK(host.Unit(OwnerPlayer, 0) == nullptr);
    CHECK(host.Unit(OwnerPlayer, 1) == otherMech);
    CHECK(host.Unit(FriendPlayer, MCCoopUnitTransfer::SlotCount - 1) == pointMech);
    CHECK_EQ(pointMech->NetOwnerID, FriendId);
    CHECK_EQ(pointMech->NetName, std::string("Friend"));
    CHECK_EQ(pointMech->GetCommanderId(), OwnerPlayer);
    CHECK(pointMech->Group.lock() == CommanderById(FriendPlayer)->GetGroup(0));
    CHECK(CommanderById(FriendPlayer)->GetGroup(0)->GetPoint() == pointMech);
    CHECK_EQ(game.CampaignUnitTransferSequence, 1u);
    CHECK(game.CampaignTradedParts.contains(pointMech->PartId));

    // Losing its leader did not disband the owner's lance: the other mech leads it now.
    CHECK(otherMech->Group.lock() == CommanderById(OwnerPlayer)->GetGroup(0));
    CHECK(CommanderById(OwnerPlayer)->GetGroup(0)->GetPoint() == otherMech);
    CHECK_EQ(CommanderById(OwnerPlayer)->GetGroup(0)->NumMovers(), 1);

    // The second unit takes the next slot down.
    CHECK_EQ(game.HostTransferCampaignUnit(OwnerPlayer, 1, FriendPlayer, MCCampaignUnitTransferReason::Departed),
             std::string());
    CHECK(host.Unit(FriendPlayer, MCCoopUnitTransfer::SlotCount - 2) == otherMech);
    CHECK_EQ(CommanderById(FriendPlayer)->GetGroup(0)->NumMovers(), 2);
    CHECK_EQ(CommanderById(OwnerPlayer)->GetGroup(0)->NumMovers(), 0);

    // Handed back to its commander, a unit is no longer a traded one; the other still is.
    CHECK_EQ(game.HostTransferCampaignUnit(FriendPlayer, MCCoopUnitTransfer::SlotCount - 1, OwnerPlayer,
                                           MCCampaignUnitTransferReason::Departed),
             std::string());
    CHECK(!game.CampaignTradedParts.contains(pointMech->PartId));
    CHECK(game.CampaignTradedParts.contains(otherMech->PartId));

    // It took the owner's top free slot; slot 0, where it began, is free but not taken first.
    CHECK(host.Unit(OwnerPlayer, MCCoopUnitTransfer::SlotCount - 1) == pointMech);
    CHECK(host.Unit(OwnerPlayer, 0) == nullptr);
}

TEST_CASE("co-op unit transfer on the host refuses what it cannot do and changes nothing")
{
    TransferHost host;
    MCMultiPlayer& game = *host.Game;
    const auto given = MCCampaignUnitTransferReason::Given;
    const auto departed = MCCampaignUnitTransferReason::Departed;

    // A gift needs a running mission; this one has not started.
    CHECK(!game.HostTransferCampaignUnit(OwnerPlayer, 0, FriendPlayer, given).empty());
    // To oneself, to a player who is not there, from an empty slot or one out of range.
    CHECK(!game.HostTransferCampaignUnit(OwnerPlayer, 0, OwnerPlayer, departed).empty());
    CHECK(!game.HostTransferCampaignUnit(OwnerPlayer, 0, 4, departed).empty());
    CHECK(!game.HostTransferCampaignUnit(OwnerPlayer, 5, FriendPlayer, departed).empty());
    CHECK(!game.HostTransferCampaignUnit(OwnerPlayer, -1, FriendPlayer, departed).empty());
    CHECK(!game.HostTransferCampaignUnit(OwnerPlayer, MCMultiPlayer::MaxLocalMovers, FriendPlayer, departed).empty());
    // To a player who has left.
    game.CampaignDepartedPlayers.insert(FriendId);
    CHECK(!game.HostTransferCampaignUnit(OwnerPlayer, 0, FriendPlayer, departed).empty());

    CHECK(host.Unit(OwnerPlayer, 0) == host.Mechs[0]);
    CHECK(host.Unit(OwnerPlayer, 1) == host.Mechs[1]);
    CHECK_EQ(host.Mechs[0]->NetOwnerID, OwnerId);
    CHECK_EQ(game.CampaignUnitTransferSequence, 0u);
    CHECK(game.CampaignTradedParts.empty());

    // A guest does not decide transfers.
    game.CampaignDepartedPlayers.clear();
    game.IsServer = false;
    CHECK(!game.HostTransferCampaignUnit(OwnerPlayer, 0, FriendPlayer, departed).empty());
}

TEST_CASE("co-op unit hand-over is armed by Ctrl+Alt+F and put away by the same key")
{
    TransferHost host;
    const std::shared_ptr<MCTacticalInterface> iface = host.Scope.Context().TacticalInterface();
    REQUIRE(iface != nullptr);
    CHECK_EQ(iface->HandOverArmed, -1);

    // Arming for a player in the game; the same key again disarms; another key moves the arming to its player.
    CHECK(iface->ToggleHandOverArm(OwnerPlayer));
    CHECK_EQ(iface->HandOverArmed, OwnerPlayer);
    CHECK(iface->ToggleHandOverArm(OwnerPlayer));
    CHECK_EQ(iface->HandOverArmed, -1);
    CHECK(iface->ToggleHandOverArm(OwnerPlayer));
    CHECK(iface->ToggleHandOverArm(FriendPlayer));
    CHECK_EQ(iface->HandOverArmed, FriendPlayer);

    // Outside a running co-op mission the key is not the interface's business.
    host.Game->InMission = false;
    CHECK(!iface->ToggleHandOverArm(OwnerPlayer));
    CHECK_EQ(iface->HandOverArmed, FriendPlayer);
    host.Game->InMission = true;
    host.Game->CooperativeCampaign = false;
    CHECK(!iface->ToggleHandOverArm(OwnerPlayer));
}

TEST_CASE("co-op unit hand-over cursor is a star with its hot spot in the middle")
{
    constexpr uint8_t fill = 200;
    constexpr uint8_t outline = 30;
    const MCCursorImage star = MCStarCursorImage(fill, outline);
    REQUIRE_EQ(star.Width, 27);
    REQUIRE_EQ(star.Height, 27);
    CHECK_EQ(star.HotX, 13);
    CHECK_EQ(star.HotY, 13);
    REQUIRE_EQ(star.Pixels.size(), static_cast<size_t>(27 * 27));
    REQUIRE_EQ(star.Opaque.size(), static_cast<size_t>(27 * 27));

    const auto at = [&star](int32_t x, int32_t y) { return static_cast<size_t>(y * star.Width + x); };

    // The middle and the upper point are star; the corners show nothing.
    CHECK_EQ(star.Opaque[at(13, 13)], 1);
    CHECK_EQ(star.Pixels[at(13, 13)], fill);
    CHECK_EQ(star.Opaque[at(13, 4)], 1);
    CHECK_EQ(star.Pixels[at(13, 4)], fill);
    CHECK_EQ(star.Opaque[at(0, 0)], 0);
    CHECK_EQ(star.Opaque[at(26, 26)], 0);

    // A star-sized fill with a ring of the other colour around it, and the notches between the points are empty.
    const auto fills = std::ranges::count_if(std::views::iota(size_t{0}, star.Pixels.size()), [&](size_t i)
                                             { return star.Opaque[i] != 0 && star.Pixels[i] == fill; });
    const auto ring = std::ranges::count_if(std::views::iota(size_t{0}, star.Pixels.size()), [&](size_t i)
                                            { return star.Opaque[i] != 0 && star.Pixels[i] == outline; });
    CHECK(fills > 120 && fills < 200);
    CHECK(ring > 60 && ring < 160);
    CHECK_EQ(star.Opaque[at(20, 6)], 0);
    CHECK(MCHandOverCursorShape > 100 && MCHandOverCursorShape + 2 < 128);
}

TEST_CASE("co-op unit hand-over star carries the player's number in the middle")
{
    constexpr uint8_t fill = 200;
    constexpr uint8_t outline = 30;
    constexpr uint8_t digit = 250;
    const auto at = [](int32_t x, int32_t y) { return static_cast<size_t>(y * 27 + x); };

    // The number is three pixels wide and five tall around the hot spot (13, 13), drawn over the star's fill.
    const std::array<MCCursorImage, 3> stars = {MCStarCursorImage(fill, outline, digit, 1),
                                                MCStarCursorImage(fill, outline, digit, 2),
                                                MCStarCursorImage(fill, outline, digit, 3)};

    // 1: a stem down the middle with a flag at the top left and a foot.
    CHECK_EQ(stars[0].Pixels[at(13, 11)], digit);
    CHECK_EQ(stars[0].Pixels[at(12, 12)], digit);
    CHECK_EQ(stars[0].Pixels[at(13, 13)], digit);
    CHECK_EQ(stars[0].Pixels[at(12, 15)], digit);
    CHECK_EQ(stars[0].Pixels[at(14, 15)], digit);
    CHECK_EQ(stars[0].Pixels[at(14, 11)], fill);
    CHECK_EQ(stars[0].Pixels[at(12, 13)], fill);

    // 2: a bar at the top, middle and bottom, joined on the right above and on the left below.
    CHECK_EQ(stars[1].Pixels[at(12, 11)], digit);
    CHECK_EQ(stars[1].Pixels[at(14, 12)], digit);
    CHECK_EQ(stars[1].Pixels[at(13, 13)], digit);
    CHECK_EQ(stars[1].Pixels[at(12, 14)], digit);
    CHECK_EQ(stars[1].Pixels[at(14, 15)], digit);
    CHECK_EQ(stars[1].Pixels[at(12, 12)], fill);
    CHECK_EQ(stars[1].Pixels[at(14, 14)], fill);

    // 3: the same bars joined on the right all the way down.
    CHECK_EQ(stars[2].Pixels[at(14, 12)], digit);
    CHECK_EQ(stars[2].Pixels[at(14, 14)], digit);
    CHECK_EQ(stars[2].Pixels[at(12, 14)], fill);

    // No number without a digit, and the star stays a star: the number does not leave it.
    CHECK_EQ(MCStarCursorImage(fill, outline, digit, 0).Pixels[at(13, 13)], fill);
    CHECK_EQ(MCStarCursorImage(fill, outline, digit, 4).Pixels[at(13, 13)], fill);

    for (const MCCursorImage& star : stars)
    {
        CHECK_EQ(star.Opaque[at(13, 13)], 1);
        CHECK_EQ(star.Opaque[at(0, 0)], 0);
    }
}

TEST_CASE("co-op unit transfer by the host takes every unit of a player who left")
{
    TransferHost host;
    MCMultiPlayer& game = *host.Game;
    // This test looks at the tables only, so the host is player 2 here and not this machine's own player: this machine
    // then has no tactical bar to change (the test has no GUI to draw one on).
    const int32_t hostPlayer = FriendPlayer;
    game.CampaignDepartedPlayers.insert(OwnerId);

    game.TakeOverDepartedCampaignUnits(OwnerPlayer, hostPlayer);

    CHECK(host.Unit(OwnerPlayer, 0) == nullptr);
    CHECK(host.Unit(OwnerPlayer, 1) == nullptr);
    CHECK(host.Unit(hostPlayer, MCCoopUnitTransfer::SlotCount - 1) != nullptr);
    CHECK(host.Unit(hostPlayer, MCCoopUnitTransfer::SlotCount - 2) != nullptr);
    CHECK_EQ(game.CampaignUnitTransferSequence, 2u);
    CHECK(game.CampaignTradedParts.contains(host.Mechs[0]->PartId));
    CHECK(game.CampaignTradedParts.contains(host.Mechs[1]->PartId));
}

TEST_CASE("co-op unit transfer at mission start takes the units of a player who is no longer in the session")
{
    TransferHost host;
    MCMultiPlayer& game = *host.Game;
    // As above, the host is player 2 here, so this machine has no tactical bar to change.
    const int32_t hostPlayer = FriendPlayer;

    // Everyone who has units is there: nothing is taken.
    game.TakeOverAbsentCampaignPlayersUnits(hostPlayer);
    CHECK(host.Unit(OwnerPlayer, 0) == host.Mechs[0]);
    CHECK(host.Unit(OwnerPlayer, 1) == host.Mechs[1]);
    CHECK_EQ(game.CampaignUnitTransferSequence, 0u);

    // The owner dropped while the mission loaded. No mission instance was running then, so nothing handed its units
    // over, and by the start it is off the session's player list.
    std::erase_if(game.SessionManager->Players, [](const auto& player) { return player->Id == OwnerId; });
    REQUIRE(game.SessionManager->GetPlayerNumber(OwnerPlayer) == nullptr);
    game.TakeOverAbsentCampaignPlayersUnits(hostPlayer);

    CHECK(host.Unit(OwnerPlayer, 0) == nullptr);
    CHECK(host.Unit(OwnerPlayer, 1) == nullptr);
    CHECK(host.Unit(hostPlayer, MCCoopUnitTransfer::SlotCount - 1) != nullptr);
    CHECK(host.Unit(hostPlayer, MCCoopUnitTransfer::SlotCount - 2) != nullptr);
    CHECK_EQ(host.Mechs[0]->NetOwnerID, FriendId);
    CHECK_EQ(host.Mechs[1]->NetOwnerID, FriendId);
    CHECK_EQ(game.CampaignUnitTransferSequence, 2u);

    // The units still belong to the owner for the results and the campaign, and count as traded.
    CHECK_EQ(host.Mechs[0]->GetCommanderId(), OwnerPlayer);
    CHECK(game.CampaignTradedParts.contains(host.Mechs[0]->PartId));
    CHECK(game.CampaignTradedParts.contains(host.Mechs[1]->PartId));

    // A second look finds nothing left to take.
    game.TakeOverAbsentCampaignPlayersUnits(hostPlayer);
    CHECK_EQ(game.CampaignUnitTransferSequence, 2u);
}

TEST_CASE("co-op unit transfer at mission start takes the units of a player who left or lost its number")
{
    // A player the host knows has left (it is still on the list while its leaving is handled).
    {
        TransferHost host;
        host.Game->CampaignDepartedPlayers.insert(OwnerId);
        host.Game->TakeOverAbsentCampaignPlayersUnits(FriendPlayer);
        CHECK(host.Unit(OwnerPlayer, 0) == nullptr);
        CHECK(host.Unit(OwnerPlayer, 1) == nullptr);
        CHECK_EQ(host.Game->CampaignUnitTransferSequence, 2u);
    }

    // A player the session layer removed from the game: still listed, no longer numbered.
    {
        TransferHost host;
        host.Game->SessionManager->GetPlayerNumber(OwnerPlayer)->HasPlayerNumber = false;
        host.Game->TakeOverAbsentCampaignPlayersUnits(FriendPlayer);
        CHECK(host.Unit(OwnerPlayer, 0) == nullptr);
        CHECK(host.Unit(OwnerPlayer, 1) == nullptr);
        CHECK_EQ(host.Game->CampaignUnitTransferSequence, 2u);
    }

    // Not the host's job on a guest, and not before a mission instance has begun.
    {
        TransferHost host;
        host.Game->CampaignDepartedPlayers.insert(OwnerId);
        host.Game->IsServer = false;
        host.Game->TakeOverAbsentCampaignPlayersUnits(FriendPlayer);
        host.Game->IsServer = true;
        host.Game->ActiveCampaignMissionInstance = 0;
        host.Game->TakeOverAbsentCampaignPlayersUnits(FriendPlayer);
        CHECK(host.Unit(OwnerPlayer, 0) == host.Mechs[0]);
        CHECK_EQ(host.Game->CampaignUnitTransferSequence, 0u);
    }
}
