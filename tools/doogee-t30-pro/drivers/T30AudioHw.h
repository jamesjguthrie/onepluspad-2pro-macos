// SPDX-License-Identifier: BSD-2-Clause-Patent
// The hardware half of the tablet's speakers: audio power domain and clocks, the front end ("AFE": DL1 reads our ring, ADDA sends it on), the codec
// part of the power chip MT6366, and four AW87390 amplifiers. Addresses, values and order: work/audio/STUDY.md section 6 (facts); the code is ours.
// The hardware is behind Bus, so that the same code runs against a model on a computer (T30AudioHwModel.h, tests/t30audiohw-host.cpp).
//   Bus: uint32_t read(pa); void write(pa, v);                       always-on blocks and the AFE
//        int32_t pmicRead(adr)                                       -1: failed
//        bool pmicUpdate(adr, mask, value)                           read, change, write in one hold of T30Battery's lock (T30Pmic.h); false: nothing is known about the register
//        bool i2cSetUp(controller); int i2c(controller, address, out, outBytes, in, inBytes)      controller 1 or 6; 0 = good
//        void i2cLock(); void i2cUnlock()                            one lock for both controllers; may sleep. The watch thread takes it too
//        void ringWrite(frame, word)                                 ring 2: left in the low half, right in the high half. Reaches memory before the next register write
//        void delay(us) (1 ms and more: sleep); uint64_t now() in us; void note(format, ...)
// The commands (STUDY.md section 7): look = stage 1, amplifiers = 2, frontEnd = 3, codec = 4, silent and tone = 5a and 5b, off = "0". Nothing happens without one.
//   Each asks for the stage before it, begins with all amplifiers off and read back, and ends the same way, whatever went wrong: amplifiers, codec, DL1, in this order.
//   look only reads, so it leaves the amplifiers alone. So does a command that is refused before any other has touched the i2c buses since this start.
// For macOS's own sound (stage 7): playStart, playLoud, playWell, and off() in the end. Only after every amplifier has played kPlayStep clean (mayPlay()).
// The limits of STUDY.md section 8 are constants here, and no function takes a level: a tone takes a step (0..9) which must be at most one above the last clean one of the
// same amplifier AND side: what is played on the side that an amplifier does not hang on is heard by nobody and proves nothing.
// ONE LOCK: the shell holds one lock around every command and off(). `busy` is only the net below that. WITHOUT the lock, from any thread that may sleep: stop(), watch(), ampsNow().
//   To end a command that runs: stop(), then the lock, off(), stop(false). It is at its next step within a few milliseconds.
//   watch() must be called every 50 ms or so by a thread of its own: it switches the amplifiers off 3 s after a test began, whatever the test does.
//   ampsNow() does the same at once: the way out while another thread hangs in the power chip.
//   lastCut() takes no lock, does not sleep and may be called from the panic hook, from the timer and at any time. After it only off() and a new start bring the sound back.
//   position() takes no lock either and never says that something is wrong: it is for the timer, and answers only while DL1 runs.
// The power domain, once on, stays on. The ring is never given back: DL1 may still read it after a stop that failed.
#ifndef T30_AUDIO_HW_H
#define T30_AUDIO_HW_H
#include <stddef.h>
#include <stdint.h>

