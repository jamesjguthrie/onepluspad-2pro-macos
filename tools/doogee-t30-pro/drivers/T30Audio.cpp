// SPDX-License-Identifier: BSD-2-Clause-Patent
// The speakers: the shell around T30AudioModel.h (time and samples), T30AudioDevice.cpp (macOS's side) and the sound hardware (power, clocks, AFE, codec, amplifiers).
// work/audio/STUDY.md is the plan. NOTHING happens at boot: no register is touched and macOS sees no device until root writes
//   kern.t30_audio = 0    all amplifiers off, everything stopped, the device taken away. From any state; ends a command that is at work
//                    1-4  the hardware's own steps (STUDY.md section 7, stages 1 to 4). Each needs a good one before it since the start. 1 only reads
//                    20   as 2, only the ids and with GPIO 49 high: if 2 got no answer. Does not open the way to 3
//                    21   after 2, silent, all off: which values the amplifiers' two power limiters take. Changes nothing for the others
//                    30   as 3, and the way to the codec with it: if the position stood still in 3
//                    5AST stage 5, one amplifier for up to 2 s. A: amplifier 0-3. S: 0 silence, 1 a tone on the left, 2 on the right. T: loudness 0-9, at most one above the
//                         last good one of this amplifier and side; 0 with silence. So 5200 = the third amplifier with silence, 5213 = its left tone, loudness 3
//                    60   macOS gets the output "Speaker". It is silent: a timer moves its clock, no sound hardware is used
//                    61   as 60, and coreaudiod may open it whatever its sandbox says. Only if the text after a 60 shows opens "asked" but none "let in"
//                    71 72 73  as 7, louder: at most -20, -10, -2 dBFS instead of -30 (kLevels). Each only after the one before has sounded clean since the start
//                    70   the daily start: a silent check of about 3 s, then as 73 at once, without the steps and tones. If the check is not good, no sound
//                    7    as 60, with sound, once every amplifier has been as loud as this may be, on one of its sides (T30AudioHw.h, kPlayStep). The amplifiers are on only while somebody plays, and kIdleSeconds longer
//   reading it: 0 nothing done yet, 1 the last command was good, -1 it was not
//   kern.t30_audio_state  the last command's outcome, and what the output does now
// The steps and 7 are refused (ENXIO) in a driver that is built without the hardware's part (struct Hardware below).
// A headphone plug is NOT noticed yet (work/audio/socket/jack.txt), and headphones hear all that the speakers get: somebody looks at the socket before every 5 and 7.
//   t30-audio=0   boot argument: this driver stays out completely
//
// Who runs where:
//   timer     every 5 ms while somebody plays (tick): reads the position, moves the samples, writes the time stamps. Never the PMIC, never i2c
//   watchdog  while sound may be in ring 2 (watch): no tick for 100 ms cuts the sound without waiting for any lock
//   worker    everything slow of the hardware (work): on when somebody plays, off some seconds after the last stop, and a look at the amplifiers in between
//   guard     the amplifiers' way off when the others hang (guard): i2c only. Ends a test after 3 s, and follows every cut
//   callers   sysctl (command) and coreaudiod (start, stop, close, level)
// Locks, always taken in this order: commands, slow (the hardware's slow functions), lock (the engine and all small state, held for less than a millisecond).
// coreaudiod's calls and the timer only ever take the last one, so neither a command nor a slow amplifier holds up macOS's sound.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/thread_call.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include "T30AudioDevice.h"
#include "T30AudioModel.h"

// The sound hardware, as this file needs it. T30_AUDIO_REAL links the real one (T30AudioReal.h over T30AudioHw.h), T30_AUDIO_HARDWARE another one for a test; without them
// this stand-in is built.
#ifdef T30_AUDIO_REAL
#define T30_AUDIO_HARDWARE "T30AudioReal.h"
#endif
#ifdef T30_AUDIO_HARDWARE
#include T30_AUDIO_HARDWARE
#else
namespace {
struct Hardware {
  static constexpr bool kLinked = false;
  static constexpr uint32_t kFifo = 0;           // frames that the DMA has read but not yet given on, for the published latency (measured in stage 3)
  // From any thread at any time. true: a slow function gives up at its next step towards "on". Holds until somebody takes it back
  void stop(bool) {}
  // Slow; called one at a time, on a thread that may sleep.
  bool off() { return true; }                    // from any state: amplifiers off AND read back as off, then codec, DL1. false: one of them may be on
  bool step(int, char *, size_t) { return false; }      // a step's number as root wrote it, with a line about the outcome
  bool mayPlay() { return false; }               // the steps before a 7 have all been good
  bool begin(uint32_t *&) { return false; }      // power, AFE, DL1 running on zeros; ring 2, kOutFrames long, all zero, never freed
  bool check(char *, size_t) { return false; }   // silent, everything off before and after: is all as the steps found it?
  bool loud() { return false; }                  // codec, then amplifiers, on a DL1 that runs
  bool well() { return true; }                   // while it is loud: no amplifier reports a fault
  // Quick; under the engine's lock, only between a good begin() and off().
  bool position(uint32_t &) { return false; }    // of the DMA, in bytes from the beginning of ring 2
  // Beside all the others, on a thread that may sleep; i2c only.
  void watch() {}                                // every 50 ms during a step: ends a test that lasts too long
  void ampsNow() {}                              // all amplifiers off
  // From any thread at any time, also during the functions above and twice: AFE gain 0, DL1 off, GPIO 49 low, if the AFE has power. No lock, no wait, no PMIC, no i2c.
  // After it only off() and a new begin() bring the sound back.
  void cut() {}
  void lastCut() {}                              // the same, while the kernel dies
};
}
#endif

