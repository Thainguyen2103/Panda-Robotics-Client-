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

  // ---- Tự đi: port của tools/auto_drive.py ----
  constexpr Wheels spinL{-140, 140}, spinR{140, -140};
  // Chạy thẳng liên tục, bánh trái giảm 10% (trim)
  assert(motion.start(Action::Explore, clear, 0, false));
  assert(motion.exploring() && motion.autonomous());
  const auto cruise = motion.update(10, {80, false, 2}, true);
  assert(cruise.forward() && cruise.left == 144 && cruise.right == 160);
  // Vật 15cm (né từ 20cm): 1 lần đo chưa tính, gần liên tục 0,1 giây mới bắt đầu tìm đường
  assert(motion.update(100, {15, false, 3}, true).forward());
  assert(motion.update(200, {15, false, 4}, true) == stopped);
  assert(motion.takeNote() != nullptr && motion.takeNote() == nullptr);
  assert(motion.update(399, {15, false, 4}, true) == stopped);
  assert(motion.update(400, {15, false, 4}, true) == spinL); // nhìn trái ~60 độ
  assert(motion.update(849, {15, false, 4}, true) == spinL);
  assert(motion.update(850, {15, false, 4}, true) == stopped); // đứng đo
  assert(motion.update(1149, {90, false, 5}, true) == stopped); // còn rung: bỏ số đo này
  assert(motion.update(1150, {70, false, 6}, true) == stopped);
  assert(motion.update(1300, {70, false, 7}, true) == stopped);
  assert(motion.update(1500, {70, false, 7}, true) == spinR); // trái 70cm, giờ nhìn phải
  assert(motion.update(2399, {70, false, 7}, true) == spinR);
  assert(motion.update(2400, {20, false, 8}, true) == stopped);
  assert(motion.update(2700, {20, false, 9}, true) == stopped);
  assert(motion.update(2800, {20, false, 10}, true) == stopped);
  assert(motion.update(3050, {20, false, 10}, true) == spinL); // phải 20cm (<30) -> quay lại bên trái
  assert(motion.update(3950, {80, false, 11}, true) == stopped);
  assert(motion.update(3960, {80, false, 12}, true).forward());

  // Sóng yếu: quá 0,5 giây không có số đo mới -> đứng chờ; có số đo mới -> chạy tiếp
  assert(motion.update(4500, {80, false, 12}, true) == stopped);
  assert(motion.update(4600, {80, false, 13}, true).forward());
  // Mù quá 8 giây -> bỏ cuộc
  assert(motion.update(12601, {80, false, 13}, true) == stopped);
  assert(motion.result() == Result::LinkLost);

  // Hai bên đều chặn -> lùi; 8 lần liền -> dừng hẳn. Chạy như loop() thật: 10ms/lần, số đo luôn mới.
  assert(motion.start(Action::Explore, clear, 0, true));
  uint32_t t = 0, rev = 1;
  // Đếm số lần bắt đầu lùi cho tới khi chương trình tự dừng
  int backs = 0;
  bool backing = false;
  while (motion.active() && t < 120000)
  {
    t += 10;
    const auto w = motion.update(t, {12, true, ++rev}, true);
    const bool nowBack = w.left < 0 && w.right < 0;
    backs += nowBack && !backing;
    backing = nowBack;
  }
  assert(backs == 7 && motion.result() == Result::NoClearPath);

  // Kẹt: đang tiến mà khoảng cách đứng yên 2 giây -> lùi
  assert(motion.start(Action::Explore, clear, 0, false));
  for (t = 100, rev = 2; t < 2000; t += 100)
    assert(motion.update(t, {60, false, rev++}, true).forward());
  const auto unstick = motion.update(2100, {61, false, rev++}, true);
  assert(unstick.left < 0 && unstick.right < 0);

  // Kẹt mà số đo nhiễu vài cm (bản cũ không bắt được) -> vẫn lùi
  assert(motion.start(Action::Explore, clear, 0, false));
  for (t = 100, rev = 2; t < 2000; t += 100)
    assert(motion.update(t, {static_cast<float>(250 + (rev % 3) * 4), false, rev++}, true).forward());
  const auto noisy = motion.update(2100, {254, false, rev++}, true);
  assert(noisy.left < 0 && noisy.right < 0);
  // Lùi xong lại kẹt ngay (chưa đi thẳng được 2 giây) 2 lần nữa -> lần 3 lùi XA 1 giây
  for (int again = 0; again < 2; ++again)
  {
    Wheels w{-1, -1};
    while (!(w.left > 0 && w.right > 0)) // chờ xong lùi + quay, quay lại chạy thẳng
      w = motion.update(t += 10, {254, false, rev++}, true);
    const uint32_t from = t;
    while (!(w.left < 0 && w.right < 0) && t - from < 3000)
      w = motion.update(t += 10, {254, false, rev++}, true);
    assert(w.left < 0 && w.right < 0);
  }
  const uint32_t bigBackStart = t;
  assert(motion.update(t = bigBackStart + 900, {254, false, rev++}, true).left < 0); // vẫn đang lùi ở 0,9s

  // Chạy 6 giây không đo được khoảng cách nào (toàn -1) -> lùi ra thử hướng khác
  assert(motion.start(Action::Explore, clear, 0, false));
  for (t = 100, rev = 2; t < 6000; t += 100)
    assert(motion.update(t, {-1, false, rev++}, true).forward());
  const auto blindBack = motion.update(6000, {-1, false, rev++}, true);
  assert(blindBack.left < 0 && blindBack.right < 0);

  // Đang chạy thật (khoảng cách giảm đều) -> không bị coi là kẹt
  assert(motion.start(Action::Explore, clear, 0, false));
  for (t = 100, rev = 2; t < 5000; t += 100)
    assert(motion.update(t, {300.0f - t * 0.04f, false, rev++}, true).forward());

  // Mất khóa/mất Gemini -> dừng hẳn
  assert(motion.start(Action::Explore, clear, 0, false));
  assert(motion.update(10, clear, false) == stopped && motion.result() == Result::LinkLost);
  assert(motion.start(Action::Explore, clear, 0, false));
  motion.stop();
  assert(motion.update(1000, newlyClear, true) == stopped);
  assert(motion.result() == Result::Stopped);

  // "Đi dạo": tự rẽ ngẫu nhiên sau 2-4 giây, hết 30 giây thì dừng (kể cả lúc millis() tràn số)
  assert(motion.start(Action::Roam, clear, UINT32_MAX - 100, false));
  assert(!motion.exploring() && motion.autonomous());
  bool turned = false;
  for (t = UINT32_MAX - 50, rev = 2; t != UINT32_MAX - 100 + 29950; t += 50)
  {
    const auto w = motion.update(t, {200, false, rev++}, true);
    turned = turned || w == spinL || w == spinR;
    assert(motion.active());
  }
  assert(turned);
  assert(motion.update(UINT32_MAX - 100 + 30000, {200, false, rev++}, true) == stopped && !motion.active());
  assert(motion.result() == Result::Completed);
  (void)unknown;
  (void)blocked;
}
