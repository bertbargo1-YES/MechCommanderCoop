#pragma once

class MCMover;

/// <summary>
/// A mover's state as a network status chunk: body state, target and orders, packed into <see cref="Data"/> to
/// send.
/// </summary>
/// <remarks>Original source: <c>object\mover.cpp</c> (init inline in <c>object\mover.h</c>). Field names follow
/// MechCommander 2's StatusChunk, which kept this layout.</remarks>
class MCStatusChunk
{
public:
    /// <summary>Clears everything; no target cell.</summary>
    void Reset() { *this = MCStatusChunk{}; }
    /// <summary>Packs the fields into <see cref="Data"/>.</summary>
    void Pack();
    /// <summary>Unpacks <see cref="Data"/> into the fields.</summary>
    void Unpack();
    /// <summary>Whether two chunks carry the same state (else dumps both to stchunk.dbg).</summary>
    bool EqualTo(const MCStatusChunk& chunk) const;

    /// <summary>The mover's body state.</summary>
    uint32_t BodyState = 0;
    /// <summary>What the target is (mover, terrain object, train car, location...).</summary>
    uint8_t TargetType = 0;
    /// <summary>The target's part id.</summary>
    int32_t TargetId = 0;
    /// <summary>A terrain target's block, or a train target's train.</summary>
    int32_t TargetBlockOrTrainNumber = 0;
    /// <summary>A terrain target's vertex, or a train target's car.</summary>
    int32_t TargetVertexOrCarNumber = 0;
    /// <summary>A terrain target's item on the vertex.</summary>
    uint8_t TargetItemNumber = 0;
    /// <summary>A location target's map cell (row, column); -1 for none.</summary>
    std::array<int16_t, 2> TargetCellRC = {-1, -1};
    /// <summary>Whether the pilot was ordered to eject.</summary>
    int32_t EjectOrderGiven = 0;
    /// <summary>A jump order.</summary>
    int32_t JumpOrder = 0;
    /// <summary>The packed chunk.</summary>
    uint32_t Data = 0;
};

/// <summary>
/// A mech's body state as its status chunk carries it (three bits). 0 to 4 are the original's; 5 is the co-op
/// campaign's.
/// </summary>
namespace MCNetBodyState
{
    /// <summary>Walking, running, jumping: anything on its feet and moving.</summary>
    inline constexpr uint32_t Moving = 0;
    inline constexpr uint32_t Standing = 1;
    /// <summary>Shut down.</summary>
    inline constexpr uint32_t Parked = 2;
    inline constexpr uint32_t FallenBackward = 3;
    inline constexpr uint32_t FallenForward = 4;
    /// <summary>
    /// Port (co-op campaign, protocol 18): on the ground and getting up. The original says "fallen" until the stand-up
    /// has played out, so a guest began its own a whole animation late.
    /// </summary>
    inline constexpr uint32_t GettingUp = 5;

    /// <summary>Whether the state is a mech lying on the ground (not one getting up).</summary>
    constexpr bool IsFallen(uint32_t state)
    {
        return state == FallenBackward || state == FallenForward;
    }
}

/// <summary>Whether mech state gesture <paramref name="gesture"/> is one on the ground (7 on its front, 8 on its back).</summary>
constexpr bool MCIsFallenStateGesture(int32_t gesture)
{
    return gesture == 7 || gesture == 8;
}

/// <summary>
/// Port (co-op guest): whether the host's copy of a mech has powered up, from the body state of its previous status
/// chunk (<paramref name="before"/>, -1 for none yet) and this one's (<paramref name="now"/>): parked (shut down) and
/// now standing or moving. An authored inactive mech starts in its FIT gesture and then parks (the power-down plays
/// standing, then parked), which is not a power-up. A guest's own copy of the mission script woke such a mech only
/// when its own, approximate copies met the script's test (MIS0401, 2026-11-22: the host woke the Masakari when the
/// APC reached it, the guest never did, and its shut-down copy jumped after the host's).
/// </summary>
constexpr bool MCNetHostPoweredUp(int32_t before, uint32_t now)
{
    return before == static_cast<int32_t>(MCNetBodyState::Parked) &&
           (now == MCNetBodyState::Standing || now == MCNetBodyState::Moving);
}

/// <summary>
/// Port (co-op host): the body state to send for a mech whose chunk reads <paramref name="state"/>, given its actor's
/// state gesture and gesture goal (-1: none). A mech on the ground that has been told to move to anything upright is
/// <see cref="MCNetBodyState::GettingUp"/> from that moment; everything else is sent as it reads.
/// </summary>
constexpr uint32_t MCNetBodyStateToSend(uint32_t state, int32_t stateGesture, int32_t gestureGoal)
{
    return MCNetBodyState::IsFallen(state) && MCIsFallenStateGesture(stateGesture) && gestureGoal != -1 &&
                   !MCIsFallenStateGesture(gestureGoal)
               ? MCNetBodyState::GettingUp
               : state;
}