namespace {
__attribute__((format(printf, 1, 2))) void say(const char *format, ...)
{
  char line[300]; va_list list; va_start(list, format); vsnprintf(line, sizeof(line), format, list); va_end(list);
  IOLog("T30Audio: %s\n", line);
}
using namespace t30audio;
constexpr size_t kText = 1200, kOutcome = 400;
constexpr uint32_t kIdleSeconds = 3;             // how long the hardware stays on after the last stop: macOS stops and starts between two sounds
constexpr uint32_t kTestSeconds = 3;             // a step that switches amplifiers on is cut after this, whatever it does (STUDY.md section 8, limit 4)
constexpr uint32_t kGuardMs = 50;                // between two calls of Hardware::watch() during a step
constexpr uint32_t kLookMs = 250;                // between two looks at the amplifiers while they are on
constexpr uint32_t kOffTries = 60;               // an amplifier that did not go off: again, once a second
constexpr uint32_t kFirstVolume = 20;            // percent, until macOS sets its own
enum class State { Off, Silent, Loud, Ending };  // of the hardware while macOS plays: DL1 on zeros; amplifiers on as well; being switched off, not to be touched by the timer
constexpr int levelOf(int what) { return what == 7 ? 0 : what == 70 ? kLevelCount - 1 : what > 70 && what < 70 + kLevelCount ? what - 70 : -1; }      // -1: it does not play
// Which stage a command belongs to; 0: it is no step of the hardware
constexpr int stageOf(int what)
{
  if (what >= 1 && what <= 4) return what;
  if (what == 5) return 5;                       // without an amplifier: the hardware refuses it with a hint
  if (what == 20 || what == 21 || what == 30) return what / 10;
  const int a = what / 100 % 10, side = what / 10 % 10, loudness = what % 10;
  return what / 1000 == 5 && a <= 3 && side <= 2 && (side || !loudness) ? 5 : 0;
}
}

class T30Audio : public IOService {
  OSDeclareDefaultStructors(T30Audio)
public:
  bool start(IOService *provider) override;
  void systemWillShutdown(IOOptionBits specifier) override;
  IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) override;
  using IOService::callPlatformFunction;
  int command(int what);                         // an errno
  int result() const { return __atomic_load_n(&last, __ATOMIC_ACQUIRE); }
  void text(char *to, size_t size);
