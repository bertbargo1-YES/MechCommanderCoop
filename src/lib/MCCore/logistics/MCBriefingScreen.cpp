#include "stdafx.h"
#include "logistics/MCBriefingScreen.h"
#include "gui/MCGuiFont.h"
#include "gui/MCGuiSmackerWindow.h"
#include "gui/MCScrollPane.h"
#include "gui/MCUpdateDisplay.h"
#include "lib/MCFatal.h"
#include "lib/MCFitIniFile.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCBriefingBox.h"
#include "logistics/MCLogChatWindow.h"
#include "logistics/MCLogRows.h"
#include "logistics/MCMainMenu.h"
#include "logistics/MCMechBriefBlock.h"
#include "logistics/MCPurchaseScreen.h"
#include "logistics/MCRepairScreen.h"
#include "logistics/MCTicker.h"
#include "logistics/MCUnitLimits.h"
#include "main/MCGamePaths.h"
#include "main/MCLogPart.h"
#include "main/MCLogistics.h"
#include "main/MCLogisticsShared.h"
#include "main/MCCoopDiagnostics.h"
#include "main/MCGameStrings.h"
#include "mission/MCMission.h"
#include "network/MCMultiPlayer.h"
#include "platform/MCInput.h"
#include "platform/MCSmacker.h"
#include "sound/MCSoundSystem.h"
#include "vfx/MCVfxFunctions.h"

int32_t CurDeployTonnage = 0;
int32_t MaxDeployTonnage = 0;

int32_t CooperativeCampaignDropWeight(std::string_view missionName, int32_t authoredTons)
{
    // Missions whose authored limit is too small for a team of three: MIS0401 authors 15 tons (one light unit, so the
    // guests would watch the host play it alone) and MCX0302 authors 70.
    struct CoopDropWeight
    {
        std::string_view Mission;
        int32_t Tons;
    };
    constexpr std::array<CoopDropWeight, 2> raisedMissions{{{"MIS0401", 50}, {"MCX0302", 75}}};

    for (const CoopDropWeight& raised : raisedMissions)
    {
        const bool isRaisedMission = std::ranges::equal(
            missionName, raised.Mission,
            [](char left, char right) {
                return std::tolower(static_cast<unsigned char>(left)) == std::tolower(static_cast<unsigned char>(right));
            });

        if (isRaisedMission)
        {
            return std::max(authoredTons, raised.Tons);
        }
    }

    return authoredTons;
}

namespace
{
    /// <summary>The colour of the drop zone markers and their leader lines on the briefing map.</summary>
    constexpr uint32_t DropZoneColor = 0x1f;

    /// <summary>The most units (mechs and vehicles) the player may own when dropping: a save holds no more (a game rule).</summary>
    constexpr int32_t MaxOwnedUnits = 50;

    /// <summary>The briefing screen's timers: the chat button's blink and the operation movie's start delay.</summary>
    constexpr int32_t ChatBlinkTimer = 5;
    constexpr int32_t MovieDelayTimer = 6;

    /// <summary>The tops of the drop slots' rows; each lance is two rows of two.</summary>
    constexpr std::array<int32_t, 6> SlotTops = {0x28, 0x58, 0x98, 0xc8, 0x108, 0x138};

    /// <summary>Puts string <paramref name="id"/> on the ticker.</summary>
    void ShowHelp(uint32_t id)
    {
        GlobalLog()->Ticker->SetString(LoadGameString(id, 0xfe));
    }

    /// <summary>
    /// Marks drop zone <paramref name="zone"/> on the briefing map (whose tac map picture fills (0x159, 0x1a) ..
    /// (0x273, 0x134), rotated 45 degrees): a leader line from the zone's label at height <paramref name="lineY"/> to
    /// a small cross at the zone. A co-op lance (<paramref name="coopLance"/> 0 or more) is its own numbered
    /// coloured box instead, and has no leader line. <paramref name="scale"/> is world units per map pixel.
    /// </summary>
    /// <summary>Where drop zone <paramref name="zone"/> is on the briefing map, in screen pixels.</summary>
    std::pair<float, float> DropZoneScreenPoint(const MCLogistics::DropZonePosition& zone, float scale)
    {
        constexpr float r = 0.70710677f;
        const float x = zone.X;
        const float yR = zone.Y * r;
        const auto diff = static_cast<float>(yR - static_cast<double>(x) * r);
        const double across = (static_cast<double>(x) * r + yR) / scale;
        const auto down = static_cast<float>(diff / scale);
        return {static_cast<float>(across + 490.0), static_cast<float>(141.0 - down + 31.0)};
    }

    void DrawDropZoneMarker(const MCPane& pane, const MCLogistics::DropZonePosition& zone, float scale, int32_t lineY,
                            uint32_t color = DropZoneColor, int32_t coopLance = -1, MCCoopMapBadges::Spot badgeSpot = {})
    {
        const auto [screenX, screenY] = DropZoneScreenPoint(zone, scale);
        const auto pointX = static_cast<int32_t>(screenX);
        const auto pointY = static_cast<int32_t>(screenY);

        if (coopLance >= 0)
        {
            // Co-op: the zone is the lance's numbered box in its colour, at the
            // place MCCoopMapBadges::Place gave it so that no two boxes overlap. There is no leader line from the side
            // of the screen, no star and no separate point box, which kept the map crowded.
            DrawCooperativeLanceBadge(pane, badgeSpot.Left, badgeSpot.Top, pointX, pointY, coopLance);
            return;
        }

        const auto bend = static_cast<int32_t>((screenX - 351.0f) * 0.5f + 351.0f);
        VfxLineDraw(pane, 0x157, lineY, bend, lineY, color);
        VfxLineDraw(pane, bend, lineY, pointX, pointY, color);
        // The point's small star: a cross with a pixel at each diagonal.
        constexpr float arm = 2.0f;
        constexpr float diagonal = 1.0f;
        VfxLineDraw(pane, static_cast<int32_t>(screenX - arm), pointY, static_cast<int32_t>(screenX + arm), pointY,
                    color);
        VfxLineDraw(pane, pointX, static_cast<int32_t>(screenY - arm), pointX, static_cast<int32_t>(screenY + arm),
                    color);
        const auto top = static_cast<int32_t>(screenY - diagonal);
        const auto left = static_cast<int32_t>(screenX - diagonal);
        AGPixelWrite(pane, left, top, color);
        const auto right = static_cast<int32_t>(screenX + diagonal);
        AGPixelWrite(pane, right, top, color);
        const auto bottom = static_cast<int32_t>(screenY + diagonal);
        AGPixelWrite(pane, right, bottom, color);
        AGPixelWrite(pane, left, bottom, color);
    }

