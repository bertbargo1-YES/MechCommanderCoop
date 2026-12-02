#include "stdafx.h"
#include "main/MCGameSession.h"
#include "abl/MCAblDebuggerWindow.h"
#include "abl/MCScrollingTextWindow.h"
#include "camera/MCCamera.h"
#include "color/MCWaterCycle.h"
#include "gui/MCGuiPort.h"
#include "gui/MCGuiSystem.h"
#include "gui/MCGuiTextObject.h"
#include "lib/MCFastFileSet.h"
#include "lib/MCFatal.h"
#include "lib/MCFitIniFile.h"
#include "linkup/MCSessionManager.h"
#include "main/MCAblDebuggerConsole.h"
#include "main/MCGameContext.h"
#include "logistics/MCUnitLimits.h"
#include "main/MCCoopDiagnostics.h"
#include "main/MCGamePaths.h"
#include "main/MCInventoryList.h"
#include "main/MCLogistics.h"
#include "main/MCSystemConfig.h"
#include "mission/MCMission.h"
#include "network/MCMPGameConfiguration.h"
#include "network/MCMultiPlayer.h"
#include "object/MCMechWarrior.h"
#include "sound/MCSoundSystem.h"

namespace
{
    /// <summary>
    /// Port diagnostic (co-op Mech Bay, every machine): the shared parts stock. A whole list with a checksum when the
    /// logistics screens come up or the stock is loaded anew, and once a minute; between those, a line for every change,
    /// whoever made it (this player on the screen, or a change taken from the network). Looked at four times a second
    /// from the session's frame callback. Night of 2026-11-19/20: the guest held one more of part 143 than the host for
    /// one Mech Bay visit; a machine logged only the stock changes it applied from the network, so nothing showed
    /// where the difference began. Set the two machines' lines side by side by revision and time.
    /// </summary>
    void LogCooperativeStock()
    {
        const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        const std::shared_ptr<MCLogistics> logistics = GlobalLog();

        if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || !multiplayer->InLogistics ||
            logistics == nullptr || logistics->ComponentInventory == nullptr)
        {
            return;
        }

        constexpr uint32_t pollMs = 250;
        constexpr uint32_t fullEveryMs = 60000;
        static uint32_t lastPoll = 0;
        static uint32_t lastFull = 0;
        static bool polled = false;
        static std::map<int32_t, int32_t> last;
        static const MCInventoryList* lastList = nullptr;
        static int32_t lastMission = -1;
        const uint32_t now = MCPort::Milliseconds();

        if (polled && now - lastPoll < pollMs)
        {
            return;
        }

        polled = true;
        lastPoll = now;
        std::map<int32_t, int32_t> counts;

        for (const std::shared_ptr<MCLogInventoryItem>& item : logistics->ComponentInventory->Items)
        {
            if (item != nullptr && item->Count != 0)
            {
                counts[item->MasterID] += item->Count;
            }
        }

        const MCInventoryList* list = logistics->ComponentInventory.get();
        const bool anew = list != lastList || logistics->CurrentMission != lastMission;
        const std::string_view role = multiplayer->IsHost ? "host" : "guest";

        if (anew || now - lastFull >= fullEveryMs)
        {
            lastFull = now;
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP_STOCK;event=full;why={};role={};mission={};revision={};wallet={};parts={};checksum={:08x};counts={}",
                anew ? "loaded" : "minute", role, logistics->CurrentMission, multiplayer->CooperativeCampaignRevision,
                ResourcePoints, counts.size(), MCCoopStockChecksum(counts), MCCoopStockList(counts)));
        }
        else if (counts != last)
        {
            LogCooperativeCampaignDiagnostic(std::format(
                "MCMP_STOCK;event=change;role={};mission={};revision={};wallet={};checksum={:08x};changes={}", role,
                logistics->CurrentMission, multiplayer->CooperativeCampaignRevision, ResourcePoints,
                MCCoopStockChecksum(counts), MCCoopStockChanges(last, counts)));
        }

        last = std::move(counts);
        lastList = list;
        lastMission = logistics->CurrentMission;
    }

    /// <summary>The game system text window the session holds, while it does.</summary>
    std::weak_ptr<MCScrollingTextWindow> GameSystemWindow;

    /// <summary>The ABL debugger window's place on the screen.</summary>
    struct MCDebuggerPlacement
    {
        int32_t X = 0;
        int32_t Y = 400;
        int32_t Width = 260;
        int32_t Height = 125;
    };

    /// <summary>iface.fit's [ABL Window] (the defaults for what it lacks).</summary>
    MCDebuggerPlacement ReadDebuggerPlacement()
    {
        MCDebuggerPlacement placement;
        MCFitIniFile ifaceFile;

        if (ifaceFile.Open(GamePath(InterfacePath, "iface", ".fit")) != 0 || ifaceFile.SeekBlock("ABL Window") != 0)
        {
            return placement;
        }

        // Read as unsigned numbers, as the original did.
        const auto read = [&ifaceFile](std::string_view name, int32_t& value)
        {
            if (const MCFitResult<uint32_t> number = ifaceFile.Read<uint32_t>(name); number.has_value())
            {
                value = static_cast<int32_t>(*number);
            }
        };

        read("X", placement.X);
        read("Y", placement.Y);
        read("Width", placement.Width);
        read("Height", placement.Height);
        return placement;
    }
}

