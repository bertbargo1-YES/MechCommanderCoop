#pragma once

// The logistics main menu's callbacks: new campaigns, the cinematics, back to the game, the multiplayer menu and
// the way out. The load/save, preferences and multiplayer connection screens have their own files. Original source:
// logistics\logmain.cpp.

/// <summary>Starts a new original campaign.</summary>
void NewCampaign();

/// <summary>Starts a new Mech Commander Gold (MCX) campaign.</summary>
void NewMcxCampaign();

/// <summary>Opens the multiplayer menu.</summary>
void ShowMultiPlayer();

/// <summary>Replays the campaign's cinematics.</summary>
void ReplayCinema();

/// <summary>Returns from the menu to the logistics screen left (purchase, repair or briefing).</summary>
void ReturnToGame();

/// <summary>Ends the campaign (the player lost): the game quits.</summary>
void GameOverMan();

/// <summary>Back to the main menu (stops a modem or serial wait).</summary>
void Cancel();

/// <summary>Leaves the session (multiplayer) and goes back to the main menu; from a lobby launch, the game quits.</summary>
void DoExit();

/// <summary>Host of a co-op session: starts a new original campaign for the whole party (the campaign's start file loaded and sent to every guest).</summary>
void StartNewCooperativeCampaign();

/// <summary>Host of a co-op session: the New Campaign button's answer: asks for confirmation, then <see cref="StartNewCooperativeCampaign"/>.</summary>
void CheckNewCooperativeCampaign();

/// <summary>Host of a co-op session: starts a new expansion (MCX) campaign for the whole party, as <see cref="StartNewCooperativeCampaign"/> does the original one.</summary>
void StartNewCooperativeMcxCampaign();

/// <summary>Host of a co-op session: the MCX button's answer: asks for confirmation, then <see cref="StartNewCooperativeMcxCampaign"/>.</summary>
void CheckNewCooperativeMcxCampaign();

/// <summary>The exit button: asks for confirmation, then <see cref="DoExit"/>.</summary>
void CheckExit();
