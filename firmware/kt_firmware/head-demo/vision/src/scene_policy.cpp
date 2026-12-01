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

Prompt ScenePolicy::pending(uint32_t now) const
{
  if (!candidate_.track || !candidate_.faces || samples_ < StableExpressionSamples || spokeForEpisode_ ||
      now - candidate_.at > 1500 || now - lastExpressionAt_ > ExpressionLifetimeMs ||
      (lastSpokenAt_ && now - lastSpokenAt_ < ExpressionCooldownMs))
    return Prompt::None;
  switch (episode_)
  {
  case Emotion::Happy: return Prompt::Happy;
  case Emotion::Surprised: return Prompt::Surprised;
  case Emotion::Sad: return Prompt::Sad;
  case Emotion::Angry: return Prompt::Angry;
  case Emotion::Fearful: return Prompt::Fearful;
  default: return Prompt::None;
  }
}

void ScenePolicy::spoken(Prompt prompt, uint32_t now)
{
  if (prompt != Prompt::None)
  {
    lastSpokenAt_ = now;
    spokeForEpisode_ = true;
  }
}

void ScenePolicy::restartObservation()
{
  samples_ = 0;
  candidate_ = {};
}
}
