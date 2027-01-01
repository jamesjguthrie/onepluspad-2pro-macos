// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sound output without any hardware in it: where playback is, what macOS is told about the time, the way of the samples from ring 1 to ring 2, and every limit on
// their level. Integer arithmetic only, no IOKit: drivers/T30Audio.cpp runs it in the kernel, drivers/tests/t30audio-host.cpp on a computer.
//
//   coreaudiod --writes--> ring 1 (kInFrames, shared memory) --Engine::tick(), every 5 ms--> gain, high-pass, low shelf, limiter, fade, clamp --> ring 2 (kOutFrames, read by the DMA)
//
// Three counts of frames, all 64 bits wide:
//   P   what the DMA has read, counted from the changes of its position register (Position), never from timer ticks: a late or lost tick loses no frame of the count
//   T   macOS's time line, the sample time it reads from the time page. T = P + shift with the hardware, T = the host clock without it. The shift is chosen so that T goes on
//       without a jump when the hardware comes or goes; so a missing or broken amplifier never stops the time (a missing output made every video fail)
//   F   a frame of ring 1. It is taken when T has reached it and played kLead frames later: its place in ring 2 is F - shift + kLead
// Ring 2 is 1.02 s long but holds sound only for the next 20 ms; all the rest is zero. If the kernel dies, the DMA repeats 20 ms once a second and does not buzz.
#ifndef T30_AUDIO_MODEL_H
#define T30_AUDIO_MODEL_H
#include <stdint.h>