private:
  Hardware hardware;
  Engine engine; Users users;                    // under lock
  IOLock *commands = nullptr, *slow = nullptr, *lock = nullptr, *textLock = nullptr;
  thread_call_t timer = nullptr, watchdog = nullptr, worker = nullptr, guardCall = nullptr;
  // under lock
  State state = State::Off;
  bool allowed = false;                          // 7 is in force
  int level = 0;                                 // which of kLevels is in force
  int proved = -1;                               // the highest that has sounded clean since the start
  bool failed = false;                           // the hardware gave up; silent until the next 7
  bool leaving = false;                          // the system goes down
  uint32_t orders = 0;                           // orders to stop (0, shutdown) so far. A command that found another number when it came may not switch anything on
  bool touched = false;                          // a command came as far as the hardware
  bool unproved = false;                         // the last off() did not get an answer from every amplifier: nothing may begin
  uint32_t offTries = 0; uint64_t nextTry = 0, nextLook = 0;
  bool ticking = false;
  uint64_t due = 0, idleSince = 0;
  uint32_t percent = kFirstVolume; bool mute = false;
  uint32_t ticks = 0, lateTicks = 0, stalls = 0; uint64_t latest = 0;
  // without a lock
  bool danger = false;                           // sound may be in ring 2 while the DMA reads it: the watchdog counts
  bool tripped = false;                          // the watchdog has cut
  uint64_t lastTick = 0;
  bool urgent = false;                           // for the guard: the amplifiers off, now
  bool guarding = false; uint64_t testEnd = 0;   // a step is at work; when it is cut whatever it does (0: never)
  // under commands
  bool granted = false;
  int good = 0;                                  // the last of the steps 1 to 5 that was good since the start
  int last = 0;
  char outcome[kOutcome] = "nothing done yet";   // under textLock

  bool mayTick() const { return state == State::Silent || state == State::Loud; }
  bool readPosition(uint32_t &bytes, uint64_t &now);
  void arm(uint64_t now) { ticking = true; due = now + engine.clock.ticks(kPeriod); thread_call_enter_delayed(timer, due); }
  void giveUp();
  void tick();
  void watch();
  void work();
  void guard();
  void hurry() { __atomic_store_n(&urgent, true, __ATOMIC_RELEASE); thread_call_enter(guardCall); }
  void halt(bool forGood);
  bool allow(uint32_t seen, int level);          // level: -1 for a step
  void fadeOut();
  bool stopHardware();
  bool takeAway();
  bool begin(User &u);
  bool end(User &u, bool closed);
  void tell(const char *format, ...) __attribute__((format(printf, 2, 3)));
  int run(int what, uint32_t seen);
  bool publish(bool grant);
  T30AudioPlayer player();
};
OSDefineMetaClassAndStructors(T30Audio, IOService)

static T30Audio *owner;
static int audioSwitch(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  int v = owner->result();
  const int error = sysctl_handle_int(oidp, &v, 0, req);
  if (error || !req->newptr) return error;
  return owner->command(v);
}
static int audioState(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  char *copy = static_cast<char *>(IOMallocZeroData(kText));
  if (!copy) return ENOMEM;
  owner->text(copy, kText);
  const int error = sysctl_handle_string(oidp, copy, kText, req);
  IOFreeData(copy, kText);
  return error;
}
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_audio, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, audioSwitch, "I", "speakers: 0 all off, 1-4, 20, 21, 30, 5AST hardware steps, 60 silent output for macOS, 61 the same past the sandbox, 7 with sound, 71-73 louder, 70 a silent check and then 73; reads the last outcome");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, t30_audio_state, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, audioState, "A", "speakers: the last command's outcome and what the output does now");

bool T30Audio::start(IOService *provider)
{
  uint32_t on = 1;
  PE_parse_boot_argn("t30-audio", &on, sizeof(on));
  if (!on || owner || !IOService::start(provider)) return false;
  commands = IOLockAlloc(); slow = IOLockAlloc(); lock = IOLockAlloc(); textLock = IOLockAlloc();
  // ONCE: a call that is entered again while it runs begins again after it, never beside it.
  const auto call = [this](thread_call_func_t f, thread_call_priority_t p) { return thread_call_allocate_with_options(f, this, p, THREAD_CALL_OPTIONS_ONCE); };
  timer = call([](thread_call_param_t me, thread_call_param_t) { static_cast<T30Audio *>(me)->tick(); }, THREAD_CALL_PRIORITY_HIGH);
  watchdog = call([](thread_call_param_t me, thread_call_param_t) { static_cast<T30Audio *>(me)->watch(); }, THREAD_CALL_PRIORITY_KERNEL_HIGH);      // another group of threads than the timer's
  worker = call([](thread_call_param_t me, thread_call_param_t) { static_cast<T30Audio *>(me)->work(); }, THREAD_CALL_PRIORITY_KERNEL);
  guardCall = call([](thread_call_param_t me, thread_call_param_t) { static_cast<T30Audio *>(me)->guard(); }, THREAD_CALL_PRIORITY_KERNEL_HIGH);
  if (!commands || !slow || !lock || !textLock || !timer || !watchdog || !worker || !guardCall) return false;
  nanoseconds_to_absolutetime(NSEC_PER_SEC, &engine.clock.perSecond);      // the kernel's own time, which is also what programs see (HANDOFF.md, "Timebase")
  static IOPMPowerState states[2] = { { kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },      // into the power plane, so that systemWillShutdown comes (as T30Ufs)
                                      { kIOPMPowerStateVersion1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 } };
  PMinit();
  if (IOService *root = getPMRootDomain()) root->joinPMtree(this);
  if (registerPowerDriver(this, states, 2) != kIOReturnSuccess) { say("no power management, so no switching off at a restart: no commands"); PMstop(); return false; }
  if (Hardware::kLinked) if (OSNumber *priority = OSNumber::withNumber(1000ULL, 32)) { setProperty("IOPlatformPanicAction", priority); priority->release(); }
  owner = this;
  retain();                                      // the two commands stay for good
  sysctl_register_oid(&sysctl__kern_t30_audio);
  sysctl_register_oid(&sysctl__kern_t30_audio_state);
  say("ready for commands (kern.t30_audio), %s; nothing was touched", Hardware::kLinked ? "with the sound hardware" : "without the sound hardware");
  registerService();
  return true;
}

