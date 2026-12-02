#pragma once

// Switches for port fixes that change what the game computes, off by default: the recorded runs (tools/ci/baseline.py)
// play out as MCX.EXE did. Each guards one quirk of the original; turn one on to see the game without it.

/// <summary>
/// A hot spot packet that holds fewer hot spots than the mech's weapons and other spots reads hot spot 0's offset
/// instead of past the packet.
/// </summary>
inline constexpr bool FixShortHotSpotPackets = false;

/// <summary>
/// Two mechs' retail hot spot files hold wrong offsets, so shots start and hits show far from the mech: the Thor's
/// (th.hsp) run packet puts both arms and both legs 92 to 169 units up (24 to 41 walking), and the Hollander's (hl.hsp)
/// packet 8 has one frame of hot spot 2 at 3.1e11 units up. With the fix those points read the walk packet's (the
/// frame at the same point of the stride) and the neighbouring frame's (<see cref="MCBattleMechType::RepairHotSpots"/>).
/// A co-op campaign always has it: shots start where the mech is drawn on every player's screen.
/// </summary>
inline constexpr bool FixBadHotSpotData = false;

/// <summary>An ABL module's static arrays start zeroed instead of 0xff (the original heap's fill).</summary>
inline constexpr bool FixAblUninitializedStatics = false;

/// <summary>The mech actor's fields the original left uninitialised start at 0 instead of -1.</summary>
inline constexpr bool FixUninitializedMechActor = false;