namespace t30audio {
constexpr uint32_t kRate = 48000;
constexpr uint32_t kInFrames = 7680;             // ring 1, 160 ms: macOS writes modulo this and gets one time stamp for each turn
constexpr uint32_t kOutFrames = 0x30000 / 4;     // ring 2, 49,152 frames = 1.02 s, the vendor's own maximum
constexpr uint32_t kPeriod = 240;                // 5 ms between two ticks
constexpr uint32_t kLead = 960;                  // 20 ms: how far ahead of the DMA the sound is put. Also the most that is ever in ring 2 (STUDY.md section 8, limit 6)
constexpr uint32_t kGuard = 96;                  // 2 ms: nothing is written closer than this in front of the DMA, which reads ahead (how far is measured in stage 3)
constexpr uint32_t kSafety = 480;                // 10 ms: macOS has written all frames up to T + this
constexpr uint32_t kAhead = kSafety + 4096;      // the farthest macOS may have written beyond T (its largest buffer)
constexpr uint32_t kFadeFrames = 2400;           // 50 ms, at the first sound of a start
constexpr uint32_t kShortFade = 240;             // 5 ms, after a hole
constexpr uint32_t kStallMs = 60;                // the position has not moved for so long: the hardware has stopped
constexpr uint32_t kDeadMs = 100;                // no tick for so long: the watchdog cuts the sound. More than a late tick (up to 50 ms) may take
static_assert(kGuard < kLead && kLead <= kRate / 50 && kAhead + kRate / 20 < kInFrames, "20 ms in ring 2 at most; a tick that is 50 ms late still finds all frames");

// ---- levels. Absolute values of a 16-bit sample. No sysctl reaches them: who wants another one builds another image.
constexpr int32_t kPeakPlay = 1036;              // -30 dBFS, stage 7 of STUDY.md
constexpr int32_t kPeakMost = 26031;             // -2 dBFS: the clamp's own limit, whatever was asked for. High-pass, LowShelf and limiter are in the chain (level.txt 6)
constexpr int32_t kLevels[] = { kPeakPlay, 3276, 10362, kPeakMost };      // commands 7, 71, 72, 73: -30, -20, -10, -2 dBFS. Each only after the one before has sounded clean
constexpr int kLevelCount = int(sizeof(kLevels) / sizeof(*kLevels));
// WHOEVER RAISES IT: above about -10 dBFS we are louder than Android in the deep tones, up to 7 dB at 100 Hz, unless LowShelf below (or the compressor) is in the chain
// (work/audio/socket/level.txt 6a). With it in: never above -2 dBFS, 26031 (level.txt 6a and 6b), and STUDY.md section 8 has to be changed first.
static_assert(kPeakPlay <= kPeakMost && kPeakMost <= 26031, "louder than STUDY.md section 8 allows");

// Android's curve for media on the speaker: 1 % -58 dB, 20 % -40, 60 % -17, 100 % 0, straight in dB between them; 0 is silence. As a factor, 1 << 30 = 1.
constexpr int32_t kOne = 1 << 30;
constexpr int32_t kVolume[101] = {
    0, 1351761, 1507538, 1681267, 1875017, 2091094, 2332072, 2600821, 2900540, 3234799,
    3607577, 4023315, 4486963, 5004042, 5580709, 6223831, 6941066, 7740956, 8633026, 9627897,
    10737418, 11472283, 12257443, 13096338, 13992647, 14950299, 15973492, 17066712, 18234752, 19482733,
    20816124, 22240773, 23762924, 25389250, 27126881, 28983436, 30967052, 33086427, 35350851, 37770251,
    40355234, 43117132, 46068054, 49220936, 52589600, 56188815, 60034358, 64143089, 68533020, 73223396,
    78234781, 83589142, 89309955, 95422298, 101952967, 108930594, 116385766, 124351168, 132861720, 141954731,
    151670064, 159275827, 167262995, 175650694, 184459009, 193709032, 203422913, 213623915, 224336464, 235586212,
    247400099, 259806415, 272834867, 286516653, 300884538, 315972925, 331817945, 348457543, 365931562, 384281847,
    403552340, 423789185, 445040843, 467358203, 490794706, 515406475, 541252443, 568394504, 596897651, 626830139,
    658263644, 691273439, 725938567, 762342040, 800571029, 840717079, 882876323, 927149717, 973643278, 1022468342,
    1073741824 };

// ---- time. The host clock (mach_absolute_time) in ticks; frames and ticks are turned into each other in two parts, so nothing overflows however long it plays.
struct Clock {
  uint64_t perSecond = 1;
  uint64_t ticks(uint64_t frames) const { return frames / kRate * perSecond + frames % kRate * perSecond / kRate; }
  uint64_t frames(uint64_t ticks) const { return ticks / perSecond * kRate + ticks % perSecond * kRate / perSecond; }
  uint64_t ms(uint32_t n) const { return n * perSecond / 1000; }
};

// What macOS maps as "type 0". Only the kernel's half is ever written here, and nothing in it is read back: the page is writable for the other side.
struct alignas(16) TimePage { uint64_t sample, host, seed, reserved, writeEnd; };
static_assert(sizeof(TimePage) >= 0x28 && __builtin_offsetof(TimePage, seed) == 0x10 && __builtin_offsetof(TimePage, writeEnd) == 0x20, "as macOS reads it");
// The pair (sample, host) in ONE store. The reader takes both twice until they are equal; with two stores a kernel thread that is interrupted between them would show a
// new host time with the old sample time for as long as it sleeps, 160 ms wrong.
static inline void stampPage(TimePage *page, uint64_t sample, uint64_t host)
{
  typedef unsigned __int128 Pair __attribute__((may_alias));
  __atomic_store_n(reinterpret_cast<Pair *>(page), Pair(host) << 64 | sample, __ATOMIC_RELEASE);
}
static inline void seedPage(TimePage *page, uint64_t seed) { __atomic_store_n(&page->seed, seed, __ATOMIC_RELEASE); }

// The DMA's position register, as bytes from the beginning of ring 2, turned into a count that never wraps.
struct Position {
  uint64_t total = 0, readAt = 0, movedAt = 0;
  uint32_t wrong = 0;                            // readings that can not be
  static bool frameOf(uint32_t bytes, uint32_t &frame) { frame = bytes / 4 & ~3u; return bytes < kOutFrames * 4; }      // the low 4 bits of the register say nothing
  // The count begins with the register's own value, so total % kOutFrames is always the place in ring 2.
  bool begin(uint32_t bytes, uint64_t now) { uint32_t f; if (!frameOf(bytes, f)) return false; total = f; readAt = movedAt = now; return true; }
  // now: taken right after the reading. false: this reading counts for nothing.
  bool update(uint32_t bytes, uint64_t now, const Clock &clock)
  {
    uint32_t f;
    if (!frameOf(bytes, f) || now < readAt) { wrong++; return false; }
    const uint32_t delta = (f + kOutFrames - uint32_t(total % kOutFrames)) % kOutFrames;
    const uint64_t passed = clock.frames(now - readAt);
    // Farther than the time allows (with 10 ms for the bursts in which the DMA reads): the register went back, or it was read in the middle of a change.
    if (delta > passed + kSafety + passed / 256) { wrong++; return false; }
    // Nobody looked for more than half a turn: the register alone does not say how many turns went by, the time does.
    const uint64_t turns = passed > delta ? (passed - delta + kOutFrames / 2) / kOutFrames : 0;
    readAt = now;
    if (!delta && !turns) return true;
    total += delta + turns * kOutFrames; movedAt = now;
    return true;
  }
  bool stalled(uint64_t now, const Clock &clock) const { return now > movedAt && now - movedAt > clock.ms(kStallMs); }
};

// The time stamps: for each turn of ring 1 the host time at which T was at its beginning.
struct Stamps {
  uint64_t sample = 0, host = 0;                 // the last one
  uint64_t zeroSample = 0, zeroHost = 0;         // without hardware all are counted from here, so nothing adds up in days of playing
  int64_t least = 0; bool seen = false;
  void begin(uint64_t now) { sample = zeroSample = 0; host = zeroHost = now; seen = false; }
  // T by the host clock alone, from the last stamp on.
  uint64_t frameAt(uint64_t now, const Clock &clock) const { return zeroSample + (now > zeroHost ? clock.frames(now - zeroHost) : 0); }
  // T is at `frame` now. true: a new stamp. measured: T comes from the hardware, whose readings are late by a changing amount but never early; so the smallest delay
  // in a turn is the truest one. A quarter of it goes into the next stamp, at most 250 us: enough for a clock that is wrong by 1,500 ppm, too little to be heard.
  bool passed(uint64_t frame, uint64_t now, bool measured, const Clock &clock)
  {
    if (measured) {
      const int64_t late = int64_t(now - (host + clock.ticks(frame - sample)));
      if (!seen || late < least) { least = late; seen = true; }
    }
    const uint64_t turns = (frame - sample) / kInFrames;
    if (!turns) return false;
    sample += turns * kInFrames;                 // several, if nobody came for long: one stamp, for the last
    if (measured) {
      const int64_t most = int64_t(clock.perSecond / 4000), step = least / 4;
      host += clock.ticks(turns * kInFrames) + uint64_t(step > most ? most : step < -most ? -most : step);
      if (host > now) host = now;                // T is there already, so the estimate was too late. Never a stamp that lies in the future
      zeroSample = sample; zeroHost = host;      // if the hardware goes, the host clock goes on from here
    } else host = zeroHost + clock.ticks(sample - zeroSample);
    seen = false;
    return true;
  }
};

// ---- level. Between the steps a sample has 12 more bits below its own.
// Second order Butterworth, 300 Hz at 48 kHz (Android's own high-pass for this speaker is 300 Hz, second order): low tones only move the cone and can tear a small one.
struct HighPass {
  static constexpr int64_t kB = 1044336221, kA1 = -2087866987, kA2 = 1015736075;      // b = kB, -2 kB, kB: exactly nothing at 0 Hz
  int64_t x1 = 0, x2 = 0, y1 = 0, y2 = 0;
  int64_t next(int64_t x)
  {
    const int64_t y = (kB * (x - 2 * x1 + x2) - kA1 * y1 - kA2 * y2) / kOne;      // rounds towards zero, so silence comes to an exact 0
    x2 = x1; x1 = x; y2 = y1; y1 = y;
    return y;
  }
};
// Low shelf, 252 Hz, -12 dB, Q 0.7: stands for the 10 dB that Android's compressor takes off below 300 Hz.
struct LowShelf {
  static constexpr int64_t kB0 = 1056075556, kB1 = -2076932300, kB2 = 1021423255, kA1 = -2076087894, kA2 = 1004601393;
  int64_t x1 = 0, x2 = 0, y1 = 0, y2 = 0;
  int64_t next(int64_t x)
  {
    const int64_t y = (kB0 * x + kB1 * x1 + kB2 * x2 - kA1 * y1 - kA2 * y2) / kOne;
    x2 = x1; x1 = x; y2 = y1; y1 = y;
    return y;
  }
};
// Down at once, up again within about 0.1 s; one factor for both sides, so that the picture does not wander.
struct Limiter {
  int64_t factor = kOne;
  void next(int64_t &l, int64_t &r, int64_t most)
  {
    const int64_t a = l < 0 ? -l : l, b = r < 0 ? -r : r, peak = a > b ? a : b;
    const int64_t need = peak > most ? most * kOne / peak : kOne;
    if (need < factor) factor = need; else { factor += (kOne - factor + 4095) / 4096; if (factor > need) factor = need; }
    l = l * factor / kOne; r = r * factor / kOne;
  }
};
struct Frame { int16_t l, r; };
static inline uint32_t packed(Frame f) { return uint32_t(uint16_t(f.l)) | uint32_t(uint16_t(f.r)) << 16; }      // left first in memory
static inline Frame unpacked(uint32_t v) { return { int16_t(uint16_t(v)), int16_t(uint16_t(v >> 16)) }; }

struct Chain {
  int32_t volume = 0, target = 0, step = 0; uint32_t steps = 0;
  int32_t peak = kPeakPlay;                      // full scale at 100 % becomes this, and nothing gets above it
  HighPass left, right; LowShelf leftLow, rightLow; Limiter limiter;
  uint32_t fade = 0, fadeLength = kFadeFrames;   // fade of fadeLength
  bool open = false;                             // false: zeros, whatever comes in (the amplifiers are not ready)
  uint32_t clamped = 0; int32_t loudest = 0;

