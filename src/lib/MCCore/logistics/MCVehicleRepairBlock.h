#pragma once

#include "logistics/MCLogObject.h"

class MCGuiEvent;
class MCLogVehicle;

/// <summary>A vehicle's panel on the repair screen (vehicles can't be refitted: mostly a status bar).</summary>
/// <remarks>Original source: <c>logistics\mrblock.cpp</c> (<c>VehicleRepairBlock</c>).</remarks>
class MCVehicleRepairBlock : public MCLogObject
{
public:
    ~MCVehicleRepairBlock() override;

    void Init(std::shared_ptr<MCLogVehicle> logVehicle);

    /// <summary>Nothing of its own (the inlined <see cref="MCLogObject::Destroy"/>).</summary>
    void Destroy() override;

    /// <summary>Selecting the vehicle and dragging it back to the inventory.</summary>
    void HandleEvent(MCGuiEvent& event) override;

    /// <summary>Draws the damage diagram into <paramref name="port"/> (the vehicle's mask).</summary>
    void DrawDamageDiagram(MCLogPort& port) const;

    /// <summary>As <see cref="MCMechRepairBlock::DrawBackground"/>.</summary>
    void DrawBackground(int32_t row, MCOptionalRef<MCLogPort> port);

    /// <summary>Port: as <see cref="MCMechRepairBlock::DrawRow"/>.</summary>
    void DrawRow(MCLogPort& port, int32_t top);

    /// <summary>
    /// Port: draws the picked-up vehicle's drag icon into <paramref name="surface"/> (0x1e square): its body diagram
    /// at (2, 0) over colour 0x10.
    /// </summary>
    void OnBeginDrag(MCLogPort& surface) const;

    /// <summary>Draws the status bar into <paramref name="port"/> at <paramref name="xPos"/>.</summary>
    void SetBar(MCLogPort& port, int32_t xPos) const;

    /// <summary>The force row the block stands for (after the mechs).</summary>
    int32_t SlotIndex = 0;
    /// <summary>The vehicle (null once it is gone); the caller keeps it as its pin.</summary>
    std::shared_ptr<MCLogVehicle> Vehicle() const { return _Vehicle.lock(); }

private:
    /// <summary>The vehicle the block refers to (<see cref="Vehicle"/>).</summary>
    std::weak_ptr<MCLogVehicle> _Vehicle;

    /// <summary>Port: the panel into <paramref name="port"/> with its top at <paramref name="top"/>.</summary>
    void PaintRow(MCLogPort& port, int32_t top, bool briefing, bool framed);

    /// <summary>
    /// Draws the assigned campaign pilot into the pilot panel of a pilot-required vehicle's row, where a mech's row has
    /// it (portrait, callsign, rank, the four skill bars and one pip per point of health). Nothing without a pilot.
    /// </summary>
    void PaintPilot(MCLogPort& port, int32_t top) const;

    /// <summary>The vehicle dropped on the inventory: it leaves the force.</summary>
    void LeaveForce() const;

    /// <summary>
    /// The Repair All button of a co-op campaign vehicle (a mech's button): restores the internal structure, then the
    /// armor, as far as the shared resource points go, and synchronizes the vehicle's profile and the wallet.
    /// </summary>
    void RepairAll();
};
