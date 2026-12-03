#include "standalone_motion.h"

#include <cstdio>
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

// ---- Tự đi (roam = "đi dạo", explore = "tự khám phá") ----
// Port 1:1 từ tools/auto_drive.py (bản chạy trên laptop, 27/11): chạy thẳng LIÊN TỤC, gặp vật
// thì dừng, quay trái đo, quay phải đo, chọn bên trống hơn; 2 bên đều chặn thì lùi + quay đầu.
constexpr uint32_t roamMs = 30000;              // "đi dạo": 30 giây
constexpr uint32_t exploreMs = 5UL * 60 * 1000; // "tự khám phá": 5 phút (bản laptop là 10)
constexpr int driveSpeed = 160;                 // như AUTO_SPEED cũ: đủ khỏe, vẫn kịp phanh
constexpr int spinSpeed = 140;                  // xoay tại chỗ (TURN_MIN cũ)
// Hai motor TT rẻ tiền không bao giờ quay đều nhau. Moon lệch sang PHẢI nên giảm bánh TRÁI 10%
// (= số 0.1 trong head-demo/body-trim.txt). Xe đi chéo thì đổi số này.
constexpr float trimLeft = 0.10f;
constexpr Wheels driveWheels{static_cast<int>(driveSpeed * (1 - trimLeft)), driveSpeed};
constexpr Wheels reverseWheels{-static_cast<int>(driveSpeed * (1 - trimLeft)), -driveSpeed};
constexpr Wheels spinLeft{-spinSpeed, spinSpeed}, spinRight{spinSpeed, -spinSpeed};
// Bản laptop dùng 30/45cm, chạy thật thấy robot né quá sớm (vật còn xa đã quay) và trong phòng
// nhiều đồ thì 2 bên hiếm khi trống 45cm -> lùi liên tục rồi bỏ cuộc. Hạ xuống 20/30cm.
// Thân vẫn tự chặn cứng ở ~13cm nên 20cm còn dư vài cm để kịp dừng.
constexpr float avoidCm = 20; // vật gần hơn -> bắt đầu tìm đường
constexpr float openCm = 30;  // hướng có khoảng trống xa hơn mức này = đi được
constexpr float farCm = 400;  // HC-SR04 báo -1 = không có vật trong tầm ~4m = rất trống
constexpr uint32_t lookMs = 450;   // xoay bao lâu ~ 60 độ
constexpr uint32_t settleMs = 300; // dừng cho xe hết rung + HC-SR04 bỏ kết quả cũ
constexpr uint32_t sampleMs = 350; // rồi lấy trung vị các lần đo trong khoảng này
constexpr uint32_t measureWaitMs = 2000; // gói tin lạc thì chờ thêm tối đa 2 giây
constexpr uint32_t backMs = 600;
constexpr uint32_t nearConfirmMs = 100; // gần liên tục 0,1 giây mới tính (1 lần đo lỗi thì bỏ qua)
// Sóng WiFi yếu: quá 0,5 giây không có số đo MỚI thì xe đang "mù" -> đứng chờ, không đoán bừa.
// Mù quá 8 giây thì bỏ cuộc hẳn.
constexpr uint32_t staleMs = 500, blindGiveUpMs = 8000;
// Kẹt: robot không có bộ đếm vòng bánh, nên chỉ đoán kẹt qua cảm biến siêu âm. Xe sượt vào
// góc tủ/chân ghế/dây điện mà HC-SR04 không thấy (nó chỉ nhìn 1 hình nón hẹp phía trước) thì
// bánh ghì mà xe đứng yên. 2 cách nhận ra:
//  1. Đang tiến 2 giây mà khoảng cách phía trước GIẢM chưa tới 5cm (so trung vị 3 số đầu với
//     3 số cuối, để 1 lần đo nhiễu không làm sai). Xe chạy thật phải gần lại ~40cm trong 2 giây.
//     Bản trước so "lớn nhất - nhỏ nhất < 3cm" và chỉ khi vật < 2m: số đo nhiễu vài cm hoặc vật
//     ở xa là không bao giờ phát hiện -> robot đứng ghì mãi.
//  2. Chạy 6 giây liền mà không đo được khoảng cách nào (HC-SR04 toàn báo -1): có thể đang chúi
//     vào vật mềm/xiên làm tiếng vang dội đi chỗ khác -> lùi ra thử hướng khác cho chắc.
constexpr uint32_t stuckMs = 2000;
constexpr float stuckCm = 5;
constexpr uint32_t blindDriveMs = 6000;
// Thoát kẹt tăng dần: 2 lần đầu lùi 0,6 giây + quay ~120 độ; từ lần thứ 3 liền (chưa đi thẳng
// được 2 giây nào) lùi 1 giây + quay ~240 độ để ra hẳn chỗ khác. 8 lần liền vẫn kẹt mới dừng hẳn.
constexpr uint32_t bigBackMs = 1000;
constexpr uint8_t bigEscapeFrom = 3;
constexpr uint8_t trappedLimit = 8;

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

