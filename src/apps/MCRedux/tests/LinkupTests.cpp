#include "stdafx.h"
#include "MCTest.h"
#include "fakes/MCLoopbackTransport.h"
#include "fakes/MCManualClock.h"
#include "linkup/MCFidpGroup.h"
#include "linkup/MCFidpMessage.h"
#include "linkup/MCFidpNetworkProtocol.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCFidpSession.h"
#include "linkup/MCSessionManager.h"
#include "main/MCGameContext.h"
#include "platform/MCDirectPlay.h"
#include "platform/MCFileSystem.h"

// The linkup layer: guaranteed delivery over DirectPlay (each sender numbers its guaranteed messages per receiver,
// the receiver acknowledges them by number and hands them on in order), the players, groups and sessions it keeps,
// and a whole session between two session managers on the in-process network.

namespace
{
    /// <summary>The game id the tests host under.</summary>
    constexpr _GUID TestApplication{0x87654321, 0x4321, 0x8765, {8, 7, 6, 5, 4, 3, 2, 1}};

    /// <summary>A DirectPlay name.</summary>
    DPNAME Name(std::string_view shortName)
    {
        return DPNAME{std::string(shortName), std::nullopt};
    }

    /// <summary>A guaranteed message whose send counter for player number <paramref name="number"/> is <paramref name="count"/>.</summary>
    std::shared_ptr<MCFidpMessage> Numbered(int32_t number, uint8_t count)
    {
        auto msg = std::make_shared<MCFidpMessage>(1, 0x200);
        MCFIGuaranteedMessageHeader header;
        header.Header = FIMSG_GUARANTEED | 20;
        header.Tagger.SendCount[number] = count;
        msg->SetMessageBuffer(LinkupBytes(header));
        return msg;
    }

    /// <summary>Runs <paramref name="call"/> while another thread pumps <paramref name="other"/>'s DirectPlay.</summary>
    template <class Call> auto WhilePumping(MCSessionManager& other, Call&& call)
    {
        std::atomic<bool> stop = false;
        std::thread pumper(
            [&]
            {
                while (!stop)
                {
                    other.DirectPlay->Pump();
                    SDL_Delay(1);
                }
            });
        auto result = call();
        stop = true;
        pumper.join();
        return result;
    }

    /// <summary>Lets both machines handle what they were sent until <paramref name="done"/> (at most two seconds).</summary>
    template <class Done> bool Exchange(MCSessionManager& one, MCSessionManager& two, Done&& done)
    {
        for (int round = 0; round < 400; round++)
        {
            one.ProcessMessages();
            two.ProcessMessages();

            if (done())
            {
                return true;
            }

            SDL_Delay(5);
        }

        return false;
    }

    /// <summary>Lets three machines handle what they were sent until <paramref name="done"/> (at most two seconds).</summary>
    template <class Done>
    bool ExchangeThree(MCSessionManager& one, MCSessionManager& two, MCSessionManager& three, Done&& done)
    {
        for (int round = 0; round < 400; round++)
        {
            one.ProcessMessages();
            two.ProcessMessages();
            three.ProcessMessages();

            if (done())
            {
                return true;
            }

            SDL_Delay(5);
        }

        return false;
    }

    /// <summary>
    /// <paramref name="host"/> hosts a session at <paramref name="address"/>, <paramref name="guest"/> joins it and is
    /// numbered, and what the join itself sent the guest (the player numbers) is verified.
    /// </summary>
    /// <returns>The host's record of the guest, with nothing waiting to be verified.</returns>
    std::shared_ptr<MCFidpPlayer> HostWithNumberedGuest(MCSessionManager& host, MCSessionManager& guest,
                                                        std::string_view address)
    {
        host.ConnectTcp(address);
        MCFidpSession hosted(TestApplication);
        hosted.SetName("Save transfer burst");
        REQUIRE_EQ(host.HostSession(hosted, "Host"), 0);
        guest.ConnectTcp(address);
        std::shared_ptr<MCFidpSession> found;

        for (int attempt = 0; attempt < 40 && found == nullptr; attempt++)
        {
            const std::optional<std::vector<std::shared_ptr<MCFidpSession>>> sessions = guest.GetSessions();
            REQUIRE(sessions.has_value());

            if (!sessions->empty())
            {
                found = sessions->front();
            }

            host.DirectPlay->Pump();
            SDL_Delay(5);
        }

        REQUIRE(found != nullptr);
        const _GUID instance = found->SessionDesc.guidInstance;
        REQUIRE_EQ(WhilePumping(host, [&] { return guest.JoinSession(instance, "Guest"); }), 0);
        REQUIRE(Exchange(host, guest, [&] { return guest.HasPlayerNumber; }));
        const std::shared_ptr<MCFidpPlayer> guestOnHost = host.GetPlayer(guest.MyPlayerID);
        REQUIRE(guestOnHost != nullptr);
        REQUIRE(Exchange(host, guest, [&] { return guestOnHost->VerifyList.empty(); }));
        return guestOnHost;
    }

