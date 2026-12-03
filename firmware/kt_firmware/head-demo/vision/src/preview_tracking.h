#pragma once

#include "face_tracking.h"

#include <algorithm>
#include <array>
#include <cstdlib>

namespace moonView
{
struct Patch
{
  std::array<uint8_t, 64> samples{};
  int mean = 0;
  int contrast = 0;
};

inline Patch samplePatch(const uint8_t *pixels, int stride, moonVision::Box box)
{
  Patch patch;
  const int width = box.right - box.left, height = box.bottom - box.top;
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 8; ++x)
    {
      const int row = box.top + (7 + 2 * y) * height / 28;
      const int col = box.left + (7 + 2 * x) * width / 28;
      const auto *p = pixels + 2 * (row * stride + col);
      const int red = p[0] & 0xf8, green = ((p[0] & 7) << 5) | ((p[1] & 0xe0) >> 3);
      const int blue = (p[1] & 31) << 3;
      const auto gray = static_cast<uint8_t>((red + green * 2 + blue) / 4);
      patch.samples[y * 8 + x] = gray;
      patch.mean += gray;
    }
  patch.mean /= static_cast<int>(patch.samples.size());
  for (const auto sample : patch.samples)
    patch.contrast += std::abs(sample - patch.mean);
  patch.contrast /= static_cast<int>(patch.samples.size());
  return patch;
}

inline bool followPatch(const uint8_t *pixels, int width, int height, const Patch &reference,
                        moonVision::Box &box, int radius)
{
  if (reference.contrast < 9)
    return false;

  moonVision::Box best = box;
  int bestScore = 0x7fffffff;
  const auto search = [&](moonVision::Box origin, int range, int step) {
    for (int y = -range; y <= range; y += step)
      for (int x = -range; x <= range; x += step)
      {
        const moonVision::Box candidate{origin.left + x, origin.top + y, origin.right + x, origin.bottom + y};
        if (candidate.left < 0 || candidate.top < 0 || candidate.right >= width || candidate.bottom >= height)
          continue;
        const Patch patch = samplePatch(pixels, width, candidate);
        const int lighting = patch.mean - reference.mean;
        if (std::abs(lighting) > 42 || patch.contrast < reference.contrast / 2)
          continue;
        int score = 0;
        for (size_t i = 0; i < patch.samples.size(); ++i)
          score += std::abs(patch.samples[i] - reference.samples[i] - lighting);
        score += 2 * (std::abs(candidate.left - box.left) + std::abs(candidate.top - box.top));
        if (score < bestScore)
        {
          best = candidate;
          bestScore = score;
        }
      }
  };
  search(box, radius, 8);
  search(best, 6, 3);
  if (bestScore > static_cast<int>(reference.samples.size()) * std::clamp(reference.contrast * 3 / 4, 9, 14))
    return false;
  box = best;
  return true;
}
}