IOReturn T30Audio::callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4)
{
  if (Hardware::kLinked && name && name->isEqualTo("IOPlatformPanicAction")) { hardware.lastCut(); return kIOReturnSuccess; }
  return IOService::callPlatformFunction(name, wait, p1, p2, p3, p4);
}

// ---- the timer
// now: just after the reading. If the thread was interrupted between the two, the pair says something wrong: once more.
bool T30Audio::readPosition(uint32_t &bytes, uint64_t &now)
{
  for (int i = 0; i < 3; i++) {
    const uint64_t before = mach_absolute_time();
    if (!hardware.position(bytes)) return false;
    now = mach_absolute_time();
    if (now - before < engine.clock.perSecond / 10000) break;
  }
  return true;
}

// Lock held. The sound is cut and stays away until the next 7; the clock goes on, so programs go on playing, silently.
void T30Audio::giveUp()
{
  hardware.stop(true);                           // first: a loud() that is at work must not switch amplifiers on after the cut
  hardware.cut(); hurry();
  engine.leave();
  failed = true; stalls++; if (proved > level - 2) proved = level > 1 ? level - 2 : -1;      // the level below has to sound clean again first
  __atomic_store_n(&danger, false, __ATOMIC_RELEASE);
  thread_call_enter(worker);                     // it switches the rest off
}

void T30Audio::tick()
{
  IOLockLock(lock);
  uint64_t now = mach_absolute_time();
  const uint64_t late = now > due ? now - due : 0;
  ticks++; if (late > latest) latest = late;
  if (late > engine.clock.ticks(kPeriod)) lateTicks++;
  if (__atomic_load_n(&tripped, __ATOMIC_ACQUIRE) && !failed) giveUp();
  uint32_t bytes = 0; const bool there = mayTick() && !failed && readPosition(bytes, now);
  if (there && engine.running && !engine.joined && allowed && engine.join(bytes, now)) {
    __atomic_store_n(&lastTick, now, __ATOMIC_RELEASE);
    __atomic_store_n(&danger, true, __ATOMIC_RELEASE);
    thread_call_enter_delayed(watchdog, now + engine.clock.ms(kDeadMs / 2));
  }
  Tick r = engine.tick(now, there ? &bytes : nullptr);
  if (r == Tick::Stalled) { giveUp(); r = engine.tick(now, nullptr); }
  __atomic_store_n(&lastTick, now, __ATOMIC_RELEASE);
  if (!engine.joined && !engine.content()) __atomic_store_n(&danger, false, __ATOMIC_RELEASE);
  if (r == Tick::Again) {
    due += engine.clock.ticks(kPeriod);
    if (due <= now) due = now + engine.clock.ticks(kPeriod);      // late by more than a period: the ticks in between are lost, the frames are not
    thread_call_enter_delayed(timer, due);
  } else ticking = false;
  IOLockUnlock(lock);
}

// No lock: whoever has it may be the one that hangs.
void T30Audio::watch()
{
  if (!__atomic_load_n(&danger, __ATOMIC_ACQUIRE)) return;
  const uint64_t seen = __atomic_load_n(&lastTick, __ATOMIC_ACQUIRE), now = mach_absolute_time();      // in this order: a tick in between makes it younger, not older
  if (now > seen && now - seen > engine.clock.ms(kDeadMs)) {
    hardware.stop(true); hardware.cut(); hurry();
    __atomic_store_n(&tripped, true, __ATOMIC_RELEASE);
    say("no timer for %u ms: the sound is cut", kDeadMs);
    thread_call_enter(worker);
    return;
  }
  thread_call_enter_delayed(watchdog, now + engine.clock.ms(kDeadMs / 2));
}

