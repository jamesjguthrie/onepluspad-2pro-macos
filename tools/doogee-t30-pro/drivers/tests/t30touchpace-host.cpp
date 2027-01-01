// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of T30TouchPace.h: readings every ~9 ms, refreshes every 17.036 ms, random starts and jitter.
// c++ -std=c++20 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -o /tmp/pace drivers/tests/t30touchpace-host.cpp && /tmp/pace
#include "../T30TouchPace.h"
#include <cstdio>
#include <random>
#include <vector>
int main()
{
  constexpr uint64_t kJit = 500; std::mt19937_64 rng(7); auto pick = [&](uint64_t a, uint64_t b) { return a + rng() % (b - a + 1); };
  constexpr uint64_t kPeriod = 17036; unsigned bad = 0; uint64_t readings = 0, sentAll = 0, slots = 0, steps = 0, oldest = 0, twice = 0, none = 0;
  for (unsigned run = 0; run < 4000; run++) {
    const uint64_t jitter = run % 2 ? kJit : 0; const uint64_t phase = pick(0, 15999), base = pick(1, 3) == 1 ? pick(1, 40000) : pick(1000000, 9000000000ull); const bool clock = run % 8 != 0; const unsigned late = run % 3 ? 300 : 0;
    t30touch::Pace pace; bool held = false; uint64_t taken = 0, now = base, refresh = base > 30000 ? base - pick(0, 30000) : base; std::vector<uint64_t> sent;
    uint64_t reading = base, stamp = refresh; const uint64_t end = base + 1000000;
    while (now < end) {
      while (refresh + kPeriod + (jitter ? kJit : 0) <= now) { refresh += kPeriod; stamp = refresh + (jitter ? pick(0, jitter) : 0); }      // the newest refresh the display has seen, stamped a little late
      const uint64_t due = pace.due(clock ? stamp : 0, kPeriod, phase);
      if (held && now >= due) { sent.push_back(now); oldest = std::max(oldest, now - taken); pace.sent = now; held = false; }
      if (now >= reading) { readings++; held = true; taken = now; reading += pick(8000, 11000); continue; }
      uint64_t next = reading; if (held) next = std::min(next, due);
      if (next <= now) { printf("run %u: no progress at %llu\n", run, (unsigned long long)now); bad++; break; }
      now = next + (late ? pick(0, late) : 0);      // a thread wakes a little late, never early
    }
    sentAll += sent.size();
    // Never two moves in one slot; no slot without one (a reading comes at least every 11.3 ms, so each slot has one waiting)
    for (size_t i = 1; i < sent.size(); i++) {
      if (jitter) { steps++; const uint64_t d = sent[i] - sent[i - 1]; if (i > 1 && d < kPeriod - 13000) twice++; if (d > 2 * kPeriod - 3000) none++; continue; }
      if (!clock) { if (sent[i] - sent[i - 1] < kPeriod) bad++; continue; }
      const uint64_t a = t30touch::slotStart(refresh, kPeriod, phase, sent[i - 1] + t30touch::kJitter), b = t30touch::slotStart(refresh, kPeriod, phase, sent[i] + t30touch::kJitter);      // as the driver counts
      slots++; if (a == b) twice++; else if (b - a != kPeriod) none++;
      if ((sent[i] - refresh % kPeriod + kPeriod * 1000000 - phase) % kPeriod > 12000) bad++;      // in a slot's first part: at its start, or with the first reading after it
    }
  }
  printf("%llu readings, %llu moves sent; %llu steps on time, %llu with late refresh stamps: %llu twice in a slot, %llu left one out; oldest place sent %llu us; %u bad\n", (unsigned long long)readings, (unsigned long long)sentAll,
         (unsigned long long)slots, (unsigned long long)steps, (unsigned long long)twice, (unsigned long long)none, (unsigned long long)oldest, bad);
  // edges: no clock and nothing sent, a refresh after `sent`, times near 0
  t30touch::Pace p; if (p.due(0, kPeriod, 12000) || p.due(5, kPeriod, 12000)) bad++;
  p.sent = 100000; if (p.due(0, kPeriod, 0) != 117036 || p.due(90000, kPeriod, 5000) != 95000 + kPeriod || p.due(124072, kPeriod, 5000) != 95000 + kPeriod) bad++;
  p.sent = 3; if (p.due(200000, kPeriod, 0) > kPeriod + 3) bad++;
  puts(bad || twice || none ? "WRONG" : "ALL GOOD"); return bad || twice || none;
}
