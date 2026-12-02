#include "stdafx.h"
#include "logistics/MCLogPort.h"
#include "lib/MCFatal.h"
#include "lib/MCFile.h"
#include "main/MCGamePaths.h"

namespace
{
    /// <summary>The art <see cref="LogArt"/> loaded, by file name.</summary>
    std::unordered_map<std::string, std::shared_ptr<MCLogPort>> LoadedArt;
}

auto LogArt(std::string_view fileName) -> std::shared_ptr<MCLogPort>
{
    const std::string name(fileName);

    if (const auto found = LoadedArt.find(name); found != LoadedArt.end())
    {
        return found->second;
    }

    auto art = std::make_shared<MCLogPort>();
    art->Load(name);
    return LoadedArt.emplace(name, std::move(art)).first->second;
}

auto LogScreenArt(std::string_view name) -> std::shared_ptr<MCLogPort>
{
    return LogArt(std::format("{}logart\\{}", ArtPath, name));
}

auto ClearLogArt() -> void
{
    LoadedArt.clear();
}

auto MCLogPort::Init(int32_t width, int32_t height) -> int32_t
{
    return MakeBitmap(width, height);
}

auto MCLogPort::ClearBakedDropFlags(std::span<uint8_t> pixels, int32_t width, int32_t height) -> int32_t
{
    // The flag sprite's palette indices (the game palette, as the campaign pictures use it): the grey fill is used by
    // nothing else in them; the others also appear in the terrain, so they only count near a fill pixel.
    constexpr uint8_t flagFill = 27;
    constexpr std::array<uint8_t, 17> flagIndices = {16, 19, 22, 23, 24, 25, 26, 27, 38,
                                                     49, 50, 53, 54, 163, 170, 185, 202};
    constexpr int32_t clusterGap = 3;
    constexpr int32_t minFlagFill = 20;
    constexpr int32_t margin = 2;

    if (width <= 0 || height <= 0 || pixels.size() < static_cast<size_t>(width) * static_cast<size_t>(height))
    {
        return 0;
    }

    const auto at = [&](int32_t x, int32_t y) -> uint8_t& { return pixels[static_cast<size_t>(y * width + x)]; };
    std::array<bool, 256> isFlagIndex{};
    for (const uint8_t index : flagIndices)
    {
        isFlagIndex[index] = true;
    }

    // The fill pixels, grouped into flags: pixels within a few of each other (the text and the star break the fill up).
    std::vector<uint8_t> seen(static_cast<size_t>(width) * static_cast<size_t>(height), 0);
    std::vector<uint8_t> masked(seen.size(), 0);
    int32_t flags = 0;

    for (int32_t startY = 0; startY < height; startY++)
    {
        for (int32_t startX = 0; startX < width; startX++)
        {
            if (at(startX, startY) != flagFill || seen[static_cast<size_t>(startY * width + startX)] != 0)
            {
                continue;
            }

            int32_t minX = startX;
            int32_t maxX = startX;
            int32_t minY = startY;
            int32_t maxY = startY;
            int32_t count = 0;
            std::vector<std::pair<int32_t, int32_t>> stack = {{startX, startY}};
            seen[static_cast<size_t>(startY * width + startX)] = 1;

            while (!stack.empty())
            {
                const auto [x, y] = stack.back();
                stack.pop_back();
                ++count;
                minX = std::min(minX, x);
                maxX = std::max(maxX, x);
                minY = std::min(minY, y);
                maxY = std::max(maxY, y);

                for (int32_t dy = -clusterGap; dy <= clusterGap; dy++)
                {
                    for (int32_t dx = -clusterGap; dx <= clusterGap; dx++)
                    {
                        const int32_t nx = x + dx;
                        const int32_t ny = y + dy;

                        if (nx < 0 || ny < 0 || nx >= width || ny >= height || at(nx, ny) != flagFill ||
                            seen[static_cast<size_t>(ny * width + nx)] != 0)
                        {
                            continue;
                        }

                        seen[static_cast<size_t>(ny * width + nx)] = 1;
                        stack.emplace_back(nx, ny);
                    }
                }
            }

            if (count < minFlagFill)
            {
                continue;
            }

            // Each row of the flag's box, from its first to its last flag-coloured pixel, is the flag.
            const int32_t left = std::max(minX - margin, 0);
            const int32_t right = std::min(maxX + margin, width - 1);
            const int32_t top = std::max(minY - margin, 0);
            const int32_t bottom = std::min(maxY + margin, height - 1);

            for (int32_t y = top; y <= bottom; y++)
            {
                int32_t first = -1;
                int32_t last = -1;

                for (int32_t x = left; x <= right; x++)
                {
                    if (isFlagIndex[at(x, y)])
                    {
                        first = first < 0 ? x : first;
                        last = x;
                    }
                }

                for (int32_t x = first; first >= 0 && x <= last; x++)
                {
                    masked[static_cast<size_t>(y * width + x)] = 1;
                }
            }

            ++flags;
        }
    }

    if (flags == 0)
    {
        return 0;
    }

    // Fill the painted-over pixels from the terrain around them: each takes the colour of the nearest pixel left alone
    // (a breadth-first sweep in from the edge of the patch).
    std::vector<std::pair<int32_t, int32_t>> frontier;
    for (int32_t y = 0; y < height; y++)
    {
        for (int32_t x = 0; x < width; x++)
        {
            if (masked[static_cast<size_t>(y * width + x)] != 0)
            {
                continue;
            }

            for (const auto [dx, dy] : std::array<std::pair<int32_t, int32_t>, 4>{{{1, 0}, {-1, 0}, {0, 1}, {0, -1}}})
            {
                const int32_t nx = x + dx;
                const int32_t ny = y + dy;

                if (nx >= 0 && ny >= 0 && nx < width && ny < height && masked[static_cast<size_t>(ny * width + nx)] != 0)
                {
                    frontier.emplace_back(x, y);
                    break;
                }
            }
        }
    }

    for (size_t head = 0; head < frontier.size(); head++)
    {
        const auto [x, y] = frontier[head];

        for (const auto [dx, dy] : std::array<std::pair<int32_t, int32_t>, 4>{{{1, 0}, {-1, 0}, {0, 1}, {0, -1}}})
        {
            const int32_t nx = x + dx;
            const int32_t ny = y + dy;

            if (nx >= 0 && ny >= 0 && nx < width && ny < height && masked[static_cast<size_t>(ny * width + nx)] != 0)
            {
                at(nx, ny) = at(x, y);
                masked[static_cast<size_t>(ny * width + nx)] = 0;
                frontier.emplace_back(nx, ny);
            }
        }
    }

    return flags;
}