    /// <summary>
    /// Adds up the tonnage of the units in <paramref name="lance"/>'s drop slots (the original's running
    /// <c>__ftol</c> of an int plus the float tonnage).
    /// </summary>
    int32_t LanceTonnage(int32_t lance)
    {
        int32_t tons = 0;

        for (const auto& slot : GlobalLog()->DeploySlots[lance])
        {
            if (slot.Unit >= 0)
            {
                std::shared_ptr<MCLogMech> mech;
                GlobalLog()->ForceMechList->GetMechInfo(slot.Unit, mech);

                // Port fix: a slot whose unit left the force (a co-op teammate's change) counts nothing; the original
                // read through the missing unit.
                if (mech != nullptr)
                {
                    tons = static_cast<int32_t>(static_cast<float>(tons) + mech->CurTonnage);
                }
            }
            else if (slot.Vehicle >= 0)
            {
                std::shared_ptr<MCLogVehicle> vehicle;
                GlobalLog()->ForceVehicleList->GetVehicleInfo(slot.Vehicle, vehicle);

                if (vehicle != nullptr)
                {
                    tons = static_cast<int32_t>(static_cast<float>(tons) + vehicle->CurTonnage);
                }
            }
        }

        return tons;
    }

    /// <summary>Fills a <paramref name="width"/> by <paramref name="height"/> box of <paramref name="target"/> with <paramref name="color"/>.</summary>
    void FillArea(const MCPane& target, int32_t xPos, int32_t yPos, int32_t width, int32_t height, int32_t color)
    {
        MCLogBlockPort box(target, xPos, yPos, width, height, false);
        VfxPaneWipe(box.Frame(), color);
    }

    /// <summary>Reads entry <paramref name="name"/> of the terrain file's TerrainData block; a missing one is reported.</summary>
    template <MCFitValue T> T ReadTerrainEntry(MCFitIniFile& file, std::string_view name)
    {
        const MCFitResult<T> value = file.Read<T>(name);
        Assert(value.has_value(), value.has_value() ? 0 : static_cast<uint32_t>(std::to_underlying(value.error())),
               std::format("Could not find variable {} in terrain .FIT file", name));
        return value.value_or(T{});
    }

    /// <summary>Whether (<paramref name="point"/>) is in the rectangle (<paramref name="left"/>, <paramref name="top"/>) .. (<paramref name="right"/>, <paramref name="bottom"/>), right and bottom out.</summary>
    bool Inside(POINT point, int32_t left, int32_t top, int32_t right, int32_t bottom)
    {
        const RECT area{left, top, right, bottom};
        return PtInRect(area, point) != 0;
    }
}

auto MCBriefingScreen::FitsTonnage(const MCLogPart& part) -> bool
{
    return !(static_cast<float>(MaxDeployTonnage) < static_cast<float>(CurDeployTonnage) + part.CurTonnage);
}

auto MCBriefingScreen::Init() -> void
{
    CurrentTab = OperationTab;
    CurDeployTonnage = 0;
    BriefingBox.reset();
    PlayMovie = false;
    ButtonsLocked = false;
    ChatBlinking = false;
    ChatBlinkOn = false;
    ChatTimerOn = false;
    const int32_t result = MCLogObject::Init(0, 0, 0x280, 0x1e0);
    Assert(result == 0, result, "Unable to init briefing screen");
    // The original loaded the background (lsbbk00) as the screen's picture; the screen draws it each frame.
    MissionPane = MCMakeGui<MCScrollPane>();
    MissionPane->Init(0xb9, 0xdb, 7, 0x6b, std::format("{}logart\\lsbbk01.tga", ArtPath).c_str());
    MissionPane->ClearDisplayPort();
    DeployPane = MCMakeGui<MCScrollPane>();
    DeployPane->Init(0xc4, 0x7a, 7, 0x15e, std::string_view());
    MissionPort = std::make_shared<MCLogPort>();
    MissionPort->Init(0xad, 0xdd);
    VfxPaneWipe(MissionPort->Frame(), 0x10);
    ChatBlinkPort = std::make_shared<MCLogPort>();
    ChatBlinkPort->Load(std::format("{}logart\\lsbdw08.tga", ArtPath));
    ChatRegularPort = std::make_shared<MCLogPort>();
    ChatRegularPort->Load(std::format("{}logart\\lsbdw03.tga", ArtPath));
    OperationPicture.reset();
    UndeployedMechs.clear();
    AddChild(MissionPane);
    AddChild(DeployPane);
    ShowGuiWindow(false);
    ScreenWindow()->AddChild(weak_from_this());

    // Two columns of six slots; each lance is two rows.
    for (size_t i = 0; i < NumDropSlots; i++)
    {
        const int32_t left = (i & 1) != 0 ? 0x115 : 0xdf;
        const int32_t top = SlotTops[i >> 1];
        SlotRects[i] = {left, top, left + 0x34, top + 0x2e};
    }

    SmackerWindow.reset();
    EmptySlot.reset();
}

auto MCBriefingScreen::DrawBackground() -> void
{
    // Port: the screen is drawn each frame (PaintLook) from its state; the slots that can't be filled show covered.
    const std::shared_ptr<MCLogPort> back = LogScreenArt("lsbbk00.tga");
    ClearLook();
    ScreenChrome.Clear();

    if (EmptySlot == nullptr && back != nullptr)
    {
        EmptySlot = std::make_shared<MCLogPort>();
        EmptySlot->Init(0x34, 0x2e);
        VfxPaneWipe(EmptySlot->Frame(), 0xff);
        VfxPaneCopy(back->Frame(), SlotRects[0].left, SlotRects[0].top, EmptySlot->Frame(), 0, 0, -1);
    }

    // The mission's tac map picture, turned 45 degrees onto the map area.
    MCFitIniFile terrainFile;
    int32_t result = terrainFile.Open(GamePath(TerrainPath, GlobalLog()->MissionFileName, ".fit"));
    Assert(result == 0, result, "Could not find terrain file from .TGA ");
    result = terrainFile.SeekBlock("TerrainData");
    Assert(result == 0, result, "Could not find TerrainData block in terrain .FIT file");
    const auto verticesBlockSide = ReadTerrainEntry<int32_t>(terrainFile, "VerticesBlockSide");
    const auto blocksMapSide = ReadTerrainEntry<int32_t>(terrainFile, "BlocksMapSide");
    const auto metersPerVertex = ReadTerrainEntry<float>(terrainFile, "MetersPerVertex");
    const int32_t mapSide = blocksMapSide * verticesBlockSide;
    terrainFile.Close();
    MapPicture = std::make_shared<MCLogPort>();
    // A map picture that can't be loaded is fatal. In a co-op campaign the picture's own drop-zone flags ("F1" ..) are
    // painted over: the briefing marks each player's drop point itself, and the two sets overlapped.
    MapPicture->Load(GamePath(TerrainPath, GlobalLog()->MissionFileName, ".log.tga"),
                     MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign);

    if (MultiPlayer() != nullptr)
    {
        // Each lance's label has a line to its drop zone on the map.
        const auto side = static_cast<double>(mapSide);
        MarkerScale = static_cast<float>(std::sqrt(side * side + side * side) * metersPerVertex *
                                         static_cast<double>(0.0017667845f));
        MarkedZone = MultiPlayer()->HomeTeam == 1 ? 3 : 0;
    }

    SetUpMission();
}

