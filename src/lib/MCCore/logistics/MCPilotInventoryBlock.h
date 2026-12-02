#pragma once

#include "logistics/MCInventoryBlock.h"

class MCLogMech;
class MCLogVehicle;
class MCLogWarrior;

/// <summary>An owned MechWarrior in the inventory list: portrait, callsign, rank and skills.</summary>
/// <remarks>Original source: <c>logistics\invblock.cpp</c> (<c>PilotInventoryBlock</c>).</remarks>
class MCPilotInventoryBlock : public MCInventoryBlock
{
public:
    ~MCPilotInventoryBlock() override;

    /// <summary>Shows <paramref name="logWarrior"/>; takes the next free row and loads the portrait.</summary>
    void Init(std::shared_ptr<MCLogWarrior> logWarrior);

    /// <summary>Frees the portrait.</summary>
    void Destroy() override;

    /// <summary>Only draws the disabled state.</summary>
    void Draw() override;

    /// <summary>
    /// Sets <see cref="GreyedOut"/> and moves the block to its row. Port: the row is drawn by <see cref="DrawRow"/>
    /// (the original painted the portrait, callsign, rank and skills here).
    /// </summary>
    void DrawBackground();

    /// <summary>Port: the portrait, callsign and rank, darkened when <see cref="GreyedOut"/>.</summary>
    void DrawRow(MCLogPort& port, int32_t top) override;

    /// <summary>Port: the skills, portrait, rank, health and description.</summary>
    void DrawInfo(MCLogPort& port) override;

    /// <summary>Selection, drag onto a mech or the store (a sale), and the info display.</summary>
    void HandleEvent(MCGuiEvent& event) override;

    /// <summary>
    /// The sale dialog's answer: a confirmed sale lets the pilot go (marked sold back in the store); otherwise the
    /// pilot goes back to the inventory.
    /// </summary>
    void OnSellConfirmed(int32_t result) const;

    /// <summary>
    /// Port (co-op): whether a pilot row is being dragged or carried. Another player's pilot change does not rebuild the
    /// pilot list then (the row holds the grab); the drop does.
    /// </summary>
    static bool DragActive();

    /// <summary>The pilot (null once it is gone); the caller keeps it as its pin.</summary>
    std::shared_ptr<MCLogWarrior> Warrior() const { return _Warrior.lock(); }
    /// <summary>
    /// Set by <see cref="DrawBackground"/> on the repair screen when the selected mech can't take a pilot; blocks
    /// dragging.
    /// </summary>
    bool GreyedOut = false;
    /// <summary>The pilot's portrait (<c>logart\&lt;picture&gt;</c>).</summary>
    std::shared_ptr<MCLogPort> PortraitPort;
    /// <summary>The mech the pilot was last dropped on (repair screen); cleared by <see cref="Init"/>, never read.</summary>
    std::shared_ptr<MCLogMech> Mech() const { return _Mech.lock(); }
    /// <summary>Sets the mech the pilot is in (none: the pilot is unassigned).</summary>
    void SetMech(std::weak_ptr<MCLogMech> mech) { _Mech = std::move(mech); }
    /// <summary>
    /// The vehicle the pilot was last dropped on (<c>MCVehicleRepairBlock::HandleEvent</c>); cleared by
    /// <see cref="Init"/>, never read.
    /// </summary>
    std::shared_ptr<MCLogVehicle> Vehicle() const { return _Vehicle.lock(); }
    /// <summary>Sets the vehicle the pilot is in (none: the pilot is not in a vehicle).</summary>
    void SetVehicle(std::weak_ptr<MCLogVehicle> vehicle) { _Vehicle = std::move(vehicle); }

private:
    /// <summary>The pilot the block refers to (<see cref="Warrior"/>).</summary>
    std::weak_ptr<MCLogWarrior> _Warrior;
    /// <summary>The mech the pilot was last dropped on (repair screen); cleared by <see cref="Init"/>, never read.</summary>
    std::weak_ptr<MCLogMech> _Mech;
    /// <summary>
    /// The vehicle the pilot was last dropped on (<c>MCVehicleRepairBlock::HandleEvent</c>); cleared by
    /// <see cref="Init"/>, never read.
    /// </summary>
    std::weak_ptr<MCLogVehicle> _Vehicle;

    /// <summary>Opens the sale dialog for the pilot.</summary>
    void OfferSale();

    /// <summary>Gives the pilot to <paramref name="mech"/> (force row <paramref name="row"/>) and says so.</summary>
    bool BoardMech(MCLogMech& mech, int32_t row) const;

    /// <summary>
    /// Gives the dragged pilot to force vehicle <paramref name="vehicle"/> (at <paramref name="vehicleIndex"/> in the force
    /// vehicles), as <see cref="BoardMech"/> does for a mech: only a vehicle that requires a campaign pilot, and only
    /// by the player it is assigned to. Returns false on a refusal, and the caller puts the pilot back.
    /// </summary>
    bool BoardVehicle(MCLogVehicle& vehicle, int32_t vehicleIndex) const;

    /// <summary>Puts the pilot back in the inventory with the drop sound (fine over the inventory, refused elsewhere).</summary>
    void BackToInventory(MCGuiEvent& event) const;
};
