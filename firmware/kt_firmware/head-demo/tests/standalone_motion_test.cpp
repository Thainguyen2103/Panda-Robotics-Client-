#include "standalone_motion.h"

#include <cassert>

using namespace moonDrive;

int main()
{
  constexpr BodyReading clear{80, false, 1};
  constexpr BodyReading blocked{12, true, 2};
  constexpr BodyReading newlyClear{80, false, 2};
  constexpr BodyReading unknown{-1, false, 3};
  constexpr Wheels stopped{0, 0};
  constexpr Wheels left{-140, 140};
  constexpr Wheels right{140, -140};
  Program motion;

  for (auto command : actions)
    assert(parseAction(command.name) == command.action);
  assert(parseAction("unrecognized") == Action::Invalid);

  assert(motion.start(Action::ArcLeft, clear, 0, false));
  const auto arcLeft = motion.update(0, clear, true);
  assert(arcLeft.forward() && arcLeft.left < arcLeft.right);
  assert(motion.start(Action::ArcRight, clear, 0, false));
  const auto arcRight = motion.update(0, clear, true);
  assert(arcRight.forward() && arcRight.left > arcRight.right);
  assert(motion.start(Action::TurnAround, clear, 0, false));
  assert(motion.update(0, clear, true) == left);
  assert(motion.update(450, clear, true) == stopped);
  assert(motion.update(630, clear, true) == left);
  assert(motion.start(Action::LookAround, clear, 0, false));
  assert(motion.update(0, clear, true) == left);
  assert(motion.update(240, clear, true) == stopped);
  assert(motion.update(460, clear, true) == right);

  assert(!motion.start(Action::ForwardLeft, blocked, 0, false));
  assert(motion.start(Action::ForwardLeft, clear, 0, false));
  assert(motion.update(1, clear, true).forward());
  assert(motion.update(200, blocked, true) == stopped);
  assert(motion.result() == Result::Obstacle);
  assert(motion.update(900, clear, true) == stopped);

  assert(motion.start(Action::ForwardRight, clear, 0, false));
  assert(motion.update(449, clear, true).forward());
  assert(motion.update(450, clear, true) == stopped);
  assert(motion.update(680, clear, true) == right);
  assert(motion.update(1100, clear, true) == stopped);
  assert(motion.result() == Result::Completed);

  assert(motion.start(Action::Explore, clear, 0, false));
  assert(motion.update(280, clear, true) == stopped);
  assert(motion.update(300, clear, true) == stopped);
  assert(motion.update(320, newlyClear, true).forward());
  assert(motion.update(321, unknown, true) == stopped);
  assert(motion.update(601, unknown, true) == stopped);
  assert(motion.update(620, {-1, false, 4}, true) == stopped);
  assert(motion.update(640, {-1, false, 5}, true) == left);
  assert(motion.update(1030, blocked, true) == stopped);
  assert(motion.update(1310, blocked, true) == stopped);
  assert(motion.update(1330, {12, true, 6}, true) == left);
  assert(motion.update(1720, blocked, true) == stopped);
  assert(motion.update(2000, blocked, true) == stopped);
  assert(motion.update(2020, {12, true, 7}, true) == left);
  assert(motion.update(2410, blocked, true) == stopped);
  assert(motion.update(2690, blocked, true) == stopped);
  assert(motion.update(2710, {12, true, 8}, true) == stopped);
  assert(motion.result() == Result::NoClearPath);

  assert(motion.start(Action::Explore, clear, 0, true));
  assert(motion.update(280, clear, true) == stopped);
  assert(motion.update(300, newlyClear, true).forward());
  assert(motion.update(301, {25, false, 3}, true) == stopped);
  assert(motion.update(581, blocked, true) == stopped);
  assert(motion.update(600, {12, true, 4}, true) == right);
  assert(motion.update(601, clear, false) == stopped);
  assert(motion.result() == Result::LinkLost);
  assert(motion.update(602, clear, true) == stopped);

  assert(motion.start(Action::Explore, clear, 0, false));
  motion.stop();
  assert(motion.update(1000, newlyClear, true) == stopped);
  assert(motion.result() == Result::Stopped);

  assert(motion.start(Action::Explore, clear, UINT32_MAX - 100, false));
  assert(motion.update(19898, clear, true) == stopped && motion.active());
  assert(motion.update(19899, clear, true) == stopped && !motion.active());
  assert(motion.start(Action::Roam, clear, 0, false));
  assert(!motion.exploring());
  assert(motion.update(6000, clear, true) == stopped && !motion.active());
}