    /// <summary>The message type the burst tests send (any type the linkup layer passes on to the game).</summary>
    constexpr uint16_t ChunkType = 20;

    /// <summary>
    /// Sends one guaranteed "chunk" numbered <paramref name="index"/> to everyone, as the co-op save transfers send
    /// theirs.
    /// </summary>
    void SendChunk(MCSessionManager& host, uint32_t index)
    {
        MCFIValueMessage chunk;
        chunk.Header = FIMSG_GUARANTEED | ChunkType;
        chunk.Value = index;
        host.SendMessageToGroup(0, LinkupBytes(chunk));
    }
}

/// <summary>
/// A guaranteed message waits in the receiver's verify list until a verify names its number; the round trip of one
/// sent once goes into the five-sample latency history, whose mean (500 ms with no samples) is the player's latency.
/// </summary>
TEST_CASE("linkup: a guaranteed message waits until it is verified by its number, and its round trip is averaged")
{
    MCTestContextScope scope;
    MCManualClock& clock = scope.Context().SetClock(std::make_unique<MCManualClock>());
    MCFidpPlayer player(7, Name("Guest"), 0);
    player.PlayerNumber = 2;
    CHECK_EQ(player.AverageLatency(), 500);

    std::vector<std::shared_ptr<MCFidpMessage>> sent;

    for (uint8_t count = 10; count < 13; count++)
    {
        sent.push_back(Numbered(2, count));
        player.AddToVerifyList(sent.back());
        CHECK_EQ(sent.back()->TimesSent, 1);
    }

    player.OutgoingSendCount = 12;
    // The send counter is two past the oldest one waiting (10): 13 - 10.
    CHECK_EQ(player.VerifyCountDifference(), 3);
    CHECK(!player.IsVerifyListFull());

    // 40 ms later the middle one is verified: it leaves the list, and its round trip is the only sample.
    clock.Advance(40'000'000);
    CHECK(player.RemoveFromVerifyList(11) == sent[1]);
    CHECK(player.RemoveFromVerifyList(11) == nullptr);
    CHECK_EQ(player.VerifyList.size(), size_t{2});
    CHECK_EQ(player.LastLatency, 40u);
    CHECK_EQ(player.AverageLatency(), 40);

    // A resent message's round trip is not measured.
    sent[0]->WasResent = true;
    clock.Advance(100'000'000);
    CHECK(player.RemoveFromVerifyList(10) == sent[0]);
    CHECK_EQ(player.AverageLatency(), 40);
    CHECK(player.RemoveFromVerifyList(12) == sent[2]);
    CHECK_EQ(player.AverageLatency(), (40 + 140) / 2);
    CHECK_EQ(player.VerifyCountDifference(), 0);

    // Five samples are kept: the sixth replaces the first.
    for (int i = 0; i < 5; i++)
    {
        auto msg = Numbered(2, 20);
        player.AddToVerifyList(msg);
        clock.Advance(10'000'000);
        CHECK(player.RemoveFromVerifyList(20) == msg);
    }

    CHECK_EQ(player.AverageLatency(), 10);

    // 128 or more unverified messages fill the list (the receiver's window is 128).
    player.OutgoingSendCount = 0xff;
    auto oldest = Numbered(2, 0x80);
    player.AddToVerifyList(oldest);
    CHECK_EQ(player.VerifyCountDifference(), 0x80);
    CHECK(player.IsVerifyListFull());
}

/// <summary>
/// Guaranteed messages from a player are held by their number and handed on in order; one outside the 128-number
/// window ahead of the next expected, or a duplicate, is refused.
/// </summary>
TEST_CASE("linkup: incoming guaranteed messages are handed on in number order, inside a 128-number window")
{
    MCFidpPlayer sender(5, Name("Host"), 0);
    auto second = Numbered(0, 1);
    auto first = Numbered(0, 0);
    auto third = Numbered(0, 2);

    CHECK(sender.HandleIncomingMessage(second, 1));
    CHECK(sender.NextMessageToProcess() == nullptr);
    CHECK_EQ(int{sender.NextIncomingSendCount}, 0);
    CHECK(!sender.HandleIncomingMessage(second, 1));
    CHECK(sender.HandleIncomingMessage(first, 0));
    // Both are here: the next number expected is past them.
    CHECK_EQ(int{sender.NextIncomingSendCount}, 2);
    CHECK_EQ(sender.NumIncomingMessages, 2);
    CHECK(sender.NextMessageToProcess() == first);
    CHECK(sender.NextMessageToProcess() == second);
    CHECK(sender.NextMessageToProcess() == nullptr);

    // 2 + 127 is the last number of the window; 2 + 128 is out.
    auto far = Numbered(0, 130);
    CHECK(!sender.HandleIncomingMessage(far, 130));
    auto edge = Numbered(0, 129);
    CHECK(sender.HandleIncomingMessage(edge, 129));
    CHECK(sender.HandleIncomingMessage(third, 2));
    CHECK(sender.NextMessageToProcess() == third);
    CHECK_EQ(sender.NumIncomingMessages, 1);
}

