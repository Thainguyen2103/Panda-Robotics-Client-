#pragma once

#include <stdint.h>

namespace moonVision
{
constexpr uint32_t ExpressionLifetimeMs = 4000;
constexpr uint8_t ExpressionConfidence = 75;
constexpr uint8_t StableExpressionSamples = 3;
constexpr uint32_t ExpressionCooldownMs = 20000;

enum class Emotion : int8_t { Unknown = -1, Neutral, Happy, Surprised, Sad, Angry, Disgusted, Fearful, Contempt };

constexpr Emotion emotionFromLabel(int label)
{
  return label >= 0 && label <= static_cast<int>(Emotion::Contempt) ?
      static_cast<Emotion>(label) : Emotion::Unknown;
}

struct Observation
{
  uint32_t at;
  uint32_t track;
  uint8_t faces;
  Emotion emotion;
  uint8_t confidence;
  bool expressionObserved;
};

enum class Prompt : uint8_t { None, Happy, Surprised, Sad, Angry, Fearful, Greeting };

class ScenePolicy
{
public:
  void observe(Observation scene);
  void observePresence(uint8_t faces, uint32_t now);
  Prompt pending(uint32_t now) const;
  void spoken(Prompt prompt, uint32_t now);
  uint8_t faces() const { return candidate_.faces; }
  uint8_t visibleFaces() const { return visibleFaces_; }
  void restartObservation();

private:
  Observation candidate_{};
  uint32_t lastSpokenAt_ = 0;
  uint32_t lastGreetingAt_ = 0, visibleSince_ = 0, absentSince_ = 0;
  uint32_t lastExpressionAt_ = 0;
  uint32_t episodeTrack_ = 0;
  Emotion evidence_ = Emotion::Unknown, episode_ = Emotion::Unknown;
  uint8_t samples_ = 0;
  uint8_t visibleFaces_ = 0;
  bool greeted_ = false;
  bool spokeForEpisode_ = false;
};
}