/// <summary>What a co-op guest's copy of a mech does about falls this frame.</summary>
enum class MCNetFallAction : uint8_t
{
    /// <summary>Nothing: it follows its path as ever.</summary>
    None,
    /// <summary>Go down now, wherever it is (the host's is on the ground and this one is not).</summary>
    Fall,
    /// <summary>Get up now (the host's is getting up, or up already, and this one lies there).</summary>
    Rise,
    /// <summary>Stay as it is and leave the path alone: it is on the ground, or on its way down or up.</summary>
    Hold
};

/// <summary>
/// Port (co-op guest): what this copy does, from the host's body state <paramref name="hostState"/> and its own
/// actor's state gesture and gesture goal (-1: none). The original took the host's fall or stand-up only at the end of
/// a path, so a mech knocked down while walking or standing never fell on a guest, and one on the ground stayed there
/// until the host's was fully up.
/// </summary>
constexpr MCNetFallAction MCNetFallActionFor(uint32_t hostState, int32_t stateGesture, int32_t gestureGoal)
{
    const bool down = MCIsFallenStateGesture(stateGesture);
    const bool goingDown = MCIsFallenStateGesture(gestureGoal);
    const bool goingUp = down && gestureGoal != -1 && !goingDown;

    if (MCNetBodyState::IsFallen(hostState))
    {
        // Already down, or on the way: wait. One still getting up from an earlier fall finishes, then falls again.
        return down || goingDown ? MCNetFallAction::Hold : MCNetFallAction::Fall;
    }

    if (down)
    {
        return goingUp ? MCNetFallAction::Hold : MCNetFallAction::Rise;
    }

    // Not down yet but told to fall while the host's is up again: let the fall finish, then it rises.
    return goingDown ? MCNetFallAction::Hold : MCNetFallAction::None;
}

/// <summary>
/// Port (co-op diagnostic): whether a mover's warp at scenario time <paramref name="now"/> gets its own MCMP_WARP log
/// line, given the time of its last one: a line a second for each mover at most, as a unit that warps on every move
/// chunk does so five times a second on a LAN. A clock that ran back (a new mission) starts afresh.
/// </summary>
constexpr bool MCNetWarpLogDue(float now, float lastLogged)
{
    return now < lastLogged || now - lastLogged >= 1.0f;
}

/// <summary>The length of (<paramref name="dx"/>, <paramref name="dy"/>) on the ground.</summary>
inline float MCFlatDistance(float dx, float dy)
{
    return std::sqrt(dx * dx + dy * dy);
}

/// <summary>
/// Port (co-op diagnostic): whether a shot a guest replays for a turret is worth an MCMP_TURRET_SHOT log line: its
/// target is <paramref name="distance"/> away, more than a quarter past the weapon's longest range
/// <paramref name="maxRange"/> (a guest saw turret lasers fly across the map, session of 2026-11-15/16, MIS0303, and
/// nothing in its log spoke of turrets). The host's turret fired at something in range, so a target that far off
/// means this machine has it somewhere else.
/// </summary>
constexpr bool MCTurretShotIsFar(float distance, float maxRange)
{
    return distance > maxRange * 1.25f;
}

/// <summary>
/// Port: whether the host tells the other players where a turret's missed laser or shell really lands. The original
/// sends the point before working it out, (25, 25, 0), so every such miss flew to the middle of the map on the other
/// players' screens (OB-012); a co-op campaign sends the real point, a multiplayer match keeps the original's.
/// </summary>
constexpr bool MCTurretMissSentWhereItLands(bool cooperativeCampaign)
{
    return cooperativeCampaign;
}

/// <summary>Why the last <see cref="MCStatusChunk::Pack"/> or <see cref="MCStatusChunk::Unpack"/> found its target bad
/// (0 none; 1-2 mover, 3 terrain object, 4 train car, 5 bad type).</summary>
extern int32_t StatusChunkUnpackErr;

/// <summary>
/// Writes a mover's two status chunks, field by field, to ChunkDebugMsg and the file "stchunk.dbg", and points the
/// crash report at them (<see cref="MCStatusChunk::EqualTo"/> calls it on a mismatch).
/// </summary>
void DebugStatusChunk(std::shared_ptr<MCMover> mover, const MCStatusChunk& chunk1, std::optional<MCStatusChunk> chunk2);