/// <summary>A group takes a player once; the player keeps the groups it joined.</summary>
TEST_CASE("linkup: a group takes each player once and a player records the groups it is in")
{
    MCFidpGroup group(40, Name("InnerSphereGroup"), 0);
    CHECK_EQ(group.Name, std::string("InnerSphereGroup"));
    CHECK(group.AddPlayer(3));
    CHECK(group.AddPlayer(9));
    CHECK(!group.AddPlayer(3));
    CHECK(group.Players == (std::vector<uint32_t>{3, 9}));
    CHECK(group.RemovePlayer(3));
    CHECK(!group.RemovePlayer(3));
    CHECK(group.Players == (std::vector<uint32_t>{9}));

    MCFidpPlayer player(9, Name("Guest"), 0);
    player.JoinGroup(40);
    player.JoinGroup(41);
    CHECK(player.IsInGroup(41));
    player.LeaveGroup(41);
    CHECK(!player.IsInGroup(41));
    CHECK(player.IsInGroup(40));

    // DirectPlay's names are cut: a group's short name at 64 characters, a player's at 127.
    const std::string longName(200, 'x');
    CHECK_EQ(MCFidpGroup(1, Name(longName.c_str()), 0).Name.size(), size_t{64});
    CHECK_EQ(MCFidpPlayer(1, Name(longName.c_str()), 0).Name.size(), size_t{127});
}

/// <summary>A session's description holds its own name and password, which are cut to 63 characters.</summary>
TEST_CASE("linkup: a session keeps its own name and password, cut to 63 characters, for its description")
{
    MCFidpSession session(TestApplication);
    CHECK_EQ(session.SessionDesc.dwMaxPlayers, 6u);
    CHECK(!session.SessionDesc.SessionName.has_value());
    const std::string longName(80, 'n');
    session.SetName(longName);
    CHECK_EQ(session.Name.size(), size_t{63});
    CHECK(session.SessionDesc.SessionName == session.Name);
    session.SetPassword("secret");
    CHECK((session.SessionDesc.dwFlags & DPSESSION_PASSWORDREQUIRED) != 0);

    // A copy holds copies, which the copy's description holds too.
    const MCFidpSession copy(session);
    CHECK(copy.SessionDesc.SessionName == session.Name);
    CHECK(copy.SessionDesc.SessionName == copy.Name);
    CHECK(copy.SessionDesc.Password == std::optional<std::string>("secret"));

    // Without a password the flag goes, and the description still holds the password kept.
    session.SetPassword(std::nullopt);
    CHECK((session.SessionDesc.dwFlags & DPSESSION_PASSWORDREQUIRED) == 0);
    CHECK(session.SessionDesc.Password == session.Password);
    session.SetName(std::nullopt);
    CHECK_EQ(session.Name, std::string("No name"));
}

/// <summary>
/// DirectPlay's names were C strings, which the original copied with strncpy: a name ends at its first null, and a
/// missing one is empty (a session's missing name is "No name").
/// </summary>
TEST_CASE("linkup: names end at their first null, as the original's string copies did")
{
    const DPNAME name{std::string("Hunter\0Killer", 13), std::string("Long\0Name", 9)};
    const MCFidpPlayer player(1, name, 0);
    CHECK_EQ(player.Name, std::string("Hunter"));
    CHECK_EQ(player.LongName, std::string("Long"));
    CHECK_EQ(MCFidpGroup(2, name, 0).Name, std::string("Hunter"));

    const MCFidpNetworkProtocol protocol(name, std::vector<uint8_t>{1, 2, 3});
    CHECK_EQ(protocol.ShortName, std::string("Hunter"));
    CHECK_EQ(protocol.LongName, std::string("Long"));
    CHECK(protocol.ConnectionBuffer == (std::vector<uint8_t>{1, 2, 3}));
    const MCFidpNetworkProtocol unnamed(DPNAME{}, {});
    CHECK(unnamed.ShortName.empty());
    CHECK(unnamed.LongName.empty());

    MCFidpSession session(TestApplication);
    session.SetName(std::string_view("Solaris\0VII", 11));
    CHECK_EQ(session.Name, std::string("Solaris"));
    session.SetPassword(std::string_view("pass\0word", 9));
    CHECK_EQ(session.Password, std::string("pass"));
}

/// <summary>
/// Before the server numbers this machine, a guaranteed group message and a server message wait in their queues. The
/// sends set the flags in the caller's own message (a group message is marked so; a server message isn't), and the
/// queued copy holds the message's bytes and its receiver.
/// </summary>
TEST_CASE("linkup: messages sent before this machine has a number wait in their queues, flagged in place")
{
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    MCSessionManager manager(TestApplication);
    REQUIRE(!manager.HasPlayerNumber);

    MCFIValueMessage latency;
    latency.Header = LinkupHeader(MCLinkupMessageType::Latency, FIMSG_GUARANTEED);
    latency.Value = 77;
    manager.SendMessageToGroup(9, LinkupBytes(latency));
    CHECK((latency.Header & FIMSG_GROUP_MESSAGE) != 0);
    REQUIRE_EQ(manager.PreIDGroupMessages.size(), size_t{1});
    const MCFidpMessage& queued = *manager.PreIDGroupMessages.front();
    CHECK_EQ(queued.ToID, 9u);
    CHECK(std::ranges::equal(queued.Bytes(), LinkupBytes(latency)));

    MCFIValueMessage plain;
    plain.Header = static_cast<uint16_t>(FIMSG_GROUP_MESSAGE | 20);
    manager.ServerID = 4;
    manager.SendMessageToServer(LinkupBytes(plain));
    CHECK_EQ(plain.Header, uint16_t{20});
    REQUIRE_EQ(manager.PreIDServerMessages.size(), size_t{1});
    CHECK_EQ(manager.PreIDServerMessages.front()->ToID, 4u);
    CHECK_EQ(manager.PreIDServerMessages.front()->MessageSize, uint32_t{sizeof(plain)});
}