auto MCBriefingScreen::ClearLook() -> void
{
    MarkedZone = -1;
    LaunchPressed = false;
    OperationShown = false;
    OperationPictureShown = false;
    SlotBlocks.fill({});
    BoxShown.reset();
}

auto MCBriefingScreen::SlotAt(int32_t xPos, int32_t yPos) const -> int32_t
{
    for (size_t i = 0; i < NumDropSlots; i++)
    {
        if (SlotRects[i].left == xPos && SlotRects[i].top == yPos)
        {
            return static_cast<int32_t>(i);
        }
    }

    return -1;
}

auto MCBriefingScreen::PlaceInSlot(MCMechBriefBlock& block) -> void
{
    const int32_t slot = SlotAt(block.X(), block.Y());

    if (slot < 0)
    {
        return;
    }

    // A block left in any other slot has moved here.
    LiftFromSlot(block);
    SlotBlocks[static_cast<size_t>(slot)] = std::static_pointer_cast<MCMechBriefBlock>(block.shared_from_this());
}

auto MCBriefingScreen::LiftFromSlot(const MCMechBriefBlock& block) -> void
{
    for (std::weak_ptr<MCMechBriefBlock>& slot : SlotBlocks)
    {
        if (MCRefersTo(slot, block))
        {
            slot.reset();
        }
    }
}

auto MCBriefingScreen::ShowBox(std::weak_ptr<MCBriefingBox> box) -> void
{
    BoxShown = std::move(box);
}

auto MCBriefingScreen::BlankBox() -> void
{
    BoxShown.reset();
}

auto MCBriefingScreen::RemoveChild(MCGuiObject& child) -> void
{
    // OB-133 (fixed): the original left a removed block's or box's picture where it was, until something painted over
    // it; the slot shows empty again, the box area blank.
    for (std::weak_ptr<MCMechBriefBlock>& slot : SlotBlocks)
    {
        if (MCRefersTo(slot, child))
        {
            slot.reset();
        }
    }

    if (MCRefersTo(BoxShown, child))
    {
        BoxShown.reset();
    }

    MCLogObject::RemoveChild(child);
}

auto MCBriefingScreen::LanceTons(int32_t lance) -> int32_t
{
    if (MultiPlayer() == nullptr)
    {
        return LanceTonnage(lance);
    }

    // Multiplayer: a lance counts once one of its slots holds a unit (the second lance always with two players).
    bool occupied = lance == 1 && static_cast<int32_t>(MultiPlayer()->PlayersOnHomeTeam()->size()) == 2;

    for (int32_t slot = 0; slot < 4 && !occupied; slot++)
    {
        const auto& deploy = GlobalLog()->DeploySlots[lance][slot];

        if (deploy.Unit >= 0)
        {
            std::shared_ptr<MCLogMech> mech;
            GlobalLog()->ForceMechList->GetMechInfo(deploy.Unit, mech);
            occupied = mech != nullptr;
        }
        else if (deploy.Vehicle >= 0)
        {
            // Original behaviour (OB-082): the vehicle looked up is lance 0's, whatever the lance.
            std::shared_ptr<MCLogVehicle> vehicle;
            GlobalLog()->ForceVehicleList->GetVehicleInfo(GlobalLog()->DeploySlots[0][slot].Vehicle, vehicle);
            occupied = vehicle != nullptr;
        }
    }

    return occupied ? LanceTonnage(lance) : 0;
}