float median(float *values, uint8_t count)
{
  for (uint8_t i = 1; i < count; ++i) // sắp xếp chèn: mảng chỉ vài phần tử
    for (uint8_t j = i; j > 0 && values[j - 1] > values[j]; --j)
    {
      const float swap = values[j];
      values[j] = values[j - 1];
      values[j - 1] = swap;
    }
  return values[count / 2];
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
  step_ = 0;
  exploring_ = explore;
  roaming_ = action == Action::Roam;
  turnRight_ = turnRight;
  result_ = Result::Running;
  note_[0] = 0;
  expires_ = now + (roaming_ ? roamMs : exploring_ ? exploreMs : 3800);
  if (exploring_)
  {
    seed_ = now * 2654435761u + (turnRight ? 7 : 3);
    lastRevision_ = body.revision;
    freshAt_ = now; // move() đã kiểm tra số đo của thân còn mới (<0,65 giây)
    trapped_ = 0;
    nextTurn_ = now + 2000 + (seed_ >> 8) % 2000;
    drive(now);
  }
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

const char *Program::takeNote()
{
  if (!note_[0])
    return nullptr;
  static char shown[sizeof(note_)];
  memcpy(shown, note_, sizeof(note_));
  note_[0] = 0;
  return shown;
}

bool Program::coin()
{
  // Số ngẫu nhiên kiểu xorshift: đủ để chọn trái/phải, không cần thư viện của chip.
  seed_ ^= seed_ << 13;
  seed_ ^= seed_ >> 17;
  seed_ ^= seed_ << 5;
  return seed_ & 1;
}

void Program::drive(uint32_t now)
{
  phase_ = Phase::Drive;
  nearing_ = false;
  driveSince_ = now;
  validAt_ = now;
  stuckCount_ = 0;
}

void Program::moves(uint32_t now, const Step *steps, uint8_t count, Then then)
{
  queueCount_ = count < 4 ? count : 4;
  for (uint8_t i = 0; i < queueCount_; ++i)
    queue_[i] = steps[i];
  queueStep_ = 0;
  then_ = then;
  phase_ = Phase::Moves;
  stepEnd_ = now + queue_[0].duration;
}

Wheels Program::finishMoves(uint32_t now)
{
  if (then_ == Then::Drive)
  {
    drive(now);
    return still;
  }
  phase_ = Phase::Measure;
  measureStart_ = now;
  sampleCount_ = 0;
  return still;
}

Wheels Program::escape(uint32_t now, const char *why)
{
  if (++trapped_ >= trappedLimit)
  {
    snprintf(note_, sizeof(note_), "%s, ket %d lan lien -> dung han", why, trapped_);
    stop(Result::NoClearPath);
    return still;
  }
  // Lùi, dừng 1 nhịp, rồi xoay. Kẹt liên tục thì lùi xa hơn và quay nhiều hơn.
  const bool big = trapped_ >= bigEscapeFrom;
  const bool goRight = coin();
  const Wheels spin = goRight ? spinRight : spinLeft;
  const uint16_t backFor = big ? bigBackMs : backMs;
  const Step plan[] = {{reverseWheels, backFor}, {still, 150}, {spin, 2 * lookMs}, {spin, 2 * lookMs}};
  snprintf(note_, sizeof(note_), "%s -> lui%s + quay %s (lan %d)", why, big ? " xa" : "",
           goRight ? "phai" : "trai", trapped_);
  moves(now, plan, big ? 4 : 3, Then::Drive);
  return reverseWheels;
}

Wheels Program::updateDrive(uint32_t now, BodyReading body, bool sample)
{
  if (now - freshAt_ > staleMs)
  {
    // Đang mù (gói tin của thân lạc): đứng chờ, không dùng số đo cũ để quyết định.
    nearing_ = false;
    stuckCount_ = 0;
    return still;
  }
  if (closeAhead(body, avoidCm))
  {
    if (!nearing_)
    {
      nearing_ = true;
      nearSince_ = now;
    }
    if (body.blocked || now - nearSince_ >= nearConfirmMs)
    {
      snprintf(note_, sizeof(note_), "vat can %.0fcm -> nhin trai", body.distance);
      const Step plan[] = {{still, 200}, {spinLeft, lookMs}};
      moves(now, plan, Then::MeasureLeft);
      return still;
    }
  }
  else
  {
    nearing_ = false;
    // "Đi dạo": thỉnh thoảng tự rẽ ngẫu nhiên khi phía trước trống, cho đỡ đi 1 đường thẳng.
    if (roaming_ && reached(now, nextTurn_) && (body.distance < 0 || body.distance >= openCm))
    {
      nextTurn_ = now + 2000 + (seed_ >> 8) % 2000;
      const bool goRight = coin();
      const Step plan[] = {{still, 150}, {goRight ? spinRight : spinLeft, lookMs}};
      moves(now, plan, Then::Drive);
      return still;
    }
  }

  // Phát hiện kẹt: chỉ dùng số đo MỚI, theo từng cửa sổ 2 giây.
  if (sample && body.distance > 0 && body.distance < farCm)
  {
    validAt_ = now;
    if (!stuckCount_)
      stuckStart_ = now;
    if (stuckCount_ < 3)
      firstCm_[stuckCount_] = body.distance;
    lastCm_[stuckCount_ % 3] = body.distance;
    if (stuckCount_ < 255)
      stuckCount_++;
    if (now - stuckStart_ >= stuckMs && stuckCount_ >= 6)
    {
      const float progress = median(firstCm_, 3) - median(lastCm_, 3);
      stuckCount_ = 0;
      if (progress < stuckCm)
      {
        char why[40];
        snprintf(why, sizeof(why), "ket: 2s chi gan them %.0fcm", progress);
        return escape(now, why);
      }
    }
  }
  if (now - validAt_ >= blindDriveMs)
    return escape(now, "chay 6s khong do duoc khoang cach");
  if (now - driveSince_ > 2000)
    trapped_ = 0; // đi thẳng được 2 giây = đã thoát khỏi chỗ kẹt
  return driveWheels;
}

Wheels Program::updateMeasure(uint32_t now, BodyReading body, bool sample)
{
  const uint32_t waited = now - measureStart_;
  if (waited < settleMs)
    return still;
  if (sample && sampleCount_ < 8)
    samples_[sampleCount_++] = body.distance < 0 ? farCm : body.distance;
  const uint32_t sampling = waited - settleMs;
  if (!((sampling >= sampleMs && sampleCount_ >= 2) || sampling >= measureWaitMs))
    return still;
  if (!sampleCount_)
  {
    // Đang nhìn trái/phải thì mất sóng: không đoán bừa, quay về Drive (Drive đứng chờ sóng).
    snprintf(note_, sizeof(note_), "mat tin hieu than luc do -> dung cho");
    drive(now);
    return still;
  }
  const float cm = median(samples_, sampleCount_);
  if (then_ == Then::MeasureLeft)
  {
    leftCm_ = cm;
    const Step plan[] = {{spinRight, 2 * lookMs}};
    moves(now, plan, Then::MeasureRight);
    return spinRight;
  }
  const float rightCm = cm;
  if (rightCm >= openCm && rightCm >= leftCm_)
  {
    snprintf(note_, sizeof(note_), "trai %.0fcm, phai %.0fcm -> di ben PHAI", leftCm_, rightCm);
    trapped_ = 0;
    drive(now); // đang hướng về bên phải rồi, đi tiếp
    return still;
  }
  if (leftCm_ >= openCm)
  {
    snprintf(note_, sizeof(note_), "trai %.0fcm, phai %.0fcm -> quay lai ben TRAI", leftCm_, rightCm);
    trapped_ = 0;
    const Step plan[] = {{spinLeft, 2 * lookMs}};
    moves(now, plan, Then::Drive);
    return spinLeft;
  }
  char why[40];
  snprintf(why, sizeof(why), "2 ben bi chan (%.0f/%.0fcm)", leftCm_, rightCm);
  return escape(now, why);
}

Wheels Program::updateExploration(uint32_t now, BodyReading body)
{
  // Mỗi gói trạng thái mới của thân (~10 gói/giây) làm revision tăng 1.
  const bool sample = body.revision != lastRevision_;
  if (sample)
  {
    lastRevision_ = body.revision;
    freshAt_ = now;
  }
  if (now - freshAt_ > blindGiveUpMs)
  {
    stop(Result::LinkLost);
    return still;
  }
  switch (phase_)
  {
  case Phase::Moves:
    if (!reached(now, stepEnd_))
      return queue_[queueStep_].wheels;
    if (++queueStep_ < queueCount_)
    {
      stepEnd_ = now + queue_[queueStep_].duration;
      return queue_[queueStep_].wheels;
    }
    return finishMoves(now);
  case Phase::Measure:
    return updateMeasure(now, body, sample);
  default:
    return updateDrive(now, body, sample);
  }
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
