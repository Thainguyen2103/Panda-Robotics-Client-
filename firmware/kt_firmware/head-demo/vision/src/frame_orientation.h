#pragma once

#include <stddef.h>
#include <stdint.h>

namespace moonVision
{
inline void rotateClockwise(const uint16_t *source, uint16_t *result, size_t width, size_t height)
{
  // Each RGB565 pixel moves intact. Tiling keeps both sides reasonably local in PSRAM.
  constexpr size_t tile = 16;
  for (size_t top = 0; top < height; top += tile)
  {
    const size_t bottom = top + tile < height ? top + tile : height;
    for (size_t left = 0; left < width; left += tile)
    {
      const size_t right = left + tile < width ? left + tile : width;
      for (size_t y = top; y < bottom; ++y)
        for (size_t x = left; x < right; ++x)
          result[x * height + (height - 1 - y)] = source[y * width + x];
    }
  }
}
}
