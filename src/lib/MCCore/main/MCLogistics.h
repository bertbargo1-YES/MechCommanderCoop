#pragma once

// Original source: mcx\logistics.cpp, the logistics (between-missions) layer: the player's mechs, vehicles, pilots
// and components, the screens that buy, repair and deploy them, campaign loading and saving, and the multiplayer
// force exchange.

#include "gui/MCGuiOwned.h"
#include "logistics/MCDragIcon.h"
#include "logistics/MCLogObject.h"
#include "main/MCDropSlot.h"
#include "main/MCInventoryList.h"
#include "main/MCLogMechList.h"
#include "main/MCLogVehicleList.h"
#include "main/MCLogWarriorList.h"
#include "main/MCMPPlayerLights.h"
#include "platform/MCRegisteredBlock.h"

#include <unordered_map>

class MCBriefingScreen;
class MCFidpMessage;
class MCFitIniFile;
class MCLogChatWindow;
class MCLogPart;
class MCPacketFile;
struct MCPane;
class MCPurchaseDlg;
class MCPurchaseScreen;
class MCPurMechList;
class MCPurPilotList;
class MCPurVehicleList;
class MCRefitDialog;
class MCRepairScreen;
class MCReusableDialog;
class MCSessionScreen;
class MCSplashScreen;
class MCTicker;
enum class MCCampaignPurchaseKind : uint8_t;
struct MCDeployForce;

/// <summary>
/// The logistics layer: every screen (main menu, multiplayer, load/save, preferences, briefing, purchase, repair,
/// session), the player's force and inventory, the art they share; it runs campaign loading/saving and the
/// multiplayer force exchange. One instance, <see cref="GlobalLog"/>, owned by the mission (shared, so the global
/// refers to it by weak_ptr).
/// </summary>
/// <remarks>
/// Original source: <c>logistics.cpp</c>, 0x1908 bytes (allocated in <c>mission.cpp</c>). The original's
/// <c>init</c> is <see cref="Start"/> (the empty object is what tests build), its <c>destroy</c> the destructor.
/// </remarks>
class MCLogistics : public std::enable_shared_from_this<MCLogistics>
{
public:
    /// <summary>The drop zone's lances.</summary>
    static constexpr size_t NumLances = 3;
    /// <summary>The slots of a lance.</summary>
    static constexpr size_t LanceSlots = 4;
    /// <summary>The drop slots (three lances of four: the force size, a game rule).</summary>
    static constexpr size_t NumDropSlots = NumLances * LanceSlots;
    /// <summary>The drop zones a mission has at most: three for each side (asserted when read).</summary>
    static constexpr size_t MaxDropZones = 6;
    /// <summary>The players of one side whose units logistics keeps (six players in all, three a side).</summary>
    static constexpr size_t SidePlayers = 3;

    /// <summary>An empty logistics layer: the unit lists and inventories, no screens (tests fill what they need).</summary>
    MCLogistics();

    /// <summary>
    /// Takes down what <see cref="Start"/> made (multiplayer state, art, dialogs, lists and screens, in the original's
    /// order), then the rest.
    /// </summary>
    ~MCLogistics();

    MCLogistics(const MCLogistics&) = delete;
    MCLogistics& operator=(const MCLogistics&) = delete;

    /// <summary>
    /// Makes every screen and dialog, loads the shared art, shapes and sort tables, and shows the main screen (or the
    /// ready room when launched from a lobby). Makes this the <see cref="GlobalLog"/> (it must be shared).
    /// </summary>
    void Start();

    /// <summary>Draws the damage state of location <paramref name="location"/> of a mech into <paramref name="port"/>.</summary>
    static void DrawMechBodyLoc(MCLogMech& mech, int32_t location, MCLogPort& port, int32_t xPos, int32_t yPos);

    /// <summary>Draws the damage state of location <paramref name="location"/> of a vehicle into <paramref name="port"/>.</summary>
    static void DrawVehicleBodyLoc(MCLogVehicle& vehicle, int32_t location, MCLogPort& port, int32_t xPos,
                                   int32_t yPos);

    /// <summary>Makes the multiplayer lists and drop slots and reads the net mech/warrior/vehicle lists.</summary>
    void InitializeMultiplayer();

    /// <summary>Frees what <see cref="InitializeMultiplayer"/> made.</summary>
    void DestroyMultiplayer();

    /// <summary>
    /// Port: makes the ready lights (the session screen made them when it opened) for the players <paramref name="sortedIds"/>,
    /// all on a team, for a match that never showed the session screen.
    /// </summary>
    void SetUpPlayerLights(std::span<const uint32_t> sortedIds);

    /// <summary>Shows or hides the current logistics screen (activating the logistics palette when <paramref name="redraw"/>).</summary>
    void ShowLogScreen(bool show, bool redraw) const;

    /// <summary>
    /// Switches to the main screen; leaving a multiplayer game takes the session down. <paramref name="fromMenu"/>:
    /// the main menu's own return, which keeps <see cref="PreviousState"/>.
    /// </summary>
    int32_t SetUpMainScreen(bool fromMenu);

    /// <summary>
    /// Whether this machine is the host of a running co-op campaign session. Its logistics MAIN MENU button then opens
    /// the original main menu (save, load, options, return, quit) over the session instead of leaving it, and the menu
    /// screens' cancel and return keep the session up. Co-op sessions are always launched from a lobby, so leaving one
    /// still means quitting the game.
    /// </summary>
    static bool HostsCooperativeSession();

    /// <summary>
    /// Whether this machine is in a running co-op campaign session, as its host or as a guest. A guest's logistics
    /// MAIN MENU button opens the main menu over the session too (user request, 2026-11-14): there a guest reaches the
    /// preferences (all but the difficulty, which is the host's) with the controls, returns to the game, or quits;
    /// everything else on the menu is the host's and is greyed out.
    /// </summary>
    static bool InCooperativeSession();

    /// <summary>
    /// The logistics screens' MAIN MENU button in a multiplayer game: the host of a co-op session opens the main menu
    /// over its session; any other player is asked whether to leave.
    /// </summary>
    void OpenMainMenuFromLogistics();

    /// <summary>
    /// Diagnostic (co-op): logs a click on a logistics screen's column of screen buttons (the point local to the
    /// screen), with the button it falls on (<see cref="MCLogScreenTabAt"/>) and whether a window had the mouse
    /// grabbed or was modal at the time. Other clicks log nothing.
    /// </summary>
    void LogTabClick(int32_t xPos, int32_t yPos) const;

    /// <summary>
    /// Diagnostic (co-op): logs a click at screen point (<paramref name="xPos"/>, <paramref name="yPos"/>) on the
    /// column of screen buttons of the briefing, purchasing or Mech Bay screen that is not going to that screen:
    /// <paramref name="target"/> is the window the click goes to (another one, or one holding the mouse), and
    /// <paramref name="underModal"/> is false when a modal window keeps it from being delivered at all.
    /// </summary>
    void LogUndeliveredTabClick(int32_t xPos, int32_t yPos, MCGuiObject* target, bool underModal) const;