// ---- the guard
// No lock of this file. The caller of a step or the worker may hang in the power chip, whose lock the gauge and the radio share: the amplifiers' way off is another one.
void T30Audio::guard()
{
  if (__atomic_exchange_n(&urgent, false, __ATOMIC_ACQ_REL)) hardware.ampsNow();
  if (!__atomic_load_n(&guarding, __ATOMIC_ACQUIRE)) return;
  hardware.watch();
  const uint64_t end = __atomic_load_n(&testEnd, __ATOMIC_ACQUIRE), now = mach_absolute_time();
  if (end && now >= end) { hardware.stop(true); hardware.cut(); }
  thread_call_enter_delayed(guardCall, now + engine.clock.ms(kGuardMs));
  if (__atomic_load_n(&urgent, __ATOMIC_ACQUIRE)) thread_call_enter(guardCall);      // asked for just now: the line above has put it off
}

// An order to stop, from a 0 or a shutdown: counted in the same hold in which the hardware hears of it, so a command that is at work can not take it back unseen (allow).
void T30Audio::halt(bool forGood)
{
  IOLockLock(lock);
  orders++; allowed = false; if (forGood) leaving = true;
  hardware.stop(true);
  IOLockUnlock(lock);
  hardware.cut(); hurry();
}

// commands held, everything off. Takes back the last stop, unless an order came after this command: seen is the number of them when it came.
bool T30Audio::allow(uint32_t seen, int play)
{
  thread_call_cancel_wait(guardCall);            // what it still had to do was for the sound before
  IOLockLock(lock);
  const bool fresh = orders == seen && !leaving;
  if (fresh) {
    __atomic_store_n(&urgent, false, __ATOMIC_RELEASE); __atomic_store_n(&tripped, false, __ATOMIC_RELEASE);
    hardware.stop(false);
    if (play >= 0) { allowed = true; failed = false; level = play; engine.chain.setPeak(kLevels[play]); engine.chain.loudest = 0; }
  }
  IOLockUnlock(lock);
  return fresh;
}

// ---- the worker
// slow held. Whatever it was doing: off. The timer does not touch the hardware from the first line on. false: an amplifier may be on; then the worker asks again.
bool T30Audio::stopHardware()
{
  IOLockLock(lock);
  state = State::Ending;
  engine.leave();
  __atomic_store_n(&danger, false, __ATOMIC_RELEASE);
  IOLockUnlock(lock);
  const bool off = hardware.off();
  IOLockLock(lock);
  engine.out = nullptr;
  state = State::Off;
  unproved = !off && touched;
  if (off) offTries = 0;
  if (unproved) { nextTry = mach_absolute_time() + engine.clock.perSecond; thread_call_enter_delayed(worker, nextTry); }
  IOLockUnlock(lock);
  return off;
}

void T30Audio::work()
{
  if (!Hardware::kLinked) return;
  IOLockLock(slow);
  for (;;) {
    IOLockLock(lock);
    if (__atomic_load_n(&tripped, __ATOMIC_ACQUIRE) && !failed) giveUp();
    const uint64_t now = mach_absolute_time();
    if (unproved) {                              // before anything else: a start under a live amplifier is a loud pop
      const bool again = offTries < kOffTries && now >= nextTry;
      if (again) offTries++; else if (offTries < kOffTries) thread_call_enter_delayed(worker, nextTry);
      const uint32_t n = offTries;
      IOLockUnlock(lock);
      if (!again) break;
      if (stopHardware()) say("the amplifiers are off now, after %u more tries", n);
      else if (n == kOffTries) say("AN AMPLIFIER MAY STILL BE ON after %u tries: write 0", n);
      continue;
    }
    const bool may = allowed && !failed && !leaving, want = may && users.count;
    const State is = state;
    const uint64_t until = idleSince + engine.clock.ms(kIdleSeconds * 1000);
    const bool down = is != State::Off && (!may || (!want && now >= until)), look = !down && is == State::Loud && now >= nextLook;
    if (look) nextLook = now + engine.clock.ms(kLookMs);
    // The next call is asked for in the hold in which it was found that there is nothing to do: a start that comes after it asks for an earlier one.
    const bool wait = !down && !look && (is == State::Loud || (is == State::Silent && !want));
    if (wait) thread_call_enter_delayed(worker, is == State::Loud && (want || nextLook < until) ? nextLook : until);
    IOLockUnlock(lock);
    if (wait) break;
    if (down) {
      if (!stopHardware()) {
        say("AN AMPLIFIER MAY STILL BE ON: trying again");
        IOLockLock(lock);
        failed = true;
        IOLockUnlock(lock);
      }
    } else if (look) {
      if (hardware.well()) {
        IOLockLock(lock);
        // Clean, and not only silence: an eighth of what the level allows has come out.
        if (allowed && !failed && state == State::Loud && proved < level && engine.chain.loudest >= kLevels[level] / 8) proved = level;
        IOLockUnlock(lock);
        continue;
      }
      say("an amplifier reports a fault, or does not answer: the sound ends");
      IOLockLock(lock);
      if (!failed) giveUp();
      IOLockUnlock(lock);
    } else if (want && is == State::Off) {
      uint32_t *ring = nullptr;
      const bool there = hardware.begin(ring) && ring;
      IOLockLock(lock);
      const bool wanted = allowed;               // else somebody stopped it, and it did not fail
      if (there) { engine.out = ring; state = State::Silent; } else { if (wanted) failed = true; state = State::Ending; }      // Ending: the next round switches off what came on
      IOLockUnlock(lock);
      if (!there && wanted) say("the sound hardware does not start: macOS plays silently");
    } else if (want && is == State::Silent) {
      const bool there = hardware.loud();
      IOLockLock(lock);
      const bool wanted = allowed;
      if (there && !failed) { state = State::Loud; nextLook = mach_absolute_time() + engine.clock.ms(kLookMs); engine.open(true); } else if (wanted) failed = true;
      IOLockUnlock(lock);
      if (!there && wanted) say("codec or amplifiers do not start: macOS plays silently");
    } else break;
  }
  IOLockUnlock(slow);
}

