#pragma once

#include "lib/MCVector2D.h"
#include "lib/MCVector3D.h"
#include "camera/MCCameraList.h"
#include "mission/MCScenario.h"

class MCCamera;

/// <summary>Set (a debugging switch) to draw every static object's extent radius as an ellipse.</summary>
extern bool DrawExtents;

/// <summary>
/// Where <paramref name="position"/> lands on <paramref name="camera"/>'s screen: its projection onto the terrain,
/// from the camera's upper left, plus half the view.
/// </summary>
MCVector2D ProjectToScreen(const MCVector3D& position, const MCCamera& camera);

/// <summary>
/// Draws the debugging ellipse of an object's extent at <paramref name="position"/> with radii
/// <paramref name="size"/>, as an overlay that follows the object through the zoom.
/// </summary>
void DrawExtentEllipse(const MCVector3D& position, MCVector2D size);

/// <summary>
/// Port addition: draws a circle on the ground about <paramref name="center"/>, <paramref name="radius"/> world units
/// out, in palette colour <paramref name="color"/>, as an overlay (one pixel wide at any zoom). The ring follows the
/// terrain's height, so on the isometric view it reads as an ellipse draped over the hills.
/// </summary>
void DrawGroundCircle(const MCVector3D& center, float radius, int32_t color);

/// <summary>
/// Port addition: the palette index whose colour is nearest the 6-bit-per-channel colour (<paramref name="red"/>,
/// <paramref name="green"/>, <paramref name="blue"/>, each 0-63) in the game palette.
/// </summary>
int32_t NearestPaletteColor(int32_t red, int32_t green, int32_t blue);
