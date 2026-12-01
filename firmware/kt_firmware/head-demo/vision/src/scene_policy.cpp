#include "scene_policy.h"

namespace moonVision
{
void ScenePolicy::observe(Observation scene)
{
  if (scene.track != candidate_.track || scene.at - candidate_.at > ExpressionLifetimeMs)
    samples_ = 0;
  candidate_ = scene;
  if (!scene.track || scene.emotion == Emotion::Unknown || scene.confidence < ExpressionConfidence)
  {
    samples_ = 0;
    return;
  }
  if (!scene.expressionObserved)
    return;
  if (evidence_ != scene.emotion || scene.at - lastExpressionAt_ > ExpressionLifetimeMs)
    samples_ = 0;
  evidence_ = scene.emotion;
  lastExpressionAt_ = scene.at;
  if (samples_ < StableExpressionSamples)
    ++samples_;
  if (samples_ == StableExpressionSamples && (episodeTrack_ != scene.track || episode_ != scene.emotion))
  {
    episodeTrack_ = scene.track;
    episode_ = scene.emotion;
    spokeForEpisode_ = false;
  }
}

void ScenePolicy::observePresence(uint8_t faces, uint32_t now)
{
  if (faces)
  {
    if (faces != visibleFaces_)
      visibleSince_ = now;
    absentSince_ = 0;
  }
  else
  {
    if (!absentSince_)
      absentSince_ = now;
    if (now - absentSince_ >= 6000)
      greeted_ = false;
  }
  visibleFaces_ = faces;
}

Prompt ScenePolicy::pending(uint32_t now) const
{
  constexpr uint32_t greetingGapMs = 5000;
  if (candidate_.track && candidate_.faces && samples_ >= StableExpressionSamples && !spokeForEpisode_ &&
      now - candidate_.at <= 1500 && now - lastExpressionAt_ <= ExpressionLifetimeMs &&
      (!lastSpokenAt_ || now - lastSpokenAt_ >= ExpressionCooldownMs) &&
      (!lastGreetingAt_ || now - lastGreetingAt_ >= greetingGapMs))
  {
    switch (episode_)
    {
    case Emotion::Happy: return Prompt::Happy;
    case Emotion::Surprised: return Prompt::Surprised;
    case Emotion::Sad: return Prompt::Sad;
    case Emotion::Angry: return Prompt::Angry;
    case Emotion::Fearful: return Prompt::Fearful;
    default: break;
    }
  }
  if (visibleFaces_ && !greeted_ && now - visibleSince_ >= 1400 &&
      (!lastGreetingAt_ || now - lastGreetingAt_ >= ExpressionCooldownMs) &&
      (!lastSpokenAt_ || now - lastSpokenAt_ >= greetingGapMs))
    return Prompt::Greeting;
  return Prompt::None;
}

void ScenePolicy::spoken(Prompt prompt, uint32_t now)
{
  if (prompt == Prompt::None)
    return;
  greeted_ = true;
  if (prompt == Prompt::Greeting)
    lastGreetingAt_ = now;
  else
  {
    lastSpokenAt_ = now;
    spokeForEpisode_ = true;
  }
}

void ScenePolicy::restartObservation()
{
  samples_ = 0;
  candidate_ = {};
  visibleFaces_ = 0;
  absentSince_ = 0;
}
}