    /// <summary>
    /// Reads the campaign's purchase file <paramref name="purchaseFile"/>: the costs, the campaign briefing, the
    /// current mission's purchase file, cinema and operation; then sets up the shop from <paramref name="file"/>.
    /// </summary>
    /// <returns>The current mission's purchase file.</returns>
    std::string SetUpCampaignPurchasing(std::string_view purchaseFile, MCPacketFile& file);

    /// <summary>Sets up what can be bought in a multiplayer game.</summary>
    void SetUpMPPurchasing(std::string_view purchaseFile);

    /// <summary>
    /// The shop file whose vehicle roster stands in for the original campaign's vehicle selection while the pilotable
    /// vehicles are tested: the instant-action shop's (<c>ispur</c>; <c>clanpur</c> lists the same vehicles).
    /// </summary>
    static constexpr std::string_view CampaignVehicleShopFile = "ispur";

    /// <summary>
    /// Replaces the original campaign's vehicle selection with mission unlocks and temporary offers.
    /// Saved quantities are preserved for the same mission, with earlier stock versions converted by purchases made.
    /// Only the vehicle shop changes; company vehicles and the other shop lists are untouched.
    /// </summary>
    /// <returns>The number of vehicle types now for sale, or -1 when the shop was left as it was.</returns>
    int32_t ApplyCampaignVehicleShop(std::string_view shopFile = CampaignVehicleShopFile, bool preserveStock = false,
                                     int32_t savedStockVersion = 3);

    /// <summary>Sets up what can be bought from a campaign's purchase packet (its last).</summary>
    void SetUpPurchasing(MCPacketFile& file);

    /// <summary>Changes what can be bought by an old-style purchase file (counts added to the shop's).</summary>
    void SetUpOldPurchasing(std::string_view purchaseFile) const;

    /// <summary>Switches to the purchase screen (with the slide when <paramref name="animate"/>).</summary>
    int32_t SetUpPurchaseScreen(bool animate);

    /// <summary>
    /// Painted the screen switch buttons on the current screen: each normal, the current screen's grayed, none lit.
    /// Port: the buttons are drawn each frame (<see cref="DrawScreenChrome"/>); this puts out the lit one.
    /// </summary>
    void DrawScreenButtons() const;

    /// <summary>
    /// Port: screen button <paramref name="button"/> of <paramref name="screen"/> is under the mouse and shows lit
    /// (the original copied the lit picture over it).
    /// </summary>
    static void HoverScreenButton(MCLogObject& screen, int32_t button);

    /// <summary>
    /// Port: draws the shared places of <paramref name="screen"/> from the state (<see cref="MCLogScreenChrome"/>): the
    /// multiplayer lights' backing, the screen buttons, the ticker line, the resource points and the clock.
    /// </summary>
    void DrawScreenChrome(MCLogObject& screen, const MCPane& target);

    /// <summary>Switches to the briefing screen (with the slide when <paramref name="animate"/>).</summary>
    int32_t SetUpBriefingScreen(bool animate);

    /// <summary>Switches to the multiplayer session screen.</summary>
    int32_t SetUpSessionScreen();

    /// <summary>Switches to the repair screen (with the slide when <paramref name="animate"/>).</summary>
    int32_t SetUpRepairScreen(bool animate);

    /// <summary>Loads a multiplayer quick-start force (mechs, pilots, vehicles) from <paramref name="file"/>.</summary>
    void LoadQuickStart(MCFitIniFile& file);

    /// <summary>Saves the campaign as <paramref name="fileName"/>.</summary>
    static int32_t SaveCampaign(std::string_view fileName);

    /// <summary>
    /// Loads a campaign (or a saved game) and its force: save <paramref name="saveName"/> with extension
    /// <paramref name="extension"/>; <paramref name="newCampaign"/> starts one, <paramref name="loadForce"/> reloads
    /// the force without the time passing.
    /// </summary>
    int32_t LoadCampaign(std::string_view saveName, std::string_view extension, bool newCampaign, bool loadForce,
                         std::string_view cooperativeScenario = {});

    /// <summary>Writes the deployed force into the mission's start file <paramref name="startFile"/> and the profiles.</summary>
    int32_t PrepareScenario(std::string_view scenarioName, std::string_view startFile);

    /// <summary>Gives mech <paramref name="mechIndex"/> pilot <paramref name="pilotIndex"/> (a negative one takes it off).</summary>
    void SetPilot(int32_t mechIndex, int32_t pilotIndex, bool synchronizeCoop = true,
                  bool authoritativeCoopUpdate = false) const;

    /// <summary>
    /// Gives force vehicle <paramref name="vehicleIndex"/> pilot <paramref name="pilotIndex"/> (a negative one takes it
    /// off), as <see cref="SetPilot"/> does for a mech. Only a vehicle that requires a campaign pilot takes one, and a
    /// pilot already in another unit (mech or vehicle) is refused.
    /// </summary>
    void SetVehiclePilot(int32_t vehicleIndex, int32_t pilotIndex, bool synchronizeCoop = true,
                         bool authoritativeCoopUpdate = false) const;

    /// <summary>
    /// Applies a co-op mission's vehicle results to the force: each deployed company vehicle named in the results'
    /// <c>VehicleResults</c> block (by company id) comes home undeployed with the condition it ended in and keeps its
    /// pilot; every other deployed vehicle was destroyed and is removed, and its campaign pilot is released from the
    /// assigned list back to the roster (a dead pilot is then removed by the roster's own casualty pass).
    /// </summary>
    void ApplyCooperativeVehicleResults(MCFitIniFile& results);

    /// <summary>
    /// Whether company vehicles take campaign pilots in the game being set up: the co-op campaign only (the
    /// single-player campaign, player-versus-player and instant-action matches keep the original vehicle crews).
    /// </summary>
    bool CampaignVehiclesNeedPilots() const;

    /// <summary>Whether <paramref name="vehicle"/> may be placed in a drop slot (a campaign vehicle that needs a pilot has one).</summary>
    bool CanDeployVehicle(const MCLogVehicle& vehicle) const;

    /// <summary>
    /// Takes the campaign pilot off force vehicle <paramref name="vehicleIndex"/> and back to the roster (the pilot goes
    /// back to the unassigned list; the indexes of the others close up). Call it before the vehicle leaves the force.
    /// </summary>
    /// <returns>False when the vehicle's pilot index names nobody; true when it had none or the pilot was released.</returns>
    bool ReleaseVehiclePilot(int32_t vehicleIndex, bool synchronizeCoop = false) const;

    /// <summary>
    /// Whether assigned pilot <paramref name="pilotIndex"/> is already the pilot of a force mech or force vehicle other
    /// than <paramref name="except"/>: a pilot can occupy only one unit across both lists.
    /// </summary>
    bool PilotInOtherUnit(int32_t pilotIndex, const MCLogPart* except) const;

    /// <summary>Moves assigned mechs into the force list and unassigned ones back, then renumbers their rows.</summary>
    void ReorderMechs() const;