// ---- macOS's side
bool T30Audio::begin(User &u)
{
  bool first = false;
  IOLockLock(lock);
  const bool taken = users.start(u, first);
  if (first) {
    const uint64_t now = mach_absolute_time();
    engine.start(now);
    if (!ticking) arm(now);
  }
  IOLockUnlock(lock);
  if (first) thread_call_enter(worker);
  return taken;
}
// Lock held. The last sound goes down from where the DMA is NOW: the last tick's position may be 5 ms old, and the way down would begin in its middle.
void T30Audio::fadeOut()
{
  uint32_t bytes = 0; uint64_t now = 0;
  const bool there = engine.joined && mayTick() && !failed && readPosition(bytes, now);
  engine.stop(now, there ? &bytes : nullptr);
}
bool T30Audio::end(User &u, bool closed)
{
  IOLockLock(lock);
  const bool wasLast = closed ? users.close(u) : users.stop(u);
  if (wasLast) { fadeOut(); idleSince = mach_absolute_time(); }      // the timer goes on until ring 2 is empty again
  const bool still = users.mine(u) && users.count;
  IOLockUnlock(lock);
  if (wasLast) thread_call_enter(worker);
  return still;
}
T30AudioPlayer T30Audio::player()
{
  T30AudioPlayer p;
  p.context = this;
  p.attach = [](void *me, uint32_t *ring, TimePage *page) {
    auto *a = static_cast<T30Audio *>(me);
    IOLockLock(a->lock);
    a->engine.attach(ring, page);
    const uint32_t session = a->users.attach();
    IOLockUnlock(a->lock);
    return session;
  };
  p.start = [](void *me, User &u) { return static_cast<T30Audio *>(me)->begin(u); };
  p.stop = [](void *me, User &u) { return static_cast<T30Audio *>(me)->end(u, false); };
  p.close = [](void *me, User &u) { return static_cast<T30Audio *>(me)->end(u, true); };
  p.level = [](void *me, uint32_t session, uint32_t percent, bool mute) {
    auto *a = static_cast<T30Audio *>(me);
    IOLockLock(a->lock);
    if (a->users.open && a->users.session == session) { a->percent = percent; a->mute = mute; a->engine.chain.setVolume(percent, mute); }
    IOLockUnlock(a->lock);
  };
  return p;
}

// ---- commands
void T30Audio::tell(const char *format, ...)
{
  char line[kOutcome]; va_list list; va_start(list, format); vsnprintf(line, sizeof(line), format, list); va_end(list);
  say("%s", line);
  IOLockLock(textLock);
  strlcpy(outcome, line, sizeof(outcome));
  IOLockUnlock(textLock);
}

bool T30Audio::publish(bool grant)
{
  const char *why = nullptr;
  IOLockLock(lock);
  const uint32_t p = percent; const bool m = mute;
  IOLockUnlock(lock);
  if (t30AudioPublish(player(), kLead + Hardware::kFifo, p, m, grant, why)) { granted = grant; return true; }
  tell("NOT GOOD: the output could not be published: %s", why ? why : "?");
  return false;
}

// commands held. coreaudiod gets up to a second to end its sound by itself, on a clock that goes on; then the memory is let go of, whoever still has it mapped.
bool T30Audio::takeAway()
{
  t30AudioTakeAway();
  for (int i = 0; i < 100; i++) {
    IOLockLock(lock);
    const uint32_t n = users.count;
    IOLockUnlock(lock);
    if (!n) break;
    IOSleep(10);
  }
  IOLockLock(lock);
  fadeOut();
  engine.detach(); users.detach();
  IOLockUnlock(lock);
  bool gone = t30AudioGone();
  for (int i = 0; i < 200 && !gone; i++) { IOSleep(10); gone = t30AudioGone(); }
  return gone;
}