  void setPeak(int32_t p) { peak = p < 0 ? 0 : p > kPeakMost ? kPeakMost : p; }
  // Over 5 ms, or each step of the volume clicks.
  void setVolume(uint32_t percent, bool mute) { target = mute ? 0 : kVolume[percent > 100 ? 100 : percent]; step = (target - volume) / int32_t(kPeriod); steps = kPeriod; }
  void fadeIn(uint32_t frames) { fade = 0; fadeLength = frames; }
  void restart() { left = right = HighPass(); leftLow = rightLow = LowShelf(); limiter = Limiter(); volume = target; steps = 0; }
  // The last step, and the only way out: no value above the limit passes here, whatever the steps before did.
  int16_t clamp(int64_t v)
  {
    const int32_t most = peak < 0 ? 0 : peak > kPeakMost ? kPeakMost : peak;
    if (v > most) { clamped++; v = most; } else if (v < -most) { clamped++; v = -most; }
    const int32_t a = v < 0 ? int32_t(-v) : int32_t(v); if (a > loudest) loudest = a;
    return int16_t(v);
  }
  Frame next(Frame in)
  {
    if (steps) volume = --steps ? volume + step : target;
    const int64_t scale = int64_t(volume) * peak >> 15;
    int64_t l = leftLow.next(left.next(in.l * scale >> 18)), r = rightLow.next(right.next(in.r * scale >> 18));      // 30 bits of the factor, 12 of them stay
    limiter.next(l, r, int64_t(peak) << 12);
    if (!open) return { 0, 0 };
    if (fade < fadeLength) { fade++; l = l * fade / fadeLength; r = r * fade / fadeLength; }
    const auto round = [](int64_t v) { return v < 0 ? -((-v + 2048) >> 12) : (v + 2048) >> 12; };
    return { clamp(round(l)), clamp(round(r)) };
  }
};

// ---- who plays. A client belongs to one publishing of the device (session) and counts once. Only a client that has started can stop, so the late end of an old coreaudiod
// does not stop the new one; a client that is closed or whose device was taken away can not start any more. All under the engine's lock.
struct User { uint32_t session = 0; bool started = false, closed = false; };
struct Users {
  uint32_t session = 0, count = 0; bool open = false;
  uint32_t attach() { open = true; count = 0; return ++session; }
  void detach() { open = false; count = 0; }
  bool mine(const User &u) const { return open && u.session == session; }
  bool start(User &u, bool &first)               // false: refused
  {
    first = false;
    if (!mine(u) || u.closed) return false;
    if (!u.started) { u.started = true; first = !count++; }
    return true;
  }
  bool stop(User &u)                             // true: that was the last one
  {
    const bool was = u.started && mine(u);
    u.started = false;
    return was && !--count;
  }
  bool close(User &u) { const bool last = stop(u); u.closed = true; return last; }
};

// ---- everything together. Not locked in here: every call is made under the caller's lock.
enum class Tick { Idle, Again, Stalled };        // nothing left to do; come again; the hardware stands still: cut the sound, then leave()
struct Engine {
  Clock clock;
  uint32_t *in = nullptr;                        // ring 1, each word a frame. The other side writes it at any time: every frame is read once
  volatile uint32_t *out = nullptr;              // ring 2, nullptr without hardware
  TimePage *page = nullptr;
  Stamps stamps; Position position; Chain chain;
  uint64_t seed = 0;
  bool running = false;                          // somebody plays
  bool joined = false;                           // T comes from the hardware
  uint64_t done = 0;                             // T of the last tick: all frames before it are taken
  int64_t shift = 0;                             // T - P
  uint64_t clean = 0, end = 0;                   // in P: sound may be in ring 2 from clean to end, nowhere else
  bool hole = false;
  bool falling = false;                          // stopped without a position: the next good one begins the way down
  uint64_t sounding = 0, lost = 0, holes = 0, stampCount = 0;      // frames that were not zero; frames that came too late for ring 2

