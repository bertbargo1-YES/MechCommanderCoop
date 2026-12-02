#include "stdafx.h"
#include "gui/MCHardwareCursor.h"
#include "gui/MCGuiSystem.h"
#include "gui/MCUpdateDisplay.h"
#include "color/MCPalette.h"
#include "platform/MCInput.h"
#include "vfx/MCVfxFunctions.h"

namespace
{
    /// <summary>The cursor shapes as pictures, made by MCHardwareCursorPreload.</summary>
    std::vector<MCCursorImage> ShapeImages;

    /// <summary>What this frame's cursor carries (MCHardwareCursorCarry).</summary>
    bool Carrying = false;
    MCCursorImage Carried;

    /// <summary>Draws a shape onto a pane of <paramref name="fill"/>, hot spot at (hotX, hotY).</summary>
    std::vector<uint8_t> DrawShape(std::span<const uint8_t> shapeTable, int32_t shapeNum, int32_t width, int32_t height,
                                   int32_t hotX, int32_t hotY, uint8_t fill)
    {
        const std::shared_ptr<MCWindow> window = MCWindow::Make(width, height);
        std::ranges::fill(window->Bytes(), fill);
        AGShapeDraw(MCPane::Over(window), shapeTable, shapeNum, hotX, hotY);
        return {window->Bytes().begin(), window->Bytes().end()};
    }
}

MCCursorImage MCCursorImageFromShape(std::span<const uint8_t> shapeTable, int32_t shapeNum)
{
    const int32_t resolution = VfxShapeResolution(shapeTable, shapeNum);
    const int32_t minXY = VfxShapeMinxy(shapeTable, shapeNum);
    const int32_t width = resolution >> 16;
    const int32_t height = resolution & 0xffff;

    if (width <= 0 || height <= 0)
    {
        return {};
    }

    const int32_t hotX = -(minXY >> 16);
    const int32_t hotY = -static_cast<int16_t>(minXY);
    // Drawn twice, over 0 and over 255: a pixel the shape skips keeps the background, so it differs between the two.
    const std::vector<uint8_t> overBlack = DrawShape(shapeTable, shapeNum, width, height, hotX, hotY, 0);
    const std::vector<uint8_t> overWhite = DrawShape(shapeTable, shapeNum, width, height, hotX, hotY, 0xff);
    MCCursorImage image = MCCursorImage::Blank(width, height, hotX, hotY);

    for (size_t i = 0; i < image.Pixels.size(); ++i)
    {
        if (overBlack[i] != overWhite[i])
        {
            continue;
        }

        image.Pixels[i] = overBlack[i];
        image.Opaque[i] = 1;
    }

    return image;
}

MCCursorImage MCCursorImageFromPane(const MCPane& pane, int32_t hotX, int32_t hotY)
{
    const std::shared_ptr<MCWindow> window = pane.Window.lock();

    if (window == nullptr || window->Pixels == nullptr)
    {
        return {};
    }

    const int32_t width = pane.X1 - pane.X0 + 1;
    const int32_t height = pane.Y1 - pane.Y0 + 1;

    if (width <= 0 || height <= 0)
    {
        return {};
    }

    MCCursorImage image = MCCursorImage::Blank(width, height, hotX, hotY);
    const int32_t pitch = window->XMax + 1;

    for (int32_t y = 0; y < height; ++y)
    {
        const std::span<const uint8_t> row = window->Bytes().subspan(
            static_cast<size_t>(pane.Y0 + y) * static_cast<size_t>(pitch) + static_cast<size_t>(pane.X0),
            static_cast<size_t>(width));
        std::ranges::copy(row, image.Pixels.begin() + static_cast<ptrdiff_t>(y) * width);
    }

    std::ranges::fill(image.Opaque, 1);
    return image;
}

