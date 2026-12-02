#include "stdafx.h"
#include "object/MCObjectDrawing.h"
#include "camera/MCCamera.h"
#include "camera/MCCameraList.h"
#include "camera/MCViewWindow.h"
#include "color/MCPalette.h"
#include "engine/MCElementBuffer.h"
#include "engine/MCEllipseElement.h"
#include "engine/MCLineElement.h"
#include "mission/MCScenario.h"
#include "terrain/MCTerrain.h"

bool DrawExtents = false;

MCVector2D ProjectToScreen(const MCVector3D& position, const MCCamera& camera)
{
    MCVector2D screen100;

    if (Terrain() != nullptr)
    {
        screen100 = MCTerrain::ProjectTerrain(position);
    }

    MCVector2D screen;
    screen.X = (screen100.X - camera.ScreenUL.X) + camera.HalfWidth;
    screen.Y = (screen100.Y - camera.ScreenUL.Y) + camera.HalfHeight;
    return screen;
}

void DrawExtentEllipse(const MCVector3D& position, MCVector2D size)
{
    const float sx = position.X - Eye()->Position.X;
    const float sy = position.Y - Eye()->Position.Y;
    MCVector2D center;
    center.X = sx * Eye()->CosAngle + sy * Eye()->CosAngle + Eye()->HalfWidth;
    center.Y = ((sx * Eye()->SinAngle + Eye()->HalfHeight) - sy * Eye()->SinAngle) - (position.Z - Eye()->Position.Z);
    ElementList().OpenGroup(-50000, true);
    // Port: an overlay, on the screen over the view: it follows the object through the zoom.
    center = MCOverlayPoint(center);
    size.X *= MCOverlay.ScaleX;
    size.Y *= MCOverlay.ScaleY;
    ElementList().Add(ElementList().Make<MCEllipseElement>(center, size, 0xfe, -50000));
}

void DrawGroundCircle(const MCVector3D& center, float radius, int32_t color)
{
    constexpr int32_t segments = 72;
    constexpr float twoPi = 6.2831853f;
    const std::shared_ptr<MCCamera> eye = Eye();

    if (eye == nullptr || radius <= 0.0f)
    {
        return;
    }

    ElementList().OpenGroup(-50000, true);
    MCVector2D previous;

    for (int32_t i = 0; i <= segments; i++)
    {
        const float angle = twoPi * static_cast<float>(i) / static_cast<float>(segments);
        MCVector3D point = center;
        point.X += radius * std::cos(angle);
        point.Y += radius * std::sin(angle);
        point.Z = MCTerrain::GetTerrainElevation(point);

        const float sx = point.X - eye->Position.X;
        const float sy = point.Y - eye->Position.Y;
        MCVector2D screen;
        screen.X = sx * eye->CosAngle + sy * eye->CosAngle + eye->HalfWidth;
        screen.Y = ((sx * eye->SinAngle + eye->HalfHeight) - sy * eye->SinAngle) - (point.Z - eye->Position.Z);
        screen = MCOverlayPoint(screen);

        if (i > 0)
        {
            ElementList().Add(ElementList().Make<MCLineElement>(previous, screen, color, std::nullopt, -50000, -1));
        }

        previous = screen;
    }
}

int32_t NearestPaletteColor(int32_t red, int32_t green, int32_t blue)
{
    const std::span<MCVfxRgb, MCPalette::ColorCount> colors = GamePalette().Colors();
    int32_t best = 0;
    int32_t bestDistance = std::numeric_limits<int32_t>::max();

    for (int32_t i = 0; i < MCPalette::ColorCount; i++)
    {
        const MCVfxRgb& rgb = colors[static_cast<size_t>(i)];
        const int32_t dr = static_cast<int32_t>(rgb.R) - red;
        const int32_t dg = static_cast<int32_t>(rgb.G) - green;
        const int32_t db = static_cast<int32_t>(rgb.B) - blue;
        const int32_t distance = dr * dr + dg * dg + db * db;

        if (distance < bestDistance)
        {
            bestDistance = distance;
            best = i;
        }
    }

    return best;
}