    /// <summary>As <see cref="ReorderMechs"/> for vehicles.</summary>
    void ReorderVehicles() const;

    /// <summary>
    /// Takes a mech that is being sold out of the company. It sits in the force list for its drag
    /// (MCMechInventoryBlock). Port fix (co-op, code review): the original takes it out of the
    /// force by its index and then reorders, and in a co-op campaign, where the drop slots follow their units,
    /// <see cref="ReorderMechs"/> then remembered each slot's unit from indices one too high behind the sold mech (a
    /// slot named the next mech, the last one an index past the force). There the mech goes back to the reserve first,
    /// while every index is right, and leaves from there. Single player keeps the original's steps.
    /// </summary>
    void RemoveSoldMech(const std::shared_ptr<MCLogMech>& sold) const;

    /// <summary>As <see cref="RemoveSoldMech"/> for a vehicle.</summary>
    void RemoveSoldVehicle(const std::shared_ptr<MCLogVehicle>& sold) const;

    /// <summary>Moves assigned pilots into the assigned list and unassigned ones back, then renumbers their rows.</summary>
    void ReorderWarriors() const;

    /// <summary>Shifts the force mechs' pilot indexes from <paramref name="from"/> on by <paramref name="amount"/>.</summary>
    void ShiftPilots(int32_t from, int32_t amount) const;

    /// <summary>Whether every required mech and vehicle is in the drop.</summary>
    bool RequiredAssigned() const;

    /// <summary>Reads the current mission's tonnage, briefing, map and drop zones.</summary>
    void GetCurrentMission();

    /// <summary>Slides from <paramref name="from"/> to <paramref name="to"/> (a screen change).</summary>
    void Transition(MCLogPort& from, MCLogPort& to, int direction) const;

    /// <summary>Darkens <paramref name="port"/> through the fade table.</summary>
    static void Darken(int32_t amount, MCColorTable fadeTable, MCLogPort& port);

    /// <summary>
    /// Port: <see cref="Darken"/> of a <paramref name="width"/> x <paramref name="height"/> block of
    /// <paramref name="port"/> at (<paramref name="xPos"/>, <paramref name="yPos"/>), drawn in place: the fade
    /// table's translate polygon over the block (the original copied the block out, translated it and copied it back,
    /// which comes out the same). On the GPU it is one blended quad.
    /// </summary>
    static void DarkenRect(MCLogPort& port, int32_t xPos, int32_t yPos, int32_t width, int32_t height,
                           MCColorTable fadeTable);

    /// <summary>Renumbers the component inventory's rows.</summary>
    int32_t ReIndexInventory() const;

    /// <summary>Handles a multiplayer "deploy force" message: adds the other player's mech or vehicle to its drop slot.</summary>
    void HandleDeployForceMessage(uint32_t playerID, std::span<const uint8_t> message);

    /// <summary>Handles a multiplayer "remove force" message: empties the other player's drop slot.</summary>
    void HandleRemoveForceMessage(uint32_t playerID, std::span<const uint8_t> message);

    /// <summary>Blinks the chat button and passes a chat message to the chat window.</summary>
    void HandleChatMessage(uint32_t playerID, std::span<const uint8_t> message);

    /// <summary>Shows and sounds a host-confirmed co-op deployment readiness change in the briefing message history.</summary>
    void AnnounceCampaignDeploymentReady(int32_t playerNumber, std::string_view playerName, bool isReady);

    void SendRemoveForceMessage(int lance, int slot) const;

    void SendAddMechMessage(MCLogMech& mech, int lance, int slot) const;

    void SendAddVehicleMessage(MCLogVehicle& vehicle, int lance, int slot) const;

    /// <summary>Host UI: cycle an undeployed campaign unit to the next friendly player and broadcast the change.</summary>
    bool CycleCooperativeUnitOwner(MCLogPart& part, std::optional<uint32_t> newOwnerId = std::nullopt);

    /// <summary>
    /// Host, co-op campaign lobby: a player left, so every unit that player owned goes to the host. Units the player had
    /// deployed come out of their drop slots (on every client) first, since a deployed unit's owner cannot change, and
    /// the units then belong to the host, who can deploy or reassign them.
    /// </summary>
    void ReturnDepartedPlayerUnitsToHost(uint32_t departedPlayerId);

    /// <summary>Applies a validated host ownership message on each peer.</summary>
    bool ApplyCooperativeUnitOwner(uint16_t unitIndex, uint32_t ownerId);

    /// <summary>
    /// Applies a host ownership change to a company unit that is in the reserve (not in the force), found by its
    /// permanent unit ID, and refreshes the Mech Bay rows.
    /// </summary>
    bool ApplyCooperativeReserveUnitOwner(uint32_t unitId, uint32_t ownerId);

    /// <summary>Accepts a campaign owner update only from the session host.</summary>
    void HandleCampaignUnitOwnerMessage(uint32_t playerID, std::span<const uint8_t> message);

    /// <summary>Whether this local player may modify <paramref name="part"/> during co-op campaign Logistics.</summary>
    bool CanEditCooperativeUnit(const MCLogPart& part) const;

    /// <summary>Submits a repaired cooperative unit and its updated shared-wallet balance to the host.</summary>
    bool SyncCooperativeUnitProfile(MCLogPart& part) const;

    /// <summary>Submits a guest's shop purchase request, returning true when the request was sent.</summary>
    bool RequestCampaignPurchase(MCCampaignPurchaseKind kind, std::string_view itemKey, int32_t quantity) const;

    /// <summary>Broadcasts the host's locally applied or accepted shop purchase.</summary>
    void BroadcastCampaignPurchase(MCCampaignPurchaseKind kind, std::string_view itemKey, int32_t quantity,
                                   uint32_t firstMechID = 0, uint16_t mechIDCount = 0) const;

    /// <summary>Validates and applies a guest's shop request on the host.</summary>
    void HandleCampaignPurchaseRequest(uint32_t playerID, std::span<const uint8_t> message);

    /// <summary>Applies a committed shop purchase sent by the session host.</summary>
    void HandleCampaignPurchaseCommit(uint32_t playerID, std::span<const uint8_t> message);

    /// <summary>Whether this player may sell to the shop: anyone outside a co-op campaign, only the host inside one.</summary>
    bool CanSellCooperatively() const;

    /// <summary>Broadcasts the host's committed sale of one company unit, pilot or spare component to every guest.</summary>
    void BroadcastCampaignSale(MCCampaignPurchaseKind kind, uint32_t unitID, uint8_t masterID, uint16_t quantity,
                               std::string_view callsign) const;

    /// <summary>Applies the host's committed sale (removal, spares and the host's wallet) on a guest.</summary>
    void HandleCampaignSaleCommit(uint32_t playerID, std::span<const uint8_t> message);

    /// <summary>Requests or broadcasts a host-authoritative move between the force and company reserve.</summary>
    bool SyncCooperativeMechForceAssignment(MCLogMech& mech, bool assignedToForce) const;

    /// <summary>Validates a guest request to move one owned company mech between reserve and force.</summary>
    void HandleCampaignMechAssignmentRequest(uint32_t playerID, std::span<const uint8_t> message);