auto MCBriefingScreen::PaintLook(const MCPane& target) -> void
{
    if (const std::shared_ptr<MCLogPort> back = LogScreenArt("lsbbk00.tga"))
    {
        VfxPaneCopy(back->Frame(), 0, 0, target, 0, 0, -1);
    }

    if (MapPicture != nullptr)
    {
        MCWindow& map = MapPicture->Bitmap();
        std::array<MCScreenVertex, 4> vertices = {};
        vertices[0] = {0x159, 0x1a, 0, 0, 0, 0};
        vertices[1] = {0x273, 0x1a, 0, map.XMax << 16, 0, 0};
        vertices[2] = {0x273, 0x134, 0, map.XMax << 16, map.YMax << 16, 0};
        vertices[3] = {0x159, 0x134, 0, 0, map.YMax << 16, 0};
        VfxMapPolygon(target, vertices, map, VfxMapTransparent);
    }

    // The lance labels, with their tonnage: the first lance's always, the others in multiplayer or when the mission
    // gives the player their slots. (The original measured the first lance's figure in the black font and the
    // others' in the blue one, and wrote them all in black.)
    static constexpr std::array<int32_t, 3> labelTops = {0x18, 0x88, 0xf8};
    const std::array<bool, MCLogistics::NumDropSlots>& local = GlobalLog()->LocalDropSlot;
    const std::array<bool, 3> lanceShown = {true, MultiPlayer() != nullptr || local[4],
                                            MultiPlayer() != nullptr || (local[4] && local[8])};

    for (int32_t lance = 0; lance < 3; lance++)
    {
        if (!lanceShown[static_cast<size_t>(lance)])
        {
            continue;
        }

        const int32_t top = labelTops[static_cast<size_t>(lance)];

        if (const std::shared_ptr<MCLogPort> art = LogScreenArt(std::format("lsbdf0{}.tga", lance + 2)))
        {
            art->CopyTo(target, 0xd6, top, true);
        }

        int32_t displayTons = LanceTons(lance);
        if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
        {
            for (const MCDropSlot& slot : GlobalLog()->DropSlots[static_cast<size_t>(lance)])
            {
                if (const std::shared_ptr<MCLogPart> part = slot.Part.lock();
                    part != nullptr && part->CommanderID != MultiPlayer()->CheckInId)
                {
                    displayTons += static_cast<int32_t>(part->CurTonnage);
                }
            }
        }
        const std::string text = std::to_string(displayTons);
        const int32_t textWidth =
            lance == 0 && MultiPlayer() == nullptr ? BlackFont->Width(text.c_str()) : BlueFont->Width(text.c_str());
        BlackFont->WriteString(target, 0x13f - textWidth, top + 4, text.c_str(), -1);
    }

    if (MarkedZone >= 0)
    {
        static constexpr std::array<int32_t, 3> markerLines = {0x24, 0x94, 0x104};

        // With the host's "base game drop zones" any player may fill any zone: the mission's own zones are marked as in
        // single player (no player's number or colour), and a lance without slots has no marker.
        const bool baseDropZones = MultiPlayer() != nullptr && MultiPlayer()->BaseDropZones();
        const bool cooperativeCampaign =
            MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign && !baseDropZones;
        const std::array<uint8_t, 3> ownerColors = CooperativeOwnerPaletteColors();

        // Co-op: lance n's marker is the number n + 1 in player n + 1's colour, with two players as with three (user
        // request, 2026-11-17). Who deploys each lance is unchanged (MCCoopDeployment::ZoneOwners).
        std::array<MCCoopMapBadges::Request, 3> requests{};

        for (int32_t zone = 0; zone < 3; zone++)
        {
            const auto index = static_cast<size_t>(zone);
            const auto [pointX, pointY] = DropZoneScreenPoint(GlobalLog()->DropZonePositions[MarkedZone + zone], MarkerScale);
            // Every box is one square: the shared lance's holds both colours (it was twice as wide for two numbers).
            requests[index] = {static_cast<int32_t>(pointX), static_cast<int32_t>(pointY), MCCoopMapBadges::BoxSize};
        }

        // Co-op: zones that are close on the map (often all three on one point) would stack their numbered boxes, so
        // the boxes are laid out clear of each other on the map picture (0x159, 0x1a) .. (0x273, 0x134). The zones
        // themselves, and where the lances drop, are untouched.
        std::vector<MCCoopMapBadges::Spot> spots;
        if (cooperativeCampaign)
        {
            spots = MCCoopMapBadges::Place(requests, MCCoopMapBadges::BoxSize, 0x15a, 0x1b, 0x272, 0x133);
        }

        for (int32_t zone = 0; zone < 3; zone++)
        {
            const auto index = static_cast<size_t>(zone);
            const auto& baseSlots = GlobalLog()->CooperativeBaseDropSlots;

            if (baseDropZones && !std::any_of(baseSlots.begin() + zone * 4, baseSlots.begin() + zone * 4 + 4,
                                              [](bool open) { return open; }))
            {
                continue;
            }

            DrawDropZoneMarker(target, GlobalLog()->DropZonePositions[MarkedZone + zone], MarkerScale,
                               markerLines[index],
                               cooperativeCampaign ? ownerColors[index] : DropZoneColor, cooperativeCampaign ? zone : -1,
                               cooperativeCampaign ? spots[index] : MCCoopMapBadges::Spot{});
        }
    }

    // The tonnage bar and the launch button: pressed while clicked or locked (multiplayer launch), lit when the force
    // can drop.
    PaintTonnageBar(target, MaxDeployTonnage, CurDeployTonnage, GlobalLog()->HammerDown != 0);
    std::string_view launchName = "lsbdf01.tga";

    if (!LaunchPressed && !DeploymentEditsLocked())
    {
        bool ready = CurDeployTonnage >= 1 ||
                     (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign && !MultiPlayer()->IsHost);

        if (ready && (MaxDeployTonnage < CurDeployTonnage || GlobalLog()->RequiredAssigned() == 0))
        {
            ready = GlobalLog()->HammerDown != 0;
        }

        launchName = ready ? "lsbdf00.tga" : "lsbdf00a.tga";
    }

    if (const std::shared_ptr<MCLogPort> art = LogScreenArt(launchName))
    {
        art->CopyTo(target, 0x20d, 0x148, true);
    }

    // The tab, and over it the chat button while it blinks (multiplayer).
    if (CurrentTab == OperationTab || CurrentTab == MissionTab)
    {
        const std::string_view tabName = CurrentTab == OperationTab
                                             ? (MultiPlayer() == nullptr ? "lsbdw00.tga" : "lsbdw02.tga")
                                             : (MultiPlayer() == nullptr ? "lsbdw01.tga" : "lsbdw03.tga");

        if (const std::shared_ptr<MCLogPort> art = LogScreenArt(tabName))
        {
            art->CopyTo(target, 0xc4, 0x65, false);
        }
    }

    if (ChatTimerOn)
    {
        if (ChatBlinkOn)
        {
            ChatBlinkPort->CopyTo(target, 0xc5, 0x65, true);
        }
        else
        {
            ChatRegularPort->CopyTo(target, 0xc4, 0x65, true);
        }
    }

    // The operation area: its art, the operation picture over it before the movie, the closing art after the movie.
    if (OperationShown)
    {
        if (const std::shared_ptr<MCLogPort> art = LogScreenArt("lsb_op0.tga"))
        {
            art->CopyTo(target, 0xc, 0x6f, true);
        }
    }

    if (OperationPictureShown && OperationPicture != nullptr)
    {
        OperationPicture->CopyTo(target, 0xc, 0x6f, true);
    }

    if (MovieOver != 0 && InDemo == 0)
    {
        if (const std::shared_ptr<MCLogPort> art = LogScreenArt("lsb_op6.tga"))
        {
            art->CopyTo(target, 0xc, 0x6f, true);
        }
    }

    // The drop slots: covered when the player can't fill them, else blank (colour 0x10 inside the slot's border, as
    // the screen's setup painted them), and the unit placed in it.
    for (size_t i = 0; i < NumDropSlots; i++)
    {
        const RECT& area = SlotRects[i];

        if (GlobalLog()->LocalDropSlot[i] == 0)
        {
            if (const std::shared_ptr<MCLogPort> art = LogScreenArt("lsbdf06.tga"))
            {
                art->CopyTo(target, area.left + 1, area.top + 1, true);
            }
        }
        else
        {
            FillArea(target, area.left, area.top, 0x32, 0x2c, 0x10);
        }

        if (const std::shared_ptr<MCMechBriefBlock> block = SlotBlocks[i].lock())
        {
            block->PaintBlock(target, area.left, area.top, true);
        }
    }

    // The briefing box area: the box shown, or blank.
    if (const std::shared_ptr<MCBriefingBox> box = BoxShown.lock())
    {
        box->PaintBox(target, 0xd3, 0x16f);
    }
    else
    {
        FillArea(target, 0xd3, 0x16f, 0x1aa, 0x6e, 0x10);
    }
}

