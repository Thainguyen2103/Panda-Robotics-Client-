#include "standalone_motion.h"

#include <cstring>

namespace moonDrive
{
namespace
{
constexpr Wheels forward{125, 125}, turnLeft{-140, 140}, turnRight{140, -140};
constexpr Wheels still{0, 0};
constexpr Step run[] = {{forward, 520}};
constexpr Step back[] = {{{-120, -120}, 360}};
constexpr Step left[] = {{turnLeft, 420}};
constexpr Step right[] = {{turnRight, 420}};
constexpr Step arcLeft[] = {{{100, 140}, 650}};
constexpr Step arcRight[] = {{{140, 100}, 650}};
constexpr Step around[] = {{turnLeft, 450}, {still, 180}, {turnLeft, 450}, {still, 180}, {turnLeft, 450}};
constexpr Step forwardLeft[] = {{forward, 450}, {still, 230}, {turnLeft, 420}};
constexpr Step forwardRight[] = {{forward, 450}, {still, 230}, {turnRight, 420}};
constexpr Step lookAround[] = {{turnLeft, 240}, {still, 220}, {turnRight, 460}};
constexpr uint32_t settleMs = 280;
constexpr float exploreClearCm = 35.0f;

struct Pattern
{
  const Step *steps;
  uint8_t count;
};

template <size_t N> constexpr Pattern pattern(const Step (&steps)[N])
{
  return {steps, N};
}

Pattern patternFor(Action action)
{
  switch (action)
  {
  case Action::Run: return pattern(run);
  case Action::Back: return pattern(back);
  case Action::Left: return pattern(left);
  case Action::Right: return pattern(right);
  case Action::ArcLeft: return pattern(arcLeft);
  case Action::ArcRight: return pattern(arcRight);
  case Action::TurnAround: return pattern(around);
  case Action::ForwardLeft: return pattern(forwardLeft);
  case Action::ForwardRight: return pattern(forwardRight);
  case Action::LookAround: return pattern(lookAround);
  default: return {nullptr, 0};
  }
}

bool reached(uint32_t now, uint32_t deadline)
{
  return static_cast<int32_t>(now - deadline) >= 0;
}

bool closeAhead(BodyReading body, float threshold)
{
  return body.blocked || (body.distance > 0 && body.distance < threshold);
}

bool hasRange(BodyReading body)
{
  return body.distance >= 2.0f && body.distance <= 430.0f;
}
}

Action parseAction(const char *name)
{
  for (auto entry : actions)
    if (!strcmp(name, entry.name))
      return entry.action;
  return Action::Invalid;
}

const char *resultName(Result result)
{
  switch (result)
  {
  case Result::Completed: return "completed";
  case Result::Stopped: return "stopped";
  case Result::Obstacle: return "obstacle";
  case Result::NoClearPath: return "no_clear_path";
  case Result::LinkLost: return "link_lost";
  case Result::Running: return "running";
  default: return "idle";
  }
}

bool Program::start(Action action, BodyReading body, uint32_t now, bool turnRight)
{
  const auto selected = patternFor(action);
  const bool explore = action == Action::Explore || action == Action::Roam;
  if (!explore && (!selected.count ||
                   (selected.steps[0].wheels.forward() && closeAhead(body, 18))))
    return false;

  steps_ = selected.steps;
  stepCount_ = selected.count;
  step_ = failedProbes_ = unknownSamples_ = forwardSteps_ = 0;
  exploring_ = explore;
  roaming_ = action == Action::Roam;
  turnRight_ = turnRight;
  result_ = Result::Running;
  expires_ = now + (roaming_ ? 6000 : exploring_ ? 20000 : 3800);
  if (exploring_)
    settle(now);
  else
  {
    phase_ = Phase::Script;
    stepEnd_ = now + steps_[0].duration;
  }
  return true;
}

void Program::stop(Result reason)
{
  result_ = reason;
}

void Program::settle(uint32_t now)
{
  phase_ = Phase::Probe;
  stepEnd_ = now + settleMs;
  unknownSamples_ = 0;
  sampling_ = false;
}

void Program::turn(uint32_t now)
{
  phase_ = Phase::Turn;
  stepEnd_ = now + 390;
}

Wheels Program::updateExploration(uint32_t now, BodyReading body)
{
  if (phase_ == Phase::Forward || phase_ == Phase::Turn)
  {
    const bool blocked = phase_ == Phase::Forward && (closeAhead(body, 26) || (!roaming_ && !hasRange(body)));
    if (reached(now, stepEnd_) || blocked)
    {
      settle(now);
      return still;
    }
    return phase_ == Phase::Forward ? Wheels{120, 120} : turnRight_ ? turnRight : turnLeft;
  }
  if (!reached(now, stepEnd_))
    return still;
  if (!sampling_)
  {
    // Ignore the latest packet until a new status arrives after settling.
    lastSample_ = body.revision;
    sampling_ = true;
    return still;
  }
  if (lastSample_ == body.revision)
    return still;
  lastSample_ = body.revision;
  const bool measured = hasRange(body);
  if (!body.blocked && measured && body.distance >= exploreClearCm)
  {
    failedProbes_ = 0;
    if (++forwardSteps_ > 3)
    {
      forwardSteps_ = 0;
      turnRight_ = !turnRight_;
      turn(now);
      return turnRight_ ? turnRight : turnLeft;
    }
    phase_ = Phase::Forward;
    stepEnd_ = now + 450;
    return {120, 120};
  }
  // The legacy short roam tolerates a no-echo report, as it did before.
  if (roaming_ && !body.blocked && body.distance == -1.0f && ++forwardSteps_ <= 2)
  {
    phase_ = Phase::Forward;
    stepEnd_ = now + 400;
    return {120, 120};
  }
  if (!body.blocked && !measured && ++unknownSamples_ < 2)
    return still;
  forwardSteps_ = 0;
  if (++failedProbes_ > 3)
  {
    stop(Result::NoClearPath);
    return still;
  }
  turn(now);
  return turnRight_ ? turnRight : turnLeft;
}

Wheels Program::update(uint32_t now, BodyReading body, bool linkReady)
{
  if (!active())
    return still;
  if (!linkReady)
  {
    stop(Result::LinkLost);
    return still;
  }
  if (reached(now, expires_))
  {
    stop(Result::Completed);
    return still;
  }
  if (exploring_)
    return updateExploration(now, body);
  if (reached(now, stepEnd_))
  {
    if (++step_ == stepCount_)
    {
      stop(Result::Completed);
      return still;
    }
    stepEnd_ = now + steps_[step_].duration;
  }
  const auto wheels = steps_[step_].wheels;
  if (wheels.forward() && closeAhead(body, 18))
  {
    stop(Result::Obstacle);
    return still;
  }
  return wheels;
}
}