    /// <summary>Applies a host-committed reserve/force assignment by stable company mech ID.</summary>
    void HandleCampaignMechAssignmentCommit(uint32_t playerID, std::span<const uint8_t> message);

    /// <summary>Shows the guest that the host rejected a shared shop purchase.</summary>
    void HandleCampaignPurchaseRejected(uint32_t playerID, std::span<const uint8_t> message) const;

    /// <summary>Host validates a guest's updated campaign unit profile and common-stock change.</summary>
    void HandleCampaignUnitProfileRequest(uint32_t playerID, std::span<const uint8_t> message);

    /// <summary>Applies a host-committed campaign unit profile and common-stock change.</summary>
    void HandleCampaignUnitProfileCommit(uint32_t playerID, std::span<const uint8_t> message);

    /// <summary>Sends every locally owned force unit's latest profile before a co-op mission is readied.</summary>
    bool SyncCooperativeCampaignUnitProfiles() const;
    bool ValidateCooperativeCampaignDeployment() const;

    /// <summary>
    /// Host of a co-op session: loads campaign file <paramref name="saveName"/><paramref name="extension"/> (a save
    /// chosen on the load screen opened from the main menu, or with <paramref name="newCampaign"/> the campaign's start
    /// file) in place of the party's company, then sends it to every guest. The session keeps its own working save
    /// (<c>GameConfiguration.Mission</c>): the chosen file is copied over it, so progress made after the load never
    /// overwrites the chosen save.
    /// </summary>
    /// <param name="error">Why nothing was loaded (empty when it was).</param>
    bool LoadCooperativeCampaignInSession(std::string_view saveName, std::string_view extension, bool newCampaign,
                                          std::string& error);

    /// <summary>
    /// Guest: the host loaded another campaign save (already written under <c>GameConfiguration.Mission</c>): loads it
    /// at <paramref name="scenario"/> with the shared <paramref name="resourcePoints"/> and returns to the briefing.
    /// </summary>
    void ApplyCooperativeLobbyReload(std::string_view scenario, int32_t resourcePoints);

    /// <summary>Assigns stable IDs to company mechs that do not have one and repairs the persisted high-water mark.</summary>
    void EnsureCooperativeMechIds();

    /// <summary>Assigns and returns the next campaign-local ID, preserving an ID already on the mech.</summary>
    uint32_t EnsureCooperativeMechId(MCLogPart& mech);
    void LogCooperativeCompanyMechIdentities(std::string_view phase) const;

    /// <summary>Applies a host-assigned ID range to exactly the newly purchased campaign mechs.</summary>
    bool ApplyCooperativePurchaseMechIds(std::string_view profile, uint32_t firstID, uint16_t count);

    /// <summary>Applies a host-assigned ID range to exactly the newly purchased campaign vehicles.</summary>
    bool ApplyCooperativePurchaseVehicleIds(std::string_view profile, uint32_t firstID, uint16_t count);

    /// <summary>Requests or broadcasts a host-authoritative move of a company vehicle between the force and reserve.</summary>
    bool SyncCooperativeVehicleForceAssignment(MCLogVehicle& vehicle, bool assignedToForce) const;

    /// <summary>Validates and applies a guest's campaign pilot assignment request.</summary>
    void HandleCampaignPilotRequest(uint32_t playerID, std::span<const uint8_t> message);

    /// <summary>Applies a host-committed campaign pilot assignment.</summary>
    void HandleCampaignPilotCommit(uint32_t playerID, std::span<const uint8_t> message);

    /// <summary>A player left: tells the player (once any exiting dialog is answered).</summary>
    void HandleLostPlayer(uint32_t playerID, int hostLeft);

    /// <summary>The host started the mission.</summary>
    void HandlePrepareScenarioMessage() const;

    /// <summary>Writes the multiplayer start file <paramref name="startFile"/> (every player's drop slots) and the profiles.</summary>
    int32_t PrepareMultiplayerScenario(std::string_view scenarioName, std::string_view startFile);

    /// <summary>Feeds a typed key (a scan code) to the cheat code matcher.</summary>
    void ProcessCheatCode(int16_t key);

    /// <summary>Draws the bar of the pilot's skill <paramref name="skill"/> (an index into its skills).</summary>
    static void DrawPilotSkillBar(MCLogWarrior& warrior, int32_t skill, int32_t xPos, int32_t yPos, int32_t row,
                                  int32_t width, int32_t rowHeight, MCLogPort& port);

    /// <summary>
    /// Draws a 4-pixel skill bar <paramref name="width"/> wide at (<paramref name="xPos"/>, <paramref name="yPos"/> +
    /// <paramref name="row"/> * <paramref name="rowHeight"/>), filled in proportion to <paramref name="value"/>
    /// between <c>MinPilotSkill</c> and <c>MaxPilotSkill</c>.
    /// </summary>
    static void DrawPilotSkillBar(int32_t value, int32_t xPos, int32_t yPos, int32_t row, int32_t width,
                                  int32_t rowHeight, MCLogPort& port);

protected:
    /// <summary>Marks which of the 12 drop slots are the local player's.</summary>
    void SetupSlotsForMultiplayer(int32_t playerIndex, int32_t numPlayers);

    /// <summary>
    /// The mech list of player <paramref name="playerID"/> (on the local side when <paramref name="teammate"/>); none
    /// when the player has none there.
    /// </summary>
    MCOptionalRef<MCLogMechList> FindMPMechList(uint32_t playerID, bool teammate);

    /// <summary>The vehicle list of player <paramref name="playerID"/>; none when the player has none there.</summary>
    MCOptionalRef<MCLogVehicleList> FindMPVehicleList(uint32_t playerID, bool teammate);

    /// <summary>Builds a mech (with its pilot and inventory) from a deploy force message.</summary>
    std::shared_ptr<MCLogMech> AddMechFromNetworkMessage(MCLogMechList& list, const MCDeployForce& force) const;

    /// <summary>Builds a vehicle (with its inventory) from a deploy force message.</summary>
    std::shared_ptr<MCLogVehicle> AddVehicleFromNetworkMessage(MCLogVehicleList& list,
                                                               const MCDeployForce& force) const;

    /// <summary>Empties drop slot <paramref name="slot"/> of the player's (or, without <paramref name="teamTable"/>, the opponents') table.</summary>
    bool RemoveForceAtDropSlot(int32_t slot, uint32_t playerID, bool teamTable);

public:
    /// <summary>A world position on the map.</summary>
    struct DropZonePosition
    {
        float X = 0;
        float Y = 0;
    };

    /// <summary>A drop slot of the local player: the index of the mech or vehicle placed there (-1 = none).</summary>
    struct DeploySlot
    {
        /// <summary>The mech's index in the force mech list, or -1.</summary>
        int32_t Unit = 0;
        /// <summary>The vehicle's index in the force vehicle list, or -1 (only read when <see cref="Unit"/> is -1).</summary>
        int32_t Vehicle = 0;
    };