/// <summary>
/// Two machines on the in-process network: the host hosts a session and makes a group; the joiner finds the session,
/// joins it and gets its player number (1, the host being 0) and the group's members from the host; a guaranteed
/// message reaches the host once and is verified; a file transfer is dropped; the host hands the server role to the machine with more memory;
/// and when the joiner leaves the host drops it.
/// </summary>
TEST_CASE("linkup: a joiner joins the host's session, is numbered, verified, made server, and dropped when it leaves")
{
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    constexpr std::string_view address = "127.0.0.1:28890";

    MCSessionManager host(TestApplication);
    host.ConnectTcp(address);
    MCFidpSession hosted(TestApplication);
    hosted.SetName("Solaris VII");
    REQUIRE_EQ(host.HostSession(hosted, "Commander"), 0);
    REQUIRE(host.MyPlayer() != nullptr);
    CHECK(host.IsHost);
    CHECK(host.HasPlayerNumber);
    CHECK_EQ(host.MyPlayer()->PlayerNumber, 0);
    CHECK_EQ(host.ServerID, host.MyPlayerID);
    uint32_t group = 0;
    host.CreateGroup(group, "InnerSphereGroup", {}, 0);
    REQUIRE(host.GetGroup(group) != nullptr);
    CHECK(host.AddPlayerToGroup(group, 0));
    CHECK(host.MyPlayer()->IsInGroup(group));

    std::vector<std::vector<uint8_t>> hostReceived;
    host.ApplicationCallback = [&](MCFidpMessage& msg)
    { hostReceived.emplace_back(msg.Bytes().begin(), msg.Bytes().end()); };

    MCSessionManager joiner(TestApplication);
    joiner.ConnectTcp(address);
    std::shared_ptr<MCFidpSession> found;

    // The enumeration is answered when the host next pumps; a later call lists the session.
    for (int attempt = 0; attempt < 40 && found == nullptr; attempt++)
    {
        const std::optional<std::vector<std::shared_ptr<MCFidpSession>>> sessions = joiner.GetSessions();
        REQUIRE(sessions.has_value());

        if (!sessions->empty())
        {
            found = sessions->front();
        }

        host.DirectPlay->Pump();
        SDL_Delay(5);
    }

    REQUIRE(found != nullptr);
    CHECK_EQ(found->Name, std::string("Solaris VII"));
    const _GUID instance = found->SessionDesc.guidInstance;
    REQUIRE_EQ(WhilePumping(host, [&] { return joiner.JoinSession(instance, "Guest"); }), 0);
    REQUIRE(joiner.MyPlayer() != nullptr);
    CHECK(!joiner.IsHost);
    CHECK(!joiner.HasPlayerNumber);

    // The host numbers the new player and tells it; the joiner then knows everyone's number and the server.
    REQUIRE(Exchange(host, joiner, [&] { return joiner.HasPlayerNumber; }));
    CHECK_EQ(joiner.MyPlayer()->PlayerNumber, 1);
    CHECK_EQ(joiner.ServerID, host.MyPlayerID);
    CHECK_EQ(host.Players.size(), size_t{2});
    CHECK_EQ(host.GetPlayer(joiner.MyPlayerID)->PlayerNumber, 1);
    CHECK_EQ(joiner.GetPlayer(host.MyPlayerID)->PlayerNumber, 0);

    // The players of each group follow, so the joiner knows who is on the host's team.
    REQUIRE(Exchange(host, joiner,
                     [&]
                     {
                         const auto listed = joiner.GetPlayer(host.MyPlayerID);
                         return listed != nullptr && listed->IsInGroup(group);
                     }));

    // A guaranteed message to the server arrives once, and the joiner's copy leaves its verify list when the host's
    // verify comes back. The joiner's own system information (sent at the join) went the same way.
    MCFIValueMessage hello;
    hello.Header = FIMSG_GUARANTEED | 20;
    hello.Value = 0x1234;
    joiner.SendMessageToServerGuaranteed(LinkupBytes(hello));
    REQUIRE(Exchange(host, joiner, [&] { return !hostReceived.empty(); }));
    auto hostOnJoiner = joiner.GetPlayer(host.MyPlayerID);
    REQUIRE(Exchange(host, joiner, [&] { return hostOnJoiner->VerifyList.empty(); }));
    REQUIRE_EQ(hostReceived.size(), size_t{1});
    CHECK_EQ(ReadLinkupMessage<MCFIValueMessage>(hostReceived[0]).Value, 0x1234u);
    CHECK_EQ(host.GetPlayer(joiner.MyPlayerID)->TotalPhysicalMemory, MCPort::TotalPhysicalMemory());

    // A file transfer (the original's announcement with its "name\directory", then a piece of the file) is dropped:
    // nothing is written and the game never sees it. The message after it arrives as usual.
    const std::filesystem::path dropped = MCFileSystem::ResolveWrite("mc_tests_dropped.bin");
    std::filesystem::remove(dropped);
    hostReceived.clear();
    std::array<uint8_t, 0x20> begin{};
    MCFIGuaranteedMessageHeader beginHeader;
    beginHeader.Header = LinkupHeader(MCLinkupMessageType::BeginFileTransfer, FIMSG_GUARANTEED);
    std::memcpy(begin.data(), &beginHeader, sizeof(beginHeader));
    constexpr std::string_view droppedName = "mc_tests_dropped.bin";
    std::memcpy(begin.data() + sizeof(beginHeader) + 1, droppedName.data(), droppedName.size());
    joiner.SendMessageToServerGuaranteed(begin);
    std::array<uint8_t, sizeof(MCFIGuaranteedMessageHeader) + 4> piece{};
    MCFIGuaranteedMessageHeader pieceHeader;
    pieceHeader.Header = LinkupHeader(MCLinkupMessageType::FileData, FIMSG_GUARANTEED);
    std::memcpy(piece.data(), &pieceHeader, sizeof(pieceHeader));
    piece[sizeof(pieceHeader) + 1] = 1;
    joiner.SendMessageToServerGuaranteed(piece);
    hello.Value = 0x5678;
    joiner.SendMessageToServerGuaranteed(LinkupBytes(hello));
    REQUIRE(Exchange(host, joiner, [&] { return !hostReceived.empty(); }));
    REQUIRE_EQ(hostReceived.size(), size_t{1});
    CHECK_EQ(ReadLinkupMessage<MCFIValueMessage>(hostReceived[0]).Value, 0x5678u);
    CHECK(!std::filesystem::exists(dropped));

    // Everyone knows the host's player, as DirectPlay marked the server player; a joiner's never is.
    CHECK(joiner.DirectPlay->IsSessionHostPlayer(host.MyPlayerID));
    CHECK(!joiner.DirectPlay->IsSessionHostPlayer(joiner.MyPlayerID));
    CHECK(host.DirectPlay->IsSessionHostPlayer(host.MyPlayerID));
    CHECK(!host.DirectPlay->IsSessionHostPlayer(joiner.MyPlayerID));
    CHECK(host.SpeaksForSession(host.MyPlayerID));
    CHECK(!host.SpeaksForSession(joiner.MyPlayerID));

    // A joiner that isn't the server can't run the session (issue #25): naming itself the server, removing the host
    // from the game, taking the host out of its group or sending more than a message holds all come to nothing, and
    // what it sends after them still arrives.
    hostReceived.clear();
    MCFIValueMessage takeOver;
    takeOver.Header = LinkupHeader(MCLinkupMessageType::NewServer, FIMSG_GUARANTEED);
    takeOver.Value = joiner.MyPlayerID;
    joiner.SendMessageToServerGuaranteed(LinkupBytes(takeOver));
    // (The removal goes straight through DirectPlay: one sent guaranteed takes a number the receiver never orders.)
    MCFIValueMessage remove;
    remove.Header = LinkupHeader(MCLinkupMessageType::PlayerRemoved, FIMSG_GUARANTEED);
    remove.Value = host.MyPlayerID;
    CHECK_EQ(joiner.DirectPlay->Send(joiner.MyPlayerID, host.MyPlayerID, 0, LinkupBytes(remove)), uint32_t{DP_OK});
    CHECK_EQ(joiner.DirectPlay->DeletePlayerFromGroup(group, host.MyPlayerID), uint32_t{DP_OK});
    std::vector<uint8_t> oversized(0x300, 0x55);
    SetLinkupHeader(oversized, 20);
    CHECK_EQ(joiner.DirectPlay->Send(joiner.MyPlayerID, host.MyPlayerID, 0, oversized), uint32_t{DP_OK});
    hello.Value = 0x9abc;
    joiner.SendMessageToServerGuaranteed(LinkupBytes(hello));
    REQUIRE(Exchange(host, joiner, [&] { return !hostReceived.empty(); }));
    REQUIRE_EQ(hostReceived.size(), size_t{1});
    CHECK_EQ(ReadLinkupMessage<MCFIValueMessage>(hostReceived[0]).Value, 0x9abcu);
    CHECK(host.IsHost);
    CHECK_EQ(host.ServerID, host.MyPlayerID);
    CHECK(host.MyPlayer() != nullptr);
    CHECK(host.MyPlayer()->IsInGroup(group));
    CHECK(host.GetGroup(group) != nullptr && std::ranges::contains(host.GetGroup(group)->Players, host.MyPlayerID));

    // The server role goes to the player with the most memory (over 100000): the joiner here.
    host.MyPlayer()->TotalPhysicalMemory = 1;
    host.GetPlayer(joiner.MyPlayerID)->TotalPhysicalMemory = 200000;
    host.SwitchServers();
    CHECK(!host.IsHost);
    CHECK_EQ(host.ServerID, joiner.MyPlayerID);
    REQUIRE(Exchange(host, joiner, [&] { return joiner.IsHost; }));
    CHECK_EQ(joiner.ServerID, joiner.MyPlayerID);

    // The joiner leaves: the host takes it off its list.
    CHECK(joiner.LeaveSession());
    CHECK(joiner.MyPlayer() == nullptr);
    REQUIRE(Exchange(host, joiner, [&] { return host.Players.size() == 1; }));
    CHECK(host.GetPlayer(host.MyPlayerID) != nullptr);
}