int T30Audio::command(int what)
{
  if (what && !stageOf(what) && levelOf(what) < 0 && what != 60 && what != 61) return EINVAL;
  uint32_t seen = 0;
  if (!what) {                                   // at once, before waiting for anything
    halt(false);
    IOLockLock(commands);
  } else {
    IOLockLock(lock);
    seen = orders;
    IOLockUnlock(lock);
    if (!IOLockTryLock(commands)) return EBUSY;
  }
  const int error = run(what, seen);
  __atomic_store_n(&last, error ? -1 : 1, __ATOMIC_RELEASE);
  IOLockUnlock(commands);
  return error;
}

int T30Audio::run(int what, uint32_t seen)
{
  const int stage = stageOf(what), loudness = levelOf(what); const bool step = stage != 0, plays = loudness >= 0, daily = what == 70;
  IOLockLock(lock);
  const bool down = leaving, sound = allowed; const int clean = proved; const bool already = daily && allowed && !failed && level == loudness;
  IOLockUnlock(lock);
  if (what && down) { tell("%d refused: the system goes down", what); return ESHUTDOWN; }
  if (already) { tell("good, macOS has the sound already, level %d of %d", loudness, kLevelCount - 1); return 0; }
  if ((step || plays) && !Hardware::kLinked) { tell("%d refused: this driver is built without the sound hardware", what); return ENXIO; }
  if (step && sound) { tell("%d refused: macOS has the sound hardware; write 0 first", what); return EBUSY; }
  if ((stage > 1 && good < stage - 1) || (plays && !daily && good < 5)) { tell("%d refused: no good %d since the start", what, plays ? 5 : stage - 1); return EPERM; }
  if (plays && !daily && !hardware.mayPlay()) { tell("%d refused: not every amplifier has been loud enough, and good (5AST)", what); return EPERM; }
  if (!daily && loudness > clean + 1) { tell("%d refused: the level before it has not sounded clean since the start or the last fault", what); return EPERM; }

  // Every command begins with all amplifiers off. Only the first look (1) and a silent output (60, 61) leave them alone as long as no command has touched them: the one is
  // there to read before anything is written, the other needs no sound hardware.
  IOLockLock(slow);
  IOLockLock(lock);
  if (what) allowed = false;
  if (stage > 1 || plays) touched = true;
  const bool uses = !what || touched;
  offTries = 0;
  IOLockUnlock(lock);
  bool off = !uses || stopHardware();
  IOLockUnlock(slow);
  if (!off && what) { tell("%d refused: an amplifier did not say that it is off", what); return EIO; }

  if (!what) {
    const bool gone = takeAway();
    tell("%s, %s", off ? Hardware::kLinked ? "good, all amplifiers are off" : "good, no sound hardware in this driver" : "NOT OFF: an amplifier did not answer, write 0 again",
         gone ? "macOS has no speaker" : "the kernel is still ending the output, write 0 again");
    return off && gone ? 0 : EIO;
  }
  if (step) {
    char line[kOutcome - 80] = {};
    IOLockLock(slow);
    if (!allow(seen, -1)) { IOLockUnlock(slow); tell("%d ended: a 0 or a shutdown came after it", what); return ECANCELED; }
    const uint64_t now = mach_absolute_time();
    __atomic_store_n(&testEnd, stage == 5 ? now + engine.clock.ms(kTestSeconds * 1000) : 0, __ATOMIC_RELEASE);
    __atomic_store_n(&guarding, true, __ATOMIC_RELEASE);
    thread_call_enter_delayed(guardCall, now + engine.clock.ms(kGuardMs));
    const bool well = hardware.step(what, line, sizeof(line));
    __atomic_store_n(&guarding, false, __ATOMIC_RELEASE);
    off = !uses || stopHardware();               // and ends with them off
    IOLockUnlock(slow);
    if (!well || !off) { if (good >= stage) good = stage - 1; } else if (good < stage && what != 20 && what != 21) good = stage;
    tell("%d %s: %s%s", what, well ? "good" : "NOT GOOD", line, off ? "" : "; AN AMPLIFIER DID NOT SAY THAT IT IS OFF, write 0");
    return well && off ? 0 : EIO;
  }
  if (daily) {
    char line[kOutcome - 80] = {};
    IOLockLock(slow);
    if (!allow(seen, -1)) { IOLockUnlock(slow); tell("70 ended: a 0 or a shutdown came after it"); return ECANCELED; }
    __atomic_store_n(&testEnd, uint64_t(0), __ATOMIC_RELEASE);
    __atomic_store_n(&guarding, true, __ATOMIC_RELEASE);
    thread_call_enter_delayed(guardCall, mach_absolute_time() + engine.clock.ms(kGuardMs));
    const bool well = hardware.check(line, sizeof(line));
    __atomic_store_n(&guarding, false, __ATOMIC_RELEASE);
    off = stopHardware();
    IOLockUnlock(slow);
    if (!well || !off) { good = 0; tell("70 NOT GOOD: %s%s", line, off ? "" : "; AN AMPLIFIER DID NOT SAY THAT IT IS OFF, write 0"); return EIO; }
    say("the check is good: %s", line);
    good = 5;
    IOLockLock(lock);
    proved = loudness;
    IOLockUnlock(lock);
  }
  const bool grant = what == 61, there = !t30AudioGone();
  if (there && !users.open) { tell("%d refused: the kernel is still ending the last output, write 0 again", what); return EBUSY; }
  if (there && grant && !granted) { tell("61 refused: the output is there without the grant; write 0 first"); return EBUSY; }
  if (!there && !publish(grant)) return EIO;
  if (plays) {
    if (!allow(seen, loudness)) { tell("%d ended: a 0 or a shutdown came after it", what); return ECANCELED; }
    thread_call_enter(worker);                   // somebody may be playing already
  }
  if (plays) tell("good, macOS has the output Speaker%s, with sound, level %d of %d, at most %d", granted ? " (past the sandbox)" : "", loudness, kLevelCount - 1, kLevels[loudness]);
  else tell("good, macOS has the output Speaker%s, silent", granted ? " (past the sandbox)" : "");
  return 0;
}