namespace t30audiohw {
enum : uint32_t {
  // always-on blocks
  kClockUpdate = 0x10000008, kAudioMux = 0x10000080, kAudioMuxClear = 0x10000088, kAudioMuxBits = 0x83000000, kBusMux = 0x10000090, kBusMuxClear = 0x10000098, kBusMuxBits = 0x83,
  kSpmKey = 0x10006000, kDomain = 0x10006358, kStatus = 0x1000616c, kStatus2 = 0x10006170, kAudioBit = 1u << 22,
  kGate26Clear = 0x100010a8, kGate26State = 0x100010ac, kGate26Bit = 1u << 4, kGateClear = 0x1000108c, kGateState = 0x10001094, kGateBit = 1u << 25,
  kProtectClear = 0x10001718, kProtectState = 0x10001724, kProtectBit = 1u << 4, kPeriDcm = 0x10001074, kPeriDcmBit = 1u << 29,
  // pins: 4 bits each. 132/133 and 142/143 are the two i2c buses, 169-172 go to the codec, 49 is the vendor's amplifier switch
  kPinsI2c1 = 0x10005400, kPinsI2c1Mask = 0x00ff0000, kPinsI2c1On = 0x00110000, kPinsI2c6 = 0x10005410, kPinsI2c6Mask = 0xff000000, kPinsI2c6On = 0x11000000,
  kPinsCodec = 0x10005450, kPinsCodecMask = 0x000ffff0, kPinsCodecOn = 0x00011110,
  kPin49Mode = 0x10005360, kPin49ModeMask = 0xf0, kPin49Direction = 0x10005010, kPin49High = 0x10005114, kPin49Low = 0x10005118, kPin49Out = 0x10005110, kPin49In = 0x10005210, kPin49Bit = 1u << 17,
  kI2c1Gate = 0x11e02e00, kI2c1GateBit = 1u << 1, kI2c6Gate = 0x1101be00, kI2c6GateBit = 1u << 2,
  // the AFE, only through afe() and setAfe()
  kAfe = 0x11210000, kTop = 0x000, kAfeOn = 0x010, kConnL = 0x02c, kConnR = 0x030, kConn24 = 0x048, kDl1Con = 0x04c, kDl1BaseHigh = 0x050, kDl1Base = 0x054, kDl1NowHigh = 0x058, kDl1Now = 0x05c,
  kDl1EndHigh = 0x060, kDl1End = 0x064, kDownlink = 0x108, kGainReg = 0x10c, kAdda = 0x124, kPredis0 = 0x260, kPredis1 = 0x264, kAfeState = 0x2ec, kIrqMask = 0x3b4, kMemif = 0x8cc, kConn24b = 0x994,
  kSdm = 0xc50, kDither = 0xc70, kSdmReset = 0xc74, kAgent = 0x1b00, kAgentSet = 0x1b04, kAgentClear = 0x1b08, kDl1Bit = 1u << 4,
};
// Ring 2: 1.02 s, so that a dead CPU gives one blip a second and no buzz
static constexpr uint32_t kRingBytes = 0x30000, kRingFrames = kRingBytes / 4, kRate = 48000, kTickUs = 5000, kLeadFrames = 960, kStartFrames = 240;

// ---- limits (STUDY.md section 8). Raising one of them is a decision of the user's ----
static constexpr int32_t kPeakTest = 327, kPeakMost = 3276;      // -40 dBFS; -20 dBFS: never more until high-pass and limiter exist
static constexpr uint32_t kGainTest = 0x0a00, kGainMost = 0xf74f;      // AFE gain; the second is Android's value
static constexpr uint8_t kCodecTest = 0x12, kCodecMost = 0x0a;      // codec gain, 0 = +8 dB, 1 dB down a step: -10 dB; -2 dB = Android's value
static constexpr uint64_t kTestLimitUs = 3000000;      // amplifiers on in one test
static constexpr uint32_t kStallUs = 100000;      // position without progress
// The steps of a tone: first the AFE gain in steps of 6 dB, then the samples
static constexpr uint8_t kSteps = 10;
static constexpr uint32_t kStepGain[kSteps] = { kGainTest, 0x1400, 0x2800, 0x5000, 0xa000, kGainMost, kGainMost, kGainMost, kGainMost, kGainMost };
static constexpr int32_t kStepPeak[kSteps] = { kPeakTest, kPeakTest, kPeakTest, kPeakTest, kPeakTest, kPeakTest, 654, 1308, 2616, kPeakMost };
static constexpr uint32_t kCodecRounds = 20;
// macOS's sound (stage 7): the codec stays at the tests' -10 dB, the AFE gain at the step that every amplifier has played clean. The samples' own limit is T30AudioModel.h's
// (kPeakPlay), which must not be above that step's: T30AudioReal.h checks it when it is compiled
static constexpr uint8_t kPlayStep = 7, kPlayCodec = kCodecTest;

// ---- tables ----
struct Row { uint16_t reg, mask, value, waitUs; };      // power chip
static constexpr Row kCodecOnce[] = {      // A
  { 0x07ac, 0x2000, 0x2000, 0 }, { 0x2394, 0x0002, 0, 0 }, { 0x2408, 0x1000, 0x1000, 0 }, { 0x2408, 0x2000, 0x2000, 0 }, { 0x2414, 0x0010, 0x0010, 0 }, { 0x2416, 0x0010, 0x0010, 0 },
  { 0x00dc, 0x01f8, 0x01f8, 0 }, { 0x00d8, 0x01f8, 0, 0 }, { 0x0088, 0x0f00, 0, 0 }, { 0x0030, 0x0ff0, 0x0ff0, 0 }, { 0x07ac, 0x2000, 0, 0 },
};
static constexpr Row kCodecUp1[] = {
  // B clocks
  { 0x07ac, 0x2000, 0x2000, 0 }, { 0x2422, 0x0010, 0, 0 }, { 0x2394, 0x0002, 0, 0 }, { 0x2394, 0x0001, 0x0001, 0 }, { 0x220c, 0x0040, 0, 0 }, { 0x220c, 0x0020, 0, 0 }, { 0x220c, 0x0004, 0, 0 }, { 0x220c, 0x0002, 0, 250 },
  { 0x2292, 0x0040, 0, 0 }, { 0x2292, 0x0004, 0, 0 }, { 0x2292, 0x0080, 0, 250 }, { 0x2288, 0x0001, 0x0001, 0 },
  // C link and DAC, digital. The first row: normal path; 1 would make the codec play its own tone
  { 0x2290, 0x0001, 0, 0 }, { 0x00dc, 0x01f8, 0x01f8, 0 }, { 0x00da, 0xffff, 0x0249, 0 }, { 0x00d8, 0xffff, 0x0249, 0 }, { 0x229a, 0xffff, 0x0006, 0 }, { 0x2296, 0xffff, 0xcba1, 0 },
  { 0x229a, 0xffff, 0x0003, 0 }, { 0x229a, 0xffff, 0x000b, 0 }, { 0x228a, 0x0001, 0x0001, 0 },
  // D supplies, up to the outputs' pull-down
  { 0x242a, 0xffff, 0, 0 },
};
static constexpr Row kCodecUp2[] = {
  { 0x2410, 0x0040, 0x0040, 0 }, { 0x2408, 0xffff, 0x3000, 0 }, { 0x240c, 0xffff, 0xc000, 0 }, { 0x248c, 0xffff, 0x0912, 0 },
  { 0x223c, 0xffff, 0x0001, 0 }, { 0x223e, 0xffff, 0x002c, 0 }, { 0x223a, 0xffff, 0x0001, 0 }, { 0x2242, 0xffff, 0x0002, 0 }, { 0x2240, 0xffff, 0, 250 }, { 0x2424, 0x1055, 0x1055, 0 }, { 0x2426, 0xffff, 0x0001, 100 },
  // E headphone driver
  { 0x241e, 0x0007, 0x0001, 0 }, { 0x2488, 0x0700, 0x0100, 0 }, { 0x2488, 0x0080, 0, 0 }, { 0x2488, 0x0040, 0, 0 }, { 0x2488, 0x0030, 0, 0 }, { 0x2488, 0x000e, 0x000a, 0 }, { 0x2488, 0x0001, 0x0001, 0 },
  { 0x2408, 0xffff, 0x3000, 0 }, { 0x2420, 0xffff, 0x0055, 0 }, { 0x241e, 0xff80, 0x4900, 0 }, { 0x2420, 0xffff, 0x0055, 0 }, { 0x240c, 0xffff, 0xc033, 0 }, { 0x240a, 0xffff, 0x000c, 0 }, { 0x240a, 0xffff, 0x003c, 0 },
  { 0x241a, 0xffff, 0x0c00, 0 }, { 0x2408, 0xffff, 0x30c0, 0 }, { 0x2408, 0xffff, 0x30f0, 0 }, { 0x240a, 0x00ff, 0x00fc, 0 }, { 0x241a, 0xffff, 0x0e00, 0 }, { 0x241a, 0xffff, 0x0200, 0 }, { 0x241c, 0xffff, 0, 0 }, { 0x240a, 0xffff, 0x00ff, 0 },
};
static constexpr Row kCodecUp3[] = { { 0x240a, 0xffff, 0x3fc3, 0 }, { 0x240a, 0xffff, 0x3f03, 100 },
  // F DAC
  { 0x2422, 0x0001, 0x0001, 0 }, { 0x2408, 0x000f, 0x000f, 0 }, { 0x241a, 0x0001, 0x0001, 100 }, { 0x2408, 0x0f00, 0x0200, 0 }, { 0x2408, 0x0f00, 0x0a00, 0 }, { 0x2296, 0x0400, 0, 0 },
};
static constexpr Row kCodecDown1[] = { { 0x2408, 0x0f00, 0, 0 }, { 0x241a, 0x0001, 0, 0 }, { 0x2408, 0x000f, 0, 0 }, { 0x2422, 0x0001, 0, 0 }, { 0x240a, 0xffff, 0x3fc3, 0 }, { 0x240a, 0xffff, 0x3fcf, 0 } };
static constexpr Row kCodecDown2[] = {
  { 0x240a, 0x0003, 0, 0 }, { 0x241a, 0xffff, 0x0e00, 0 }, { 0x241a, 0xffff, 0x0c00, 0 }, { 0x240a, 0x00c0, 0, 0 }, { 0x2408, 0x0030, 0, 0 }, { 0x2408, 0x00c0, 0, 0 }, { 0x241a, 0xffff, 0, 0 }, { 0x240a, 0x0030, 0, 0 }, { 0x240a, 0x000c, 0, 0 },
  { 0x2420, 0x0100, 0x0100, 0 }, { 0x241e, 0x0007, 0x0004, 0 }, { 0x2488, 0xffff, 0, 0 }, { 0x2426, 0x0001, 0, 0 }, { 0x2424, 0x1055, 0, 0 }, { 0x2240, 0x0001, 0x0001, 0 }, { 0x248c, 0xffff, 0x0912, 0 }, { 0x240c, 0x4000, 0, 0 }, { 0x2410, 0x0040, 0, 0 },
};
static constexpr Row kCodecDown3[] = {
  { 0x228a, 0x0001, 0, 0 }, { 0x229a, 0xffff, 0, 0 }, { 0x2296, 0xffff, 0xcba0, 0 }, { 0x00dc, 0x01f8, 0x01f8, 0 }, { 0x00d8, 0x01f8, 0, 0 }, { 0x0088, 0x0f00, 0, 0 },
  { 0x2288, 0x0001, 0, 250 }, { 0x2292, 0x0080, 0x0080, 0 }, { 0x2292, 0x0004, 0x0004, 0 }, { 0x2292, 0x0040, 0x0040, 250 },
  { 0x220c, 0x0002, 0x0002, 0 }, { 0x220c, 0x0004, 0x0004, 0 }, { 0x220c, 0x0020, 0x0020, 0 }, { 0x220c, 0x0040, 0x0040, 0 }, { 0x2394, 0x0001, 0, 0 }, { 0x2422, 0x0010, 0x0010, 0 }, { 0x07ac, 0x2000, 0, 0 },
};

struct AfeRow { uint16_t reg; uint32_t mask, value; };
static constexpr AfeRow kAfeStart[] = { { kTop, 1u << 29, 1u << 29 }, { kMemif, 2, 0 }, { kConn24, ~0u, ~0u }, { kConn24b, ~0u, ~0u }, { kAfeOn, 1, 1 } };
static constexpr AfeRow kAddaPrepare[] = { { kConnL, 0x20, 0x20 }, { kConnR, 0x40, 0x40 }, { kPredis0, ~0u, 0 }, { kPredis1, ~0u, 0 }, { kDownlink, ~0u, 0x83001802 } };      // DL1 left to the left DAC, right to the right one; 48 kHz, still off
static constexpr AfeRow kAddaNoise[] = { { kSdm, 0x3f, 0x1d }, { kDither, 0x00100000, 0x00100000 }, { kSdmReset, 0x10000000, 0x10000000 }, { kSdm, 0x10000000, 0 }, { kSdmReset, ~0u, 0x00190000 }, { kSdmReset, 0x80000000, 0x80000000 } };
static constexpr AfeRow kDl1Format[] = { { kDl1Con, 0x100, 0 }, { kDl1Con, 0x0f000000, 0x0a000000 }, { kDl1Con, 3, 0 }, { kDl1Con, 0x10, 0 }, { kDl1Con, 0x00f03000, 0x00303000 } };      // stereo, 48 kHz (code a here, 8 above: two tables), 16 bits, prefetch
static constexpr AfeRow kAddaOn[] = { { kTop, 0x02000000, 0 }, { kTop, 0x04000000, 0 }, { kAdda, 1, 1 } };

// Amplifiers, in the vendor's order of switching on (dev_index 0..3)
static constexpr unsigned kAmps = 4;
struct Place { uint8_t controller, address; };
static constexpr Place kPlace[kAmps] = { { 1, 0x58 }, { 6, 0x58 }, { 6, 0x59 }, { 1, 0x59 } };
struct AmpRow { uint8_t reg, value; };
// NOT HERE: the 33 settings of the amplifiers' "Music" profile. They come from the vendor's aw87xxx_acf.bin, which carries no licence. Take them from your own tablet's file
// and delete T30_AUDIO_NO_AMP_TABLE, and put the same 33 rows into kMusic of T30AudioHwModel.h (the tests' chip); until then ampsUp() refuses, so there is no sound, and the tests t30audiohw-host and t30audio-whole cannot pass.
#define T30_AUDIO_NO_AMP_TABLE 1
static constexpr AmpRow kMusic[] = { { 0x00, 0x00 } };
static constexpr uint8_t kSlowLeast = 0x04;      // lowest value that register 06 takes: 00 to 03 fall back to the default 07 (step 21, all four, 30 Dec 2026).
static constexpr uint8_t kAmpId = 0x76, kAmpDefaults[10] = { 0x06, 0x0c, 0x08, 0x05, 0x0c, 0x07, 0x4e, 0x06, 0x08, 0x4a };      // registers 01..0a after a soft reset, from another device's header

// One period of 1 kHz at 48 kHz, full scale 32767
static constexpr int16_t kSine[48] = { 0, 4277, 8481, 12539, 16384, 19947, 23170, 25996, 28377, 30273, 31650, 32487, 32767, 32487, 31650, 30273, 28377, 25996, 23170, 19947, 16384, 12539, 8481, 4277,
  0, -4277, -8481, -12539, -16384, -19947, -23170, -25996, -28377, -30273, -31650, -32487, -32767, -32487, -31650, -30273, -28377, -25996, -23170, -19947, -16384, -12539, -8481, -4277 };

enum class Fault : uint8_t { None, Order, Stopped, TimeLimit, Pins, I2cClock, I2cSetUp, AmpSilent, AmpId, AmpWrite, AmpReadback, AmpState, AmpStuckOn, Clock, Domain, PowerLost, Ring, AfeReadback, AfeStuck, Position, Rate, Pmic, PmicReadback, Supply, OffFailed };
static inline const char *name(Fault f)
{
  constexpr const char *n[] = { "none", "an earlier stage is not good since this start, or the step is too high", "stopped from outside", "time limit of a test", "a pin is not as expected", "an i2c clock is off",
    "i2c controller not set up", "an amplifier does not answer", "an amplifier has a wrong id", "write to an amplifier", "an amplifier does not read back", "an amplifier reports a fault", "AN AMPLIFIER IS NOT CONFIRMED OFF",
    "a clock is not on", "the audio domain does not come on", "the audio domain went off", "no ring, or one the hardware can not read", "AFE register does not read back", "the AFE does not stop",
    "the position stands still or jumps", "not 48000 frames a second", "PMIC access", "PMIC register does not read back", "vaud28 is off", "switching off failed" };
  static_assert(sizeof(n) / sizeof(*n) == size_t(Fault::OffFailed) + 1);
  return size_t(f) < sizeof(n) / sizeof(*n) ? n[size_t(f)] : "?";
}

// Stage 1. PMIC words: -1 = not read
static constexpr uint16_t kLookPmic[] = { 0x1ac4, 0x1ad2, 0x07ac, 0x220c, 0x2290, 0x2292, 0x2408, 0x240a, 0x2422, 0x248c };
static constexpr uint32_t kLookWords[] = { kSpmKey, kDomain, kStatus, kStatus2, kAudioMux, kBusMux, kGate26State, kGateState, kProtectState, kPeriDcm,
  kPin49Mode, kPin49Direction, kPin49Out, kPin49In, kPinsI2c1, kPinsI2c6, kPinsCodec, kI2c1Gate, kI2c6Gate };
struct Look {
  uint32_t word[sizeof(kLookWords) / 4]; int32_t pmic[sizeof(kLookPmic) / 2];
  uint32_t at(uint32_t pa) const { for (size_t i = 0; i < sizeof(kLookWords) / 4; i++) if (kLookWords[i] == pa) return word[i]; return ~0u; }
};
// Stage 2. value[i][r - 1]: register r = 01..0a after the soft reset. known: all as in the header of the other device
struct Limiters { uint8_t first[kAmps][2], slow[kAmps][16], fast[kAmps][8]; };      // what 06 and 08 were, and what they read after 0, 1, 2 ... was written
struct Dump { uint8_t amp, count, value[0x7b]; };      // 00-0a and 59-7a of an amplifier whose table did not read back; count 0: none
struct Answers { uint32_t reads, wrong[kAmps]; uint8_t id[kAmps], value[kAmps][10], status[kAmps], lost[kAmps]; bool known; };
// Stages 3 to 5. frames, us: since DL1 was started; from: the same after the first 100 ms, where the rate is measured from. first: position right after the start;
// early: frames the position was ahead of the clock at most (the FIFO's lead). late: times the ring ran empty in a tone
struct Run { uint64_t frames, us, fromFrames, fromUs; uint32_t rate; int32_t first, early; uint32_t late, irqMask, rounds; uint8_t ampStatus; };
enum class Side : uint8_t { Left, Right };

template <class Bus> class Hw {
public:
  explicit Hw(Bus &hardware) : bus(hardware) {}

  // Once, before stage 3: the physical address of ring 2 (kRingBytes, in one piece, uncached, never freed)
  bool setRing(uint64_t physical)
  {
    const Turn t(*this);
    if (!t.mine) return false;
    const uint64_t end = physical + kRingBytes;
    auto meets = [&](uint64_t from, uint64_t to) { return physical < to && end > from; };
    if (ring || !physical || physical & 0xfff || physical >= 1ull << 34 || end > 1ull << 34 || meets(0, 0x40000000) || meets(0x7D000000, 0x7D500000) || meets(0xBF000000, 0xBF600000) || meets(0xC4000000, 0xCE000000)) return false;
    ring = physical; return true;
  }

  Fault fault() const { return first; }
  struct Lost { uint16_t reg, mask, value; int32_t is; };
  Lost lostRow() const { return lostAt; }           // the first codec row that did not read back since the last command began; reg 0: none
  void forgetLost() { lostAt = {}; seen = {}; }
  const Dump &lastDump() const { return seen; }
  uint32_t faultAt() const { return firstAt; }      // register, amplifier or stage that the fault names
  bool isGood(unsigned stage) const { return stage >= 1 && stage <= 4 && good >> stage & 1; }
  uint8_t heardSilent() const { return silentGood; }      // bit per amplifier: 5a clean
  uint8_t nextStep(unsigned amp, Side side) const { return amp < kAmps ? next[amp][side == Side::Right] : 0; }
  // The daily start (command 70), silent, about 3 s: stages 1 to 4 in short, all amplifiers off. For a tablet on which the long stages and the tones have passed (30 Dec 2026).
  // Good: macOS may play without the tones. Unlike stage 2 no soft reset: it lets an amplifier's register 01 read 06 for a moment, and a bus or a kernel that dies right then would
  // leave it so. ampsUp() needs none: it writes the whole table and reads the limits back.
  bool check(Look &l, Answers &a, Run &r)
  {
    checked = false;
    a = Answers{};
    if (!look(l)) return false;
    { const Turn t(*this); if (!t.mine || !begin(2) || !finish(2, idsNow(a))) return false; }
    if (!frontEnd(r, false, 1000)) return false;
    const Turn t(*this); Run c = {};
    if (!t.mine || !begin(4)) return false;
    return checked = finish(4, powerUp() && codecPins() && frontEndUp(true, kGainTest, c) && codecUp(kCodecTest) && play(c, 500, nullptr) && codecDown());
  }
  bool mayPlay() const      // every amplifier was as loud as macOS may be, and clean, on one of its sides
  {
    if (checked) return true;
    for (const auto &n : next) if (n[0] <= kPlayStep && n[1] <= kPlayStep) return false;
    return true;
  }
  bool powered() const { return __atomic_load_n(&power, __ATOMIC_ACQUIRE); }
  bool quiet() const { return !mayBeOn; }      // all amplifiers read back as off, and nothing written since
  bool allOff() const { return !mayBeOn && !codecDirty && !afeDirty; }
  uint32_t refusedCalls() const { return __atomic_load_n(&turnedAway, __ATOMIC_RELAXED); }
  uint32_t cuts() const { return __atomic_load_n(&cutCount, __ATOMIC_RELAXED); }

  void stop(bool wanted = true) { __atomic_store_n(&stopWanted, wanted, __ATOMIC_RELEASE); }

  // The watch thread. Not the PMIC, not the AFE: a test that hangs in one of them must not hold this up.
  void watch()
  {
    const uint64_t since = __atomic_load_n(&armedAt, __ATOMIC_ACQUIRE);
    if (!since || bus.now() - since < kTestLimitUs) return;
    ampsNow();
  }
  void ampsNow()
  {
    __atomic_store_n(&cut, true, __ATOMIC_RELEASE);      // from here no write that could switch an amplifier on gets through setAmp()
    if (!__atomic_load_n(&idSeen, __ATOMIC_ACQUIRE)) return;      // nothing was ever written to an amplifier
    __atomic_fetch_add(&cutCount, 1, __ATOMIC_RELAXED);
    bus.write(kPin49Low, kPin49Bit);
    for (unsigned tries = 0, left = 0xf; tries < 5 && left; tries++, bus.delay(left ? 2000 : 0)) for (unsigned i = 0; i < kAmps; i++) {
      uint8_t v = 0xff;
      if (left >> i & 1 && (!(__atomic_load_n(&idSeen, __ATOMIC_ACQUIRE) >> i & 1) || (setAmp(i, 0x01, 0x00) && getAmp(i, 0x01, v) && !v))) left &= ~(1u << i);
    }
  }

  // Three plain writes. The pin comes first and does not ask for the domain: its block always has power, and an amplifier may be on although the domain is gone.
  // For the AFE the status words are read first: they are always there, and a write into a dead domain would hang the bus.
  // Not called panic(): that is a macro in the kernel.
  void lastCut()
  {
    if (__atomic_load_n(&pinUp, __ATOMIC_ACQUIRE)) bus.write(kPin49Low, kPin49Bit);
    if (!powered() || !__atomic_load_n(&afeDirty, __ATOMIC_ACQUIRE) || !domainOn()) return;      // afeDirty: the AFE's own clock gate is open, and DL1 may run
    bus.write(kAfe + kGainReg, 0); bus.write(kAfe + kAgentClear, kDl1Bit);
  }

  // Stage 1: reads only
  bool look(Look &l)
  {
    const Turn t(*this); l = Look{};
    if (!t.mine || !fresh(1)) return false;
    for (size_t i = 0; i < sizeof(kLookWords) / 4; i++) l.word[i] = bus.read(kLookWords[i]);
    bool read = true;
    for (size_t i = 0; i < sizeof(kLookPmic) / 2; i++) { l.pmic[i] = bus.pmicRead(kLookPmic[i]); if (l.pmic[i] < 0 && read) { read = false; fail(Fault::Pmic, kLookPmic[i]); } }
    if (!read) return false;
    if (!(l.at(kSpmKey) & 1)) return fail(Fault::Clock, kSpmKey);
    if (!i2cClocks()) return false;
    if (!(l.pmic[0] & 1) || !(l.pmic[1] & 0x8000)) return fail(Fault::Supply, 0x1ac4);
    good |= 1u << 1; return true;
  }

  // Stage 2. GPIO 49 is not touched. The soft reset sets register 01 to 06 for a moment, so the codec must be off: begin() saw to that
  bool amplifiers(Answers &a)
  {
    const Turn t(*this); a = Answers{};
    if (!t.mine || !begin(2)) return false;
    return finish(2, amplifiersNow(a));
  }
  // Step 21, after stage 2, everything off and silent: which values the amplifiers' two power limiters take (06 slow, 08 fast). On the tablet 06 takes
  // 04 to 0f and falls back to 07 below that; 08 takes all (30 Dec 2026). Only a report: ampsUp() writes kSlowLeast whatever comes out here.
  bool limiters(Limiters &l)
  {
    const Turn t(*this); l = Limiters{};
    if (!t.mine) return false;
    if (!isGood(2)) return fail(Fault::Order, 21);
    if (!begin(2)) return false;
    return finish(2, limitersNow(l));      // begin(2) has taken stage 2 back; it was good before
  }
  // Only if stage 2 gets no answer: the same question once with GPIO 49 high. What answers is switched off while the pin is still up. Does not make stage 2 good.
  bool amplifiersWithPin(uint8_t (&id)[kAmps])
  {
    const Turn t(*this); for (uint8_t &v : id) v = 0;
    if (!t.mine || !fresh(2) || !below(2) || !buses() || !findCodec() || !pin49()) return false;
    if (codecDirty || afeDirty) return fail(Fault::Order, 2);
    raised(); bus.write(kPin49High, kPin49Bit); bus.delay(2);
    bool all = true;
    for (unsigned i = 0; i < kAmps; i++) { if (getAmp(i, 0x00, id[i]) && id[i] == kAmpId) { sawId(i); all = ampOff(i, 5) && all; } else all = false; }
    pinLow();
    return all || fail(Fault::AmpSilent, 0);
  }

  // Stage 3: domain, clocks, first AFE access, DL1 on a ring of zeros. withAdda: also the way to the codec, if the position stands still without it. Codec and pins are not touched
  bool frontEnd(Run &r, bool withAdda = false, uint32_t ms = 10000)
  {
    const Turn t(*this); r = Run{};
    if (!t.mine || !begin(3)) return false;
    return finish(3, ms >= 1000 && ms <= 60000 ? powerUp() && frontEndUp(withAdda, kGainTest, r) && play(r, ms, nullptr) && rateRight(r) : fail(Fault::Order, ms));
  }

  // Stage 4: the codec at -10 dB, amplifiers off. Good only after all rounds
  bool codec(Run &r, uint32_t rounds = kCodecRounds, uint32_t ms = 2000)
  {
    const Turn t(*this); r = Run{};
    if (!t.mine || !begin(4)) return false;
    bool ok = rounds >= 1 && rounds <= kCodecRounds && ms <= 10000 ? powerUp() && codecPins() && frontEndUp(true, kGainTest, r) : fail(Fault::Order, rounds);
    while (ok && r.rounds < rounds) { ok = codecUp(kCodecTest) && play(r, ms, nullptr) && codecDown(); if (ok) r.rounds++; }
    return finish(rounds < kCodecRounds ? 0 : 4, ok);
  }

  // Stage 5a: one amplifier, zeros, 2 s
  bool silent(unsigned amp, Run &r)
  {
    const Turn t(*this); r = Run{};
    if (!t.mine || !begin(5)) return false;
    if (amp >= kAmps) return finish(0, fail(Fault::Order, amp));
    silentGood &= uint8_t(~(1u << amp));
    const bool ok = finish(0, speakerUp(amp, 0, r) && play(r, 2000, nullptr));
    if (ok) silentGood |= uint8_t(1u << amp);
    return ok;
  }
  // Stage 5b: 1 kHz for 1 s on one side, one amplifier. step 0..9: kStepGain, kStepPeak; at most one above the last clean step of THIS amplifier on THIS side
  bool tone(unsigned amp, Side side, uint8_t step, Run &r)
  {
    const Turn t(*this); r = Run{};
    if (!t.mine || !begin(5)) return false;
    if (amp >= kAmps || !(silentGood >> amp & 1) || step >= kSteps || step > nextStep(amp, side)) return finish(0, fail(Fault::Order, step));
    Tone what{ side, kStepPeak[step], 0, 0, 0 };
    const bool ok = finish(0, speakerUp(amp, step, r) && play(r, 0, &what));
    uint8_t &open = next[amp][side == Side::Right];
    if (ok && step == open && open < kSteps - 1) open++;
    return ok;
  }

  // Stage 7, macOS's own sound: power, codec pins, DL1 on a ring of zeros. false: everything is off again, or off() has to be asked for it
  bool playStart(Run &r)
  {
    const Turn t(*this); r = Run{};
    if (!t.mine || !begin(5)) return false;
    if (!mayPlay()) return finish(0, fail(Fault::Order, 7));
    return (powerUp() && codecPins() && frontEndUp(true, kStepGain[kPlayStep], r)) || finish(0, false);
  }
  // Then the codec and all four amplifiers, one after the other. No time limit here: whoever plays watches the position, and calls lastCut() and ampsNow() when it stands still
  bool playLoud()
  {
    const Turn t(*this);
    if (!t.mine) return false;
    if (!__atomic_load_n(&dl1On, __ATOMIC_ACQUIRE) || mayBeOn || codecDirty) return fail(Fault::Order, 7);
    return (go() && codecUp(kPlayCodec) && ampsUp((1u << kAmps) - 1, false)) || finish(0, false);
  }
  // Every now and then while it plays: over-current, too hot, settings lost. false: off() at once
  bool playWell(Run &r)
  {
    const Turn t(*this);
    return t.mine && go() && ampsWell(r);
  }

  // "0". From any state, also twice, also as the first command after a restart that left the amplifiers on. True: everything is off and the amplifiers read back so.
  bool off()
  {
    const Turn t(*this);
    if (!t.mine) return false;
    first = Fault::None; firstAt = 0;
    raised();      // whoever did it, perhaps before a restart: the pin goes low
    buses();      // if it fails, the amplifiers can not be reached and wayOff() says so
    ampsOff();      // before the first question to the power chip: that one may keep us waiting
    const bool known = findCodec();
    return wayOff() && known;
  }

  // Frames from the start of the ring. For a timer: no lock, no word about a fault, and nothing is changed. Only while DL1 runs, which it does only behind an open gate.
  bool position(uint32_t &frame) const
  {
    uint32_t low = 0, high = 0, again = 0;
    auto look = [&](uint32_t reg, uint32_t &v) { if (!__atomic_load_n(&dl1On, __ATOMIC_ACQUIRE) || !powered() || !domainOn()) return false; v = bus.read(kAfe + reg); return true; };
    if (!look(kDl1NowHigh, high) || !look(kDl1Now, low) || !look(kDl1NowHigh, again)) return false;
    if (high != again && !look(kDl1Now, low)) return false;
    return frameOf(again, low, frame);
  }

private:
  struct Turn {
    Hw &h; const bool mine;
    explicit Turn(Hw &hw) : h(hw), mine(!__atomic_exchange_n(&hw.busy, true, __ATOMIC_ACQUIRE)) { if (!mine) __atomic_fetch_add(&h.turnedAway, 1, __ATOMIC_RELAXED); }
    ~Turn() { if (mine) __atomic_store_n(&h.busy, false, __ATOMIC_RELEASE); }
    Turn(const Turn &) = delete; Turn &operator=(const Turn &) = delete;
  };
  struct Tone { Side side; int32_t peak; uint64_t made, written, cleared; };      // made: frames of the tone; written, cleared: up to where in the ring, counted from the start
  static constexpr uint32_t kToneFrames = 48000, kFadeFrames = 2400;

  bool fail(Fault f, uint32_t at)
  {
    if (first == Fault::None) { first = f; firstAt = at; bus.note("speakers: %s (%#x)", name(f), at); }
    return false;
  }
  void raised() { __atomic_store_n(&pinUp, true, __ATOMIC_RELEASE); }      // before the write: lastCut() may come right after it
  // Every step towards "on" asks this
  bool go()
  {
    if (__atomic_load_n(&cut, __ATOMIC_ACQUIRE)) return fail(Fault::TimeLimit, 0);
    if (__atomic_load_n(&stopWanted, __ATOMIC_ACQUIRE)) return fail(Fault::Stopped, 0);
    return true;
  }
  bool rest(uint32_t us) { if (us) bus.delay(us); return go(); }

  // ---- stages and their frame ----
  bool below(unsigned stage) { for (unsigned i = 1; i < stage; i++) if (!(good >> i & 1)) return fail(Fault::Order, stage); return true; }
  bool fresh(unsigned stage)      // a new command: its outcome shall not name the fault of an earlier one
  {
    first = Fault::None; firstAt = 0;
    __atomic_store_n(&cut, false, __ATOMIC_RELEASE);
    if (stage <= 4) good &= ~(1u << stage);
    return go();
  }
  // The power chip may keep its values over a restart: once since this start, look whether the codec was left on
  bool findCodec()
  {
    if (codecKnown) return true;
    const int32_t out = bus.pmicRead(0x2408), gain = bus.pmicRead(0x248c);
    if (out < 0 || gain < 0) return fail(Fault::Pmic, 0x2408);
    if (out & 0x0fff) {
      codecDirty = true;
      const uint8_t index = uint8_t(gain & 0x1f);
      gainIndex = index < kCodecMost ? kCodecMost : index > kCodecTest ? kCodecTest : index;
      bus.note("speakers: the codec was left on (%#x, gain %#x): it goes off now", uint32_t(out), uint32_t(gain));
    }
    codecKnown = true; return true;
  }
  bool begin(unsigned stage)
  {
    if (!fresh(stage) || !below(stage) || (stage >= 3 && !ring && !fail(Fault::Ring, 0))) {
      if (mayBeOn && busesUp && buses()) ampsOff();      // refused, but an amplifier that did not go off earlier does not wait for the next good command
      return false;
    }
    return buses() && ampsOff() && findCodec() && ((!codecDirty && !afeDirty) || wayOff());      // the last: what an earlier command could not switch off
  }
  bool finish(unsigned stage, bool worked)
  {
    bool down = wayOff();
    if (__atomic_load_n(&cut, __ATOMIC_ACQUIRE)) down = fail(Fault::TimeLimit, 0);      // the watch thread had to act: not a good test, whatever else went well
    if (worked && down && stage) good |= 1u << stage;
    return worked && down;
  }

  // The only way down. An amplifier that is not confirmed off keeps the codec running, on zeros and with the AFE's gain at 0: a codec that goes off under
  // a live amplifier is a loud pop. off() tries again.
  bool wayOff()
  {
    const bool amps = ampsOff();
    if (mayBeOn && codecDirty) {
      setAfe(kGainReg, 0); if (afeDirty) clearRing();
      return fail(Fault::AmpStuckOn, mayBeOn);
    }
    const bool codecOk = !codecDirty || codecDown();
    const bool afeOk = !afeDirty || frontEndDown();
    return amps && codecOk && afeOk;
  }

  // ---- i2c and amplifiers ----
  bool i2cClocks()
  {
    if (bus.read(kI2c1Gate) & kI2c1GateBit) return fail(Fault::I2cClock, kI2c1Gate);
    if (bus.read(kI2c6Gate) & kI2c6GateBit) return fail(Fault::I2cClock, kI2c6Gate);
    return true;
  }
  bool mode1(uint32_t reg, uint32_t mask, uint32_t want)      // only fields that differ are changed
  {
    const uint32_t is = bus.read(reg);
    if ((is & mask) == want) return true;
    bus.write(reg, (is & ~mask) | want);
    bus.note("speakers: pins at %#x: %#x, now %#x", reg, is, bus.read(reg));
    return (bus.read(reg) & mask) == want || fail(Fault::Pins, reg);
  }
  bool buses()
  {
    if (!i2cClocks()) return false;      // each time: an access to a controller without its clock is an access too many
    if (busesUp) return true;
    if (!mode1(kPinsI2c1, kPinsI2c1Mask, kPinsI2c1On) || !mode1(kPinsI2c6, kPinsI2c6Mask, kPinsI2c6On)) return false;
    if (!bus.i2cSetUp(1)) return fail(Fault::I2cSetUp, 1);
    if (!bus.i2cSetUp(6)) return fail(Fault::I2cSetUp, 6);
    busesUp = true; return true;
  }
  bool reachable(unsigned i) { return busesUp && !(kPlace[i].controller == 1 ? bus.read(kI2c1Gate) & kI2c1GateBit : bus.read(kI2c6Gate) & kI2c6GateBit); }      // never a controller without its clock
  bool getAmp(unsigned i, uint8_t reg, uint8_t &v)
  {
    if (i >= kAmps || !reachable(i)) return false;
    bus.i2cLock(); const int rc = bus.i2c(kPlace[i].controller, kPlace[i].address, &reg, 1, &v, 1); bus.i2cUnlock();
    return rc == 0;
  }
  // What an amplifier may be told: the Music table, its two quieter values, off, soft reset. Above all not 08 = 09 (limiter off) and nothing of the Receiver table's own
  static constexpr bool ampMay(uint8_t reg, uint8_t v)
  {
    if ((reg == 0x01 && v == 0x00) || (reg == 0x00 && v == 0xaa) || (reg == 0x06 && v <= 0x0f) || (reg == 0x08 && v <= 0x07)) return true;      // 06 and 08: the range tried in step 21; 09 in 08 would switch the limiter off
    for (const AmpRow &r : kMusic) if (r.reg == reg && r.value == v) return true;
    return false;
  }
  bool setAmp(unsigned i, uint8_t reg, uint8_t v)      // one try
  {
    if (i >= kAmps || !ampMay(reg, v) || !reachable(i) || !(__atomic_load_n(&idSeen, __ATOMIC_ACQUIRE) >> i & 1)) return false;
    const uint8_t b[2] = { reg, v };
    bus.i2cLock();      // the question and the write in one hold: after ampsNow() has set cut, and after stop(), only "off" passes
    const bool allowed = (reg == 0x01 && !v) || (!__atomic_load_n(&cut, __ATOMIC_ACQUIRE) && !__atomic_load_n(&stopWanted, __ATOMIC_ACQUIRE));
    const int rc = allowed ? bus.i2c(kPlace[i].controller, kPlace[i].address, b, 2, nullptr, 0) : -1;
    bus.i2cUnlock();
    return rc == 0;
  }
  void sawId(unsigned i) { __atomic_fetch_or(&idSeen, uint8_t(1u << i), __ATOMIC_ACQ_REL); }
  bool ampOff(unsigned i, unsigned tries)
  {
    for (unsigned n = 0; n < tries; n++) {
      if (n) bus.delay(2000);
      uint8_t v = 0;
      if (!(idSeen >> i & 1)) {
        if (!getAmp(i, 0x00, v)) continue;
        if (v != kAmpId) { fail(Fault::AmpId, i << 8 | v); continue; }
        sawId(i);
      }
      if (!setAmp(i, 0x01, 0x00) || !getAmp(i, 0x01, v)) continue;
      if (v) { mayBeOn |= uint8_t(1u << i); continue; }
      mayBeOn &= uint8_t(~(1u << i)); return true;
    }
    return false;
  }
  void pinLow() { if (pinUp) { bus.write(kPin49Low, kPin49Bit); __atomic_store_n(&pinUp, false, __ATOMIC_RELEASE); } }
  bool ampsOff()      // first one try on each, so that a dead one does not keep the others waiting
  {
    pinLow();
    unsigned left = 0;
    for (unsigned i = 0; i < kAmps; i++) if (!ampOff(i, 1)) left |= 1u << i;
    for (unsigned i = 0; i < kAmps; i++) if (left >> i & 1) { bus.delay(2000); if (ampOff(i, 4)) left &= ~(1u << i); }
    if (!mayBeOn) disarm();
    return !left || fail(Fault::AmpSilent, left);
  }
  void arm() { if (!armedAt) { const uint64_t t = bus.now(); __atomic_store_n(&armedAt, t ? t : 1, __ATOMIC_RELEASE); } }
  void disarm() { __atomic_store_n(&armedAt, uint64_t(0), __ATOMIC_RELEASE); }

  bool idsNow(Answers &a)      // each amplifier: 25 times the right id, and off
  {
    a.reads = 25;
    for (unsigned n = 0; n < a.reads; n++) for (unsigned i = 0; i < kAmps; i++) { uint8_t v = 0; if (!go()) return false; if (!getAmp(i, 0x00, v) || v != kAmpId) a.wrong[i]++; else a.id[i] = v; }
    for (unsigned i = 0; i < kAmps; i++) if (a.wrong[i]) return fail(a.id[i] ? Fault::AmpId : Fault::AmpSilent, 1u << i); else sawId(i);
    lowPower = true;      // the tablet's own amplifiers are known since 30 Dec 2026
    return ampsOff() && go();
  }
  bool amplifiersNow(Answers &a)
  {
    for (; a.reads < 100; a.reads++) for (unsigned i = 0; i < kAmps; i++) { if (!getAmp(i, 0x00, a.id[i]) || a.id[i] != kAmpId) a.wrong[i]++; if (!go()) return false; }
    for (unsigned i = 0; i < kAmps; i++) if (a.wrong[i]) return fail(Fault::AmpId, i << 8 | a.id[i]);
    a.known = true;
    for (unsigned i = 0; i < kAmps; i++) {
      if (!go()) return false;
      arm(); mayBeOn |= uint8_t(1u << i);
      bool ok = setAmp(i, 0x00, 0xaa);
      bus.delay(2000);
      for (uint8_t r = 1; ok && r <= 10; r++) { ok = getAmp(i, r, a.value[i][r - 1]); a.known = a.known && a.value[i][r - 1] == kAmpDefaults[r - 1]; }
      ok = ok && getAmp(i, 0x59, a.status[i]) && getAmp(i, 0x67, a.lost[i]);
      if (!ampOff(i, 5) || !ok) return fail(Fault::AmpSilent, 1u << i);
    }
    disarm();
    lowPower = a.known;
    return go();
  }

  bool pin49()      // GPIO mode and an output, as the board's pin table has it; else left alone
  {
    if (bus.read(kPin49Mode) & kPin49ModeMask) return fail(Fault::Pins, kPin49Mode);
    return bus.read(kPin49Direction) & kPin49Bit || fail(Fault::Pins, kPin49Direction);
  }
  uint8_t wanted(const AmpRow &r) const { return !lowPower ? r.value : r.reg == 0x06 ? kSlowLeast : r.reg == 0x08 ? 0 : r.value; }      // the amplifier's own limits at their lowest, if stage 2 knew the chip
  bool ampPut(unsigned i, uint8_t reg, uint8_t v)
  {
    for (unsigned n = 0; n < 5; n++) { if (n) bus.delay(2000); if (!go()) return false; if (setAmp(i, reg, v)) return true; }
    if (!go()) return false;
    return fail(Fault::AmpWrite, i << 16 | uint32_t(reg) << 8 | v);
  }
  bool limitersNow(Limiters &l)
  {
    for (unsigned i = 0; i < kAmps; i++) {
      if (!ampOff(i, 5)) return fail(Fault::AmpSilent, 1u << i);
      if (!getAmp(i, 0x06, l.first[i][0]) || !getAmp(i, 0x08, l.first[i][1])) return fail(Fault::AmpSilent, 1u << i);
      for (uint8_t v = 0; v <= 0x0f; v++) if (!ampPut(i, 0x06, v) || !getAmp(i, 0x06, l.slow[i][v])) return fail(Fault::AmpSilent, 1u << i);
      for (uint8_t v = 0; v <= 0x07; v++) if (!ampPut(i, 0x08, v) || !getAmp(i, 0x08, l.fast[i][v])) return fail(Fault::AmpSilent, 1u << i);
      if (!ampPut(i, 0x08, 0x00) || !ampPut(i, 0x06, kSlowLeast)) return false;
    }
    return go();
  }
  void dump(unsigned i) { seen.amp = uint8_t(i); seen.count = 0; for (uint8_t r = 0; r < sizeof(seen.value); r++) { if (r > 0x0a && r < 0x59) continue; if (!getAmp(i, r, seen.value[r])) return; seen.count++; } }
  bool ampsUp(unsigned mask, bool timed = true)      // timed: a test, which watch() ends
  {
#ifdef T30_AUDIO_NO_AMP_TABLE
    return fail(Fault::Order, mask);
#endif
    if (mayBeOn || !codecReady || !pin49()) return fail(Fault::Order, mask);
    if (timed) arm();
    raised();
    bus.write(kPin49Low, kPin49Bit); bus.delay(2); bus.write(kPin49High, kPin49Bit); bus.delay(2);
    if (!(bus.read(kPin49Out) & kPin49Bit)) return fail(Fault::Pins, kPin49Out);
    for (unsigned i = 0; i < kAmps; i++) if (mask >> i & 1) {
      if (!ampPut(i, 0x01, 0x00)) return false;
      for (const AmpRow &r : kMusic) {
        if (r.reg == 0x01) mayBeOn |= uint8_t(1u << i);      // before the write: one that reports a failure may have arrived
        if (!ampPut(i, r.reg, wanted(r))) return false;
      }
      bus.delay(2000);
      for (const AmpRow &r : kMusic) {
        bool last = true; for (const AmpRow *n = &r + 1; n < kMusic + sizeof(kMusic) / sizeof(*kMusic); n++) last = last && n->reg != r.reg;      // 02 is written more than once
        if (!last || (r.reg != 0x01 && r.reg != 0x02 && r.reg != 0x05 && r.reg != 0x06 && r.reg != 0x08 && r.reg != 0x67)) continue;
        uint8_t v = 0;
        if (!getAmp(i, r.reg, v)) return fail(Fault::AmpSilent, 1u << i);
        if (v != wanted(r)) { fail(Fault::AmpReadback, i << 16 | uint32_t(r.reg) << 8 | v); dump(i); return false; }
      }
    }
    return go();
  }
  // While it plays: settings lost (67 = 04), over-current (59 bit 5), too hot (bit 6 = 0), pump short (bit 0)
  bool ampsWell(Run &r)
  {
    for (unsigned i = 0; i < kAmps; i++) if (mayBeOn >> i & 1) {
      uint8_t lost = 0, on = 0;
      if (!getAmp(i, 0x67, lost) || !getAmp(i, 0x01, on) || !getAmp(i, 0x59, r.ampStatus)) return fail(Fault::AmpSilent, 1u << i);
      if (lost != 0x03 || on != 0x07) return fail(Fault::AmpState, i << 16 | uint32_t(lost) << 8 | on);
      if ((r.ampStatus & 0x61) != 0x40) return fail(Fault::AmpState, i << 16 | 0x5900u | r.ampStatus);
    }
    return true;
  }

  // ---- power and the AFE ----
  bool domainOn() const { return bus.read(kStatus) & bus.read(kStatus2) & kAudioBit; }
  // THE ONLY TWO WAYS to the AFE, besides openGate(), position() and lastCut(), which ask the same questions. An access without power or clock freezes the tablet for good.
  bool open()
  {
    if (!powered()) return false;
    return domainOn() || lost(Fault::PowerLost, kStatus);
  }
  bool lost(Fault f, uint32_t at)
  {
    __atomic_store_n(&dl1On, false, __ATOMIC_RELEASE); __atomic_store_n(&power, false, __ATOMIC_RELEASE);
    return fail(f, at);
  }
  // The very first access: only the word that holds the AFE's own clock gate, whose block answers behind a shut gate too. `power` is set when the gate has been READ as open,
  // so nobody, on no thread and in no later command, gets at another register before that.
  bool openGate()
  {
    auto mine = [&] { return domainOn() || fail(Fault::PowerLost, kStatus); };
    if (!mine()) return false;
    const uint32_t before = bus.read(kAfe + kTop);
    if (!mine()) return false;
    bus.write(kAfe + kTop, before & ~4u);
    if (!mine()) return false;
    const uint32_t top = bus.read(kAfe + kTop);
    bus.note("speakers: the AFE answers, first word %#x, then %#x", before, top);
    if (top & 4) return fail(Fault::AfeReadback, kTop);
    __atomic_store_n(&power, true, __ATOMIC_RELEASE); return true;
  }
  bool afe(uint32_t reg, uint32_t &v) { if (!open()) return false; v = bus.read(kAfe + reg); return true; }
  bool setAfe(uint32_t reg, uint32_t v) { if (!open()) return false; bus.write(kAfe + reg, v); return true; }
  bool changeAfe(const AfeRow &r)
  {
    uint32_t v = 0;
    if (r.mask != ~0u && !afe(r.reg, v)) return false;
    return setAfe(r.reg, (v & ~r.mask) | r.value);
  }
  template <size_t n> bool rows(const AfeRow (&t)[n]) { for (const AfeRow &r : t) if (!go() || !changeAfe(r)) return false; return true; }

  template <class Done> bool until(Done done) { for (uint64_t from = bus.now(); !done();) { if (bus.now() - from > 1000000) return false; bus.delay(10); } return true; }
  bool powerUp()
  {
    if (powered() && open()) return true;
    if (!go()) return false;
    first = Fault::None; firstAt = 0;      // a domain that went off earlier is no fault of this start
    if (!(bus.read(kSpmKey) & 1)) return fail(Fault::Clock, kSpmKey);
    bus.write(kBusMuxClear, kBusMuxBits); bus.write(kClockUpdate, 2);
    bus.write(kAudioMuxClear, kAudioMuxBits); bus.write(kClockUpdate, 1);
    if (bus.read(kBusMux) & kBusMuxBits) return fail(Fault::Clock, kBusMux);
    if (bus.read(kAudioMux) & kAudioMuxBits) return fail(Fault::Clock, kAudioMux);
    auto domain = [&](uint32_t mask, uint32_t v) { bus.write(kDomain, (bus.read(kDomain) & ~mask) | v); };
    domain(4, 4); domain(8, 8);
    if (!until([&] { return domainOn(); })) return fail(Fault::Domain, kStatus);
    bus.delay(100);
    domain(0x10, 0); domain(2, 0); domain(1, 1);
    bus.write(kGate26Clear, kGate26Bit); bus.write(kGateClear, kGateBit);
    if (bus.read(kGate26State) & kGate26Bit) return fail(Fault::Clock, kGate26State);
    if (bus.read(kGateState) & kGateBit) return fail(Fault::Clock, kGateState);
    domain(0x100, 0);
    if (!until([&] { return !(bus.read(kDomain) & 0x1000); })) return fail(Fault::Domain, kDomain);
    bus.write(kProtectClear, kProtectBit);
    if (!until([&] { return !(bus.read(kProtectState) & kProtectBit); })) return fail(Fault::Domain, kProtectState);
    if (!domainOn() || (bus.read(kDomain) & 0x111f) != 0xd) return fail(Fault::Domain, kDomain);
    if (!go()) return false;
    bus.note("speakers: audio domain on (%#x), clocks on; the first access to the AFE follows", bus.read(kDomain));      // the last line of a log that ends here names the reason
    bus.delay(20000);
    return openGate();
  }
  bool codecPins() { return go() && mode1(kPinsCodec, kPinsCodecMask, kPinsCodecOn); }

  void clearRing() { for (uint32_t i = 0; i < kRingFrames; i++) bus.ringWrite(i, 0); }
  bool same(uint32_t reg, uint32_t want, uint32_t mask = ~0u) { uint32_t v = 0; if (!afe(reg, v)) return false; return (v & mask) == want || fail(Fault::AfeReadback, reg); }
  bool frontEndUp(bool adda, uint32_t gain, Run &r)
  {
    if (!ring || afeDirty) return fail(Fault::Ring, 0);
    if (gain > kGainMost) gain = kGainMost;
    clearRing();
    withDownlink = adda; dl1Since = 0;
    if (!go() || !changeAfe({ kTop, 4, 0 })) return false;
    uint32_t top = 0;
    if (!afe(kTop, top)) return false;
    if (top & 4) return lost(Fault::AfeReadback, kTop);      // shut again: nothing else may be touched, now or by the next command
    __atomic_store_n(&afeDirty, true, __ATOMIC_RELEASE);
    bus.write(kPeriDcm, bus.read(kPeriDcm) | kPeriDcmBit);
    if (!rows(kAfeStart) || !same(kAfeOn, 1, 1) || !afe(kIrqMask, r.irqMask)) return false;
    if (adda && (!rows(kAddaPrepare) || !setAfe(kGainReg, gain << 16) || !same(kGainReg, gain << 16) || !rows(kAddaNoise) || !same(kDownlink, 0x83001802))) return false;      // the gain before the downlink: it also limits a wrong sample format
    const uint64_t last = ring + kRingBytes - 1;
    if (!go() || !setAfe(kAgentClear, kDl1Bit) || !setAfe(kDl1Base, uint32_t(ring)) || !setAfe(kDl1End, uint32_t(last)) || !setAfe(kDl1BaseHigh, uint32_t(ring >> 32)) || !setAfe(kDl1EndHigh, uint32_t(last >> 32))) return false;
    if (!rows(kDl1Format)) return false;
    if (!same(kDl1Base, uint32_t(ring)) || !same(kDl1End, uint32_t(last)) || !same(kDl1BaseHigh, uint32_t(ring >> 32), 3) || !same(kDl1EndHigh, uint32_t(last >> 32), 3) || !same(kDl1Con, 0x0a303000, 0x0ff03113)) return false;      // DL1 on other memory would be noise
    if (adda && (!rows(kAddaOn) || !same(kTop, 0, 0x06000004) || !same(kAdda, 1, 1) || !same(kGainReg, gain << 16) || !changeAfe({ kDownlink, 1, 1 }) || !same(kDownlink, 0x83001803))) return false;
    if (!go()) return false;
    dl1Since = bus.now(); total = 0; lastFrame = 0; movedAt = dl1Since;
    if (!setAfe(kAgentSet, kDl1Bit)) return false;
    __atomic_store_n(&dl1On, true, __ATOMIC_RELEASE);
    uint32_t frame = 0; r.first = where(frame) ? int32_t(frame) : -1;
    for (unsigned n = 0; n < kStallUs / 1000; n++) {      // the codec only follows once DL1 really reads
      uint32_t then = 0; const bool was = where(frame);
      if (!rest(1000)) return false;
      if (was && where(then) && then != frame) return true;
      if (!powered()) return false;
    }
    return fail(Fault::Position, frame);
  }
  bool frontEndDown()
  {
    __atomic_store_n(&dl1On, false, __ATOMIC_RELEASE);      // the timer looks no more
    const bool ok = frontEndStop();
    if (ok || !powered()) __atomic_store_n(&afeDirty, false, __ATOMIC_RELEASE);      // without power there is nothing left to stop
    return ok;
  }
  bool frontEndStop()
  {
    if (!open()) return fail(Fault::PowerLost, kStatus);
    uint32_t agent = kDl1Bit;
    for (unsigned n = 0; n < 3 && agent & kDl1Bit; n++) if (!setAfe(kAgentClear, kDl1Bit) || !afe(kAgent, agent)) return false;
    if (agent & kDl1Bit) return fail(Fault::AfeStuck, kAgent);      // the AFE stays on: it would stop in the middle of a transfer
    bool ok = true;
    if (withDownlink) ok = changeAfe({ kDownlink, 1, 0 }) && same(kDownlink, 0, 1) && changeAfe({ kAdda, 1, 0 });
    bus.delay(125);
    ok = changeAfe({ kAfeOn, 1, 0 }) && ok;
    uint32_t v = 1;
    if (!ok || !until([&] { return !afe(kAfeState, v) || !(v & 1); }) || v & 1) return fail(Fault::AfeStuck, kAfeState);
    uint32_t a = 0, b = 0;
    if (dl1Since && where(a)) { bus.delay(1000); if (where(b) && a != b) return fail(Fault::AfeStuck, kDl1Now); }
    clearRing();
    return true;
  }

  // ---- codec ----
  // Up: a row that fails or does not stick ends it. Down: three tries a row, then on with the next one; after three lost rows one try each (a dead wrapper costs 20 ms a try).
  // 0xdc and 0xda clear and set bits of 0xd8: nothing to read back there.
  // 0x2488 (ZCD_CON0) has bits 6:0 only: the vendor also writes 10:7, which belong to an older chip (here they are 0x241e's), and never reads them back.
  static constexpr uint32_t readable(uint16_t reg) { return reg == 0x2488 ? 0x007f : 0xffff; }
  bool rowNow(const Row &r)
  {
    if (r.reg == 0x248c && ((r.value & 0x1f) < kCodecMost || (r.value & 0x1f) > kCodecTest || (r.value >> 7 & 0x1f) < kCodecMost || (r.value >> 7 & 0x1f) > kCodecTest || r.value & 0xf060)) return fail(Fault::Order, r.value);
    if (!bus.pmicUpdate(r.reg, r.mask, r.value)) { rowFault = Fault::Pmic; return false; }
    if (r.waitUs) bus.delay(r.waitUs);
    if (r.reg == 0xda || r.reg == 0xdc) return true;
    const int32_t is = bus.pmicRead(r.reg);
    const uint32_t bits = r.mask & readable(r.reg);
    if (is >= 0 && (uint32_t(is) & bits) == (r.value & bits)) return true;
    if (!lostAt.reg) lostAt = { r.reg, r.mask, r.value, is };
    rowFault = is < 0 ? Fault::Pmic : Fault::PmicReadback; return false;
  }
  bool up(const Row &r) { return go() && (rowNow(r) || fail(rowFault, r.reg)); }
  void down(const Row &r)
  {
    for (unsigned n = lostRows < 3 ? 3 : 1; n; n--) if (rowNow(r)) return;
    lostRows++; fail(rowFault, r.reg);
  }
  template <size_t n> bool up(const Row (&t)[n]) { for (const Row &r : t) if (!up(r)) return false; return true; }
  template <size_t n> void down(const Row (&t)[n]) { for (const Row &r : t) down(r); }
  static constexpr Row pull(unsigned n) { return { 0x2410, 0x0007, uint16_t(n), 600 }; }
  static constexpr Row strengthL(unsigned n) { return { 0x240a, 0x0700, uint16_t(n << 8), 0 }; }
  static constexpr Row strengthR(unsigned n) { return { 0x240a, 0x3800, uint16_t(n << 11), 100 }; }
  static constexpr Row loop(unsigned n) { return { 0x241a, 0xf000, uint16_t(n << 12), 100 }; }
  static constexpr Row gainRow(unsigned index) { return { 0x248c, 0x0f9f, uint16_t(index << 7 | index), 200 }; }

  bool codecUp(uint8_t index)      // index: where the gain ends. The stages only know kCodecTest
  {
    if (mayBeOn || !afeDirty || !withDownlink || !dl1Since) return fail(Fault::Order, index);
    if (index < kCodecMost) index = kCodecMost;
    codecDirty = true; codecReady = false;
    if (!onceDone) { if (!up(kCodecOnce)) return false; onceDone = true; }
    if (!up(kCodecUp1)) return false;
    for (unsigned n = 0; n <= 6; n++) if (!up(pull(n))) return false;
    if (!up(kCodecUp2)) return false;
    for (unsigned n = 0; n <= 7; n++) if (!up(strengthL(n)) || !up(strengthR(n))) return false;
    for (unsigned n = 0; n <= 15; n++) if (!up(loop(n))) return false;
    if (!up(Row{ 0x240a, 0xffff, 0x3fcf, 0 })) return false;
    for (unsigned n = kCodecTest; n >= index; n--) { gainIndex = uint8_t(n); if (!up(gainRow(n))) return false; }
    if (!up(kCodecUp3)) return false;
    for (unsigned n = 6; n >= 1; n--) if (!up(pull(n))) return false;
    // the two words that decide what is heard, once more at the end
    const int32_t out = bus.pmicRead(0x2408), path = bus.pmicRead(0x2290);
    if (out < 0 || path < 0) return fail(Fault::Pmic, 0x2408);
    if (out != 0x3aff || path & 1) return fail(Fault::PmicReadback, out != 0x3aff ? 0x2408 : 0x2290);
    codecReady = true; return true;
  }
  bool codecDown()
  {
    if (mayBeOn) return fail(Fault::AmpStuckOn, mayBeOn);
    codecReady = false; lostRows = 0;
    for (unsigned n = 0; n <= 6; n++) down(pull(n));
    down(kCodecDown1);
    for (unsigned n = gainIndex; n <= kCodecTest; n++) down(gainRow(n));      // from the present index, so the gain never rises here
    gainIndex = kCodecTest;
    down(Row{ 0x240a, 0xffff, 0x3fff, 0 });
    for (unsigned n = 16; n--;) down(loop(n));
    for (unsigned n = 8; n--;) { down(strengthL(n)); down(strengthR(n)); }
    down(kCodecDown2);
    for (unsigned n = 6; n >= 1; n--) down(pull(n));
    down(kCodecDown3);
    if (lostRows) return fail(Fault::OffFailed, lostRows);      // codecDirty stays: off() goes through all rows again
    codecDirty = false; return true;
  }

  bool speakerUp(unsigned amp, uint8_t step, Run &r) { return powerUp() && codecPins() && frontEndUp(true, kStepGain[step], r) && codecUp(kCodecTest) && ampsUp(1u << amp); }

  // ---- the ring while it runs ----
  bool frameOf(uint32_t high, uint32_t low, uint32_t &frame) const
  {
    const uint64_t at = (uint64_t(high & 3) << 32 | low) - ring;
    if (at >= kRingBytes) return false;
    frame = uint32_t(at & ~15ull) / 4; return true;
  }
  bool where(uint32_t &frame)      // as position(), for the command that is at work: also after DL1 was told to stop, and a lost domain is a fault
  {
    uint32_t low = 0, high = 0, again = 0;
    if (!afe(kDl1NowHigh, high) || !afe(kDl1Now, low) || !afe(kDl1NowHigh, again)) return false;
    if (high != again && !afe(kDl1Now, low)) return false;
    return frameOf(again, low, frame);
  }
  // The only way into ring 2, except for zeros
  void put(uint64_t at, int32_t l, int32_t r, int32_t peak)
  {
    if (peak > kPeakMost) peak = kPeakMost;
    auto limit = [&](int32_t v) { return v > peak ? peak : v < -peak ? -peak : v; };
    bus.ringWrite(uint32_t(at % kRingFrames), uint32_t(uint16_t(limit(l))) | uint32_t(uint16_t(limit(r))) << 16);
  }
  // Zeros behind the position, then sound up to 20 ms ahead of it: never more than kLeadFrames frames of sound in the ring
  void feed(Tone &t, Run &r)
  {
    for (; t.cleared < total && t.cleared < t.written; t.cleared++) bus.ringWrite(uint32_t(t.cleared % kRingFrames), 0);
    if (t.cleared < total) t.cleared = total;
    if (t.made >= kToneFrames) return;
    if (t.written < total) { if (t.made) r.late++; t.written = total + kStartFrames; }
    for (; t.written < total + kLeadFrames && t.made < kToneFrames; t.written++, t.made++) {
      const uint64_t left = kToneFrames - 1 - t.made, edge = t.made < left ? t.made : left;
      const int32_t fade = edge < kFadeFrames ? int32_t(edge) : int32_t(kFadeFrames), v = int32_t(kSine[t.made % 48]) * t.peak / 32767 * fade / int32_t(kFadeFrames);
      put(t.written, t.side == Side::Left ? v : 0, t.side == Side::Right ? v : 0, t.peak);
    }
  }
  bool follow()      // adds what was played since the last look to total
  {
    uint32_t frame = 0; const uint64_t t = bus.now();
    if (where(frame)) {
      const uint32_t moved = (frame + kRingFrames - lastFrame) % kRingFrames;
      if (moved > kRingFrames / 2) return fail(Fault::Position, frame);
      if (moved) { total += moved; lastFrame = frame; movedAt = t; }
    } else if (!powered()) return false;
    return t - movedAt <= kStallUs || fail(Fault::Position, frame);
  }
  bool play(Run &r, uint32_t ms, Tone *tone)      // for ms, or to the end of the tone and 50 ms of zeros after it
  {
    const uint64_t from = bus.now(), limit = tone ? 2000000 : uint64_t(ms) * 1000;
    uint64_t checked = from, end = 0;
    if (tone) { if (!follow()) return false; tone->cleared = total; }      // the ring is all zeros up to here
    for (;;) {
      if (!go() || !follow()) return false;
      const uint64_t t = bus.now();
      if (dl1Since && t > dl1Since) {
        r.frames = total; r.us = t - dl1Since;
        const int64_t ahead = int64_t(total) - int64_t(r.us * 48 / 1000);
        if (ahead > r.early) r.early = int32_t(ahead);
        if (!r.fromUs && r.us >= 100000) { r.fromUs = r.us; r.fromFrames = r.frames; }
      }
      if (tone) {
        feed(*tone, r);
        if (tone->made >= kToneFrames && !end) end = tone->written + kFadeFrames;
        if (end && total >= end) return go();
        if (t - from > limit) return fail(Fault::Position, uint32_t(total));
      } else if (t - from >= limit) return go();
      if (mayBeOn && t - checked >= 250000) { checked = t; if (!ampsWell(r)) return false; }
      bus.delay(kTickUs);
    }
  }
  bool rateRight(Run &r)
  {
    r.rate = r.fromUs && r.us > r.fromUs ? uint32_t((r.frames - r.fromFrames) * 1000000 / (r.us - r.fromUs)) : 0;
    return (r.rate >= kRate - 96 && r.rate <= kRate + 96) || fail(Fault::Rate, r.rate);
  }

  Bus &bus;
  uint64_t ring = 0, armedAt = 0, dl1Since = 0, movedAt = 0, total = 0;
  uint32_t firstAt = 0, turnedAway = 0, cutCount = 0, lastFrame = 0, lostRows = 0, good = 0;
  Fault first = Fault::None, rowFault = Fault::None;
  Lost lostAt = {};
  Dump seen = {};
  bool checked = false;      // check() was good
  uint8_t mayBeOn = 0xf, idSeen = 0, silentGood = 0, next[kAmps][2] = {}, gainIndex = kCodecTest;      // mayBeOn: bit per amplifier, all of them until read back once: a restart may not cut their supply
  bool busy = false, stopWanted = false, cut = false, power = false, busesUp = false, pinUp = false, lowPower = false;
  bool afeDirty = false, withDownlink = false, codecDirty = false, codecReady = false, codecKnown = false, onceDone = false, dl1On = false;
};
}
#endif