TEST_CASE("linkup: three campaign clients are numbered and receive a guaranteed group message")
{
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    constexpr std::string_view address = "127.0.0.1:28891";

    MCSessionManager host(TestApplication);
    host.ConnectTcp(address);
    MCFidpSession hosted(TestApplication);
    hosted.SetName("Solaris VII Co-op");
    REQUIRE_EQ(host.HostSession(hosted, "Host"), 0);
    uint32_t group = 0;
    host.CreateGroup(group, "InnerSphereGroup", {}, 0);
    REQUIRE(host.AddPlayerToGroup(group, 0));

    auto join = [&](MCSessionManager& client, std::string_view name)
    {
        client.ConnectTcp(address);
        std::shared_ptr<MCFidpSession> found;

        for (int attempt = 0; attempt < 40 && found == nullptr; attempt++)
        {
            const std::optional<std::vector<std::shared_ptr<MCFidpSession>>> sessions = client.GetSessions();
            REQUIRE(sessions.has_value());
            if (!sessions->empty())
            {
                found = sessions->front();
            }
            host.DirectPlay->Pump();
            SDL_Delay(5);
        }

        REQUIRE(found != nullptr);
        const _GUID instance = found->SessionDesc.guidInstance;
        REQUIRE_EQ(WhilePumping(host, [&] { return client.JoinSession(instance, name); }), 0);
    };

    MCSessionManager player2(TestApplication);
    join(player2, "Player 2");
    REQUIRE(Exchange(host, player2, [&] { return player2.HasPlayerNumber; }));
    CHECK_EQ(player2.MyPlayer()->PlayerNumber, 1);
    REQUIRE(host.AddPlayerToGroup(group, player2.MyPlayerID));

    MCSessionManager player3(TestApplication);
    join(player3, "Player 3");
    REQUIRE(ExchangeThree(host, player2, player3,
                          [&] { return player3.HasPlayerNumber && host.Players.size() == 3 && player2.Players.size() == 3; }));
    CHECK_EQ(player3.MyPlayer()->PlayerNumber, 2);
    CHECK_EQ(host.GetPlayer(player3.MyPlayerID)->PlayerNumber, 2);
    CHECK_EQ(player2.GetPlayer(player3.MyPlayerID)->PlayerNumber, 2);
    REQUIRE(ExchangeThree(host, player2, player3,
                          [&]
                          {
                              const auto hostPlayer = player3.GetPlayer(host.MyPlayerID);
                              const auto player2Entry = player3.GetPlayer(player2.MyPlayerID);
                              return hostPlayer != nullptr && hostPlayer->IsInGroup(group) && player2Entry != nullptr &&
                                     player2Entry->IsInGroup(group);
                          }));

    std::vector<std::vector<uint8_t>> hostMessages;
    std::vector<std::vector<uint8_t>> player2Messages;
    host.ApplicationCallback = [&](MCFidpMessage& msg)
    { hostMessages.emplace_back(msg.Bytes().begin(), msg.Bytes().end()); };
    player2.ApplicationCallback = [&](MCFidpMessage& msg)
    { player2Messages.emplace_back(msg.Bytes().begin(), msg.Bytes().end()); };
    MCFIValueMessage ping;
    ping.Header = FIMSG_GUARANTEED | 20;
    ping.Value = 0x33445566;
    player3.SendMessageToGroup(group, LinkupBytes(ping));
    REQUIRE(ExchangeThree(host, player2, player3,
                          [&] { return !hostMessages.empty() && !player2Messages.empty(); }));
    REQUIRE_EQ(hostMessages.size(), size_t{1});
    REQUIRE_EQ(player2Messages.size(), size_t{1});
    CHECK_EQ(ReadLinkupMessage<MCFIValueMessage>(hostMessages[0]).Value, 0x33445566u);
    CHECK_EQ(ReadLinkupMessage<MCFIValueMessage>(player2Messages[0]).Value, 0x33445566u);
}

