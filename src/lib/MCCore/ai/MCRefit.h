#pragma once

class MCMover;

/// <summary>
/// A flag ORed into the argument of <c>MCMover::NeedsRefit</c> (whose bit 0 is "ammunition only") when a refit or ammo
/// truck is asking: the truck also serves any working ground vehicle, not only a mech or a company vehicle as a repair
/// bay does.
/// </summary>
inline constexpr int RefitByTruck = 2;

/// <summary>
/// The cause (a weapon hit's <c>MasterId</c>) of the hit chunk the host sends after a round of repairs for the refit
/// points a refit truck (-5) or an ammo truck (-6) spent. It is not a hit on the truck: its refit points are its turret
/// armor, which they lower by design.
/// </summary>
inline constexpr int32_t RefitTruckBurnCause = -5;
inline constexpr int32_t AmmoTruckBurnCause = -6;

/// <summary>Whether <paramref name="cause"/> is one of the two above, the truck spending refit points and not being shot.</summary>
constexpr bool IsRefitBurnCause(int32_t cause)
{
    return cause == RefitTruckBurnCause || cause == AmmoTruckBurnCause;
}

/// <summary>
/// The cause of the refit chunk the host sends when a truck has finished with a unit: the other machines then bring the
/// unit to full (everything, or only its ammunition when the damage is <see cref="RefitFinishAmmoOnly"/>), whatever
/// their rounding of the rounds before left short. Refit chunks (the refit bit set) carry only this and the two causes
/// above, so the value does not clash with a weapon's.
/// </summary>
inline constexpr int32_t RefitFinishCause = -7;
inline constexpr float RefitFinishAll = 0.25f;
inline constexpr float RefitFinishAmmoOnly = 0.5f;

/// <summary>
/// One round of repairs on <paramref name="mover"/> from <paramref name="refitPoints"/>: a share of RefitAmount
/// spread over the armor and internal structure that need it (not destroyed arms), then the ammunition (only the
/// ammunition with <paramref name="ammoOnly"/>). <paramref name="pointsUsed"/> gets the points spent, rounded to
/// quarters.
/// </summary>
/// <returns>1 when the mover needs nothing more (or there were no points), else 0.</returns>
int32_t DoRefit(MCMover& mover, float refitPoints, float& pointsUsed, int ammoOnly);

/// <summary>
/// Whether <paramref name="mover"/> has anything a round of repairs would fix: a location below its maximum armor or
/// structure (not with <paramref name="ammoOnly"/>; a destroyed arm is left), or ammunition below its start amount.
/// </summary>
bool RefitWorkLeft(MCMover& mover, bool ammoOnly);

/// <summary>
/// A guest's side of a truck's repairs: applies one refit chunk the host sent. A round of a refit truck (cause -5) or an
/// ammo truck (-6) repeats the host's round with the points it spent, an ammo truck's on the ammunition only; the finish
/// (<see cref="RefitFinishCause"/>) brings the unit to full, so the quarter points the rounds were rounded to cannot
/// leave it a round or a point short of what the host has.
/// </summary>
void ApplyRefitChunk(MCMover& mover, int32_t cause, float damage);

/// <summary>
/// Whether a repair bay (a building whose <c>MechBay</c> is <paramref name="mechBay"/>) repairs <paramref name="unit"/>:
/// a mech at a mech bay; a company vehicle at a mech bay or a vehicle bay; any other vehicle at a vehicle bay.
/// </summary>
bool RefitBaySuits(const MCMover& unit, int32_t mechBay);