    /// <summary>A drop slot's place relative to its zone (the mission's <c>OffsetX</c>, <c>OffsetY</c> and <c>Rotation</c>).</summary>
    struct DeploySlotInfo
    {
        float OffsetX = 0;
        float OffsetY = 0;
        float Rotation = 0;
    };

    /// <summary>A deployment position authored by the campaign mission, flattened by zone and slot.</summary>
    struct CooperativeCampaignSpawnPoint
    {
        float X = 0;
        float Y = 0;
        float Rotation = 0;
    };

    /// <summary>The name ticker on the main screen.</summary>
    MCGuiOwned<MCTicker> Ticker;
    /// <summary>The multiplayer ready lights.</summary>
    MCGuiOwned<MCMPPlayerLights> PlayerLights;
    /// <summary>The current mission's number in the campaign (-1 = none).</summary>
    int32_t CurrentMission = 0;
    /// <summary>The campaign's purchase file (the save's "purchaseFile"; written to starting fits as PurchaseFile).</summary>
    std::string PurchaseFile;
    /// <summary>The save basename for the active cooperative campaign, used to persist unit-owner assignments.</summary>
    std::string CooperativeCampaignSaveName;
    /// <summary>Every pilot the player has.</summary>
    std::unique_ptr<MCLogWarriorList> WarriorList;
    /// <summary>The pilots assigned to mechs.</summary>
    std::unique_ptr<MCLogWarriorList> AssignedWarriorList;
    /// <summary>Every mech the player has.</summary>
    std::unique_ptr<MCLogMechList> MechList;
    /// <summary>Every vehicle the player has.</summary>
    std::unique_ptr<MCLogVehicleList> VehicleList;
    /// <summary>The mechs in the force (repair and briefing screens).</summary>
    std::unique_ptr<MCLogMechList> ForceMechList;
    /// <summary>The vehicles in the force.</summary>
    std::unique_ptr<MCLogVehicleList> ForceVehicleList;
    /// <summary>The other multiplayer players' mechs: the local side's ([0]) and the other side's ([1]), per player.</summary>
    std::array<std::array<std::unique_ptr<MCLogMechList>, SidePlayers>, 2> MpMechLists;
    /// <summary>The other multiplayer players' vehicles.</summary>
    std::array<std::array<std::unique_ptr<MCLogVehicleList>, SidePlayers>, 2> MpVehicleLists;
    /// <summary>The pilots of mechs received over the network.</summary>
    std::unique_ptr<MCLogWarriorList> MpWarriorList;
    std::unique_ptr<MCPurMechList> PurMechList;
    std::unique_ptr<MCPurVehicleList> PurVehicleList;
    std::unique_ptr<MCPurPilotList> PurPilotList;
    /// <summary>The player's spare components.</summary>
    std::unique_ptr<MCInventoryList> ComponentInventory;
    /// <summary>The components for sale.</summary>
    std::unique_ptr<MCInventoryList> PurchaseComponents;
    /// <summary>Component master ids in range order (<c>logart\comp.rsp</c>).</summary>
    std::vector<uint32_t> RangeSortList;
    /// <summary>Which screen or sub-screen logistics is on (1 main, 2.. the others, as the callbacks set it).</summary>
    int32_t LogisticsState = 0;
    /// <summary>
    /// The <see cref="LogisticsState"/> before the main menu opened over it: the menu's return and a finished save
    /// go back to the purchase (2) or repair (4) screen, else the briefing.
    /// </summary>
    int32_t PreviousState = 0;
    /// <summary>
    /// Which of the 12 drop slots (three lances of four) may be filled: the local player's in multiplayer; in single
    /// player the briefing screen shows the lances whose slots are set.
    /// </summary>
    std::array<bool, NumDropSlots> LocalDropSlot{};
    /// <summary>A world position per drop zone: three for side 0, then three for side 1 (MultiPlayer homeTeam 1).</summary>
    std::array<DropZonePosition, MaxDropZones> DropZonePositions{};
    /// <summary>The local player's drop zone: per lance and slot, the mech or vehicle placed there.</summary>
    /// <remarks>
    /// Mutable because <see cref="ReorderMechs"/> and <see cref="ReorderVehicles"/> (const) re-derive the indices from
    /// the units when they reorder the force lists in a co-op campaign.
    /// </remarks>
    mutable std::array<std::array<DeploySlot, LanceSlots>, NumLances> DeploySlots{};
    /// <summary>
    /// Per drop zone and slot, the unit's place relative to the zone (read by <see cref="GetCurrentMission"/>): the
    /// six zones of <see cref="DropZonePositions"/>. <see cref="Start"/> clears only the first three.
    /// </summary>
    std::array<std::array<DeploySlotInfo, LanceSlots>, MaxDropZones> DeploySlotPlacements{};
    /// <summary>The source campaign mission's valid friendly deployment positions, in authored order.</summary>
    std::array<CooperativeCampaignSpawnPoint, NumDropSlots> CooperativeCampaignSpawnPoints{};
    size_t CooperativeCampaignSpawnPointCount = 0;
    /// <summary>
    /// Co-op: per lance, whether its zone (in <see cref="DropZonePositions"/> and <see cref="DeploySlotPlacements"/>)
    /// was placed beside the host because the mission authors no zone for it.
    /// </summary>
    std::array<bool, NumLances> CooperativeLanceFallback{};
    /// <summary>
    /// Co-op: the drop slots the current mission offered in single player (MCCoopDeployment::BaseGameDropSlots, read by
    /// <see cref="GetCurrentMission"/>). With the host's "base game drop zones" option these are the only slots, and
    /// any player may fill them (<see cref="LocalDropSlot"/> is these on every machine).
    /// </summary>
    std::array<bool, NumDropSlots> CooperativeBaseDropSlots{};
    /// <summary>
    /// Co-op, "base game drop zones": whether this machine's own unit in <paramref name="lance"/>,
    /// <paramref name="slot"/> gives way to commander <paramref name="incoming"/>'s claim on it (a race lost; see
    /// MCCoopDeployment::BaseSlotClaimWins), taking it out of the drop as the player would. False when the slot holds
    /// none of this machine's units or the claim loses.
    /// </summary>
    bool YieldLocalSlotToClaim(size_t lance, size_t slot, int32_t incoming, std::string_view claimant);
    /// <summary>The drop slots every force of the local side is placed in (multiplayer).</summary>
    std::array<std::array<MCDropSlot, LanceSlots>, NumLances> DropSlots{};
    /// <summary>The drop slots of the players not on the local player's team (multiplayer).</summary>
    std::array<std::array<MCDropSlot, LanceSlots>, NumLances> OpponentDropSlots{};
    /// <summary>The current mission's map file.</summary>
    std::string MissionFileName;
    /// <summary>The inventory tab shown: 0 mechs, 1 pilots, 2 components, 3 vehicles.</summary>
    int32_t CurrentInvTab = 0;
    /// <summary>The cost of an armor point (the purchase file's PurchaseCosts).</summary>
    int32_t ArmorCost = 0;
    /// <summary>The cost of an internal structure point.</summary>
    int32_t InternalCost = 0;
    /// <summary>The cost of engine work.</summary>
    int32_t EngineCost = 0;
    /// <summary>The cost of a green, regular, veteran and elite pilot.</summary>
    std::array<int32_t, 4> PilotCosts{};
    /// <summary>The price factor of clan technology.</summary>
    float ClanCostFactor = 0;
    /// <summary>The screen being shown (one of the screens below; null before the first).</summary>
    std::shared_ptr<MCLogObject> CurrentScreen() const { return _CurrentScreen.lock(); }