auto MCBriefingScreen::NewLookPicture() -> std::shared_ptr<MCLogPort>
{
    auto picture = std::make_shared<MCLogPort>();
    picture->Init(Width(), Height());
    PaintLook(picture->Frame());
    GlobalLog()->DrawScreenChrome(*this, picture->Frame());
    return picture;
}

auto MCBriefingScreen::Display() -> void
{
    if (ShowWindow == 0)
    {
        return;
    }

    MCLogObject::Display();

    if (MovieOver == 0)
    {
        if (GlobalLog()->AutoPlayMovie != 0)
        {
            if (MovieStarted)
            {
                SetUpOperation();
                return;
            }

            MovieStarted = true;
        }
    }
    else if (InDemo == 0)
    {
        // The movie is over: its window goes, and the closing art shows (PaintLook).
        PlayMovie = false;

        if (SmackerWindow != nullptr)
        {
            RemoveChild(*SmackerWindow);
        }
    }
}

auto MCBriefingScreen::Draw() -> void
{
    // The original drew nothing here; the screen now draws its picture and the shared places in the frame pass.
    if (Lport()->ViewOpen())
    {
        PaintLook(Lport()->Frame());
        GlobalLog()->DrawScreenChrome(*this, Lport()->Frame());
    }
}

auto MCBriefingScreen::Destroy() -> void
{
    StopSmackerMovies();
    ScreenWindow()->RemoveChild(*this);
    ClearLook();
    MapPicture.reset();
    ChatBlinkPort.reset();
    ChatRegularPort.reset();
    EmptySlot.reset();
    UndeployedMechs.clear();
    MissionPort.reset();
    SmackerWindow.reset();
    DeployPane.reset();

    if (MissionPane != nullptr)
    {
        MissionPane->ClearDisplayPort();
        MissionPane.reset();
    }

    OperationPicture.reset();
    MCLogObject::Destroy();
}

auto MCBriefingScreen::MpCalcTonnages() -> void
{
    // A lance counts once one of its slots holds a unit (LanceTons); the labels show each (PaintLook).
    CurDeployTonnage = 0;

    for (int32_t lance = 0; lance < 3; lance++)
    {
        CurDeployTonnage += LanceTons(lance);
    }

    if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
    {
        // Each peer's DeploySlots holds its own units and DropSlots holds teammate deployments. Co-op shares the
        // campaign mission's full squad tonnage limit, so include those remote units in the local drop check too.
        for (const auto& lance : GlobalLog()->DropSlots)
        {
            for (const MCDropSlot& slot : lance)
            {
                if (const std::shared_ptr<MCLogPart> part = slot.Part.lock();
                    part != nullptr && part->CommanderID != MultiPlayer()->CheckInId)
                {
                    CurDeployTonnage += static_cast<int32_t>(part->CurTonnage);
                }
            }
        }
    }

    DrawTonnageBar();
}

auto MCBriefingScreen::CalcTonnages() -> void
{
    if (MultiPlayer() != nullptr)
    {
        MpCalcTonnages();
        return;
    }

    // The labels show each lance's tonnage (PaintLook).
    CurDeployTonnage = LanceTons(0);

    if (GlobalLog()->LocalDropSlot[4] != 0)
    {
        CurDeployTonnage += LanceTons(1);

        if (GlobalLog()->LocalDropSlot[8] != 0)
        {
            CurDeployTonnage += LanceTons(2);
        }
    }

    DrawTonnageBar();
}

auto MCBriefingScreen::DrawTonnageBar() -> void
{
    // Port: the bar and the launch button are drawn each frame (PaintLook) with the figures of now; a new figure ends
    // a press shown on the launch button (the original painted it up again).
    if (!ButtonsLocked)
    {
        LaunchPressed = false;
    }
}

auto MCBriefingScreen::PaintTonnageBar(const MCPane& target, int32_t maxTons, int32_t tons, bool hammerDown) -> void
{
    if (const std::shared_ptr<MCLogPort> art = LogScreenArt("lsbdf07.tga"))
    {
        art->CopyTo(target, 0x157, 0x13f, false);
    }

    std::string text = std::to_string(maxTons);
    int32_t width = BlueFont->Width(text.c_str());
    std::shared_ptr<MCGuiFont> font = !hammerDown ? YellowDropFont : RedFont;
    font->WriteString(target, 0x1d9 - width, 0x13f, text.c_str(), -1);
    text = std::to_string(tons);

    if (maxTons < tons)
    {
        width = RedFont->Width(text.c_str());
        font = RedFont;
    }
    else
    {
        width = BlueFont->Width(text.c_str());
        font = YellowDropFont;
    }

    font->WriteString(target, 0x1d9 - width, 0x149, text.c_str(), -1);

    // Port fix: with no limit the original's bar width was the x87 integer indefinite (a negative port width).
    int32_t barWidth = 0;

    if (maxTons != 0)
    {
        barWidth = static_cast<int32_t>(static_cast<double>(tons) / maxTons * 149.0);
    }

    if (barWidth != 0)
    {
        barWidth = std::min(barWidth, 0x95);
        MCLogBlockPort bar(target, 0x15b, 0x155, barWidth, 0xe, true);

        if (const std::shared_ptr<MCLogPort> art = LogScreenArt("lsbdf05.tga"))
        {
            art->CopyTo(bar.Frame(), 0, 0, false);
        }
    }
}