/// <summary>
/// The guaranteed layer lets 128 messages to one player wait for their verifies; sending one more removes that player
/// from the game (the original's answer to a peer that stopped answering). Nothing is verified while the sender stays
/// inside one call, so a burst of 129 does it to a healthy peer. The co-op campaign sends its save as one such burst
/// of 421-byte chunks (<c>MCMultiPlayer::SendCampaignAdvance</c>, <c>SendCampaignIdentitySave</c>,
/// <c>SendCampaignLobbyReload</c>), so a save of 128 chunks or more (about 53 KB) removed every guest.
/// </summary>
/// <remarks>
/// This is the layer's own behaviour, the original's, and it stays. The save transfers no longer reach it: they wait
/// for room before each chunk (<see cref="MCSessionManager::WaitForVerifyRoom"/>, the next two tests).
/// </remarks>
TEST_CASE("linkup: a burst of 129 guaranteed messages removes a healthy player from the game")
{
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    MCSessionManager host(TestApplication);
    MCSessionManager guest(TestApplication);
    // The burst starts from an empty verify list.
    const std::shared_ptr<MCFidpPlayer> guestOnHost = HostWithNumberedGuest(host, guest, "127.0.0.1:28889");

    constexpr uint16_t chunkType = ChunkType;
    bool guestRemoved = false;
    std::vector<uint32_t> guestReceived;
    guest.ApplicationCallback = [&](MCFidpMessage& msg)
    {
        const auto type = static_cast<uint16_t>(LinkupHeaderOf(msg.Bytes()) & FIMSG_TYPE_MASK);

        if (type == static_cast<uint16_t>(MCLinkupMessageType::PlayerRemoved))
        {
            guestRemoved = true;
        }
        else if (type == chunkType)
        {
            guestReceived.push_back(ReadLinkupMessage<MCFIValueMessage>(msg.Bytes()).Value);
        }
    };

    // The host does not handle messages between the sends.
    auto sendChunk = [&](uint32_t index) { SendChunk(host, index); };

    // 128 unverified messages are the most the layer holds for one player: the guest is still in the game.
    constexpr uint32_t window = 128;

    for (uint32_t index = 0; index < window; index++)
    {
        sendChunk(index);
    }

    CHECK(guestOnHost->HasPlayerNumber);
    CHECK_EQ(guestOnHost->VerifyList.size(), size_t{window});
    CHECK(guestOnHost->IsVerifyListFull());

    // The 129th is not sent: the host removes the guest instead (its removal notice joins the list), and nothing
    // sent afterwards goes to it.
    sendChunk(window);
    CHECK(!guestOnHost->HasPlayerNumber);
    CHECK_EQ(guestOnHost->VerifyList.size(), size_t{window} + 1);
    sendChunk(window + 1);
    CHECK_EQ(guestOnHost->VerifyList.size(), size_t{window} + 1);

    // The guest, which answered everything it was sent, is told it was removed, and never sees the 129th chunk.
    REQUIRE(Exchange(host, guest, [&] { return guestRemoved; }));
    CHECK(std::ranges::none_of(guestReceived, [&](uint32_t value) { return value >= window; }));
}

