#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

/// <summary>Transport-safe batching for the world's packed four-byte update events.</summary>
namespace MCMPWorldStatePackets
{
    inline constexpr size_t ChunkOffset = 10;
    inline constexpr size_t MaxMessageSize = 0x1ff;
    inline constexpr size_t MaxChunksPerMessage = (MaxMessageSize - ChunkOffset) / sizeof(uint32_t);

    /// <summary>Calls <paramref name="sendBatch"/> in order with each bounded batch of pending world events.</summary>
    template <class SendBatch> void ForEachBatch(std::span<const uint32_t> chunks, SendBatch&& sendBatch)
    {
        for (size_t offset = 0; offset < chunks.size();)
        {
            const size_t count = std::min(MaxChunksPerMessage, chunks.size() - offset);
            sendBatch(chunks.subspan(offset, count));
            offset += count;
        }
    }
}
