#pragma once

#include <stdint.h>

namespace moonDrive
{
enum class Action : uint8_t
{
  Run, Back, Left, Right, ArcLeft, ArcRight, TurnAround,
  ForwardLeft, ForwardRight, LookAround, Roam, Explore, Stop, Invalid
};

struct NamedAction
{
  const char *name;
  Action action;
};

constexpr NamedAction actions[] = {
    {"run", Action::Run}, {"back", Action::Back}, {"left", Action::Left}, {"right", Action::Right},
    {"arc_left", Action::ArcLeft}, {"arc_right", Action::ArcRight}, {"turn_around", Action::TurnAround},
    {"forward_left", Action::ForwardLeft}, {"forward_right", Action::ForwardRight},
    {"look_around", Action::LookAround}, {"roam", Action::Roam}, {"explore", Action::Explore},
    {"stop", Action::Stop}};

struct Wheels
{
  int left, right;
  bool moving() const { return left || right; }
  bool forward() const { return left > 0 && right > 0; }
  bool operator==(Wheels other) const { return left == other.left && right == other.right; }
};

struct BodyReading
{
  float distance;
  bool blocked;
  uint32_t revision;
};

struct Step
{
  Wheels wheels;
  uint16_t duration;
};

enum class Result : uint8_t { Idle, Running, Completed, Stopped, Obstacle, NoClearPath, LinkLost };

Action parseAction(const char *name);
const char *resultName(Result result);

class Program
{
public:
  bool start(Action action, BodyReading body, uint32_t now, bool turnRight);
  Wheels update(uint32_t now, BodyReading body, bool linkReady);
  void stop(Result reason = Result::Stopped);
  bool active() const { return result_ == Result::Running; }
  bool exploring() const { return active() && exploring_ && !roaming_; }
  Result result() const { return result_; }

private:
  enum class Phase : uint8_t { Script, Probe, Forward, Turn };
  void settle(uint32_t now);
  void turn(uint32_t now);
  Wheels updateExploration(uint32_t now, BodyReading body);

  const Step *steps_ = nullptr;
  uint8_t stepCount_ = 0, step_ = 0;
  uint8_t failedProbes_ = 0, unknownSamples_ = 0, forwardSteps_ = 0;
  uint32_t expires_ = 0, stepEnd_ = 0, lastSample_ = 0;
  bool exploring_ = false, roaming_ = false, turnRight_ = false, sampling_ = false;
  Phase phase_ = Phase::Script;
  Result result_ = Result::Idle;
};
}