auto MCBriefingScreen::ShowHoverHelp(int32_t xPos, int32_t yPos) -> void
{
    GuiSystem().SetCurrentCursor(static_cast<MCCursorType>(0));
    GlobalLog()->DrawScreenButtons();
    const POINT point{xPos, yPos};

    // The help for the drop slot under the mouse (empty or filled), if any.
    auto slotHelp = [&point, this]() -> std::optional<uint32_t>
    {
        for (int32_t lance = 0; lance < 3; lance++)
        {
            for (int32_t slot = 0; slot < 4; slot++)
            {
                if (GlobalLog()->LocalDropSlot[lance * 4 + slot] == 0)
                {
                    break;
                }

                if (PtInRect(SlotRects[static_cast<size_t>(lance * 4 + slot)], point) != 0)
                {
                    const auto& deploy = GlobalLog()->DeploySlots[lance][slot];
                    return deploy.Unit < 0 && deploy.Vehicle < 0 ? 0x20u : 0x21u;
                }
            }
        }

        return std::nullopt;
    };

    if (Inside(point, 2, 2, 0xd0, 0xd))
    {
        ShowHelp(0x1d);
    }
    else if (Inside(point, 2, 0x10, 0xd0, 0x21))
    {
        ShowHelp(0x286);
        MCLogistics::HoverScreenButton(*this, 0);
    }
    else if (Inside(point, 2, 0x22, 0xd0, 0x33))
    {
        ShowHelp(0x1e);
    }
    else if (Inside(point, 2, 0x34, 0xd0, 0x45))
    {
        ShowHelp(0x41);

        if (!DeploymentEditsLocked())
        {
            MCLogistics::HoverScreenButton(*this, 2);
        }
    }
    else if (Inside(point, 2, 0x46, 0xd0, 0x57))
    {
        ShowHelp(0x42);

        if (!DeploymentEditsLocked())
        {
            MCLogistics::HoverScreenButton(*this, 3);
        }
    }
    else if (Inside(point, 0x20c, 2, 0x24d, 0xd))
    {
        ShowHelp(0x1f);
    }
    else if (const std::optional<uint32_t> slotText =
                 Inside(point, 0xde, 0x1a, 0x14a, 0x164) ? slotHelp() : std::nullopt)
    {
        ShowHelp(*slotText);
    }
    else if (Inside(point, 0x20d, 0x148, 0x26a, 0x15a))
    {
        ShowHelp(0x22);
    }
    else if (Inside(point, 0xd3, 0x16f, 0x27f, 0x1df))
    {
        ShowHelp(0x23);
    }
    else if (Inside(point, 7, 0x15d, 0xcb, 0x1d8))
    {
        ShowHelp(0x24);
    }
    else if (Inside(point, 0xc2, 0x67, 0xcf, 0xde))
    {
        ShowHelp(CurrentTab == OperationTab ? 0x26 : 0x27);
    }
    else if (Inside(point, 0xc2, 0xe0, 0xcf, 0x14a))
    {
        if (CurrentTab != MissionTab)
        {
            ShowHelp(0x28);
        }
    }
    else
    {
        GlobalLog()->Ticker->SetString({});
    }
}

auto MCBriefingScreen::HandleClick(int32_t xPos, int32_t yPos) -> void
{
    const POINT point{xPos, yPos};
    GlobalLog()->LogTabClick(xPos, yPos);

    if (!DeploymentEditsLocked() && Inside(point, 2, 0x34, 0xd1, 0x45))
    {
        GlobalLog()->SetUpPurchaseScreen(true);
        return;
    }

    if (!DeploymentEditsLocked() && Inside(point, 2, 0x46, 0xd1, 0x57))
    {
        GlobalLog()->SetUpRepairScreen(true);
        return;
    }

    if (Inside(point, 2, 0x10, 0xd1, 0x21))
    {
        if (MultiPlayer() == nullptr)
        {
            StopSmackerMovies();
            SoundSystem()->PlayInterfaceSample(0x36);
            GlobalLog()->SetUpMainScreen(false);
            return;
        }

        GlobalLog()->OpenMainMenuFromLogistics();
        return;
    }

    // The tabs.
    if (Inside(point, 0xc2, 0x67, 0xd1, 0xde))
    {
        SoundSystem()->PlayInterfaceSample(0x36);
        SetUpOperation();
        return;
    }

    if (Inside(point, 0xc2, 0xdf, 0xd1, 0x14a))
    {
        SoundSystem()->PlayInterfaceSample(0x36);
        SetUpMission();
        return;
    }

    if (!ButtonsLocked && Inside(point, 0x205, 0x14a, 0x270, 0x15c))
    {
        Launch();
    }
}

auto MCBriefingScreen::DeploymentEditsLocked() const -> bool
{
    const auto multiplayer = MultiPlayer();
    return ButtonsLocked || (multiplayer != nullptr && multiplayer->CooperativeCampaign &&
                             (multiplayer->PrepareScenarioReceived ||
                              multiplayer->IsReadyForBattle(multiplayer->CheckInId)));
}

auto MCBriefingScreen::Launch() -> void
{
    if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
    {
        if (MultiPlayer()->PrepareScenarioReceived)
        {
            return;
        }

        if (MultiPlayer()->IsReadyForBattle(MultiPlayer()->CheckInId))
        {
            if (MultiPlayer()->CampaignUnreadyCooldownActive(MultiPlayer()->CheckInId))
            {
                LogCooperativeCampaignDiagnostic(std::format(
                    "MCBriefingScreen: ignored unready click during {}ms cooldown for player {}",
                    MCMultiPlayer::CampaignReadyCooldown.count(), MultiPlayer()->SessionManager->MyPlayer()->Name));
                return;
            }

            MultiPlayer()->SendReadyForBattle(false);
            LaunchPressed = false;
            UpdateDisplay(false, false, 0, false, 0);
            return;
        }

        LogCooperativeCampaignDiagnostic(std::format(
            "MCBriefingScreen: player {} (check-in {}) requested launch with {} tons, max {} tons, assigned {}",
            MultiPlayer()->SessionManager->MyPlayer()->Name, MultiPlayer()->CheckInId, CurDeployTonnage,
            MaxDeployTonnage, GlobalLog()->RequiredAssigned()));
    }

    const bool emptyCoopGuest = MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign &&
                                !MultiPlayer()->IsHost;

    if ((!emptyCoopGuest && CurDeployTonnage == 0) ||
        ((MaxDeployTonnage < CurDeployTonnage || GlobalLog()->RequiredAssigned() == 0) && GlobalLog()->HammerDown == 0))
    {
        if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
        {
            LogCooperativeCampaignDiagnostic("MCBriefingScreen: launch rejected by deployment validation");
        }

        SoundSystem()->PlayBettySample(0x1b);
        return;
    }

    if (MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign)
    {
        const bool hasDeployedUnit = std::ranges::any_of(
            GlobalLog()->DeploySlots, [](const auto& lance)
            {
                return std::ranges::any_of(lance, [](const auto& slot)
                                           { return slot.Unit >= 0 || slot.Vehicle >= 0; });
            });

        // Guests can own no units when the host keeps the whole starting force. They still need to signal that they
        // are ready, so only require a local deployed unit from the host who can validate the shared force.
        if (MultiPlayer()->IsHost && !hasDeployedUnit)
        {
            LogCooperativeCampaignDiagnostic("MCBriefingScreen: launch rejected because no co-op unit is deployed");
            GlobalLog()->Ticker->SetString("Deploy an assigned unit before readying.");
            SoundSystem()->PlayBettySample(0x1b);
            return;
        }
    }

    LaunchPressed = true;
    UpdateDisplay(false, false, 0, false, 0);

    if (MultiPlayer() == nullptr)
    {
        // Everything the player owns must fit the save.
        const int32_t units = GlobalLog()->ForceVehicleList->GetVehicleCount() +
                              GlobalLog()->ForceMechList->GetMechCount() + GlobalLog()->VehicleList->GetVehicleCount() +
                              GlobalLog()->MechList->GetMechCount();

        if (units <= MaxOwnedUnits)
        {
            SoundSystem()->PlayInterfaceSample(0x3a);
            Mission()->RequestScenario(Mission()->Scenarios[Mission()->CurrentScenario]);
            return;
        }

        SoundSystem()->PlayInterfaceSample(0x33);
        ShowLogMessage(
            MCFormatPrintf(LoadGameString(0x373, 0xfe).c_str(), units, MaxOwnedUnits, units - MaxOwnedUnits));
        return;
    }

    if (MultiPlayer()->CooperativeCampaign)
    {
        LaunchPressed = false;
    }
    else
    {
        ButtonsLocked = true;
    }
    if (MultiPlayer()->SendReadyForBattle() != 0)
    {
        return;
    }

    if (!MultiPlayer()->CooperativeCampaign)
    {
        std::string text =
            MCFormatPrintf(LoadGameString(0x379, 199).c_str(), MultiPlayer()->SessionManager->MyPlayer()->Name.c_str());
        // The original's 304-byte buffer.
        text.resize(std::min<size_t>(text.size(), 303));
        MultiPlayer()->SendChat(0, text.data());
    }
}