  void attach(uint32_t *ring, TimePage *p) { in = ring; page = p; running = false; }
  void detach() { in = nullptr; page = nullptr; running = false; }
  static void put(uint32_t *p, uint32_t v) { __atomic_store_n(p, v, __ATOMIC_RELAXED); }

  void start(uint64_t now)
  {
    if (!in || !page) return;
    for (uint32_t i = 0; i < kInFrames; i++) put(in + i, 0);
    joined = false; done = 0; sounding = lost = holes = stampCount = 0;
    stamps.begin(now);
    stampPage(page, 0, now);
    seedPage(page, ++seed);                      // last: a new seed says that the times before it are void
    chain.restart(); chain.fadeIn(kFadeFrames); hole = false;
    running = true;
  }
  uint64_t timeLine(uint64_t now) const { const uint64_t t = joined ? uint64_t(int64_t(position.total) + shift) : stamps.frameAt(now, clock); return t > done ? t : done; }
  bool content() const { return end > clean; }

  // The DMA runs (on zeros, or on the last sound of a stop): T follows it from now on, without a jump.
  bool join(uint32_t bytes, uint64_t now)
  {
    if (!running || !out || joined) return false;
    const uint64_t t = timeLine(now);            // by the host clock: joined is false
    if (content()) { if (!position.update(bytes, now, clock)) return false; sweep(); }
    else { if (!position.begin(bytes, now)) return false; clean = end = position.total; }
    shift = int64_t(t) - int64_t(position.total);
    joined = true; stamps.seen = false;
    chain.restart(); chain.fadeIn(kFadeFrames); hole = false;
    return true;
  }
  // The amplifiers are ready.
  void open(bool yes) { if (yes && !chain.open) chain.fadeIn(kFadeFrames); chain.open = yes; }
  // The hardware is gone, or is not trusted any more: all sound out of ring 2, T goes on by the host clock.
  void leave() { chain.open = false; wipe(); joined = false; falling = false; }
  // Never more than one turn, whatever the counts say: this runs with the lock held.
  void wipe() { if (out) { if (end - clean > kOutFrames) clean = end - kOutFrames; for (; clean < end; clean++) out[clean % kOutFrames] = 0; } }

