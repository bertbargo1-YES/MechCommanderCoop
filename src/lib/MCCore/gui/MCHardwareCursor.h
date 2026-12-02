#pragma once

// Port-only: the game's cursor shown as the system (hardware) cursor instead of drawn into the frame, so it follows
// the mouse at the desktop's rate. While something is dragged (the logistics screens' DragIcon), the dragged picture
// becomes part of the cursor too. PREFS "SoftwareCursor" (gSoftwareCursor) keeps the original's drawn cursor.

#include "platform/MCCursor.h"
#include "platform/MCRegisteredBlock.h"

class MCGuiObject;

/// <summary>
/// A cursor shape as a cursor picture: shape <paramref name="shapeNum"/> of <paramref name="shapeTable"/> as
/// <c>AG_shape_draw</c> draws it, its skipped pixels transparent, its hot spot the shape's origin.
/// </summary>
MCCursorImage MCCursorImageFromShape(std::span<const uint8_t> shapeTable, int32_t shapeNum);

/// <summary>The whole of <paramref name="pane"/> as an opaque cursor picture with its hot spot at (hotX, hotY).</summary>
MCCursorImage MCCursorImageFromPane(const MCPane& pane, int32_t hotX, int32_t hotY);

/// <summary>
/// The shape number of the star cursor shown while a unit hand-over to co-op player 1 is armed (Ctrl+Alt+F1); players
/// 2 and 3 have the next two shapes (red, blue and green stars with their number in the middle). The game has no such
/// shapes: <see cref="MCHardwareCursorPreload"/> makes them in code, past the shapes <c>cursors.pak</c> holds. They
/// exist only as system cursors, not for the drawn (software) cursor.
/// </summary>
inline constexpr int32_t MCHandOverCursorShape = 120;

/// <summary>
/// A five-pointed star as a cursor picture, 27 x 27 with its hot spot at the middle: <paramref name="fillIndex"/>
/// inside, <paramref name="outlineIndex"/> in a one-pixel ring around it, transparent beyond. A <paramref name="digit"/>
/// of 1 to 3 is drawn in <paramref name="digitIndex"/>, three pixels wide and five tall, in the middle.
/// </summary>
MCCursorImage MCStarCursorImage(uint8_t fillIndex, uint8_t outlineIndex, uint8_t digitIndex = 0, int32_t digit = 0);

/// <summary>Makes the system cursors of every loaded shape in <paramref name="shapes"/>; <c>aSystem::init</c> calls it.</summary>
void MCHardwareCursorPreload(std::span<const MCRegisteredBlock> shapes);

/// <summary>Forgets what the last frame's cursor carried; <c>UpdateDisplay</c> calls it before the GUI draws.</summary>
void MCHardwareCursorNewFrame();

/// <summary>
/// Called by a dragged object instead of drawing itself: when the system cursor is on and the mouse (where the game
/// last saw it) is over <paramref name="object"/>, takes the object's picture <paramref name="pixels"/> into this
/// frame's cursor, at the same place under the mouse.
/// </summary>
/// <returns>True when the cursor carries the object, which then must not draw itself.</returns>
bool MCHardwareCursorCarry(MCGuiObject& object, const MCPane& pixels);

/// <summary>
/// Shows the current cursor shape (<c>application->cursorShape</c>, -1 for none), over whatever
/// <see cref="MCHardwareCursorCarry"/> took this frame, as the system cursor.
/// </summary>
void MCHardwareCursorUpdate();