/// <summary>
/// Co-op (session of 2026-11-16): a receive pass takes every guaranteed message that is waiting, however many. The
/// original took 0x28 (40) from one sender and let the rest go, and the sender sent them again 1.5 seconds later: a
/// co-op player's ready-up sent the host's whole force as unit profiles (about ten messages each, seven units in that
/// session), so the READY that ended the burst reached the guest 1.5 s late (once 2.75 s) whenever five or more units
/// went with it. Sixty messages are well over the old limit and well under the 128 the layer holds for one player.
/// </summary>
TEST_CASE("linkup: a burst of guaranteed messages is taken whole in one receive pass, not forty and the rest on a resend")
{
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    MCSessionManager host(TestApplication);
    MCSessionManager guest(TestApplication);
    const std::shared_ptr<MCFidpPlayer> guestOnHost = HostWithNumberedGuest(host, guest, "127.0.0.1:28870");

    std::vector<uint32_t> guestReceived;
    guest.ApplicationCallback = [&](MCFidpMessage& msg)
    {
        if (static_cast<uint16_t>(LinkupHeaderOf(msg.Bytes()) & FIMSG_TYPE_MASK) == ChunkType)
        {
            guestReceived.push_back(ReadLinkupMessage<MCFIValueMessage>(msg.Bytes()).Value);
        }
    };

    constexpr uint32_t burst = 60;

    for (uint32_t index = 0; index < burst; index++)
    {
        SendChunk(host, index);
    }

    // One pass of the guest's frame, with the whole burst waiting: all of it arrives, in order.
    guest.ProcessMessages();
    REQUIRE_EQ(guestReceived.size(), size_t{burst});
    bool inOrder = true;

    for (uint32_t index = 0; index < burst; index++)
    {
        inOrder = inOrder && guestReceived[index] == index;
    }

    CHECK(inOrder);

    // The host is told of every one of them (two verifies, not one), so none is sent again.
    REQUIRE(Exchange(host, guest, [&] { return guestOnHost->VerifyList.empty(); }));
    CHECK_EQ(guestReceived.size(), size_t{burst});
}