MCCursorImage MCStarCursorImage(uint8_t fillIndex, uint8_t outlineIndex, uint8_t digitIndex, int32_t digit)
{
    constexpr int32_t size = 27;
    constexpr int32_t center = 13;
    constexpr float outerRadius = 11.5f;
    constexpr float innerRadius = 4.6f;
    constexpr float pi = 3.14159265f;

    // The star's ten corners, alternating tip and notch, the first tip straight up.
    std::array<std::array<float, 2>, 10> corners{};

    for (size_t corner = 0; corner < corners.size(); ++corner)
    {
        const float angle = -pi / 2.0f + static_cast<float>(corner) * pi / 5.0f;
        const float radius = corner % 2 == 0 ? outerRadius : innerRadius;
        corners[corner] = {std::cos(angle) * radius, std::sin(angle) * radius};
    }

    // Whether (x, y), measured from the middle, is inside the star (even-odd rule).
    const auto inside = [&corners](float x, float y)
    {
        bool in = false;

        for (size_t corner = 0, previous = corners.size() - 1; corner < corners.size(); previous = corner++)
        {
            const auto& a = corners[corner];
            const auto& b = corners[previous];

            if ((a[1] > y) != (b[1] > y) && x < (b[0] - a[0]) * (y - a[1]) / (b[1] - a[1]) + a[0])
            {
                in = !in;
            }
        }

        return in;
    };

    std::array<bool, size * size> star{};

    for (int32_t y = 0; y < size; ++y)
    {
        for (int32_t x = 0; x < size; ++x)
        {
            star[static_cast<size_t>(y * size + x)] =
                inside(static_cast<float>(x - center), static_cast<float>(y - center));
        }
    }

    MCCursorImage image = MCCursorImage::Blank(size, size, center, center);

    for (int32_t y = 0; y < size; ++y)
    {
        for (int32_t x = 0; x < size; ++x)
        {
            const auto at = static_cast<size_t>(y * size + x);

            if (star[at])
            {
                image.Pixels[at] = fillIndex;
                image.Opaque[at] = 1;
                continue;
            }

            // The ring: a pixel outside the star that touches it.
            bool touches = false;

            for (int32_t dy = -1; dy <= 1 && !touches; ++dy)
            {
                for (int32_t dx = -1; dx <= 1 && !touches; ++dx)
                {
                    const int32_t nx = x + dx;
                    const int32_t ny = y + dy;
                    touches = nx >= 0 && ny >= 0 && nx < size && ny < size &&
                              star[static_cast<size_t>(ny * size + nx)];
                }
            }

            if (touches)
            {
                image.Pixels[at] = outlineIndex;
                image.Opaque[at] = 1;
            }
        }
    }

    // The number in the middle: a 3 x 5 digit, a bit per pixel (top row first, the left pixel the highest bit).
    constexpr std::array<std::array<uint8_t, 5>, 3> digits = {{
        {0b010, 0b110, 0b010, 0b010, 0b111},
        {0b111, 0b001, 0b111, 0b100, 0b111},
        {0b111, 0b001, 0b111, 0b001, 0b111},
    }};

    if (digit >= 1 && digit <= static_cast<int32_t>(digits.size()))
    {
        for (int32_t row = 0; row < 5; ++row)
        {
            for (int32_t column = 0; column < 3; ++column)
            {
                if ((digits[static_cast<size_t>(digit - 1)][static_cast<size_t>(row)] >> (2 - column) & 1) != 0)
                {
                    const auto at = static_cast<size_t>((center - 2 + row) * size + (center - 1 + column));
                    image.Pixels[at] = digitIndex;
                    image.Opaque[at] = 1;
                }
            }
        }
    }

    return image;
}

void MCHardwareCursorPreload(std::span<const MCRegisteredBlock> shapes)
{
    ShapeImages.assign(128, {});

    for (size_t shape = 0; shape < ShapeImages.size() && shape < shapes.size(); ++shape)
    {
        if (!shapes[shape].Empty())
        {
            ShapeImages[shape] = MCCursorImageFromShape(shapes[shape].Bytes(), 0);
        }
    }

    // The hand-over stars, one per co-op player: red 1, blue 2, green 3, each with a dark ring and a white number. The
    // game's palette entries nearest these colours are used (6 bits per channel).
    const auto nearest = [](int32_t r, int32_t g, int32_t b)
    {
        int32_t best = 0;
        int32_t bestDistance = std::numeric_limits<int32_t>::max();
        const std::span<MCVfxRgb, MCPalette::ColorCount> colors = GamePalette().Colors();

        for (int32_t index = 0; index < MCPalette::ColorCount; ++index)
        {
            const MCVfxRgb color = colors[static_cast<size_t>(index)];
            const int32_t dr = color.R - r;
            const int32_t dg = color.G - g;
            const int32_t db = color.B - b;
            const int32_t distance = dr * dr + dg * dg + db * db;

            if (distance < bestDistance)
            {
                bestDistance = distance;
                best = index;
            }
        }

        return static_cast<uint8_t>(best);
    };

    const uint8_t ring = nearest(6, 4, 2);
    const uint8_t white = nearest(63, 63, 63);
    const std::array<std::array<int32_t, 3>, 3> starColors = {{{60, 5, 5}, {10, 22, 63}, {6, 50, 10}}};

    for (int32_t player = 0; player < 3; ++player)
    {
        const std::array<int32_t, 3>& color = starColors[static_cast<size_t>(player)];
        ShapeImages[static_cast<size_t>(MCHandOverCursorShape + player)] =
            MCStarCursorImage(nearest(color[0], color[1], color[2]), ring, white, player + 1);
    }

    MCCursor::Preload(ShapeImages);
}

void MCHardwareCursorNewFrame()
{
    Carrying = false;
}

bool MCHardwareCursorCarry(MCGuiObject& object, const MCPane& pixels)
{
    if (GSoftwareCursor != 0 || MCInput::Display() == nullptr)
    {
        return false;
    }

    // The object was placed from the mouse position of the message the game handled last; the same offset under
    // the live mouse keeps it where the game put it relative to the cursor.
    const MCPoint mouse = MCInput::GetMessagePos();
    const int32_t offsetX = mouse.x - object.GlobalX();
    const int32_t offsetY = mouse.y - object.GlobalY();

    if (offsetX < 0 || offsetY < 0 || offsetX >= object.Width() || offsetY >= object.Height())
    {
        return false;
    }

    MCCursorImage image = MCCursorImageFromPane(pixels, offsetX, offsetY);

    if (image.Width == 0)
    {
        return false;
    }

    Carried = std::move(image);
    Carrying = true;
    return true;
}

void MCHardwareCursorUpdate()
{
    const int32_t shape = GuiSystem().CursorShape;
    const bool hasShape = shape >= 0 && static_cast<size_t>(shape) < ShapeImages.size() &&
                          ShapeImages[static_cast<size_t>(shape)].Width > 0;

    if (Carrying)
    {
        Carrying = false;
        MCCursor::Show(hasShape ? MCCursorImage::Overlay(Carried, ShapeImages[static_cast<size_t>(shape)]) : Carried);
    }
    else if (hasShape)
    {
        MCCursor::ShowShape(static_cast<size_t>(shape));
    }
    else
    {
        MCCursor::Hide();
    }
}
