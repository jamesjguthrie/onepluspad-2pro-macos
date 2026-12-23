// SPDX-License-Identifier: BSD-2-Clause-Patent
// The MT6366's real-time clock. Registers as in the tablet's own modules: the block is at 0x588 of the power chip
// (mt6397.ko, mt6358_rtc_resources), the time from +0x0a, one 16-bit register each: second, minute, hour, day, weekday, month, year
// (rtc-mt6397.ko, mtk_rtc_read_time: months from 1, years from 1968, read again when the second went back meanwhile). Android keeps UTC in it.
// Setting it (mtk_rtc_set_time, mtk_rtc_write_trigger): the same seven registers, weekday 0, then 1 to +0x3a (mt6358_rtc_data), which makes the
// chip take them over; bit 6 of +0 is set while it does. After it has lost all power the chip starts at 2010-01-01 (seen on the tablet).
#ifndef T30_RTC_H
#define T30_RTC_H
#include <stdint.h>

struct T30RtcTime { uint32_t year, month, day, hour, minute, second; int64_t unixSeconds; uint16_t raw[7]; };
constexpr uint16_t kT30RtcSecond = 0x588 + 0x0a;

// days since 1970-01-01 of a date in the Gregorian calendar
inline int64_t t30Days(uint32_t y, uint32_t m, uint32_t d)
{
  static constexpr uint16_t before[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
  const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
  const uint32_t p = y - 1;
  return int64_t(p) * 365 + p / 4 - p / 100 + p / 400 - 719162 + before[m - 1] + (leap && m > 2) + d - 1;
}

// 0 good, 1 a register could not be read, 2 the values are no date. `read` gives a power chip register or a negative number.
template <class Read> int t30RtcRead(Read read, T30RtcTime &t)
{
  for (int turn = 0; turn < 4; turn++) {
    for (uint16_t i = 0; i < 7; i++) {
      const int32_t v = read(uint16_t(kT30RtcSecond + 2 * i));
      if (v < 0) return 1;
      t.raw[i] = uint16_t(v);
    }
    const int32_t again = read(kT30RtcSecond);
    if (again < 0) return 1;
    if ((again & 0x3f) >= (t.raw[0] & 0x3f)) break;      // else a minute ended in between
  }
  t.second = t.raw[0] & 0x3f; t.minute = t.raw[1] & 0x3f; t.hour = t.raw[2] & 0x1f; t.day = t.raw[3] & 0x1f;
  t.month = t.raw[5] & 0xf; t.year = (t.raw[6] & 0x7f) + 1968;
  if (t.second > 59 || t.minute > 59 || t.hour > 23 || !t.day || !t.month || t.month > 12) return 2;
  t.unixSeconds = t30Days(t.year, t.month, t.day) * 86400 + t.hour * 3600 + t.minute * 60 + t.second;
  return 0;
}

constexpr uint16_t kT30RtcControl = 0x588, kT30RtcTake = 0x588 + 0x3a;
constexpr int64_t kT30RtcFrom = 1767225600, kT30RtcTo = 3976214400;      // 2026-01-01 to 2095-12-31 (7 bits of year): anything else is a clock that was never set

inline void t30RtcSplit(int64_t seconds, T30RtcTime &t)
{
  int64_t days = seconds / 86400, rest = seconds % 86400;
  t.unixSeconds = seconds; t.hour = uint32_t(rest / 3600); t.minute = uint32_t(rest / 60 % 60); t.second = uint32_t(rest % 60);
  t.year = 1970; while (t30Days(t.year + 1, 1, 1) <= days) t.year++;
  t.month = 12; while (t30Days(t.year, t.month, 1) > days) t.month--;
  t.day = uint32_t(days - t30Days(t.year, t.month, 1)) + 1;
}

// 0 good (read back within 2 s of what was written), 1 the wrapper failed, 2 not a time from 2026 on, 3 the chip stayed busy, 4 it kept another time
template <class Read, class Write, class Wait> int t30RtcSet(Read read, Write write, Wait wait, int64_t seconds, T30RtcTime &t)
{
  if (seconds < kT30RtcFrom || seconds >= kT30RtcTo) return 2;
  T30RtcTime w = {}; t30RtcSplit(seconds, w);
  const uint16_t v[7] = { uint16_t(w.second), uint16_t(w.minute), uint16_t(w.hour), uint16_t(w.day), 0, uint16_t(w.month), uint16_t(w.year - 1968) };
  for (uint16_t i = 0; i < 7; i++) if (!write(uint16_t(kT30RtcSecond + 2 * i), v[i])) return 1;
  if (!write(kT30RtcTake, 1)) return 1;
  for (int turn = 0;; turn++) {
    const int32_t c = read(kT30RtcControl);
    if (c < 0) return 1;
    if (!(c & 0x40)) break;
    if (turn > 200) return 3;
    wait(5000);
  }
  const int rc = t30RtcRead(read, t);
  if (rc) return rc == 1 ? 1 : 4;
  return t.unixSeconds >= seconds && t.unixSeconds <= seconds + 2 ? 0 : 4;
}
#endif
