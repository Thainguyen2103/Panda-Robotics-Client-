#pragma once

#include <stddef.h>
#include <stdint.h>

namespace moonVision
{
struct Box { int left, top, right, bottom; };
struct Gaze { int16_t x = 0, y = 0; bool tracked = false; };
constexpr uint32_t GazeHoldMs = 1350;

inline int closestFace(const Box *boxes, size_t count, int width, int height)
{
  int best = -1;
  int64_t distance = 0;
  for (size_t i = 0; i < count; ++i)
  {
    const auto &box = boxes[i];
    const int64_t x = box.left + box.right - width;
    const int64_t y = box.top + box.bottom - height;
    const auto squared = x * x + y * y;
    if (best < 0 || squared < distance)
    {
      best = static_cast<int>(i);
      distance = squared;
    }
  }
  return best;
}

inline Gaze gazeFor(Box box, int width, int height)
{
  return {static_cast<int16_t>(1000 * (box.left + box.right - width) / width),
          static_cast<int16_t>(1000 * (box.top + box.bottom - height) / height), true};
}

inline int faceOverlapScore(Box a, Box b)
{
  const int left = a.left > b.left ? a.left : b.left;
  const int top = a.top > b.top ? a.top : b.top;
  const int right = a.right < b.right ? a.right : b.right;
  const int bottom = a.bottom < b.bottom ? a.bottom : b.bottom;
  if (right <= left || bottom <= top)
    return 0;
  const int overlap = (right - left) * (bottom - top);
  const int area = (a.right - a.left) * (a.bottom - a.top) + (b.right - b.left) * (b.bottom - b.top);
  return 1000 * overlap / (area - overlap);
}

inline bool overlapsFace(Box a, Box b)
{
  return faceOverlapScore(a, b) >= 200;
}

inline int matchingFace(Box previous, const Box *boxes, size_t count)
{
  int best = -1, bestScore = 199;
  for (size_t i = 0; i < count; ++i)
  {
    const int score = faceOverlapScore(previous, boxes[i]);
    if (score > bestScore)
    {
      best = static_cast<int>(i);
      bestScore = score;
    }
  }
  return best;
}

inline uint32_t packGaze(Gaze gaze)
{
  return gaze.tracked ? (1UL << 22) | (uint32_t(gaze.y + 1000) << 11) | uint32_t(gaze.x + 1000) : 0;
}

inline Gaze readGaze(uint32_t position, uint32_t age)
{
  if (!position || age > GazeHoldMs)
    return {};
  return {static_cast<int16_t>(int(position & 2047) - 1000),
          static_cast<int16_t>(int((position >> 11) & 2047) - 1000), true};
}
}
