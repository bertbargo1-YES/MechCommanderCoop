#include "stdafx.h"
#include "logistics/MCDragIcon.h"
#include "gui/MCGuiSystem.h"
#include "gui/MCHardwareCursor.h"
#include "main/MCCoopDiagnostics.h"
#include "main/MCLogistics.h"
#include "network/MCMultiPlayer.h"
#include "vfx/MCVfxFunctions.h"

namespace
{
    /// <summary>Port (co-op diagnostic): writes a drag line, in a co-op campaign only.</summary>
    void LogDrag(std::string_view event)
    {
        const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
        const std::shared_ptr<MCLogistics> logistics = GlobalLog();

        if (multiplayer == nullptr || !multiplayer->CooperativeCampaign || logistics == nullptr)
        {
            return;
        }

        LogCooperativeCampaignDiagnostic(std::format("MCLogistics: drag {} screen={} grabbed={}", event,
                                                     MCLogisticsStateName(logistics->LogisticsState),
                                                     GuiSystem().GrabbedObject() != nullptr));
    }
} // namespace

auto MCDragIcon::Display() -> void
{
    if (IsShowing() == 0)
    {
        return;
    }

    // Port (co-op diagnostic): an icon on show with nothing holding the grab is a drag no row can put down (looked for
    // since icons stuck to the cursor on host and guest, 2026-11-22; cause not known). Said once per icon.
    if (!LeftBehindLogged && GuiSystem().GrabbedObject() == nullptr)
    {
        LeftBehindLogged = true;
        LogDrag("left behind: the icon is on show and no row holds the grab");
    }

    // Port fix: with the system cursor, the icon rides on the cursor instead of being drawn into the frame, so
    // it follows the mouse as closely as the cursor does.
    if (MCHardwareCursorCarry(*this, Lport()->Frame()))
    {
        return;
    }

    VfxPaneCopy(Lport()->Frame(), 0, 0, *FramePane, 0, 0, -1);
}

auto MCDragIcon::Begin(int32_t xPos, int32_t yPos, int32_t width, int32_t height,
                       const std::function<void(MCLogPort& surface)>& render) -> void
{
    Init(xPos, yPos, width, height);
    MCPane& surface = Lport()->Frame();
    VfxPaneWipe(surface, 0);
    render(*Lport());
    const int32_t right = width - 1;
    const int32_t bottom = height - 1;
    VfxLineDraw(surface, 0, 0, right, 0, 0xea);
    VfxLineDraw(surface, 0, 1, 0, bottom - 1, 0xea);
    VfxLineDraw(surface, right, 1, right, bottom - 1, 0xea);
    VfxLineDraw(surface, 0, bottom, right, bottom, 0xea);
}

auto MCDragIcon::Raise() -> void
{
    ShowGuiWindow(true);
    SetDepth(100);
}

auto MCDragIcon::ShowOn(MCGuiObject& screen, int32_t xPos, int32_t yPos) -> void
{
    screen.AddChild(weak_from_this());
    Raise();
    MoveTo(xPos, yPos, false);
}

auto MCDragIcon::DrawFrom(MCLogPort& surface, int32_t xPos, int32_t yPos,
                          const std::function<void(MCLogPort& port)>& draw) -> void
{
    MCPane& pane = surface.Frame();
    const MCPane whole = pane;
    pane.X0 = whole.X0 - xPos;
    pane.Y0 = whole.Y0 - yPos;
    draw(surface);
    pane = whole;
}

auto MCDragIcon::Create() -> std::shared_ptr<MCDragIcon>
{
    GlobalLog()->DragIcon = MCMakeGui<MCDragIcon>();
    LogDrag("picked up");
    return GlobalLog()->DragIcon;
}

auto MCDragIcon::Current() -> std::shared_ptr<MCDragIcon>
{
    return GlobalLog()->DragIcon;
}

auto MCDragIcon::Remove() -> void
{
    if (GlobalLog()->DragIcon != nullptr)
    {
        LogDrag("put down");
    }

    GlobalLog()->DragIcon.reset();
}

auto MCLogReadOnlyRowIgnoredDragClick(const MCGuiObject& row, const MCGuiEvent& event, std::string_view rowKind,
                                      std::string_view unit, uint32_t ownerId) -> void
{
    const std::shared_ptr<MCMultiPlayer> multiplayer = MultiPlayer();
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();
    const bool button = event.Type == MCGuiEventType::LeftButtonDown || event.Type == MCGuiEventType::RightButtonDown ||
                        event.Type == MCGuiEventType::LeftButtonUp || event.Type == MCGuiEventType::RightButtonUp;

    if (!button || multiplayer == nullptr || !multiplayer->CooperativeCampaign || logistics == nullptr ||
        GuiSystem().GrabbedObject().get() != &row)
    {
        return;
    }

    LogCooperativeCampaignDiagnostic(std::format(
        "MCLogistics: read-only {} row holds the grab and ignored event type={} unit={} owner={} dragIcon={}", rowKind,
        event.Type, unit, ownerId, logistics->DragIcon != nullptr));
}
