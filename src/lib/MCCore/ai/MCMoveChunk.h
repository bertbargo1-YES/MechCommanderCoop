#pragma once

#include "lib/MCVector3D.h"

class MCMover;
class MCMovePath;

/// <summary>
/// A mover's move path in the compact form sent over the network: up to four steps, each a tile and cell, with the
/// direction from each step to the next, and all of it packed into one 32-bit word.
/// </summary>
/// <remarks>Original source: <c>ai\move.cpp</c> (init inline in <c>ai\move.h</c>).</remarks>
class MCMoveChunk
{
public:
    /// <summary>Steps a chunk carries: the packed word stores the count - 1 in 2 bits (a wire format limit).</summary>
    static constexpr int32_t MaxSteps = 4;

    /// <summary>Makes the chunk empty (no start cell, no steps, walking).</summary>
    void Reset()
    {
        StepPos[0][0] = -1;
        StepPos[0][1] = -1;
        NumSteps = 0;
        Run = 0;
        Data = 0;
    }

    /// <summary>Builds the chunk from the mover's current path (and the one after it).</summary>
    void Build(MCMover& mover, const MCMovePath& path1, const MCMovePath& path2);
    /// <summary>Builds a one-step chunk at the mover's cell (a mover without a path).</summary>
    void Build(MCMover& mover);
    /// <summary>Builds a one-step chunk to a jump destination.</summary>
    void Build(MCMover& mover, MCVector3D jumpGoal);
    /// <summary>Packs the steps into <see cref="Data"/>.</summary>
    void Pack(MCMover& mover);
    /// <summary>Unpacks <see cref="Data"/>.</summary>
    /// <returns>Whether the chunk was good (a step count of 1..4, and directions 0..7).</returns>
    bool Unpack(MCMover& mover);
    /// <summary>Whether every unpacked step is on the game map.</summary>
    /// <remarks>Issue #25: a chunk from the server can name any cell its ten bits hold.</remarks>
    bool OnMap() const;
    /// <summary>Whether two chunks hold the same steps (else dumps both to mvchunk.dbg).</summary>
    bool EqualTo(MCMover& mover, const MCMoveChunk& chunk) const;

private:
    /// <summary>The end of both path builds: a bad step count falls back to the mover's cell; then the run flag.</summary>
    void FinishBuild(MCMover& mover);

public:
    /// <summary>Per step: tileR, tileC, cellR, cellC.</summary>
    std::array<std::array<int32_t, 4>, MaxSteps> StepPos{};
    /// <summary>Direction (0-7) from each step to the next.</summary>
    std::array<int32_t, MaxSteps - 1> StepRelPos{};
    int32_t NumSteps = 0;
    int32_t Run = 0;
    /// <summary>The packed chunk: start cell row/col, numSteps - 1, run, then the three step directions.</summary>
    uint32_t Data = 0;
};

/// <summary>
/// How far, in movement cells across rows or columns, a mover's current path step may lie before a co-op host keeps the
/// move chunk at the mover (<see cref="MCChunkStaysAtMover"/>): one map tile (MapCellDim cells).
/// </summary>
inline constexpr int32_t MCChunkFarStepCells = 3;

/// <summary>
/// Port fix (co-op, play session of 2026-11-24, MIS0504): whether <see cref="MCMoveChunk::Build"/> keeps the
/// chunk at the mover's own cell instead of starting it at its path's current step. Cells are counted across the whole
/// map (tile * MapCellDim + cell). A chunk names only neighbouring cells after its first, so when the mover is not next
/// to its current step the original starts the chunk at that step, and a guest puts its copy there when it is more
/// than WarpFactor off. The host's VonLuckner tanks, let out of their garages onto blocked cells, planned from a step
/// 650-800 units away (a vehicle on a blocked cell plans from its last valid position) and drove toward it, while the
/// guest's copies jumped to it and back (MCMP_WARP with hostStepMoved 460-1393). In a co-op campaign a step more than
/// <see cref="MCChunkFarStepCells"/> away in rows or columns keeps the chunk at the mover, so a guest's copy follows
/// where the host's unit is. A step next to the mover, or a little further, starts the chunk as before; other
/// multiplayer games keep the original (single player builds no chunks).
/// </summary>
[[nodiscard]] constexpr bool MCChunkStaysAtMover(bool cooperativeCampaign, int32_t moverRow, int32_t moverCol,
                                                 int32_t stepRow, int32_t stepCol)
{
    const int32_t rows = stepRow > moverRow ? stepRow - moverRow : moverRow - stepRow;
    const int32_t cols = stepCol > moverCol ? stepCol - moverCol : moverCol - stepCol;
    return cooperativeCampaign && (rows > MCChunkFarStepCells || cols > MCChunkFarStepCells);
}

/// <summary>Whether a received move-chunk word is the empty one (all zero): never a real chunk.</summary>
/// <remarks>
/// Port fix (co-op, 2026-11-16 MIS0404): the host sends <see cref="MCMoveChunk::Reset"/>'s word, 0, for a mover that is
/// in the roster but not yet on the map (see MCBattleMech::BuildMoveChunk). It unpacks to tile (0,0) cell (0,0) with
/// one step, which is on the tile grid but at the world corner of tile (0,0), (-11499,11499), outside the map's diamond.
/// A guest that had just created the mover took it as a real chunk and warped the mover 12,000 units to the corner.
/// A real chunk at that cell is not possible: the corner cells are off the map's diamond.
/// </remarks>
[[nodiscard]] constexpr bool IsEmptyMoveChunkWord(uint32_t data)
{
    return data == 0;
}

/// <summary>
/// Whether a guest ignores the received chunk word <paramref name="data"/> for <paramref name="mover"/> because it is
/// empty (<see cref="IsEmptyMoveChunkWord"/>); logs the first time for each part.
/// </summary>
bool IgnoreEmptyMoveChunk(MCMover& mover, uint32_t data);

/// <summary>Writes one or two chunks and the mover's state to mvchunk.dbg (and the crash report's game text).</summary>
void DebugMoveChunk(MCMover& mover, const MCMoveChunk& chunk1, std::optional<MCMoveChunk> chunk2);