    /// <summary>Makes <paramref name="screen"/> the screen being shown (empty: none).</summary>
    void SetCurrentScreen(std::weak_ptr<MCLogObject> screen) { _CurrentScreen = std::move(screen); }

    /// <summary>Makes <paramref name="screen"/> the screen being shown.</summary>
    void SetCurrentScreen(MCLogObject& screen) { _CurrentScreen = screen.WeakAs<MCLogObject>(); }
    MCGuiOwned<MCSessionScreen> SessionScreen;
    MCGuiOwned<MCSplashScreen> SerialScreen;
    /// <summary>The multiplayer connection screen (the one after the protocol choice).</summary>
    MCGuiOwned<MCSplashScreen> ConnectScreen;
    MCGuiOwned<MCSplashScreen> ModemScreen;
    MCGuiOwned<MCSplashScreen> LanScreen;
    MCGuiOwned<MCSplashScreen> MainScreen;
    MCGuiOwned<MCSplashScreen> MultiplayerScreen;
    MCGuiOwned<MCSplashScreen> LoadScreen;
    MCGuiOwned<MCSplashScreen> SaveScreen;
    MCGuiOwned<MCSplashScreen> PrefScreen;
    MCGuiOwned<MCBriefingScreen> BriefingScreen;
    MCGuiOwned<MCPurchaseScreen> PurchaseScreen;
    MCGuiOwned<MCRepairScreen> RepairScreen;
    /// <summary>The preferences as they were when the preferences screen opened (restored by CancelPrefs).</summary>
    int32_t SavedPrefs0 = 0;
    int32_t SavedPrefs1 = 0;
    int32_t SavedPrefs2 = 0;
    uint32_t SavedPrefs3 = 0;
    uint32_t SavedPrefs4 = 0;
    uint32_t SavedPrefs5 = 0;
    int32_t SavedPrefs6 = 0;
    /// <summary>
    /// The current mission's operation number (the campaign's Operation; picks the briefing's operation picture),
    /// 0 when it has none.
    /// </summary>
    int32_t Operation = 0;
    MCGuiOwned<MCLogChatWindow> ChatWindow;
    /// <summary>The mech repair screen shapes (<c>mechrep##.shp</c>, by mech name index).</summary>
    std::array<MCRegisteredBlock, 24> MechRepShapes;
    /// <summary>The vehicle repair screen shapes (<c>vr1_##.shp</c>; none where the file is missing).</summary>
    std::array<MCRegisteredBlock, 35> VehicleRepShapes;
    /// <summary>The mech icon shapes (<c>mi##.shp</c>).</summary>
    std::array<MCRegisteredBlock, 24> MechIconShapes;
    /// <summary>The vehicle icon shapes (<c>vi1_##.shp</c>; none where the file is missing).</summary>
    std::array<MCRegisteredBlock, 35> VehicleIconShapes;
    /// <summary>Colour remap tables for drawing shapes (<c>VFX_shape_lookaside</c>).</summary>
    std::array<std::array<uint8_t, 256>, 10> ShapeLookaside{};
    /// <summary>The repair screen's mech picture background (<c>lsrupm00.tga</c>).</summary>
    std::shared_ptr<MCLogPort> RepairBackPort;
    /// <summary>The inventory block background (<c>invblock.tga</c>).</summary>
    std::shared_ptr<MCLogPort> InvBlockPort;
    /// <summary>
    /// The inventory pane's contents per tab (mechs, pilots, components, vehicles), made by the
    /// <c>MCLogInvScreen::Create*InvBlock</c> functions: views each tab's rows are drawn into.
    /// </summary>
    std::array<std::shared_ptr<MCLogPort>, 4> InvTabPorts;
    /// <summary>The box behind the resource figure at the top right.</summary>
    std::shared_ptr<MCLogPort> ResourceBackPort;
    /// <summary>The box behind the clock at the top right.</summary>
    std::shared_ptr<MCLogPort> ClockBackPort;
    /// <summary>The repair screen pieces (<c>lsrupm03, 01, 04, 02, 06, 07.tga</c>).</summary>
    std::array<std::shared_ptr<MCLogPort>, 6> RepairPorts;
    /// <summary>The purchase screen pieces (<c>lspcb05, 07, 06, 09.tga</c>).</summary>
    std::array<std::shared_ptr<MCLogPort>, 4> PurchasePorts;
    /// <summary>The two full-screen work ports (0x1ab x 0x1ce) the screen changes draw into.</summary>
    std::shared_ptr<MCLogPort> WorkPort1;
    std::shared_ptr<MCLogPort> WorkPort0;
    /// <summary>The screen switch buttons' pictures: button 0, exit, buttons 1..3; normal, highlighted, gray.</summary>
    std::array<std::array<std::shared_ptr<MCLogPort>, 3>, 5> ScreenButtonPorts;
    /// <summary>The inventory tab icons: mechs, pilots, components, vehicles (<c>lscii?.tga</c>).</summary>
    std::array<std::shared_ptr<MCLogPort>, 4> InventoryIconPorts;
    /// <summary>
    /// The chat text colour of each player number (1, 3, 4, 2, 6, 5), used as <c>%fc</c> codes by
    /// <c>MCLogChatWindow::ProcessChatString</c>.
    /// </summary>
    std::array<int32_t, 6> PlayerColors{};
    /// <summary>Each component's place in the logistics sort order (<c>objsort.rsp</c>; one per master id).</summary>
    std::array<int32_t, 256> ComponentSort{};
    /// <summary>The icon following the mouse while an inventory row is dragged (<see cref="MCDragIcon::Create"/>, <see cref="MCDragIcon::Remove"/>).</summary>
    MCGuiOwned<MCDragIcon> DragIcon;
    /// <summary>The id the next <see cref="MCLogWarrior"/> gets.</summary>
    int32_t NextWarriorID = 0;
    /// <summary>The next campaign-local BattleMech identity; zero means the 32-bit ID space is exhausted.</summary>
    uint32_t NextCooperativeMechID = 1;
    MCGuiOwned<MCPurchaseDlg> PurchaseDialog;
    /// <summary>The one-button (or yes/no) message dialog.</summary>
    MCGuiOwned<MCReusableDialog> MessageDialog;
    /// <summary>The yes/no dialog.</summary>
    MCGuiOwned<MCReusableDialog> QuestionDialog;
    MCGuiOwned<MCRefitDialog> RefitDialog;
    /// <summary>The campaign's CampaignBriefing Filename (empty when it has none).</summary>
    std::string CampaignBriefingName;
    /// <summary>The mission's OperationCinema: the briefing movie played in <c>data\movies\</c> (empty when it has none).</summary>
    std::string OperationCinema;
    /// <summary>Set when the mission file has a HammerDown1 block (or by the cheat): the drop tonnage limit is not enforced.</summary>
    bool HammerDown = false;
    /// <summary>The mission's AutoPlay: the briefing screen starts the operation movie when first shown.</summary>
    bool AutoPlayMovie = false;
    /// <summary>The mechs allowed in multiplayer (<c>netmechs.rsp</c>; three variants per name).</summary>
    std::vector<std::string> NetMechNames;
    /// <summary>The pilots allowed in multiplayer (<c>netwars.rsp</c>).</summary>
    std::vector<std::string> NetWarriorNames;
    /// <summary>The vehicles allowed in multiplayer (<c>netvhcls.rsp</c>).</summary>
    std::vector<std::string> NetVehicleNames;
    /// <summary>Set once <see cref="InitializeMultiplayer"/> ran.</summary>
    bool MultiplayerInitialized = false;
    /// <summary>The default multiplayer planning time in seconds (240).</summary>
    uint32_t DefaultPlanningTime = 0;
    /// <summary>The multiplayer planning time: a save's PlanningTime, else <see cref="DefaultPlanningTime"/>.</summary>
    uint32_t PlanningTime = 0;
    /// <summary>The multiplayer mission name.</summary>
    std::string MpMissionName;

private:
    /// <summary>The most recent request number accepted from each guest; used to ignore a repeated guaranteed request.</summary>
    std::unordered_map<uint32_t, uint32_t> _LastCampaignPurchaseRequestIds;
    /// <summary>The request metadata echoed by the next commit while the host applies a guest request.</summary>
    uint32_t _ActiveCampaignPurchaseRequestID = 0;
    uint8_t _ActiveCampaignPurchaseOriginSlot = 0;
    /// <summary>Set by <see cref="Start"/>: the destructor takes the screens and art down.</summary>
    bool _Started = false;
    /// <summary>The screen being shown (one of the screens it owns).</summary>
    std::weak_ptr<MCLogObject> _CurrentScreen;
};

