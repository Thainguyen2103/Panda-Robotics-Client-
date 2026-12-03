#pragma once
#include <Arduino.h>

// Cảm biến ánh sáng (module quang trở 4 chân, AO -> GPIO 3) + đèn nền màn TFT (LED -> GPIO 20).
// Sơ đồ nối dây: MOON/bao-cao/moon-lap-rap.html mục 02e.
//
// Đèn nền đổi liên tục theo ánh sáng (như điện thoại): phòng sáng 100%, càng tối càng dịu,
// tối hẳn (tắt đèn đi ngủ, hoặc che tay lên cảm biến) còn ~12% để màn thành đèn ngủ nhẹ.
// Đổi từ từ (~0,4 giây), không giật cục. Tối quá 1 giây thì lightIsDark() = true (mắt lim dim).

void lightBegin();  // gọi ĐẦU TIÊN trong setup(): bật đèn nền ngay, không thì màn tối đen
bool lightTick();   // gọi mỗi vòng loop(); trả về true đúng lúc phòng vừa đổi sáng <-> tối
bool lightIsDark(); // true = phòng đang tối
int lightLevel();   // độ sáng phòng đã lọc nhiễu, 0 (tối hẳn) .. 4095 (rất sáng)
int lightRaw();     // số đọc thô từ chân AO, để dò ngưỡng lúc lắp lần đầu