/// <summary>
/// A long send that waits for room before each message, as the co-op campaign's save transfers do
/// (<c>MCMultiPlayer::WaitForCampaignTransferRoom</c>), keeps a player that is answering in the game however many
/// messages follow: 400 chunks here, a save of about 168 KB. No more than the limit ever wait for their verifies, and
/// every chunk arrives once, in order.
/// </summary>
TEST_CASE("linkup: a long guaranteed send that waits for verifies keeps an answering player in the game")
{
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    MCSessionManager host(TestApplication);
    MCSessionManager guest(TestApplication);
    const std::shared_ptr<MCFidpPlayer> guestOnHost = HostWithNumberedGuest(host, guest, "127.0.0.1:28888");

    std::atomic<bool> guestRemoved = false;
    std::vector<uint32_t> guestReceived;
    guest.ApplicationCallback = [&](MCFidpMessage& msg)
    {
        const auto type = static_cast<uint16_t>(LinkupHeaderOf(msg.Bytes()) & FIMSG_TYPE_MASK);

        if (type == static_cast<uint16_t>(MCLinkupMessageType::PlayerRemoved))
        {
            guestRemoved = true;
        }
        else if (type == ChunkType)
        {
            guestReceived.push_back(ReadLinkupMessage<MCFIValueMessage>(msg.Bytes()).Value);
        }
    };

    // The guest runs its frames on a thread of its own, as a guest's game does while the host is inside one call.
    // (No REQUIRE until the thread is joined: nothing may leave this scope while it runs.)
    std::atomic<bool> stop = false;
    std::thread guestFrames(
        [&]
        {
            while (!stop)
            {
                guest.ProcessMessages();
                SDL_Delay(1);
            }
        });

    constexpr uint32_t chunks = 400;
    constexpr int maxUnverified = 32;
    const std::chrono::milliseconds patience(5000);
    std::vector<uint32_t> notWaitedFor;
    bool everTimedOut = false;
    int mostUnverified = 0;

    for (uint32_t index = 0; index < chunks; index++)
    {
        everTimedOut = !host.WaitForVerifyRoom(maxUnverified, patience, notWaitedFor) || everTimedOut;
        SendChunk(host, index);
        mostUnverified = std::max(mostUnverified, guestOnHost->VerifyCountDifference());
    }

    // The rest is verified too: a limit of 0 waits for an empty list.
    const bool allVerified = host.WaitForVerifyRoom(0, patience, notWaitedFor);
    stop = true;
    guestFrames.join();

    CHECK(!everTimedOut);
    CHECK(allVerified);
    CHECK(notWaitedFor.empty());
    CHECK(guestOnHost->HasPlayerNumber);
    CHECK(guestOnHost->VerifyList.empty());
    // One message goes out each time there is room, so at most one more than the limit waits.
    CHECK(mostUnverified <= maxUnverified + 1);
    CHECK(!guestRemoved);

    // The guest hands the chunks on in order; what its thread had not handed on yet follows here.
    REQUIRE(Exchange(host, guest, [&] { return guestReceived.size() >= chunks; }));
    REQUIRE_EQ(guestReceived.size(), size_t{chunks});
    bool inOrder = true;

    for (uint32_t index = 0; index < chunks; index++)
    {
        inOrder = inOrder && guestReceived[index] == index;
    }

    CHECK(inOrder);
    CHECK(!guestRemoved);
}

/// <summary>
/// A player that does not answer holds a waiting send up once: when the time runs out it is no longer waited for, so
/// the messages that follow go out without a wait (and the layer removes that player at its own limit, as before).
/// </summary>
TEST_CASE("linkup: a send that waits for verifies gives up on a player that does not answer, once")
{
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    MCSessionManager host(TestApplication);
    MCSessionManager guest(TestApplication);
    const std::shared_ptr<MCFidpPlayer> guestOnHost = HostWithNumberedGuest(host, guest, "127.0.0.1:28887");

    // The guest handles nothing from here on. Three unverified messages are over a limit of two.
    for (uint32_t index = 0; index < 3; index++)
    {
        SendChunk(host, index);
    }

    std::vector<uint32_t> notWaitedFor;
    CHECK(host.WaitForVerifyRoom(3, std::chrono::milliseconds(50), notWaitedFor));
    CHECK(notWaitedFor.empty());

    const std::chrono::steady_clock::time_point before = std::chrono::steady_clock::now();
    CHECK(!host.WaitForVerifyRoom(2, std::chrono::milliseconds(50), notWaitedFor));
    CHECK(std::chrono::steady_clock::now() - before >= std::chrono::milliseconds(50));
    REQUIRE_EQ(notWaitedFor.size(), size_t{1});
    CHECK_EQ(notWaitedFor[0], guest.MyPlayerID);
    CHECK_EQ(guestOnHost->VerifyList.size(), size_t{3});

    // It is not waited for again, however long the caller would wait.
    CHECK(host.WaitForVerifyRoom(2, std::chrono::milliseconds(60000), notWaitedFor));
    CHECK_EQ(notWaitedFor.size(), size_t{1});
    CHECK(guestOnHost->HasPlayerNumber);
}