/// <summary>
/// The player's name for the multiplayer screens: the name last entered (the registry's "Player Name"), else the
/// logged-in user's; none when neither is known or fits 63 characters.
/// </summary>
std::optional<std::string> MyGetUserName();

/// <summary>A dialog's answer: cancels (and quits a game launched from a lobby).</summary>
void CancelBool(int32_t answer);

/// <summary>The "player left" dialog's answer.</summary>
void LostPlayerHandler(int32_t answer);

/// <summary>The multiplayer chat handler while in logistics.</summary>
void LogisticsChatCallback(MCFidpMessage& message);

/// <summary>The logistics screens while they exist (a view: <c>Mission()-&gt;Logistics</c> owns them).</summary>
/// <summary>
/// The logistics screens while they exist (null otherwise: <c>Mission()-&gt;Logistics</c> owns them); the caller keeps
/// it as its pin.
/// </summary>
std::shared_ptr<MCLogistics> GlobalLog();

/// <summary>Makes <paramref name="logistics"/> the one <see cref="GlobalLog"/> returns (empty: none).</summary>
void SetGlobalLog(std::weak_ptr<MCLogistics> logistics);
/// <summary>The logistics state last left for a mission (shared with <c>mission.cpp</c>).</summary>
extern int32_t LastLogisticsMissionState;
/// <summary>The "player left" message <see cref="LostPlayerHandler"/> shows.</summary>
extern std::string HoldString;
/// <summary>Which logistics cheat codes still match what was typed.</summary>
extern std::array<bool, 7> LogCheatActive;
/// <summary>The multiplayer players' colors (gamesys.fit's mPlayerColors).</summary>
extern std::array<int32_t, 6> MultiPlayerColors;

/// <summary>What a click on the logistics screens' first button (MAIN MENU or EXIT MULTIPLAYER) does in multiplayer.</summary>
enum class MCLogMenuClick : uint8_t
{
    /// <summary>A multiplayer match: the "leave the game?" question, as the original.</summary>
    AskToExit,
    /// <summary>A co-op session: the main menu opens over the session, which stays up.</summary>
    OpenMainMenu,
    /// <summary>A co-op guest that is ready: its READY is taken back, then the main menu opens.</summary>
    UnreadyThenOpen,
    /// <summary>A co-op guest whose mission is already being prepared: READY can no longer be taken back, so it waits.</summary>
    WaitForLaunch,
    /// <summary>A co-op guest that pressed READY a moment ago: the host ignores an un-ready that early, so it waits.</summary>
    WaitToUnready
};

/// <summary>
/// Port (co-op): what that click does. The host's menu always opens. A guest that is ready (user, 2026-11-16: "it
/// should automatically un-ready them") has its READY taken back and the menu opens, so the mission cannot start
/// under the menu. Once the host has begun the launch, or within the host's un-ready cooldown after READY, the menu
/// does not open (the guest would still be ready).
/// </summary>
constexpr MCLogMenuClick MCLogMenuClickFor(bool inCooperativeSession, bool isHost, bool ready, bool launching,
                                           bool unreadyCooldown)
{
    if (!inCooperativeSession)
    {
        return MCLogMenuClick::AskToExit;
    }

    if (isHost)
    {
        return MCLogMenuClick::OpenMainMenu;
    }

    if (launching)
    {
        return MCLogMenuClick::WaitForLaunch;
    }

    if (ready)
    {
        return unreadyCooldown ? MCLogMenuClick::WaitToUnready : MCLogMenuClick::UnreadyThenOpen;
    }

    return MCLogMenuClick::OpenMainMenu;
}

/// <summary>
/// Port (co-op, user request 2026-11-16): the control a mission-authored mech or ground vehicle gets in a machine's
/// generated scenario. The authored control is 2 (this machine's AI decides), which is right on the host. On a guest
/// it made the mission's own units (the enemy's, the scripted allies') run their own copy of the AI beside the host's
/// move chunks; they get 3 (the host decides, the copy replays what the host says), as a guest's copies of the players'
/// units already have. An elemental has no such control (its <c>SetControl</c> keeps the one it has, which here is
/// none), and anything else keeps what was authored.
/// </summary>
constexpr uint32_t MCCoopAuthoredPartControlType(uint32_t authoredControlType, uint32_t controlDataType, bool isServer)
{
    constexpr uint32_t aiControl = 2;
    constexpr uint32_t networkControl = 3;
    constexpr uint32_t mechData = 1;
    constexpr uint32_t vehicleData = 2;
    const bool mover = controlDataType == mechData || controlDataType == vehicleData;
    return !isServer && authoredControlType == aiControl && mover ? networkControl : authoredControlType;
}