  // Nobody plays any more. What is already in ring 2 and not yet read goes down to zero over its own length (up to 20 ms); the ticks go on until it is played and cleared.
  // bytes: the position register, read just before now, as a stop comes at any time between two ticks; nullptr: not to be had, so the next tick begins the way down.
  void stop(uint64_t now, const uint32_t *bytes)
  {
    running = false;
    if (joined && content()) { if (bytes && position.update(*bytes, now, clock)) fall(); else falling = true; }
    joined = false;
  }

  // bytes: the position register, read just before now; nullptr: no hardware.
  Tick tick(uint64_t now, const uint32_t *bytes)
  {
    if (joined || content()) {
      if (!bytes) return Tick::Stalled;
      const bool good = position.update(*bytes, now, clock);
      if (position.stalled(now, clock)) return Tick::Stalled;
      if (falling && good) fall();               // before new sound comes behind it
      sweep();
    }
    if (running) {
      const uint64_t t = timeLine(now);
      move(t);
      if (stamps.passed(t, now, joined, clock)) { stampPage(page, stamps.sample, stamps.host); stampCount++; }
    }
    return running || content() ? Tick::Again : Tick::Idle;
  }

private:
  void fall()
  {
    falling = false;
    const uint64_t from = position.total + kGuard;
    if (end > from) for (uint64_t p = from, n = end - from; p < end; p++) {
      const Frame f = unpacked(out[p % kOutFrames]); const int64_t left = int64_t(end - p - 1);
      out[p % kOutFrames] = packed({ int16_t(f.l * left / int64_t(n)), int16_t(f.r * left / int64_t(n)) });
    }
  }
  // Zero what was played.
  void sweep()
  {
    const uint64_t to = position.total < end ? position.total : end;
    for (; clean < to; clean++) out[clean % kOutFrames] = 0;
    if (clean < position.total) clean = end = position.total;
  }
  void move(uint64_t t)
  {
    uint64_t from = done;
    // Nobody came for longer than ring 1 holds: what macOS has written since for times after t must stay, so only the places behind it are looked at and cleared.
    if (t - from > kInFrames - kAhead) { lost += t - (kInFrames - kAhead) - from; from = t - (kInFrames - kAhead); hole = true; }
    for (; from < t; from++) {
      uint32_t *const at = in + from % kInFrames;
      const uint32_t v = __atomic_load_n(at, __ATOMIC_RELAXED);
      put(at, 0);                                // a macOS that stops writing plays silence, not the last 160 ms again and again
      if (v) sounding++;
      if (!joined) continue;
      const int64_t place = int64_t(from) - shift + kLead;      // below zero if the tick that joined was late and the DMA has just begun
      if (place < int64_t(position.total + kGuard)) { lost++; hole = true; continue; }      // its time in ring 2 is over
      const uint64_t p = uint64_t(place);
      if (hole) { hole = false; holes++; if (chain.fade >= chain.fadeLength) chain.fadeIn(kShortFade); }
      const uint32_t w = packed(chain.next(unpacked(v)));
      out[p % kOutFrames] = w;
      if (p + 1 > end) end = p + 1;
    }
    done = t;
  }
};
}
#endif