void T30Audio::text(char *to, size_t size)
{
  char said[kOutcome];
  IOLockLock(textLock);
  strlcpy(said, outcome, sizeof(said));
  IOLockUnlock(textLock);
  T30AudioDoor d; t30AudioDoor(d);
  // Copied under the lock, written out after it.
  IOLockLock(lock);
  const uint32_t n = users.count, p = percent, t = ticks, lt = lateTicks, s = stalls, wrong = engine.position.wrong, clamped = engine.chain.clamped;
  const bool there = users.open, m = mute, silent = !engine.joined, broken = failed, on = unproved, run = engine.running;
  const uint64_t done = engine.done, sounding = engine.sounding, lost = engine.lost, holes = engine.holes, stamps = engine.stampCount, worst = latest, seed = engine.seed;
  const uint64_t written = there && engine.page ? __atomic_load_n(&engine.page->writeEnd, __ATOMIC_RELAXED) : 0;
  const int32_t loudest = engine.chain.loudest;
  const State is = state;
  IOLockUnlock(lock);
  uint64_t ns; absolutetime_to_nanoseconds(worst, &ns);
  constexpr const char *kName[] = { "off", "silent", "loud", "ending" };
  snprintf(to, size,
           "%s\noutput: %s, %u playing, clock %s, volume %u%s; opens asked %u let in %u refused %u closed %u unused %u, starts %u stops %u\n"
           "since the last start: %llu frames, %llu not zero, %llu stamps, seed %llu, macOS wrote up to %llu; lost %llu in %llu holes\n"
           "timer: %u ticks, %u more than 5 ms late, worst %llu us. hardware: %s%s%s, %u stalls, %u wrong positions, loudest %d, clamped %u",
           said, there ? "there" : "none", n, !run ? "stands" : silent ? "of the timer" : "of the hardware", p, m ? " muted" : "", d.asked, d.let, d.refused, d.closed, d.unused, d.starts, d.stops,
           done, sounding, stamps, seed, written, lost, holes, t, lt, ns / 1000, Hardware::kLinked ? kName[int(is)] : "not in this driver", broken ? ", GAVE UP" : "", on ? ", AN AMPLIFIER MAY BE ON" : "", s, wrong, loudest, clamped);
}

void T30Audio::systemWillShutdown(IOOptionBits specifier)
{
  halt(true);
  IOLockLock(lock);
  const bool uses = touched;                     // else no command has switched anything on
  IOLockUnlock(lock);
  if (Hardware::kLinked && uses) {
    IOLockLock(slow);
    say("shutdown: the amplifiers are %s", stopHardware() ? "off" : "NOT OFF");
    IOLockUnlock(slow);
  }
  IOService::systemWillShutdown(specifier);
}