MCGameSession::MCGameSession()
{
    // Port: the original switched off the screen saver, low-power and power-off timeouts (SystemParametersInfo) and
    // put them back when it ended. SDL keeps the screen saver off while its window is up.
    GlobalPane = ScreenPort()->SharedFrame();

    if (DebugGameSystem)
    {
        _GameSystemWindow = MCMakeGui<MCScrollingTextWindow>();
        _GameSystemWindow->Init(10, 20, 250, 300, "Game System");
        ScreenWindow()->AddChild(_GameSystemWindow);
        GameSystemWindow = _GameSystemWindow;
    }

    if (AblDebuggerEnabled)
    {
        const MCDebuggerPlacement placement = ReadDebuggerPlacement();
        _DebuggerWindow = MCMakeGui<MCAblDebuggerWindow>();
        _DebuggerWindow->Init(placement.X, placement.Y, placement.Width, placement.Height, "ABL Developer Studio (tm)");
        ScreenWindow()->AddChild(_DebuggerWindow);
        _DebuggerWindow->Input().SetEventRoutine(AblDebuggerEventRoutine);
    }

    if (SoundSystem() == nullptr)
    {
        MCGameContext::Current().SetSoundSystem(std::make_unique<MCSoundSystem>("sound"));
    }

    _ColorCallback->SetExec([]
    {
        // The host has to accept connections and answer discovery while sitting in the lobby/ready room too. The
        // mission-state receive path does not run on every screen, so service the session from the GUI frame callback.
        if (MultiPlayer() != nullptr && MultiPlayer()->SessionManager != nullptr)
        {
            MultiPlayer()->ProcessReceiveList();
        }

        // A configured match's deadlines (the guests' answers about the mission file and the company save) are also
        // looked at here: the waiting screen's refresh, which looks at them too, belongs to a screen the host has left
        // by the time the company save goes out.
        if (MultiPlayer() != nullptr)
        {
            MPPollConfiguredMatch();
        }

        LogCooperativeStock();

        CycleColors();
    });
    GuiSystem().AddCallback(_ColorCallback);

    // Multiplayer is made to ask the session manager whether a lobby launched the game, and dropped when not. The
    // port has no lobby (MCDirectPlay), so it is always dropped here.
    MCGameContext::Current().SetMultiPlayer(std::make_shared<MCMultiPlayer>());
    MultiPlayer()->Start();
    LaunchedFromLobby = MCSessionManager::WasLaunchedFromLobby();

    if (!LaunchedFromLobby)
    {
        MCGameContext::Current().SetMultiPlayer(nullptr);
    }

    MCGameContext::Current().SetMission(std::make_unique<MCMission>());

    // A game segment (-mission N on the command line) starts SYSTEM.CFG's missionName; otherwise the campaign.
    if (const int32_t result = Mission()->Load(GlobalGameSegment == 0 ? CampaignFile : MissionName); result != 0)
    {
        Fatal(result, "Error initializing mission.");
    }
}

MCGameSession::~MCGameSession()
{
    _DebuggerWindow.reset();

    if (Mission() != nullptr)
    {
        // Taken down while still installed: what it frees reaches for it.
        Mission()->Shutdown();
        MCGameContext::Current().SetMission(nullptr);
    }

    if (HasGuiSystem())
    {
        GuiSystem().RemoveCallback(*_ColorCallback);
    }

    _ColorCallback->Clear();

    if (MultiPlayer() != nullptr)
    {
        MCGameContext::Current().SetMultiPlayer(nullptr);
    }

    MCGameContext::Current().FastFiles().Clear();
    MCGameContext::Current().SetSoundSystem(nullptr);

    if (_GameSystemWindow != nullptr)
    {
        GameSystemWindow.reset();
        _GameSystemWindow.reset();
    }
}

void KillTheGame(int32_t exitCode)
{
    throw MCGameQuit{exitCode};
}

auto HasGameSystemWindow() -> bool
{
    return !GameSystemWindow.expired();
}

auto PrintGameSystem(std::string line) -> void
{
    if (const std::shared_ptr<MCScrollingTextWindow> window = GameSystemWindow.lock())
    {
        window->Print(line.data());
    }
}