auto MCLogPort::Load(std::string_view fileName) -> void
{
    Load(fileName, false);
}

auto MCLogPort::Load(std::string_view fileName, bool clearDropFlags) -> void
{
    MCFile file;

    if (file.Open(std::format("{}{}", ArtPath, fileName)) != 0 && file.Open(fileName) != 0)
    {
        GeneralMsg(std::format("Error reading '{}'", fileName));
    }

    const uint32_t size = file.FileSize();

    if (size == 0)
    {
        GeneralMsg(std::format("Error reading '{}'", fileName));
    }

    std::vector<uint8_t> data(size);
    file.Read(data);
    file.Close();

    // A TGA header: the 16-bit width and height at +0x0c/+0x0e; the 8-bit pixels follow the 18-byte header and a
    // 256-entry palette.
    int16_t tgaWidth = 0;
    int16_t tgaHeight = 0;
    std::memcpy(&tgaWidth, data.data() + 0x0c, sizeof(tgaWidth));
    std::memcpy(&tgaHeight, data.data() + 0x0e, sizeof(tgaHeight));
    Init(tgaWidth, tgaHeight);

    if (clearDropFlags && data.size() >= 0x312 + static_cast<size_t>(tgaHeight) * static_cast<size_t>(tgaWidth))
    {
        ClearBakedDropFlags(std::span<uint8_t>(data).subspan(0x312), tgaWidth, tgaHeight);
    }

    const std::shared_ptr<MCTexture> texture = Bitmap().Texture.lock();
    std::memcpy(MCRenderer::LockTexture(*texture).data(), data.data() + 0x312,
                static_cast<size_t>(tgaHeight * tgaWidth));
    MCRenderer::UnlockTexture(*texture);
}

auto MCLogPort::Destroy() -> void
{
    FreeBitmap();
}
