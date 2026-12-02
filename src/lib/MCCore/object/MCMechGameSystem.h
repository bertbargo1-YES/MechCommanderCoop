#pragma once

class MCFitIniFile;
class MCGameObject;

// The mechs' settings from the game system file (gamesys.fit) and their fixed tables, with MCX.EXE's values until it
// is read.

/// <summary>A mech's body locations, in the mech file's order (indices into the mover's body).</summary>
enum MCMechBodyLocation : int32_t
{
    MechHead = 0,
    MechCenterTorso = 1,
    MechLeftTorso = 2,
    MechRightTorso = 3,
    MechLeftArm = 4,
    MechRightArm = 5,
    MechLeftLeg = 6,
    MechRightLeg = 7,
};

/// <summary>Body locations of a mech (the mech file's format).</summary>
inline constexpr int32_t NumMechBodyLocations = 8;
/// <summary>Armor locations of a mech: the body locations plus the three rear torso ones (the mech file's
/// format).</summary>
inline constexpr int32_t NumMechArmorLocations = 11;

/// <summary>Critical spaces of each body location.</summary>
extern int32_t NumLocationCriticalSpaces[NumMechBodyLocations];
/// <summary>Percent chance a disabled enemy mech leaves salvage (100 by default; the scenario may set it).</summary>
extern int32_t MechSalvageChance;
/// <summary>"MoveMarginOfError" (5, 10), read by loadMoverGameSystem.</summary>
extern float MoveMarginOfError[2];
/// <summary>Attack modifiers by rank and chassis; [r][1..4] are WeaponFireModifiers[7 + 4r..] (loadMoverGameSystem).</summary>
extern float RankVersusChassisCombatModifier[4][5];

/// <summary>
/// Port (co-op campaign): true applies <see cref="CampaignRankChassisCombatModifier"/> (harsher penalties for an
/// untrained pilot in a heavy chassis) to the players' mechs and pilot-required vehicles; false gives them the
/// original <see cref="RankVersusChassisCombatModifier"/> values from gamesys.fit (the roll-back: change this one
/// constant). Enemy units and every other game mode always use the original values.
/// </summary>
inline constexpr bool CampaignHarshPilotPenalties = true;
/// <summary>
/// Port (co-op campaign): attack modifiers by pilot rank (lowest first) and weight class (none, light, medium,
/// heavy, assault), in percentage points of the chance to hit. The lowest rank loses 10 in a medium, 25 in a heavy
/// and 40 in an assault chassis, the second rank 10 in a heavy and 25 in an assault; the third and highest ranks
/// and the bonuses are as the original.
/// </summary>
extern const float CampaignRankChassisCombatModifier[4][5];

/// <summary>
/// The co-op campaign's weight class of a tonnage, numbered as <see cref="MCMechClass"/> and matching the Logistics
/// screens: 1 light (under 40, so a 35 ton unit is light), 2 medium (under 60, so 55 tons is medium), 3 heavy (under 80,
/// so 75 tons is heavy), 4 assault (80 and up). Enemy mechs and every other mode keep <c>GetMechClass</c>'s original
/// boundaries (35, 55 and 75).
/// </summary>
int32_t WeightClassOfTonnage(float tonnage);