auto MCBriefingScreen::HandleEvent(MCGuiEvent& event) -> void
{
    if (GlobalLog()->CurrentScreen().get() != this)
    {
        return;
    }

    if (event.Key == 0 && event.Type != 0x13)
    {
        ShowHoverHelp(event.X, event.Y);
    }

    if (event.Type == 9)
    {
        // Ctrl+Alt+= : a thousand resource points.
        const bool ctrlAlt = MCInput::GetAsyncKeyState(VK_CONTROL) != 0 && MCInput::GetAsyncKeyState(VK_MENU) != 0;

        if (MultiPlayer() == nullptr && CheatsOn != 0 && event.Key == 0xbb && ctrlAlt)
        {
            ResourcePoints += 1000;
        }
    }

    switch (event.Type)
    {
        case 1:
        {
            HandleClick(event.X - GlobalX(), event.Y - GlobalY());
            return;
        }
        case 4:
        {
            // The launch button shows up again once let go (unless a multiplayer launch locked it).
            LaunchPressed = false;
            return;
        }
        case 8:
        {
            if (event.Key == 0x1b && MovieOver == 0)
            {
                StopSmackerMovies();
                return;
            }

            GlobalLog()->ProcessCheatCode(event.ScanCode);
            return;
        }
        case 0x13:
        {
            if (event.Data == MovieDelayTimer)
            {
                // The operation movie's start delay.
                PlayMovie = true;
                GuiSystem().RemoveTimer(*this, MovieDelayTimer);
                SetUpOperation();
                return;
            }

            if (event.Data == ChatBlinkTimer)
            {
                // The chat button blinks (PaintLook draws it).
                ChatBlinkOn = !ChatBlinkOn;
            }
            break;
        }
        default:
            break;
    }
}

auto MCBriefingScreen::ShowGuiWindow(bool show) -> void
{
    const bool paneShown = MovieOver != 0;
    ShowWindow = show;

    if (paneShown)
    {
        MissionPane->ShowGuiWindow(show);
    }

    DeployPane->ShowGuiWindow(show);
}

auto MCBriefingScreen::SetUpOperation() -> void
{
    GlobalLog()->AutoPlayMovie = false;
    MovieOver = 0;

    if (MultiPlayer() == nullptr)
    {
        OperationShown = true;

        if (!PlayMovie)
        {
            GuiSystem().AddTimer(weak_from_this(), MovieDelayTimer, 500, 0, 0, false);
        }
    }
    else
    {
        // Multiplayer: the tab is the chat, which stops every chat button blinking.
        MovieOver = -1;

        if (ChatBlinking)
        {
            GuiSystem().RemoveTimer(*this, ChatBlinkTimer);
            ChatTimerOn = false;
            ChatBlinking = false;
        }

        if (GlobalLog()->PurchaseScreen->ChatBlinking)
        {
            GuiSystem().RemoveTimer(*GlobalLog()->PurchaseScreen, 7);
            GlobalLog()->PurchaseScreen->ChatBlinking = false;
        }

        if (GlobalLog()->RepairScreen->ChatBlinking)
        {
            GuiSystem().RemoveTimer(*GlobalLog()->RepairScreen, 8);
            GlobalLog()->RepairScreen->ChatBlinking = false;
        }

        ChatBlinkOn = false;
        GlobalLog()->ChatWindow->ShowGuiWindow(true);
    }

    MissionPane->ShowGuiWindow(false);
    StopSmackerMovies();
    CurrentTab = OperationTab;

    if (!PlayMovie || MultiPlayer() != nullptr)
    {
        return;
    }

    if (OperationPicture != nullptr)
    {
        OperationPictureShown = true;
        SoundSystem()->PlayBettySample(0x1a);

        while (SoundSystem()->IsChannelPlaying(0xe) != 0)
        {
            UpdateDisplay(false, false, 0, false, 0);
        }

        if (MultiPlayer() != nullptr)
        {
            return;
        }
    }

    if (!GlobalLog()->OperationCinema.empty())
    {
        std::unique_ptr<MCSmackTag> movie =
            SmackOpen(GamePath(MoviePath, GlobalLog()->OperationCinema, ".smk").c_str(), 0xfe000, -1);

        // Port fix: a missing movie is skipped (the original read the null handle's size).
        if (movie == nullptr)
        {
            return;
        }

        SmackerWindow = MCMakeGui<MCGuiSmackerWindow>();
        const RECT area{0xc, 0x6f, movie->Player->Width(), movie->Player->Height()};
        SmackerWindow->Init(area, {});
        AddChild(SmackerWindow);
        SmackerWindow->StartSmackerMovie(std::move(movie), false);
        SmackerWindow->Draw();
    }
}

