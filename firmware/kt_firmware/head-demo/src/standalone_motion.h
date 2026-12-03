#pragma once

#include <stddef.h>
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
  // roam/explore tự xử lý lúc mất tin hiệu thân (đứng chờ), không cần bị dừng hẳn ngay.
  bool autonomous() const { return active() && exploring_; }
  Result result() const { return result_; }
  // Câu mô tả quyết định mới nhất của chế độ tự đi (để in log), trả về nullptr nếu không có gì mới.
  const char *takeNote();

private:
  // Drive = chạy thẳng, Moves = chạy 1 chuỗi động tác ngắn (xoay/lùi/đứng), Measure = đứng đo.
  enum class Phase : uint8_t { Script, Drive, Moves, Measure };
  enum class Then : uint8_t { Drive, MeasureLeft, MeasureRight };
  void drive(uint32_t now);
  void moves(uint32_t now, const Step *steps, uint8_t count, Then then);
  template <size_t N> void moves(uint32_t now, const Step (&steps)[N], Then then) { moves(now, steps, N, then); }
  Wheels finishMoves(uint32_t now);
  Wheels updateExploration(uint32_t now, BodyReading body);
  Wheels updateDrive(uint32_t now, BodyReading body, bool sample);
  Wheels updateMeasure(uint32_t now, BodyReading body, bool sample);
  Wheels escape(uint32_t now, const char *why);
  bool coin();

  const Step *steps_ = nullptr;
  uint8_t stepCount_ = 0, step_ = 0;
  Step queue_[4]{};
  uint8_t queueCount_ = 0, queueStep_ = 0, sampleCount_ = 0, stuckCount_ = 0, trapped_ = 0;
  Then then_ = Then::Drive;
  uint32_t expires_ = 0, stepEnd_ = 0, lastRevision_ = 0, freshAt_ = 0, nearSince_ = 0, driveSince_ = 0;
  uint32_t nextTurn_ = 0, measureStart_ = 0, stuckStart_ = 0, validAt_ = 0, seed_ = 1;
  float samples_[8]{}, firstCm_[3]{}, lastCm_[3]{}, leftCm_ = 0;
  bool exploring_ = false, roaming_ = false, turnRight_ = false, nearing_ = false;
  char note_[64]{};
  Phase phase_ = Phase::Script;
  Result result_ = Result::Idle;
};
}