/// <summary>
/// The attack modifier of a pilot of <paramref name="rank"/> (0 lowest to 3) in a chassis of <paramref name="weightClass"/>
/// (<see cref="WeightClassOfTonnage"/>). <paramref name="campaignRules"/> selects the co-op campaign table (while
/// <see cref="CampaignHarshPilotPenalties"/> is set); otherwise it is the original table. 0 for an unknown rank or class.
/// </summary>
float PilotChassisModifier(int32_t rank, int32_t weightClass, bool campaignRules);
/// <summary>The body location a hit on each hit section lands on.</summary>
extern int32_t MechHitSectionTable[5];
/// <summary>Each armor location's body location (the rear torso ones map to their torso).</summary>
extern char MechArmorToBodyLocation[12];
/// <summary>The two orthogonal neighbour directions of each path direction (crashAvoidanceSystem, diagonals).</summary>
extern int32_t AdjClippedCell[8][2];
/// <summary>"AttackerMoveModifier".</summary>
extern int32_t AttackerMoveModifier[9];
/// <summary>"CriticalHitTable".</summary>
extern char CriticalHitTable[4];
/// <summary>"TargetMoveModifierTable": (speed, modifier) pairs.</summary>
extern int32_t TargetMoveModifierTable[5][2];
/// <summary>The tonnage bounds of the mech classes ("MaxLightMech", "MaxHeavyMech"); read, but nothing uses them
/// (getMechClass has its own).</summary>
extern float MechClassWeights[5];
/// <summary>"HitLocationTable".</summary>
extern char MechHitLocationTable[0x84];
/// <summary>"MechTransferHitTable": where a hit on a destroyed location goes.</summary>
extern char MechTransferHitTable[8];
/// <summary>"PilotCheckConditions".</summary>
extern int32_t MechPilotCheckConditions[2];
/// <summary>"PilotCheckTerrainEffect", by terrain type.</summary>
extern int32_t MechPilotCheckTerrainEffect[0x40];
/// <summary>"CrashAvoidSelf" of "Mech:Movement", the mech types' default.</summary>
extern int32_t DefaultMechCrashAvoidSelf;
/// <summary>"CrashAvoidPath" of "Mech:Movement".</summary>
extern int32_t DefaultMechCrashAvoidPath;
/// <summary>"CrashBlockSelf" of "Mech:Movement".</summary>
extern int32_t DefaultMechCrashBlockSelf;
/// <summary>"CrashBlockPath" of "Mech:Movement".</summary>
extern int32_t DefaultMechCrashBlockPath;
/// <summary>"CrashYieldTime" of "Mech:Movement".</summary>
extern float DefaultMechCrashYieldTime;
/// <summary>Jump offsets (getJumpRange) by jump jets fitted, the last for six or more (the name is the port's).</summary>
extern int32_t MechJumpOffsets[7];
/// <summary>"JumpCost".</summary>
extern int32_t DefaultMechJumpCost;
/// <summary>"collisionThreshold": a slower mech bouncing off an object stops.</summary>
extern float MechCollisionThreshold;
/// <summary>"objectThreshold".</summary>
extern float ObjectCollisionThreshold;
/// <summary>"tonnageThreshold": mechs under it are deflected by trees.</summary>
extern float TonnageCollisionThreshold;
/// <summary>"treeDeflection", in degrees at the threshold tonnage.</summary>
extern float TreeDeflection;
/// <summary>"pivotAngle".</summary>
extern float MechPivotAngle;
/// <summary>"pivotThrottle".</summary>
extern float MechPivotThrottle;
/// <summary>The last mech to hit another (the debug log of internal component hits names it).</summary>
extern std::weak_ptr<MCGameObject> BadGuy;
/// <summary>Speed state by gesture.</summary>
extern char MechSpeedStateArray[32];
/// <summary>Body state by gesture.</summary>
extern char MechStateByGesture[28];
/// <summary>Whether mechs leave footprints (1).</summary>
extern uint8_t FootPrints;
/// <summary>The splash radius of a mine, in meters.</summary>
extern float MineSplashRange;
/// <summary>The splash damage of a mine.</summary>
extern float MineSplashDamage;
/// <summary>The explosion object type of a mine.</summary>
extern int32_t MineExplosion;
/// <summary>The "Mine" block's "BaseDamage": a mine's hit on the mech stepping on it (the name is the port's).</summary>
extern float MineBaseDamage;

/// <summary>
/// Reads the "Mech:Class", "Mech:Movement", "Mech:FireWeapon", "Mech:Damage" and "Mech:Collision" blocks of the
/// game system file.
/// </summary>
/// <returns>0, or the first FIT error.</returns>
int32_t LoadMechGameSystem(MCFitIniFile& sysFile);