auto MCBriefingScreen::SetUpMission() -> void
{
    // The tab's art is drawn from currentTab (PaintLook).
    CurrentTab = MissionTab;

    if (MultiPlayer() == nullptr)
    {
        StopSmackerMovies();
    }
    else
    {
        GlobalLog()->ChatWindow->ShowGuiWindow(false);
    }

    MissionPane->SetDisplayPort(MissionPort, false);
    MissionPane->ShowGuiWindow(true);
}

auto MCBriefingScreen::SetUpCooperativeMission() -> void
{
    // What SetUpOperation settles for a multiplayer briefing (no operation movie is pending, so the panes show),
    // without opening the chat or ending the blinking of its buttons.
    GlobalLog()->AutoPlayMovie = false;
    MovieOver = -1;
    StopSmackerMovies();
    SetUpMission();
}

auto MCBriefingScreen::StopSmackerMovies() -> void
{
    if (SmackerWindow == nullptr)
    {
        return;
    }

    RemoveChild(*SmackerWindow);
    SmackerWindow->EndSmackerMovie();
    SmackerWindow.reset();
    PlayMovie = false;
}

auto MCBriefingScreen::SetUpDeploy() -> void
{
    MCScrollPane& pane = *DeployPane;

    for (int32_t count = pane.NumberOfChildren(); count > 0; count--)
    {
        pane.RemoveChild(*pane.Child(0));
    }

    // Blocks of units still waiting are rebuilt; placed units keep theirs (redrawn).
    UndeployedMechs.clear();
    int32_t index = 0;
    const bool cooperativeCampaign = MultiPlayer() != nullptr && MultiPlayer()->CooperativeCampaign;
    const uint32_t localPlayerId = cooperativeCampaign ? MultiPlayer()->SessionManager->MyPlayer()->Id : 0;
    int32_t undeployedVehicles = 0;

    for (const std::shared_ptr<MCLogMech>& mech : GlobalLog()->ForceMechList->Mechs)
    {
        const int32_t mechIndex = index++;

        if (cooperativeCampaign)
        {
            const bool visibleToPlayer = true;
            std::shared_ptr<MCLogWarrior> pilot;
            if (mech->PilotIndex >= 0)
            {
                GlobalLog()->AssignedWarriorList->GetWarriorInfo(mech->PilotIndex, pilot);
            }
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: deployment mech card index={} profile={} owner={} slot={} local={} visible={} "
                "deployed={} pilotIndex={} pilot={}",
                mechIndex, mech->FileName, mech->CooperativeOwnerID, mech->CooperativeOwnerSlot, localPlayerId,
                visibleToPlayer, mech->Deployed, mech->PilotIndex,
                pilot != nullptr ? pilot->Callsign : std::string("<none>")));
        }

        if (mech->PilotIndex < 0)
        {
            continue;
        }

        if (!mech->Deployed)
        {
            MCMechBriefBlock::Discard(mech->BriefBlock);
            UndeployedMechs.push_back(mechIndex);
        }
        else
        {
            mech->BriefBlock->DrawBackground();
        }
    }

    for (const std::shared_ptr<MCLogVehicle>& vehicle : GlobalLog()->ForceVehicleList->Vehicles)
    {
        if (cooperativeCampaign)
        {
            const bool visibleToPlayer = true;
            LogCooperativeCampaignDiagnostic(std::format(
                "MCLogistics: deployment vehicle card profile={} owner={} slot={} local={} visible={} deployed={}",
                vehicle->FileName, vehicle->CooperativeOwnerID, vehicle->CooperativeOwnerSlot, localPlayerId,
                visibleToPlayer, vehicle->Deployed));
        }

        // A vehicle that needs a campaign pilot waits in the force until it has one.
        if (vehicle->Deployed == 0)
        {
            if (!GlobalLog()->CanDeployVehicle(*vehicle))
            {
                continue;
            }

            MCMechBriefBlock::Discard(vehicle->BriefBlock);
            ++undeployedVehicles;
        }
        else
        {
            vehicle->BriefBlock->DrawBackground();
        }
    }

    // Three blocks a row.
    const auto mechCount = static_cast<int32_t>(UndeployedMechs.size());
    const int32_t blocks = undeployedVehicles + mechCount;
    int32_t height = pane.Height();

    if (blocks >= 7)
    {
        height = (blocks / 3 + 1) * 0x34;

        if (blocks % 3 == 0)
        {
            height -= 0x34;
        }
    }

    // Port: the pane's blocks are drawn into it each frame (the original painted each into this picture).
    auto port = std::make_shared<MCLogPort>();
    port->InitView(0xc5, height);
    port->DrawContent = [weakPane = std::weak_ptr<MCScrollPane>(DeployPane)](MCGuiPort& view)
    {
        VfxPaneWipe(view.Frame(), 0x10);
        const std::shared_ptr<MCScrollPane> pane = weakPane.lock();

        if (pane == nullptr)
        {
            return;
        }

        const int32_t scroll = pane->GetScrollOffset();

        for (int32_t i = 0; i < pane->NumberOfChildren(); i++)
        {
            const auto brief = std::static_pointer_cast<MCMechBriefBlock>(pane->Child(i));
            brief->PaintBlock(view.Frame(), brief->X(), brief->Y() + scroll, false);
        }
    };

    const int32_t sliderPos = pane.SliderPos;
    pane.SetDisplayPort(std::move(port), true);
    int32_t block = 0;

    // The blocks' places: three a row.
    auto blockX = [&block]() { return (block % 3) * 0x38 + 4; };
    auto blockY = [&block]() { return (block / 3) * 0x34 + 3; };

    for (; block < mechCount; block++)
    {
        std::shared_ptr<MCLogMech> mech;
        GlobalLog()->ForceMechList->GetMechInfo(UndeployedMechs[static_cast<size_t>(block)], mech);
        MCMechBriefBlock::Create(mech, pane, blockX(), blockY());
    }

    for (const std::shared_ptr<MCLogVehicle>& vehicle : GlobalLog()->ForceVehicleList->Vehicles)
    {
        if (vehicle->Deployed != 0 || !GlobalLog()->CanDeployVehicle(*vehicle))
        {
            continue;
        }

        MCMechBriefBlock::Create(vehicle, pane, blockX(), blockY());
        ++block;
    }

    pane.SetSliderPos(sliderPos);
}