/// <summary>
/// Port (co-op): whether a co-op guest may use a main menu button, by what the button does: the preferences (with the
/// controls), the return to the game and the quit. Saves, loads, new campaigns, the other game modes and the movie
/// are the host's or would end the session.
/// </summary>
constexpr bool MCCoopGuestMenuButtonAllowed(bool opensPreferences, bool returnsToGame, bool quits)
{
    return opensPreferences || returnsToGame || quits;
}

/// <summary>
/// Port fix (co-op, code review): whether the results' release of mechs whose pilot ejected or died
/// passes over a force mech with pilot index <paramref name="pilotIndex"/>. A unit with no pilot has a negative index
/// (-1, or -8 as the mission results write it for a salvaged mech), and the pilot list reads a negative index as its
/// first pilot. A co-op force often holds pilotless mechs (another player's, or one waiting for a pilot); when the
/// first assigned pilot had ejected, such a mech went to the reserve in that pilot's place, the pilot was taken out of
/// the list for it, and the ejected pilot's own mech stayed in the force with no pilot. Single player keeps the
/// original's reading.
/// </summary>
constexpr bool MCResultsReleaseSkipsMech(bool cooperativeCampaign, int32_t pilotIndex)
{
    return cooperativeCampaign && pilotIndex < 0;
}

/// <summary>
/// Port (co-op): the blocks of a mission file that tie its parts into trains, elemental carriers and buses, as text
/// for the generated co-op scenario: [Trains] with its [TrainN], [Elemental Carriers] with its [ECarrierN] and
/// [BusBlock] with its [BusN], each up to the next block. Empty when the mission has none.
/// </summary>
/// <remarks>
/// The generated scenario copied the mission file up to [Campaign] and wrote the parts, groups and objectives itself;
/// these blocks come after the groups and were left out. MIS0205's eleven cars were then no train: they had no train
/// part ids (0x7d000 + train * 100 + car), the script's isDead(512000) to isDead(512010) found nothing, which reads
/// as dead, and the mission was won 18 ms after it started (session of 2026-11-15 on package 0.2.1.417). The part
/// numbers these blocks name are the mission's own, which the generated scenario keeps.
/// </remarks>
std::string CooperativeScenarioCarrierBlocks(std::string_view missionFileText);

/// <summary>
/// What a drop slot holding force-list index <paramref name="held"/> holds once the unit at index
/// <paramref name="leaving"/> has been dragged out of the force: nothing (-1) when it held that unit, else its unit's
/// index in the shorter list. The original moves every later index up one by hand, which is right when the list just
/// closes the gap. In a co-op campaign the list is sorted again afterwards and the slots are pointed at their units by
/// identity (<see cref="MCLogistics::ReorderMechs"/>), so <paramref name="slotsFollowTheirUnits"/> leaves the index
/// alone: moved by hand first, each later slot was remembered as the unit one place before its own, and the player's
/// slots then held other units, some of them another player's.
/// </summary>
/// <remarks>
/// Session of 2026-11-16, MIS0305 lobby: the host deployed three mechs, then dragged the Hunchback J (index 5) out of
/// the force; its JagerMech's slot (index 8) became the guest's Vulture (index 7). The host counted 60 tons there for
/// 65, the two screens' drop weights differed, and the host's check before launch found another player's unit in the
/// host's slot and took everyone's READY back, each time, with nothing said.
/// </remarks>
constexpr int32_t MCDropSlotIndexAfterLeaving(int32_t held, int32_t leaving, bool slotsFollowTheirUnits)
{
    if (held < 0)
    {
        return held;
    }

    if (held == leaving)
    {
        return -1;
    }

    return held > leaving && !slotsFollowTheirUnits ? held - 1 : held;
}

/// <summary>The name a log line gives a logistics state (<see cref="MCLogistics::LogisticsState"/>).</summary>
constexpr std::string_view MCLogisticsStateName(int32_t state)
{
    switch (state)
    {
        case 1:
            return "main menu";
        case 2:
            return "purchasing";
        case 3:
            return "briefing";
        case 4:
            return "mech bay";
        default:
            return "other";
    }
}

/// <summary>
/// Which of a logistics screen's four screen buttons (0 main menu, 1 briefing, 2 purchasing, 3 mech bay) the point
/// (<paramref name="x"/>, <paramref name="y"/>), local to the screen, falls on, or -1. The buttons are a column at
/// x 2 to 0xd0, each 0x12 high from y 0x10; the last row of each is the gap the screens' own tests leave.
/// </summary>
constexpr int32_t MCLogScreenTabAt(int32_t x, int32_t y)
{
    return x >= 2 && x < 0xd1 && y >= 0x10 && y < 0x10 + 4 * 0x12 ? (y - 0x10) / 0x12 : -1;
}

/// <summary>
/// Port (co-op, user decisions): the paint scheme of a co-op campaign's player 2, the port's deep crimson with navy
/// (<see cref="MCPortPaintSchemes::CrimsonWithNavy"/>, 120; 2026-11-21: "make player 2's red a deeper shade", chose
/// "Crimson"), made from the game's red-with-navy 67. Earlier: 67 itself (2026-11-21, "switch orange with red", package
/// 497); 64, burnt orange with navy (491 to 494); 114, white with navy (428 to 488); 105, navy with white (417, 421).
/// gamesys.fit gives the second player scheme 28 (light grey with pale blue). No pilot file names 120 (the game has no
/// such table); ten "Clan ... (N/R)" pilot files name 67.
/// </summary>
inline constexpr int32_t CoopPlayerTwoPaintScheme = 120;

/// <summary>
/// Port (co-op, user decisions 2026-11-21: "for player 3, could they have a dark forest green, and then player 1's
/// yellow?", then "invert the gold and green"): the paint scheme of a co-op campaign's player 3, the host's gold with the
/// port's dark forest green as the second colour (<see cref="MCPortPaintSchemes::GoldWithForestGreen"/>, 119). The
/// game's schemes have no green. Earlier: gamesys.fit's 17, navy with gold.
/// </summary>
inline constexpr int32_t CoopPlayerThreePaintScheme = 119;

/// <summary>
/// The paint scheme of the units of player <paramref name="commander"/> (0 the host): in a co-op campaign player 2's
/// is <see cref="CoopPlayerTwoPaintScheme"/> and player 3's <see cref="CoopPlayerThreePaintScheme"/>; the host's, and
/// everyone's in a multiplayer match, is <paramref name="fromGameSystem"/> (that player's entry of
/// <see cref="MultiPlayerColors"/>).
/// </summary>
constexpr int32_t MCPlayerPaintScheme(bool cooperativeCampaign, int32_t commander, int32_t fromGameSystem)
{
    if (cooperativeCampaign && commander == 1)
    {
        return CoopPlayerTwoPaintScheme;
    }

    return cooperativeCampaign && commander == 2 ? CoopPlayerThreePaintScheme : fromGameSystem;
}
/// <summary>How many characters of a cheat code have been typed.</summary>
extern int32_t LogCurCheatChar;
/// <summary>Nonzero in the demo version.</summary>
extern int InDemo;
/// <summary>
/// A single (non-campaign) mission is being played: units sell back at full price (as in multiplayer) rather than
/// half.
/// </summary>
extern bool Solo;
